/*
 * JES-16 (jes68k) — TI-89 / TI-92 Plus / Voyage 200 Hardware Core (MC68000 @ 12 MHz)
 * Implements:
 *   - 256 KB RAM ($000000-$03FFFF mirrored to $1FFFFF) w/ authentic reset ROM overlay
 *   - 2-4 MB Flash ROM ($200000 for TI-89, $400000 for TI-92 Plus / V200)
 *   - Auto-detecting loader for .89u/.9xu/.v2u ("**TIFL**"), .tib (PedroM!), and raw .rom/.bin
 *   - Full $600000-$60001F ASIC I/O ($60000E PWM audio, $600010 LCD DMA, $600014/$600017 timer,
 *     $600018/$60001B 10x8 active-low key matrix) + $700000 HW2 LCD/RTC registers
 *   - 4-plane temporal grayscale LCD sampling (Auto-Int 1) -> crisp 640x480 sage-olive TI bezel
 */
#include "jes16_ti68k.h"
#include "jes16_ti68k_rom.h"
#include "jes16_font8x8.h"

#include <stdlib.h>
#include <string.h>

/* Classic reflective TI-92 Plus / TI-89 sage-olive 4-shade LCD palette (0xAABBGGRR LE) */
static const uint32_t k_ti_lcd_pal[4] = {
    0xFFB6D1C4u, /* Shade 0: Light sage-olive glass (#C4D1B6) */
    0xFF88A494u, /* Shade 1: Light gray (#94A488) */
    0xFF506858u, /* Shade 2: Dark gray  (#586850) */
    0xFF18241Au, /* Shade 3: Crisp ink  (#1A2418) */
};

static uint8_t ti_read_key_row(const jes16_ti68k_t *ti) {
    /* Active-low: $600018 bit c == 0 selects column c; pressed keys pull corresponding row bits to 0 */
    uint8_t pressed = 0u;
    for (int c = 0; c < 10; c++) {
        if ((ti->key_col_mask & (1u << c)) == 0u) {
            pressed |= ti->key_matrix[c];
        }
    }
    return (uint8_t)(~pressed);
}

void jes16_ti68k_set_key(jes16_ti68k_t *ti, int col, int row, bool down) {
    if (!ti || col < 0 || col >= 10 || row < 0 || row >= 8) return;
    if (col == 9 && row == 7) {
        if (down && !ti->on_key_down) ti->ai6_pending = true;
        ti->on_key_down = down;
    }
    uint8_t mask = (uint8_t)(1u << row);
    if (down) {
        if ((ti->key_matrix[col] & mask) == 0u) ti->ai2_pending = true;
        ti->key_matrix[col] |= mask;
    } else {
        ti->key_matrix[col] &= (uint8_t)~mask;
    }
}

void jes16_ti68k_clear_keys(jes16_ti68k_t *ti) {
    if (!ti) return;
    memset(ti->key_matrix, 0, sizeof(ti->key_matrix));
    ti->on_key_down = false;
}

/* ============================================================================
 * 1. 24-Bit MC68000 TI-89 / TI-92 Plus Bus Read / Write
 * ============================================================================ */
static uint8_t ti_rom_byte(const jes16_ti68k_t *ti, uint32_t off) {
    if (!ti->rom || ti->rom_size == 0u) return 0xFFu;
    if (off >= ti->rom_size) off &= (ti->rom_size - 1u);
    return (off < ti->rom_size) ? ti->rom[off] : 0xFFu;
}

uint8_t jes16_ti68k_peek8(const jes16_ti68k_t *ti, uint32_t addr) {
    addr &= 0x00FFFFFFu;
    if (addr < 0x200000u) {
        if (ti->rom_overlay && addr < 8u) {
            return ti_rom_byte(ti, ti->boot_vec_off + addr);
        }
        return ti->ram[addr & (JES16_TI_RAM_SIZE - 1u)];
    }
    if (addr >= ti->rom_base && addr < ti->rom_base + 0x200000u) {
        return ti_rom_byte(ti, addr - ti->rom_base);
    }
    /* Mirror Flash ROM across $200000-$5FFFFF so both TI-89 and TI-92+ code accesses succeed */
    if (addr >= 0x200000u && addr < 0x600000u) {
        return ti_rom_byte(ti, addr & 0x1FFFFFu);
    }
    return 0u;
}

uint8_t jes16_ti68k_read8(jes16_ti68k_t *ti, uint32_t addr) {
    addr &= 0x00FFFFFFu;
    if (addr < 0x200000u) {
        if (ti->rom_overlay && addr < 8u) {
            return ti_rom_byte(ti, ti->boot_vec_off + addr);
        }
        return ti->ram[addr & (JES16_TI_RAM_SIZE - 1u)];
    }
    if (addr >= 0x200000u && addr < 0x600000u) {
        if (addr >= ti->rom_base && addr < ti->rom_base + 0x200000u) {
            return ti_rom_byte(ti, addr - ti->rom_base);
        }
        return ti_rom_byte(ti, addr & 0x1FFFFFu);
    }
    /* $600000-$60001F Primary TI-68k ASIC I/O Block */
    if ((addr & 0x00FFFF00u) == 0x00600000u) {
        switch (addr & 0x1Fu) {
            case 0x01u: return ti->io_ctrl0;
            case 0x03u: return ti->io_ctrl3;
            case 0x0Cu: return 0x20u; /* DBus TX buffer empty, idle */
            case 0x0Du: return 0x00u;
            case 0x0Eu: return ti->link_ctrl;
            case 0x0Fu: return ti->link_data;
            case 0x10u: return (uint8_t)(ti->lcd_dma_base >> 8);
            case 0x11u: return (uint8_t)(ti->lcd_dma_base & 0xFFu);
            case 0x12u: return ti->lcd_log_w;
            case 0x13u: return ti->lcd_log_h;
            case 0x14u: return ti->timer_reload;
            case 0x15u: return ti->timer_ctrl;
            case 0x17u: return ti->timer_val;
            case 0x18u: return (uint8_t)((ti->key_col_mask >> 8) & 0x03u);
            case 0x19u: return (uint8_t)(ti->key_col_mask & 0xFFu);
            case 0x1Au: return ti->on_key_down ? 0x00u : 0x02u; /* Bit 1 = /ON */
            case 0x1Bu: return ti_read_key_row(ti);
            case 0x1Cu: return ti->lcd_contrast;
            default:    return 0x00u;
        }
    }
    /* $700000-$71FFFF HW2 Extended ASIC (LCD contrast/enable + 1 Hz RTC) */
    if (addr >= 0x700000u && addr < 0x720000u) {
        if ((addr & 0x1Fu) == 0x1Du) return ti->hw2_lcd_ctrl;
        if ((addr & 0xFFFFu) == 0x0014u) return (uint8_t)(ti->hw2_rtc_sec >> 24);
        if ((addr & 0xFFFFu) == 0x0015u) return (uint8_t)(ti->hw2_rtc_sec >> 16);
        if ((addr & 0xFFFFu) == 0x0016u) return (uint8_t)(ti->hw2_rtc_sec >> 8);
        if ((addr & 0xFFFFu) == 0x0017u) return (uint8_t)(ti->hw2_rtc_sec & 0xFFu);
        return 0x00u;
    }
    return 0xFFu;
}

uint16_t jes16_ti68k_read16(jes16_ti68k_t *ti, uint32_t addr) {
    addr &= 0x00FFFFFFu;
    if (!ti->rom_overlay && addr < 0x200000u) {
        uint32_t o = addr & (JES16_TI_RAM_SIZE - 1u);
        return (uint16_t)(((uint16_t)ti->ram[o] << 8) | ti->ram[(o + 1u) & (JES16_TI_RAM_SIZE - 1u)]);
    }
    return (uint16_t)(((uint16_t)jes16_ti68k_read8(ti, addr) << 8) | jes16_ti68k_read8(ti, addr + 1u));
}

uint32_t jes16_ti68k_read32(jes16_ti68k_t *ti, uint32_t addr) {
    return ((uint32_t)jes16_ti68k_read16(ti, addr) << 16) | jes16_ti68k_read16(ti, addr + 2u);
}

void jes16_ti68k_write8(jes16_ti68k_t *ti, uint32_t addr, uint8_t val) {
    addr &= 0x00FFFFFFu;
    if (addr < 0x200000u) {
        ti->ram[addr & (JES16_TI_RAM_SIZE - 1u)] = val;
        return;
    }
    if ((addr & 0x00FFFF00u) == 0x00600000u) {
        ti->rom_overlay = false; /* Any ASIC I/O write unmaps boot ROM reset overlay */
        switch (addr & 0x1Fu) {
            case 0x01u: ti->io_ctrl0 = val; break;
            case 0x03u: ti->io_ctrl3 = val; break;
            case 0x0Eu: {
                ti->link_ctrl = val;
                bool pwm = (((val & 1u) ^ ((val >> 1) & 1u)) != 0u);
                if (pwm != ti->pwm_state) {
                    ti->pwm_state = pwm;
                    ti->pwm_toggles++;
                }
                break;
            }
            case 0x0Fu: ti->link_data = val; break;
            case 0x10u:
                ti->lcd_dma_base = (uint16_t)((ti->lcd_dma_base & 0x00FFu) | ((uint16_t)val << 8));
                break;
            case 0x11u:
                ti->lcd_dma_base = (uint16_t)((ti->lcd_dma_base & 0xFF00u) | val);
                if (ti->lcd_dma_base != ti->last_dma_base) {
                    ti->last_dma_base = ti->lcd_dma_base;
                    ti->plane_swaps++;
                }
                break;
            case 0x12u: ti->lcd_log_w    = val; break;
            case 0x13u: ti->lcd_log_h    = val; break;
            case 0x14u: ti->timer_reload = val; break;
            case 0x15u: ti->timer_ctrl   = val; break;
            case 0x17u: ti->timer_val    = val; break;
            case 0x18u:
                ti->key_col_mask = (uint16_t)((ti->key_col_mask & 0x00FFu) | ((uint16_t)(val & 3u) << 8));
                break;
            case 0x19u:
                ti->key_col_mask = (uint16_t)((ti->key_col_mask & 0x0300u) | val);
                break;
            case 0x1Au: ti->ai2_pending  = false; break;
            case 0x1Cu: ti->lcd_contrast = val; break;
            default: break;
        }
        return;
    }
    if (addr >= 0x700000u && addr < 0x720000u) {
        if ((addr & 0x1Fu) == 0x1Du) ti->hw2_lcd_ctrl = val;
    }
}

void jes16_ti68k_write16(jes16_ti68k_t *ti, uint32_t addr, uint16_t val) {
    addr &= 0x00FFFFFFu;
    if (addr < 0x200000u) {
        uint32_t o = addr & (JES16_TI_RAM_SIZE - 1u);
        ti->ram[o] = (uint8_t)(val >> 8);
        ti->ram[(o + 1u) & (JES16_TI_RAM_SIZE - 1u)] = (uint8_t)(val & 0xFFu);
        return;
    }
    jes16_ti68k_write8(ti, addr, (uint8_t)(val >> 8));
    jes16_ti68k_write8(ti, addr + 1u, (uint8_t)(val & 0xFFu));
}

void jes16_ti68k_write32(jes16_ti68k_t *ti, uint32_t addr, uint32_t val) {
    jes16_ti68k_write16(ti, addr, (uint16_t)(val >> 16));
    jes16_ti68k_write16(ti, addr + 2u, (uint16_t)(val & 0xFFFFu));
}

/* ============================================================================
 * 2. Interrupts, Temporal Grayscale Sampling, LCD Render (640x480) & Audio
 * ============================================================================ */
int jes16_ti68k_active_ipl(const jes16_ti68k_t *ti) {
    if (ti->ai6_pending) return 6;
    if (ti->ai5_pending) return 5;
    if (ti->ai2_pending) return 2;
    if (ti->ai1_pending) return 1;
    return 0;
}

void jes16_ti68k_int_ack(jes16_ti68k_t *ti, int level) {
    if (level == 6) ti->ai6_pending = false;
    else if (level == 5) { ti->ai5_pending = false; ti->ai5_count++; }
    else if (level == 2) ti->ai2_pending = false;
    else if (level == 1) { ti->ai1_pending = false; ti->ai1_count++; }
}

void jes16_ti68k_sample_lcd_plane(jes16_ti68k_t *ti) {
    uint32_t base = ((uint32_t)ti->lcd_dma_base << 3) & (JES16_TI_RAM_SIZE - 1u);
    uint8_t *dst = ti->gray_hist[ti->gray_slot % 3u];
    ti->gray_slot = (uint8_t)((ti->gray_slot + 1u) % 3u);

    for (uint32_t y = 0u; y < 128u; y++) {
        uint32_t row_off = (base + y * 30u) & (JES16_TI_RAM_SIZE - 1u);
        uint8_t *d = dst + y * 240u;
        for (uint32_t bx = 0u; bx < 30u; bx++) {
            uint8_t b = ti->ram[(row_off + bx) & (JES16_TI_RAM_SIZE - 1u)];
            d[0] = (b >> 7) & 1u;
            d[1] = (b >> 6) & 1u;
            d[2] = (b >> 5) & 1u;
            d[3] = (b >> 4) & 1u;
            d[4] = (b >> 3) & 1u;
            d[5] = (b >> 2) & 1u;
            d[6] = (b >> 1) & 1u;
            d[7] = b & 1u;
            d += 8;
        }
    }
}

static void draw_bezel_str(uint32_t *fb, int x, int y, const char *s, uint32_t col) {
    while (*s) {
        uint8_t ch = (uint8_t)*s++;
        if (ch < 32u || ch > 127u) ch = ' ';
        for (int r = 0; r < 8; r++) {
            uint8_t bits = JES16_FONT8X8[ch - 32u][r];
            for (int c = 0; c < 8; c++) {
                if ((bits >> (7 - c)) & 1u) {
                    int px = x + c, py = y + r;
                    if (px >= 0 && px < 640 && py >= 0 && py < 480) {
                        fb[py * 640 + px] = col;
                    }
                }
            }
        }
        x += 8;
    }
}

void jes16_ti68k_render_fb(const jes16_ti68k_t *ti, uint32_t *fb_rgba_640x480) {
    /* Paint crisp dark TI graphite calculator housing & recessed glass bezel */
    const uint32_t col_shell   = 0xFF282422u; /* Deep TI Graphite */
    const uint32_t col_bezel   = 0xFF1B1918u; /* Recessed LCD surround */
    const uint32_t col_accent  = 0xFFD9953Bu; /* Classic TI-92 Plus sky-blue/amber trim */
    const uint32_t col_txt     = 0xFFD8D5CCu;
    const uint32_t col_sub     = 0xFF9C988Eu;

    for (uint32_t i = 0u; i < 640u * 480u; i++) fb_rgba_640x480[i] = col_shell;

    int lcd_w = (ti->model == JES16_TI_MODEL_89) ? 160 : 240;
    int lcd_h = (ti->model == JES16_TI_MODEL_89) ? 100 : 128;
    int scale = (ti->model == JES16_TI_MODEL_89) ? 3 : 2;
    int out_w = lcd_w * scale; /* 480 px */
    int out_h = lcd_h * scale; /* 300 px (TI-89) or 256 px (TI-92+) */
    int ox    = (640 - out_w) / 2; /* 80 */
    int oy    = (480 - out_h) / 2 - 4;

    /* Outer bezel frame */
    for (int y = oy - 28; y < oy + out_h + 22; y++) {
        for (int x = ox - 20; x < ox + out_w + 20; x++) {
            fb_rgba_640x480[y * 640 + x] = col_bezel;
        }
    }
    /* Accent stripe across top bezel */
    for (int x = ox - 20; x < ox + out_w + 20; x++) {
        fb_rgba_640x480[(oy - 28) * 640 + x] = col_accent;
        fb_rgba_640x480[(oy - 27) * 640 + x] = col_accent;
    }

    draw_bezel_str(fb_rgba_640x480, ox - 8, oy - 19,
        ti->is_builtin_os ? "JES-68K CALCULATOR" : /* our own program: no TI nameplate */
        (ti->model == JES16_TI_MODEL_89) ? "TEXAS INSTRUMENTS  TI-89" : "TEXAS INSTRUMENTS  TI-92 PLUS",
        col_txt);
    draw_bezel_str(fb_rgba_640x480, ox + out_w - 112, oy - 19, "MC68000 12MHz", col_accent);

    /* Render reflective LCD glass with exact 3-plane 2:1 temporal grayscale (zero beat flicker!) */
    for (int y = 0; y < lcd_h; y++) {
        int row_idx = y * 240;
        for (int x = 0; x < lcd_w; x++) {
            int idx = row_idx + x;
            /* Exact 3-slice sum: 0=Light, 1=Mid1 (P1 only), 2=Mid2 (P0 only), 3=Dark (P0+P1)! */
            int shade = (int)ti->gray_hist[0][idx] + (int)ti->gray_hist[1][idx] +
                        (int)ti->gray_hist[2][idx];
            uint32_t c = k_ti_lcd_pal[shade & 3];
            int py0 = oy + y * scale;
            int px0 = ox + x * scale;
            for (int sy = 0; sy < scale; sy++) {
                uint32_t *dst = fb_rgba_640x480 + (py0 + sy) * 640 + px0;
                for (int sx = 0; sx < scale; sx++) dst[sx] = c;
            }
        }
    }

    /* Bottom bezel legend */
    draw_bezel_str(fb_rgba_640x480, ox - 8, oy + out_h + 8,
        "F1:Calc  F2:Graph  F3:CAS  F4:Gray4  F5:HW  |  Type QWERTY + Enter", col_sub);
    draw_bezel_str(fb_rgba_640x480, ox - 8, 434,
        ti->is_builtin_os ? "Our own program, not TI software. Drop PedroM (.tib) or TI ROM below"
                          : "Drop PedroM (.tib) or TI-89/TI-92+ (.89u/.9xu/.v2u/.rom) file below", col_sub);
}

void jes16_ti68k_tick_audio(jes16_ti68k_t *ti, uint32_t samples) {
    /* 1-bit $60000E link-port PWM audio with gentle DC-blocking low-pass filter */
    for (uint32_t i = 0u; i < samples; i++) {
        float target = ti->pwm_state ? 0.25f : -0.25f;
        if (ti->pwm_toggles == 0u) target = 0.0f;
        ti->pwm_lpf += (target - ti->pwm_lpf) * 0.25f;
        int16_t s16 = (int16_t)(ti->pwm_lpf * 32767.0f);
        if (ti->audio_count == JES16_TI_AUDIO_FRAMES) {
            ti->audio_head = (ti->audio_head + 1u) % JES16_TI_AUDIO_FRAMES;
            ti->audio_count--;
        }
        ti->audio_l[ti->audio_tail] = s16;
        ti->audio_r[ti->audio_tail] = s16;
        ti->audio_tail = (ti->audio_tail + 1u) % JES16_TI_AUDIO_FRAMES;
        ti->audio_count++;
    }
    if (ti->pwm_toggles > 0u) ti->pwm_toggles = 0u;
}

uint32_t jes16_ti68k_drain_audio_f32(jes16_ti68k_t *ti, float *out_l, float *out_r, uint32_t max_frames) {
    uint32_t n = 0u;
    while (n < max_frames && ti->audio_count > 0u) {
        out_l[n] = (float)ti->audio_l[ti->audio_head] / 32768.0f;
        out_r[n] = (float)ti->audio_r[ti->audio_head] / 32768.0f;
        ti->audio_head = (ti->audio_head + 1u) % JES16_TI_AUDIO_FRAMES;
        ti->audio_count--;
        n++;
    }
    return n;
}

/* ============================================================================
 * 3. Lifecycle, Built-In Open-Source TI-92+ OS & .89u/.9xu/.v2u/.tib/.rom Loader
 * ============================================================================ */
void jes16_ti68k_init(jes16_ti68k_t *ti) {
    memset(ti, 0, sizeof(*ti));
    jes16_ti68k_reset(ti);
}

void jes16_ti68k_destroy(jes16_ti68k_t *ti) {
    if (!ti) return;
    if (ti->rom) { free(ti->rom); ti->rom = NULL; }
    ti->rom_size   = 0u;
    ti->rom_loaded = false;
}

void jes16_ti68k_reset(jes16_ti68k_t *ti) {
    memset(ti->ram, 0, sizeof(ti->ram));
    memset(ti->gray_hist, 0, sizeof(ti->gray_hist));
    memset(ti->key_matrix, 0, sizeof(ti->key_matrix));
    ti->on_key_down   = false;
    ti->rom_overlay   = true;
    ti->io_ctrl0      = 0x04u;
    ti->io_ctrl3      = 0x00u;
    ti->link_status   = 0x20u;
    ti->link_ctrl     = 0x00u;
    ti->lcd_dma_base  = 0x0980u; /* 0x4C00 >> 3 */
    ti->last_dma_base = 0x0980u;
    ti->lcd_log_w     = 0x31u;   /* 240 px */
    ti->lcd_log_h     = 0x80u;   /* 128 lines */
    ti->timer_reload  = 0xF0u;
    ti->timer_ctrl    = 0x1Bu;
    ti->timer_val     = 0x00u;
    ti->key_col_mask  = 0x03FFu;
    ti->lcd_contrast  = 0x10u;
    ti->hw2_lcd_ctrl  = 0x02u;
    ti->ai1_pending = ti->ai2_pending = ti->ai5_pending = ti->ai6_pending = false;
    ti->ai1_count = ti->ai5_count = ti->frame_cnt = ti->sec_frames = ti->plane_swaps = 0u;
    ti->gray_slot = 0u;
    ti->pwm_state = false;
    ti->pwm_toggles = 0u;
    ti->pwm_lpf = 0.0f;
    ti->audio_head = ti->audio_tail = ti->audio_count = 0u;
}

bool jes16_ti68k_load_builtin_os(jes16_ti68k_t *ti) {
    if (!ti) return false;
    const uint32_t sz = 65536u;
    uint8_t *buf = (uint8_t *)calloc(1u, sz);
    if (!buf) return false;
    memcpy(buf, JES16_TI68K_BUILTIN_ROM, sizeof(JES16_TI68K_BUILTIN_ROM));

    if (ti->rom) free(ti->rom);
    ti->rom           = buf;
    ti->rom_size      = sz;
    ti->rom_base      = 0x00400000u;
    ti->boot_vec_off  = 0x00000000u;
    ti->model         = JES16_TI_MODEL_92P;
    ti->rom_loaded    = true;
    ti->is_builtin_os = true;
    memcpy(ti->rom_label, "JES calculator", 15u);
    jes16_ti68k_reset(ti);
    return true;
}

bool jes16_ti68k_load_rom(jes16_ti68k_t *ti, const uint8_t *data, size_t len, const char *filename) {
    if (!ti || !data || len < 1024u || len > JES16_TI_MAX_ROM_SIZE + 512u) return false;

    /* Detect TI Flash Upgrade (.89u / .9xu / .v2u) "**TIFL**" 78-byte header or .tib payload */
    size_t payload_off = 0u;
    bool is_tib = false;
    jes16_ti_model_t model = JES16_TI_MODEL_92P;

    if (len > 86u && memcmp(data, "**TIFL**", 8u) == 0) {
        payload_off = 78u;
        is_tib = true;
        if (data[16] == 0x98u) model = JES16_TI_MODEL_89; /* Device ID 0x98 = TI-89 */
        else                   model = JES16_TI_MODEL_92P;
    } else if (filename) {
        if (strstr(filename, ".tib") || strstr(filename, ".TIB")) is_tib = true;
        if (strstr(filename, "89")) model = JES16_TI_MODEL_89;
    }

    size_t plen = len - payload_off;
    uint32_t alloc_sz = (plen + (is_tib ? 0x12000u : 0u) > 2u * 1024u * 1024u)
        ? (4u * 1024u * 1024u) : (2u * 1024u * 1024u);
    uint8_t *buf = (uint8_t *)calloc(1u, alloc_sz);
    if (!buf) return false;
    memset(buf, 0xFF, alloc_sz);

    uint32_t dst_off = is_tib ? 0x12000u : 0u;
    if (dst_off + plen > alloc_sz) plen = alloc_sz - dst_off;
    memcpy(buf + dst_off, data + payload_off, plen);

    /* Inspect reset PC vector to confirm TI-89 ($2xxxxx) vs TI-92+ ($4xxxxx) */
    uint32_t vec_off = is_tib ? 0x12000u : 0u;
    uint32_t pc = ((uint32_t)buf[vec_off + 4u] << 24) | ((uint32_t)buf[vec_off + 5u] << 16) |
                  ((uint32_t)buf[vec_off + 6u] << 8)  | buf[vec_off + 7u];
    if ((pc & 0x00E00000u) == 0x00200000u) model = JES16_TI_MODEL_89;
    else if ((pc & 0x00E00000u) == 0x00400000u) model = JES16_TI_MODEL_92P;

    if (ti->rom) free(ti->rom);
    ti->rom           = buf;
    ti->rom_size      = alloc_sz;
    ti->rom_base      = (model == JES16_TI_MODEL_89) ? 0x00200000u : 0x00400000u;
    ti->boot_vec_off  = vec_off;
    ti->model         = model;
    ti->rom_loaded    = true;
    ti->is_builtin_os = false;
    memset(ti->rom_label, 0, sizeof(ti->rom_label));
    if (filename && filename[0]) {
        strncpy(ti->rom_label, filename, sizeof(ti->rom_label) - 1u);
    } else {
        memcpy(ti->rom_label, (model == JES16_TI_MODEL_89) ? "TI-89 ROM" : "TI-92 Plus ROM", 15u);
    }
    jes16_ti68k_reset(ti);
    return true;
}
