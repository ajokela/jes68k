// Our own test ROM for the Macintosh IIci in our emulator, for the test of the whole board (board_mac.h). No Apple software.
//
//   reference <folder>   writes own.rom, disk.img, settings.bin (what the clock chip keeps) and pictures.txt: the picture at
//                        rest after the start, after the key A, and after the mouse has moved, and our emulator's for each
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include "picture.h"
extern "C" {
#include "jes68k_emu.h"
#include "jes68k_mac.h"
}
static jes68k_emu_t emu;
static uint32_t fb[640 * 480], p[640 * 480];
static uint64_t picture() {
    jes68k_emu_step_frame(&emu);
    jes68k_mac_render_fb(&emu, fb);
    for (int k = 0; k < 640 * 480; k++) p[k] = (fb[k] & 0xFF) << 16 | (fb[k] & 0xFF00) | (fb[k] >> 16 & 0xFF);
    return mac_picture(p);
}
static uint64_t at_rest(const std::string &ppm) {
    uint64_t h = picture(); int same = 0;
    for (int i = 0; same < 40; i++) { if (i > 600) { printf("[FAIL] the picture never rests\n"); exit(1); } const uint64_t n = picture(); same = n == h ? same + 1 : 0; h = n; }
    FILE *o = fopen(ppm.c_str(), "wb"); fprintf(o, "P6\n640 480\n255\n"); for (uint32_t c : p) { fputc(c >> 16, o); fputc(c >> 8, o); fputc(c, o); } fclose(o);
    return h;
}
static bool write(const std::string &name, const void *d, size_t n) { FILE *o = fopen(name.c_str(), "wb"); return o && fwrite(d, 1, n, o) == n && !fclose(o); }
int main(int argc, char **argv) {
    if (argc != 2) { printf("[FAIL] reference <folder>\n"); return 1; }
    const std::string to = std::string(argv[1]) + "/";
    std::vector<uint8_t> disk(2000 * 512);
    for (size_t i = 0; i < disk.size(); i++) disk[i] = (uint8_t)(i * 7 ^ i >> 9);
    disk[0] = 'E'; disk[1] = 'R';
    if (!jes68k_emu_init(&emu)) return 1;
    jes68k_virtio_blk_alloc_sparse(&emu.blk, disk.size() / 512);
    jes68k_virtio_blk_write_bytes(&emu.blk, 0, disk.data(), (uint32_t)disk.size());
    if (!jes68k_emu_boot_mac_selftest(&emu)) return 1;
    bool ok = write(to + "own.rom", emu.mac.rom, emu.mac.rom_size) && write(to + "settings.bin", emu.mac.rtc.pram, 256) && write(to + "disk.img", disk.data(), disk.size());
    const uint64_t start = at_rest(to + "start.ppm");
    jes68k_mac_adb_key(&emu.mac, 0x00, true); for (int i = 0; i < 4; i++) picture(); jes68k_mac_adb_key(&emu.mac, 0x00, false);
    const uint64_t typed = at_rest(to + "typed.ppm");
    jes68k_mac_adb_mouse(&emu.mac, 40, 25, -1);
    const uint64_t moved = at_rest(to + "moved.ppm");
    FILE *o = fopen((to + "pictures.txt").c_str(), "w"); ok = ok && o && fprintf(o, "%016llx %016llx %016llx\n", (unsigned long long)start, (unsigned long long)typed, (unsigned long long)moved) > 0 && !fclose(o);
    if (start == typed || typed == moved || start == moved) { printf("[FAIL] key or mouse change nothing in the emulator\n"); return 1; }
    return ok ? 0 : 1;
}
