#ifndef JES68K_TI68K_H
#define JES68K_TI68K_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * JES-68K — the chips around the processor of the TI-89, TI-89 Titanium, TI-92 Plus and Voyage 200.
 *
 * Always the second hardware generation (HW2) or, for the Titanium, the third (HW3): the display has its own memory
 * and the timers run from 524288 Hz. A dump of a first-generation calculator is told so in the block at $xx0104 that
 * names the machine, so that its software uses the ports that exist here.
 * The FPGA design in rtl/ti/ does the same; cosim/ti/ compares the two.
 * ============================================================================ */

#define JES68K_TI_RAM_SIZE       (256u * 1024u)
#define JES68K_TI_MAX_ROM_SIZE   (4u * 1024u * 1024u)
#define JES68K_TI_CPU_HZ         12000000u
#define JES68K_TI_TICK_HZ        16384u               /* 524288 Hz / 32: the fastest rate of the timer at $600017 */
#define JES68K_TI_LCD_TICKS      192u                 /* one picture: about 85 a second */
#define JES68K_TI_AUDIO_FRAMES   4096u
#define JES68K_TI_LCD_MEM        4096u

typedef enum {
    JES68K_TI_MODEL_92P  = 0, /* 240x128, 2 MB flash memory at $400000 */
    JES68K_TI_MODEL_89   = 1, /* 160x100, 2 MB at $200000 */
    JES68K_TI_MODEL_89T  = 2, /* 160x100, 4 MB at $800000 */
    JES68K_TI_MODEL_V200 = 3, /* 240x128, 4 MB at $200000 */
} jes68k_ti_model_t;

typedef struct {
    uint8_t          ram[JES68K_TI_RAM_SIZE];
    uint8_t         *rom;           /* flash memory: the software can program and erase it */
    uint32_t         rom_size;
    uint32_t         rom_base;
    uint32_t         start_ssp, start_pc;
    bool             rom_loaded;
    bool             is_builtin_os;
    bool             rom_overlay;   /* the first two reads after a reset come from the start vectors */
    jes68k_ti_model_t model;
    char             rom_label[48];

    /* Flash memory commands (Sharp LH28F320BF) */
    uint8_t          flash_mode;    /* what reads return: 0 contents, 1 status, 2 maker and type */
    uint8_t          flash_setup;   /* the command waiting for its second write: 0, $10 or $20 */
    bool             flash_locked;  /* protection: reading $1C0000 switches it on, writing off */
    uint64_t         flash_changed; /* one bit for each 64 KB block that differs from the file */

    /* Ports */
    uint8_t          io[32];        /* $600000 */
    uint8_t          io2[64];       /* $700000 */
    uint8_t          io3[256];      /* $710000, Titanium only */
    uint8_t          timer_val;     /* $600017 */

    uint32_t         ticks;
    uint32_t         clock_sec;     /* $710046: seconds since 1997 */
    uint32_t         clock_ticks;

    /* Display: its own copy of what is written to the chosen 4 KB window, and the last three pictures */
    uint8_t          lcd_mem[JES68K_TI_LCD_MEM];
    uint8_t          lcd_hist[3][JES68K_TI_LCD_MEM];
    uint8_t          lcd_slot;
    uint32_t         lcd_frames;

    /* Keys: bit n of key_matrix[c] is row n of column c */
    uint8_t          key_matrix[10];
    bool             on_key_down;

    /* Interrupts: bit n is level n */
    uint8_t          pending;
    bool             irq_changed;   /* set when a write changed them: the processor's lines need an update */
    bool             sleeping;
    uint8_t          wake_mask;
    uint32_t         ai1_count;

    /* On the board's MC68030: the monitor (boot/ti68k_monitor) and its memory */
    bool             on_68030;
    uint8_t          mon[8192];

    /* Sound: the two lines of the link port, averaged over each sample */
    uint32_t       (*cycles_now)(void); /* processor cycles since the last tick, NULL without a processor */
    uint32_t         cpu_ahead, tick_frac, frame_frac; /* the machine loop's place in time */
    uint32_t         snd_cycle;
    uint64_t         snd_time, snd_acc[2];
    float            snd_in[2], snd_out[2];
    int16_t          audio_l[JES68K_TI_AUDIO_FRAMES];
    int16_t          audio_r[JES68K_TI_AUDIO_FRAMES];
    uint32_t         audio_head;
    uint32_t         audio_tail;
    uint32_t         audio_count;
} jes68k_ti68k_t;

void     jes68k_ti68k_init(jes68k_ti68k_t *ti);
void     jes68k_ti68k_destroy(jes68k_ti68k_t *ti);
void     jes68k_ti68k_reset(jes68k_ti68k_t *ti);

bool     jes68k_ti68k_load_builtin_os(jes68k_ti68k_t *ti);
/* A ROM dump, one of TI's upgrade files (.89u, .9xu, .v2u) or a bare system image (.tib). The contents decide, not the name. */
bool     jes68k_ti68k_load_rom(jes68k_ti68k_t *ti, const uint8_t *data, size_t len, const char *filename);

/* Keys by their place in the matrix (col 0..9, row 0..7); ON is separate, as in the calculator. */
void     jes68k_ti68k_set_key(jes68k_ti68k_t *ti, int col, int row, bool down);
void     jes68k_ti68k_set_on_key(jes68k_ti68k_t *ti, bool down);
void     jes68k_ti68k_clear_keys(jes68k_ti68k_t *ti);

uint8_t  jes68k_ti68k_read8(jes68k_ti68k_t *ti, uint32_t addr);
uint16_t jes68k_ti68k_read16(jes68k_ti68k_t *ti, uint32_t addr);
uint32_t jes68k_ti68k_read32(jes68k_ti68k_t *ti, uint32_t addr);
void     jes68k_ti68k_write8(jes68k_ti68k_t *ti, uint32_t addr, uint8_t val);
void     jes68k_ti68k_write16(jes68k_ti68k_t *ti, uint32_t addr, uint16_t val);
void     jes68k_ti68k_write32(jes68k_ti68k_t *ti, uint32_t addr, uint32_t val);
uint8_t  jes68k_ti68k_peek8(const jes68k_ti68k_t *ti, uint32_t addr); /* RAM and flash memory only, changes nothing */

void     jes68k_ti68k_tick(jes68k_ti68k_t *ti);              /* JES68K_TI_TICK_HZ times a second */
int      jes68k_ti68k_active_ipl(const jes68k_ti68k_t *ti);
void     jes68k_ti68k_int_ack(jes68k_ti68k_t *ti, int level);
bool     jes68k_ti68k_cpu_sleeps(jes68k_ti68k_t *ti);        /* stopped through $600005, nothing has woken it yet */

/* What the MC68030 reaches in supervisor mode from $80000000 on */
uint16_t jes68k_ti68k_mon_read16(jes68k_ti68k_t *ti, uint32_t addr);
void     jes68k_ti68k_mon_write8(jes68k_ti68k_t *ti, uint32_t addr, uint8_t val);

/* The picture's size in dots, how large one dot is drawn, and where, in the 640x480 picture */
void     jes68k_ti68k_lcd_place(const jes68k_ti68k_t *ti, int *w, int *h, int *scale, int *ox, int *oy);
void     jes68k_ti68k_render_fb(const jes68k_ti68k_t *ti, uint32_t *fb_rgba_640x480);

void     jes68k_ti68k_sound_until(jes68k_ti68k_t *ti, uint32_t cycle); /* cycles since the last tick */
void     jes68k_ti68k_sound_next_tick(jes68k_ti68k_t *ti, uint32_t cycles);
uint32_t jes68k_ti68k_drain_audio_f32(jes68k_ti68k_t *ti, float *out_l, float *out_r, uint32_t max_frames);

#ifdef __cplusplus
}
#endif

#endif /* JES68K_TI68K_H */
