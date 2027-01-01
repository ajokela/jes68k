#include "jes68k_rtc.h"

#include <stdio.h>

/* Registers and bits of the RV-3028-C7 */
#define REG_STATUS   0x0Eu
#define   ST_EEBUSY  0x80u
#define   ST_PORF    0x01u      /* the supply was gone: the time is worth nothing */
#define REG_CTRL1    0x0Fu
#define   C1_EERD    0x08u      /* no automatic refresh of the settings from the EEPROM */
#define REG_CTRL2    0x10u
#define   C2_RESET   0x01u      /* the second begins now */
#define REG_UNIX0    0x1Bu      /* four bytes, lowest first; the two bytes of user RAM follow */
#define REG_EEADDR   0x25u      /* EEDATA and EECMD follow */
#define REG_EEDATA   0x26u
#define REG_EECMD    0x27u
#define   EE_WRITE   0x21u
#define   EE_READ    0x22u
#define REG_CLKOUT   0x35u      /* settings: these registers are a mirror of the EEPROM */
#define   CO_ENABLE  0x80u
#define REG_BACKUP   0x37u
#define   BK_FACTORY 0x80u      /* a bit of the calibration */
#define   BK_BSM     0x0Cu      /* battery switch: 0 = off, 0Ch = below 2.0 V */
#define   BK_WANTED  0x1Cu      /* that, with fast edges seen; no charging: a CR2032 must not be charged */

#define ANSWER_MS 1200u         /* the first start of its crystal takes 0.2 s, 1 s at most, and then it reads its EEPROM */
#define ZONE_CHECK 0x5Au

static bool rd(const jes68k_sys_hal_t *hal, uint8_t reg, uint8_t *data, uint32_t n) { return hal && hal->rtc_read && hal->rtc_read(reg, data, n); }
static bool wr(const jes68k_sys_hal_t *hal, uint8_t reg, const uint8_t *data, uint32_t n) { return hal && hal->rtc_write && hal->rtc_write(reg, data, n); }
static bool wr1(const jes68k_sys_hal_t *hal, uint8_t reg, uint8_t v) { return wr(hal, reg, &v, 1u); }

static bool wait_ready(const jes68k_sys_hal_t *hal, uint32_t limit_ms, bool *answered) {
    for (uint32_t t = 0u;; t += 10u) {
        uint8_t st = 0u;
        if (rd(hal, REG_STATUS, &st, 1u)) {
            if (answered) *answered = true;
            if (!(st & ST_EEBUSY)) return true;
        }
        if (t >= limit_ms || !hal->delay_ms) return false;
        hal->delay_ms(10u);
    }
}

/* One byte of the EEPROM. The battery switch has to be off meanwhile, and the automatic refresh too. */
static bool ee_command(const jes68k_sys_hal_t *hal, uint8_t addr, uint8_t *data, uint8_t cmd) {
    const uint8_t arg[2] = { addr, *data };
    if (!wait_ready(hal, 200u, NULL) || !wr(hal, REG_EEADDR, arg, 2u) || !wr1(hal, REG_EECMD, 0u) || !wr1(hal, REG_EECMD, cmd)) return false;
    hal->delay_ms(10u);
    return wait_ready(hal, 200u, NULL) && rd(hal, REG_EEDATA, data, 1u);
}

static bool store_setting(const jes68k_sys_hal_t *hal, uint8_t reg, uint8_t value) {
    uint8_t v = value, back = 0u;
    return ee_command(hal, reg, &v, EE_WRITE) && ee_command(hal, reg, &back, EE_READ) && back == value;
}

int jes68k_rtc_start(const jes68k_sys_hal_t *hal) {
    uint8_t clkout, backup, ctrl1;
    bool    answered = false;
    if (!hal || !hal->rtc_read || !hal->rtc_write || !hal->delay_ms) return JES68K_RTC_NO_CHIP;
    if (!wait_ready(hal, ANSWER_MS, &answered)) return answered ? JES68K_RTC_NO_BATTERY : JES68K_RTC_NO_CHIP;
    if (!rd(hal, REG_CLKOUT, &clkout, 1u) || !rd(hal, REG_BACKUP, &backup, 1u) || !rd(hal, REG_CTRL1, &ctrl1, 1u)) return JES68K_RTC_NO_CHIP;

    /* The mirror is enough to look at: it is loaded from the EEPROM at every power-on */
    const uint8_t want_backup = (uint8_t)((backup & BK_FACTORY) | BK_WANTED), want_clkout = (uint8_t)(clkout & ~CO_ENABLE);
    if (backup == want_backup && clkout == want_clkout) return JES68K_RTC_OK;

    bool ok = wr1(hal, REG_CTRL1, ctrl1 | C1_EERD) && wr1(hal, REG_BACKUP, (uint8_t)(want_backup & ~BK_BSM));
    ok = ok && store_setting(hal, REG_CLKOUT, want_clkout) && store_setting(hal, REG_BACKUP, want_backup);
    ok = ok && wr1(hal, REG_CLKOUT, want_clkout) && wr1(hal, REG_BACKUP, want_backup) && rd(hal, REG_BACKUP, &backup, 1u) && backup == want_backup;
    ok = wr1(hal, REG_CTRL1, (uint8_t)(ctrl1 & ~C1_EERD)) && ok;
    return ok ? JES68K_RTC_OK : JES68K_RTC_NO_BATTERY;
}

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

int jes68k_rtc_get(const jes68k_sys_hal_t *hal, jes68k_time_t *t) {
    uint8_t st, backup, a[6], b[6];
    if (!rd(hal, REG_STATUS, &st, 1u) || !rd(hal, REG_BACKUP, &backup, 1u) || !rd(hal, REG_UNIX0, b, 6u)) return JES68K_RTC_NO_CHIP;
    /* The counter goes on while it is read: twice the same, or once more */
    uint32_t tries = 0u;
    do {
        for (uint32_t i = 0u; i < 6u; i++) a[i] = b[i];
        if (!rd(hal, REG_UNIX0, b, 6u) || ++tries > 4u) return JES68K_RTC_NO_CHIP;
    } while (le32(a) != le32(b));

    jes68k_date_t d;
    const uint32_t utc = le32(a);
    jes68k_date_from_unix(utc, &d);
    if ((st & ST_PORF) || d.year < JES68K_RTC_FIRST_YEAR || d.year > JES68K_RTC_LAST_YEAR) return JES68K_RTC_NOT_SET;
    const int32_t zone = 15 * (int32_t)(int8_t)a[4];
    t->utc  = utc;
    t->zone = (a[5] == (uint8_t)(a[4] ^ ZONE_CHECK) && zone >= JES68K_ZONE_MIN && zone <= JES68K_ZONE_MAX) ? (int16_t)zone : 0;
    return (backup & BK_BSM) == (BK_WANTED & BK_BSM) ? JES68K_RTC_OK : JES68K_RTC_NO_BATTERY;
}

static bool write_zone(const jes68k_sys_hal_t *hal, int16_t zone) {
    const uint8_t z    = (uint8_t)(int8_t)(zone / 15);
    const uint8_t v[2] = { z, (uint8_t)(z ^ ZONE_CHECK) };
    return wr(hal, REG_UNIX0 + 4u, v, 2u);
}

int jes68k_rtc_set(const jes68k_sys_hal_t *hal, const jes68k_time_t *t) {
    const uint8_t v[4] = { (uint8_t)t->utc, (uint8_t)(t->utc >> 8), (uint8_t)(t->utc >> 16), (uint8_t)(t->utc >> 24) };
    uint8_t ctrl2, st;
    /* PORF goes last: until then the time counts as not set */
    if (!rd(hal, REG_CTRL2, &ctrl2, 1u) || !wr1(hal, REG_CTRL2, ctrl2 | C2_RESET) || !wr(hal, REG_UNIX0, v, 4u) || !write_zone(hal, t->zone) ||
        !rd(hal, REG_STATUS, &st, 1u) || !wr1(hal, REG_STATUS, (uint8_t)(st & ~ST_PORF))) return JES68K_RTC_NO_CHIP;
    jes68k_time_t back;
    return jes68k_rtc_get(hal, &back);
}

int jes68k_rtc_set_zone(const jes68k_sys_hal_t *hal, int16_t zone) {
    jes68k_time_t t;
    const int rc = jes68k_rtc_get(hal, &t);
    if (rc != JES68K_RTC_OK && rc != JES68K_RTC_NO_BATTERY) return rc;
    return write_zone(hal, zone) ? rc : JES68K_RTC_NO_CHIP;
}

/* ---- dates ---- */

static bool leap(uint32_t y) { return (y % 4u == 0u && y % 100u != 0u) || y % 400u == 0u; }

uint8_t jes68k_days_in_month(uint16_t year, uint8_t month) {
    if (month == 2u) return leap(year) ? 29u : 28u;
    return (month == 4u || month == 6u || month == 9u || month == 11u) ? 30u : 31u;
}

void jes68k_date_from_unix(uint32_t s, jes68k_date_t *d) {
    uint32_t days = s / 86400u, rest = s % 86400u;
    d->weekday = (uint8_t)((days + 4u) % 7u);
    d->hour    = (uint8_t)(rest / 3600u);
    d->minute  = (uint8_t)(rest / 60u % 60u);
    d->second  = (uint8_t)(rest % 60u);
    d->year    = 1970u;
    while (days >= (leap(d->year) ? 366u : 365u)) days -= leap(d->year++) ? 366u : 365u;
    d->month   = 1u;
    while (days >= jes68k_days_in_month(d->year, d->month)) days -= jes68k_days_in_month(d->year, d->month++);
    d->day     = (uint8_t)(days + 1u);
}

uint32_t jes68k_date_to_unix(const jes68k_date_t *d) {
    uint32_t days = d->day - 1u;
    for (uint16_t y = 1970u; y < d->year; y++) days += leap(y) ? 366u : 365u;
    for (uint8_t m = 1u; m < d->month; m++) days += jes68k_days_in_month(d->year, m);
    return days * 86400u + d->hour * 3600u + d->minute * 60u + d->second;
}

uint32_t jes68k_time_local(const jes68k_time_t *t) { return t->utc + (uint32_t)(60 * (int32_t)t->zone); }

void jes68k_time_text(const jes68k_time_t *t, char *out, uint32_t cap) {
    static const char day[7][4] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    static const char month[12][4] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    jes68k_date_t   d;
    const unsigned away = (unsigned)(t->zone < 0 ? -t->zone : t->zone);
    jes68k_date_from_unix(jes68k_time_local(t), &d);
    snprintf(out, cap, "%s %u %s %u, %02u:%02u (UTC%c%02u:%02u)", day[d.weekday], (unsigned)d.day, month[d.month - 1u], (unsigned)d.year,
             (unsigned)d.hour, (unsigned)d.minute, t->zone < 0 ? '-' : '+', away / 60u, away % 60u);
}
