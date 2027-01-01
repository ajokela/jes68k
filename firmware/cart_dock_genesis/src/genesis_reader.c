#include "dg64_hw.h"
#include "../../rp2350_sysctrl/include/jes68k_genesis_header.h"
#include <string.h>

static uint16_t be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static void dg64_select_addr(dg64_reader_t *r, uint32_t byte_addr) {
    uint8_t mid = dg64_addr_mid(byte_addr);
    uint8_t hi  = dg64_addr_hi(byte_addr);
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
    if (r->session_open) dg64_power_down(r); /* a fresh start also resets the cartridge's own bank switch */
    if (!h->is_cart_inserted()) {
        dg64_power_down(r);
        h->set_leds(false, true);
        return -1;
    }
    /* power_set() puts all strobes high and /VRES low on the slot before the 5 V, see dg64_bus.c */
    h->set_reset_n(false);
    if (!h->power_set(true) || h->is_fault()) {
        dg64_power_down(r);
        h->set_leds(false, true);
        return -2;
    }
    h->bus_oe_set(true); /* from here on the address latches too */
    r->latches_valid = false;
    dg64_select_addr(r, 0u);
    h->set_reset_n(true);
    r->session_open = true;
    h->set_leds(true, false);
    return 0;
}

void dg64_power_down(dg64_reader_t *r) {
    const dg64_hal_t *h = r->hal;
    /* Reset, 5 V off with the strobes still driven high, and only then the level shifters off */
    h->set_reset_n(false);
    h->power_set(false);
    h->bus_oe_set(false);
    r->session_open = false;
    r->latches_valid = false;
    h->set_leds(false, false);
}

uint16_t dg64_read_word(dg64_reader_t *r, uint32_t byte_addr) {
    dg64_select_addr(r, byte_addr);
    return r->hal->rom_read_word(dg64_addr_low(byte_addr));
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

    genesis_header_t gh;
    if (!genesis_parse_header(hdr, &gh)) return -2;
    memcpy(info->domestic_name, gh.title, sizeof(info->domestic_name));
    info->header_checksum = gh.checksum;
    info->rom_start = gh.rom_first;
    info->rom_end   = gh.rom_last;
    if (gh.rom_last < gh.rom_first || gh.rom_last - gh.rom_first >= GENESIS_ROM_MAX_BYTES) return -3;
    info->rom_size = (gh.rom_last - gh.rom_first) + 1u;
    info->is_ssf2_mapper = (info->rom_size > 0x400000u);

    if (gh.has_ram) {
        info->has_sram           = true;
        info->sram_is_odd_bytes  = gh.ram_odd;
        info->sram_is_even_bytes = gh.ram_even;
        info->sram_start         = gh.ram_first;
        info->sram_end           = gh.ram_last;
        /* Byte-wide odd/even SRAM: e.g. $200001..$203FFF = 8192 odd bytes */
        info->sram_size = (gh.ram_last - gh.ram_first) / ((gh.ram_odd || gh.ram_even) ? 2u : 1u) + 1u;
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

int dg64_read_rom_range(dg64_reader_t *r, const dg64_cart_info_t *info, uint32_t off, uint8_t *out, uint32_t len) {
    uint32_t size = (info->rom_size + 1u) & ~1u; /* the bus is 16 bits wide */
    if (!r->session_open || (off & 1u) != 0u || (len & 1u) != 0u || off > size || len > size - off) return -1;
    if (r->hal->is_fault()) {
        dg64_power_down(r);
        return -2;
    }
    uint8_t slot7 = 7u;
    for (uint32_t i = 0; i < len; i += 2u) {
        uint32_t a = off + i;
        if (info->is_ssf2_mapper && a >= 0x380000u) {
            /* Super Street Fighter II: 512 KB banks, all from bank 7 up through $380000-$3FFFFF via $A130FF */
            uint8_t bank = (uint8_t)(a >> 19);
            if (bank != slot7) {
                r->hal->time_write_byte(0x7Fu, bank);
                r->latches_valid = false;
                slot7 = bank;
            }
            a = 0x380000u | (a & 0x7FFFFu);
        }
        uint16_t w = dg64_read_word(r, a);
        out[i]      = (uint8_t)(w >> 8);
        out[i + 1u] = (uint8_t)(w & 0xFFu);
    }
    if (slot7 != 7u) {
        r->hal->time_write_byte(0x7Fu, 7u);
        r->latches_valid = false;
    }
    return 0;
}

int dg64_read_rom(dg64_reader_t *r, const dg64_cart_info_t *info, uint8_t *out, uint32_t max_len) {
    uint32_t len = (info->rom_size + 1u) & ~1u;
    if (len > max_len) return -1;
    return dg64_read_rom_range(r, info, 0u, out, len);
}

/* RAM instead of ROM at $200000: $A130F1 bit 0. Back to ROM after every access. */
static void dg64_map_sram(dg64_reader_t *r, bool on) {
    r->hal->time_write_byte(0x78u, on ? 0x01u : 0x00u);
    r->latches_valid = false;
}

static uint32_t dg64_select_sram(dg64_reader_t *r, const dg64_cart_info_t *info, uint32_t off) {
    uint32_t stride = (info->sram_is_odd_bytes || info->sram_is_even_bytes) ? 2u : 1u;
    uint32_t addr   = info->sram_start + off * stride;
    if (info->sram_is_odd_bytes)  addr |= 1u;
    if (info->sram_is_even_bytes) addr &= ~1u;
    dg64_select_addr(r, addr);
    return addr;
}

static bool dg64_sram_range_ok(const dg64_reader_t *r, const dg64_cart_info_t *info, uint32_t off, uint32_t len) {
    return r->session_open && info->has_sram && off <= info->sram_size && len <= info->sram_size - off;
}

int dg64_read_sram_range(dg64_reader_t *r, const dg64_cart_info_t *info, uint32_t off, uint8_t *out, uint32_t len) {
    if (!dg64_sram_range_ok(r, info, off, len)) return -1;
    dg64_map_sram(r, true);
    for (uint32_t i = 0; i < len; i++) {
        uint32_t addr = dg64_select_sram(r, info, off + i);
        out[i] = r->hal->sram_read_byte(dg64_addr_low(addr), (addr & 1u) != 0u);
    }
    dg64_map_sram(r, false);
    return 0;
}

int dg64_write_sram_range(dg64_reader_t *r, const dg64_cart_info_t *info, uint32_t off, const uint8_t *in, uint32_t len) {
    if (!dg64_sram_range_ok(r, info, off, len)) return -1;
    dg64_map_sram(r, true);
    for (uint32_t i = 0; i < len; i++) {
        uint32_t addr = dg64_select_sram(r, info, off + i);
        r->hal->sram_write_byte(dg64_addr_low(addr), in[i], (addr & 1u) != 0u);
    }
    dg64_map_sram(r, false); /* Re-lock at once to protect the battery save */
    return 0;
}

int dg64_read_sram(dg64_reader_t *r, const dg64_cart_info_t *info, uint8_t *out, uint32_t max_len) {
    if (info->sram_size > max_len) return -1;
    return dg64_read_sram_range(r, info, 0u, out, info->sram_size);
}

int dg64_write_sram(dg64_reader_t *r, const dg64_cart_info_t *info, const uint8_t *in, uint32_t len) {
    return dg64_write_sram_range(r, info, 0u, in, len);
}
