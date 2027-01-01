#ifndef JES68K_MENU_H
#define JES68K_MENU_H

#include "jes68k_clock_edit.h"
#include "jes68k_fat32.h"
#include "jes68k_genesis_header.h"
#include "jes68k_hw.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * JES-68K — MicroSD On-Screen Boot Menu & RP2350B <-> ECP5 SPI IPC Loader
 *
 * Matches rtl/jes68k_ipc_sdram_loader.v (Bank 8 IPC_CLK / IPC_CS_N / IPC_D0 / IPC_D1)
 * byte-for-byte:
 *   0x01 CMD_STATUS       -> {4'hA, sd_ready, sdram_init_done, pll_locked, cpu_hold}
 *   0x02 CMD_CPU_HOLD     -> holds MC68030 /RESET + /HALT & tri-states ECP5 SD pins
 *   0x03 CMD_SET_ADDR     -> sets 27-bit SDRAM byte address (big-endian)
 *   0x04 CMD_WRITE_STREAM -> streams N*4B BE words directly into 128 MB SDRAM
 *   0x05 CMD_READ_WORD    -> reads back 32-bit BE word from SDRAM (verify)
 *   0x06 CMD_SET_OVERLAY  -> controls rom_overlay & bootrom_unmap (gfpic4 exposure)
 *   0x07 CMD_TTY_WRITE    -> injects ANSI/VT100 menu straight onto HDMI + UART!
 *   0x08 CMD_HID_INPUT    -> state of two gamepads and a mouse
 *   0x09 CMD_HID_EVENT    -> N*4B keyboard/mouse events for the queue at 0xFF00_A028
 *   0x0A CMD_DISK_AREA    -> first sector and number of sectors of the system's disk
 *   0x0B CMD_SET_CLOCK    -> 8 bytes, big-endian: nanoseconds since 1970 for the clocks at 0xFF00_6000 and 0xFF00_7000
 */

#define JES68K_IPC_CMD_STATUS        0x01u
#define JES68K_IPC_CMD_CPU_HOLD      0x02u
#define JES68K_IPC_CMD_SET_ADDR      0x03u
#define JES68K_IPC_CMD_WRITE_STREAM  0x04u
#define JES68K_IPC_CMD_READ_WORD     0x05u
#define JES68K_IPC_CMD_SET_OVERLAY   0x06u
#define JES68K_IPC_CMD_TTY_WRITE     0x07u
#define JES68K_IPC_CMD_HID_INPUT     0x08u
#define JES68K_IPC_CMD_HID_EVENT     0x09u
#define JES68K_IPC_CMD_DISK_AREA     0x0Au
#define JES68K_IPC_CMD_SET_CLOCK     0x0Bu

/* Status byte bits returned by JES68K_IPC_CMD_STATUS: {4'hA, sd_ready, sdram_init_done, pll_locked, cpu_hold} */
#define JES68K_IPC_STAT_MAGIC_MASK   0xF0u
#define JES68K_IPC_STAT_MAGIC        0xA0u
#define JES68K_IPC_STAT_SD_READY     0x08u
#define JES68K_IPC_STAT_SDRAM_DONE   0x04u
#define JES68K_IPC_STAT_PLL_LOCKED   0x02u
#define JES68K_IPC_STAT_HOLD_ACTIVE  0x01u

#define JES68K_MENU_CFG_MAX          4096u /* bytes of MENU.CFG that are read, less one; tools/jes68k_sd_builder.py checks it */
#define JES68K_MENU_MAX_ITEMS        16u  /* from the card; one more place is kept for the cartridge in the dock */
#define JES68K_MENU_TITLE_MAX        40u
#define JES68K_MENU_PATH_MAX         48u
#define JES68K_MENU_ARGS_MAX         64u

typedef struct {
    void (*cs_set)(void *ctx, bool active);
    void (*spi_txrx)(void *ctx, const uint8_t *tx, uint8_t *rx, uint32_t len);
    void *ctx;
} jes68k_ipc_hal_t;

typedef struct {
    char         title[JES68K_MENU_TITLE_MAX];
    char         bitstream[JES68K_MENU_PATH_MAX];
    char         payload[JES68K_MENU_PATH_MAX];
    char         bootinfo[JES68K_MENU_PATH_MAX];
    char         args[JES68K_MENU_ARGS_MAX];
    uint32_t     load_addr;
    uint32_t     bootinfo_addr;
    uint32_t     seed_addr;       /* 32 random bytes go there at every start; 0 = none */
    uint32_t     date_addr;       /* 8 bytes: seconds, minutes, hours, weekday, day, month, year in BCD, 0; for OpenBSD's ROM. 0 = none */
    bool         clock_local;     /* the system keeps local time (Windows), not UTC */
    jes68k_mode_t mode;
    bool         overlay_en;
    bool         unmap_bootrom;
    bool         auto_discovered;
    bool         from_dock;       /* cartridge in the JES-DG64; args = its title */
    char         disk[JES68K_MENU_PATH_MAX]; /* the file on the card that is the system's disk; none = the whole card */
} jes68k_menu_item_t;

typedef enum {
    JES68K_MENU_ACT_NONE    = 0,
    JES68K_MENU_ACT_REDRAW  = 1,
    JES68K_MENU_ACT_BOOT    = 2,
    JES68K_MENU_ACT_RESCAN  = 3,
    JES68K_MENU_ACT_MONITOR = 4,
    JES68K_MENU_ACT_BT_PAIR = 5,
    JES68K_MENU_ACT_CLOCK   = 6,   /* open the page "Set the clock" */
    JES68K_MENU_ACT_CLOCK_SET = 7  /* take what was set there */
} jes68k_menu_action_t;

typedef struct {
    jes68k_menu_item_t items[JES68K_MENU_MAX_ITEMS + 1u];
    uint32_t          count;
    uint32_t          selected;
    uint32_t          default_idx;
    uint32_t          timeout_sec;
    bool              countdown_active;
    uint8_t           esc_state; /* 0=normal, 1=got ESC, 2=got ESC[ */
    char              status_msg[64];
    char              clock[96];     /* line 4 of the screen; jes68k_bootmenu.c writes it. Empty = no clock (web page) */
    jes68k_clock_edit_t edit;         /* .open: this page is shown instead of the list, and gets the keys */
} jes68k_menu_t;

/* Low-level RP2350B <-> ECP5 SPI IPC protocol helpers */
uint8_t jes68k_ipc_get_status(const jes68k_ipc_hal_t *ipc);
void    jes68k_ipc_set_cpu_hold(const jes68k_ipc_hal_t *ipc, bool hold);
bool    jes68k_ipc_acquire_cpu_hold(
    const jes68k_ipc_hal_t *ipc,
    void                 (*delay_ms)(uint32_t ms),
    uint32_t               timeout_ms
);
void    jes68k_ipc_set_addr(const jes68k_ipc_hal_t *ipc, uint32_t sdram_addr);
void    jes68k_ipc_write_stream(const jes68k_ipc_hal_t *ipc, const uint8_t *data, uint32_t len);
int     jes68k_ipc_read_word(const jes68k_ipc_hal_t *ipc, uint32_t sdram_addr, uint32_t *out_word);
/* len bytes from sdram_addr on, both multiples of 4. An FPGA that does not answer reads as FF everywhere. */
void    jes68k_ipc_read_stream(const jes68k_ipc_hal_t *ipc, uint32_t sdram_addr, uint8_t *dst, uint32_t len);
void    jes68k_ipc_set_overlay(const jes68k_ipc_hal_t *ipc, bool overlay_en, bool bootrom_unmap);
/* What the system sees of the microSD card as its disk. The CPU has to be held. */
#define JES68K_DISK_WHOLE_CARD 62914560u /* the FPGA knows no card's size: 32 GB */
void jes68k_ipc_set_disk_area(const jes68k_ipc_hal_t *ipc, uint32_t first_sector, uint32_t sectors);
/* The time for the system's own clock, in nanoseconds since 1970. The CPU has to be held. */
void    jes68k_ipc_set_clock(const jes68k_ipc_hal_t *ipc, uint64_t ns);
void    jes68k_ipc_tty_write(const jes68k_ipc_hal_t *ipc, const char *data, uint32_t len);
void    jes68k_ipc_tty_puts(const jes68k_ipc_hal_t *ipc, const char *str);
void    jes68k_ipc_send_hid_input(
    const jes68k_ipc_hal_t *ipc,
    uint16_t               pad1_mask,
    uint16_t               pad2_mask,
    uint8_t                mouse_btn,
    int8_t                 mouse_dx,
    int8_t                 mouse_dy
);
/* Words of CMD_HID_EVENT, up to 8 at a time */
void    jes68k_ipc_send_events(const jes68k_ipc_hal_t *ipc, const uint32_t *ev, uint32_t n);
/* Events for graphical systems (jes68k_video_input.v). key: HID usage, 0xE0..0xE7 = modifiers; unknown keys send nothing */
void    jes68k_ipc_send_key(const jes68k_ipc_hal_t *ipc, uint8_t hid_usage, bool pressed);
void    jes68k_ipc_send_mouse(
    const jes68k_ipc_hal_t *ipc,
    int8_t                 dx,
    int8_t                 dy,
    int8_t                 wheel,
    uint8_t                buttons,
    uint8_t                prev_buttons
);

/* Menu configuration parsing & microSD auto-discovery */
void jes68k_menu_init(jes68k_menu_t *menu);
int  jes68k_menu_parse_cfg(jes68k_menu_t *menu, const char *cfg_text, size_t len);
int  jes68k_menu_load_from_fat32(jes68k_menu_t *menu, const jes68k_fat32_t *fs);
void jes68k_menu_set_dock_cart(jes68k_menu_t *menu, const char *title); /* last entry of the list; NULL takes it away */

/* On-screen ANSI/VT100 rendering & interactive key / Bluetooth gamepad handling */
void                jes68k_menu_render(const jes68k_menu_t *menu, const jes68k_ipc_hal_t *ipc);
void                jes68k_menu_render_clock(const jes68k_menu_t *menu, const jes68k_ipc_hal_t *ipc); /* its line only */
jes68k_menu_action_t jes68k_menu_handle_byte(jes68k_menu_t *menu, uint8_t ch);
jes68k_menu_action_t jes68k_menu_handle_gamepad(jes68k_menu_t *menu, uint16_t pad_mask, uint16_t prev_mask);
jes68k_menu_action_t jes68k_menu_tick_1s(jes68k_menu_t *menu);

/* Sega Genesis: the memory layout of jes68k_genesis_boot.h, for files here and for the dock in jes68k_dock.c.
 * begin: takes away the old parameter block, clears the battery RAM image. finish: writes the block and checks it. */
bool jes68k_genesis_ram_usable(const genesis_header_t *h);
void jes68k_genesis_begin(const jes68k_ipc_hal_t *ipc);
int  jes68k_genesis_finish(const jes68k_ipc_hal_t *ipc, const genesis_header_t *h, uint32_t rom_size);
/* Called when a Genesis game or a TI calculator is complete in SDRAM and the CPU still held; -6 = its save can't be read,
 * don't start it */
void jes68k_menu_on_ready(int (*ready)(void *ctx), void *ctx);

/* A fresh FPGA in the right mode, with the CPU held: loads the bitstream from the card, or restarts the FPGA from its
 * flash when a system has run in this mode already. 0 = OK; -18 = no answer over IPC; -100 + n = jes68k_sys_load_mode_from_sd() */
int  jes68k_menu_prepare_system(jes68k_sys_state_t *sys, const jes68k_sys_hal_t *sys_hal, const jes68k_ipc_hal_t *ipc, jes68k_mode_t mode);

/* Full hardware boot sequence: hold CPU -> stream bitstream/payload/bootinfo -> verify -> release! */
/* 0 = started. -18, -100 + n: as above. -19 = card does not answer, -20 + n = ROM/kernel, -30 + n = bootinfo
 * (n: -1 not found, -2 read error, -3 SDRAM read back wrong, -4 size not possible, -5 no file in the menu entry,
 *  -6 its save can't be read, -7 not a TI calculator's software, -8 no file for a calculator,
 *  -9 the file for its disk is not on the card, -10 it is not in one piece) */
int jes68k_menu_boot_item(
    const jes68k_menu_item_t *item,
    jes68k_sys_state_t       *sys,
    const jes68k_sys_hal_t   *sys_hal,
    const jes68k_ipc_hal_t   *ipc,
    const jes68k_fat32_t     *fs,
    uint32_t                *out_loaded_bytes
);

#endif /* JES68K_MENU_H */
