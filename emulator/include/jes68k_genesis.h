#ifndef JES68K_GENESIS_H
#define JES68K_GENESIS_H

#include "jes68k_z80.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * JES-68K — Sega Genesis / Mega Drive Hardware Core (MC68000 @ 7.67 MHz)
 * Authentic VDP (315-5313), 3/6-Button Joypads, SSF2 Mapper + SRAM,
 * SN76489 PSG, YM2612 6-Ch 4-Op FM + Ch6 DAC, and Open-Source 68k Demo Cart.
 * ============================================================================ */

#define JES68K_GEN_MAX_ROM_SIZE   (8u * 1024u * 1024u) /* Up to 8 MB cart ROM */
#define JES68K_GEN_WRAM_SIZE      (64u * 1024u)        /* 64 KB 68000 Work RAM */
#define JES68K_GEN_Z80_RAM_SIZE   (8u * 1024u)         /* 8 KB Z80 Sound RAM */
#define JES68K_GEN_SRAM_SIZE      (64u * 1024u)        /* 64 KB Battery SRAM */
#define JES68K_GEN_VRAM_SIZE      (64u * 1024u)        /* 64 KB VDP VRAM */

#define JES68K_GEN_CPU_HZ         7670454u             /* NTSC MC68000 clock */
#define JES68K_GEN_SCANLINES      262u                 /* NTSC 262 lines @ 60 Hz */
#define JES68K_GEN_CYCLES_PER_LN  488u                 /* ~7.67 MHz / (60 * 262) */
#define JES68K_AUDIO_RATE         44100u
#define JES68K_AUDIO_RING_FRAMES  4096u

/* Genesis 6-button joypad bitmask (active-high in host API — matches jes68k_bt.h 1:1!) */
#ifndef JES68K_PAD_UP
#define JES68K_PAD_UP     (1u << 0)
#define JES68K_PAD_DOWN   (1u << 1)
#define JES68K_PAD_LEFT   (1u << 2)
#define JES68K_PAD_RIGHT  (1u << 3)
#define JES68K_PAD_B      (1u << 4)
#define JES68K_PAD_C      (1u << 5)
#define JES68K_PAD_A      (1u << 6)
#define JES68K_PAD_START  (1u << 7)
#define JES68K_PAD_Z      (1u << 8)
#define JES68K_PAD_Y      (1u << 9)
#define JES68K_PAD_X      (1u << 10)
#define JES68K_PAD_MODE   (1u << 11)
#endif

/* SN76489 Programmable Sound Generator */
typedef struct {
    uint16_t tone_period[3];
    uint16_t tone_cnt[3];
    int8_t   tone_out[3];
    uint8_t  vol[4];           /* 0 = max, 15 = mute */
    uint8_t  noise_ctrl;
    uint16_t noise_lfsr;
    uint16_t noise_cnt;
    uint8_t  latch_reg;        /* 0..7 */
    double   clock_accum;
    uint32_t writes;
} jes68k_psg_t;

/* YM2612 6-Channel 4-Operator FM Synthesizer + Ch6 PCM DAC */
typedef struct {
    uint8_t  dt_mul;           /* 0x30: DT1 [6:4], MUL [3:0] */
    uint8_t  tl;               /* 0x40: Total Level (0..127, 0.75 dB/step) */
    uint8_t  ks_ar;            /* 0x50: KS [7:6], AR [4:0] */
    uint8_t  am_d1r;           /* 0x60: AM [7], D1R [4:0] */
    uint8_t  d2r;              /* 0x70: D2R [4:0] */
    uint8_t  d1l_rr;           /* 0x80: D1L/SL [7:4], RR [3:0] */
    uint8_t  ssg_eg;           /* 0x90: SSG-EG */
    double   phase;            /* radians 0 .. 2*PI */
    double   att;              /* 10-bit hardware attenuation 0.0 (max) .. 1023.0 (-96 dB) */
    uint8_t  env_state;        /* 0=OFF, 1=ATTACK, 2=DECAY, 3=SUSTAIN, 4=RELEASE */
    bool     key_on;           /* Edge-triggered key-on state */
    double   last_out;
    double   prev_out;
} jes68k_ym_op_t;

typedef struct {
    jes68k_ym_op_t op[4];
    uint16_t fnum;
    uint8_t  block;
    uint16_t op_fnum[4];       /* Ch3 Special Mode per-op frequencies */
    uint8_t  op_block[4];
    uint8_t  op_fnum_hi[4];
    uint8_t  fb_alg;           /* 0xB0: feedback [5:3], algorithm [2:0] */
    uint8_t  pan;              /* 0xB4: bit7=L, bit6=R, AMS/FMS */
    uint8_t  fnum_hi_latch;
} jes68k_ym_ch_t;

typedef struct {
    uint8_t       addr_latch[2];
    jes68k_ym_ch_t ch[6];
    uint8_t       dac_sample;
    bool          dac_enable;
    uint8_t       timer_a_hi;
    uint8_t       timer_a_lo;
    uint8_t       timer_b;
    uint8_t       timer_ctrl;
    uint8_t       status;          /* bit0=Timer A overflow, bit1=Timer B overflow */
    double        timer_a_cnt;     /* microseconds remaining */
    double        timer_b_cnt;     /* microseconds remaining */
    float         lp_l;            /* Model 1 Genesis analog output low-pass state */
    float         lp_r;
    uint32_t      writes;
} jes68k_ym2612_t;

/* Sega 315-5313 Video Display Processor (VDP) */
typedef struct {
    uint8_t  vram[JES68K_GEN_VRAM_SIZE];
    uint16_t cram[64];
    uint32_t cram_rgba[64];        /* Normal 0xAABBGGRR little-endian */
    uint32_t cram_rgba_shadow[64]; /* Shadow/Highlight half-bright */
    uint32_t cram_rgba_hilite[64]; /* Shadow/Highlight boosted */
    uint16_t vsram[40];
    uint8_t  reg[24];

    uint8_t  cmd_code;         /* 6-bit VDP access code */
    uint16_t cmd_addr;         /* 16-bit VDP address register */
    bool     cmd_pending;      /* Second control word pending */
    uint16_t cmd_latch;        /* First control word */
    bool     dma_fill_pending;

    uint16_t status;
    bool     vint_pending;
    bool     hint_pending;
    int16_t  hint_counter;
    uint16_t cur_line;
    uint16_t h_counter;
    uint32_t frame_cnt;
    uint32_t dma_transfers;
} jes68k_vdp_t;

/* Complete Sega Genesis Subsystem State */
typedef struct {
    uint8_t       *rom;
    uint32_t       rom_size;
    uint8_t        rom_banks[8];   /* SSF2 512 KB bank selector */
    bool           sram_enabled;
    bool           sram_writable;
    bool           sram_present;
    bool           rom_loaded;
    bool           is_demo_rom;
    char           cart_title[49];

    uint8_t        wram[JES68K_GEN_WRAM_SIZE];
    uint8_t        z80_ram[JES68K_GEN_Z80_RAM_SIZE];
    uint8_t        sram[JES68K_GEN_SRAM_SIZE];

    jes68k_z80_t    z80;
    uint16_t       z80_bank;       /* 9-bit 68k bank register ($6000) */
    bool           z80_busreq;
    bool           z80_reset_n;
    uint32_t       z80_irq_lines;  /* VBlank Z80 /INT pulse duration */

    /* 3/6-button joypad state */
    uint16_t       pad_state[2];
    uint8_t        io_data[3];
    uint8_t        io_ctrl[3];
    uint8_t        pad_th_cnt[2];

    jes68k_vdp_t    vdp;
    jes68k_psg_t    psg;
    jes68k_ym2612_t ym;

    /* 44.1 kHz Stereo PCM Ring Buffer (drained by WebAudio) */
    int16_t        audio_l[JES68K_AUDIO_RING_FRAMES];
    int16_t        audio_r[JES68K_AUDIO_RING_FRAMES];
    uint32_t       audio_head;
    uint32_t       audio_tail;
    uint32_t       audio_count;
    double         audio_phase;
} jes68k_genesis_t;

void     jes68k_genesis_init(jes68k_genesis_t *gen);
void     jes68k_genesis_destroy(jes68k_genesis_t *gen);
void     jes68k_genesis_reset(jes68k_genesis_t *gen);

bool     jes68k_genesis_load_rom(jes68k_genesis_t *gen, const uint8_t *data, size_t len);
bool     jes68k_genesis_load_demo_rom(jes68k_genesis_t *gen);

void     jes68k_genesis_set_pad(jes68k_genesis_t *gen, int port, uint16_t buttons);

/* 24-bit MC68000 Bus Read / Write */
uint8_t  jes68k_genesis_read8(jes68k_genesis_t *gen, uint32_t addr);
uint16_t jes68k_genesis_read16(jes68k_genesis_t *gen, uint32_t addr);
uint32_t jes68k_genesis_read32(jes68k_genesis_t *gen, uint32_t addr);
void     jes68k_genesis_write8(jes68k_genesis_t *gen, uint32_t addr, uint8_t val);
void     jes68k_genesis_write16(jes68k_genesis_t *gen, uint32_t addr, uint16_t val);
void     jes68k_genesis_write32(jes68k_genesis_t *gen, uint32_t addr, uint32_t val);
uint8_t  jes68k_genesis_peek8(const jes68k_genesis_t *gen, uint32_t addr);

/* Interrupts, Scanline Video, and 44.1 kHz Audio */
int      jes68k_genesis_active_ipl(const jes68k_genesis_t *gen);
void     jes68k_genesis_int_ack(jes68k_genesis_t *gen, int level);
void     jes68k_genesis_render_scanline(jes68k_genesis_t *gen, uint16_t line, uint32_t *fb_rgba_640x480);
void     jes68k_genesis_fill_overscan(jes68k_genesis_t *gen, uint32_t *fb_rgba_640x480);
void     jes68k_genesis_tick_audio(jes68k_genesis_t *gen, uint32_t samples);
uint32_t jes68k_genesis_drain_audio_f32(jes68k_genesis_t *gen, float *out_l, float *out_r, uint32_t max_frames);

/* Direct audio chip & Z80 hooks (also usable from JES-68K Crossover Mode!) */
void     jes68k_psg_write(jes68k_psg_t *psg, uint8_t val);
void     jes68k_ym2612_write(jes68k_ym2612_t *ym, uint32_t port, uint8_t val);
uint8_t  jes68k_ym2612_read_status(const jes68k_ym2612_t *ym);
void     jes68k_ym2612_tick_us(jes68k_ym2612_t *ym, double us);
void     jes68k_genesis_step_z80(jes68k_genesis_t *gen, int cycles);

#ifdef __cplusplus
}
#endif

#endif /* JES68K_GENESIS_H */
