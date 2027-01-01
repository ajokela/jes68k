#include "jes68k_hotkey.h"

#include <string.h>

#define KEY_HOME    0x4Au
#define MODS_CTRL   0x11u /* left and right */
#define MODS_ALT    0x44u

bool jes68k_debounce(jes68k_debounce_t *d, uint32_t now_ms, bool raw, uint32_t hold_ms) {
    if (raw != d->raw) {
        d->raw      = raw;
        d->since_ms = now_ms;
    }
    if (d->raw == d->stable || now_ms - d->since_ms < hold_ms) return false;
    d->stable = d->raw;
    return true;
}

void jes68k_hotkey_init(jes68k_hotkey_t *hk) { memset(hk, 0, sizeof(*hk)); }

void jes68k_hotkey_filter_kbd(jes68k_hotkey_t *hk, uint32_t now_ms, const uint8_t in[8], uint8_t out[8]) {
    bool home = false, any = (in[0] != 0u);
    memcpy(out, in, 8u);
    for (uint32_t i = 2u; i < 8u; i++) {
        home = home || in[i] == KEY_HOME;
        any  = any  || in[i] != 0u;
    }
    bool chord = home && (in[0] & MODS_CTRL) != 0u && (in[0] & MODS_ALT) != 0u;

    if (hk->swallow) {
        memset(out, 0, 8u);
        hk->swallow = any;
        return;
    }
    if (chord && !hk->kbd_hold) hk->kbd_since_ms = now_ms;
    hk->kbd_hold  = chord;
    hk->hide_home = home && (hk->hide_home || chord);
    for (uint32_t i = 2u; i < 8u; i++) {
        if (hk->hide_home && out[i] == KEY_HOME) out[i] = 0u;
    }
}

void jes68k_hotkey_pad(jes68k_hotkey_t *hk, uint32_t now_ms, uint8_t player, uint16_t raw_mask) {
    const uint32_t p = player & 1u;
    if (raw_mask != JES68K_PAD_HOME && raw_mask != (JES68K_PAD_START | JES68K_PAD_MODE)) {
        hk->pad[p].ready = true;
        hk->pad[p].hold  = false;
    } else if (hk->pad[p].ready && !hk->pad[p].hold) {
        hk->pad[p].hold     = true;
        hk->pad[p].since_ms = now_ms;
    }
}

bool jes68k_hotkey_poll(jes68k_hotkey_t *hk, uint32_t now_ms, bool button_down) {
    bool fire = jes68k_debounce(&hk->button, now_ms, button_down, JES68K_HOTKEY_BUTTON_MS) && hk->button.stable;
    if (hk->kbd_hold && now_ms - hk->kbd_since_ms >= JES68K_HOTKEY_KBD_MS) {
        hk->kbd_hold  = false;
        hk->hide_home = false;
        hk->swallow   = true;
        fire = true;
    }
    for (uint32_t p = 0u; p < 2u; p++) {
        if (hk->pad[p].hold && now_ms - hk->pad[p].since_ms >= JES68K_HOTKEY_PAD_MS) {
            hk->pad[p].hold  = false;
            hk->pad[p].ready = false; /* not again before it was let go */
            fire = true;
        }
    }
    return fire;
}
