#ifndef JES68K_FAT32_WRITE_H
#define JES68K_FAT32_WRITE_H

#include "jes68k_fat32.h"

/*
 * Writes whole small files (battery RAM of games) to the FAT32 microSD card.
 *
 * The card must survive a power cut at any moment: the new contents go into free clusters first, then one single sector
 * write turns the directory entry to them, and only then the old clusters are given back. So the file is always either
 * the old or the new one; at worst some clusters stay marked as used.
 */

typedef int (*jes68k_block_write_fn)(void *ctx, uint32_t lba, const uint8_t in_512[512]); /* 0 = written */

/* Bytes offset .. offset + 511 of the file; called twice for each sector (writing, checking). 0 = OK */
typedef int (*jes68k_fill_fn)(void *ctx, uint32_t offset, uint8_t out_512[512]);

typedef enum {
    JES68K_FATW_ERR_ARG   = -1,
    JES68K_FATW_ERR_READ  = -2,
    JES68K_FATW_ERR_WRITE = -3,  /* refused by the card (write protection), or read back differently */
    JES68K_FATW_ERR_PATH  = -4,  /* a part of the path is a file, or the name is a folder */
    JES68K_FATW_ERR_FULL  = -5,
    JES68K_FATW_ERR_FS    = -6,  /* a kind of FAT32 this code does not write to, or a damaged one */
    JES68K_FATW_ERR_FILL  = -7
} jes68k_fatw_error_t;

/* Creates or replaces a file. 8.3 path, e.g. "/GENESIS/SAVES/SONI3F81.SRM"; missing folders are made.
 * near = where to look first for free clusters, and where to do so the next time; NULL = from the front of the card. On a
 * full 32 GB card a search from the front reads some thousand sectors, so do it once, when nobody is waiting. */
int jes68k_fat32_write_file(const jes68k_fat32_t *fs, jes68k_block_write_fn write_sector, const char *path,
                           uint32_t size, jes68k_fill_fn fill, void *fill_ctx, uint32_t *near);

/* That search. *near stays 0 on a full card. */
int jes68k_fat32_find_free(const jes68k_fat32_t *fs, uint32_t *near);

#endif /* JES68K_FAT32_WRITE_H */
