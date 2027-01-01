#ifndef JES68K_CLOCK_EDIT_H
#define JES68K_CLOCK_EDIT_H

#include "jes68k_rtc.h"

/* The boot menu's page "Set the clock": fields for time zone, date and time. It knows neither the chip nor the screen. */
typedef enum { JES68K_KEY_UP = 256, JES68K_KEY_DOWN, JES68K_KEY_LEFT, JES68K_KEY_RIGHT } jes68k_key_t; /* below 256: characters */

typedef enum { JES68K_EDIT_NONE, JES68K_EDIT_REDRAW, JES68K_EDIT_SAVE, JES68K_EDIT_BACK } jes68k_edit_result_t;

typedef struct {
    bool         open;
    bool         by_hand;      /* date or time were changed; else only the zone counts, and the clock is not touched */
    bool         was_set;
    uint8_t      field;
    uint8_t      typed;        /* digits typed into this field so far */
    jes68k_date_t d;            /* local; may be impossible while it is being typed */
    int16_t      zone;
} jes68k_clock_edit_t;

void jes68k_clock_edit_open(jes68k_clock_edit_t *e, const jes68k_time_t *now); /* NULL = it has never been set */
jes68k_edit_result_t jes68k_clock_edit_key(jes68k_clock_edit_t *e, int key);
/* What was set; the second begins now. *only_zone = the time was left alone */
void jes68k_clock_edit_result(const jes68k_clock_edit_t *e, jes68k_time_t *t, bool *only_zone);
/* Line n of the page, from 0; NULL behind the last one */
const char *jes68k_clock_edit_line(const jes68k_clock_edit_t *e, uint32_t n, char *buf, uint32_t cap);

#endif /* JES68K_CLOCK_EDIT_H */
