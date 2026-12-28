#include "jecd_protocol.h"
#include <string.h>

uint16_t jecd_crc16_ccitt(const uint8_t *data, uint32_t len) {
    uint16_t crc = 0xFFFFu;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

int jecd_encode_frame(uint8_t cmd, uint8_t status, const uint8_t *payload, uint16_t plen,
                      uint8_t *out, uint32_t out_max) {
    if (plen > JECD_MAX_PAYLOAD) return -1;
    uint32_t total = JECD_HEADER_LEN + (uint32_t)plen + 2u;
    if (total > out_max) return -2;

    out[0] = JECD_MAGIC_0;
    out[1] = JECD_MAGIC_1;
    out[2] = JECD_MAGIC_2;
    out[3] = JECD_MAGIC_3;
    out[4] = cmd;
    out[5] = status;
    out[6] = (uint8_t)(plen & 0xFFu);
    out[7] = (uint8_t)(plen >> 8);
    if (plen > 0u && payload != NULL) {
        memcpy(out + JECD_HEADER_LEN, payload, plen);
    }
    uint16_t crc = jecd_crc16_ccitt(out, JECD_HEADER_LEN + (uint32_t)plen);
    out[JECD_HEADER_LEN + plen]      = (uint8_t)(crc & 0xFFu);
    out[JECD_HEADER_LEN + plen + 1u] = (uint8_t)(crc >> 8);
    return (int)total;
}

int jecd_decode_frame(const uint8_t *in, uint32_t in_len,
                      uint8_t *out_cmd, uint8_t *out_status,
                      const uint8_t **out_payload, uint16_t *out_plen) {
    if (in_len < JECD_HEADER_LEN + 2u) return -1;
    if (in[0] != JECD_MAGIC_0 || in[1] != JECD_MAGIC_1 ||
        in[2] != JECD_MAGIC_2 || in[3] != JECD_MAGIC_3) return -2;

    uint16_t plen = (uint16_t)((uint16_t)in[6] | ((uint16_t)in[7] << 8));
    if (plen > JECD_MAX_PAYLOAD) return -3;
    uint32_t expected = JECD_HEADER_LEN + (uint32_t)plen + 2u;
    if (in_len < expected) return -4;

    uint16_t rx_crc = (uint16_t)((uint16_t)in[JECD_HEADER_LEN + plen] |
                                 ((uint16_t)in[JECD_HEADER_LEN + plen + 1u] << 8));
    uint16_t calc = jecd_crc16_ccitt(in, JECD_HEADER_LEN + (uint32_t)plen);
    if (rx_crc != calc) return -5;

    *out_cmd     = in[4];
    *out_status  = in[5];
    *out_payload = in + JECD_HEADER_LEN;
    *out_plen    = plen;
    return (int)expected;
}

void jecd_rx_reset(jecd_rx_t *rx) {
    rx->len  = 0u;
    rx->used = 0u;
}

static void rx_drop(jecd_rx_t *rx, uint32_t n) {
    rx->len -= n;
    if (rx->len > 0u) memmove(rx->buf, rx->buf + n, rx->len);
}

void jecd_rx_add(jecd_rx_t *rx, uint8_t byte) {
    if (rx->used > 0u) {
        rx_drop(rx, rx->used);
        rx->used = 0u;
    }
    if (rx->len < sizeof(rx->buf)) rx->buf[rx->len++] = byte;
}

bool jecd_rx_take(jecd_rx_t *rx, uint8_t *out_cmd, uint8_t *out_status,
                  const uint8_t **out_payload, uint16_t *out_plen) {
    static const uint8_t magic[4] = { JECD_MAGIC_0, JECD_MAGIC_1, JECD_MAGIC_2, JECD_MAGIC_3 };
    if (rx->used > 0u) {
        rx_drop(rx, rx->used);
        rx->used = 0u;
    }
    while (rx->len > 0u) {
        if (memcmp(rx->buf, magic, rx->len < 4u ? rx->len : 4u) == 0) {
            if (rx->len < JECD_HEADER_LEN + 2u) return false;
            int n = jecd_decode_frame(rx->buf, rx->len, out_cmd, out_status, out_payload, out_plen);
            if (n > 0) {
                rx->used = (uint32_t)n;
                return true;
            }
            if (n == -4) return false; /* the rest is still on its way */
        }
        /* Not a frame, or a damaged one: go on at the next byte that could start one */
        uint32_t n = 1u;
        while (n < rx->len && rx->buf[n] != JECD_MAGIC_0) n++;
        rx_drop(rx, n);
    }
    return false;
}
