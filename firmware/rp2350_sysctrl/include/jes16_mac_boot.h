#ifndef JES16_MAC_BOOT_H
#define JES16_MAC_BOOT_H

#include "jes16_fat32_write.h"
#include "jes16_menu.h"

/*
 * A Macintosh IIci on the console: where its ROM and settings lie in SDRAM (byte addresses; rtl/mac/jes16_mac_core.v keeps
 * to them), and how they get there from the microSD card. The CPU is held and SPI0 claimed in all of these functions.
 */
#define JES16_MAC_ROM_ADDR       0x06000000u
#define JES16_MAC_ROM_SIZE       0x00080000u
#define JES16_MAC_ROM_IICI       0x368CADFEu /* its first long: the sum of all its other words */
#define JES16_MAC_OWN_SIZE       0x00010000u /* our own test ROM, without Apple's software */
#define JES16_MAC_OWN_MARK_AT    0x10u
#define JES16_MAC_OWN_MARK       "JES-68K!"
#define JES16_MAC_SETTINGS_ADDR  0x06080000u /* what the Mac's clock chip keeps: volume, startup disk, colors, ... */
#define JES16_MAC_SETTINGS_SIZE  256u

#define JES16_MAC_SETTINGS_FILE  "/MAC/SETTINGS.PRM"
#define JES16_MAC_DISK_FILE      "/MAC/MACHD0.IMG" /* its hard disk, if the menu entry names none */

/* 0 = done; -1 = not found, -2 = read error, -3 = SDRAM read back wrong, -21 = not a whole IIci ROM */
int jes16_mac_load(const jes16_fat32_t *fs, const jes16_ipc_hal_t *ipc, const char *path, uint32_t *out_bytes);

/* Where its hard disk is on the card. path "" = the usual file, and no disk (0 sectors) if there is none.
 * 0 = done; -29 = no such file, -30 = in pieces, -22 = read error, -42 = a volume without a partition map: the Mac's ROM
 * would not find a driver on it */
int jes16_mac_find_disk(const jes16_fat32_t *fs, const char *path, uint32_t *first_sector, uint32_t *sectors);

typedef struct {
    bool    active;                          /* a Mac runs, or ran last */
    bool    dirty;                           /* it has changed them, and they are not on the card yet */
    uint8_t byte[JES16_MAC_SETTINGS_SIZE];
} jes16_mac_settings_t;

/* After jes16_mac_load(): what the Mac starts with */
void jes16_mac_settings_begin(jes16_mac_settings_t *s, const jes16_ipc_hal_t *ipc);
/* The Mac has just been stopped. While it runs, the card is its own, so this is the only moment to save. */
void jes16_mac_settings_look(jes16_mac_settings_t *s, const jes16_ipc_hal_t *ipc);
/* To the card: 0 = done, else jes16_fatw_error_t */
int  jes16_mac_settings_store(jes16_mac_settings_t *s, const jes16_fat32_t *fs, jes16_block_write_fn write_sector);

#endif /* JES16_MAC_BOOT_H */
