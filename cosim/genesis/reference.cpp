// What our emulator shows, on its own 68000. The tests with the virtual 68030 compare with it.
//
//   reference <demo|file> <pictures> <cartridge out> <list out>            first without any button, then with RIGHT held down
//   reference <demo|file> <pictures> <cartridge out> <list out> buttons    number and hash of each picture, with the buttons of picture.h
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <vector>
#include "picture.h"
extern "C" {
#include "jes68k_emu.h"
}
static jes68k_emu_t emu;
static bool emulate(const std::vector<uint8_t> &rom, int count, std::unordered_map<uint64_t, int> &seen, uint16_t (*pad)(int)) {
    jes68k_emu_init(&emu); if (!jes68k_emu_boot_genesis_rom(&emu, rom.data(), rom.size())) { printf("[FAIL] not a game\n"); return false; }
    std::vector<uint32_t> rgb(640 * 480);
    for (int i = 0; i < count; i++) {
        jes68k_genesis_set_pad(&emu.gen, 0, pad(i)); jes68k_emu_step_frame(&emu);
        for (int k = 0; k < 640 * 480; k++) { uint32_t c = emu.vt.fb_rgba[k]; rgb[k] = (c & 0xFF) << 16 | (c & 0xFF00) | (c >> 16 & 0xFF); }
        seen.emplace(genesis_picture(rgb.data()), i);
    }
    return true;
}
int main(int argc, char **argv) {
    if (argc < 5) { printf("[FAIL] reference <demo|file> <pictures> <cartridge out> <list out> [buttons]\n"); return 1; }
    const int count = atoi(argv[2]); std::vector<uint8_t> rom(8 << 20);
    if (!strcmp(argv[1], "demo")) { jes68k_emu_init(&emu); jes68k_emu_boot_genesis_demo(&emu); rom.assign(emu.gen.rom, emu.gen.rom + emu.gen.rom_size); }
    else { FILE *f = fopen(argv[1], "rb"); if (!f) { printf("[FAIL] %s is missing\n", argv[1]); return 1; } rom.resize(fread(rom.data(), 1, rom.size(), f)); fclose(f); }
    FILE *o = fopen(argv[3], "wb"); if (!o || fwrite(rom.data(), 1, rom.size(), o) != rom.size() || fclose(o)) { printf("[FAIL] cannot write %s\n", argv[3]); return 1; }
    if (!(o = fopen(argv[4], "w"))) { printf("[FAIL] cannot write %s\n", argv[4]); return 1; }
    if (argc > 5) {
        std::unordered_map<uint64_t, int> seen; if (!emulate(rom, count + 120, seen, genesis_buttons)) return 1;
        for (auto &s : seen) fprintf(o, "%d %016llx\n", s.second, (unsigned long long)s.first);
    } else for (int k = 0; k < 2; k++) {
        std::unordered_map<uint64_t, int> seen; if (!emulate(rom, count, seen, k ? +[](int) { return (uint16_t)JES68K_PAD_RIGHT; } : +[](int) { return (uint16_t)0; })) return 1;
        for (auto &s : seen) fprintf(o, "%d %016llx\n", k, (unsigned long long)s.first);
    }
    return fclose(o) ? 1 : 0;
}
