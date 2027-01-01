#include "jes68k_rtc.h"
#include "virtual_rtc.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* The clock chip's driver against the chip as its manual describes it (virtual_rtc.c) */

static void h_delay(uint32_t ms) { vrtc_pass(ms); }
static const jes68k_sys_hal_t hal = { .delay_ms = h_delay, .rtc_read = vrtc_read, .rtc_write = vrtc_write };

#define T_2026 1798602300u /* 2026-12-30 03:45:00 UTC */

static void unharmed(void) { assert(vrtc.ignored == 0u && vrtc.collisions == 0u && vrtc.factory == 0u); }
static void cut(uint32_t s) { vrtc_power(false); for (uint32_t i = 0; i < s; i++) vrtc_pass(1000u); vrtc_power(true); vrtc_pass(300u); }

static void test_dates(void) {
    static const uint32_t some[] = { 0u, 951782399u, 951782400u, 951868800u, 1709164800u, 1709251200u, 1798761599u, 1798761600u, 4102444799u, 4107542400u, 0xFFFFFFFFu };
    jes68k_date_t d;
    for (uint32_t i = 0u; i < 20000u + sizeof(some) / sizeof(some[0]); i++) {
        const uint32_t s = i < 20000u ? i * 214013u + i % 60u : some[i - 20000u];
        const time_t   t = (time_t)s;
        struct tm      want;
        assert(gmtime_r(&t, &want));
        jes68k_date_from_unix(s, &d);
        assert(d.year == want.tm_year + 1900 && d.month == want.tm_mon + 1 && d.day == want.tm_mday && d.weekday == want.tm_wday);
        assert(d.hour == want.tm_hour && d.minute == want.tm_min && d.second == want.tm_sec);
        assert(jes68k_date_to_unix(&d) == s);
    }
    assert(jes68k_days_in_month(2028u, 2u) == 29u && jes68k_days_in_month(2027u, 2u) == 28u && jes68k_days_in_month(2100u, 2u) == 28u);
    assert(jes68k_days_in_month(2027u, 4u) == 30u && jes68k_days_in_month(2027u, 12u) == 31u);

    const jes68k_time_t t = { T_2026, -360 }, india = { T_2026, 330 };
    char text[48], small[8];
    assert(jes68k_time_local(&t) == T_2026 - 21600u);
    jes68k_time_text(&t, text, sizeof(text));
    assert(strcmp(text, "Tue 29 Dec 2026, 21:45 (UTC-06:00)") == 0);
    jes68k_time_text(&india, text, sizeof(text));
    assert(strcmp(text, "Wed 30 Dec 2026, 09:15 (UTC+05:30)") == 0);
    jes68k_time_text(&t, small, sizeof(small));
    assert(strcmp(small, "Tue 29 ") == 0);
    printf("[ OK ] dates\n");
}

/* The reason for all this: the date is still there after the power was gone */
static void test_power_cut(void) {
    const jes68k_time_t set = { T_2026, -360 };
    jes68k_time_t t;

    /* As delivered, the chip forgets everything although the battery is in: without this the test below proves nothing */
    vrtc_reset();
    assert(jes68k_rtc_get(&hal, &t) == JES68K_RTC_NOT_SET);
    assert(jes68k_rtc_set(&hal, &set) == JES68K_RTC_NO_BATTERY && jes68k_rtc_get(&hal, &t) == JES68K_RTC_NO_BATTERY && t.utc == T_2026);
    cut(1u);
    assert(jes68k_rtc_get(&hal, &t) == JES68K_RTC_NOT_SET);

    vrtc_reset();
    assert(jes68k_rtc_start(&hal) == JES68K_RTC_OK);
    assert(jes68k_rtc_get(&hal, &t) == JES68K_RTC_NOT_SET);
    assert(jes68k_rtc_set(&hal, &set) == JES68K_RTC_OK);
    vrtc_pass(5000u);
    assert(jes68k_rtc_get(&hal, &t) == JES68K_RTC_OK && t.utc == T_2026 + 5u && t.zone == -360);
    cut(3u * 86400u);
    assert(jes68k_rtc_get(&hal, &t) == JES68K_RTC_OK && t.utc == T_2026 + 5u + 3u * 86400u && t.zone == -360);

    /* The settings outlive a day with power on, when the chip reads them again from its EEPROM */
    for (uint32_t i = 0u; i < 50u; i++) vrtc_pass(3600000u);
    cut(60u);
    assert(jes68k_rtc_get(&hal, &t) == JES68K_RTC_OK && t.utc == T_2026 + 5u + 5u * 86400u + 7200u + 60u);

    /* Battery empty or taken out while the power is off: the time is not believed any more, the settings stay */
    vrtc.battery = false;
    cut(10u);
    assert(jes68k_rtc_get(&hal, &t) == JES68K_RTC_NOT_SET);
    vrtc.battery = true;
    assert(jes68k_rtc_set(&hal, &set) == JES68K_RTC_OK);
    cut(10u);
    assert(jes68k_rtc_get(&hal, &t) == JES68K_RTC_OK && t.utc / 60u == T_2026 / 60u);
    unharmed();
    printf("[ OK ] the time survives a power cut\n");
}

static void test_settings(void) {
    vrtc_reset();
    assert(jes68k_rtc_start(&hal) == JES68K_RTC_OK);
    unharmed();
    /* The factory's bits stay, the charger for the battery that must not be charged is off, no signal on CLKOUT */
    assert(vrtc.eeprom[0x37] == 0x9Cu && vrtc.ram[0x37] == 0x9Cu && vrtc.eeprom[0x36] == 0x5Au);
    assert((vrtc.eeprom[0x35] & 0x80u) == 0u && (vrtc.ram[0x35] & 0x80u) == 0u);
    assert((vrtc.ram[0x0F] & 0x08u) == 0u && vrtc.writes == 2u);

    /* It lasts for 10,000 writes at least: every other start writes nothing */
    for (uint32_t i = 0u; i < 5u; i++) { cut(1u); assert(jes68k_rtc_start(&hal) == JES68K_RTC_OK); }
    assert(vrtc.writes == 2u);

    /* Somebody has turned the charger on */
    vrtc.ram[0x37] = vrtc.eeprom[0x37] = 0xBCu;
    assert(jes68k_rtc_start(&hal) == JES68K_RTC_OK && vrtc.ram[0x37] == 0x9Cu && vrtc.eeprom[0x37] == 0x9Cu);
    unharmed();

    /* Another chip, calibrated differently */
    vrtc_reset();
    vrtc.eeprom[0x37] = 0x10u;
    vrtc.ram[0x37]    = 0x10u;
    assert(jes68k_rtc_start(&hal) == JES68K_RTC_OK && vrtc.eeprom[0x37] == 0x1Cu);
    unharmed();

    /* Right after power-on the chip is still reading its EEPROM */
    vrtc_reset();
    vrtc_power(false);
    vrtc_power(true);
    assert(jes68k_rtc_start(&hal) == JES68K_RTC_OK && vrtc.eeprom[0x37] == 0x9Cu);
    unharmed();
    printf("[ OK ] the chip's settings\n");
}

static void test_set_and_zone(void) {
    jes68k_time_t t = { T_2026, 330 };
    vrtc_reset();
    assert(jes68k_rtc_start(&hal) == JES68K_RTC_OK);
    vrtc_pass(900u);
    assert(jes68k_rtc_set(&hal, &t) == JES68K_RTC_OK);
    vrtc_pass(950u);                                                /* the second begins when it is set */
    assert(jes68k_rtc_get(&hal, &t) == JES68K_RTC_OK && t.utc == T_2026 && t.zone == 330);

    /* Summer time: the seconds go on */
    vrtc_pass(100u);
    assert(jes68k_rtc_set_zone(&hal, 390) == JES68K_RTC_OK);
    assert(jes68k_rtc_get(&hal, &t) == JES68K_RTC_OK && t.utc == T_2026 + 1u && t.zone == 390 && vrtc.part_ms == 50u);
    static const int16_t zones[] = { JES68K_ZONE_MIN, -15, 0, 15, JES68K_ZONE_MAX };
    for (uint32_t i = 0u; i < 5u; i++) assert(jes68k_rtc_set_zone(&hal, zones[i]) == JES68K_RTC_OK && jes68k_rtc_get(&hal, &t) == JES68K_RTC_OK && t.zone == zones[i]);

    /* Nonsense in the user RAM is no time zone, and no time before this firmware was written is believed */
    vrtc.ram[0x1F] = 100u;
    assert(jes68k_rtc_get(&hal, &t) == JES68K_RTC_OK && t.zone == 0);
    vrtc.unix_s = 1000u;
    assert(jes68k_rtc_get(&hal, &t) == JES68K_RTC_NOT_SET);
    assert(jes68k_rtc_set_zone(&hal, 60) == JES68K_RTC_NOT_SET);

    /* The chip says that its supply was gone, whatever the counter looks like */
    vrtc.unix_s = T_2026;
    vrtc.ram[0x0E] |= 0x01u;
    assert(jes68k_rtc_get(&hal, &t) == JES68K_RTC_NOT_SET);
    vrtc.ram[0x0E] &= 0xFEu;

    /* A second that ends while the counter is read */
    vrtc.unix_s = 0x6B3300FFu;
    vrtc.tear   = true;
    assert(jes68k_rtc_get(&hal, &t) == JES68K_RTC_OK && t.utc == 0x6B330100u);

    unharmed();
    printf("[ OK ] setting the time and the zone\n");
}

/* The menu has to open and systems have to start without the chip as well: nothing here may wait for long */
static void test_no_chip(void) {
    static const jes68k_sys_hal_t none = { .delay_ms = h_delay };
    jes68k_time_t t = { T_2026, 0 };
    assert(jes68k_rtc_start(&none) == JES68K_RTC_NO_CHIP && jes68k_rtc_get(&none, &t) == JES68K_RTC_NO_CHIP);
    assert(jes68k_rtc_set(&none, &t) == JES68K_RTC_NO_CHIP && jes68k_rtc_set_zone(&none, 0) == JES68K_RTC_NO_CHIP);

    for (uint32_t i = 0u; i < 2u; i++) {
        vrtc_reset();
        vrtc.absent = i == 0u;
        vrtc.stuck  = i == 1u;
        const uint64_t from = vrtc.now_ms;
        assert(jes68k_rtc_start(&hal) == JES68K_RTC_NO_CHIP && jes68k_rtc_get(&hal, &t) == JES68K_RTC_NO_CHIP);
        assert(jes68k_rtc_set(&hal, &t) == JES68K_RTC_NO_CHIP);
        assert(vrtc.now_ms - from <= 1500u && vrtc.transfers < 200u);
    }
    /* A chip that is busy for ever */
    vrtc_reset();
    vrtc.busy_until = ~0ull;
    const uint64_t from = vrtc.now_ms;
    assert(jes68k_rtc_start(&hal) == JES68K_RTC_NO_BATTERY && vrtc.now_ms - from <= 1500u);
    printf("[ OK ] without the chip\n");
}

int main(void) {
    test_dates();
    test_power_cut();
    test_settings();
    test_set_and_zone();
    test_no_chip();
    printf("ALL CLOCK TESTS PASSED!\n");
    return 0;
}
