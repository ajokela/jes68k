#ifndef DG64_DOCK_H
#define DG64_DOCK_H

#include "dg64_hw.h"
#include "jecd_protocol.h"

/*
 * JECD command handler of the dock, without any hardware or USB in it: main_pico.c feeds it, and so do the tests,
 * which also connect it to the console's client (rp2350_sysctrl/src/jes68k_dock.c).
 */

#define DG64_IDLE_OFF_MS       5000u /* 5 V off when the host stops asking without a POWER_OFF */
#define DG64_PARTIAL_FRAME_MS   100u /* half a frame that never got its rest */

typedef void (*dg64_send_fn)(void *ctx, const uint8_t *frame, uint32_t len);

typedef struct {
    dg64_reader_t    reader;
    dg64_cart_info_t cart;      /* valid while reader.session_open */
    dg64_send_fn     send;
    void            *send_ctx;
    uint32_t         rx_ms;     /* time of the last byte */
    uint32_t         use_ms;    /* time of the last command that needs the slot */
    jecd_rx_t        rx;
    uint8_t          chunk[JECD_MAX_PAYLOAD];
    uint8_t          frame[JECD_FRAME_MAX];
} dg64_dock_t;

void dg64_dock_init(dg64_dock_t *d, const dg64_hal_t *hal, dg64_send_fn send, void *send_ctx);
void dg64_dock_receive(dg64_dock_t *d, const uint8_t *data, uint32_t len, uint32_t now_ms);

/* Call it all the time: switches the slot off when the cartridge is pulled, on overload, when the ACTION button
 * is pressed, when the host is gone, and when the host has asked nothing for DG64_IDLE_OFF_MS. */
void dg64_dock_poll(dg64_dock_t *d, uint32_t now_ms, bool action_pressed, bool host_connected);

#endif /* DG64_DOCK_H */
