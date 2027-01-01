#ifndef JES68K_FAT32_H
#define JES68K_FAT32_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * JES-68K — Zero-Malloc Read-Only MBR + FAT32 Filesystem Reader (C11)
 * Used by RP2350B (U_RP) over hardware SPI0 to stream multi-megabyte Lattice
 * ECP5-85F bitstreams (e.g. /JES68K/BIT/VIRT68K.BIT) directly into W25Q128JVSIQ
 * in 4 KB RAM chunks with zero external library dependencies.
 */

typedef int (*jes68k_block_read_fn)(void *ctx, uint32_t lba, uint8_t out_512[512]);

typedef struct {
    jes68k_block_read_fn read_sector;
    void               *ctx;
    uint32_t            part_lba;
    uint32_t            fat_lba;
    uint32_t            data_lba;
    uint32_t            root_cluster;
    uint32_t            fat_sectors;
    uint8_t             sectors_per_cluster;
    bool                mounted;
} jes68k_fat32_t;

typedef struct {
    uint32_t first_cluster;
    uint32_t cur_cluster;
    uint32_t size_bytes;
    uint32_t pos_bytes;
    uint32_t sector_in_cluster;
} jes68k_fat32_file_t;

typedef struct {
    char     name[13];     /* Null-terminated 8.3 name, e.g. "VIRT68K.BIT" */
    uint32_t size_bytes;
    bool     is_dir;
} jes68k_fat32_dirent_t;

/* Mount MBR/FAT32 volume from block device. Returns 0 on success, <0 on error. */
int jes68k_fat32_mount(jes68k_fat32_t *fs, jes68k_block_read_fn read_sector, void *ctx);

/* Where on the card an open file is, in whole sectors. 0 = OK, -1 = empty or not readable, -2 = not in one piece. */
int jes68k_fat32_in_one_piece(const jes68k_fat32_t *fs, const jes68k_fat32_file_t *file, uint32_t *first_sector, uint32_t *sectors);

/* Open a path of 8.3 components separated by '/' (e.g. "/JES68K/BIT/VIRT68K.BIT"). */
int jes68k_fat32_open(const jes68k_fat32_t *fs, const char *path, jes68k_fat32_file_t *out_file);

/* Read up to `len` sequential bytes from an open FAT32 file. Returns bytes read or <0 on error. */
int32_t jes68k_fat32_read(const jes68k_fat32_t *fs, jes68k_fat32_file_t *file, uint8_t *dst, uint32_t len);

/* Enumerate files/subdirs inside a FAT32 directory path (e.g. "/NETBSD" or "/"). */
int jes68k_fat32_listdir(
    const jes68k_fat32_t  *fs,
    const char           *dir_path,
    jes68k_fat32_dirent_t *out_entries,
    uint32_t              max_entries,
    uint32_t             *out_count
);

#endif /* JES68K_FAT32_H */
