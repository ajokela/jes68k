#include "jes16_mac_boot.h"

#include <string.h>

/* What a Mac's clock chip holds after its battery was changed, as far as our emulator needs it (mac_rtc_init_pram there) */
static void first_settings(uint8_t b[JES16_MAC_SETTINGS_SIZE]) {
    memset(b, 0, JES16_MAC_SETTINGS_SIZE);
    b[0x00] = 0xA8u;                        /* valid */
    b[0x10] = 0xA8u;
    b[0x13] = 0x22u;
    b[0x79] = 0x01u;
    b[0x8A] = 0x05u;                        /* 32-bit addressing */
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static void read_settings(const jes16_ipc_hal_t *ipc, uint8_t b[JES16_MAC_SETTINGS_SIZE]) {
    for (uint32_t i = 0u; i < JES16_MAC_SETTINGS_SIZE; i += 4u) {
        uint32_t w = 0u;
        (void)jes16_ipc_read_word(ipc, JES16_MAC_SETTINGS_ADDR + i, &w);
        for (uint32_t k = 0u; k < 4u; k++) b[i + k] = (uint8_t)(w >> (24u - 8u * k));
    }
}

static int load_settings(const jes16_fat32_t *fs, const jes16_ipc_hal_t *ipc) {
    uint8_t b[JES16_MAC_SETTINGS_SIZE], back[JES16_MAC_SETTINGS_SIZE];
    jes16_fat32_file_t f;
    if (jes16_fat32_open(fs, JES16_MAC_SETTINGS_FILE, &f) != 0 || f.size_bytes != sizeof(b)) first_settings(b);
    else if (jes16_fat32_read(fs, &f, b, sizeof(b)) != (int32_t)sizeof(b)) return -2;
    jes16_ipc_set_addr(ipc, JES16_MAC_SETTINGS_ADDR);
    jes16_ipc_write_stream(ipc, b, sizeof(b));
    read_settings(ipc, back);
    return memcmp(b, back, sizeof(b)) == 0 ? 0 : -3;
}

int jes16_mac_load(const jes16_fat32_t *fs, const jes16_ipc_hal_t *ipc, const char *path, uint32_t *out_bytes) {
    jes16_fat32_file_t f;
    uint8_t  chunk[1024];
    uint32_t sum = 0u, first = 0u, last = 0u, back = 0u;
    if (jes16_fat32_open(fs, path, &f) != 0) return -1;
    const bool own = f.size_bytes == JES16_MAC_OWN_SIZE;
    if (!own && f.size_bytes != JES16_MAC_ROM_SIZE) return -21;

    jes16_ipc_set_addr(ipc, JES16_MAC_ROM_ADDR);
    for (uint32_t at = 0u; at < f.size_bytes; at += sizeof(chunk)) {
        if (jes16_fat32_read(fs, &f, chunk, sizeof(chunk)) != (int32_t)sizeof(chunk)) return -2;
        if (at == 0u) {
            first = be32(chunk);
            if (own ? memcmp(chunk + JES16_MAC_OWN_MARK_AT, JES16_MAC_OWN_MARK, sizeof(JES16_MAC_OWN_MARK) - 1u) != 0 : first != JES16_MAC_ROM_IICI) return -21;
        }
        for (uint32_t i = at == 0u ? 4u : 0u; i < sizeof(chunk); i += 2u) sum += (uint32_t)chunk[i] << 8 | chunk[i + 1u];
        last = be32(chunk + sizeof(chunk) - 4u);
        jes16_ipc_write_stream(ipc, chunk, sizeof(chunk));
    }
    if (!own && sum != JES16_MAC_ROM_IICI) return -21;
    if (jes16_ipc_read_word(ipc, JES16_MAC_ROM_ADDR, &back) != 0 || back != first) return -3;
    if (jes16_ipc_read_word(ipc, JES16_MAC_ROM_ADDR + f.size_bytes - 4u, &back) != 0 || back != last) return -3;
    if (out_bytes) *out_bytes = f.size_bytes;
    return load_settings(fs, ipc);
}

int jes16_mac_find_disk(const jes16_fat32_t *fs, const char *path, uint32_t *first_sector, uint32_t *sectors) {
    jes16_fat32_file_t f;
    uint8_t b[3u * 512u];
    *first_sector = *sectors = 0u;
    if (jes16_fat32_open(fs, path[0] ? path : JES16_MAC_DISK_FILE, &f) != 0) return path[0] ? -29 : 0;
    const int rc = jes16_fat32_in_one_piece(fs, &f, first_sector, sectors);
    if (rc != 0) return rc - 28;
    if (f.size_bytes < sizeof(b)) return 0;
    if (jes16_fat32_read(fs, &f, b, sizeof(b)) != (int32_t)sizeof(b)) return -22;
    const bool map = b[0] == 'E' && b[1] == 'R', volume = b[1024] == 'B' && b[1025] == 'D';
    return volume && !map ? -42 : 0;
}

void jes16_mac_settings_begin(jes16_mac_settings_t *s, const jes16_ipc_hal_t *ipc) {
    read_settings(ipc, s->byte);
    s->active = true;
    s->dirty  = false;
}

void jes16_mac_settings_look(jes16_mac_settings_t *s, const jes16_ipc_hal_t *ipc) {
    uint8_t b[JES16_MAC_SETTINGS_SIZE];
    if (!s->active) return;
    read_settings(ipc, b);
    if (memcmp(b, s->byte, sizeof(b)) == 0) return;
    memcpy(s->byte, b, sizeof(b));
    s->dirty = true;
}

static int fill(void *ctx, uint32_t offset, uint8_t out[512]) {
    memset(out, 0, 512u);
    if (offset == 0u) memcpy(out, ((const jes16_mac_settings_t *)ctx)->byte, JES16_MAC_SETTINGS_SIZE);
    return 0;
}

int jes16_mac_settings_store(jes16_mac_settings_t *s, const jes16_fat32_t *fs, jes16_block_write_fn write_sector) {
    const int rc = jes16_fat32_write_file(fs, write_sector, JES16_MAC_SETTINGS_FILE, JES16_MAC_SETTINGS_SIZE, fill, s, NULL);
    if (rc == 0) s->dirty = false;
    return rc;
}
