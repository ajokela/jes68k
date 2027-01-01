#ifndef JES16_RTC_H
#define JES16_RTC_H

#include "jes16_hw.h"

/*
 * U_RTC, the clock with its coin battery (Micro Crystal RV-3028-C7), over rtc_read and rtc_write of the HAL.
 *
 * It counts seconds since 1970 in UTC. The time zone lies in its two bytes of user RAM, so it is lost exactly when the time
 * is. Out of the factory its battery switch is off: jes16_rtc_start() turns it on, once and for all.
 */
typedef struct {
    uint32_t utc;                          /* seconds since 1970 */
    int16_t  zone;                         /* minutes east of UTC, in steps of 15 */
} jes16_time_t;

typedef struct {
    uint16_t year;                         /* 1970 to 2105 */
    uint8_t  month, day;                   /* from 1 */
    uint8_t  hour, minute, second;
    uint8_t  weekday;                      /* 0 = Sunday; jes16_date_to_unix() does not look at it */
} jes16_date_t;

#define JES16_RTC_OK           0
#define JES16_RTC_NO_CHIP     (-1)         /* does not answer */
#define JES16_RTC_NOT_SET     (-2)         /* its battery was empty or missing, or nobody has set it yet */
#define JES16_RTC_NO_BATTERY  (-3)         /* the time is right, but the battery switch is off: it won't survive a power cut */

#define JES16_RTC_FIRST_YEAR  2024u        /* years that can be set */
#define JES16_RTC_LAST_YEAR   2099u
#define JES16_ZONE_MIN        (-12 * 60)
#define JES16_ZONE_MAX        (14 * 60)

/* After power-on: battery switch on, clock output off. Writes the chip's EEPROM only if something is different.
 * JES16_RTC_OK, _NO_CHIP or _NO_BATTERY (the settings do not stay) */
int  jes16_rtc_start(const jes16_sys_hal_t *hal);

/* *t is only valid with JES16_RTC_OK and JES16_RTC_NO_BATTERY */
int  jes16_rtc_get(const jes16_sys_hal_t *hal, jes16_time_t *t);
/* The second begins now */
int  jes16_rtc_set(const jes16_sys_hal_t *hal, const jes16_time_t *t);
/* Another time zone, for example for summer time; the clock goes on undisturbed */
int  jes16_rtc_set_zone(const jes16_sys_hal_t *hal, int16_t zone);

void     jes16_date_from_unix(uint32_t s, jes16_date_t *d);
uint32_t jes16_date_to_unix(const jes16_date_t *d);
uint8_t  jes16_days_in_month(uint16_t year, uint8_t month);
/* Seconds since 1970 as a clock on the wall counts them */
uint32_t jes16_time_local(const jes16_time_t *t);
/* "Tue 29 Dec 2026, 21:45 (UTC-06:00)" */
void     jes16_time_text(const jes16_time_t *t, char *out, uint32_t cap);

#endif /* JES16_RTC_H */
