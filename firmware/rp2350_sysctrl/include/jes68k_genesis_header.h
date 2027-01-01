#ifndef JES68K_GENESIS_HEADER_H
#define JES68K_GENESIS_HEADER_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*
 * Sega Genesis / Mega Drive cartridge header ($000100..$0001FF), read by the cartridge dock (genesis_reader.c),
 * by the console's dock client (jes68k_dock.c) and for ROM files on the microSD card (jes68k_menu.c).
 */

#define GENESIS_HEADER_ADDR     0x100u
#define GENESIS_HEADER_LEN      0x100u
#define GENESIS_ROM_MAX_BYTES   0x800000u

#define GENESIS_REGION_JAPAN    0x01u
#define GENESIS_REGION_USA      0x04u
#define GENESIS_REGION_EUROPE   0x08u

typedef struct {
    char     title[49];       /* domestic name, as it is in the header */
    uint32_t rom_first;
    uint32_t rom_last;
    uint16_t checksum;
    bool     has_ram;         /* battery RAM on the bus; serial EEPROMs do not count */
    bool     ram_odd;         /* only on the odd bytes (D7..D0) */
    bool     ram_even;        /* only on the even bytes (D15..D8) */
    uint32_t ram_first;
    uint32_t ram_last;
    uint8_t  regions;         /* GENESIS_REGION_*, 0 = the header does not say */
} genesis_header_t;

static inline uint32_t genesis_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* The system name starts with "SEGA"; some cartridges put a space in front of it */
static inline bool genesis_header_valid(const uint8_t hdr[GENESIS_HEADER_LEN]) {
    return memcmp(hdr, "SEGA", 4) == 0 || memcmp(hdr, " SEGA", 5) == 0;
}

/* hdr = the 256 bytes at $000100. Returns false when it is not a Sega header. */
static inline bool genesis_parse_header(const uint8_t hdr[GENESIS_HEADER_LEN], genesis_header_t *out) {
    memset(out, 0, sizeof(*out));
    if (!genesis_header_valid(hdr)) return false;
    memcpy(out->title, hdr + 0x20, 48);
    out->checksum  = (uint16_t)(((uint16_t)hdr[0x8E] << 8) | hdr[0x8F]);
    out->rom_first = genesis_be32(hdr + 0xA0);
    out->rom_last  = genesis_be32(hdr + 0xA4);

    /* $1B0: 'R','A', type (bit 7 set, bits 4..3 = lane), $20 = RAM on the bus ($40 = serial EEPROM), first, last */
    uint32_t first = genesis_be32(hdr + 0xB4), last = genesis_be32(hdr + 0xB8);
    if (hdr[0xB0] == 'R' && hdr[0xB1] == 'A' && (hdr[0xB2] & 0x80u) != 0u && hdr[0xB3] == 0x20u &&
        last >= first && last <= 0xFFFFFFu) {
        out->has_ram   = true;
        out->ram_odd   = (hdr[0xB2] & 0x18u) == 0x18u;
        out->ram_even  = (hdr[0xB2] & 0x18u) == 0x10u;
        out->ram_first = first;
        out->ram_last  = last;
    }

    /* $1F0: "J", "U", "E" in any mix, or one hexadecimal digit with one bit for each region */
    for (uint32_t i = 0; i < 3u; i++) {
        char c = (char)hdr[0xF0 + i];
        if      (c == 'J') out->regions |= GENESIS_REGION_JAPAN;
        else if (c == 'U') out->regions |= GENESIS_REGION_USA;
        else if (c == 'E') out->regions |= GENESIS_REGION_EUROPE;
        else if (c >= '0' && c <= '9') out->regions |= (uint8_t)(c - '0');
        else if (c >= 'A' && c <= 'F') out->regions |= (uint8_t)(c - 'A' + 10);
    }
    if (out->regions & 0x02u) out->regions |= GENESIS_REGION_JAPAN;
    out->regions &= (uint8_t)(GENESIS_REGION_JAPAN | GENESIS_REGION_USA | GENESIS_REGION_EUROPE);
    return true;
}

#endif /* JES68K_GENESIS_HEADER_H */
