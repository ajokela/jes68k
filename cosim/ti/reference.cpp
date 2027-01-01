// What our emulator shows, on its own 68000: number and hash of each picture. The tests with the virtual 68030 compare with it.
//
//   reference <demo|file> <pictures> <list> [keys] [last picture.ppm]
//   keys: picture:column:row, with commas; each is held for six pictures
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "picture.h"
extern "C" {
#include "jes68k_emu.h"
#include "jes68k_ti68k.h"
}
struct Key { int at, col, row; };
static jes68k_emu_t emu;
static uint32_t p[640 * 480];
int main(int argc, char **argv) {
    if (argc < 4) { printf("[FAIL] reference <demo|file> <pictures> <list> [keys] [last picture.ppm]\n"); return 1; }
    std::vector<uint8_t> rom; std::vector<Key> keys;
    for (const char *s = argc > 4 ? argv[4] : ""; *s; ) { Key k; int n = 0; if (sscanf(s, "%d:%d:%d%n", &k.at, &k.col, &k.row, &n) != 3) { printf("[FAIL] keys: %s\n", s); return 1; } keys.push_back(k); s += n; if (*s == ',') s++; }
    if (strcmp(argv[1], "demo")) { FILE *f = fopen(argv[1], "rb"); if (!f) { printf("[FAIL] %s is missing\n", argv[1]); return 1; } rom.resize(8 << 20); rom.resize(fread(rom.data(), 1, rom.size(), f)); fclose(f); }
    jes68k_emu_init(&emu);
    if (!(rom.empty() ? jes68k_emu_boot_ti68k_builtin(&emu) : jes68k_emu_boot_ti68k_rom(&emu, rom.data(), rom.size(), argv[1]))) { printf("[FAIL] not a calculator's system\n"); return 1; }
    FILE *out = fopen(argv[3], "w"); if (!out) { printf("[FAIL] cannot write %s\n", argv[3]); return 1; }
    for (int i = 0; i < atoi(argv[2]) + 60; i++) {
        for (auto &k : keys) { if (i == k.at) jes68k_ti68k_set_key(&emu.ti, k.col, k.row, true); if (i == k.at + 6) jes68k_ti68k_set_key(&emu.ti, k.col, k.row, false); }
        jes68k_emu_step_frame(&emu);
        for (int k = 0; k < 640 * 480; k++) { const uint32_t c = emu.vt.fb_rgba[k]; p[k] = (c & 0xFF) << 16 | (c & 0xFF00) | (c >> 16 & 0xFF); }
        fprintf(out, "%d %016llx\n", i, (unsigned long long)ti_picture(p, emu.ti.is_builtin_os));
    }
    if (argc > 5) if (FILE *o = fopen(argv[5], "wb")) { fprintf(o, "P6\n640 480\n255\n"); for (uint32_t c : p) { fputc(c >> 16, o); fputc(c >> 8, o); fputc(c, o); } fclose(o); }
    return fclose(out) ? 1 : 0;
}
