/*
 * TI-89 / TI-89 Titanium / TI-92 Plus / Voyage 200: does the model behave like the real calculators?
 * No calculator software is needed or included: every test writes its own small image.
 * Facts: J. Eilert, "TI89 hardware programming" (2001); Sharp LH28F320BF command set; and, for the Titanium's memory
 * map and the key wiring, the behaviour described in the TiEmu project (facts only, no code).
 */
#include "jes68k_emu.h"
#include "m68k.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failed, g_checks;
#define CHECK(c, ...) do { g_checks++; if (!(c)) { g_failed++; printf("    FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static void done(const char *what, int before) { printf("  [%s] %s\n", g_failed == before ? "PASS" : "FAIL", what); }

static uint8_t      img[4u << 20];
static jes68k_emu_t  emu;
static jes68k_ti68k_t *const ti = &emu.ti;

static void be16(uint32_t o, uint32_t v) { img[o] = (uint8_t)(v >> 8); img[o + 1u] = (uint8_t)v; }
static void be32(uint32_t o, uint32_t v) { be16(o, v >> 16); be16(o + 2u, v & 0xFFFFu); }

/* A ROM dump: start vectors at 0, a pointer at 0x104 to the block that names the machine. */
static void make_dump(uint32_t base, uint32_t id, uint32_t gate_array) {
    memset(img, 0xFF, sizeof(img));
    be32(0x000u, 0x00004C00u); be32(0x004u, base + 0x12200u); be32(0x104u, base + 0x108u);
    be16(0x108u, 24u); be32(0x10Au, id); be32(0x10Eu, 1u); be32(0x112u, 1u); be32(0x116u, 1u); be32(0x11Au, 1u); be32(0x11Eu, gate_array);
    be16(0x12200u, 0x60FEu); /* bra to itself */
}
static bool load(uint32_t base, uint32_t id, uint32_t gate, size_t len) {
    make_dump(base, id, gate);
    return jes68k_ti68k_load_rom(ti, img, len, "calculator.rom");
}
static bool load_titanium(void) { return load(0x800000u, 9u, 3u, 4u << 20); }
static bool load_89(void)       { return load(0x200000u, 3u, 2u, 2u << 20); }
static void ticks(uint32_t n) { while (n--) jes68k_ti68k_tick(ti); }

static void test_which_machine(void) {
    int b = g_failed;
    CHECK(load_titanium() && ti->model == JES68K_TI_MODEL_89T && ti->rom_base == 0x800000u, "Titanium: model %d at %06X", (int)ti->model, ti->rom_base);
    CHECK(load_89() && ti->model == JES68K_TI_MODEL_89 && ti->rom_base == 0x200000u, "TI-89: model %d at %06X", (int)ti->model, ti->rom_base);
    CHECK(load(0x400000u, 1u, 2u, 2u << 20) && ti->model == JES68K_TI_MODEL_92P && ti->rom_base == 0x400000u, "TI-92 Plus: model %d at %06X", (int)ti->model, ti->rom_base);
    CHECK(load(0x200000u, 8u, 2u, 4u << 20) && ti->model == JES68K_TI_MODEL_V200 && ti->rom_base == 0x200000u, "Voyage 200: model %d at %06X", (int)ti->model, ti->rom_base);
    /* The machine built here has the second hardware generation's display and timers. The block must say so. */
    CHECK(load(0x200000u, 3u, 1u, 2u << 20) && jes68k_ti68k_read32(ti, 0x20011Eu) == 2u, "first-generation dump still says generation %u", jes68k_ti68k_read32(ti, 0x20011Eu));
    CHECK(!jes68k_ti68k_load_rom(ti, img, 100u, "x.rom"), "accepted a 100 byte file");
    memset(img, 0xFF, sizeof(img));
    CHECK(!jes68k_ti68k_load_rom(ti, img, 2u << 20, "ti89.rom"), "accepted an empty image because of its name");
    done("The image itself says which calculator it is", b);
}

static void put_section(uint8_t *p, uint8_t device, uint8_t type, uint32_t size) {
    memset(p, 0, 78u); memcpy(p, "**TIFL**", 8u); p[48] = device; p[49] = type;
    p[74] = (uint8_t)size; p[75] = (uint8_t)(size >> 8); p[76] = (uint8_t)(size >> 16); p[77] = (uint8_t)(size >> 24);
}
static void test_upgrade_file(void) {
    int b = g_failed;
    /* TI's own upgrade files (.89u and so on) can hold several parts; type 0x23 is the operating system. */
    static uint8_t f[78 + 100 + 78 + 0x3000];
    const struct { uint8_t device; uint32_t pc, base; jes68k_ti_model_t model; } k[] = {
        { 0x98u, 0x812188u, 0x800000u, JES68K_TI_MODEL_89T }, { 0x98u, 0x212188u, 0x200000u, JES68K_TI_MODEL_89 },
        { 0x88u, 0x412188u, 0x400000u, JES68K_TI_MODEL_92P }, { 0x88u, 0x212188u, 0x200000u, JES68K_TI_MODEL_V200 } };
    for (unsigned i = 0; i < 4u; i++) {
        memset(f, 0, sizeof(f)); put_section(f, k[i].device, 0x25u, 100u); put_section(f + 178, k[i].device, 0x23u, 0x3000u);
        uint8_t *os = f + 256; os[0] = 0x80; os[1] = 0x0F;
        memset(os + 0x84, 0xCC, 4u);
        os[0x8A] = 0x4C; os[0x8D] = (uint8_t)(k[i].pc >> 16); os[0x8E] = (uint8_t)(k[i].pc >> 8); os[0x8F] = (uint8_t)k[i].pc;
        CHECK(jes68k_ti68k_load_rom(ti, f, sizeof(f), "whatever.bin"), "file %u refused", i);
        CHECK(ti->model == k[i].model && ti->rom_base == k[i].base, "file %u: model %d at %06X", i, (int)ti->model, ti->rom_base);
        CHECK(jes68k_ti68k_read32(ti, 0u) == 0x4C00u && jes68k_ti68k_read32(ti, 4u) == k[i].pc, "file %u starts at %08X", i, jes68k_ti68k_read32(ti, 4u));
        CHECK(jes68k_ti68k_read16(ti, k[i].base + 0x12000u) == 0x800Fu, "file %u: system not at +$12000", i);
        uint32_t p = jes68k_ti68k_read32(ti, k[i].base + 0x104u);
        CHECK(p >= k[i].base && p < k[i].base + 0x10000u && jes68k_ti68k_read16(ti, p) >= 24u, "file %u: no block that names the machine", i);
    }
    CHECK(!jes68k_ti68k_load_rom(ti, f, 300u, "cut.89u"), "accepted a file that is cut off");
    done("Upgrade files are placed where the calculator keeps them", b);
}

static void test_memory_map(void) {
    int b = g_failed;
    /* The Titanium: 256 KB of RAM, seen again only at $200000 and $400000. Its software measures memory at start and
     * clears what it finds: RAM repeated anywhere else makes it wipe its own vectors. */
    load_titanium(); jes68k_ti68k_write16(ti, 0x3FFFEu, 0xBEEFu); jes68k_ti68k_write16(ti, 0x1234u, 0x5678u);
    CHECK(jes68k_ti68k_read16(ti, 0x3FFFEu) == 0xBEEFu, "RAM does not keep what is written");
    CHECK(jes68k_ti68k_read16(ti, 0x201234u) == 0x5678u && jes68k_ti68k_read16(ti, 0x401234u) == 0x5678u, "no second view of RAM");
    for (uint32_t a = 0x41234u; a < 0x600000u; a += 0x40000u) {
        if ((a & 0x1C0000u) == 0u) continue;
        jes68k_ti68k_write16(ti, a & 0xFFFFFFFEu, 0xDEADu);
        CHECK(jes68k_ti68k_read16(ti, a & 0xFFFFFFFEu) == 0x1414u, "$%06X reads %04X", a, jes68k_ti68k_read16(ti, a));
    }
    CHECK(jes68k_ti68k_read16(ti, 0x1234u) == 0x5678u, "a write to an empty address reached RAM");
    CHECK(jes68k_ti68k_read16(ti, 0xC00000u) == 0x1414u && jes68k_ti68k_read16(ti, 0xFFFFFEu) == 0x1414u, "above the flash memory");
    CHECK(jes68k_ti68k_read16(ti, 0x812200u) == 0x60FEu, "flash memory not at $800000");
    /* The older ones repeat RAM up to $1FFFFF. */
    load_89(); jes68k_ti68k_write16(ti, 0x1234u, 0x5678u);
    CHECK(jes68k_ti68k_read16(ti, 0x41234u) == 0x5678u && jes68k_ti68k_read16(ti, 0x1C1234u) == 0x5678u, "TI-89: RAM is not repeated");
    CHECK(jes68k_ti68k_read16(ti, 0x212200u) == 0x60FEu && jes68k_ti68k_read16(ti, 0x412200u) == 0x1414u, "TI-89: flash memory in the wrong place");
    done("Memory map", b);
}

static void test_vector_protection(void) {
    int b = g_failed;
    load_titanium(); jes68k_ti68k_write32(ti, 0x11Cu, 0x11223344u);
    CHECK(jes68k_ti68k_read32(ti, 0x11Cu) == 0x11223344u, "vectors must be writable while protection is off");
    jes68k_ti68k_write8(ti, 0x600001u, 4u);
    CHECK(jes68k_ti68k_active_ipl(ti) == 0, "level %d before anything happened", jes68k_ti68k_active_ipl(ti));
    jes68k_ti68k_write16(ti, 0x11Cu, 0xFFFFu);
    CHECK(jes68k_ti68k_read32(ti, 0x11Cu) == 0x11223344u, "a protected vector was changed");
    CHECK(jes68k_ti68k_active_ipl(ti) == 7, "level %d instead of 7", jes68k_ti68k_active_ipl(ti));
    jes68k_ti68k_int_ack(ti, 7);
    jes68k_ti68k_write16(ti, 0x120u, 0xAAAAu);
    CHECK(jes68k_ti68k_read16(ti, 0x120u) == 0xAAAAu && jes68k_ti68k_active_ipl(ti) == 0, "protection reaches too far");
    done("Write protection of the vectors", b);
}

#define CMD(v) jes68k_ti68k_write16(ti, 0x810000u, (v))
static void test_flash(void) {
    int b = g_failed;
    load_titanium();
    jes68k_ti68k_write16(ti, 0x900000u, 0x1234u);
    CHECK(jes68k_ti68k_read16(ti, 0x900000u) == 0xFFFFu, "a plain write changed flash memory");
    CMD(0x5050u); CMD(0x1010u); jes68k_ti68k_write16(ti, 0x900000u, 0x5050u); /* the data looks like a command */
    CHECK(jes68k_ti68k_read16(ti, 0xA00000u) & 0x80u, "no ready status after programming (read anywhere in the chip)");
    CMD(0x5050u); CMD(0xFFFFu);
    CHECK(jes68k_ti68k_read16(ti, 0x900000u) == 0x5050u, "programmed %04X", jes68k_ti68k_read16(ti, 0x900000u));
    CMD(0x1010u); jes68k_ti68k_write16(ti, 0x900000u, 0xF0F0u); CMD(0xFFFFu);
    CHECK(jes68k_ti68k_read16(ti, 0x900000u) == 0x5050u, "programming set bits: %04X", jes68k_ti68k_read16(ti, 0x900000u));
    CMD(0x1010u); jes68k_ti68k_write16(ti, 0x8FFFFEu, 0u); CMD(0x1010u); jes68k_ti68k_write16(ti, 0x910000u, 0u);
    CMD(0x2020u); jes68k_ti68k_write16(ti, 0x90ABCDu & ~1u, 0xD0D0u);
    CHECK(jes68k_ti68k_read16(ti, 0x810000u) & 0x80u, "no ready status after erasing");
    CMD(0x5050u); CMD(0xFFFFu);
    CHECK(jes68k_ti68k_read16(ti, 0x900000u) == 0xFFFFu && jes68k_ti68k_read16(ti, 0x90FFFEu) == 0xFFFFu, "block not erased");
    CHECK(jes68k_ti68k_read16(ti, 0x8FFFFEu) == 0u && jes68k_ti68k_read16(ti, 0x910000u) == 0u, "erasing reached the next block");
    CMD(0x2020u); CMD(0xFFFFu); CMD(0xFFFFu);
    CHECK(jes68k_ti68k_read16(ti, 0x910000u) == 0u, "erased without a confirmation");
    CMD(0x9090u);
    CHECK(jes68k_ti68k_read16(ti, 0x800000u) == 0x00B0u && jes68k_ti68k_read16(ti, 0x800002u) == 0x00B5u, "maker and type %04X %04X", jes68k_ti68k_read16(ti, 0x800000u), jes68k_ti68k_read16(ti, 0x800002u));
    CMD(0xFFFFu);
    CHECK(jes68k_ti68k_read32(ti, 0x800000u) == 0x4C00u, "does not go back to reading");
    CHECK(ti->flash_changed == ((1ull << 0x10) | (1ull << 0x0F) | (1ull << 0x11)), "changed blocks %016llX", (unsigned long long)ti->flash_changed);
    /* The boot block can never be written; the rest only while the protection is off. */
    CMD(0x1010u); jes68k_ti68k_write16(ti, 0x800200u, 0u); CMD(0xFFFFu);
    CMD(0x2020u); jes68k_ti68k_write16(ti, 0x800200u, 0xD0D0u); CMD(0xFFFFu);
    CHECK(jes68k_ti68k_read16(ti, 0x800200u) == 0xFFFFu && jes68k_ti68k_read32(ti, 0x800000u) == 0x4C00u, "the boot block was changed");
    (void)jes68k_ti68k_read16(ti, 0x1C0000u);
    CMD(0x1010u); jes68k_ti68k_write16(ti, 0x900000u, 0u);
    CHECK(jes68k_ti68k_read16(ti, 0x900000u) == 0xFFFFu, "written while protected");
    jes68k_ti68k_write16(ti, 0x1C0000u, 0u);
    CMD(0x1010u); jes68k_ti68k_write16(ti, 0x900000u, 0u); CMD(0xFFFFu);
    CHECK(jes68k_ti68k_read16(ti, 0x900000u) == 0u, "protection cannot be switched off");
    done("Flash memory: program, erase, status, type, protection", b);
}

static int count_level(int level, uint32_t n) { /* interrupts of one level in n ticks */
    int c = 0;
    while (n--) { jes68k_ti68k_tick(ti); while (jes68k_ti68k_active_ipl(ti)) { int l = jes68k_ti68k_active_ipl(ti); if (l == level) c++; jes68k_ti68k_int_ack(ti, l); } }
    return c;
}
static void test_timers(void) {
    int b = g_failed;
    /* One tick is 32 periods of the 524288 Hz oscillator: 16384 ticks are one second. */
    CHECK(JES68K_TI_TICK_HZ == 16384u, "tick rate %u", (unsigned)JES68K_TI_TICK_HZ);
    load_titanium(); jes68k_ti68k_write8(ti, 0x600015u, 0x1Bu); jes68k_ti68k_write8(ti, 0x600017u, 0xCCu);
    CHECK(count_level(1, 16384u) == 256, "level 1 is not 256 times a second");
    CHECK(count_level(3, 16384u) == 0, "level 3 comes although it is off");
    int n = count_level(5, 16384u); CHECK(n >= 19 && n <= 20, "level 5: %d times a second instead of 1024/53", n);
    jes68k_ti68k_write8(ti, 0x600015u, 0x1Fu); CHECK(count_level(3, 5u * 16384u) == 5, "level 3 is not once a second");
    jes68k_ti68k_write8(ti, 0x600015u, 0x9Fu); CHECK(count_level(1, 16384u) + count_level(3, 32768u) + count_level(5, 16384u) == 0, "interrupts although all are off");
    jes68k_ti68k_write8(ti, 0x600015u, 0x19u); CHECK(count_level(1, 16384u) + count_level(5, 16384u) == 0, "interrupts although the oscillator is off");
    /* The counter: value, value + 1, ..., $FF, $00 (interrupt), value again. */
    jes68k_ti68k_write8(ti, 0x600015u, 0x0Au); jes68k_ti68k_write8(ti, 0x600017u, 0xFEu);
    const uint8_t want[] = { 0xFFu, 0x00u, 0xFEu, 0xFFu, 0x00u, 0xFEu };
    for (unsigned i = 0; i < 6u; i++) {
        ticks(1u); CHECK(jes68k_ti68k_read8(ti, 0x600017u) == want[i], "step %u: %02X instead of %02X", i, jes68k_ti68k_read8(ti, 0x600017u), want[i]);
        CHECK((jes68k_ti68k_active_ipl(ti) == 5) == (want[i] == 0u), "step %u: level %d", i, jes68k_ti68k_active_ipl(ti)); if (jes68k_ti68k_active_ipl(ti)) jes68k_ti68k_int_ack(ti, 5);
    }
    jes68k_ti68k_write8(ti, 0x600015u, 0x02u); ticks(100u); CHECK(jes68k_ti68k_read8(ti, 0x600017u) == 0xFEu, "counts although it is stopped");
    const uint32_t per[4] = { 1u, 16u, 128u, 8192u };
    for (uint32_t r = 0; r < 4u; r++) {
        jes68k_ti68k_write8(ti, 0x600015u, (uint8_t)(0x0Au | r << 4)); jes68k_ti68k_write8(ti, 0x600017u, 0x10u); ticks(per[r] * 5u);
        int d = jes68k_ti68k_read8(ti, 0x600017u) - 0x10; CHECK(d == 5, "rate %u: %d steps instead of 5", r, d);
    }
    done("Timers and their interrupts", b);
}

static void test_keys(void) {
    int b = g_failed;
    load_titanium();
    jes68k_ti68k_write16(ti, 0x600018u, 0x0380u); /* every column can wake the calculator */
    jes68k_ti68k_set_key(ti, 1, 0, true); /* ENTER of the TI-89 */
    CHECK(jes68k_ti68k_active_ipl(ti) == 2, "level %d for a key", jes68k_ti68k_active_ipl(ti));
    jes68k_ti68k_write8(ti, 0x60001Au, 0u); CHECK(jes68k_ti68k_active_ipl(ti) == 2, "$60001A belongs to the ON key");
    jes68k_ti68k_write8(ti, 0x60001Bu, 0u); CHECK(jes68k_ti68k_active_ipl(ti) == 0, "$60001B does not acknowledge the key");
    CHECK(jes68k_ti68k_read8(ti, 0x60001Bu) == 0xFEu, "row %02X", jes68k_ti68k_read8(ti, 0x60001Bu));
    jes68k_ti68k_write16(ti, 0x600018u, 0x03FDu); CHECK(jes68k_ti68k_read8(ti, 0x60001Bu) == 0xFEu, "column 1 alone");
    jes68k_ti68k_write16(ti, 0x600018u, 0x0382u); CHECK(jes68k_ti68k_read8(ti, 0x60001Bu) == 0xFFu, "a masked column can be read");
    jes68k_ti68k_set_key(ti, 1, 0, false); jes68k_ti68k_set_key(ti, 1, 0, true);
    CHECK(jes68k_ti68k_active_ipl(ti) == 0, "a masked column interrupts");
    jes68k_ti68k_clear_keys(ti);
    CHECK(jes68k_ti68k_read8(ti, 0x60001Au) & 2u, "ON reads as pressed");
    jes68k_ti68k_set_on_key(ti, true);
    CHECK(!(jes68k_ti68k_read8(ti, 0x60001Au) & 2u) && jes68k_ti68k_active_ipl(ti) == 6, "ON: level %d", jes68k_ti68k_active_ipl(ti));
    jes68k_ti68k_write8(ti, 0x60001Au, 0u); CHECK(jes68k_ti68k_active_ipl(ti) == 0, "$60001A does not acknowledge ON");
    done("Keys and the ON key", b);
}

static void test_sleep(void) {
    int b = g_failed;
    load_titanium(); jes68k_ti68k_write8(ti, 0x600015u, 0x1Bu); jes68k_ti68k_write8(ti, 0x600017u, 0xCCu);
    CHECK(!jes68k_ti68k_cpu_sleeps(ti), "sleeps from the start");
    jes68k_ti68k_write8(ti, 0x600005u, 0x1Eu); /* everything but level 1 may wake it */
    CHECK(jes68k_ti68k_cpu_sleeps(ti), "does not stop the processor");
    ticks(64u); CHECK(jes68k_ti68k_cpu_sleeps(ti), "level 1 woke it");
    jes68k_ti68k_set_key(ti, 1, 0, true); CHECK(!jes68k_ti68k_cpu_sleeps(ti), "a key does not wake it");
    jes68k_ti68k_write8(ti, 0x60001Bu, 0u); jes68k_ti68k_int_ack(ti, 1); jes68k_ti68k_int_ack(ti, 5);
    jes68k_ti68k_write8(ti, 0x600005u, 0x00u); jes68k_ti68k_set_key(ti, 2, 0, true); ticks(16384u);
    CHECK(jes68k_ti68k_cpu_sleeps(ti), "switched off, but something else than ON woke it");
    jes68k_ti68k_set_on_key(ti, true); CHECK(!jes68k_ti68k_cpu_sleeps(ti), "ON does not wake it");
    done("The processor sleeps until a chosen interrupt", b);
}

static uint32_t pixel(int x, int y) { /* TI-89: 160x100 dots, three times as large, centred */
    static uint32_t fb[640 * 480];
    jes68k_ti68k_render_fb(ti, fb);
    int w, h, s, ox, oy; jes68k_ti68k_lcd_place(ti, &w, &h, &s, &ox, &oy);
    CHECK(w == 160 && h == 100, "picture is %dx%d", w, h);
    return fb[(oy + y * s + 1) * 640 + ox + x * s + 1];
}
static void test_picture(void) {
    int b = g_failed;
    load_titanium(); jes68k_ti68k_write8(ti, 0x70001Du, 2u); jes68k_ti68k_write8(ti, 0x600015u, 0x1Bu);
    uint8_t fs = jes68k_ti68k_read8(ti, 0x70001Du) & 0x80u; uint32_t n = 0;
    for (uint32_t i = 0; i < 16384u; i++) { jes68k_ti68k_tick(ti); uint8_t f = jes68k_ti68k_read8(ti, 0x70001Du) & 0x80u; if (f != fs) n++; fs = f; }
    CHECK(n >= 80u && n <= 95u, "%u pictures a second instead of about 85 to 90", n);
    const uint32_t light = pixel(0, 0);
    jes68k_ti68k_write8(ti, 0x4C00u, 0x80u); jes68k_ti68k_write8(ti, 0x4C00u + 30u * 99u + 19u, 0x01u); ticks(192u * 4u);
    const uint32_t dark = pixel(0, 0);
    CHECK(dark != light && pixel(1, 0) == light && pixel(159, 99) == dark && pixel(158, 99) == light, "dots are not where they belong");
    jes68k_ti68k_write16(ti, 0x600010u, 0x0B80u); ticks(192u * 4u);
    CHECK(pixel(0, 0) == dark, "$600010 moves the picture, it must not on this generation");
    /* The display keeps its own copy of what is written to its window. */
    jes68k_ti68k_write8(ti, 0x700017u, 1u); ticks(192u * 4u); CHECK(pixel(0, 0) == dark, "choosing another window changes the picture at once");
    jes68k_ti68k_write8(ti, 0x4C00u, 0x00u); ticks(192u * 4u); CHECK(pixel(0, 0) == dark, "still follows the old window");
    jes68k_ti68k_write8(ti, 0x5C00u, 0x40u); ticks(192u * 4u); CHECK(pixel(0, 0) == light && pixel(1, 0) == dark, "does not follow the new window");
    /* Gray: a dot shown in one picture of three is lighter than one shown in two. */
    uint32_t one = 0, two = 0;
    for (uint32_t i = 0; i < 30u; i++) { jes68k_ti68k_write8(ti, 0x5C00u, i % 3u == 0u ? 0xC0u : 0x40u); ticks(192u); }
    one = pixel(0, 0); two = pixel(1, 0); CHECK(one != light && one != dark && two == dark, "one of three pictures is not gray");
    for (uint32_t i = 0; i < 30u; i++) { jes68k_ti68k_write8(ti, 0x5C00u, i % 3u == 0u ? 0x00u : 0x80u); ticks(192u); }
    two = pixel(0, 0); CHECK(two != light && two != dark && two != one, "two of three pictures look like one of three");
    jes68k_ti68k_write8(ti, 0x5C00u, 0x80u); jes68k_ti68k_write8(ti, 0x70001Du, 0u); ticks(192u * 4u);
    CHECK(pixel(0, 0) == light, "picture although the display is off");
    done("Picture: place, window, gray levels, on and off", b);
}

static void test_other_ports(void) {
    int b = g_failed;
    load_titanium();
    CHECK(jes68k_ti68k_read8(ti, 0x600000u) & 4u, "battery reads as empty");
    CHECK((jes68k_ti68k_read8(ti, 0x60000Du) & 0xFDu) == 0x40u, "link port: %02X instead of idle", jes68k_ti68k_read8(ti, 0x60000Du));
    jes68k_ti68k_write8(ti, 0x60000Eu, 1u); CHECK((jes68k_ti68k_read8(ti, 0x60000Eu) & 0x0Cu) == 4u, "the red line does not read back");
    jes68k_ti68k_write8(ti, 0x60000Eu, 2u); CHECK((jes68k_ti68k_read8(ti, 0x60000Eu) & 0x0Cu) == 8u, "the white line does not read back");
    /* The Titanium's clock: seconds since 1997, loaded when bit 1 of $71005F falls and rises again. */
    jes68k_ti68k_write32(ti, 0x710040u, 1000u); jes68k_ti68k_write8(ti, 0x710044u, 0u); jes68k_ti68k_write8(ti, 0x71005Fu, 1u); jes68k_ti68k_write8(ti, 0x71005Fu, 3u);
    ticks(3u * 16384u); uint32_t s = jes68k_ti68k_read32(ti, 0x710046u); CHECK(s >= 1002u && s <= 1003u, "clock says %u instead of 1003", s);
    load_89(); CHECK(jes68k_ti68k_read16(ti, 0x710040u) == 0x1414u, "the older TI-89 has no such clock");
    done("Battery, link port, clock", b);
}

/* Small programs on the whole machine, on a 68000 and on the 68030 with our monitor (boot/ti68k_monitor). */
static bool on_68030;
static bool boot(const char *name) {
    return jes68k_emu_boot_ti68k_rom(&emu, img, sizeof(img), name) && (!on_68030 || jes68k_emu_ti68k_use_68030(&emu));
}
static void prog(const uint16_t *w, unsigned n) { make_dump(0x800000u, 9u, 3u); for (unsigned i = 0; i < n; i++) be16(0x12200u + 2u * i, w[i]); }
static void frames(int n) { while (n--) jes68k_emu_step_frame(&emu); }
static void test_on_the_processor(void) {
    int b = g_failed;
    static const uint16_t count[] = { /* counts level 1 and level 5 interrupts at $6000 and $6002 */
        0x46FC, 0x2700,                          /* move #$2700,sr */
        0x21FC, 0x0081, 0x2240, 0x0064,          /* vector of level 1 */
        0x21FC, 0x0081, 0x2246, 0x0074,          /* vector of level 5 */
        0x42B8, 0x6000,                          /* clr.l $6000 */
        0x33FC, 0x001B, 0x0060, 0x0014,          /* $600015 = $1B */
        0x33FC, 0x00CC, 0x0060, 0x0016,          /* $600017 = $CC */
        0x46FC, 0x2000, 0x60FE,                  /* let them come, wait */
        0x4E71, 0x4E71, 0x4E71, 0x4E71, 0x4E71, 0x4E71, 0x4E71, 0x4E71, 0x4E71,
        0x5278, 0x6000, 0x4E73,                  /* $812240 */
        0x5278, 0x6002, 0x4E73 };
    prog(count, sizeof(count) / 2u);
    CHECK(boot("count.rom"), "does not start"); frames(120);
    int one = jes68k_ti68k_read16(ti, 0x6000u), five = jes68k_ti68k_read16(ti, 0x6002u);
    CHECK(one >= 505 && one <= 515, "level 1 ran %d times in two seconds instead of 512", one);
    CHECK(five >= 37 && five <= 40, "level 5 ran %d times in two seconds instead of 38", five);

    static const uint16_t nap[] = { /* sleeps until a key is pressed, then stores $ACE at $6000 */
        0x46FC, 0x2700, 0x13FC, 0x0002, 0x0060, 0x0005, 0x31FC, 0x0ACE, 0x6000, 0x60FE };
    prog(nap, sizeof(nap) / 2u); boot("nap.rom"); frames(30);
    CHECK(jes68k_ti68k_read16(ti, 0x6000u) != 0x0ACEu, "went on without a key");
    jes68k_ti68k_set_key(ti, 1, 0, true); frames(2); CHECK(jes68k_ti68k_read16(ti, 0x6000u) == 0x0ACEu, "a key does not wake the processor");

    static const uint16_t tone[] = { /* square wave on the red line only */
        0x46FC, 0x2700, 0x41F9, 0x0060, 0x000E, 0x10BC, 0x0001, 0x303C, 0x0200, 0x51C8, 0xFFFE, 0x4210, 0x303C, 0x0200, 0x51C8, 0xFFFE, 0x60E8 };
    prog(tone, sizeof(tone) / 2u); boot("tone.rom");
    static float l[4096], r[4096]; float pl = 0, pr = 0; int up = 0; uint32_t total = 0; float last = 0;
    for (int i = 0; i < 60; i++) { frames(1); uint32_t k = jes68k_emu_drain_audio_f32(&emu, l, r, 4096u); total += k; if (i < 20) continue;
        for (uint32_t j = 0; j < k; j++) { if (l[j] > pl) pl = l[j]; if (r[j] > pr) pr = r[j]; if (last <= 0 && r[j] > 0) up++; last = r[j]; } }
    /* 2 x (513 x 10 + ...) processor cycles for one wave: about 1165 Hz, so about 777 waves in 40 pictures */
    CHECK(total > 43000u && total < 45000u, "%u sound samples a second", total);
    CHECK(pr > 0.05f && pl < 0.01f, "right %.3f left %.3f", (double)pr, (double)pl);
    if (!on_68030) CHECK(up > 740 && up < 810, "%d waves instead of about 777", up);

    static const uint16_t halt[] = { /* STOP: each level 1 interrupt lets the program count one step further */
        0x46FC, 0x2700, 0x13FC, 0x0013, 0x0060, 0x0015, 0x21FC, 0x0081, 0x2228, 0x0064, 0x42B8, 0x6000, 0x4E71,
        0x4E72, 0x2000, 0x5278, 0x6002, 0x60F6, 0x4E71, 0x4E71,
        0x5278, 0x6000, 0x4E73 }; /* $812228 */
    prog(halt, sizeof(halt) / 2u); boot("halt.rom"); frames(60);
    one = jes68k_ti68k_read16(ti, 0x6000u); five = jes68k_ti68k_read16(ti, 0x6002u);
    CHECK(one >= 250 && one <= 257 && (five == one || five == one - 1), "STOP: %d interrupts, %d steps", one, five);
    done(on_68030 ? "Interrupts, sleep, STOP and sound on the 68030" : "Interrupts, sleep, STOP and sound on the 68000", b);
}

/* Random programs made of the instructions and exceptions that differ between the two processors.
 * Every exception writes its number and what it finds on the stack to a list. Memory must be the same at the end. */
static uint32_t seed;
static uint32_t rnd(uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 12) % n; }
static uint16_t code[4096]; static unsigned nc;
static void w16(uint32_t v) { code[nc++] = (uint16_t)v; }
static void w32(uint32_t v) { w16(v >> 16); w16(v & 0xFFFFu); }

static uint16_t some_sr(void) { return (uint16_t)((rnd(4) ? 0x2000u : 0u) | rnd(8) << 8 | rnd(32)); }

/* One word operand: opcode bits and extension words. Address registers A0-A3 point near $7000-$77FF, D4 holds a small index. */
typedef struct { uint16_t ea, ext[2]; unsigned n; } place_t;
static unsigned index_value;
static place_t some_place(void) {
    place_t p = { 0, { 0, 0 }, 0 }; const unsigned a = rnd(4);
    switch (rnd(8)) {
        case 0: p.ea = (uint16_t)rnd(4); break;                                                       /* Dn */
        case 1: p.ea = (uint16_t)(020u | a); break;                                                   /* (An) */
        case 2: p.ea = (uint16_t)(rnd(2) ? 047u : 040u | a); break;                                   /* -(An), -(A7) */
        case 3: p.ea = (uint16_t)(030u | a); break;                                                   /* (An)+ */
        case 4: p.ea = (uint16_t)(050u | a); p.n = 1; p.ext[0] = (uint16_t)(rnd(256) * 2u - 256u); break;
        case 5: p.ea = (uint16_t)(060u | a); p.n = 1; p.ext[0] = (uint16_t)(0x4000u | rnd(2) << 11 | (rnd(128) * 2u)); break; /* d8(An,D4) */
        case 6: p.ea = 070u; p.n = 1; p.ext[0] = (uint16_t)(0x7000u + rnd(512) * 2u); break;
        default: p.ea = 071u; p.n = 2; p.ext[0] = (uint16_t)(rnd(2) ? 0u : 0x20u); p.ext[1] = (uint16_t)(0x7000u + rnd(512) * 2u); break;
    }
    return p;
}
static void w_place(uint32_t op, place_t p) { w16(op | p.ea); for (unsigned i = 0; i < p.n; i++) w16(p.ext[i]); }

/* MOVE to SR from every kind of operand. The word is put there first, so that it never switches tracing on. */
static void sr_from_somewhere(void) {
    place_t p = some_place(); const uint16_t v = some_sr();
    switch (rnd(6)) {
        case 0: w16(0x46FCu); w16(v); return;
        case 1: w16(0x6002u); w16(v); w16(0x46FAu); w16(0xFFFCu); return;                             /* d16(PC) */
        case 2: w16(0x6002u); w16(v); w16(0x46FBu); w16(0x4000u | ((0u - 4u - index_value) & 0xFFu)); return; /* d8(PC,D4) */
        case 3: w16(0x3F3Cu); w16(v); w16(0x46DFu); return;                                           /* (A7)+ */
        default: break;
    }
    const unsigned mode = p.ea >> 3, reg = p.ea & 7u;
    place_t to = p; if (mode == 3u) to.ea = (uint16_t)(040u | reg); if (mode == 4u) to.ea = (uint16_t)(030u | reg);
    w16(0x303Cu); w16(v); if (to.ea != 0u) { w16(0x3000u | (to.ea & 7u) << 9 | (to.ea >> 3) << 6); for (unsigned i = 0; i < to.n; i++) w16(to.ext[i]); }
    w_place(0x46C0u, p);
}

static void random_program(void) {
    nc = 0;
    w16(0x46FCu); w16(0x2700u);
    w32(0x13FC0080u); w32(0x00600015u);                      /* timers off */
    w32(0x21FC0000u); w16(0x5000u); w16(0x4FF0u);            /* list starts at $5000 */
    const unsigned fix = nc; for (unsigned i = 0; i < 48u; i++) { w16(0x21FCu); w32(0u); w16(i * 4u); } /* vectors */
    w16(0x207Cu); w32(0x7100u); w16(0x227Cu); w32(0x7200u); w16(0x247Cu); w32(0x27300u); w16(0x267Cu); w32(0x7400u); /* A0-A3 */
    w16(0x287Cu); w32(0x6F00u); w16(0x4E64u);                /* A4 -> USP */
    w16(0x2E7Cu); w32(0x12006E00u);                          /* A7 with rubbish in the top byte, as a 68000 allows */
    for (unsigned i = 0; i < 4u; i++) { w16(0x203Cu | i << 9); w32(rnd(0x10000u) << 16 | some_sr()); }
    index_value = rnd(48) * 2u; w16(0x7800u | index_value);  /* D4: index */
    w32(0x7A057C06u); w16(0x7E07u); w16(0x2A7Cu); w32(0x6D00u); w16(0x2C7Cu); w32(0x6C00u); /* D5-D7, A5, A6 */
    for (unsigned n = 0; n < 120u; n++) {
        switch (rnd(14)) {
            case 0: case 1: case 2: w_place(0x40C0u, some_place()); break;
            case 3: case 4: sr_from_somewhere(); break;
            case 5: w16(0x007Cu); w16(some_sr()); break;
            case 6: w16(0x027Cu); w16(some_sr()); break;
            case 7: w16(0x0A7Cu); w16(some_sr()); break;
            case 8: { static const uint16_t u[] = { 0x4E6Cu, 0x4E6Du, 0x4E64u, 0x4E65u, 0x4E6Fu, 0x4E67u }; w16(u[rnd(6)]); break; } /* USP to and from A4, A5, A7 */
            case 9: w16(0x4E40u | rnd(15)); break;           /* TRAP #0-#14 */
            case 10: w16(rnd(2) ? 0xF000u | rnd(4096) : 0xA000u | rnd(4096)); break;
            case 11: { static const uint16_t ill[] = { 0x4AFCu, 0x4E7Au, 0x4E7Bu, 0x4E70u }; w16(ill[rnd(4)]); break; }
            case 12: w16(0x46FCu); w16(some_sr() | 0x2000u); /* as supervisor: */
                     w16(0x487Au); w16(8u); w16(0x3F3Cu); w16(some_sr()); w16(0x4E73u); w16(0x4E71u); break; /* return through a frame made by hand */
            default: w16(0x5240u | rnd(4)); w16(0x3141u); w16(rnd(64) * 2u); break; /* addq #1,Dn; move.w d1,d16(a0) */
        }
    }
    w16(0x4E4Fu); w16(0x60FEu);                              /* TRAP #15 ends it */
    for (unsigned v = 2; v < 48u; v++) {
        const uint32_t at = 0x812200u + nc * 2u; code[fix + v * 4u + 1u] = (uint16_t)(at >> 16); code[fix + v * 4u + 2u] = (uint16_t)at;
        if (v == 47u) { w32(0x48F8FFFFu); w16(0x6800u); w16(0x4E68u); w32(0x21C86840u); w16(0x31FCu); w16(0x600Du); w16(0x6844u); w16(0x60FEu); break; }
        w16(0x2F08u); w32(0x20784FF0u);                      /* save A0; A0 = end of the list */
        w32(0x30EF0004u); w32(0x20EF0006u); w16(0x30FCu); w16(v); /* SR, PC, number */
        w32(0x21C84FF0u); w16(0x205Fu);
        if (v == 8u) { w32(0x00572000u); }                   /* not allowed: go on as supervisor */
        else if (v < 24u) { w32(0x54AF0002u); }              /* skip the instruction */
        w16(0x4E73u);
    }
}
static void test_like_a_68000(void) {
    int b = g_failed; static uint8_t ref[JES68K_TI_RAM_SIZE]; unsigned traps = 0;
    for (uint32_t s = 1; s <= 400u && g_failed < b + 3; s++) {
        seed = s * 7919u; random_program(); prog(code, nc);
        on_68030 = false; boot("random.rom"); frames(2);
        CHECK(jes68k_ti68k_read16(ti, 0x6844u) == 0x600Du, "program %u does not end on the 68000", s); memcpy(ref, ti->ram, sizeof(ref));
        traps += (jes68k_ti68k_read32(ti, 0x4FF0u) - 0x5000u) / 8u;
        on_68030 = true; boot("random.rom"); frames(4);
        CHECK(jes68k_ti68k_read16(ti, 0x6844u) == 0x600Du, "program %u does not end on the 68030", s);
        for (uint32_t i = 0; i < sizeof(ref); i++) if (ref[i] != ti->ram[i]) { CHECK(0, "program %u: $%05X is %02X instead of %02X", s, i, ti->ram[i], ref[i]); break; }
    }
    CHECK(traps > 10000u, "only %u exceptions: the test is too weak", traps);
    on_68030 = false;
    done("400 random programs leave the same memory on the 68030 as on a 68000", b);
}

int main(void) {
    if (!jes68k_emu_init(&emu)) return 1;
    test_which_machine(); test_upgrade_file(); test_memory_map(); test_vector_protection(); test_flash(); test_timers();
    test_keys(); test_sleep(); test_picture(); test_other_ports(); test_on_the_processor();
    on_68030 = true; test_on_the_processor(); on_68030 = false; test_like_a_68000();
    jes68k_emu_destroy(&emu);
    printf("%s: %d checks, %d failed\n", g_failed ? "FAIL" : "PASS", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
