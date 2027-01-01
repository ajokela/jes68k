#ifndef JES68K_HID_KBD_H
#define JES68K_HID_KBD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * JES-68K — USB HID Boot-Protocol Keyboard -> VT100/ANSI Stream Decoder
 * Runs on RP2350B (U_RP) PIO-USB Host (J_USBA via FE1.1s hub) and streams
 * translated ASCII + VT100 escape sequences over IPC_UART_RX into the ECP5
 * Goldfish TTY (gftty @ 0xFF00_8000) so stock NetBSD/virt68k works natively
 * on an HDMI monitor + USB keyboard with zero serial cable.
 */

typedef struct {
    uint8_t prev_keys[6];
    bool    caps_lock;
} jes68k_hid_kbd_t;

void jes68k_hid_kbd_init(jes68k_hid_kbd_t *kbd);

/*
 * Translate an 8-byte USB HID Boot Keyboard report:
 *   report[0]    = modifier bitmask (Ctrl/Shift/Alt/GUI)
 *   report[1]    = reserved
 *   report[2..7] = up to 6 simultaneous HID usage codes
 * Emits newly pressed key bytes (ASCII or ANSI ESC[...] sequences) into out[].
 * Returns number of bytes written (0..out_cap).
 */
size_t jes68k_hid_kbd_process_report(
    jes68k_hid_kbd_t *kbd,
    const uint8_t    report[8],
    uint8_t         *out,
    size_t           out_cap
);

/* USB HID keyboard usage -> Linux key code (input-event-codes.h), 0 if unknown */
uint16_t jes68k_hid_to_evdev(uint8_t hid_usage);

#endif /* JES68K_HID_KBD_H */
