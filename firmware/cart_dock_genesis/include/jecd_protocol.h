#ifndef JECD_PROTOCOL_H
#define JECD_PROTOCOL_H

#include <stdbool.h>
#include <stdint.h>

/*
 * JECD (Joki Entertainment Cartridge Dock) USB-C Binary Framing Protocol
 * Shared across JES-01 (JES-DN72 NES, JES-DS50 SMS) and JES-68K (JES-DG64 Genesis).
 *
 * Frame layout:
 *   [0..3]  Magic "JECD" (0x4A 0x45 0x43 0x44)
 *   [4]     Command / Response opcode
 *   [5]     Flags / Status (0 = OK)
 *   [6..7]  Payload length (LE uint16, <= 1024)
 *   [8..N]  Payload bytes
 *   [N+1..N+2] CRC-16/CCITT-FALSE over bytes [0..N] (LE uint16)
 */

#define JECD_MAGIC_0          0x4Au
#define JECD_MAGIC_1          0x45u
#define JECD_MAGIC_2          0x43u
#define JECD_MAGIC_3          0x44u
#define JECD_HEADER_LEN       8u
#define JECD_MAX_PAYLOAD      1024u
#define JECD_FRAME_MAX        (JECD_HEADER_LEN + JECD_MAX_PAYLOAD + 2u)

#define JECD_DOCK_GENESIS_64  0x03u  /* 0x01=NES72, 0x02=SMS50, 0x03=GENESIS64 */

#define JECD_CMD_PING         0x01u
#define JECD_CMD_PROBE_CART   0x02u
#define JECD_CMD_READ_ROM     0x03u
#define JECD_CMD_READ_SRAM    0x04u
#define JECD_CMD_WRITE_SRAM   0x05u
#define JECD_CMD_POWER_OFF    0x06u

/* Status byte of a reply */
#define JECD_ST_OK            0x00u
#define JECD_ST_NO_CART       0x01u  /* no cartridge, or pulled while it was read */
#define JECD_ST_BAD_REQUEST   0x02u  /* range or length not possible */
#define JECD_ST_FAULT         0x03u  /* the slot draws too much current */
#define JECD_ST_BAD_HEADER    0x04u  /* no Sega header at $000100 */
#define JECD_ST_NOT_OPEN      0x05u  /* slot is off: PROBE_CART first */

/* PING reply: dock type, 'D', 'G', '6', '4', then one byte with these bits. The first firmware did not send
 * it; do not switch the slot on with that one, its order of doing so can damage battery saves. */
#define JECD_PING_CART        0x01u  /* a cartridge is in the slot */
#define JECD_PING_POWERED     0x02u  /* the slot has 5 V */

/* Collects frames from a byte stream and finds the next one again after noise or a damaged frame */
typedef struct {
    uint8_t  buf[JECD_FRAME_MAX];
    uint32_t len;
    uint32_t used; /* length of the frame that jecd_rx_take() returned last */
} jecd_rx_t;

uint16_t jecd_crc16_ccitt(const uint8_t *data, uint32_t len);
int      jecd_encode_frame(uint8_t cmd, uint8_t status, const uint8_t *payload, uint16_t plen,
                           uint8_t *out, uint32_t out_max);
int      jecd_decode_frame(const uint8_t *in, uint32_t in_len,
                           uint8_t *out_cmd, uint8_t *out_status,
                           const uint8_t **out_payload, uint16_t *out_plen);
void     jecd_rx_reset(jecd_rx_t *rx);
/* After every byte call jecd_rx_take() until it returns false. The payload is valid until the next call. */
void     jecd_rx_add(jecd_rx_t *rx, uint8_t byte);
bool     jecd_rx_take(jecd_rx_t *rx, uint8_t *out_cmd, uint8_t *out_status,
                      const uint8_t **out_payload, uint16_t *out_plen);

#endif /* JECD_PROTOCOL_H */
