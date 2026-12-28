/*
 * JES-16 (jes68k) — graphics screen and keyboard/mouse queue at 0xFF00_A000
 *
 * Same registers and rules as rtl/jes16_video_input.v: a 640x480 picture of 0x00RRGGBB words that is read
 * straight from SDRAM, and a queue of events {type[31:28], code[27:16], value[15:0]} with Linux numbers.
 *
 * On the board the RP2350B fills the queue from USB and Bluetooth. Here the browser page does. It knows where
 * its pointer is, a mouse only tells how far it moved: jes16_input_pointer() turns one into the other.
 */
#include "jes16_emu.h"

#include <string.h>

#define EVT_REL       2u
#define EVT_BTN_LEFT  0x1110u /* type 1, code 0x110; right follows */
#define EVT_MOVE_MAX  384u    /* movement may fill three quarters of the queue */

void jes16_input_event(jes16_emu_t *emu, uint32_t ev) {
    jes16_jdev_t *d = &emu->jdev;
    const uint32_t type = ev >> 28;
    if (type == EVT_REL && d->evt_cnt >= EVT_MOVE_MAX) return;
    if (type == 0u && !d->report_open) return;
    d->report_open = type != 0u;
    if (d->evt_cnt >= JES16_EVT_MAX) {
        d->evt_lost = true;
        return;
    }
    d->evt[(d->evt_head + d->evt_cnt++) % JES16_EVT_MAX] = ev;
}

void jes16_input_key(jes16_emu_t *emu, uint16_t evdev_code, bool pressed) {
    jes16_input_event(emu, 0x10000000u | ((uint32_t)(evdev_code & 0xFFFu) << 16) | (pressed ? 1u : 0u));
    jes16_input_event(emu, 0u);
}

/* Reports that would not fit wait here, so that none of their movement is lost */
static void deliver_pointer(jes16_emu_t *emu) {
    jes16_jdev_t *d = &emu->jdev;
    while (d->ptr_cnt > 0u && d->evt_cnt + 5u <= EVT_MOVE_MAX) {
        const jes16_ptr_t p = d->ptr[d->ptr_head];
        d->ptr_head = (d->ptr_head + 1u) % JES16_PTR_MAX;
        d->ptr_cnt--;
        if (p.x != d->at.x) jes16_input_event(emu, 0x20000000u | (uint16_t)(p.x - d->at.x));
        if (p.y != d->at.y) jes16_input_event(emu, 0x20010000u | (uint16_t)(p.y - d->at.y));
        for (uint32_t b = 0u; b < 2u; b++) {
            if (((p.buttons ^ d->at.buttons) >> b) & 1u) {
                jes16_input_event(emu, ((EVT_BTN_LEFT + b) << 16) | ((p.buttons >> b) & 1u));
            }
        }
        jes16_input_event(emu, 0u);
        d->at = p;
    }
}

void jes16_input_pointer(jes16_emu_t *emu, int px, int py, uint8_t buttons) {
    jes16_jdev_t *d = &emu->jdev;
    if (px < 0) px = 0;
    if (py < 0) py = 0;
    if (px >= (int)JES16_EMU_FB_W) px = (int)JES16_EMU_FB_W - 1;
    if (py >= (int)JES16_EMU_FB_H) py = (int)JES16_EMU_FB_H - 1;
    jes16_ptr_t *last = d->ptr_cnt ? &d->ptr[(d->ptr_head + d->ptr_cnt - 1u) % JES16_PTR_MAX] : NULL;
    const uint8_t before = last ? last->buttons : d->at.buttons;
    const jes16_ptr_t now = { .x = (int16_t)px, .y = (int16_t)py, .buttons = buttons, .click = buttons != before };
    if (last && !last->click && !now.click) {
        *last = now; /* a waiting plain move is replaced; clicks keep their own position */
    } else {
        if (d->ptr_cnt >= JES16_PTR_MAX) return;
        d->ptr[(d->ptr_head + d->ptr_cnt) % JES16_PTR_MAX] = now;
        d->ptr_cnt++;
    }
    d->newest = now;
    d->moved  = true;
    deliver_pointer(emu);
}

void jes16_jdev_reset(jes16_emu_t *emu) {
    memset(&emu->jdev, 0, sizeof(emu->jdev));
    emu->jdev.at = (jes16_ptr_t){ .x = JES16_EMU_FB_W / 2, .y = JES16_EMU_FB_H / 2 };
}

void jes16_jdev_frame(jes16_emu_t *emu) {
    emu->jdev.frames++;
    deliver_pointer(emu);
}

bool jes16_jdev_render(const jes16_emu_t *emu, uint32_t *fb_rgba) {
    const jes16_jdev_t *d = &emu->jdev;
    if (!d->on) return false;
    for (uint32_t i = 0u; i < JES16_EMU_FB_W * JES16_EMU_FB_H; i++) {
        const uint8_t *p = emu->ram + ((d->base + i * 4u) & (JES16_EMU_RAM_SIZE - 1u)); /* wraps like the address lines */
        fb_rgba[i] = 0xFF000000u | ((uint32_t)p[3] << 16) | ((uint32_t)p[2] << 8) | p[1];
    }
    return true;
}

uint32_t jes16_jdev_read(const jes16_emu_t *emu, uint32_t off) {
    const jes16_jdev_t *d = &emu->jdev;
    switch (off & 0x1FCu) {
        case 0x00u: return 0x4A464231u; /* "JFB1" */
        case 0x04u: return d->on ? 1u : 0u;
        case 0x08u: return d->base;
        case 0x0Cu: return (JES16_EMU_FB_W << 16) | JES16_EMU_FB_H;
        case 0x10u: return (uint32_t)d->frames << 16;
        case 0x20u: return 0x4A494E31u; /* "JIN1" */
        case 0x24u: return (d->evt_lost ? 0x80000000u : 0u) | d->evt_cnt;
        case 0x28u: return d->evt_cnt ? d->evt[d->evt_head] : 0xFFFFFFFFu;
        default:    return 0u;
    }
}

void jes16_jdev_write(jes16_emu_t *emu, uint32_t off, uint32_t val) {
    jes16_jdev_t *d = &emu->jdev;
    switch (off & 0x1FCu) {
        case 0x04u: d->on = (val & 1u) != 0u; break;
        case 0x08u: d->base = val & (JES16_EMU_RAM_SIZE - 1u) & ~0x7Fu; break;
        case 0x24u: /* a driver that empties the queue starts with its pointer in the middle and no button held */
            d->evt_cnt     = 0u;
            d->evt_lost    = false;
            d->report_open = false;
            d->ptr_cnt     = 0u;
            d->at          = (jes16_ptr_t){ .x = JES16_EMU_FB_W / 2, .y = JES16_EMU_FB_H / 2 };
            if (d->moved) { /* tell it where the visitor's pointer is by now */
                d->ptr[d->ptr_head] = d->newest;
                d->ptr_cnt = 1u;
            }
            break;
        case 0x28u:
            if (d->evt_cnt > 0u) {
                d->evt_head = (d->evt_head + 1u) % JES16_EVT_MAX;
                d->evt_cnt--;
            }
            break;
        default: break;
    }
}
