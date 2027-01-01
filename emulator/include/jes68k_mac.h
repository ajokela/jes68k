#ifndef JES68K_MAC_H
#define JES68K_MAC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * JES-68K — Classic Macintosh IIci / System 7 Hardware Core
 * Runs on our authentic MC68030RC (25 MHz) + PMMU + MC68882 FPU core!
 * Implements:
 *   - 16 MB Bank A RAM (0x0000_0000, hosts RBV VRAM) + 48 MB Bank B RAM (0x0400_0000)
 *   - 512 KB Mac IIci ROM (0x4080_0000, overlaid at 0x0000_0000 on reset)
 *   - VIA1 (6522 @ 0x5000_0000): 60 Hz VBL, 1 Hz RTC/256B XPRAM, ADB Keyboard & Mouse
 *   - RBV (0x5002_6000) + Ariel RAMDAC CLUT (0x5002_4000): 640x480 1/2/4/8-bit Color QuickDraw
 *   - NCR 5380 SCSI (0x5001_0000 + Pseudo-DMA 0x5000_6000 / 0x5001_2000) -> 512 MB sparse disk
 *   - Zilog 8530 SCC (0x5000_4000) + Apple Sound Chip ASC (0x5001_4000) -> 44.1 kHz Stereo PCM
 *   - Built-in 100% original open-source Mac IIci Diagnostic / Desktop Self-Test ROM
 * ============================================================================ */

#define JES68K_MAC_MAX_ROM_SIZE   (1024u * 1024u) /* Up to 1 MB Mac ROM (512 KB IIci typical) */
#ifndef JES68K_MAC_BANKA_SIZE                     /* the board's Mac has 8 + 8 MB, see docs/07-fpga-systems-plan.md */
#define JES68K_MAC_BANKA_SIZE     (16u * 1024u * 1024u)
#define JES68K_MAC_BANKB_SIZE     (48u * 1024u * 1024u)
#endif
#define JES68K_MAC_BANKB_BASE     0x04000000u
#define JES68K_MAC_AUDIO_FRAMES   4096u

/* Forward declaration of sparse disk backend (reuses VirtIO-blk 512 MB sparse store!) */
struct jes68k_emu;

/* 6522 VIA1 State (0x5000_0000) */
typedef struct {
    uint8_t  orb, irb;
    uint8_t  ora, ira;
    uint8_t  ddrb, ddra;
    uint16_t t1c, t1l;
    uint16_t t2c, t2l;
    bool     t1_active;
    bool     t2_active;
    bool     t1_load;          /* The next clock loads the counter */
    bool     t2_load;
    uint64_t t_last_eclk;      /* Cycle-exact VIA1 E-clock (cpu_cycles >> 5) sync point */
    uint8_t  sr;
    uint8_t  acr, pcr;
    uint8_t  ifr, ier;
} jes68k_via1_t;

/* Apple RTC + 256-Byte Extended PRAM Serial Transceiver */
typedef struct {
    uint32_t seconds;          /* Seconds since 1904-01-01 */
    uint8_t  pram[256];
    uint8_t  write_protect;
    uint8_t  shift_in;
    uint8_t  shift_out;
    uint8_t  bit_cnt;
    uint8_t  state;            /* 0=IDLE, 1=CMD, 2=XADDR, 3=WRITE, 4=READ */
    uint8_t  cmd;
    uint8_t  xaddr;
    bool     prev_clk;
} jes68k_mac_rtc_t;

/* Apple Desktop Bus (ADB) Keyboard (Dev 2) + Mouse (Dev 3) */
#define JES68K_ADB_KEY_Q_SIZE 64u

typedef struct {
    uint8_t  state;            /* Current VIA1 ST1:ST0 state */
    uint8_t  cmd;
    uint8_t  polled;           /* Address of the last Talk: while the bus is idle, this device is asked again and again */
    uint8_t  buf[8];
    uint8_t  buf_len;
    uint8_t  buf_pos;
    bool     sending;
    bool     int_line;         /* VIA1 Port B bit 3 (/ADB_INT): 1=data/idle, 0=EOP/timeout/SRQ */
    uint32_t sr_delay_cycles;  /* Cycles until VIA1 SR IRQ fires (prevents synchronous IRQ storm) */

    /* Device 2: Keyboard */
    uint8_t  kbd_addr;
    uint8_t  kbd_handler;
    uint8_t  key_q[JES68K_ADB_KEY_Q_SIZE];
    uint8_t  key_head;
    uint8_t  key_tail;
    uint8_t  key_cnt;

    /* Device 3: Mouse */
    uint8_t  mouse_addr;
    uint8_t  mouse_handler;
    int32_t  mouse_dx;
    int32_t  mouse_dy;
    bool     mouse_btn;        /* true = pressed */
    bool     mouse_dirty;
} jes68k_adb_t;

/* Mac IIci RBV (0x5002_6000) + Ariel RAMDAC CLUT (0x5002_4000) */
typedef struct {
    uint8_t  buf_b;
    uint8_t  sifr;             /* Slot IRQ flags */
    uint8_t  ifr;              /* VIA2-compatible IRQ flags */
    uint8_t  mon_p;            /* Monitor sense + video depth (bits 2..0: 0=1b,1=2b,2=4b,3=8b) */
    uint8_t  sier;
    uint8_t  ier;

    uint8_t  clut_idx;
    uint8_t  clut_sub;         /* 0=R, 1=G, 2=B */
    uint8_t  clut_r[256];
    uint8_t  clut_g[256];
    uint8_t  clut_b[256];
    uint32_t clut_rgba[256];   /* Pre-packed 0xAABBGGRR little-endian */
} jes68k_rbv_t;

/* NCR 5380 SCSI Controller + SCSI-1 ID 0 Hard Disk Target */
typedef enum {
    SCSI_PHASE_BUS_FREE = 0,
    SCSI_PHASE_COMMAND  = 1,
    SCSI_PHASE_DATA_IN  = 2,
    SCSI_PHASE_DATA_OUT = 3,
    SCSI_PHASE_STATUS   = 4,
    SCSI_PHASE_MSG_IN   = 5,
} jes68k_scsi_phase_t;

typedef struct {
    uint8_t            out_data;
    uint8_t            icr;        /* Initiator Command Register (reg 1) */
    uint8_t            mr2;        /* Mode Register 2 (reg 2) */
    uint8_t            tcr;        /* Target Command Register (reg 3) */
    uint8_t            ser;        /* Select Enable Register (reg 4) */
    bool               bsy;
    bool               sel;
    bool               irq;
    uint8_t            target_id;
    jes68k_scsi_phase_t phase;

    uint8_t            cdb[12];
    uint32_t           cdb_len;
    uint32_t           cdb_pos;

    uint8_t            data_buf[65536];
    uint32_t           data_len;
    uint32_t           data_pos;
    uint64_t           lba;            /* The next sector, and how many are still to come after what is in data_buf */
    uint32_t           blocks_left;
    uint32_t           write_blocks;   /* Sectors that data_buf is waiting for */
    uint8_t            status_byte;
    uint8_t            msg_byte;
    uint8_t            sense_key;
    uint8_t            sense_asc;

    uint32_t           cmds_executed;
    uint32_t           sectors_read;
    uint32_t           sectors_written;
} jes68k_scsi_t;

/* Apple Sound Chip (ASC @ 0x5001_4000) */
typedef struct {
    uint8_t  fifo_a[1024];
    uint8_t  fifo_b[1024];
    uint16_t fa_head, fa_tail, fa_cnt;
    uint16_t fb_head, fb_tail, fb_cnt;
    uint8_t  regs[64];
    uint32_t wt_phase[4];
    uint32_t wt_inc[4];
    uint8_t  mode;             /* 0=off, 1=FIFO, 2=wavetable */
    uint8_t  ctrl;
    uint8_t  volume;           /* Bits 7..5 */
    int16_t  out_l, out_r;     /* What can be heard until the next sample */
    double   sample_accum;

    int16_t  audio_l[JES68K_MAC_AUDIO_FRAMES];
    int16_t  audio_r[JES68K_MAC_AUDIO_FRAMES];
    uint32_t audio_head;
    uint32_t audio_tail;
    uint32_t audio_count;
} jes68k_asc_t;

/* Complete Classic Macintosh IIci Subsystem State */
typedef struct {
    uint8_t        *rom;
    uint32_t        rom_size;
    bool            rom_loaded;
    bool            is_selftest_rom;
    bool            rom_overlay;
    char            rom_label[48];

    jes68k_via1_t    via1;
    jes68k_mac_rtc_t rtc;
    jes68k_adb_t     adb;
    jes68k_rbv_t     rbv;
    jes68k_scsi_t    scsi;
    jes68k_asc_t     asc;
    uint8_t         scc_rr[16];
    uint8_t         scc_wr[16];
    uint8_t         scc_ptr[2];

    /* IWM / SWIM Floppy Controller (0x5001_6000) */
    uint8_t         iwm_mode;
    uint8_t         iwm_q6;
    uint8_t         iwm_q7;
    uint8_t         iwm_motor;
    uint8_t         iwm_drive;
    uint8_t         iwm_phases;

    uint32_t        frame_cnt;
    uint32_t        vbl_cycle_accum;
    uint32_t        sec_frame_cnt;
    uint64_t        chunk_start_cycles;
    uint32_t        chunk_budget;
} jes68k_mac_t;

void     jes68k_mac_init(jes68k_mac_t *mac);
void     jes68k_mac_destroy(jes68k_mac_t *mac);
void     jes68k_mac_reset(jes68k_mac_t *mac);

bool     jes68k_mac_load_rom(jes68k_mac_t *mac, const uint8_t *data, size_t len, const char *label);
bool     jes68k_mac_load_selftest_rom(jes68k_mac_t *mac);

/* Host Input -> Apple Desktop Bus (ADB) + 1:1 Absolute Pointer Sync for Classic Mac OS */
void     jes68k_mac_adb_key(jes68k_mac_t *mac, uint8_t mac_keycode, bool down);
void     jes68k_mac_adb_mouse(jes68k_mac_t *mac, int dx, int dy, int btn_state); /* btn_state: -1=unchanged, 0=up, 1=down */
void     jes68k_mac_set_mouse_abs(struct jes68k_emu *emu, int x, int y, int btn_state);

/* 32-Bit MC68030 Bus Read / Write (takes parent emu for shared RAM, of which the Mac uses 64 MB & 512 MB sparse SCSI disk) */
uint8_t  jes68k_mac_read8(struct jes68k_emu *emu, uint32_t addr);
uint16_t jes68k_mac_read16(struct jes68k_emu *emu, uint32_t addr);
uint32_t jes68k_mac_read32(struct jes68k_emu *emu, uint32_t addr);
void     jes68k_mac_write8(struct jes68k_emu *emu, uint32_t addr, uint8_t val);
void     jes68k_mac_write16(struct jes68k_emu *emu, uint32_t addr, uint16_t val);
void     jes68k_mac_write32(struct jes68k_emu *emu, uint32_t addr, uint32_t val);
uint8_t  jes68k_mac_peek8(const struct jes68k_emu *emu, uint32_t addr);

/* Interrupts, Timers, Video (640x480 RBV+CLUT) & 44.1 kHz ASC Audio */
int      jes68k_mac_active_ipl(const jes68k_mac_t *mac);
void     jes68k_mac_tick_cycles(jes68k_mac_t *mac, uint32_t cpu_cycles);
void     jes68k_mac_vbl_tick(jes68k_mac_t *mac);
void     jes68k_mac_render_fb(const struct jes68k_emu *emu, uint32_t *fb_rgba_640x480);
void     jes68k_mac_asc_step(jes68k_mac_t *mac);      /* one sample of the sound chip, 22254.5 times a second */
void     jes68k_mac_tick_audio(jes68k_mac_t *mac, uint32_t samples);
uint32_t jes68k_mac_drain_audio_f32(jes68k_mac_t *mac, float *out_l, float *out_r, uint32_t max_frames);

#ifdef __cplusplus
}
#endif

#endif /* JES68K_MAC_H */
