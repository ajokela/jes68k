#ifndef JES68K_RTC_H
#define JES68K_RTC_H

#include "jes68k_hw.h"

/*
 * U_RTC, the clock with its coin battery (Micro Crystal RV-3028-C7), over rtc_read and rtc_write of the HAL.
 *
 * It counts seconds since 1970 in UTC. The time zone lies in its two bytes of user RAM, so it is lost exactly when the time
 * is. Out of the factory its battery switch is off: jes68k_rtc_start() turns it on, once and for all.
 */
typedef struct {
    uint32_t utc;                          /* seconds since 1970 */
    int16_t  zone;                         /* minutes east of UTC, in steps of 15 */
} jes68k_time_t;

typedef struct {
    uint16_t year;                         /* 1970 to 2105 */
    uint8_t  month, day;                   /* from 1 */
    uint8_t  hour, minute, second;
    uint8_t  weekday;                      /* 0 = Sunday; jes68k_date_to_unix() does not look at it */
} jes68k_date_t;

#define JES68K_RTC_OK           0
#define JES68K_RTC_NO_CHIP     (-1)         /* does not answer */
#define JES68K_RTC_NOT_SET     (-2)         /* its battery was empty or missing, or nobody has set it yet */
#define JES68K_RTC_NO_BATTERY  (-3)         /* the time is right, but the battery switch is off: it won't survive a power cut */

#define JES68K_RTC_FIRST_YEAR  2024u        /* years that can be set */
#define JES68K_RTC_LAST_YEAR   2099u
#define JES68K_ZONE_MIN        (-12 * 60)
#define JES68K_ZONE_MAX        (14 * 60)

/* After power-on: battery switch on, clock output off. Writes the chip's EEPROM only if something is different.
 * JES68K_RTC_OK, _NO_CHIP or _NO_BATTERY (the settings do not stay) */
int  jes68k_rtc_start(const jes68k_sys_hal_t *hal);

/* *t is only valid with JES68K_RTC_OK and JES68K_RTC_NO_BATTERY */
int  jes68k_rtc_get(const jes68k_sys_hal_t *hal, jes68k_time_t *t);
/* The second begins now */
int  jes68k_rtc_set(const jes68k_sys_hal_t *hal, const jes68k_time_t *t);
/* Another time zone, for example for summer time; the clock goes on undisturbed */
int  jes68k_rtc_set_zone(const jes68k_sys_hal_t *hal, int16_t zone);

void     jes68k_date_from_unix(uint32_t s, jes68k_date_t *d);
uint32_t jes68k_date_to_unix(const jes68k_date_t *d);
uint8_t  jes68k_days_in_month(uint16_t year, uint8_t month);
/* Seconds since 1970 as a clock on the wall counts them */
uint32_t jes68k_time_local(const jes68k_time_t *t);
/* "Tue 29 Dec 2026, 21:45 (UTC-06:00)" */
void     jes68k_time_text(const jes68k_time_t *t, char *out, uint32_t cap);

#endif /* JES68K_RTC_H */
