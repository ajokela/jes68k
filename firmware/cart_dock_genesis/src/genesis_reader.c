#include "dg64_hw.h"
#include <string.h>

static uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint16_t be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static void dg64_select_addr(dg64_reader_t *r, uint32_t byte_addr) {
    uint8_t mid = (uint8_t)((byte_addr >> 9) & 0xFFu);        /* VA[16:9] */
    uint8_t hi  = (uint8_t)(((byte_addr >> 17) & 0x7Fu) | 0x80u); /* VA[23:17] + /M3=1 (Genesis mode) */
    if (!r->latches_valid || r->cached_mid != mid) {
        r->hal->latch_mid(mid);
        r->cached_mid = mid;
    }
    if (!r->latches_valid || r->cached_hi != hi) {
        r->hal->latch_hi(hi);
        r->cached_hi = hi;
    }
    r->latches_valid = true;
}

void dg64_init(dg64_reader_t *r, const dg64_hal_t *hal) {
    memset(r, 0, sizeof(*r));
    r->hal = hal;
    hal->bus_oe_set(false);
    hal->power_set(false);
    hal->set_leds(false, false);
}

int dg64_power_up(dg64_reader_t *r) {
    const dg64_hal_t *h = r->hal;
    if (!h->is_cart_inserted()) {
        h->set_leds(false, true);
        return -1;
    }
    /* Safe sequence: bus Hi-Z -> apply +5V_CART -> verify no AP2171 fault -> enable OE -> release /VRES */
    h->bus_oe_set(false);
    h->set_reset_n(false);
    if (!h->power_set(true) || h->is_fault()) {
        dg64_power_down(r);
        h->set_leds(false, true);
        return -2;
    }
    h->bus_oe_set(true);
    r->latches_valid = false;
    dg64_select_addr(r, 0u);
    h->set_reset_n(true);
    r->session_open = true;
    h->set_leds(true, false);
    return 0;
}

void dg64_power_down(dg64_reader_t *r) {
    const dg64_hal_t *h = r->hal;
    /* Battery-save safe sequence: assert reset -> tri-state Ioff transceivers/latches -> cut +5V_CART */
    h->set_reset_n(false);
    h->bus_oe_set(false);
    h->power_set(false);
    r->session_open = false;
    r->latches_valid = false;
    h->set_leds(false, false);
}

uint16_t dg64_read_word(dg64_reader_t *r, uint32_t byte_addr) {
    dg64_select_addr(r, byte_addr);
    uint8_t low = (uint8_t)((byte_addr >> 1) & 0xFFu); /* VA[8:1] */
    return r->hal->rom_read_word(low);
}

int dg64_probe_header(dg64_reader_t *r, dg64_cart_info_t *info) {
    if (!r->session_open) return -1;
    memset(info, 0, sizeof(*info));

    uint8_t hdr[0x100];
    for (uint32_t off = 0; off < 0x100u; off += 2u) {
        uint16_t w = dg64_read_word(r, 0x100u + off);
        hdr[off]     = (uint8_t)(w >> 8);
        hdr[off + 1] = (uint8_t)(w & 0xFFu);
    }

    memcpy(info->console_id, hdr + 0x00, 16);
    info->console_id[16] = '\0';
    memcpy(info->domestic_name, hdr + 0x20, 48);
    info->domestic_name[48] = '\0';

    if (strncmp(info->console_id, "SEGA", 4) != 0) {
        return -2;
    }

    info->header_checksum = be16(hdr + 0x8E);
    info->rom_start = be32(hdr + 0xA0);
    info->rom_end   = be32(hdr + 0xA4);
    if (info->rom_end < info->rom_start) return -3;
    info->rom_size = (info->rom_end - info->rom_start) + 1u;
    info->is_ssf2_mapper = (info->rom_size > 0x400000u);

    /* Standard Sega Mega Drive SRAM Header at $0001B0..$0001BB ('R','A', type, 0x20, start, end) */
    if (hdr[0xB0] == 'R' && hdr[0xB1] == 'A' && (hdr[0xB2] & 0x80u) != 0u) {
        info->has_sram = true;
        uint8_t stype = hdr[0xB2];
        info->sram_is_odd_bytes  = ((stype & 0x18u) == 0x18u);
        info->sram_is_even_bytes = ((stype & 0x18u) == 0x10u);
        info->sram_start = be32(hdr + 0xB4);
        info->sram_end   = be32(hdr + 0xB8);
        if (info->sram_end >= info->sram_start) {
            if (info->sram_is_odd_bytes || info->sram_is_even_bytes) {
                /* Byte-wide odd/even SRAM (e.g. $200001..$203FFF = 8192 odd bytes) */
                info->sram_size = ((info->sram_end - info->sram_start) / 2u) + 1u;
            } else {
                info->sram_size = (info->sram_end - info->sram_start) + 1u;
            }
        }
    }
    return 0;
}

uint16_t dg64_compute_md_checksum(const uint8_t *rom, uint32_t rom_size) {
    uint16_t sum = 0;
    for (uint32_t i = 0x200u; i + 1u < rom_size; i += 2u) {
        sum = (uint16_t)(sum + be16(rom + i));
    }
    return sum;
}

int dg64_read_rom(dg64_reader_t *r, const dg64_cart_info_t *info, uint8_t *out, uint32_t max_len) {
    if (!r->session_open || info->rom_size > max_len) return -1;
    if (r->hal->is_fault()) {
        dg64_power_down(r);
        return -2;
    }

    if (!info->is_ssf2_mapper) {
        for (uint32_t off = 0; off < info->rom_size; off += 2u) {
            uint16_t w = dg64_read_word(r, off);
            out[off]     = (uint8_t)(w >> 8);
            out[off + 1] = (uint8_t)(w & 0xFFu);
        }
    } else {
        /* Super Street Fighter II /TIME mapper: 512KB banks via $A130F3..$A130FF */
        uint32_t banks = (info->rom_size + 0x7FFFFu) / 0x80000u;
        for (uint32_t b = 0; b < banks; b++) {
            if (b > 0u) {
                /* Map bank b into slot 7 ($380000-$3FFFFF) via $A130FF (VA[7:1] = 0x7F) */
                r->hal->time_write_byte(0x7Fu, (uint8_t)b);
                r->latches_valid = false;
            }
            uint32_t base_addr = (b == 0u) ? 0x000000u : 0x380000u;
            uint32_t chunk = info->rom_size - (b * 0x80000u);
            if (chunk > 0x80000u) chunk = 0x80000u;
            for (uint32_t off = 0; off < chunk; off += 2u) {
                uint16_t w = dg64_read_word(r, base_addr + off);
                out[b * 0x80000u + off]     = (uint8_t)(w >> 8);
                out[b * 0x80000u + off + 1] = (uint8_t)(w & 0xFFu);
            }
        }
        /* Restore default SSF2 slot 7 mapping */
        r->hal->time_write_byte(0x7Fu, 7u);
        r->latches_valid = false;
    }
    return 0;
}

int dg64_read_sram(dg64_reader_t *r, const dg64_cart_info_t *info, uint8_t *out, uint32_t max_len) {
    if (!r->session_open || !info->has_sram || info->sram_size > max_len) return -1;
    /* Enable SRAM mapping via /TIME $A130F1 (VA[7:1] = 0x78) bit 0 = 1 (read-only lock bit 1 = 0) */
    r->hal->time_write_byte(0x78u, 0x01u);
    r->latches_valid = false;

    uint32_t stride = (info->sram_is_odd_bytes || info->sram_is_even_bytes) ? 2u : 1u;
    for (uint32_t i = 0; i < info->sram_size; i++) {
        uint32_t addr = info->sram_start + i * stride;
        dg64_select_addr(r, addr);
        bool odd = info->sram_is_odd_bytes || ((addr & 1u) != 0u);
        out[i] = r->hal->sram_read_byte((uint8_t)((addr >> 1) & 0xFFu), odd);
    }

    /* Re-disable SRAM mapping cleanly so ROM upper bank is restored */
    r->hal->time_write_byte(0x78u, 0x00u);
    r->latches_valid = false;
    return 0;
}

int dg64_write_sram(dg64_reader_t *r, const dg64_cart_info_t *info, const uint8_t *in, uint32_t len) {
    if (!r->session_open || !info->has_sram || len > info->sram_size) return -1;
    /* Unlock SRAM write via /TIME $A130F1 bit 0 = 1, bit 1 = 0 (write-enabled) */
    r->hal->time_write_byte(0x78u, 0x01u);
    r->latches_valid = false;

    uint32_t stride = (info->sram_is_odd_bytes || info->sram_is_even_bytes) ? 2u : 1u;
    for (uint32_t i = 0; i < len; i++) {
        uint32_t addr = info->sram_start + i * stride;
        dg64_select_addr(r, addr);
        bool odd = info->sram_is_odd_bytes || ((addr & 1u) != 0u);
        r->hal->sram_write_byte((uint8_t)((addr >> 1) & 0xFFu), in[i], odd);
    }

    /* Re-lock SRAM immediately after write to protect battery saves! */
    r->hal->time_write_byte(0x78u, 0x00u);
    r->latches_valid = false;
    return 0;
}
