#ifndef VIRTUAL_BOARD_H
#define VIRTUAL_BOARD_H

#include "jes68k_genesis_boot.h"
#include "jes68k_menu.h"
#include "virtual_rtc.h"

/*
 * What the system controller sees of the board, for test_dock_client.c and test_boot_menu.c: the FPGA with its
 * bitstream flash, IPC slave and SDRAM, and a microSD card with files on it.
 */
#define VB_LOW_BYTES  0x20000u
#define VB_HIGH_BYTES 0x10100u
#ifdef VB_LARGE /* test_ti_system.c and test_mac_system.c only: too much for the simulated ARM board */
#define VB_WHOLE_BYTES 0x820000u
#define VB_MAC_BYTES   0x80100u /* from JES68K_MAC_ROM_ADDR */
#else
#define VB_WHOLE_BYTES 4u
#define VB_MAC_BYTES   4u
#endif

typedef struct {
    /* FPGA */
    jes68k_mode_t flash_mode, running_mode;
    bool     foreign[JES68K_MODE_COUNT]; /* bitstream of this mode has no IPC slave */
    bool     no_bitstream[JES68K_MODE_COUNT];
    bool     prog_n, cpu_hold, sd_claimed;
    bool     overlay_en, bootrom_unmap;
    uint32_t flash_loads;    /* bitstreams written to the flash */
    uint32_t configs;        /* times the FPGA loaded its bitstream */
    uint32_t releases;       /* times the CPU was let go */
    uint32_t holds;          /* times it was stopped; that resets the Genesis */
    uint32_t violations;     /* card used by both sides, SDRAM written while the CPU runs, ... */
    uint32_t now_ms;
    uint16_t pads[2];
    /* IPC */
    uint8_t  cmd;
    uint32_t phase, acc, addr;
    char     screen[4096];   /* what was printed since vb_clear_screen() */
    uint32_t screen_len;
    /* SDRAM: the first 128 KB, battery RAM and parameters are kept; the rest is compared with rom_byte() on the way in */
    uint8_t  low[VB_LOW_BYTES], high[VB_HIGH_BYTES];
    uint8_t (*rom_byte)(uint32_t addr);
    uint16_t kb_ok[8192];    /* right bytes in each KB above the first 128 KB */
    uint32_t wrong;          /* wrong or misplaced bytes */
    bool     keeps_sdram;    /* real memory often still holds the last game after the FPGA was loaded again */
    uint32_t stuck_low;      /* SDRAM address lines that are always 0 */
    bool     whole;          /* vb_whole[] is the SDRAM instead */
    uint32_t event[64], events; /* CMD_HID_EVENT since events was set to 0 */
    uint32_t link_bytes;     /* over the link to the FPGA */
    uint64_t clock_ns;       /* CMD_SET_CLOCK: the last one, how many, and when */
    uint32_t clocks, clock_ms;
    uint32_t disk_start, disk_secs, disk_sets; /* CMD_DISK_AREA: the last one, and how many */
    void   (*on_delay)(void); /* time goes by for the FPGA, too */
    /* Card */
    bool     card_in, card_unreadable, card_locked;
    uint32_t bad_lba;        /* this sector can't be read; 0 = all can */
    uint32_t fail_read;      /* the n-th read from now fails, once; 0 = none */
    uint32_t pull_after;     /* the card is pulled right after the n-th write from now; 0 = not */
    uint32_t card_writes, card_reads;
} vboard_t;

extern vboard_t vb;
extern uint8_t  vb_whole[VB_WHOLE_BYTES];
extern uint8_t  vb_mac[VB_MAC_BYTES];
extern const jes68k_sys_hal_t vb_hal;
extern const jes68k_ipc_hal_t vb_ipc;

void     vb_reset(jes68k_mode_t running);
void     vb_large(void);                                            /* after vb_reset(): all of the SDRAM, and a card of 24 MB */
void     vb_clear_screen(void);
bool     vb_on_screen(const char *text);
uint8_t  vb_byte(uint32_t addr);
uint32_t vb_word(uint32_t addr);
void     vb_card_clear(void);
void     vb_card_add(const char *dir, const char *name83, const uint8_t *data, uint32_t len);
int      vb_mount(void *ctx, jes68k_fat32_t *fs);
int      vb_card_write(void *ctx, uint32_t lba, const uint8_t in[512]);
int32_t  vb_card_get(const char *path, uint8_t *out, uint32_t max); /* a file as another computer reads it; -1 = none */
uint32_t vb_card_where(const char *path);                           /* its first sector */
void     vb_card_fill(uint32_t clusters);                           /* so many clusters at the front of the card are in use */

int test_dock_client_main(void);
int test_boot_menu_main(void);
int test_clock_menu_main(void);

#endif /* VIRTUAL_BOARD_H */
