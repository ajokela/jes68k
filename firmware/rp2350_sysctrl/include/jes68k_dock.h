#ifndef JES68K_DOCK_H
#define JES68K_DOCK_H

#include "jes68k_genesis_header.h"
#include "jes68k_hw.h"
#include "jes68k_menu.h"
#include <stdbool.h>
#include <stdint.h>

/*
 * JES-DG64 cartridge dock on the console's side: JECD over any byte stream (USB CDC in main_pico.c, a fake wire in the
 * tests). Copies the cartridge into SDRAM as jes68k_genesis_boot.h describes.
 *
 * It only ever reads: WRITE_SRAM is not used, because the battery RAM of a cartridge holds its owner's saved games.
 * The slot has 5 V only between the first and the last access of one call.
 */

#define JES68K_DOCK_USB_VID  0x1209u
#define JES68K_DOCK_USB_PID  0x6864u

typedef struct {
    bool (*send)(void *ctx, const uint8_t *data, uint32_t len);                     /* false: no dock connected */
    int  (*receive)(void *ctx, uint8_t *buf, uint32_t max, uint32_t timeout_ms);    /* bytes; 0 = timeout; < 0 = no dock connected */
    void *ctx;
} jes68k_dock_io_t;

/* Below the codes of jes68k_menu_boot_item(), so one number says what went wrong */
typedef enum {
    JES68K_DOCK_ERR_GONE       = -60, /* not connected, or unplugged */
    JES68K_DOCK_ERR_TIMEOUT    = -61, /* does not answer */
    JES68K_DOCK_ERR_WRONG      = -62, /* another kind of dock, its first firmware, or an answer that makes no sense */
    JES68K_DOCK_ERR_NO_CART    = -63, /* no cartridge, or pulled */
    JES68K_DOCK_ERR_FAULT      = -64, /* slot overloaded */
    JES68K_DOCK_ERR_BAD_HEADER = -65,
    JES68K_DOCK_ERR_BAD_SIZE   = -66,
    JES68K_DOCK_ERR_SDRAM      = -67, /* read back something else than written */
    JES68K_DOCK_ERR_CANCELLED  = -68,
    JES68K_DOCK_ERR_SAVE       = -69  /* its save on the microSD card is not readable */
} jes68k_dock_error_t;

typedef struct {
    genesis_header_t header;
    char             title[JES68K_MENU_ARGS_MAX];
    uint32_t         rom_size;
    bool             ram_copied;
    bool             checksum_ok; /* a few games carry a wrong checksum, so this is only a hint */
} jes68k_dock_cart_t;

/* Called after every block; false stops the copy */
typedef bool (*jes68k_dock_progress_fn)(void *ctx, uint32_t done, uint32_t total);

/* One question, one short wait: is a dock there, and a cartridge in it? Needs no 5 V in the slot. */
int jes68k_dock_ping(const jes68k_dock_io_t *io, bool *out_cart_present);

/* Reads the header only */
int jes68k_dock_identify(const jes68k_dock_io_t *io, jes68k_dock_cart_t *out);

/* Copies ROM, battery RAM and parameter block to SDRAM. The CPU must be held. */
int jes68k_dock_copy(
    const jes68k_dock_io_t  *io,
    const jes68k_ipc_hal_t  *ipc,
    jes68k_dock_cart_t      *out,
    jes68k_dock_progress_fn  progress,
    void                   *progress_ctx
);

/* The whole menu entry: Genesis bitstream, copy, start. 0 = the game runs; otherwise the CPU is still held. */
int jes68k_dock_start(
    const jes68k_dock_io_t  *io,
    jes68k_sys_state_t      *sys,
    const jes68k_sys_hal_t  *sys_hal,
    const jes68k_ipc_hal_t  *ipc,
    jes68k_dock_cart_t      *out,
    jes68k_dock_progress_fn  progress,
    void                   *progress_ctx
);

#endif /* JES68K_DOCK_H */
