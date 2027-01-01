#ifndef JES68K_SAVES_H
#define JES68K_SAVES_H

#include "jes68k_fat32_write.h"
#include "jes68k_genesis_header.h"
#include "jes68k_menu.h"

/*
 * Battery RAM of Genesis games on the microSD card: /GENESIS/SAVES/<4 letters of the title><checksum>.SRM, so the same
 * game has the same save from the dock and from a file. Byte N of the file is cartridge address 0x200000 + N.
 *
 * The RAM lives in the console's SDRAM while the game runs. It is looked at all the time and written to the card when the
 * game has changed it and then left it alone for a second, so switching the console off does not lose it. A cartridge in
 * the dock is never written to; once there is a file on the card, the file counts.
 *
 * A file that this console has neither read nor written (another card, or none at the start of the game) is never replaced:
 * the save then goes beside it, as .NW1 to .NW9.
 *
 * TI calculators: /TI68K/SAVES/<model><4 digits of a number made from the software's file>.FLS has what is in the 64 KB
 * blocks of the flash memory that are no longer as in that file: what the user has archived. Empty sectors are left out.
 * The bitstream lists and counts the changes (jes68k_ti_boot.h), so only blocks that have changed are looked at again. The calculator's RAM is not kept, as after a change of its
 * batteries. Saving and restoring follow the same rules as above.
 */
#define JES68K_SAVES_DIR        "/GENESIS/SAVES/"
#define JES68K_SAVES_TI_DIR     "/TI68K/SAVES/"
#define JES68K_SAVES_STILL_MS   1000u
#define JES68K_SAVES_RETRY_MS   10000u  /* after a failure; twice as long after each further one, up to 16 times */
#define JES68K_SAVES_ERR_NAMES  (-20)   /* .NW1 to .NW9 are all taken */

typedef struct {
    bool     active;       /* the game in SDRAM has battery RAM, or it is a calculator */
    bool     ti;
    bool     dirty;        /* the copy here is not on the card yet */
    char     path[40];
    uint32_t size;         /* of the file: last address - 0x200000 + 1 */
    uint32_t first;        /* first byte that is fitted, from 0x200000, on a word boundary */
    uint32_t pos;          /* where the look through the RAM has got to; = size: pause */
    uint32_t next_ms;
    bool     moved;        /* something was different in this look */
    uint32_t retry_ms;
    uint32_t near;         /* where the card has room, see jes68k_fat32_write.h */
    uint64_t known;        /* what the file held when it was last read or written here; 0 = never */
    uint64_t tried;        /* what the last attempt to write it would have made of it; 0 = none */
    bool     beside;       /* the last save went beside a file that is not ours; path is its name */
    uint32_t count;        /* calculator: changes so far, as seen last */
    uint32_t stored;       /* and when it was saved last */
    uint32_t file[2];      /* which software it runs */
    uint32_t blocks[2];    /* bit n of blocks[n / 32]: this block is in the save */
    uint32_t used[64][4];  /* for each block a bit for each sector of 512 bytes that is not empty */
    uint32_t seen[64];     /* and the number of its last change when that was found out */
    bool     scan;         /* a block is being looked at: which, its number, how far, what was found */
    uint32_t block, number, sector, bits[4];
} jes68k_saves_t;

/* The game and its parameter block are in SDRAM, the CPU is held. True if there is something to keep. */
bool jes68k_saves_begin(jes68k_saves_t *s, const jes68k_ipc_hal_t *ipc, uint32_t now_ms);

/* Its file, if there is one, into SDRAM. 1 = done, 0 = no file, < 0 = there is one, but it can't be read */
int  jes68k_saves_restore(jes68k_saves_t *s, const jes68k_ipc_hal_t *ipc, const jes68k_fat32_t *fs);

/* A small piece of the look through the RAM. True when the copy here is complete, still, and not on the card. */
bool jes68k_saves_look(jes68k_saves_t *s, const jes68k_ipc_hal_t *ipc, uint32_t now_ms);

/* All of it at once, while the CPU is held. True as above. idle (may be NULL) is called now and then: a calculator that has
 * just formatted its memory takes 10 s. */
bool jes68k_saves_look_all(jes68k_saves_t *s, const jes68k_ipc_hal_t *ipc, void (*idle)(void *ctx), void *ctx);

/* The number of changes a calculator has made to its flash memory; false if it is none, or does not answer */
bool jes68k_saves_count(const jes68k_saves_t *s, const jes68k_ipc_hal_t *ipc, uint32_t *count);

/* The copy here to the card. 0 = done, else jes68k_fatw_error_t; then jes68k_saves_look() says true again in 10 s
 * (after JES68K_FATW_ERR_FILL, when a calculator has changed its memory meanwhile, in a second or two) */
int  jes68k_saves_store(jes68k_saves_t *s, const jes68k_ipc_hal_t *ipc, const jes68k_fat32_t *fs, jes68k_block_write_fn write_sector, uint32_t now_ms);

/* The card could not even be read: leave it alone for a while */
void jes68k_saves_wait(jes68k_saves_t *s, uint32_t now_ms);

#endif /* JES68K_SAVES_H */
