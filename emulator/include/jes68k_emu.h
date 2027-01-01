#ifndef JES68K_EMU_H
#define JES68K_EMU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "jes68k_genesis.h"
#include "jes68k_mac.h"
#include "jes68k_ti68k.h"
#include "jes68k_sun3x.h"
#include "jes68k_amiga.h"
#include "jes68k_mvme147.h"
#include "jes68k_net.h"
#include "jes68k_bt.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * JES-68K Rev 0.1 — Full-Speed C11 / WebAssembly System Emulator
 * Exact 1:1 register & memory-map match against hardware/jes68k_rev01.kicad_pcb
 * and rtl/jes68k_m68030_virt68k_bridge.v + jes68k_hdmi_vt100.v + VirtIO-MMIO v2.
 * ============================================================================ */

#define JES68K_EMU_RAM_SIZE       (128u * 1024u * 1024u) /* 128 MB 32-bit SDRAM */
#define JES68K_EMU_FB_W           640u
#define JES68K_EMU_FB_H           480u
#define JES68K_EMU_VT_COLS        80u
#define JES68K_EMU_VT_ROWS        30u

#define JES68K_EMU_CPU_HZ         25000000u  /* 25 MHz MC68030RC (or 50 MHz turbo) */
#define JES68K_EMU_FPS            60u

/* Physical Address Map (identical to rtl/jes68k_m68030_virt68k_bridge.v) */
#define JES68K_ADDR_SDRAM_BASE    0x00000000u
#define JES68K_ADDR_SDRAM_END     0x07FFFFFFu
#define JES68K_ADDR_GFPIC_BASE    0xFF000000u
#define JES68K_ADDR_BOOTROM_BASE  0xFF004000u
#define JES68K_ADDR_GFRTC_BASE    0xFF006000u
#define JES68K_ADDR_GFTTY_BASE    0xFF008000u
#define JES68K_ADDR_CTRL_BASE     0xFF009000u
#define JES68K_ADDR_JDEV_BASE     0xFF00A000u /* Graphics screen, keyboard and mouse */
#define JES68K_ADDR_VIO_BLK_BASE  0xFF010000u
#define JES68K_ADDR_VIO_NET0_BASE 0xFF010200u
#define JES68K_ADDR_VIO_NET1_BASE 0xFF010400u

/* Goldfish PIC #1..#6 (IPL 1..6) & IRQ Topology (matches NetBSD/virt68k & QEMU hw/m68k/virt.c) */
#define JES68K_NPICS              6u
#define JES68K_PIC_TTY            0u /* PIC #1 (IPL 1, 0xFF00_0000), bit 31 = gftty0 (IRQ 39) */
#define JES68K_PIC_VIRTIO0        1u /* PIC #2 (IPL 2, 0xFF00_1000), bits 0..31 = virtio slots 0..31 */
#define JES68K_PIC_RTC            5u /* PIC #6 (IPL 6, 0xFF00_5000), bits 0..1  = gfrtc0/gfrtc1 */

typedef struct {
    uint32_t enable;
    uint32_t raw_irq;
} jes68k_gfpic_t;

typedef struct {
    uint64_t time_offset_ns;
    uint32_t time_high_latch;
    uint32_t time_write_high;
    uint64_t alarm_ns;
    uint32_t alarm_high_latch;
    bool     alarm_armed;
    bool     irq_enabled;
    bool     irq_pending;
} jes68k_gfrtc_t;

typedef enum {
    JES68K_EMU_MODE_VIRT68K = 0,
    JES68K_EMU_MODE_MAC_II  = 1,
    JES68K_EMU_MODE_GENESIS = 2,
    JES68K_EMU_MODE_TI68K   = 3,
    JES68K_EMU_MODE_SUN3X   = 4,
    JES68K_EMU_MODE_AMIGA   = 5,
    JES68K_EMU_MODE_MVME147 = 6,
} jes68k_emu_mode_t;

/* ----------------------------------------------------------------------------
 * 1. Pixel-Exact 80x30 HDMI VT100 Console (mirrors rtl/jes68k_hdmi_vt100.v)
 * ---------------------------------------------------------------------------- */
typedef struct {
    uint16_t vram[JES68K_EMU_VT_ROWS * JES68K_EMU_VT_COLS]; /* {bg[3:0], fg[3:0], ascii[7:0]} */
    uint8_t  row_base;
    uint8_t  cur_c;
    uint8_t  cur_r;
    uint8_t  cur_fg;
    uint8_t  cur_bg;
    bool     cur_bold;
    bool     cur_rev;
    uint8_t  esc_st;       /* 0=NONE, 1=GOT_ESC, 2=CSI, 3=CHARSET */
    bool     dec_gfx;      /* DEC Special Graphics box-drawing charset (ESC ( 0) */
    uint8_t  csi_p0;
    uint8_t  csi_p1;
    bool     csi_p0_set;
    bool     csi_p1_set;
    bool     csi_param_idx;
    uint32_t frame_cnt;
    uint32_t fb_rgba[JES68K_EMU_FB_W * JES68K_EMU_FB_H]; /* 0xAABBGGRR little-endian for Canvas ImageData */
} jes68k_vt100_t;

void jes68k_vt100_reset(jes68k_vt100_t *vt);
void jes68k_vt100_putc(jes68k_vt100_t *vt, uint8_t ch);
void jes68k_vt100_puts(jes68k_vt100_t *vt, const char *s);
void jes68k_vt100_render_rgba(jes68k_vt100_t *vt, bool cursor_visible);

/* ----------------------------------------------------------------------------
 * 2. VirtIO-MMIO v2 Block (ld0) & Dual Ethernet (vioif0 / vioif1) Engines
 *    Mirrors rtl/jes68k_virtio_blk_sd.v & rtl/jes68k_virtio_net_mmio.v
 * ---------------------------------------------------------------------------- */
typedef struct {
    uint16_t num;
    bool     ready;
    uint32_t desc_lo;
    uint32_t desc_hi;
    uint32_t avail_lo;
    uint32_t avail_hi;
    uint32_t used_lo;
    uint32_t used_hi;
    uint16_t last_avail;
    uint16_t used_idx;
} jes68k_virtq_t;

#define JES68K_DISK_CHUNK_SHIFT 16u /* 64 KB sparse chunk */
#define JES68K_DISK_CHUNK_SIZE  (1u << JES68K_DISK_CHUNK_SHIFT)
#define JES68K_DISK_MAX_CHUNKS  16384u /* Up to 1 GB virtual microSD */

typedef struct {
    uint32_t      dev_feat_sel;
    uint32_t      drv_feat_sel;
    uint32_t      drv_feat_lo;
    uint32_t      drv_feat_hi;
    uint32_t      queue_sel;
    uint8_t       status;
    uint8_t       irq_status;
    jes68k_virtq_t q;

    uint8_t     **disk_chunks;
    uint32_t      disk_num_chunks;
    uint32_t      disk_alloc_chunks;
    uint64_t      disk_sectors;
    uint32_t      sectors_read;
    uint32_t      sectors_written;
} jes68k_virtio_blk_t;

#define JES68K_NET_MAX_FRAME 2048u
#define JES68K_NET_RX_SLOTS  64u

typedef struct {
    uint32_t      dev_feat_sel;
    uint32_t      drv_feat_sel;
    uint32_t      drv_feat_lo;
    uint32_t      drv_feat_hi;
    uint32_t      queue_sel;
    uint8_t       status;
    uint8_t       irq_status;
    uint8_t       config_gen;
    uint8_t       mac[6];
    bool          link_up;
    jes68k_virtq_t q[2]; /* 0 = RXQ, 1 = TXQ */

    uint8_t       rx_ring[JES68K_NET_RX_SLOTS][JES68K_NET_MAX_FRAME];
    uint16_t      rx_len[JES68K_NET_RX_SLOTS];
    uint8_t       rx_head;
    uint8_t       rx_tail;
    uint8_t       rx_cnt;

    uint32_t      tx_packets;
    uint32_t      rx_packets;
} jes68k_virtio_net_t;

/* Graphics screen and keyboard/mouse queue at 0xFF00_A000 (rtl/jes68k_video_input.v) */
#define JES68K_EVT_MAX 511u
#define JES68K_PTR_MAX 32u

typedef struct {
    int16_t x, y;
    uint8_t buttons;    /* bit 0 = left, bit 1 = right */
    bool    click;      /* A button changed in this report */
} jes68k_ptr_t;

typedef struct {
    bool        on;     /* false = text console */
    uint32_t    base;
    uint16_t    frames;
    uint32_t    evt[JES68K_EVT_MAX];
    uint32_t    evt_head, evt_cnt;
    bool        evt_lost, report_open;
    /* The browser's pointer: reports that wait for room, what the driver knows, the newest position */
    jes68k_ptr_t ptr[JES68K_PTR_MAX];
    uint32_t    ptr_head, ptr_cnt;
    jes68k_ptr_t at, newest;
    bool        moved;
} jes68k_jdev_t;

/* ----------------------------------------------------------------------------
 * 3. Multi-Mode Peripheral Block (Mac II / Genesis Crossover / TI-68k)
 *    Mirrors rtl/jes68k_mac_ti_genesis_modes.v
 * ---------------------------------------------------------------------------- */
typedef struct {
    bool     mac_rom_overlay;
    uint8_t  mac_via1_orb;
    uint8_t  mac_scsi_cmd;
    bool     crossover_unlocked;
    uint8_t  ym2612_addr;
    uint8_t  ym2612_data;
    uint32_t ym2612_writes;
    uint16_t vdp_scroll_a_x;

    uint16_t ti_lcd_dma_base;
    uint16_t ti_key_col_mask;
    uint8_t  ti_key_row_state;
    uint8_t  ti_link_ctrl;
    uint8_t  ti_timer_val;
    bool     ti_pwm_audio;
} jes68k_modes_hw_t;

/* ----------------------------------------------------------------------------
 * 4. Complete JES-68K System State
 * ---------------------------------------------------------------------------- */
#define JES68K_TTY_FIFO_SIZE 1024u

typedef struct jes68k_emu {
    uint8_t           *ram;             /* 128 MB Big-Endian SDRAM */
    uint32_t           bootrom[1024];   /* 4 KB Stage-1 Boot ROM (jes68k_bootrom.v) */
    bool               rom_overlay;     /* 0x00000000..7 -> bootrom until CTRL write 1 */
    bool               bootrom_mapped;  /* true = 0xFF004000 is Boot ROM, false = PIC #5 (NetBSD) */
    bool               sys_halted;      /* Latched by CTRL_HALT */
    bool               cpu_idle;        /* True when MC68030 executed STOP waiting for IRQ */
    jes68k_emu_mode_t   mode;

    /* 6 Goldfish PICs (IPL 1..6 @ 0xFF00_0000..5FFF) & 2 Goldfish RTCs (0xFF00_6000..7FFF) */
    jes68k_gfpic_t      pic[JES68K_NPICS];
    jes68k_gfrtc_t      rtc[2];
    uint64_t           rtc_ns;          /* Monotonic simulation nanoseconds */
    uint32_t           cpu_mult;        /* 1 = 25 MHz as on the board, 2 = 50 MHz; time runs normally */

    bool               tty_irq_en;
    bool               tty_bare_lf;   /* Linux kernel messages: LF alone starts a new line */
    uint32_t           tty_data_ptr;
    uint32_t           tty_data_ptr_hi;
    uint32_t           tty_data_len;
    uint8_t            tty_rx_fifo[JES68K_TTY_FIFO_SIZE];
    uint32_t           tty_rx_head;
    uint32_t           tty_rx_tail;
    uint32_t           tty_rx_cnt;

    /* Host-observable TTY TX capture ring (mirrors J_CON RS-232 / J_PWR USB-CDC0) */
    uint8_t            tty_tx_log[4096];
    uint32_t           tty_tx_head;
    uint32_t           tty_tx_tail;
    uint32_t           tty_tx_cnt;

    /* Peripherals */
    jes68k_vt100_t      vt;
    jes68k_virtio_blk_t blk;
    jes68k_virtio_net_t net[2]; /* net[0] = vioif0, net[1] = vioif1 */
    jes68k_jdev_t       jdev;   /* Graphics screen, keyboard and mouse */
    bool               nic_patch_cable; /* true = direct vioif0 <-> vioif1 patch cable */
    jes68k_net_gw_t     net_gw;          /* Built-in virtual router/gateway + host WS bridge */
    jes68k_modes_hw_t   modes;
    jes68k_genesis_t    gen;    /* Full Sega Genesis / Mega Drive MC68000 + VDP + PSG/YM2612 */
    jes68k_mac_t        mac;    /* Full Classic Macintosh IIci MC68030 + VIA1/ADB + RBV + NCR5380 */
    jes68k_ti68k_t      ti;     /* Full TI-89 / TI-92 Plus / V200 MC68000 + 4-shade LCD + Keypad */
    jes68k_sun3x_t      sun3x;  /* Full Sun-3/80 (sun3x) MC68030 + MC68882 + IOMMU + ESP100 + LANCE */
    jes68k_amiga_t      amiga;  /* Full Amiga 3000 MC68030 + ECS Agnus/Denise/Paula + Dual CIA + Ramsey */
    jes68k_mvme147_t    mvme;   /* Full Motorola MVME147 MC68030 + MC68882 + PCC + WD33C93B + LANCE */
    jes68k_bt_t         bt;     /* First-Class Built-In Bluetooth 5.2 (RM2 CYW43439 Classic+BLE) Bridge */
    uint32_t           bt_tick_ms;

    /* Front-panel LEDs & Telemetry */
    uint32_t           led_mask;        /* bit0=PWR, bit1=68K, bit2=Z80, bit3=LAN, bit4=BT */
    uint64_t           total_cycles;
    uint64_t           bus_reads;
    uint64_t           bus_writes;
    uint32_t           bus_errors;
    uint32_t           irqs_taken;
    bool               stage2_monitor_enabled;
} jes68k_emu_t;

/* Lifecycle */
bool     jes68k_emu_init(jes68k_emu_t *emu);
void     jes68k_emu_destroy(jes68k_emu_t *emu);
void     jes68k_emu_reset(jes68k_emu_t *emu);
void     jes68k_emu_set_mode(jes68k_emu_t *emu, jes68k_emu_mode_t mode);

/* Execution */
uint32_t jes68k_emu_step_cycles(jes68k_emu_t *emu, uint32_t cycles);
void     jes68k_emu_step_frame(jes68k_emu_t *emu);

/* Media / Kernel / Boot Loaders */
void     jes68k_emu_stage_monitor(jes68k_emu_t *emu);
bool     jes68k_emu_load_raw_ram(jes68k_emu_t *emu, uint32_t addr, const uint8_t *data, size_t len);
bool     jes68k_emu_load_elf32_m68k(jes68k_emu_t *emu, const uint8_t *elf, size_t len, const char *cmdline);
bool     jes68k_emu_load_netbsd_with_ramdisk(jes68k_emu_t *emu,
                                            const uint8_t *elf, size_t elf_len,
                                            const uint8_t *ramdisk, size_t rd_len,
                                            const char *cmdline);
/* The date the clocks start with at every reset: asked from the host, UTC in seconds since 1970 and how far local time
 * is ahead of it. NULL: each system's fixed date, so that a run can be repeated. */
extern uint64_t (*jes68k_host_clock)(int32_t *utc_offset_sec);
uint64_t jes68k_start_date(uint64_t fixed, bool local);

/* Win311-030 kernel ELF. unix_ns sets the clock that Windows reads (local wall time). */
bool     jes68k_emu_load_win311(jes68k_emu_t *emu, const uint8_t *elf, size_t len, uint64_t unix_ns);
bool     jes68k_emu_attach_disk(jes68k_emu_t *emu, const uint8_t *data, size_t len);
bool     jes68k_emu_attach_sparse_disk(jes68k_emu_t *emu, uint64_t sectors);
bool     jes68k_emu_disk_write_bytes(jes68k_emu_t *emu, uint64_t byte_off, const uint8_t *data, size_t len);
void     jes68k_emu_attach_default_demo_disk(jes68k_emu_t *emu);

/* Sega Genesis & Classic Mac IIci Boot / Audio APIs */
bool     jes68k_emu_boot_genesis_demo(jes68k_emu_t *emu);
bool     jes68k_emu_boot_genesis_rom(jes68k_emu_t *emu, const uint8_t *rom, size_t len);
bool     jes68k_emu_boot_mac_selftest(jes68k_emu_t *emu);
bool     jes68k_emu_boot_mac_rom(jes68k_emu_t *emu, const uint8_t *rom, size_t len, const char *label);
bool     jes68k_emu_boot_ti68k_builtin(jes68k_emu_t *emu);
bool     jes68k_emu_boot_ti68k_rom(jes68k_emu_t *emu, const uint8_t *rom, size_t len, const char *filename);
bool jes68k_emu_ti68k_use_68030(jes68k_emu_t *emu); /* starts the loaded calculator again on the board's processor */
bool     jes68k_emu_boot_amiga_rom(jes68k_emu_t *emu, const uint8_t *rom, size_t len,
                                  const uint8_t *ext_rom, size_t ext_len, const char *label);
uint32_t jes68k_emu_drain_audio_f32(jes68k_emu_t *emu, float *out_l, float *out_r, uint32_t max_frames);

/* VirtIO-blk sparse storage helpers */
void     jes68k_virtio_blk_free_disk(jes68k_virtio_blk_t *blk);
bool     jes68k_virtio_blk_alloc_sparse(jes68k_virtio_blk_t *blk, uint64_t sectors);
bool     jes68k_virtio_blk_read_bytes(const jes68k_virtio_blk_t *blk, uint64_t byte_off, uint8_t *dst, uint32_t len);
bool     jes68k_virtio_blk_write_bytes(jes68k_virtio_blk_t *blk, uint64_t byte_off, const uint8_t *src, uint32_t len);

/* Console / Keyboard / Serial I/O */
void     jes68k_emu_tty_push_rx(jes68k_emu_t *emu, uint8_t byte);
void     jes68k_emu_tty_push_str(jes68k_emu_t *emu, const char *s);
size_t   jes68k_emu_tty_drain_tx(jes68k_emu_t *emu, uint8_t *out, size_t max_len);

/* Bus Access Helpers (used by Musashi & unit tests) */
uint8_t  jes68k_bus_read8(jes68k_emu_t *emu, uint32_t addr);
uint16_t jes68k_bus_read16(jes68k_emu_t *emu, uint32_t addr);
uint32_t jes68k_bus_read32(jes68k_emu_t *emu, uint32_t addr);
void     jes68k_bus_write8(jes68k_emu_t *emu, uint32_t addr, uint8_t val);
void     jes68k_bus_write16(jes68k_emu_t *emu, uint32_t addr, uint16_t val);
void     jes68k_bus_write32(jes68k_emu_t *emu, uint32_t addr, uint32_t val);

/* VirtIO internal helpers */
void     jes68k_virtio_blk_reset(jes68k_virtio_blk_t *blk);
uint32_t jes68k_virtio_blk_read(jes68k_emu_t *emu, uint32_t off);
void     jes68k_virtio_blk_write(jes68k_emu_t *emu, uint32_t off, uint32_t val);

void     jes68k_virtio_net_reset(jes68k_virtio_net_t *net, const uint8_t mac[6]);
uint32_t jes68k_virtio_net_read(jes68k_emu_t *emu, int idx, uint32_t off);
void     jes68k_virtio_net_write(jes68k_emu_t *emu, int idx, uint32_t off, uint32_t val);
bool     jes68k_virtio_net_inject_rx(jes68k_emu_t *emu, int idx, const uint8_t *frame, uint16_t len);

void     jes68k_jdev_reset(jes68k_emu_t *emu);
uint32_t jes68k_jdev_read(const jes68k_emu_t *emu, uint32_t off);
void     jes68k_jdev_write(jes68k_emu_t *emu, uint32_t off, uint32_t val); /* whole words only */
void     jes68k_jdev_frame(jes68k_emu_t *emu);
bool     jes68k_jdev_render(const jes68k_emu_t *emu, uint32_t *fb_rgba); /* false = text console */
void     jes68k_input_event(jes68k_emu_t *emu, uint32_t ev);
void     jes68k_input_key(jes68k_emu_t *emu, uint16_t evdev_code, bool pressed);
void     jes68k_input_pointer(jes68k_emu_t *emu, int px, int py, uint8_t buttons);

/* Built-in Stage-2 MC68030 Interactive Hardware Monitor */
size_t   jes68k_build_stage2_monitor(uint8_t *dst, size_t cap);

/* CPU / Debug Inspection */
void     jes68k_emu_update_irqs(jes68k_emu_t *emu);
uint32_t jes68k_emu_disasm(jes68k_emu_t *emu, uint32_t pc, char *out, size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* JES68K_EMU_H */
