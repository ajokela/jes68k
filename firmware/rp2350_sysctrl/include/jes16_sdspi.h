#ifndef JES16_SDSPI_H
#define JES16_SDSPI_H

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
} jes16_sd_t;

int jes16_sd_start(jes16_sd_t *sd);                                           /* 0 = ready */
int jes16_sd_read(void *sd, uint32_t lba, uint8_t out_512[512]);              /* 0 = read; fits jes16_block_read_fn */
int jes16_sd_write(void *sd, uint32_t lba, const uint8_t in_512[512]);        /* 0 = the card says that it is written */

#endif /* JES16_SDSPI_H */
