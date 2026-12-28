#ifndef JES16_HOTKEY_H
#define JES16_HOTKEY_H

#include "jes16_bt.h"
#include <stdbool.h>
#include <stdint.h>

/*
 * How the user asks for the boot menu while a system runs. No hardware and no clock in here, the caller gives the time.
 *   - Ctrl+Alt+Home held for 1 s. Home is not passed on to the system while Ctrl and Alt are down.
 *   - Home/Guide button of a gamepad held for 2 s, or Start + Mode/Select on pads without one.
 *   - Front button SW_MODE.
 */
#define JES16_HOTKEY_KBD_MS     1000u
#define JES16_HOTKEY_PAD_MS     2000u
#define JES16_HOTKEY_BUTTON_MS    30u

typedef struct {
    bool     stable;   /* the state that counts */
    bool     raw;
    uint32_t since_ms;
} jes16_debounce_t;

typedef struct {
    bool     kbd_hold;      /* Ctrl+Alt+Home is down */
    bool     hide_home;     /* Home was pressed as part of the chord: hidden until it is up */
    bool     swallow;       /* the chord has opened the menu: hide everything until all keys are up */
    uint32_t kbd_since_ms;
    struct {
        bool     ready;     /* seen without the combination, so a pad that is decoded wrongly can't hold it for ever */
        bool     hold;
        uint32_t since_ms;
    } pad[2];
    jes16_debounce_t button;
} jes16_hotkey_t;

/* true when the stable state has changed */
bool jes16_debounce(jes16_debounce_t *d, uint32_t now_ms, bool raw, uint32_t hold_ms);

void jes16_hotkey_init(jes16_hotkey_t *hk);

/* Every keyboard report goes through here: in = what the keyboard sends, out = what the system gets */
void jes16_hotkey_filter_kbd(jes16_hotkey_t *hk, uint32_t now_ms, const uint8_t in[8], uint8_t out[8]);

/* Every gamepad state, with JES16_PAD_HOME still in it */
void jes16_hotkey_pad(jes16_hotkey_t *hk, uint32_t now_ms, uint8_t player, uint16_t raw_mask);

/* Call it all the time. true = open the menu now; then jes16_bt_release_keys() lets go of Ctrl and Alt in the system. */
bool jes16_hotkey_poll(jes16_hotkey_t *hk, uint32_t now_ms, bool button_down);

#endif /* JES16_HOTKEY_H */
