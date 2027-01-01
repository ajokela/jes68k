/*
 * JES-68K — the chips around the processor of the TI-89, TI-89 Titanium, TI-92 Plus and Voyage 200.
 * See jes68k_ti68k.h for what is modelled, emulator/tests/test_ti68k.c for the behaviour that is checked.
 *
 * Left out: the protection that stops programs from running in archive memory or in chosen RAM pages, reading
 * protection of the certificate, and a partner on the link port.
 */
#include "jes68k_ti68k.h"
#include "jes68k_ti68k_rom.h"
#include "jes68k_ti_monitor.h"
#include "jes68k_font8x8.h"
#include "jes68k_ti_boot.h"

#include <stdlib.h>
#include <string.h>

#define RAM_MASK   (JES68K_TI_RAM_SIZE - 1u)
#define NOTHING    0x14u        /* what an address without a chip reads as */
#define OS_OFFSET  0x12000u     /* the operating system's place in flash memory */

enum { FLASH_READ = 0, FLASH_STATUS = 1, FLASH_TYPE = 2 };

/* Reflective display in four shades (0xAABBGGRR) */
static const uint32_t k_ti_lcd_pal[4] = { 0xFFB6D1C4u, 0xFF88A494u, 0xFF506858u, 0xFF18241Au };

static uint32_t get32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) { put16(p, v >> 16); put16(p + 2, v & 0xFFFFu); }

/* ============================================================================
 * Interrupts, sleep and keys
 * ============================================================================ */
static void raise_level(jes68k_ti68k_t *ti, int level) {
    /* $70001F: with bit 2 set and bit 1 clear, levels 1, 2, 3 and 5 are off */
    if (level <= 5 && level != 4 && (ti->io2[0x1F] & 6u) == 4u) return;
    ti->pending |= (uint8_t)(1u << level);
    ti->irq_changed = true;
}

int jes68k_ti68k_active_ipl(const jes68k_ti68k_t *ti) {
    for (int l = 7; l > 0; l--) if (ti->pending & (1u << l)) return l;
    return 0;
}

void jes68k_ti68k_int_ack(jes68k_ti68k_t *ti, int level) {
    if (level < 1 || level > 7) return;
    if (level == 1) ti->ai1_count++;
    ti->pending &= (uint8_t)~(1u << level);
}

bool jes68k_ti68k_cpu_sleeps(jes68k_ti68k_t *ti) {
    /* Bit n of the value written to $600005 lets level n + 1 wake the processor; the ON key always does. */
    if (ti->sleeping && (ti->pending & (uint8_t)(0xC0u | ((ti->wake_mask & 0x1Fu) << 1)))) ti->sleeping = false;
    return ti->sleeping;
}

static uint8_t pressed_rows(const jes68k_ti68k_t *ti) {
    uint32_t mask = ((uint32_t)ti->io[0x18] << 8) | ti->io[0x19];
    uint8_t rows = 0u;
    for (unsigned c = 0u; c < 10u; c++) if (!(mask & (1u << c))) rows |= ti->key_matrix[c];
    return rows;
}

void jes68k_ti68k_set_key(jes68k_ti68k_t *ti, int col, int row, bool down) {
    if (!ti || col < 0 || col >= 10 || row < 0 || row >= 8) return;
    uint8_t bit = (uint8_t)(1u << row);
    if (!down) { ti->key_matrix[col] &= (uint8_t)~bit; return; }
    uint8_t before = pressed_rows(ti);
    ti->key_matrix[col] |= bit;
    if (before == 0u && pressed_rows(ti) != 0u) raise_level(ti, 2); /* only the first key interrupts */
}

void jes68k_ti68k_set_on_key(jes68k_ti68k_t *ti, bool down) {
    if (!ti) return;
    if (down && !ti->on_key_down) raise_level(ti, 6);
    ti->on_key_down = down;
}

void jes68k_ti68k_clear_keys(jes68k_ti68k_t *ti) {
    if (!ti) return;
    memset(ti->key_matrix, 0, sizeof(ti->key_matrix));
    ti->on_key_down = false;
}

/* ============================================================================
 * Timers, clock and the display's refresh
 * ============================================================================ */
static bool lcd_on(const jes68k_ti68k_t *ti) {
    return (ti->io2[0x1D] & 2u) && (ti->io[0x15] & 1u) && (ti->io[0x1C] & 0x3Cu) != 0x3Cu;
}

void jes68k_ti68k_tick(jes68k_ti68k_t *ti) {
    static const uint16_t k_every[4] = { 0u, 15u, 127u, 8191u };
    const uint8_t ctl = ti->io[0x15];
    const bool ints = !(ctl & 0x80u);
    ti->ticks++;

    if (ti->io3[0x5F] & 1u) {
        if (++ti->clock_ticks == JES68K_TI_TICK_HZ) { ti->clock_ticks = 0u; ti->clock_sec++; }
    }
    if (!(ctl & 2u)) return; /* oscillator off */

    if ((ctl & 8u) && !(ti->ticks & k_every[(ctl >> 4) & 3u])) {
        ti->timer_val = ti->timer_val ? (uint8_t)(ti->timer_val + 1u) : ti->io[0x17];
        if (ti->timer_val == 0u && ints) raise_level(ti, 5);
    }
    if (ints && !(ti->ticks & 63u)) raise_level(ti, 1);
    if (ints && (ctl & 4u) && !(ti->ticks & 16383u)) raise_level(ti, 3);

    if (ti->ticks % JES68K_TI_LCD_TICKS == 0u) {
        ti->io2[0x1D] ^= 0x80u;
        if (lcd_on(ti)) memcpy(ti->lcd_hist[ti->lcd_slot], ti->lcd_mem, JES68K_TI_LCD_MEM);
        else            memset(ti->lcd_hist[ti->lcd_slot], 0, JES68K_TI_LCD_MEM);
        ti->lcd_slot = (uint8_t)((ti->lcd_slot + 1u) % 3u);
        ti->lcd_frames++;
    }
}

/* ============================================================================
 * Flash memory
 * ============================================================================ */
static uint16_t flash_read16(const jes68k_ti68k_t *ti, uint32_t off) {
    if (ti->flash_mode == FLASH_STATUS) return 0x0080u; /* always ready: programming and erasing take no time here */
    if (ti->flash_mode == FLASH_TYPE) {
        switch (off & 0xFFFFu) { case 0u: return 0x00B0u; case 2u: return 0x00B5u; default: return 0xFFFFu; }
    }
    return (uint16_t)(((uint16_t)ti->rom[off] << 8) | ti->rom[off + 1u]);
}

static void flash_write16(jes68k_ti68k_t *ti, uint32_t off, uint16_t v, uint16_t lanes) {
    if (ti->flash_locked) return;
    const bool boot_block = off < 0x10000u;
    if (ti->flash_setup == 0x10u) { /* this write is the data, whatever it looks like */
        ti->flash_setup = 0u; ti->flash_mode = FLASH_STATUS;
        v |= (uint16_t)~lanes;
        if (boot_block) return;
        uint8_t hi = ti->rom[off] & (uint8_t)(v >> 8), lo = ti->rom[off + 1u] & (uint8_t)v;
        if (hi != ti->rom[off] || lo != ti->rom[off + 1u]) ti->flash_changed |= 1ull << (off >> 16);
        ti->rom[off] = hi; ti->rom[off + 1u] = lo;
        return;
    }
    const uint8_t cmd = (lanes & 0xFFu) ? (uint8_t)v : (uint8_t)(v >> 8);
    if (ti->flash_setup == 0x20u) {
        ti->flash_setup = 0u; ti->flash_mode = FLASH_STATUS;
        if (cmd != 0xD0u || boot_block) return;
        memset(ti->rom + (off & 0xFF0000u), 0xFF, 0x10000u);
        ti->flash_changed |= 1ull << (off >> 16);
        return;
    }
    switch (cmd) {
        case 0x10u: case 0x40u: ti->flash_setup = 0x10u; break;
        case 0x20u:             ti->flash_setup = 0x20u; break;
        case 0x70u:             ti->flash_mode = FLASH_STATUS; break;
        case 0x90u:             ti->flash_mode = FLASH_TYPE; break;
        case 0xFFu:             ti->flash_mode = FLASH_READ; break;
        default: break;         /* $50 clears error bits, which are never set here */
    }
}

/* ============================================================================
 * Ports
 * ============================================================================ */
static uint8_t io_read(jes68k_ti68k_t *ti, uint32_t r) {
    switch (r) {
        case 0x00u: return ti->io[0] | 4u;                          /* the battery is always good */
        case 0x06u: case 0x07u: case 0x08u: case 0x09u: case 0x0Au: case 0x0Bu:
        case 0x10u: case 0x11u: case 0x12u: case 0x13u: case 0x1Eu: case 0x1Fu: return NOTHING;
        case 0x0Du: return 0x40u;                                   /* nothing connected, ready to send */
        case 0x0Eu: return (uint8_t)((ti->io[0x0E] & 0xF3u) | ((ti->io[0x0E] & 3u) << 2)); /* own lines read back */
        case 0x17u: return ti->timer_val;
        case 0x1Au: return ti->on_key_down ? 0u : 2u;
        case 0x1Bu: return (uint8_t)~pressed_rows(ti);
        default:    return ti->io[r];
    }
}

static void io_write(jes68k_ti68k_t *ti, uint32_t r, uint8_t v) {
    if (r == 0x0Eu && ti->cycles_now) jes68k_ti68k_sound_until(ti, ti->cycles_now());
    ti->io[r] = v;
    switch (r) {
        case 0x05u: ti->sleeping = true; ti->wake_mask = v; ti->irq_changed = true; break;
        case 0x17u: ti->timer_val = v; break;
        case 0x1Au: ti->pending &= (uint8_t)~(1u << 6); ti->irq_changed = true; break;
        case 0x1Bu: ti->pending &= (uint8_t)~(1u << 2); ti->irq_changed = true; break;
        default: break;
    }
}

static uint8_t io3_read(const jes68k_ti68k_t *ti, uint32_t r) {
    if (r == 0x45u) return (uint8_t)(ti->clock_ticks / (JES68K_TI_TICK_HZ / 16u));
    if (r >= 0x46u && r <= 0x49u) return (uint8_t)(ti->clock_sec >> (8u * (0x49u - r)));
    return ti->io3[r];
}

static void io3_write(jes68k_ti68k_t *ti, uint32_t r, uint8_t v) {
    if (r >= 0x45u && r <= 0x49u) return;
    ti->io3[r] = v;
    if (r == 0x5Fu) {
        ti->io3[r] = (uint8_t)((v & 3u) | 0x80u);
        if ((v & 3u) == 1u) { ti->clock_sec = get32(ti->io3 + 0x40u); ti->clock_ticks = (ti->io3[0x44] & 15u) * (JES68K_TI_TICK_HZ / 16u); }
    }
}

/* ============================================================================
 * Address decoding. Everything is built on 16-bit accesses, as on the calculator's bus.
 * ============================================================================ */
typedef enum { AT_NOTHING, AT_RAM, AT_FLASH, AT_IO, AT_IO2, AT_IO3, AT_LOCK } place_t;

static place_t place(const jes68k_ti68k_t *ti, uint32_t a) {
    if (a - ti->rom_base < ti->rom_size) return AT_FLASH;
    if (a < 0x600000u) {
        if ((a & 0x1C0000u) == 0x1C0000u && a < 0x200000u && ti->model == JES68K_TI_MODEL_89T) return AT_LOCK;
        if (ti->model == JES68K_TI_MODEL_89T) return (a & 0x1C0000u) == 0u ? AT_RAM : AT_NOTHING;
        return a < 0x200000u ? AT_RAM : AT_NOTHING;
    }
    if (a < 0x700000u) return AT_IO;
    if (a < 0x710000u) return AT_IO2;
    if (a < 0x720000u && ti->model == JES68K_TI_MODEL_89T) return AT_IO3;
    return AT_NOTHING;
}

uint8_t jes68k_ti68k_peek8(const jes68k_ti68k_t *ti, uint32_t addr) {
    addr &= 0x00FFFFFFu;
    switch (place(ti, addr)) {
        case AT_RAM:   return ti->ram[addr & RAM_MASK];
        case AT_FLASH: return ti->rom[addr - ti->rom_base];
        default:       return NOTHING;
    }
}

static uint32_t overlay(jes68k_ti68k_t *ti, uint32_t addr, bool *hit) { /* the two start vectors after a reset */
    *hit = false;
    if (!ti->rom_overlay) return 0u;
    if (addr >= 8u) { ti->rom_overlay = false; return 0u; }
    *hit = true;
    return (addr & 4u) ? ti->start_pc : ti->start_ssp;
}

uint16_t jes68k_ti68k_read16(jes68k_ti68k_t *ti, uint32_t addr) {
    addr &= 0x00FFFFFEu;
    bool hit; uint32_t v = overlay(ti, addr, &hit);
    if (hit) return (uint16_t)((addr & 2u) ? v : v >> 16);
    if (addr >= 0x1C0000u && addr < 0x200000u) ti->flash_locked = true;
    switch (place(ti, addr)) {
        case AT_RAM: { uint32_t o = addr & RAM_MASK; return (uint16_t)(((uint16_t)ti->ram[o] << 8) | ti->ram[o + 1u]); }
        case AT_FLASH: return flash_read16(ti, addr - ti->rom_base);
        case AT_IO:  return (uint16_t)(((uint16_t)io_read(ti, addr & 31u) << 8) | io_read(ti, (addr & 31u) + 1u));
        case AT_IO2: return (uint16_t)(((uint16_t)ti->io2[addr & 63u] << 8) | ti->io2[(addr & 63u) + 1u]);
        case AT_IO3: return (uint16_t)(((uint16_t)io3_read(ti, addr & 255u) << 8) | io3_read(ti, (addr & 255u) + 1u));
        default:     return (uint16_t)((NOTHING << 8) | NOTHING);
    }
}

uint8_t jes68k_ti68k_read8(jes68k_ti68k_t *ti, uint32_t addr) {
    uint16_t v = jes68k_ti68k_read16(ti, addr);
    return (addr & 1u) ? (uint8_t)v : (uint8_t)(v >> 8);
}

uint32_t jes68k_ti68k_read32(jes68k_ti68k_t *ti, uint32_t addr) {
    uint32_t hi = jes68k_ti68k_read16(ti, addr);
    return (hi << 16) | jes68k_ti68k_read16(ti, addr + 2u);
}

static void write_lanes(jes68k_ti68k_t *ti, uint32_t addr, uint16_t val, uint16_t lanes) {
    addr &= 0x00FFFFFEu;
    ti->rom_overlay = false;
    if (addr >= 0x1C0000u && addr < 0x200000u) ti->flash_locked = false;
    const place_t p = place(ti, addr);
    if (p == AT_FLASH) { flash_write16(ti, addr - ti->rom_base, val, lanes); return; }
    for (uint32_t i = 0u; i < 2u; i++) {
        if (!(lanes & (i ? 0x00FFu : 0xFF00u))) continue;
        const uint32_t a = addr + i;
        const uint8_t v = (uint8_t)(i ? val : val >> 8);
        switch (p) {
            case AT_RAM: {
                if (a < 0x120u && (ti->io[1] & 4u)) { raise_level(ti, 7); break; } /* protected vectors */
                ti->ram[a & RAM_MASK] = v;
                const uint32_t w = (a & RAM_MASK) - (0x4C00u + ((ti->io2[0x17] & 3u) << 12));
                if (w < JES68K_TI_LCD_MEM) ti->lcd_mem[w] = v;
                break;
            }
            case AT_IO:  io_write(ti, a & 31u, v); break;
            case AT_IO2: ti->io2[a & 63u] = (a & 63u) == 0x1Du ? (uint8_t)((ti->io2[0x1D] & 0x80u) | (v & 0x7Fu)) : v; break;
            case AT_IO3: io3_write(ti, a & 255u, v); break;
            default: break;
        }
    }
}

void jes68k_ti68k_write8(jes68k_ti68k_t *ti, uint32_t addr, uint8_t val) {
    write_lanes(ti, addr, (uint16_t)(((uint16_t)val << 8) | val), (addr & 1u) ? 0x00FFu : 0xFF00u);
}
void jes68k_ti68k_write16(jes68k_ti68k_t *ti, uint32_t addr, uint16_t val) { write_lanes(ti, addr, val, 0xFFFFu); }
void jes68k_ti68k_write32(jes68k_ti68k_t *ti, uint32_t addr, uint32_t val) {
    write_lanes(ti, addr, (uint16_t)(val >> 16), 0xFFFFu);
    write_lanes(ti, addr + 2u, (uint16_t)val, 0xFFFFu);
}

uint16_t jes68k_ti68k_mon_read16(jes68k_ti68k_t *ti, uint32_t addr) {
    addr &= 0x3FFEu;
    if (addr < 0x2000u) return (uint16_t)(((uint16_t)ti->mon[addr] << 8) | ti->mon[addr + 1u]);
    const uint32_t v = (addr & 4u) ? ti->start_pc : ti->start_ssp;
    return (uint16_t)((addr & 2u) ? v : v >> 16);
}
void jes68k_ti68k_mon_write8(jes68k_ti68k_t *ti, uint32_t addr, uint8_t val) {
    addr &= 0x3FFFu;
    if (addr < 0x2000u) ti->mon[addr] = val;
    else if (addr == 0x2008u) { jes68k_ti68k_int_ack(ti, val); ti->irq_changed = true; }
}

/* ============================================================================
 * Picture and sound
 * ============================================================================ */
static void draw_bezel_str(uint32_t *fb, int x, int y, const char *s, uint32_t col) {
    for (; *s; s++, x += 8) {
        const uint8_t ch = (*s < 32 || *s > 126) ? 32u : (uint8_t)*s;
        for (int r = 0; r < 8; r++) {
            for (int c = 0; c < 8; c++) {
                const int px = x + c, py = y + r;
                if (((JES68K_FONT8X8[ch - 32u][r] >> (7 - c)) & 1u) && px >= 0 && px < 640 && py >= 0 && py < 480) fb[py * 640 + px] = col;
            }
        }
    }
}

void jes68k_ti68k_lcd_place(const jes68k_ti68k_t *ti, int *w, int *h, int *scale, int *ox, int *oy) {
    const bool small = ti->model == JES68K_TI_MODEL_89 || ti->model == JES68K_TI_MODEL_89T;
    *w = small ? 160 : 240; *h = small ? 100 : 128; *scale = small ? 3 : 2;
    *ox = (640 - *w * *scale) / 2; *oy = (480 - *h * *scale) / 2 - 4;
}

void jes68k_ti68k_render_fb(const jes68k_ti68k_t *ti, uint32_t *fb) {
    static const char *const k_name[4] = { "TEXAS INSTRUMENTS  TI-92 PLUS", "TEXAS INSTRUMENTS  TI-89", "TEXAS INSTRUMENTS  TI-89 TITANIUM", "TEXAS INSTRUMENTS  VOYAGE 200" };
    const uint32_t col_shell = 0xFF282422u, col_bezel = 0xFF1B1918u, col_accent = 0xFFD9953Bu, col_txt = 0xFFD8D5CCu, col_sub = 0xFF9C988Eu;
    int w, h, s, ox, oy;
    jes68k_ti68k_lcd_place(ti, &w, &h, &s, &ox, &oy);

    for (int i = 0; i < 640 * 480; i++) fb[i] = col_shell;
    for (int y = oy - 28; y < oy + h * s + 22; y++)
        for (int x = ox - 20; x < ox + w * s + 20; x++) fb[y * 640 + x] = (y < oy - 26) ? col_accent : col_bezel;
    draw_bezel_str(fb, ox - 8, oy - 19, ti->is_builtin_os ? "JES-68K CALCULATOR" : k_name[ti->model & 3], col_txt); /* our own program: no TI nameplate */
    draw_bezel_str(fb, ox + w * s - 112, oy - 19, "MC68000 12MHz", col_accent);

    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const int o = y * 30 + (x >> 3), b = 7 - (x & 7);
            const int shade = ((ti->lcd_hist[0][o] >> b) & 1) + ((ti->lcd_hist[1][o] >> b) & 1) + ((ti->lcd_hist[2][o] >> b) & 1);
            for (int sy = 0; sy < s; sy++) {
                uint32_t *d = fb + (oy + y * s + sy) * 640 + ox + x * s;
                for (int sx = 0; sx < s; sx++) d[sx] = k_ti_lcd_pal[shade];
            }
        }
    }
    if (ti->is_builtin_os) {
        draw_bezel_str(fb, ox - 8, oy + h * s + 8, "F1:Calc  F2:Graph  F3:CAS  F4:Gray4  F5:HW  |  Type QWERTY + Enter", col_sub);
        draw_bezel_str(fb, ox - 8, 434, "Our own program, not TI software. Drop PedroM (.tib) or TI ROM below", col_sub);
    }
}

static void emit_sample(jes68k_ti68k_t *ti) {
    int16_t s[2];
    for (int c = 0; c < 2; c++) { /* the level, with its constant part taken out */
        const float in = 0.25f * (float)ti->snd_acc[c] / (float)JES68K_TI_CPU_HZ;
        ti->snd_out[c] = in - ti->snd_in[c] + 0.995f * ti->snd_out[c];
        ti->snd_in[c] = in; ti->snd_acc[c] = 0u;
        s[c] = (int16_t)(ti->snd_out[c] * 32767.0f);
    }
    if (ti->audio_count == JES68K_TI_AUDIO_FRAMES) { ti->audio_head = (ti->audio_head + 1u) % JES68K_TI_AUDIO_FRAMES; ti->audio_count--; }
    ti->audio_l[ti->audio_tail] = s[0]; ti->audio_r[ti->audio_tail] = s[1];
    ti->audio_tail = (ti->audio_tail + 1u) % JES68K_TI_AUDIO_FRAMES; ti->audio_count++;
}

void jes68k_ti68k_sound_until(jes68k_ti68k_t *ti, uint32_t cycle) {
    if (cycle <= ti->snd_cycle) return;
    uint64_t t = (uint64_t)(cycle - ti->snd_cycle) * 44100u; /* a sample is complete after JES68K_TI_CPU_HZ of these */
    ti->snd_cycle = cycle;
    while (t) {
        uint64_t step = JES68K_TI_CPU_HZ - ti->snd_time; if (step > t) step = t;
        if (ti->io[0x0E] & 2u) ti->snd_acc[0] += step; /* white: left */
        if (ti->io[0x0E] & 1u) ti->snd_acc[1] += step; /* red: right */
        ti->snd_time += step; t -= step;
        if (ti->snd_time == JES68K_TI_CPU_HZ) { ti->snd_time = 0u; emit_sample(ti); }
    }
}

void jes68k_ti68k_sound_next_tick(jes68k_ti68k_t *ti, uint32_t cycles) {
    jes68k_ti68k_sound_until(ti, cycles);
    ti->snd_cycle -= cycles < ti->snd_cycle ? cycles : ti->snd_cycle;
}

uint32_t jes68k_ti68k_drain_audio_f32(jes68k_ti68k_t *ti, float *out_l, float *out_r, uint32_t max_frames) {
    uint32_t n = 0u;
    while (n < max_frames && ti->audio_count > 0u) {
        out_l[n] = (float)ti->audio_l[ti->audio_head] / 32768.0f;
        out_r[n] = (float)ti->audio_r[ti->audio_head] / 32768.0f;
        ti->audio_head = (ti->audio_head + 1u) % JES68K_TI_AUDIO_FRAMES;
        ti->audio_count--;
        n++;
    }
    return n;
}

/* ============================================================================
 * Start, reset and loading
 * ============================================================================ */
void jes68k_ti68k_init(jes68k_ti68k_t *ti) { memset(ti, 0, sizeof(*ti)); jes68k_ti68k_reset(ti); }

void jes68k_ti68k_destroy(jes68k_ti68k_t *ti) {
    if (!ti) return;
    free(ti->rom); ti->rom = NULL;
    ti->rom_size = 0u; ti->rom_loaded = false;
}

void jes68k_ti68k_reset(jes68k_ti68k_t *ti) {
    memset(ti->ram, 0, sizeof(ti->ram));
    memset(ti->io, 0, sizeof(ti->io)); memset(ti->io2, 0, sizeof(ti->io2)); memset(ti->io3, 0, sizeof(ti->io3));
    memset(ti->lcd_mem, 0, sizeof(ti->lcd_mem)); memset(ti->lcd_hist, 0, sizeof(ti->lcd_hist));
    /* as the calculator's start-up code leaves them */
    ti->io[0x0C] = 0x8Du; ti->io[0x15] = 0x1Bu; ti->io[0x17] = 0xCCu; ti->timer_val = 0xCCu;
    ti->io[0x18] = 0x03u; ti->io[0x19] = 0x80u; ti->io[0x1C] = 0x21u; ti->io[0x1D] = 0x90u;
    ti->io2[0x13] = 0x18u; ti->io2[0x1D] = 0x02u; ti->io2[0x1F] = 0x07u; ti->io3[0x5F] = 0x83u;
    jes68k_ti68k_clear_keys(ti);
    ti->rom_overlay = true;
    ti->flash_mode = FLASH_READ; ti->flash_setup = 0u; ti->flash_locked = false;
    ti->ticks = ti->clock_sec = ti->clock_ticks = ti->lcd_frames = ti->ai1_count = 0u; ti->lcd_slot = 0u;
    ti->pending = 0u; ti->irq_changed = false; ti->sleeping = false; ti->wake_mask = 0u;
    ti->snd_cycle = 0u; ti->snd_time = 0u; ti->cycles_now = NULL;
    ti->cpu_ahead = ti->tick_frac = ti->frame_frac = 0u;
    memset(ti->snd_acc, 0, sizeof(ti->snd_acc)); memset(ti->snd_in, 0, sizeof(ti->snd_in)); memset(ti->snd_out, 0, sizeof(ti->snd_out));
    ti->audio_head = ti->audio_tail = ti->audio_count = 0u;
    memset(ti->mon, 0, sizeof(ti->mon)); memcpy(ti->mon, JES68K_TI_MONITOR, sizeof(JES68K_TI_MONITOR));
}

static const struct { uint32_t base, size, id; } k_model[4] = { /* the number each model carries in its block */
    { 0x400000u, 2u << 20, 1u }, { 0x200000u, 2u << 20, 3u }, { 0x800000u, 4u << 20, 9u }, { 0x200000u, 4u << 20, 8u } };

static void take_rom(jes68k_ti68k_t *ti, uint8_t *rom, jes68k_ti_model_t model, uint32_t vectors, const char *label) {
    free(ti->rom);
    ti->rom = rom; ti->rom_size = k_model[model].size; ti->rom_base = k_model[model].base; ti->model = model;
    ti->start_ssp = get32(rom + vectors); ti->start_pc = get32(rom + vectors + 4u);
    ti->rom_loaded = true; ti->is_builtin_os = false; ti->flash_changed = 0u; ti->on_68030 = false;
    memset(ti->rom_label, 0, sizeof(ti->rom_label));
    strncpy(ti->rom_label, label, sizeof(ti->rom_label) - 1u);
    jes68k_ti68k_reset(ti);
}

static bool load_own(jes68k_ti68k_t *ti, const uint8_t *data, size_t len) {
    uint8_t *rom = (uint8_t *)malloc(k_model[JES68K_TI_MODEL_92P].size);
    if (!rom) return false;
    memset(rom, 0xFF, k_model[JES68K_TI_MODEL_92P].size);
    memcpy(rom, data, len);
    take_rom(ti, rom, JES68K_TI_MODEL_92P, 0u, "JES calculator");
    ti->is_builtin_os = true;
    return true;
}
bool jes68k_ti68k_load_builtin_os(jes68k_ti68k_t *ti) { return ti && load_own(ti, JES68K_TI68K_BUILTIN_ROM, sizeof(JES68K_TI68K_BUILTIN_ROM)); }

static void write_machine_block(uint8_t *rom, jes68k_ti_model_t model, uint32_t at) {
    static const uint32_t rev[4] = { 2u, 1u, 2u, 1u }; /* revision of the machine, version of its start-up code */
    put32(rom + 0x104u, k_model[model].base + at);
    put16(rom + at, 24u); put32(rom + at + 2u, k_model[model].id);
    for (uint32_t i = 0u; i < 4u; i++) put32(rom + at + 6u + 4u * i, rev[i]);
    put32(rom + at + 22u, model == JES68K_TI_MODEL_89T ? 3u : 2u);
}

/* The system starts with a header; its vectors follow the mark CC CC CC CC. */
static uint32_t system_vectors(const uint8_t *rom) {
    for (uint32_t o = OS_OFFSET; o < OS_OFFSET + 0x400u; o += 2u) if (get32(rom + o) == 0xCCCCCCCCu) return o + 4u;
    return 0u;
}

bool jes68k_ti68k_load_rom(jes68k_ti68k_t *ti, const uint8_t *data, size_t len, const char *filename) {
    if (!ti || !data || len < 0x1000u) return false;
    if (memcmp(data + JES68K_TI_OWN_MARK_AT, JES68K_TI_OWN_MARK, 8u) == 0) return len <= k_model[JES68K_TI_MODEL_92P].size && load_own(ti, data, len);
    uint32_t dst = 0u, vec = 0u;
    uint8_t device = 0u;

    if (memcmp(data, "**TIFL**", 8u) == 0) { /* upgrade file: find the operating system among its parts */
        bool found = false;
        while (len >= 78u && memcmp(data, "**TIFL**", 8u) == 0) {
            const size_t n = data[74] | ((size_t)data[75] << 8) | ((size_t)data[76] << 16) | ((size_t)data[77] << 24);
            if (n > len - 78u) return false;
            if (data[49] == 0x23u) { device = data[48]; data += 78u; len = n; found = true; break; }
            data += 78u + n; len -= 78u + n;
        }
        if (!found) return false;
        dst = OS_OFFSET;
    } else if (data[0] == 0x80u && data[1] == 0x0Fu) { /* the bare system */
        dst = OS_OFFSET;
    }
    if (len < 0x1000u || dst + len > JES68K_TI_MAX_ROM_SIZE) return false;

    uint8_t *rom = (uint8_t *)malloc(JES68K_TI_MAX_ROM_SIZE);
    if (!rom) return false;
    memset(rom, 0xFF, JES68K_TI_MAX_ROM_SIZE);
    memcpy(rom + dst, data, len);

    vec = system_vectors(rom);
    if (dst != 0u && vec == 0u) { free(rom); return false; }
    int model = -1;
    const uint32_t blk = get32(rom + 0x104u) & 0x1FFFFFu; /* a dump names its machine there */
    if (dst == 0u && blk < 0x10000u - 32u && get32(rom + 0x104u) != 0xFFFFFFFFu) {
        const uint32_t id = get32(rom + blk + 2u);
        for (int m = 0; m < 4; m++) if (k_model[m].id == id) model = m;
    }
    if (model < 0) { /* the start address tells where the flash memory is */
        switch ((get32(rom + vec + 4u) >> 20) & 0xFFFu) {
            case 0x002u: model = device == 0x88u ? JES68K_TI_MODEL_V200 : JES68K_TI_MODEL_89; break;
            case 0x004u: model = JES68K_TI_MODEL_92P; break;
            case 0x008u: model = JES68K_TI_MODEL_89T; break;
            default: free(rom); return false;
        }
    }
    const uint32_t pc = get32(rom + vec + 4u);
    if (pc - k_model[model].base >= k_model[model].size || (pc & 1u) || dst + len > k_model[model].size) { free(rom); return false; }

    if (dst != 0u) {
        memcpy(rom, rom + vec, 0x100u);
        write_machine_block(rom, (jes68k_ti_model_t)model, 0x108u);
    } else if (blk < 0x10000u - 32u && (((uint32_t)rom[blk] << 8) | rom[blk + 1u]) >= 24u) {
        if (get32(rom + blk + 22u) < 2u) put32(rom + blk + 22u, 2u);
    } else {
        write_machine_block(rom, (jes68k_ti_model_t)model, 0xFFC0u); /* first generation: its block is too short */
    }
    take_rom(ti, rom, (jes68k_ti_model_t)model, vec, filename && filename[0] ? filename : "TI calculator");
    return true;
}
