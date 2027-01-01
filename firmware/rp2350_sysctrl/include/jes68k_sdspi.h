#ifndef JES68K_SDSPI_H
#define JES68K_SDSPI_H

#include <stdbool.h>
#include <stdint.h>

/* A microSD card over SPI: start, read and write single sectors. The functions below are filled in by the board. */
typedef struct {
    uint8_t  (*xfer)(void *ctx, uint8_t out);      /* one byte out, one in */
    void     (*select)(void *ctx, bool on);        /* CS_N low / high */
    void     (*fast)(void *ctx);                   /* the card is ready: full clock. NULL = none */
    uint32_t (*now_ms)(void *ctx);
    void     (*idle)(void *ctx);                   /* while the card is slow to answer. NULL = just wait */
    void     *ctx;
    bool      sdhc;                                /* addresses are sectors, not bytes */
} jes68k_sd_t;

int jes68k_sd_start(jes68k_sd_t *sd);                                           /* 0 = ready */
int jes68k_sd_read(void *sd, uint32_t lba, uint8_t out_512[512]);              /* 0 = read; fits jes68k_block_read_fn */
int jes68k_sd_write(void *sd, uint32_t lba, const uint8_t in_512[512]);        /* 0 = the card says that it is written */

#endif /* JES68K_SDSPI_H */
