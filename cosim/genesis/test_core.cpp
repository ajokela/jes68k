// The Genesis inside the FPGA (rtl/genesis/jes16_genesis_core.v) with a 68030
// on its pins: memory map, then whole games against our emulator.
//
//   test_core map
//   test_core <file.gen> <frames> [picture.ppm]
#include <algorithm>
#include <cstring>
#include <set>
#include <string>
#include <vector>
#include <unordered_map>
#include "Vjes16_genesis_core.h"
#include "verilated.h"
#include "../m68030_pins.h"
extern "C" {
#include "jes16_emu.h"
#include "m68k.h"
int  jes16_cpu_int_ack(int level);
void jes16_cpu_reset_instr(void);
}

struct Core : Vjes16_genesis_core { uint8_t cpu_d_oe = 0; };     // the core has no pin for the CPU's own drivers
static Core *d;
static std::vector<uint32_t> ram(1u << 22);                    // the lower 16 MB of the SDRAM
static uint32_t screen[640 * 480], shot[640 * 480];
static uint64_t now, frames;
static long ram_reads;
static int  px, py, half;
static bool new_frame;
static std::vector<int16_t> pcm;

static void put8(uint32_t a, uint8_t v) { int s = 24 - 8 * (a & 3); ram[a >> 2] = (ram[a >> 2] & ~(0xFFu << s)) | (uint32_t)v << s; }
static uint8_t get8(uint32_t a) { return ram[a >> 2] >> (24 - 8 * (a & 3)); }

// The three users of the SDRAM, in turn, about as slow as the real one
static void sdram() {
    static int who = -1, wait, next;
    d->cpu_ack = d->dma_ack = d->z80_ack = 0;
    if (who < 0) {
        for (int i = 0; i < 3 && who < 0; i++) { int k = (next + i) % 3; if (k == 0 ? d->cpu_req : k == 1 ? d->dma_req : d->z80_req) who = k; }
        wait = 7 + (rand() % 16 == 0 ? 5 : 0); if (who >= 0) next = who + 1;
    } else if (--wait == 0) {
        uint32_t a = who == 0 ? d->cpu_word_addr : who == 1 ? d->dma_word_addr : d->z80_word_addr;
        if (a >= ram.size()) { fprintf(stderr, "[FAIL] SDRAM word %X\n", a); exit(1); }
        if (who == 0 && d->cpu_we) { for (int b = 0; b < 4; b++) if (d->cpu_be >> b & 1) ram[a] = (ram[a] & ~(0xFFu << 8 * b)) | (d->cpu_wdata & 0xFFu << 8 * b); }
        else { d->sdram_rdata = ram[a]; ram_reads++; }
        (who == 0 ? d->cpu_ack : who == 1 ? d->dma_ack : d->z80_ack) = 1; who = -1;
    }
}
static void tick() {
    d->clk_sys = d->clk_bus = 0; d->eval();
    // the pixel under the counters belongs to the screen once it has settled
    if (half && px < 640 && py < 480) screen[py * 640 + px] = (uint32_t)d->vid_r << 16 | (uint32_t)d->vid_g << 8 | d->vid_b;
    d->clk_sys = d->clk_bus = 1; d->eval();
    if ((half ^= 1) == 0) {
        if (++px == 800) { px = 0; if (++py == 525) py = 0; if (py == 480) { memcpy(shot, screen, sizeof shot); frames++; new_frame = true; } }
        d->pix_x = px; d->pix_y = py;
    }
    sdram(); 
    d->pcm_req = ++now % 1024 == 0;                                        // as jes16_hdmi_audio.v asks for samples
    if (d->pcm_req) { pcm.push_back(d->pcm_left); pcm.push_back(d->pcm_right); }
    d->eval();
}
struct Tick { void operator()() { tick(); } };
static M68030Pins<Core, Tick> *cpu;

static void load(const std::vector<uint8_t> &rom, uint32_t ram_first, uint32_t ram_last, uint32_t flags) {
    for (auto &w : ram) w = (uint32_t)rand() * 2654435761u;    // a memory chip holds anything after power-on
    for (size_t i = 0; i < rom.size(); i++) put8(i, rom[i]);
    for (int i = 0; i < 0x10000; i++) put8(0x800000 + i, 0xFF);
    uint32_t p[8] = { 0x4A47454E, 1, (uint32_t)rom.size(), ram_first, ram_last, flags, 0, 0 };
    memcpy(&ram[0x810000 >> 2], p, sizeof p);
}
static void reset() { d->hold = 1; for (int i = 0; i < 50; i++) tick(); d->hold = 0; for (int i = 0; i < 50; i++) tick(); }

static int bad;
static void is(const char *what, uint32_t got, uint32_t want) { if (got != want) { bad++; printf("  %s: %X, should be %X\n", what, got, want); } }
static uint32_t rd(uint32_t a, int n) { return cpu->transfer(a, n, false); }
static void     wr(uint32_t a, int n, uint32_t v) { cpu->transfer(a, n, true, v); }

static void map() {
    std::vector<uint8_t> rom(0x300000); for (auto &b : rom) b = rand() >> 7;
    load(rom, 0x200001, 0x203FFF, 1); reset();
    auto romv = [&](uint32_t a, int n) { uint32_t v = 0; for (int i = 0; i < n; i++) v = v << 8 | rom[a + i]; return v; };
    for (int i = 0; i < 3000; i++) { int n = 1 << rand() % 3; uint32_t a = (rand() * 7u) % 0x1FFFFC; is("cartridge", rd(a, n), romv(a, n)); }
    is("above bit 23 nothing changes", rd(0xFF000100, 4), romv(0x100, 4));
    wr(0x1000, 4, 0x12345678); is("a cartridge cannot be written", rd(0x1000, 4), romv(0x1000, 4));

    // work RAM: every size at every address, also with a mirror
    std::vector<uint8_t> w(65536); for (int i = 0; i < 65536; i += 4) { uint32_t v = rand() * 65537u; wr(0xFF0000 + i, 4, v); for (int k = 0; k < 4; k++) w[i + k] = v >> (24 - 8 * k); }
    for (int i = 0; i < 6000; i++) {
        int n = 1 << rand() % 3; uint32_t a = rand() % 65532, base = 0xE00000 + (rand() % 32 << 16), v = 0;
        for (int k = 0; k < n; k++) v = v << 8 | w[a + k];
        is("work RAM", rd(base + a, n), v);
        v = rand() * 65537u; if (n < 4) v &= (1u << 8 * n) - 1; wr(base + a, n, v); for (int k = 0; k < n; k++) w[a + k] = v >> (8 * (n - 1 - k));
    }
    wr(0xFF1234, 1, 0x05); is("TAS reads", cpu->tas(0xFF1234), 0x05); is("TAS does not write on a Genesis", rd(0xFF1234, 1), 0x05);

    // console, joypads
    is("version", rd(0xA10001, 1), 0xA0); is("version as a word", rd(0xA10000, 2), 0xA0A0);
    d->pad1 = 1 << 0 | 1 << 6 | 1 << 5; d->pad2 = 1 << 7;                  // up, A, C; start
    wr(0xA10009, 1, 0x40); wr(0xA1000B, 1, 0x40); wr(0xA10003, 1, 0x40); wr(0xA10005, 1, 0x40);
    is("pad 1, TH=1", rd(0xA10003, 1) & 0x7F, 0x40 | (0x3F & ~0x21)); wr(0xA10003, 1, 0); is("pad 1, TH=0", rd(0xA10003, 1) & 0x7F, 0x33 & ~0x11);
    is("pad 2, TH=1", rd(0xA10005, 1) & 0x7F, 0x7F); wr(0xA10005, 1, 0); is("pad 2, TH=0", rd(0xA10005, 1) & 0x7F, 0x33 & ~0x20);
    for (int i = 0; i < 100000; i++) tick();
    d->pad1 = 1 << 10 | 1 << 11;                                            // X, Mode: the third pulse shows them
    wr(0xA10003, 1, 0x40); wr(0xA10003, 1, 0); wr(0xA10003, 1, 0x40); wr(0xA10003, 1, 0); wr(0xA10003, 1, 0x40); wr(0xA10003, 1, 0);
    is("six-button pad says so", rd(0xA10003, 1) & 0x0F, 0); wr(0xA10003, 1, 0x40); is("X and Mode", rd(0xA10003, 1) & 0x0F, 0x03);
    for (int i = 0; i < 100000; i++) tick();
    is("after a pause it starts again", rd(0xA10003, 1) & 0x0F, 0x0F);

    // Z80: bus request, its RAM, a program
    wr(0xA11200, 2, 0x0100); is("Z80 has its bus", rd(0xA11100, 2) & 0x100, 0x100);
    wr(0xA11100, 2, 0x0100); int n = 0; while ((rd(0xA11100, 1) & 1) && ++n < 100) {} is("Z80 lets go", rd(0xA11100, 1) & 1, 0);
    for (int i = 0; i < 200; i++) wr(0xA00000 + i, 1, i * 7 & 0xFF);
    for (int i = 0; i < 200; i++) is("Z80 RAM", rd(0xA00000 + i + (i & 1 ? 0x2000 : 0), 1), i * 7 & 0xFF);
    wr(0xA01000, 2, 0xABCD); is("a word write only stores its upper byte", rd(0xA01000, 1), 0xAB);
    // ld a,1 / nine times ld (6000),a with the bits of bank 0x005 / ld a,(8123) / ld (1f00),a / and one byte into work RAM
    std::vector<uint8_t> z = { 0xF3 };
    auto bank = [&](int b) { for (int i = 0; i < 9; i++) { z.insert(z.end(), { 0x3E, (uint8_t)(b >> i & 1), 0x32, 0x00, 0x60 }); } };
    bank(5); z.insert(z.end(), { 0x3A, 0x23, 0x81, 0x32, 0x00, 0x1F }); bank(0x1FE); z.insert(z.end(), { 0x3E, 0x5A, 0x32, 0x77, 0xC3, 0x3E, 0x99, 0x32, 0x01, 0x1F, 0x76 });
    for (size_t i = 0; i < z.size(); i++) wr(0xA00000 + i, 1, z[i]);
    wr(0xFF4377, 1, 0); wr(0xA11200, 2, 0); for (int i = 0; i < 500; i++) tick(); wr(0xA11200, 2, 0x100); wr(0xA11100, 2, 0);
    for (int i = 0; i < 60000; i++) tick();
    wr(0xA11100, 2, 0x0100); n = 0; while ((rd(0xA11100, 1) & 1) && ++n < 100) {}
    is("the Z80 program ran", rd(0xA01F01, 1), 0x99); is("the Z80 reads the cartridge", rd(0xA01F00, 1), rom[5 * 0x8000 + 0x123]); is("the Z80 writes work RAM", rd(0xFF4377, 1), 0x5A);

    // sound: from both processors to the output. Tones of 440 Hz, FM only on the left
    struct Heard { int size; double hz; };
    auto listen = [&](int side) {
        for (int i = 0; i < 300000; i++) tick();
        pcm.clear(); for (int i = 0; i < 1500000; i++) tick();
        int lo = 32767, hi = -32768, up = 0; for (size_t i = side; i < pcm.size(); i += 2) { lo = std::min<int>(lo, pcm[i]); hi = std::max<int>(hi, pcm[i]); }
        bool above = true; for (size_t i = side; i < pcm.size(); i += 2) { int v = pcm[i] - (lo + hi) / 2; if (v > (hi - lo) / 8) { up += !above; above = true; } else if (v < -(hi - lo) / 8) above = false; }
        if (getenv("VERBOSE")) printf("  heard on side %d: %d to %d, %.0f Hz, %zu samples\n", side, lo, hi, up / 0.03, pcm.size() / 2);
        return Heard{ hi - lo, up / 0.03 };
    };
    auto fm = [&](int r, int v) { while (rd(0xA04000, 1) & 0x80) {} wr(0xA04000, 1, r); while (rd(0xA04000, 1) & 0x80) {} wr(0xA04001, 1, v); };
    auto fm_tone = [&] {
        for (int o = 0; o < 16; o += 4) { fm(0x30 + o, 1); fm(0x40 + o, o ? 0x7F : 0); fm(0x50 + o, 0x1F); fm(0x60 + o, 0); fm(0x70 + o, 0); fm(0x80 + o, 0x0F); }
        fm(0xB0, 7); fm(0xB4, 0x80); fm(0xA4, 0x24); fm(0xA0, 0x3B); fm(0x28, 0xF0);
    };
    for (int v : { 0x9F, 0xBF, 0xDF, 0xFF }) wr(0xC00011, 1, v);
    is("silence", listen(0).size < 40, 1);
    wr(0xA11200, 2, 0); fm_tone(); is("no FM while its reset is held together with the Z80's", listen(0).size < 40, 1);
    wr(0xA11200, 2, 0x100); fm_tone(); Heard l = listen(0), r = listen(1);
    is("FM on the left", l.size > 2000 && l.hz > 400 && l.hz < 480, 1); is("no FM on the right", r.size < 40, 1);
    wr(0xC00011, 1, 0x8E); wr(0xC00011, 1, 0x0F); wr(0xC00011, 1, 0x90); r = listen(1); is("square wave", r.size > 500 && r.hz > 400 && r.hz < 480, 1);
    z = { 0xF3, 0x3E, 0x9F, 0x32, 0x11, 0x7F, 0x3E, 0x28, 0x32, 0x00, 0x40, 0xAF, 0x32, 0x01, 0x40, 0x76 };   // the Z80 ends both
    for (size_t i = 0; i < z.size(); i++) wr(0xA00000 + i, 1, z[i]);
    fm(0x28, 0xF0); is("both sound", listen(0).size > 2000 && listen(1).size > 500, 1);
    wr(0xA11200, 2, 0); for (int i = 0; i < 500; i++) tick(); wr(0xA11200, 2, 0x100); fm_tone(); wr(0xA11100, 2, 0);
    for (int i = 0; i < 6000000; i++) tick();                              // the output returns to its middle within 0.1 s
    is("the Z80 stops the FM tone", listen(0).size < 40, 1); is("the Z80 stops the square wave", listen(1).size < 40, 1);
    wr(0xA11100, 2, 0x0100); n = 0; while ((rd(0xA11100, 1) & 1) && ++n < 100) {}

    // battery RAM and cartridge banks
    is("cartridge at 0x200000", rd(0x200010, 4), romv(0x200010, 4));
    wr(0xA130F1, 1, 1); is("battery RAM is there", rd(0x200010, 2), 0xFFFF); wr(0x200011, 1, 0x42); is("battery RAM keeps it", rd(0x200011, 1), 0x42); is("in the SDRAM image", get8(0x800011), 0x42);
    wr(0xA130F1, 1, 3); wr(0x200011, 1, 0x43); is("write protected", rd(0x200011, 1), 0x42);
    wr(0xA130F1, 1, 0); is("cartridge again", rd(0x200010, 4), romv(0x200010, 4));
    wr(0xA130F3, 1, 5); is("bank 5 at 0x080000", rd(0x080044, 4), romv(0x280044, 4)); wr(0xA130F3, 1, 9); is("behind the cartridge's end", rd(0x080044, 4), 0);

    // picture chip: long words are two accesses, transfers from both memories
    auto vreg = [&](int r, int v) { wr(0xC00004, 2, 0x8000 | r << 8 | v); };
    vreg(1, 0x14); vreg(15, 2); wr(0xC00004, 4, 0x40000003); wr(0xC00000, 4, 0x11223344); wr(0xC00004, 4, 0x00000003); is("picture memory", rd(0xC00000, 4), 0x11223344);
    wr(0xA130F3, 1, 1);
    for (int k = 0; k < 2; k++) {
        uint32_t src = k ? 0xFF2000 : 0x081FF0; vreg(19, 0x40); vreg(20, 0); vreg(21, src >> 1 & 255); vreg(22, src >> 9 & 255); vreg(23, src >> 17 & 127);
        wr(0xC00004, 4, 0x40000082); wr(0xC00004, 4, 0x00000002);
        for (int i = 0; i < 0x80; i += 4) { uint32_t v = 0; for (int j = 0; j < 4; j++) v = v << 8 | (k ? w[0x2000 + i + j] : rom[src + i + j]); is(k ? "transfer from work RAM" : "transfer from the cartridge", rd(0xC00000, 4), v); }
    }
    // the interrupt at the end of the picture, once per picture
    vreg(1, 0x34); n = 0; while (d->ipl_n != 1 && ++n < 900000) tick(); is("interrupt 6", 7 - d->ipl_n, 6); is("answered by /AVEC", cpu->iack(6), 1); for (int i = 0; i < 20; i++) tick(); is("and gone", 7 - d->ipl_n, 0);
    while (d->ipl_n != 1) tick(); cpu->iack(6); for (int i = 0; i < 20; i++) tick();       // the first one may have been waiting
    n = 0; while (d->ipl_n != 1 && ++n < 900000) tick(); is("the next one a picture later", n > 825000 && n < 845000, 1);
    is("no bus errors", cpu->berrs, 0);

    // speed: a loop of single words must take as long as on the 7.67 MHz 68000 (4 clocks each)
    uint64_t t = now; for (int i = 0; i < 2000; i++) rd(0xFF0000 + 2 * i, 2); double ns = (now - t) * 20.0 / 2000; if (ns < 510 || ns > 535) { bad++; printf("  one word takes %.0f ns, should be 521\n", ns); }
    t = now; for (int i = 0; i < 2000; i++) rd(4 * i, 4); ns = (now - t) * 20.0 / 4000; if (ns < 510 || ns > 535) { bad++; printf("  one cartridge word takes %.0f ns, should be 521\n", ns); }

    // other cartridges
    load(rom, 0, 0, 4); reset(); is("Japanese console", rd(0xA10001, 1), 0x20); load(rom, 0, 0, 2); reset(); is("European console", rd(0xA10001, 1), 0xE0);
}

static jes16_emu_t emu;
static bool model_on_pins;
extern "C" {
uint8_t  pin_genesis_read8 (jes16_genesis_t *g, uint32_t a) { return model_on_pins ? cpu->transfer(a, 1, false) : jes16_genesis_read8(g, a); }
uint16_t pin_genesis_read16(jes16_genesis_t *g, uint32_t a) { return model_on_pins ? cpu->transfer(a, 2, false) : jes16_genesis_read16(g, a); }
uint32_t pin_genesis_read32(jes16_genesis_t *g, uint32_t a) { return model_on_pins ? cpu->transfer(a, 4, false) : jes16_genesis_read32(g, a); }
void pin_genesis_write8 (jes16_genesis_t *g, uint32_t a, uint8_t v)  { if (model_on_pins) cpu->transfer(a, 1, true, v); else jes16_genesis_write8(g, a, v); }
void pin_genesis_write16(jes16_genesis_t *g, uint32_t a, uint16_t v) { if (model_on_pins) cpu->transfer(a, 2, true, v); else jes16_genesis_write16(g, a, v); }
void pin_genesis_write32(jes16_genesis_t *g, uint32_t a, uint32_t v) { if (model_on_pins) cpu->transfer(a, 4, true, v); else jes16_genesis_write32(g, a, v); }
}
static int on_iack(int level) { if (!cpu->iack(level)) { fprintf(stderr, "[FAIL] interrupt %d is not answered\n", level); exit(1); } return M68K_INT_ACK_AUTOVECTOR; }

// The same buttons in both, by picture number
static uint16_t buttons(int f) { int t = f % 240; return (t >= 60 && t < 70) ? JES16_PAD_START : (t >= 120 && t < 160) ? JES16_PAD_RIGHT : (t >= 180 && t < 186) ? JES16_PAD_A : 0; }
static uint64_t hash(const uint32_t *p) { uint64_t h = 1469598103934665603ull; for (int i = 0; i < 640 * 480; i++) h = (h ^ (p[i] & 0xFFFFFF)) * 1099511628211ull; return h; }

static bool read_rom(const char *file, std::vector<uint8_t> &rom) {
    rom.resize(8 << 20);
    if (!strcmp(file, "demo")) { jes16_emu_init(&emu); jes16_emu_boot_genesis_demo(&emu); rom.assign(emu.gen.rom, emu.gen.rom + emu.gen.rom_size); return true; }
    FILE *f = fopen(file, "rb"); if (!f) { printf("[FAIL] %s is missing\n", file); return false; }
    rom.resize(fread(rom.data(), 1, rom.size(), f)); fclose(f); return true;
}
// Which pictures does our emulator show for this game?
static bool emulate(const std::vector<uint8_t> &rom, int count, std::unordered_map<uint64_t, int> &seen, uint16_t (*pad)(int)) {
    jes16_emu_init(&emu); if (!jes16_emu_boot_genesis_rom(&emu, rom.data(), rom.size())) { printf("[FAIL] not a game\n"); return false; }
    for (int i = 0; i < count; i++) {
        jes16_genesis_set_pad(&emu.gen, 0, pad(i)); jes16_emu_step_frame(&emu);
        std::vector<uint32_t> rgb(640 * 480); for (int k = 0; k < 640 * 480; k++) { uint32_t c = emu.vt.fb_rgba[k]; rgb[k] = (c & 0xFF) << 16 | (c & 0xFF00) | (c >> 16 & 0xFF); }
        seen.emplace(hash(rgb.data()), i);
    }
    return true;
}
// For the full-board simulation, which has no room for the emulator: the cartridge as a file and a list of its pictures,
// first with no button pressed, then with RIGHT held down
static int reference(const char *file, int count, const char *rom_out, const char *list_out) {
    std::vector<uint8_t> rom; if (!read_rom(file, rom)) return 1;
    FILE *o = fopen(rom_out, "wb"); if (!o) return 1;
    fwrite(rom.data(), 1, rom.size(), o); fclose(o); o = fopen(list_out, "w"); if (!o) return 1;
    for (int k = 0; k < 2; k++) {
        std::unordered_map<uint64_t, int> seen; if (!emulate(rom, count, seen, k ? +[](int) { return (uint16_t)JES16_PAD_RIGHT; } : +[](int) { return (uint16_t)0; })) return 1;
        for (auto &s : seen) fprintf(o, "%d %016llx\n", k, (unsigned long long)s.first);
    }
    fclose(o); return 0;
}

static int play(const char *file, int count, const char *picture) {
    std::vector<uint8_t> rom; std::unordered_map<uint64_t, int> seen; std::set<int> shown;
    if (!read_rom(file, rom) || !emulate(rom, count + 120, seen, buttons)) return 1;
    load(rom, 0, 0, 0); reset(); model_on_pins = true;
    m68k_init(); m68k_set_cpu_type(M68K_CPU_TYPE_68030); m68k_set_int_ack_callback(on_iack); m68k_pulse_reset();
    uint64_t start = frames; int same = 0, last = -1, longest = 0, run = 0; uint64_t cpu_clocks = 0;
    while (frames - start < (uint64_t)count) {
        d->pad1 = buttons(frames - start);
        uint64_t t0 = now; m68k_set_irq(7 - d->ipl_n); int c = m68k_execute(1); cpu_clocks += c;
        while (now - t0 < 2ull * c) tick();                                // what the 68030 does inside at 25 MHz
        if (new_frame) {
            new_frame = false; auto it = seen.find(hash(shot));
            if (it != seen.end()) { same++; last = it->second; run = 0; shown.insert(last); } else if (++run > longest) longest = run;
            if (getenv("VERBOSE") && (frames - start) % 60 == 0) fprintf(stderr, "picture %d: PC=%06X, %d the same as in the emulator, last one %d\n", (int)(frames - start), m68k_get_reg(NULL, M68K_REG_PC), same, last);
        }
        if (cpu->berrs) { printf("[FAIL] bus error, PC=%06X\n", m68k_get_reg(NULL, M68K_REG_PC)); return 1; }
    }
    if (picture) { FILE *o = fopen(picture, "wb"); fprintf(o, "P6\n640 480\n255\n"); for (uint32_t c : shot) { fputc(c >> 16, o); fputc(c >> 8, o); fputc(c, o); } fclose(o); }
    if (const char *wav = getenv("WAV")) { FILE *o = fopen(wav, "wb"); uint32_t n = pcm.size() * 2, h[11] = { 0x46464952, 36 + n, 0x45564157, 0x20746D66, 16, 0x00020001, 48828, 48828 * 4, 0x00100004, 0x61746164, n }; fwrite(h, 1, 44, o); fwrite(pcm.data(), 2, pcm.size(), o); fclose(o); }
    printf("  %d of %d pictures are exactly one of the emulator's (%d different ones; it shows %d), longest gap %d, last match its picture %d; %.0f bus cycles a picture\n", same, count, (int)shown.size(), (int)seen.size(), longest, last, (double)cpu->cycles / count);
    size_t due = 0; for (auto &s : seen) due += s.second < count;       // different pictures in the same time in the emulator
    if (same * 2 < count || shown.size() * 3 < due) { printf("[FAIL] too few pictures match\n"); return 1; }
    printf("[PASS] %s runs on the 68030 with the FPGA's Genesis chips\n", file); return 0;
}

int main(int argc, char **argv) {
    if (argc > 5 && !strcmp(argv[1], "reference")) return reference(argv[2], atoi(argv[3]), argv[4], argv[5]);
    d = new Core; srand(7);
    d->rst_n = 0; d->rst_bus_n = 0; d->hold = 1; d->cpu_as_n = 1; d->cpu_ds_n = 1; d->cpu_rmc_n = 1; d->cpu_rw = 1;
    for (int i = 0; i < 8; i++) tick(); d->rst_n = 1; d->rst_bus_n = 1;
    cpu = new M68030Pins<Core, Tick>(*d, Tick());
    if (argc > 2) return play(argv[1], atoi(argv[2]), argc > 3 ? argv[3] : nullptr);
    map(); if (bad) { printf("[FAIL] memory map: %d faults\n", bad); return 1; }
    printf("[PASS] memory map, joypads, Z80, sound, transfers, interrupts and speed of the Genesis for the 68030\n"); return 0;
}
