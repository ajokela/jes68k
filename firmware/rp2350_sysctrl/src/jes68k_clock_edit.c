#include "jes68k_clock_edit.h"

#include <stdio.h>
#include <string.h>

enum { F_ZONE_H, F_ZONE_M, F_YEAR, F_MONTH, F_DAY, F_HOUR, F_MINUTE, F_COUNT };

static uint32_t get(const jes68k_date_t *d, uint8_t f) {
    return f == F_YEAR ? d->year : f == F_MONTH ? d->month : f == F_DAY ? d->day : f == F_HOUR ? d->hour : d->minute;
}

static void put(jes68k_date_t *d, uint8_t f, uint32_t v) {
    if (f == F_YEAR)       d->year   = (uint16_t)v;
    else if (f == F_MONTH) d->month  = (uint8_t)v;
    else if (f == F_DAY)   d->day    = (uint8_t)v;
    else if (f == F_HOUR)  d->hour   = (uint8_t)v;
    else                   d->minute = (uint8_t)v;
}

static void limits(const jes68k_date_t *d, uint8_t f, uint32_t *min, uint32_t *max) {
    *min = f == F_YEAR ? JES68K_RTC_FIRST_YEAR : (f == F_MONTH || f == F_DAY) ? 1u : 0u;
    *max = f == F_YEAR ? JES68K_RTC_LAST_YEAR : f == F_MONTH ? 12u : f == F_DAY ? jes68k_days_in_month(d->year, d->month) : f == F_HOUR ? 23u : 59u;
}

/* The nearest date that exists. The day comes after year and month. */
static jes68k_date_t possible(jes68k_date_t d) {
    for (uint8_t f = F_YEAR; f < F_COUNT; f++) {
        uint32_t min, max, v = get(&d, f);
        limits(&d, f, &min, &max);
        put(&d, f, v < min ? min : v > max ? max : v);
    }
    d.second = 0u;
    return d;
}

void jes68k_clock_edit_open(jes68k_clock_edit_t *e, const jes68k_time_t *now) {
    memset(e, 0, sizeof(*e));
    e->open = true;
    e->d    = (jes68k_date_t){ .year = 2027u, .month = 1u, .day = 1u };
    if (now) {
        e->was_set = true;
        e->zone    = now->zone;
        jes68k_date_from_unix(jes68k_time_local(now), &e->d);
    }
}

static void change_zone(jes68k_clock_edit_t *e, int32_t by) {
    int32_t z = e->zone + by;
    if (z < JES68K_ZONE_MIN || z > JES68K_ZONE_MAX) return;
    /* What the clock counts stays, so what it shows moves. Not if the user has just told us what it should show. */
    if (e->was_set && !e->by_hand) jes68k_date_from_unix(jes68k_date_to_unix(&e->d) + (uint32_t)(60 * by), &e->d);
    e->zone = (int16_t)z;
}

static void go_to(jes68k_clock_edit_t *e, uint32_t field) {
    if (e->by_hand) e->d = possible(e->d);
    e->field = (uint8_t)(field % F_COUNT);
    e->typed = 0u;
}

jes68k_edit_result_t jes68k_clock_edit_key(jes68k_clock_edit_t *e, int key) {
    const bool     zone = e->field == F_ZONE_H || e->field == F_ZONE_M;
    const uint32_t v    = get(&e->d, e->field);
    if (key == '\r' || key == '\n') return JES68K_EDIT_SAVE;
    if (key == 't' || key == 'T' || key == 0x08 || key == 0x7F) return JES68K_EDIT_BACK;
    if (key == JES68K_KEY_RIGHT) { go_to(e, e->field + 1u); return JES68K_EDIT_REDRAW; }
    if (key == JES68K_KEY_LEFT)  { go_to(e, e->field + F_COUNT - 1u); return JES68K_EDIT_REDRAW; }
    if (key == JES68K_KEY_UP || key == JES68K_KEY_DOWN) {
        if (zone) {
            change_zone(e, (key == JES68K_KEY_UP ? 1 : -1) * (e->field == F_ZONE_H ? 60 : 15));
        } else {
            uint32_t min, max;
            limits(&e->d, e->field, &min, &max);
            e->by_hand = true;
            put(&e->d, e->field, key == JES68K_KEY_UP ? (v >= max ? min : v + 1u) : (v <= min ? max : v - 1u));
            go_to(e, e->field);
        }
        return JES68K_EDIT_REDRAW;
    }
    if (key >= '0' && key <= '9' && !zone) {
        const uint8_t digits = e->field == F_YEAR ? 4u : 2u;
        e->by_hand = true;
        put(&e->d, e->field, (e->typed ? v * 10u : 0u) + (uint32_t)(key - '0'));
        if (++e->typed == digits) go_to(e, e->field == F_MINUTE ? F_MINUTE : e->field + 1u);
        return JES68K_EDIT_REDRAW;
    }
    return JES68K_EDIT_NONE;
}

void jes68k_clock_edit_result(const jes68k_clock_edit_t *e, jes68k_time_t *t, bool *only_zone) {
    const jes68k_date_t d = possible(e->d);
    t->zone    = e->zone;
    t->utc     = jes68k_date_to_unix(&d) - (uint32_t)(60 * (int32_t)e->zone);
    *only_zone = e->was_set && !e->by_hand;
}

const char *jes68k_clock_edit_line(const jes68k_clock_edit_t *e, uint32_t n, char *buf, uint32_t cap) {
    static const char day[7][10] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
    static const char on[] = "\x1B[7m", off[] = "\x1B[0m";
#define F(f) (e->field == (f) ? on : ""), (e->field == (f) ? off : "")
    const unsigned away = (unsigned)(e->zone < 0 ? -e->zone : e->zone);
    char val[24];
    switch (n) {
    case 0: return "\x1B[1;32m  Set the clock\x1B[0m\r\n";
    case 1: return "\r\n";
    case 2: {
        const char *h[2] = { F(F_ZONE_H) }, *m[2] = { F(F_ZONE_M) };
        snprintf(buf, cap, "    Time zone   UTC %s%c%02u%s : %s%02u%s\r\n", h[0], e->zone < 0 ? '-' : '+', away / 60u, h[1], m[0], away % 60u, m[1]);
        return buf;
    }
    case 3: {
        const char *y[2] = { F(F_YEAR) }, *m[2] = { F(F_MONTH) }, *d[2] = { F(F_DAY) };
        jes68k_date_t p = possible(e->d);
        jes68k_date_from_unix(jes68k_date_to_unix(&p), &p);
        snprintf(val, sizeof(val), "%04u", (unsigned)e->d.year);
        snprintf(buf, cap, "    Date        %s%s%s - %s%02u%s - %s%02u%s   %s\r\n", y[0], val, y[1], m[0], (unsigned)e->d.month, m[1], d[0], (unsigned)e->d.day, d[1], day[p.weekday]);
        return buf;
    }
    case 4: {
        const char *h[2] = { F(F_HOUR) }, *m[2] = { F(F_MINUTE) };
        snprintf(buf, cap, "    Time        %s%02u%s : %s%02u%s\r\n", h[0], (unsigned)e->d.hour, h[1], m[0], (unsigned)e->d.minute, m[1]);
        return buf;
    }
    case 5: return "\r\n";
    case 6: return "  Left/Right = next field | Up/Down = change it, or type the digits\r\n";
    case 7: return "  Enter/Start = set | T/X = back without a change\r\n";
    case 8: return "\r\n";
    case 9: return "  Summer time: change the zone by one hour, twice a year.\r\n";
    default: return NULL;
    }
#undef F
}
