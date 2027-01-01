#ifndef JES16_CLOCK_EDIT_H
#define JES16_CLOCK_EDIT_H

#include "jes16_rtc.h"

/* The boot menu's page "Set the clock": fields for time zone, date and time. It knows neither the chip nor the screen. */
typedef enum { JES16_KEY_UP = 256, JES16_KEY_DOWN, JES16_KEY_LEFT, JES16_KEY_RIGHT } jes16_key_t; /* below 256: characters */

typedef enum { JES16_EDIT_NONE, JES16_EDIT_REDRAW, JES16_EDIT_SAVE, JES16_EDIT_BACK } jes16_edit_result_t;

typedef struct {
    bool         open;
    bool         by_hand;      /* date or time were changed; else only the zone counts, and the clock is not touched */
    bool         was_set;
    uint8_t      field;
    uint8_t      typed;        /* digits typed into this field so far */
    jes16_date_t d;            /* local; may be impossible while it is being typed */
    int16_t      zone;
} jes16_clock_edit_t;

void jes16_clock_edit_open(jes16_clock_edit_t *e, const jes16_time_t *now); /* NULL = it has never been set */
jes16_edit_result_t jes16_clock_edit_key(jes16_clock_edit_t *e, int key);
/* What was set; the second begins now. *only_zone = the time was left alone */
void jes16_clock_edit_result(const jes16_clock_edit_t *e, jes16_time_t *t, bool *only_zone);
/* Line n of the page, from 0; NULL behind the last one */
const char *jes16_clock_edit_line(const jes16_clock_edit_t *e, uint32_t n, char *buf, uint32_t cap);

#endif /* JES16_CLOCK_EDIT_H */
