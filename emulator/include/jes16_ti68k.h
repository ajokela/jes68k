#ifndef JES16_TI68K_H
#define JES16_TI68K_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * JES-16 (jes68k) — TI-89 / TI-92 Plus / Voyage 200 Hardware Core (MC68000 @ 12 MHz)
 * Exact register parity with rtl/jes16_mac_ti_genesis_modes.v ($600000-$60001F)
 * plus HW2 ($700000-$70001F) LCD, 10x8 hardware key matrix, 4-level temporal
 * grayscale DMA, Auto-Int 1/2/5/6, 1-bit $60000E PWM audio, and .89u/.9xu/.v2u/.tib/.rom loader!
 * ============================================================================ */

#define JES16_TI_RAM_SIZE       (256u * 1024u)       /* 256 KB TI-89/92+ RAM */
#define JES16_TI_MAX_ROM_SIZE   (4u * 1024u * 1024u) /* Up to 4 MB Flash ROM (V200/89Ti) */
#define JES16_TI_CPU_HZ         12000000u            /* 12 MHz HW2 MC68000 */
#define JES16_TI_AUDIO_FRAMES   4096u

typedef enum {
    JES16_TI_MODEL_92P = 0, /* TI-92 Plus / Voyage 200: 240x128 LCD, ROM @ 0x400000 */
    JES16_TI_MODEL_89  = 1, /* TI-89:                   160x100 LCD, ROM @ 0x200000 */
} jes16_ti_model_t;

typedef struct {
    uint8_t          ram[JES16_TI_RAM_SIZE];
    uint8_t         *rom;
    uint32_t         rom_size;
    uint32_t         rom_base;      /* 0x400000 (TI-92+) or 0x200000 (TI-89) */
    uint32_t         boot_vec_off;  /* 0x000000 (raw) or 0x012000 (.tib/.89u/.9xu) */
    bool             rom_loaded;
    bool             is_builtin_os;
    bool             rom_overlay;
    jes16_ti_model_t model;
    char             rom_label[48];

    /* $600000-$60001F ASIC Registers (exact match to rtl/jes16_mac_ti_genesis_modes.v) */
    uint8_t          io_ctrl0;      /* $600001 */
    uint8_t          io_ctrl3;      /* $600003 */
    uint8_t          link_status;   /* $60000C */
    uint8_t          link_ctrl;     /* $60000E (bit0^bit1 -> 1-bit PWM audio!) */
    uint8_t          link_data;     /* $60000F */
    uint16_t         lcd_dma_base;  /* $600010 (VRAM = lcd_dma_base << 3; default 0x0980 = 0x4C00) */
    uint8_t          lcd_log_w;     /* $600012 (default 0x31 -> 240px) */
    uint8_t          lcd_log_h;     /* $600013 (default 0x80 -> 128 lines) */
    uint8_t          timer_reload;  /* $600014 */
    uint8_t          timer_ctrl;    /* $600015 */
    uint8_t          timer_val;     /* $600017 */
    uint16_t         key_col_mask;  /* $600018 (10-bit active-low column select) */
    uint8_t          lcd_contrast;  /* $60001C */

    /* $700000-$70001F HW2 Registers */
    uint8_t          hw2_lcd_ctrl;  /* $70001D */
    uint32_t         hw2_rtc_sec;   /* $710014 */

    /* 10x8 Active-High Host Key Matrix (translated to active-low at $60001B) */
    uint8_t          key_matrix[10];
    bool             on_key_down;

    /* Interrupts (Auto-Int 1=LCD/Gray, 2=Key, 5=Timer, 6=ON) */
    bool             ai1_pending;
    bool             ai2_pending;
    bool             ai5_pending;
    bool             ai6_pending;
    uint32_t         ai1_count;
    uint32_t         ai5_count;
    uint32_t         frame_cnt;
    uint32_t         sec_frames;
    uint32_t         plane_swaps;
    uint16_t         last_dma_base;

    /* 3-Plane Temporal Grayscale History (exact 2:1 duty-cycle 0/1/2/3 shades, zero flicker!) */
    uint8_t          gray_hist[3][240 * 128];
    uint8_t          gray_slot;

    /* 1-Bit $60000E Link-Port PWM Audio Ring Buffer (44.1 kHz Stereo PCM) */
    bool             pwm_state;
    uint32_t         pwm_toggles;
    float            pwm_lpf;
    int16_t          audio_l[JES16_TI_AUDIO_FRAMES];
    int16_t          audio_r[JES16_TI_AUDIO_FRAMES];
    uint32_t         audio_head;
    uint32_t         audio_tail;
    uint32_t         audio_count;
} jes16_ti68k_t;

void     jes16_ti68k_init(jes16_ti68k_t *ti);
void     jes16_ti68k_destroy(jes16_ti68k_t *ti);
void     jes16_ti68k_reset(jes16_ti68k_t *ti);

bool     jes16_ti68k_load_builtin_os(jes16_ti68k_t *ti);
bool     jes16_ti68k_load_rom(jes16_ti68k_t *ti, const uint8_t *data, size_t len, const char *filename);

/* Key Matrix Control (col 0..9, row 0..7) */
void     jes16_ti68k_set_key(jes16_ti68k_t *ti, int col, int row, bool down);
void     jes16_ti68k_clear_keys(jes16_ti68k_t *ti);

/* 24-Bit MC68000 Bus Read / Write */
uint8_t  jes16_ti68k_read8(jes16_ti68k_t *ti, uint32_t addr);
uint16_t jes16_ti68k_read16(jes16_ti68k_t *ti, uint32_t addr);
uint32_t jes16_ti68k_read32(jes16_ti68k_t *ti, uint32_t addr);
void     jes16_ti68k_write8(jes16_ti68k_t *ti, uint32_t addr, uint8_t val);
void     jes16_ti68k_write16(jes16_ti68k_t *ti, uint32_t addr, uint16_t val);
void     jes16_ti68k_write32(jes16_ti68k_t *ti, uint32_t addr, uint32_t val);
uint8_t  jes16_ti68k_peek8(const jes16_ti68k_t *ti, uint32_t addr);

/* Interrupts, Temporal Grayscale Sampling, LCD Render (640x480) & Audio */
int      jes16_ti68k_active_ipl(const jes16_ti68k_t *ti);
void     jes16_ti68k_int_ack(jes16_ti68k_t *ti, int level);
void     jes16_ti68k_sample_lcd_plane(jes16_ti68k_t *ti);
void     jes16_ti68k_render_fb(const jes16_ti68k_t *ti, uint32_t *fb_rgba_640x480);
void     jes16_ti68k_tick_audio(jes16_ti68k_t *ti, uint32_t samples);
uint32_t jes16_ti68k_drain_audio_f32(jes16_ti68k_t *ti, float *out_l, float *out_r, uint32_t max_frames);

#ifdef __cplusplus
}
#endif

#endif /* JES16_TI68K_H */
