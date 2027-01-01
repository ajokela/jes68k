#ifndef JES68K_AMIGA_H
#define JES68K_AMIGA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * JES-68K — Commodore Amiga 3000 ("ECS Workstation") Hardware Core
 * Runs on our authentic MC68030RC (25 MHz) + MC68882 FPU core!
 * Implements:
 *   - 2 MB Chip RAM (0x0000_0000..0x001F_FFFF, ROM overlay at reset via CIA-A OVL)
 *   - 16 MB 32-Bit Ramsey Fast RAM (0x0700_0000..0x07FF_FFFF) + Ramsey Rev 04 regs
 *   - 512 KB Main Kickstart ROM (0x00F8_0000) + optional 512 KB Ext ROM (0x00E0_0000)
 *     Supports open-source AROS m68k AND real Commodore A3000 Kickstart 2.04 / 3.1!
 *   - ECS Agnus 8372B (2MB) + Super Denise 8373 + Paula 8364:
 *       * Per-scanline Copper coprocessor (MOVE, WAIT, SKIP)
 *       * Full ECS Blitter (256-minterm Area + Fill + Bresenham Line Mode + BZERO)
 *       * Bitplanes (Lores/Hires/SuperHires/HAM6/EHB/DualPF/Interlace) + 8 Sprites
 *       * Paula 4-Channel 8-bit Stereo DMA Audio -> 44.1 kHz WebAudio
 *       * Paula MFM Floppy DMA (DF0: standard 880 KB .ADF images!)
 *   - Dual MOS 8520 CIAs (Timers A/B, TOD, Keyboard serial handshake, Mouse/Floppy)
 *   - A3000 Ricoh RP5C01 BattClock RTC + 26x4-bit NVRAM + SuperDMAC/WD33C93 stub
 * ============================================================================ */

#define JES68K_AMIGA_CHIP_SIZE     (2u * 1024u * 1024u)   /* 2 MB Chip RAM @ emu->ram[0x00000000] */
#define JES68K_AMIGA_FAST_BASE     0x07000000u            /* 16 MB 32-bit A3000 Ramsey Fast RAM */
#define JES68K_AMIGA_FAST_SIZE     (16u * 1024u * 1024u)
#define JES68K_AMIGA_FAST_RAM_OFF  0x01000000u            /* Backed at emu->ram[16MB..32MB] */
#define JES68K_AMIGA_ROM_SIZE      (512u * 1024u)         /* 512 KB Main Kickstart @ 0x00F80000 */
#define JES68K_AMIGA_EXT_SIZE      (512u * 1024u)         /* 512 KB Extended ROM @ 0x00E00000 */
#define JES68K_AMIGA_ADF_SIZE      (80u * 2u * 11u * 512u)/* 901,120 bytes standard DD ADF */
#define JES68K_AMIGA_AUDIO_FRAMES  4096u
#define JES68K_AMIGA_KBD_Q_SIZE    64u

struct jes68k_emu;

/* MOS 8520 CIA (CIA-A @ 0xBFE001, CIA-B @ 0xBFD000) */
typedef struct {
    uint8_t  pra, prb, ddra, ddrb;
    uint16_t ta, ta_latch;
    uint16_t tb, tb_latch;
    uint32_t tod;
    uint32_t tod_latch;
    uint32_t tod_alarm;
    bool     tod_latched;
    bool     tod_stopped;
    uint8_t  sdr;
    uint8_t  icr_data;   /* Pending IRQ flags (bits 0..4) */
    uint8_t  icr_mask;   /* Enabled IRQ mask (bits 0..4) */
    uint8_t  cra, crb;
    uint32_t eclk_rem;   /* Sub-E-clock CPU cycle remainder */
    uint8_t  sp_delay;   /* Keyboard handshake shift delay */
} jes68k_cia8520_t;

/* Paula Audio Channel (0..3) */
typedef struct {
    uint32_t lc;         /* Reload location in Chip RAM */
    uint32_t ptr;        /* Active DMA pointer */
    uint16_t len;        /* Reload length (words) */
    uint16_t cnt;        /* Remaining words */
    uint16_t per;        /* Sample period (color clocks / 2) */
    uint16_t vol;        /* Volume 0..64 */
    uint16_t dat;        /* Current word (2 signed 8-bit samples) */
    int8_t   cur_samp;
    uint8_t  byte_sel;
    double   phase;
    bool     active;
} jes68k_paula_ch_t;

/* DF0: Amiga DD Floppy Drive (MFM-encoded from 880 KB .ADF) */
typedef struct {
    uint8_t *adf;        /* 901,120 bytes if inserted, else NULL */
    uint32_t adf_size;
    bool     inserted;
    bool     motor;
    bool     selected;
    bool     disk_changed;
    uint8_t  cyl;        /* 0..79 */
    uint8_t  side;       /* 0..1 */
    uint8_t  prev_prb;
    uint32_t id_bit_pos;
    uint32_t dskpt;
    uint16_t dsklen;
    uint16_t dsklen_prev;
    uint16_t dsksync;
    uint16_t adkcon;
    uint16_t dskbytr;
    uint32_t track_pos;
    uint8_t  mfm_track[12800]; /* ~11,968 bytes MFM per DD track */
    uint32_t mfm_len;
    int      mfm_cyl;
    int      mfm_side;
} jes68k_amiga_floppy_t;

typedef struct {
    uint8_t  *rom;           /* 512 KB Main Kickstart ROM (0x00F80000) */
    uint8_t  *ext_rom;       /* 512 KB Extended ROM (0x00E00000, AROS) */
    bool      rom_loaded;
    bool      ext_rom_loaded;
    char      rom_label[64];

    /* Dual 8520 CIAs */
    jes68k_cia8520_t ciaa;
    jes68k_cia8520_t ciab;

    /* A3000 Ramsey / Gary / BattClock RP5C01 / SuperDMAC + WD33C93A SCSI */
    uint8_t   ramsey_ctrl;   /* 0x00DE0003: bit 3 = 1Mx4 (16MB) */
    uint8_t   ramsey_ver;    /* 0x00DE0043: 0x0D (Rev 04) */
    uint8_t   gary_regs[8];
    uint8_t   sdmac_dawr;
    uint32_t  sdmac_wtc;
    uint8_t   sdmac_cntr;    /* 0x00DD000B: bit 2 (0x04) = INTEN */
    uint8_t   sdmac_istr;    /* 0x00DD001F: bit 6 INT_P, bit 4 INTS */
    uint8_t   wd_addr;       /* WD33C93A register pointer (0x00DD0049) */
    uint8_t   wd_aux;        /* WD33C93A AUXSTATUS: bit 7 INT */
    uint8_t   wd_regs[32];   /* WD33C93A registers (0x17=SCSI_STATUS, 0x18=CMD) */
    uint8_t   rtc_mode;      /* RP5C01 reg 0xD */
    uint8_t   rtc_bank[4][16];
    uint64_t  rtc_unix_sec;
    uint32_t  rtc_frame_cnt;

    /* Custom Chip Core State (0x00DFF000..0x00DFF1FF) */
    uint16_t  dmacon;
    uint16_t  intena;
    uint16_t  intreq;
    uint16_t  adkcon;
    uint16_t  vpos;          /* Current scanline 0..261 (NTSC) / 0..311 (PAL) */
    uint16_t  hpos;          /* Horizontal beam 0..226 */
    bool      lof;           /* Long-frame interlace toggle */
    bool      pal_mode;      /* false = NTSC 60Hz (262 lines), true = PAL 50Hz (312 lines) */
    uint32_t  frame_cnt;

    /* Copper Coprocessor */
    uint32_t  cop1lc;
    uint32_t  cop2lc;
    uint32_t  cop_pc;
    uint16_t  copcon;
    bool      cop_waiting;
    uint16_t  cop_wait_vp;
    uint16_t  cop_wait_hp;
    uint16_t  cop_wait_vmask;
    uint16_t  cop_wait_hmask;
    uint32_t  cop_instrs;

    /* ECS Blitter */
    uint16_t  bltcon0;
    uint16_t  bltcon1;
    uint16_t  bltafwm;
    uint16_t  bltalwm;
    uint32_t  bltapt, bltbpt, bltcpt, bltdpt;
    int16_t   bltamod, bltbmod, bltcmod, bltdmod;
    uint16_t  bltadat, bltbdat, bltcdat;
    uint16_t  bltsizv;
    bool      blt_zero;
    uint32_t  blt_ops;

    /* ECS Denise Video + 8 Sprites */
    uint16_t  diwstrt, diwstop, diwhigh;
    uint16_t  ddfstrt, ddfstop;
    uint16_t  bplcon0, bplcon1, bplcon2, bplcon3;
    int16_t   bpl1mod, bpl2mod;
    uint32_t  bplpt[6];
    uint16_t  bpldat[6];
    uint16_t  color[32];     /* 12-bit 0x0RGB Amiga palette */
    uint32_t  sprpt[8];
    uint16_t  sprpos[8];
    uint16_t  sprctl[8];
    uint16_t  sprdata[8];
    uint16_t  sprdatb[8];
    bool      spr_armed[8];
    bool      diwhigh_written;

    /* Mouse & Keyboard Input */
    uint8_t   mouse_x;       /* 8-bit quadrature counter */
    uint8_t   mouse_y;
    int32_t   mouse_abs_x;   /* Target 640x480 canvas X from browser */
    int32_t   mouse_abs_y;   /* Target 640x480 canvas Y from browser */
    bool      mouse_abs_valid;
    int32_t   spr0_cur_x;    /* Measured live SPR0 hardware pointer X (640x480 canvas) */
    int32_t   spr0_cur_y;    /* Measured live SPR0 hardware pointer Y (640x480 canvas) */
    int32_t   mouse_inflight_x; /* Last frame's in-flight JOY0DAT step (1-frame pipeline compensation) */
    int32_t   mouse_inflight_y;
    bool      spr0_valid;
    bool      mouse_lbtn;
    bool      mouse_rbtn;
    bool      mouse_mbtn;
    uint16_t  joy1_mask;     /* Port 1 Digital Joystick (canonical JES68K_PAD_* bits from BT/USB gamepad) */
    uint16_t  potgo;
    uint8_t   kbd_q[JES68K_AMIGA_KBD_Q_SIZE];
    uint8_t   kbd_head;
    uint8_t   kbd_tail;
    uint8_t   kbd_cnt;
    bool      kbd_wait_ack;
    uint32_t  kbd_ack_timeout;

    /* Paula Audio + DF0 Floppy */
    jes68k_paula_ch_t     aud[4];
    float                audio_l[JES68K_AMIGA_AUDIO_FRAMES];
    float                audio_r[JES68K_AMIGA_AUDIO_FRAMES];
    uint32_t             audio_rd;
    uint32_t             audio_wr;
    jes68k_amiga_floppy_t df0;

    /* Serial Debug Capture (SERDAT 0xDFF030 -> VT100/UART log for AROS/Kickstart debug!) */
    char      ser_log[2048];
    uint32_t  ser_len;
} jes68k_amiga_t;

/* Lifecycle */
bool     jes68k_amiga_init(jes68k_amiga_t *a);
void     jes68k_amiga_destroy(jes68k_amiga_t *a);
void     jes68k_amiga_reset(struct jes68k_emu *emu);
void     jes68k_amiga_cpu_reset_instr(struct jes68k_emu *emu);

/* Media Loaders */
bool     jes68k_amiga_load_rom(jes68k_amiga_t *a, const uint8_t *rom, size_t len, const char *label);
bool     jes68k_amiga_load_ext_rom(jes68k_amiga_t *a, const uint8_t *ext, size_t len);
bool     jes68k_amiga_insert_adf(jes68k_amiga_t *a, const uint8_t *adf, size_t len);
void     jes68k_amiga_eject_adf(jes68k_amiga_t *a);

/* Bus Access (MC68030 <-> Amiga 3000 Physical Map) */
uint8_t  jes68k_amiga_read8(struct jes68k_emu *emu, uint32_t addr);
uint16_t jes68k_amiga_read16(struct jes68k_emu *emu, uint32_t addr);
uint32_t jes68k_amiga_read32(struct jes68k_emu *emu, uint32_t addr);
void     jes68k_amiga_write8(struct jes68k_emu *emu, uint32_t addr, uint8_t val);
void     jes68k_amiga_write16(struct jes68k_emu *emu, uint32_t addr, uint16_t val);
void     jes68k_amiga_write32(struct jes68k_emu *emu, uint32_t addr, uint32_t val);
uint8_t  jes68k_amiga_peek8(const struct jes68k_emu *emu, uint32_t addr);

/* Interrupts, Scanline Execution, Video & Audio */
int      jes68k_amiga_active_ipl(const jes68k_amiga_t *a);
void     jes68k_amiga_step_frame(struct jes68k_emu *emu);
uint32_t jes68k_amiga_drain_audio_f32(jes68k_amiga_t *a, float *out_l, float *out_r, uint32_t max_frames);

/* Input Injection (Amiga rawkey 0x00..0x67, Mouse relative/buttons, Port 1 Joystick) */
void     jes68k_amiga_key(jes68k_amiga_t *a, uint8_t rawkey, bool down);
void     jes68k_amiga_mouse_delta(jes68k_amiga_t *a, int dx, int dy, int lbtn, int rbtn);
void     jes68k_amiga_mouse_abs(jes68k_amiga_t *a, int x, int y, int lbtn, int rbtn);
void     jes68k_amiga_set_joystick(jes68k_amiga_t *a, uint16_t pad_mask);

#ifdef __cplusplus
}
#endif

#endif /* JES68K_AMIGA_H */
