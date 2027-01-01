#include "jes68k_w25q.h"

#include <string.h>

static uint32_t crc32_update(uint32_t crc, const uint8_t *data, uint32_t len) {
    for (uint32_t i = 0u; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = -(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return crc;
}

static void w25q_wren(const jes68k_w25q_hal_t *hal) {
    uint8_t cmd = 0x06u;
    hal->cs_set(hal->ctx, true);
    hal->spi_txrx(hal->ctx, &cmd, NULL, 1u);
    hal->cs_set(hal->ctx, false);
}

bool jes68k_w25q_check_jedec(const jes68k_w25q_hal_t *hal, uint8_t out_id[3]) {
    if (!hal || !hal->cs_set || !hal->spi_txrx) return false;
    uint8_t tx[4] = { 0x9Fu, 0xFFu, 0xFFu, 0xFFu };
    uint8_t rx[4] = { 0 };
    hal->cs_set(hal->ctx, true);
    hal->spi_txrx(hal->ctx, tx, rx, 4u);
    hal->cs_set(hal->ctx, false);
    if (out_id) {
        out_id[0] = rx[1];
        out_id[1] = rx[2];
        out_id[2] = rx[3];
    }
    return (rx[1] == JES68K_W25Q128_JEDEC_MFR &&
            rx[2] == JES68K_W25Q128_JEDEC_TYPE &&
            rx[3] == JES68K_W25Q128_JEDEC_CAP);
}

int jes68k_w25q_wait_ready(const jes68k_w25q_hal_t *hal, uint32_t max_polls) {
    for (uint32_t i = 0u; i < max_polls; i++) {
        uint8_t tx[2] = { 0x05u, 0xFFu };
        uint8_t rx[2] = { 0 };
        hal->cs_set(hal->ctx, true);
        hal->spi_txrx(hal->ctx, tx, rx, 2u);
        hal->cs_set(hal->ctx, false);
        if ((rx[1] & 0x01u) == 0u) return 0; /* BUSY/WIP cleared */
    }
    return -1;
}

int jes68k_w25q_erase_sector_4k(const jes68k_w25q_hal_t *hal, uint32_t addr) {
    uint8_t cmd[4] = {
        0x20u,
        (uint8_t)((addr >> 16) & 0xFFu),
        (uint8_t)((addr >> 8)  & 0xFFu),
        (uint8_t)(addr & 0xFFu)
    };
    w25q_wren(hal);
    hal->cs_set(hal->ctx, true);
    hal->spi_txrx(hal->ctx, cmd, NULL, 4u);
    hal->cs_set(hal->ctx, false);
    return jes68k_w25q_wait_ready(hal, 500000u);
}

int jes68k_w25q_program_page_256(const jes68k_w25q_hal_t *hal, uint32_t addr, const uint8_t *data, uint32_t len) {
    if (!data || len == 0u || len > 256u) return -1;
    uint8_t cmd[4] = {
        0x02u,
        (uint8_t)((addr >> 16) & 0xFFu),
        (uint8_t)((addr >> 8)  & 0xFFu),
        (uint8_t)(addr & 0xFFu)
    };
    w25q_wren(hal);
    hal->cs_set(hal->ctx, true);
    hal->spi_txrx(hal->ctx, cmd, NULL, 4u);
    hal->spi_txrx(hal->ctx, data, NULL, len);
    hal->cs_set(hal->ctx, false);
    return jes68k_w25q_wait_ready(hal, 100000u);
}

int jes68k_w25q_read(const jes68k_w25q_hal_t *hal, uint32_t addr, uint8_t *dst, uint32_t len) {
    if (!dst || len == 0u) return -1;
    uint8_t cmd[4] = {
        0x03u,
        (uint8_t)((addr >> 16) & 0xFFu),
        (uint8_t)((addr >> 8)  & 0xFFu),
        (uint8_t)(addr & 0xFFu)
    };
    hal->cs_set(hal->ctx, true);
    hal->spi_txrx(hal->ctx, cmd, NULL, 4u);
    hal->spi_txrx(hal->ctx, NULL, dst, len);
    hal->cs_set(hal->ctx, false);
    return 0;
}

int jes68k_w25q_stream_program_ecp5(
    const jes68k_w25q_hal_t *hal,
    jes68k_stream_read_fn    stream_fn,
    void                   *stream_ctx,
    uint32_t               *out_total_bytes,
    uint32_t               *out_crc32
) {
    if (!hal || !stream_fn) return -1;

    static uint8_t wbuf[4096], vbuf[4096]; /* too large for the stack of the RP2350 */
    uint32_t total = 0u;
    uint32_t crc   = 0xFFFFFFFFu;
    uint32_t addr  = 0u;

    /* Step 1: Read first chunk (up to 4 KB) & verify ECP5 0xBD 0xB3 sync BEFORE erasing! */
    int32_t n = stream_fn(stream_ctx, wbuf, (uint32_t)sizeof(wbuf));
    if (n < 16) return -2;

    bool sync_ok = false;
    for (int32_t i = 0; i + 3 < n; i++) {
        if (wbuf[i] == 0xBDu && wbuf[i + 1] == 0xB3u) {
            sync_ok = true;
            break;
        }
    }
    if (!sync_ok) return -3;

    /* Step 2: Verify W25Q128JVSIQ JEDEC ID */
    if (!jes68k_w25q_check_jedec(hal, NULL)) return -4;

    /* M4: Ensure Quad Enable (SR2 bit 1, QE=1) is set so ECP5 QSPI boot works even on -IM flash */
    {
        uint8_t sr2_tx[2] = { 0x35u, 0xFFu };
        uint8_t sr2_rx[2] = { 0u, 0u };
        hal->cs_set(hal->ctx, true);
        hal->spi_txrx(hal->ctx, sr2_tx, sr2_rx, 2u);
        hal->cs_set(hal->ctx, false);
        if ((sr2_rx[1] & 0x02u) == 0u) {
            uint8_t wr_sr2[2] = { 0x31u, (uint8_t)(sr2_rx[1] | 0x02u) };
            w25q_wren(hal);
            hal->cs_set(hal->ctx, true);
            hal->spi_txrx(hal->ctx, wr_sr2, NULL, 2u);
            hal->cs_set(hal->ctx, false);
            (void)jes68k_w25q_wait_ready(hal, 100000u);
        }
    }

    /* Step 3: Stream 4 KB sectors: Compare -> Erase -> Program 16x 256B pages -> Readback Verify */
    while (n > 0) {
        uint32_t ulen = (uint32_t)n;
        if (addr + ulen > (16u * 1024u * 1024u)) return -5;

        /* A sector that is right already is not worn out for nothing: after power-on the menu often loads
         * the bitstream that is in the flash anyway */
        if (jes68k_w25q_read(hal, addr, vbuf, ulen) != 0) return -8;
        if (memcmp(wbuf, vbuf, ulen) != 0) {
            if (jes68k_w25q_erase_sector_4k(hal, addr) != 0) return -6;

            for (uint32_t off = 0u; off < ulen; off += 256u) {
                uint32_t plen = ((ulen - off) > 256u) ? 256u : (ulen - off);
                if (jes68k_w25q_program_page_256(hal, addr + off, wbuf + off, plen) != 0) return -7;
            }

            if (jes68k_w25q_read(hal, addr, vbuf, ulen) != 0) return -8;
            if (memcmp(wbuf, vbuf, ulen) != 0) return -9; /* Verify mismatch! */
        }

        crc    = crc32_update(crc, wbuf, ulen);
        total += ulen;
        addr  += ulen;

        if (ulen < (uint32_t)sizeof(wbuf)) break;
        n = stream_fn(stream_ctx, wbuf, (uint32_t)sizeof(wbuf));
        if (n < 0) return -10;
    }

    if (out_total_bytes) *out_total_bytes = total;
    if (out_crc32)       *out_crc32       = ~crc;
    return 0;
}
