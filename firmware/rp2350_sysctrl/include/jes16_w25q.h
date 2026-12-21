#ifndef JES16_W25Q_H
#define JES16_W25Q_H

#include <stdbool.h>
#include <stdint.h>

/*
 * JES-16 (jes68k) — Winbond W25Q128JVSIQ (U_FL_FPGA) Streaming Flash Driver (C11)
 * Safely erases (4 KB sectors), programs (256 B pages), and readback-verifies
 * multi-megabyte Lattice ECP5-85F bitstreams in 4 KB RAM chunks while ECP5
 * FPGA_PROGRAM_N is held LOW. Never erases flash until 0xBD 0xB3 sync is verified!
 */

#define JES16_W25Q128_JEDEC_MFR  0xEFu
#define JES16_W25Q128_JEDEC_TYPE 0x40u
#define JES16_W25Q128_JEDEC_CAP  0x18u

typedef struct {
    void (*cs_set)(void *ctx, bool active_low_asserted);
    void (*spi_txrx)(void *ctx, const uint8_t *tx, uint8_t *rx, uint32_t len);
    void *ctx;
} jes16_w25q_hal_t;

/* Callback supplying next bitstream chunk (up to max_len bytes). Returns bytes read, 0=EOF, <0=err. */
typedef int32_t (*jes16_stream_read_fn)(void *ctx, uint8_t *buf, uint32_t max_len);

bool jes16_w25q_check_jedec(const jes16_w25q_hal_t *hal, uint8_t out_id[3]);
int  jes16_w25q_wait_ready(const jes16_w25q_hal_t *hal, uint32_t max_polls);
int  jes16_w25q_erase_sector_4k(const jes16_w25q_hal_t *hal, uint32_t addr);
int  jes16_w25q_program_page_256(const jes16_w25q_hal_t *hal, uint32_t addr, const uint8_t *data, uint32_t len);
int  jes16_w25q_read(const jes16_w25q_hal_t *hal, uint32_t addr, uint8_t *dst, uint32_t len);

/*
 * Stream an ECP5 bitstream of arbitrary size (up to 16 MB) into W25Q128JVSIQ:
 *   1. Reads first 4 KB chunk & verifies Lattice ECP5 0xBD 0xB3 sync word BEFORE erasing!
 *   2. Verifies W25Q128 JEDEC ID (0xEF 0x40 0x18).
 *   3. For each 4 KB sector: erases (0x20), programs 16x 256 B pages (0x02),
 *      and reads back to confirm 100% byte-exact match + computes full CRC-32.
 */
int jes16_w25q_stream_program_ecp5(
    const jes16_w25q_hal_t *hal,
    jes16_stream_read_fn    stream_fn,
    void                   *stream_ctx,
    uint32_t               *out_total_bytes,
    uint32_t               *out_crc32
);

#endif /* JES16_W25Q_H */
