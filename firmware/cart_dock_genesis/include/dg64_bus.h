#ifndef DG64_BUS_H
#define DG64_BUS_H

#include "dg64_hw.h"

/*
 * Cartridge slot of the JES-DG64 at pin level: supply sequence and bus cycles. It only uses the five functions below,
 * so tests/test_dock_bus.c can run it against a model of the slot.
 */
void dg64_pin_put(uint32_t pin, bool high);
bool dg64_pin_get(uint32_t pin);
void dg64_pin_out(uint32_t pin, bool out); /* true = output, false = input */
void dg64_wait_ms(uint32_t ms);
void dg64_wait_cycles(uint32_t cycles);    /* at 150 MHz */

#define DG64_SOFT_START_MS  15u   /* AP2171 soft start + 22 uF on +5V_CART */
#define DG64_DISCHARGE_MS   50u   /* the switch has no discharge transistor: the cartridge itself empties the 22 uF */

/* Outputs to their safe levels: 5 V off, level shifters and latches off, strobes high */
void              dg64_bus_init_pins(void);
const dg64_hal_t *dg64_bus_hal(void);

#endif /* DG64_BUS_H */
