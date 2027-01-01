#include "jes68k_sdspi.h"

#define WRITE_MS 500u   /* a card may take 250 ms (SDXC: 500 ms) for one sector */
#define START_MS 1000u

static uint8_t xfer(const jes68k_sd_t *sd, uint8_t b) { return sd->xfer(sd->ctx, b); }

/* CS_N high and one more byte, so that the card lets go of its data line */
static int leave(const jes68k_sd_t *sd, int rc) {
    sd->select(sd->ctx, false);
    (void)xfer(sd, 0xFFu);
    return rc;
}

static uint8_t command(const jes68k_sd_t *sd, uint8_t cmd, uint32_t arg, uint8_t crc) {
    (void)xfer(sd, 0xFFu);
    (void)xfer(sd, (uint8_t)(0x40u | cmd));
    for (int shift = 24; shift >= 0; shift -= 8) (void)xfer(sd, (uint8_t)(arg >> shift));
    (void)xfer(sd, crc);
    for (int i = 0; i < 16; i++) {
        const uint8_t r = xfer(sd, 0xFFu);
        if ((r & 0x80u) == 0u) return r;
    }
    return 0xFFu;
}

static void skip(const jes68k_sd_t *sd, int n) { while (n-- > 0) (void)xfer(sd, 0xFFu); }

int jes68k_sd_start(jes68k_sd_t *sd) {
    sd->sdhc = false;
    sd->select(sd->ctx, false);
    skip(sd, 10); /* at least 74 clocks */

    sd->select(sd->ctx, true);
    if (command(sd, 0u, 0u, 0x95u) != 0x01u) return leave(sd, -1);
    if (command(sd, 8u, 0x000001AAu, 0x87u) == 0x01u) skip(sd, 4);

    const uint32_t t0 = sd->now_ms(sd->ctx);
    for (;;) {
        (void)command(sd, 55u, 0u, 0x65u);
        if (command(sd, 41u, 0x40000000u, 0x77u) == 0x00u) break;
        if (sd->now_ms(sd->ctx) - t0 >= START_MS) return leave(sd, -2);
        if (sd->idle) sd->idle(sd->ctx);
    }
    if (command(sd, 58u, 0u, 0xFDu) == 0x00u) {
        sd->sdhc = (xfer(sd, 0xFFu) & 0x40u) != 0u;
        skip(sd, 3);
    }
    (void)leave(sd, 0);
    if (sd->fast) sd->fast(sd->ctx);
    return 0;
}

int jes68k_sd_read(void *ctx, uint32_t lba, uint8_t out_512[512]) {
    const jes68k_sd_t *sd = (const jes68k_sd_t *)ctx;
    sd->select(sd->ctx, true);
    if (command(sd, 17u, sd->sdhc ? lba : lba * 512u, 0x01u) != 0x00u) return leave(sd, -1);
    bool found = false;
    for (int i = 0; i < 50000 && !found; i++) found = xfer(sd, 0xFFu) == 0xFEu;
    if (!found) return leave(sd, -2);
    for (int i = 0; i < 512; i++) out_512[i] = xfer(sd, 0xFFu);
    skip(sd, 2); /* CRC */
    return leave(sd, 0);
}

int jes68k_sd_write(void *ctx, uint32_t lba, const uint8_t in_512[512]) {
    const jes68k_sd_t *sd = (const jes68k_sd_t *)ctx;
    sd->select(sd->ctx, true);
    if (command(sd, 24u, sd->sdhc ? lba : lba * 512u, 0x01u) != 0x00u) return leave(sd, -1);
    (void)xfer(sd, 0xFFu);
    (void)xfer(sd, 0xFEu); /* here comes the data */
    for (int i = 0; i < 512; i++) (void)xfer(sd, in_512[i]);
    skip(sd, 2); /* the CRC is not checked over SPI */
    if ((xfer(sd, 0xFFu) & 0x1Fu) != 0x05u) return leave(sd, -2); /* refused */
    const uint32_t t0 = sd->now_ms(sd->ctx);
    while (xfer(sd, 0xFFu) != 0xFFu) { /* low while it writes */
        if (sd->now_ms(sd->ctx) - t0 >= WRITE_MS) return leave(sd, -3);
        if (sd->idle) sd->idle(sd->ctx);
    }
    /* Only now it knows whether that worked: status, two bytes, all 0 */
    const uint8_t r1 = command(sd, 13u, 0u, 0x01u), r2 = xfer(sd, 0xFFu);
    return leave(sd, (r1 == 0u && r2 == 0u) ? 0 : -4);
}
