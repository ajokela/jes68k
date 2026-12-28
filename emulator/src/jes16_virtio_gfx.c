/*
 * JES-16 (jes68k) — VirtIO graphics card, keyboard and tablet for Win311-030
 *
 * EMULATOR ONLY: the board's FPGA (rtl/) has VirtIO disk and network, but none of these three devices yet.
 * They answer only after jes16_emu_load_win311(); every other system keeps seeing empty slots.
 *
 *   slot 3 (0xFF01_0600)  virtio-gpu    one 2D picture, one screen
 *   slot 4 (0xFF01_0800)  virtio-input  keyboard, evdev key codes
 *   slot 5 (0xFF01_0A00)  virtio-input  tablet, absolute 0..32767
 */
#include "jes16_virtq.h"

#include <stdlib.h>
#include <string.h>

#define VIRTIO_DEV_GPU        16u
#define VIRTIO_DEV_INPUT      18u

#define GPU_DISPLAY_INFO      0x0100u
#define GPU_CREATE_2D         0x0101u
#define GPU_SET_SCANOUT       0x0103u
#define GPU_FLUSH             0x0104u
#define GPU_TRANSFER_2D       0x0105u
#define GPU_ATTACH_BACKING    0x0106u
#define GPU_OK                0x1100u
#define GPU_OK_DISPLAY_INFO   0x1101u
#define GPU_ERR_UNSPEC        0x1200u
#define GPU_ERR_MEMORY        0x1201u
#define GPU_ERR_RESOURCE      0x1203u
#define GPU_ERR_PARAMETER     0x1205u
#define GPU_FORMAT_BGRX       2u /* bytes blue, green, red, unused */
#define GPU_FORMAT_XRGB       4u /* bytes unused, red, green, blue: a 0x00RRGGBB long as the 68030 writes it */
#define GPU_MAX_SIDE          2048u
#define GPU_HDR_LEN           24u
#define GPU_DISPLAY_INFO_LEN  (GPU_HDR_LEN + 16u * 24u) /* header + 16 screens */

#define EV_SYN                0u
#define EV_KEY                1u
#define EV_ABS                3u
#define BTN_LEFT              0x110u
#define BTN_RIGHT             0x111u

enum { DEV_GPU = 0, DEV_KBD = 1, DEV_TABLET = 2 };

static const char *const k_input_name[JES16_GFX_NDEV] = { "", "JES-68K Keyboard", "JES-68K Tablet" };

/* ---- Graphics card ------------------------------------------------------- */

static bool rect_fits(const uint32_t r[4], uint32_t w, uint32_t h) {
    return r[2] > 0u && r[3] > 0u && r[0] < w && r[1] < h && r[2] <= w - r[0] && r[3] <= h - r[1];
}

static uint32_t gpu_transfer(jes16_emu_t *emu, const uint32_t *w) {
    jes16_gpu_t *g = &emu->gfx.gpu;
    if (w[6] != g->res_id || !g->pix) return GPU_ERR_RESOURCE;
    if (!rect_fits(w, g->w, g->h) || w[5] != 0u) return GPU_ERR_PARAMETER;
    uint64_t row = (uint64_t)g->w * 4u, need = (uint64_t)w[4] + (w[3] - 1u) * row + (uint64_t)w[2] * 4u;
    if (need > g->back_len) return GPU_ERR_PARAMETER;
    for (uint32_t y = 0u; y < w[3]; y++) {
        memcpy(g->pix + ((size_t)(w[1] + y) * g->w + w[0]) * 4u,
               emu->ram + g->back_addr + w[4] + (size_t)y * row, (size_t)w[2] * 4u);
    }
    return GPU_OK;
}

static uint32_t gpu_command(jes16_emu_t *emu, uint32_t type, const uint32_t *w) {
    jes16_gpu_t *g = &emu->gfx.gpu;
    switch (type) {
        case GPU_CREATE_2D: { /* id, format, width, height */
            if (w[0] == 0u) return GPU_ERR_RESOURCE;
            if ((w[1] != GPU_FORMAT_BGRX && w[1] != GPU_FORMAT_XRGB) || w[2] == 0u || w[3] == 0u || w[2] > GPU_MAX_SIDE || w[3] > GPU_MAX_SIDE) {
                return GPU_ERR_PARAMETER;
            }
            uint8_t *pix = (uint8_t *)calloc((size_t)w[2] * w[3], 4u);
            if (!pix) return GPU_ERR_MEMORY;
            free(g->pix);
            *g = (jes16_gpu_t){ .pix = pix, .res_id = w[0], .format = w[1], .w = w[2], .h = w[3] };
            return GPU_OK;
        }
        case GPU_ATTACH_BACKING: /* id, entries, address low, high, length */
            if (w[0] != g->res_id || !g->pix) return GPU_ERR_RESOURCE;
            if (w[1] != 1u || w[3] != 0u || w[2] > JES16_EMU_RAM_SIZE || w[4] > JES16_EMU_RAM_SIZE - w[2]) {
                return GPU_ERR_PARAMETER;
            }
            g->back_addr = w[2];
            g->back_len  = w[4];
            return GPU_OK;
        case GPU_SET_SCANOUT: /* x, y, width, height, screen, id */
            if (w[5] != g->res_id || !g->pix) return GPU_ERR_RESOURCE;
            if (w[4] != 0u || !rect_fits(w, g->w, g->h)) return GPU_ERR_PARAMETER;
            memcpy(g->scan, w, sizeof(g->scan));
            g->shown = true;
            return GPU_OK;
        case GPU_TRANSFER_2D: /* x, y, width, height, offset low, high, id */
            return gpu_transfer(emu, w);
        case GPU_FLUSH: /* x, y, width, height, id: the screen is redrawn every frame anyway */
            return (w[4] == g->res_id && g->pix) ? GPU_OK : GPU_ERR_RESOURCE;
        default:
            return GPU_ERR_UNSPEC;
    }
}

bool jes16_virtio_gpu_render(const jes16_emu_t *emu, uint32_t *fb_rgba) {
    const jes16_gpu_t *g = &emu->gfx.gpu;
    if (!g->shown || !g->pix) return false;
    const bool xrgb = g->format == GPU_FORMAT_XRGB;
    const uint32_t r = xrgb ? 1u : 2u, g8 = xrgb ? 2u : 1u, b = xrgb ? 3u : 0u;
    for (uint32_t y = 0u; y < JES16_EMU_FB_H; y++) {
        const uint8_t *row = g->pix + (size_t)(g->scan[1] + y * g->scan[3] / JES16_EMU_FB_H) * g->w * 4u;
        for (uint32_t x = 0u; x < JES16_EMU_FB_W; x++) {
            const uint8_t *p = row + (size_t)(g->scan[0] + x * g->scan[2] / JES16_EMU_FB_W) * 4u;
            fb_rgba[y * JES16_EMU_FB_W + x] = 0xFF000000u | ((uint32_t)p[b] << 16) | ((uint32_t)p[g8] << 8) | p[r];
        }
    }
    return true;
}

/* ---- Queues -------------------------------------------------------------- */

static bool queue_usable(const jes16_vdev_t *d) {
    return (d->status & 0x04u) != 0u && d->q.ready && d->q.num != 0u;
}

static uint16_t queue_waiting(const jes16_emu_t *emu, const jes16_vdev_t *d) {
    return queue_usable(d) ? (uint16_t)(ram_rd_le16(emu, d->q.avail_lo + 2u) - d->q.last_avail) : 0u;
}

static uint16_t queue_pop(const jes16_emu_t *emu, jes16_virtq_t *q) {
    uint16_t slot = (uint16_t)(q->last_avail++ & (q->num - 1u));
    return ram_rd_le16(emu, q->avail_lo + 4u + (uint32_t)slot * 2u);
}

static void raise_irq(jes16_emu_t *emu, jes16_vdev_t *d) {
    d->irq_status |= 1u;
    jes16_emu_update_irqs(emu);
}

static void gpu_run_queue(jes16_emu_t *emu) {
    jes16_vdev_t *d = &emu->gfx.dev[DEV_GPU];
    uint16_t n = queue_waiting(emu, d);
    if (n == 0u) return;
    while (n-- > 0u) {
        uint32_t words[16] = { 0u }; /* 24-byte header + the longest command used here (32 bytes) */
        uint32_t have = 0u, written = 0u;
        uint16_t head = queue_pop(emu, &d->q), cur = head, flags;
        uint32_t guard = 0u;
        do {
            uint32_t da   = d->q.desc_lo + (uint32_t)cur * 16u;
            uint32_t addr = ram_rd_le32(emu, da), len = ram_rd_le32(emu, da + 8u);
            flags = ram_rd_le16(emu, da + 12u);
            cur   = ram_rd_le16(emu, da + 14u);
            if (flags & VRING_DESC_F_WRITE) {
                if (len < GPU_HDR_LEN) break;
                uint32_t answer = (have >= GPU_HDR_LEN) ? gpu_command(emu, words[0], words + 6) : GPU_ERR_UNSPEC;
                written = GPU_HDR_LEN;
                if (words[0] == GPU_DISPLAY_INFO && len >= GPU_DISPLAY_INFO_LEN) {
                    answer  = GPU_OK_DISPLAY_INFO;
                    written = GPU_DISPLAY_INFO_LEN;
                }
                for (uint32_t i = 0u; i < written; i += 4u) ram_wr_le32(emu, addr + i, i ? 0u : answer);
                if (answer == GPU_OK_DISPLAY_INFO) { /* one screen: x, y, width, height, on */
                    ram_wr_le32(emu, addr + GPU_HDR_LEN + 8u, JES16_EMU_FB_W);
                    ram_wr_le32(emu, addr + GPU_HDR_LEN + 12u, JES16_EMU_FB_H);
                    ram_wr_le32(emu, addr + GPU_HDR_LEN + 16u, 1u);
                }
                break;
            }
            for (uint32_t i = 0u; i + 4u <= len && have + 4u <= sizeof(words); i += 4u, have += 4u) {
                words[have / 4u] = ram_rd_le32(emu, addr + i);
            }
        } while ((flags & VRING_DESC_F_NEXT) && ++guard < VIRTIO_QUEUE_MAX);
        virtq_push_used(emu, &d->q, head, written);
    }
    raise_irq(emu, d);
}

/* ---- Keyboard and tablet -------------------------------------------------- */

static void input_put(jes16_emu_t *emu, jes16_vdev_t *d, uint16_t type, uint16_t code, uint32_t value) {
    uint16_t head = queue_pop(emu, &d->q);
    uint32_t da   = d->q.desc_lo + (uint32_t)head * 16u;
    uint32_t addr = ram_rd_le32(emu, da);
    uint32_t len  = 0u;
    if ((ram_rd_le16(emu, da + 12u) & VRING_DESC_F_WRITE) && ram_rd_le32(emu, da + 8u) >= 8u) {
        ram_wr_le16(emu, addr, type);
        ram_wr_le16(emu, addr + 2u, code);
        ram_wr_le32(emu, addr + 4u, value);
        len = 8u;
    }
    virtq_push_used(emu, &d->q, head, len);
}

static void keyboard_deliver(jes16_emu_t *emu) {
    jes16_gfx_t  *x = &emu->gfx;
    jes16_vdev_t *d = &x->dev[DEV_KBD];
    bool any = false;
    while (x->key_cnt > 0u && queue_waiting(emu, d) >= 2u) {
        uint16_t k = x->key[x->key_head];
        x->key_head = (x->key_head + 1u) % JES16_GFX_KEYS;
        x->key_cnt--;
        input_put(emu, d, EV_KEY, k & 0x7FFFu, k >> 15);
        input_put(emu, d, EV_SYN, 0u, 0u);
        any = true;
    }
    if (any) raise_irq(emu, d);
}

static void tablet_deliver(jes16_emu_t *emu) {
    jes16_gfx_t  *x = &emu->gfx;
    jes16_vdev_t *d = &x->dev[DEV_TABLET];
    bool any = false;
    while (x->ptr_cnt > 0u) {
        const jes16_ptr_t *p = &x->ptr[x->ptr_head];
        uint8_t changed = p->buttons ^ x->ptr_buttons;
        uint32_t need = 3u + (changed & 1u) + ((changed >> 1) & 1u);
        if (queue_waiting(emu, d) < need) break;
        /* Smallest value that the usual (value * width) >> 15 turns back into exactly this pixel */
        input_put(emu, d, EV_ABS, 0u, ((uint32_t)p->x * 32768u + JES16_EMU_FB_W - 1u) / JES16_EMU_FB_W);
        input_put(emu, d, EV_ABS, 1u, ((uint32_t)p->y * 32768u + JES16_EMU_FB_H - 1u) / JES16_EMU_FB_H);
        if (changed & 1u) input_put(emu, d, EV_KEY, BTN_LEFT, p->buttons & 1u);
        if (changed & 2u) input_put(emu, d, EV_KEY, BTN_RIGHT, (p->buttons >> 1) & 1u);
        input_put(emu, d, EV_SYN, 0u, 0u);
        x->ptr_buttons = p->buttons;
        x->ptr_head = (x->ptr_head + 1u) % JES16_GFX_PTRS;
        x->ptr_cnt--;
        any = true;
    }
    if (any) raise_irq(emu, d);
}

void jes16_virtio_key(jes16_emu_t *emu, uint16_t evdev_code, bool pressed) {
    jes16_gfx_t *x = &emu->gfx;
    if (!x->present || x->key_cnt >= JES16_GFX_KEYS) return;
    x->key[(x->key_head + x->key_cnt) % JES16_GFX_KEYS] = (uint16_t)((evdev_code & 0x7FFFu) | (pressed ? 0x8000u : 0u));
    x->key_cnt++;
    keyboard_deliver(emu);
}

void jes16_virtio_tablet(jes16_emu_t *emu, int px, int py, uint8_t buttons) {
    jes16_gfx_t *x = &emu->gfx;
    if (!x->present) return;
    if (px < 0) px = 0;
    if (py < 0) py = 0;
    if (px >= (int)JES16_EMU_FB_W) px = (int)JES16_EMU_FB_W - 1;
    if (py >= (int)JES16_EMU_FB_H) py = (int)JES16_EMU_FB_H - 1;
    jes16_ptr_t *last = x->ptr_cnt ? &x->ptr[(x->ptr_head + x->ptr_cnt - 1u) % JES16_GFX_PTRS] : NULL;
    uint8_t before = last ? last->buttons : x->ptr_buttons;
    jes16_ptr_t now = { .x = (uint16_t)px, .y = (uint16_t)py, .buttons = buttons, .click = buttons != before };
    if (last && !last->click && !now.click) {
        *last = now; /* a waiting plain move is replaced; clicks keep their own position */
    } else {
        if (x->ptr_cnt >= JES16_GFX_PTRS) return;
        x->ptr[(x->ptr_head + x->ptr_cnt) % JES16_GFX_PTRS] = now;
        x->ptr_cnt++;
    }
    tablet_deliver(emu);
}

/* ---- Registers ------------------------------------------------------------ */

static void device_reset(jes16_emu_t *emu, int i) {
    jes16_gfx_t *x = &emu->gfx;
    memset(&x->dev[i], 0, sizeof(x->dev[i]));
    if (i == DEV_GPU) {
        free(x->gpu.pix);
        memset(&x->gpu, 0, sizeof(x->gpu));
    } else if (i == DEV_KBD) {
        x->key_head = x->key_cnt = 0u;
    } else {
        x->ptr_head = x->ptr_cnt = 0u;
        x->ptr_buttons = 0u;
    }
}

void jes16_virtio_gfx_reset(jes16_emu_t *emu, bool present) {
    for (int i = 0; i < (int)JES16_GFX_NDEV; i++) device_reset(emu, i);
    emu->gfx.present = present;
}

static uint32_t input_config(const jes16_vdev_t *d, int i, uint32_t off) {
    uint8_t cfg[0x48] = { 0u }; /* select, subsel, size, 5 reserved bytes, up to 64 bytes of answer */
    cfg[0] = d->cfg_select;
    cfg[1] = d->cfg_subsel;
    if (d->cfg_select == 1u && d->cfg_subsel == 0u) { /* ID_NAME */
        cfg[2] = (uint8_t)strlen(k_input_name[i]);
        memcpy(cfg + 8, k_input_name[i], cfg[2]);
    }
    uint32_t v = 0u;
    for (uint32_t b = 0u; b < 4u; b++) v = (v << 8) | ((off + b < sizeof(cfg)) ? cfg[off + b] : 0u);
    return v; /* single bytes: already in bus order */
}

uint32_t jes16_virtio_gfx_read(jes16_emu_t *emu, int i, uint32_t off) {
    const jes16_vdev_t *d = &emu->gfx.dev[i];
    if (off >= 0x100u) {
        if (i == DEV_GPU) return (off & 0xFCu) == 0x08u ? bswap32(1u) : 0u; /* one screen */
        return input_config(d, i, (off - 0x100u) & 0xFCu);
    }
    uint32_t v = 0u;
    switch (off & 0xFCu) {
        case 0x000u: v = VIRTIO_MAGIC; break;
        case 0x004u: v = VIRTIO_VERSION; break;
        case 0x008u: v = (i == DEV_GPU) ? VIRTIO_DEV_GPU : VIRTIO_DEV_INPUT; break;
        case 0x00Cu: v = VIRTIO_VENDOR; break;
        case 0x010u: v = d->dev_feat_sel ? VIRTIO_FEAT_HI : 0u; break;
        case 0x034u: v = (d->queue_sel == 0u) ? VIRTIO_QUEUE_MAX : 0u; break;
        case 0x044u: v = (d->queue_sel == 0u && d->q.ready) ? 1u : 0u; break;
        case 0x060u: v = d->irq_status; break;
        case 0x070u: v = d->status; break;
        default: break;
    }
    return bswap32(v);
}

void jes16_virtio_gfx_write(jes16_emu_t *emu, int i, uint32_t off, uint32_t raw_val) {
    jes16_vdev_t *d = &emu->gfx.dev[i];
    if (off >= 0x100u) { /* the bus passes a byte write on with its own address and the byte in the low bits */
        if (i != DEV_GPU && off == 0x100u) d->cfg_select = (uint8_t)raw_val;
        if (i != DEV_GPU && off == 0x101u) d->cfg_subsel = (uint8_t)raw_val;
        return;
    }
    uint32_t val = bswap32(raw_val);
    bool q0 = d->queue_sel == 0u;
    switch (off & 0xFCu) {
        case 0x014u: d->dev_feat_sel = val; break;
        case 0x030u: d->queue_sel = val; break;
        case 0x038u: if (q0 && val <= VIRTIO_QUEUE_MAX && (val & (val - 1u)) == 0u) d->q.num = (uint16_t)val; break;
        case 0x044u: if (q0) d->q.ready = (val & 1u) != 0u; break;
        case 0x050u:
            if (val != 0u) break;
            if (i == DEV_GPU)      gpu_run_queue(emu);
            else if (i == DEV_KBD) keyboard_deliver(emu);
            else                   tablet_deliver(emu);
            break;
        case 0x064u:
            d->irq_status &= (uint8_t)~val;
            jes16_emu_update_irqs(emu);
            break;
        case 0x070u:
            if ((val & 0xFFu) == 0u) {
                device_reset(emu, i);
                jes16_emu_update_irqs(emu);
            } else {
                d->status = (uint8_t)val;
            }
            break;
        case 0x080u: if (q0) d->q.desc_lo  = val; break;
        case 0x090u: if (q0) d->q.avail_lo = val; break;
        case 0x0A0u: if (q0) d->q.used_lo  = val; break;
        default: break;
    }
}
