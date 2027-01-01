/*
 * JES-68K — graphics screen and keyboard/mouse queue at 0xFF00_A000
 *
 * Same registers and rules as rtl/jes68k_video_input.v: a 640x480 picture of 0x00RRGGBB words that is read
 * straight from SDRAM, and a queue of events {type[31:28], code[27:16], value[15:0]} with Linux numbers.
 *
 * On the board the RP2350B fills the queue from USB and Bluetooth. Here the browser page does. It knows where
 * its pointer is, a mouse only tells how far it moved: jes68k_input_pointer() turns one into the other.
 */
#include "jes68k_emu.h"

#include <string.h>

#define EVT_REL       2u
#define EVT_BTN_LEFT  0x1110u /* type 1, code 0x110; right follows */
#define EVT_MOVE_MAX  384u    /* movement may fill three quarters of the queue */

void jes68k_input_event(jes68k_emu_t *emu, uint32_t ev) {
    jes68k_jdev_t *d = &emu->jdev;
    const uint32_t type = ev >> 28;
    if (type == EVT_REL && d->evt_cnt >= EVT_MOVE_MAX) return;
    if (type == 0u && !d->report_open) return;
    d->report_open = type != 0u;
    if (d->evt_cnt >= JES68K_EVT_MAX) {
        d->evt_lost = true;
        return;
    }
    d->evt[(d->evt_head + d->evt_cnt++) % JES68K_EVT_MAX] = ev;
}

void jes68k_input_key(jes68k_emu_t *emu, uint16_t evdev_code, bool pressed) {
    jes68k_input_event(emu, 0x10000000u | ((uint32_t)(evdev_code & 0xFFFu) << 16) | (pressed ? 1u : 0u));
    jes68k_input_event(emu, 0u);
}

/* Reports that would not fit wait here, so that none of their movement is lost */
static void deliver_pointer(jes68k_emu_t *emu) {
    jes68k_jdev_t *d = &emu->jdev;
    while (d->ptr_cnt > 0u && d->evt_cnt + 5u <= EVT_MOVE_MAX) {
        const jes68k_ptr_t p = d->ptr[d->ptr_head];
        d->ptr_head = (d->ptr_head + 1u) % JES68K_PTR_MAX;
        d->ptr_cnt--;
        if (p.x != d->at.x) jes68k_input_event(emu, 0x20000000u | (uint16_t)(p.x - d->at.x));
        if (p.y != d->at.y) jes68k_input_event(emu, 0x20010000u | (uint16_t)(p.y - d->at.y));
        for (uint32_t b = 0u; b < 2u; b++) {
            if (((p.buttons ^ d->at.buttons) >> b) & 1u) {
                jes68k_input_event(emu, ((EVT_BTN_LEFT + b) << 16) | ((p.buttons >> b) & 1u));
            }
        }
        jes68k_input_event(emu, 0u);
        d->at = p;
    }
}

void jes68k_input_pointer(jes68k_emu_t *emu, int px, int py, uint8_t buttons) {
    jes68k_jdev_t *d = &emu->jdev;
    if (px < 0) px = 0;
    if (py < 0) py = 0;
    if (px >= (int)JES68K_EMU_FB_W) px = (int)JES68K_EMU_FB_W - 1;
    if (py >= (int)JES68K_EMU_FB_H) py = (int)JES68K_EMU_FB_H - 1;
    jes68k_ptr_t *last = d->ptr_cnt ? &d->ptr[(d->ptr_head + d->ptr_cnt - 1u) % JES68K_PTR_MAX] : NULL;
    const uint8_t before = last ? last->buttons : d->at.buttons;
    const jes68k_ptr_t now = { .x = (int16_t)px, .y = (int16_t)py, .buttons = buttons, .click = buttons != before };
    if (last && !last->click && !now.click) {
        *last = now; /* a waiting plain move is replaced; clicks keep their own position */
    } else {
        if (d->ptr_cnt >= JES68K_PTR_MAX) return;
        d->ptr[(d->ptr_head + d->ptr_cnt) % JES68K_PTR_MAX] = now;
        d->ptr_cnt++;
    }
    d->newest = now;
    d->moved  = true;
    deliver_pointer(emu);
}

void jes68k_jdev_reset(jes68k_emu_t *emu) {
    memset(&emu->jdev, 0, sizeof(emu->jdev));
    emu->jdev.at = (jes68k_ptr_t){ .x = JES68K_EMU_FB_W / 2, .y = JES68K_EMU_FB_H / 2 };
}

void jes68k_jdev_frame(jes68k_emu_t *emu) {
    emu->jdev.frames++;
    deliver_pointer(emu);
}

bool jes68k_jdev_render(const jes68k_emu_t *emu, uint32_t *fb_rgba) {
    const jes68k_jdev_t *d = &emu->jdev;
    if (!d->on) return false;
    for (uint32_t i = 0u; i < JES68K_EMU_FB_W * JES68K_EMU_FB_H; i++) {
        const uint8_t *p = emu->ram + ((d->base + i * 4u) & (JES68K_EMU_RAM_SIZE - 1u)); /* wraps like the address lines */
        fb_rgba[i] = 0xFF000000u | ((uint32_t)p[3] << 16) | ((uint32_t)p[2] << 8) | p[1];
    }
    return true;
}

uint32_t jes68k_jdev_read(const jes68k_emu_t *emu, uint32_t off) {
    const jes68k_jdev_t *d = &emu->jdev;
    switch (off & 0x1FCu) {
        case 0x00u: return 0x4A464231u; /* "JFB1" */
        case 0x04u: return d->on ? 1u : 0u;
        case 0x08u: return d->base;
        case 0x0Cu: return (JES68K_EMU_FB_W << 16) | JES68K_EMU_FB_H;
        case 0x10u: return (uint32_t)d->frames << 16;
        case 0x20u: return 0x4A494E31u; /* "JIN1" */
        case 0x24u: return (d->evt_lost ? 0x80000000u : 0u) | d->evt_cnt;
        case 0x28u: return d->evt_cnt ? d->evt[d->evt_head] : 0xFFFFFFFFu;
        default:    return 0u;
    }
}

void jes68k_jdev_write(jes68k_emu_t *emu, uint32_t off, uint32_t val) {
    jes68k_jdev_t *d = &emu->jdev;
    switch (off & 0x1FCu) {
        case 0x04u: d->on = (val & 1u) != 0u; break;
        case 0x08u: d->base = val & (JES68K_EMU_RAM_SIZE - 1u) & ~0x7Fu; break;
        case 0x24u: /* a driver that empties the queue starts with its pointer in the middle and no button held */
            d->evt_cnt     = 0u;
            d->evt_lost    = false;
            d->report_open = false;
            d->ptr_cnt     = 0u;
            d->at          = (jes68k_ptr_t){ .x = JES68K_EMU_FB_W / 2, .y = JES68K_EMU_FB_H / 2 };
            if (d->moved) { /* tell it where the visitor's pointer is by now */
                d->ptr[d->ptr_head] = d->newest;
                d->ptr_cnt = 1u;
            }
            break;
        case 0x28u:
            if (d->evt_cnt > 0u) {
                d->evt_head = (d->evt_head + 1u) % JES68K_EVT_MAX;
                d->evt_cnt--;
            }
            break;
        default: break;
    }
}
