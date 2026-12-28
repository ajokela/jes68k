/*
 * JES-DG64 Rev 0.1 — Sega Genesis 64-Pin USB-C Cartridge Dock Pico SDK Main
 * Drives physical U4 (RP2350B QFN-80) on jes_dg64_cart_dock.kicad_pcb.
 * Only GPIO, time and USB are here; the slot is in dg64_bus.c, the commands are in dg64_dock.c.
 */
#include "dg64_bus.h"
#include "dg64_dock.h"

#include "pico/stdlib.h"
#include "hardware/gpio.h"
#include "tusb.h"

void dg64_pin_put(uint32_t pin, bool high)  { gpio_put(pin, high); }
bool dg64_pin_get(uint32_t pin)             { return gpio_get(pin); }
void dg64_pin_out(uint32_t pin, bool out)   { gpio_set_dir(pin, out); }
void dg64_wait_ms(uint32_t ms)              { sleep_ms(ms); }
void dg64_wait_cycles(uint32_t cycles)      { busy_wait_at_least_cycles(cycles); }

static dg64_dock_t g_dock; /* over 3 KB of buffers: too much for the 2 KB stack */

/* A whole frame or nothing: half a frame would only cost the host a timeout more */
static void usb_send(void *ctx, const uint8_t *frame, uint32_t len) {
    (void)ctx;
    if (!tud_cdc_connected() || tud_cdc_write_available() < len) return;
    tud_cdc_write(frame, len);
    tud_cdc_write_flush();
}

int main(void) {
    for (uint32_t pin = 0; pin <= DG64_PIN_LED_ERR; pin++) gpio_init(pin);
    for (uint32_t i = 0; i < 16u; i++) gpio_init(DG64_PIN_D_BASE + i);
    gpio_pull_up(DG64_PIN_CART_N);
    gpio_pull_up(DG64_PIN_DTACK_N);
    gpio_pull_up(DG64_PIN_CART_FAULT_N);
    gpio_pull_up(DG64_PIN_BTN_ACTION_N);
    dg64_bus_init_pins();
    dg64_dock_init(&g_dock, dg64_bus_hal(), usb_send, NULL);

    tud_init(0);
    while (true) {
        tud_task();
        uint32_t now = to_ms_since_boot(get_absolute_time());
        dg64_dock_poll(&g_dock, now, !gpio_get(DG64_PIN_BTN_ACTION_N), tud_cdc_connected());
        if (tud_cdc_available()) {
            uint8_t buf[64];
            uint32_t n = tud_cdc_read(buf, sizeof(buf));
            dg64_dock_receive(&g_dock, buf, n, now);
        }
    }
    return 0;
}
