// The Mac of our emulator as the reference, without the rest of the emulator: memory of the size the board gives it (8 + 8 MB).
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
extern "C" {
#include "jes68k_emu.h"
#include "jes68k_mac.h"
// What jes68k_mac.c asks of the rest of the emulator
inline std::vector<uint8_t> reference_disk;
void jes68k_emu_update_irqs(jes68k_emu_t *) {}
bool jes68k_virtio_blk_read_bytes(const jes68k_virtio_blk_t *, uint64_t at, uint8_t *to, uint32_t n) { if (at + n > reference_disk.size()) return false; std::memcpy(to, &reference_disk[at], n); return true; }
bool jes68k_virtio_blk_write_bytes(jes68k_virtio_blk_t *, uint64_t at, const uint8_t *from, uint32_t n) { if (at + n > reference_disk.size()) return false; std::memcpy(&reference_disk[at], from, n); return true; }
void jes68k_ym2612_write(jes68k_ym2612_t *, uint32_t, uint8_t) {}
uint64_t jes68k_start_date(uint64_t fixed, bool) { return fixed; }
}
struct Reference {
    jes68k_emu_t emu{};
    Reference() { emu.ram = (uint8_t *)std::calloc(1, JES68K_MAC_BANKA_SIZE + JES68K_MAC_BANKB_SIZE); jes68k_mac_init(&emu.mac); }
    jes68k_mac_t &mac() { return emu.mac; }
    void tick_e() { emu.mac.chunk_start_cycles = emu.total_cycles; jes68k_mac_tick_cycles(&emu.mac, 32); emu.total_cycles += 32; }       // one clock of 783.36 kHz
    uint8_t rd(uint32_t a) { return jes68k_mac_read8(&emu, a); }
    void wr(uint32_t a, uint8_t v) { jes68k_mac_write8(&emu, a, v); }
    // An image that is only an HFS volume gets the partition map and the driver that the emulator puts in front of it
    std::vector<uint8_t> whole_disk(const std::vector<uint8_t> &image) {
        reference_disk = image; emu.blk.disk_sectors = image.size() / 512;
        if (image.size() < 1026 || (image[0] == 'E' && image[1] == 'R') || image[1024] != 'B' || image[1025] != 'D') return image;
        wr(0x50010000u, 1); wr(0x50010010u, 5); wr(0x50010010u, 1); for (uint8_t v : { 0x28, 0, 0, 0, 0, 0, 0, 0, 64, 0 }) wr(0x50006000u, v);
        std::vector<uint8_t> all(64 * 512); for (auto &b : all) b = rd(0x50006000u);
        rd(0x50006000u); rd(0x50006000u); all.insert(all.end(), image.begin(), image.end()); return all;
    }
};
