/*
 * TI calculators on the console: their software from the microSD card into SDRAM, keyboard and gamepad, and what the
 * user archives back to the card. No calculator software is needed or included, the images here are made up.
 * What a file must turn into is taken from the emulator (emulator/src/jes68k_ti68k.c), which runs the real software.
 */
#include "virtual_board.h"
#include "jes68k_bootmenu.h"
#include "jes68k_ti68k.h"
#include "jes68k_ti68k_rom.h"
#include "jes68k_ti_boot.h"

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t           img[(4u << 20) + 512u];
static jes68k_ti68k_t     emu;
static jes68k_menu_t      menu;
static jes68k_sys_state_t sys;
static jes68k_bootmenu_t  bm;
static uint32_t          now;

static void be16(uint32_t o, uint32_t v) { img[o] = (uint8_t)(v >> 8); img[o + 1u] = (uint8_t)v; }
static void be32(uint32_t o, uint32_t v) { be16(o, v >> 16); be16(o + 2u, v & 0xFFFFu); }
static uint32_t param(uint32_t n) { return vb_word(JES68K_TI_PARAM_ADDR + 4u * n); }

static void fill(uint32_t from, uint32_t n) { for (uint32_t i = 0; i < n; i++) img[from + i] = (uint8_t)((i * 7u) ^ (i >> 8) ^ (i >> 16)); }

/* A ROM dump: start vectors at 0, a pointer at 0x104 to the block that names the machine */
static uint32_t make_dump(uint32_t base, uint32_t id, uint32_t generation, uint32_t size) {
    memset(img, 0xFF, sizeof(img));
    fill(0x12000u, size - 0x12000u);
    be32(0x000u, 0x00004C00u); be32(0x004u, base + 0x12200u); be32(0x104u, base + 0x108u);
    be16(0x108u, 24u); be32(0x10Au, id); be32(0x10Eu, 1u); be32(0x112u, 1u); be32(0x116u, 1u); be32(0x11Au, 1u); be32(0x11Eu, generation);
    return size;
}
static uint32_t make_system(uint32_t at, uint32_t size, uint32_t pc, uint32_t mark) {
    fill(at, size);
    img[at] = 0x80u; img[at + 1u] = 0x0Fu;
    memset(&img[at + mark], 0xCC, 4u);
    be32(at + mark + 4u, 0x4C00u); be32(at + mark + 8u, pc);
    return at + size;
}
static uint32_t part(uint32_t at, uint8_t device, uint8_t type, uint32_t size) {
    memset(&img[at], 0, 78u); memcpy(&img[at], "**TIFL**", 8u);
    img[at + 48u] = device; img[at + 49u] = type;
    for (uint32_t i = 0; i < 4u; i++) img[at + 74u + i] = (uint8_t)(size >> (8u * i));
    return at + 78u;
}

static void on_leaving(void *ctx) { jes68k_bootmenu_leave_game((jes68k_bootmenu_t *)ctx, now); }
static void console(void) {
    vb_reset(JES68K_MODE_NETBSD_VIRT68K);
    vb_large();
    memset(&sys, 0, sizeof(sys));
    jes68k_sys_init(&sys, &vb_hal);
    sys.active_mode = JES68K_MODE_NETBSD_VIRT68K;
    memset(&bm, 0, sizeof(bm));
    bm.menu = &menu; bm.sys = &sys; bm.hal = &vb_hal; bm.ipc = &vb_ipc;
    bm.mount = vb_mount;
    bm.write_sector = vb_card_write;
    sys.leaving = on_leaving; sys.leaving_ctx = &bm;
    now = 1000u;
}
static void to_menu(void) { assert(jes68k_bootmenu_open(&bm, now += 1u, true) == 0 && bm.open && vb.cpu_hold); }
static bool start(void) {
    vb_clear_screen();
    jes68k_bootmenu_action(&bm, now += 1u, JES68K_MENU_ACT_BOOT);
    return !bm.open && !vb.cpu_hold && vb.running_mode == JES68K_MODE_TI68K_CAS;
}
static void run_s(uint32_t s) { for (uint32_t i = 0; i < s * 100u; i++) jes68k_bootmenu_autosave(&bm, now += 10u); }

/* The first len bytes of img as a file: must become exactly what the emulator makes of it */
static void same_as_emulator(const char *name, uint32_t len) {
    assert(jes68k_ti68k_load_rom(&emu, img, len, "x"));
    console();
    vb_card_add("TI68K      ", name, img, len);
    to_menu();
    assert(menu.count == 1u && menu.items[0].mode == JES68K_MODE_TI68K_CAS);
    assert(start());
    assert(memcmp(vb_whole, emu.rom, emu.rom_size) == 0);
    assert(param(0) == JES68K_TI_PARAM_MAGIC && param(1) == JES68K_TI_PARAM_VERSION && param(2) == (uint32_t)emu.model);
    assert(param(3) == emu.start_ssp && param(4) == emu.start_pc);
    assert(param(5) == (emu.is_builtin_os ? JES68K_TI_FLAG_OWN : 0u));
    assert((param(6) | param(7)) != 0u && param(8) == 0u && param(9) == 0u && param(10) == 0u);
    assert(vb.violations == 0u && vb.wrong == 0u);
}
static void refused(uint32_t len, const char *text) {
    if (len != 0u) assert(!jes68k_ti68k_load_rom(&emu, img, len, "x"));
    console();
    vb_card_add("TI68K      ", "BAD     ROM", img, len);
    to_menu();
    assert(!start() && bm.open && vb.cpu_hold && vb.releases == 0u && vb_on_screen(text));
    assert(param(0) != JES68K_TI_PARAM_MAGIC);
}

static void test_files(void) {
    same_as_emulator("TITANIUMROM", make_dump(0x800000u, 9u, 3u, 4u << 20));
    same_as_emulator("TI89    ROM", make_dump(0x200000u, 3u, 2u, 2u << 20));
    same_as_emulator("TI92P   ROM", make_dump(0x400000u, 1u, 2u, 2u << 20));
    same_as_emulator("V200    ROM", make_dump(0x200000u, 8u, 2u, 4u << 20));
    /* A real one has the system with its own start vectors in it */
    (void)make_dump(0x800000u, 9u, 3u, 4u << 20); (void)make_system(0x12000u, 0x30000u, 0x812188u, 0x86u);
    same_as_emulator("REAL    ROM", 4u << 20);
    assert(param(4) == 0x812188u);
    /* First hardware generation: its block says 1, or is too short to say anything */
    same_as_emulator("OLD     ROM", make_dump(0x200000u, 3u, 1u, 2u << 20));
    (void)make_dump(0x200000u, 3u, 1u, 2u << 20); be16(0x108u, 14u);
    same_as_emulator("OLDER   ROM", 2u << 20);
    /* A dump that is cut off after the software, with an odd length */
    (void)make_dump(0x200000u, 3u, 2u, 2u << 20);
    same_as_emulator("SHORT   BIN", 0x60003u);

    /* TI's own upgrade files: several parts, the system is one of them; it may begin at any address in the file */
    static const struct { const char *name; uint8_t device; uint32_t pc; } up[4] = {
        { "OS      89U", 0x98u, 0x812188u }, { "OS2     89U", 0x98u, 0x212188u }, { "OS      9XU", 0x88u, 0x412188u }, { "OS      V2U", 0x88u, 0x212188u } };
    for (uint32_t i = 0; i < 4u; i++) {
        uint32_t at = part(0u, up[i].device, 0x25u, 101u + i);
        at = part(at + 101u + i, up[i].device, 0x23u, 0x23456u);
        uint32_t end = make_system(at, 0x23456u, up[i].pc, 0x84u + 2u * i);
        end = part(end, up[i].device, 0x25u, 3000u) + 3000u;
        same_as_emulator(up[i].name, end);
    }
    same_as_emulator("BARE    TIB", make_system(0u, 0x23455u, 0x212188u, 0x82u));

    /* Our own program */
    memcpy(img, JES68K_TI68K_BUILTIN_ROM, sizeof(JES68K_TI68K_BUILTIN_ROM));
    same_as_emulator("DEMO    ROM", (uint32_t)sizeof(JES68K_TI68K_BUILTIN_ROM));
    assert(param(5) == JES68K_TI_FLAG_OWN && param(2) == 0u);
    printf("  [PASS] Calculator software from the card: dumps, upgrade files and our own program lie in memory as in the emulator\n");

    /* None of these can run */
    memset(img, 0xFF, sizeof(img));
    refused(2u << 20, "Not the software of a TI calculator");
    refused(0u, "Not the software of a TI calculator");
    refused(100u, "Not the software of a TI calculator");
    (void)make_dump(0x200000u, 3u, 2u, 4u << 20); refused(4u << 20, "Not the software of a TI calculator");       /* twice as large as this model's memory */
    (void)make_dump(0x200000u, 3u, 2u, 2u << 20); be32(4u, 0x300001u); refused(2u << 20, "Not the software of a TI calculator"); /* odd start address */
    (void)make_dump(0x800000u, 9u, 3u, 4u << 20); refused((4u << 20) + 512u, "Not the software of a TI calculator");
    uint32_t end = make_system(part(0u, 0x98u, 0x23u, 0x20000u), 0x20000u, 0x812188u, 0x84u);
    refused(end - 1u, "Not the software of a TI calculator");                                                      /* cut off */
    (void)make_system(part(0u, 0x98u, 0x23u, 0x20000u), 0x20000u, 0x812188u, 0x600u);
    memset(&img[78u + 0x84u], 0, 4u); refused(end, "Not the software of a TI calculator");                         /* no start vectors */
    end = part(0u, 0x98u, 0x24u, 0x20000u) + 0x20000u; refused(end, "Not the software of a TI calculator");        /* an application, not a system */

    /* The card cannot be read to the end; the SDRAM does not keep what is written */
    console();
    vb_card_add("TI68K      ", "ONE     ROM", img, make_dump(0x200000u, 3u, 2u, 2u << 20));
    to_menu(); vb.bad_lba = vb_card_where("/TI68K/ONE.ROM") + 3000u;
    assert(!start() && vb.cpu_hold && vb_on_screen("(-22)"));
    vb.bad_lba = 0u; vb.stuck_low = 0x00800000u;
    assert(!start() && vb.cpu_hold && vb_on_screen("SDRAM check failed"));
    vb.stuck_low = 0u;
    assert(start() && vb.violations == 0u);
    printf("  [PASS] What is no calculator software, a bad card and bad memory are refused, and the menu says why\n");
}

/* ------------------------------------------------------------------ keys */
static bool sent(uint32_t code, uint32_t value) {
    for (uint32_t i = 0; i < vb.events; i++) if (vb.event[i] == ((uint32_t)JES68K_TI_EVT_TYPE << 28 | code << 16 | value)) return true;
    return false;
}
static void test_keys(void) {
    console();
    vb_card_add("TI68K      ", "ONE     ROM", img, make_dump(0x200000u, 3u, 2u, 2u << 20));
    to_menu();
    vb.events = 0u;
    jes68k_ti_input_key(&bm.ti, &vb_ipc, 0x1Eu, 0u, true);                       /* in the menu nothing goes to a calculator */
    assert(!bm.ti.active && vb.events == 0u && start() && bm.ti.active);
    jes68k_ti_input_key(&bm.ti, &vb_ipc, 0x1Eu, 0u, true);                       /* 1: column 1, row 1 on the TI-89 */
    jes68k_ti_matrix_t m; jes68k_ti_keys_t k;
    jes68k_ti_keys_init(&k, true); jes68k_ti_keys_key(&k, 1u, '1', true); jes68k_ti_keys_matrix(&k, &m);
    uint32_t down = 0u;
    for (uint32_t c = 0; c < 10u; c++) if (m.rows[c]) { down++; assert(sent(c, m.rows[c])); }
    assert(down == 1u && vb.events == 1u);
    vb.events = 0u;
    jes68k_ti_input_key(&bm.ti, &vb_ipc, 0x1Eu, 0u, false);
    assert(vb.events == 1u && (vb.event[0] & 0xFFFFu) == 0u);
    vb.events = 0u;
    jes68k_ti_input_key(&bm.ti, &vb_ipc, 0x1Eu, 0u, false);
    assert(vb.events == 0u);                                                    /* nothing new, nothing sent */

    /* A gamepad: arrows, ENTER, ESC and 2nd. Both pads together. */
    static const struct { uint16_t pad; uint8_t key; } p[] = {
        { JES68K_PAD_UP, JES68K_TIK_UP }, { JES68K_PAD_DOWN, JES68K_TIK_DOWN }, { JES68K_PAD_LEFT, JES68K_TIK_LEFT }, { JES68K_PAD_RIGHT, JES68K_TIK_RIGHT },
        { JES68K_PAD_A, JES68K_TIK_ENTER }, { JES68K_PAD_B, JES68K_TIK_ESC }, { JES68K_PAD_C, JES68K_TIK_2ND }, { JES68K_PAD_START, JES68K_TIK_ON } };
    for (uint32_t i = 0; i < sizeof(p) / sizeof(p[0]); i++) {
        jes68k_ti_keys_init(&k, true); jes68k_ti_keys_key(&k, 1u, p[i].key, true); jes68k_ti_keys_matrix(&k, &m);
        vb.events = 0u;
        jes68k_ti_input_pads(&bm.ti, &vb_ipc, (i & 1u) ? p[i].pad : 0u, (i & 1u) ? 0u : p[i].pad);
        assert(vb.events == 1u);
        if (m.on) assert(sent(JES68K_TI_EVT_ON, 1u));
        else for (uint32_t c = 0; c < 10u; c++) if (m.rows[c]) assert(sent(c, m.rows[c]));
        jes68k_ti_input_pads(&bm.ti, &vb_ipc, 0u, 0u);
        assert(vb.events == 2u && (vb.event[1] & 0xFFFFu) == 0u);
    }
    /* Keys held down when the menu opens are up again in the next calculator, and a TI-92 Plus has its own wiring */
    jes68k_ti_input_key(&bm.ti, &vb_ipc, 0x1Eu, 0u, true);
    to_menu();
    assert(!bm.ti.active);
    vb_card_add("TI68K      ", "ONE     ROM", img, make_dump(0x400000u, 1u, 2u, 2u << 20));
    assert(start());
    vb.events = 0u;
    jes68k_ti_input_key(&bm.ti, &vb_ipc, 0x1Eu, 0u, true);
    jes68k_ti_keys_init(&k, false); jes68k_ti_keys_key(&k, 1u, '1', true); jes68k_ti_keys_matrix(&k, &m);
    for (uint32_t c = 0; c < 10u; c++) if (m.rows[c]) assert(vb.events == 1u && sent(c, m.rows[c]));
    printf("  [PASS] Keyboard and gamepads press the calculator's own keys\n");
}

/* ------------------------------------------------------------------ what the user archives */
static uint8_t got[6u << 20];
static char    save_path[40];

/* As the bitstream does it: the flash memory, then the block's number, the list of changed blocks, the count */
static void set_param(uint32_t n, uint32_t v) { for (uint32_t i = 0; i < 4u; i++) vb_whole[JES68K_TI_PARAM_ADDR + 4u * n + i] = (uint8_t)(v >> (24u - 8u * i)); }
static void note(uint32_t block) {
    const uint32_t no = param(JES68K_TI_PARAM_COUNT) + 1u;
    set_param(JES68K_TI_PARAM_BLOCK_NO + block, no);
    set_param(JES68K_TI_PARAM_CHANGED + block / 32u, param(JES68K_TI_PARAM_CHANGED + block / 32u) | (1u << (block % 32u)));
    set_param(JES68K_TI_PARAM_COUNT, no);
}
static void archive(uint32_t block, uint8_t v) {
    for (uint32_t i = 0; i < 0x10000u; i++) vb_whole[block * 0x10000u + i] = (uint8_t)(v ^ i ^ (i >> 7));
    note(block);
}
/* What the real software does with most of its blocks at the first start: erased, and a mark in front */
static void tidy(uint32_t block, uint8_t v) {
    memset(&vb_whole[block * 0x10000u], 0xFF, 0x10000u);
    note(block);
    vb_whole[block * 0x10000u + 1u] = v;
    note(block);
}
static bool tidied(const uint8_t *p, uint8_t v) {
    for (uint32_t i = 0; i < 0x10000u; i++) if (p[i] != (i == 1u ? v : 0xFFu)) return false;
    return true;
}
static uint32_t at32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
/* A block of the save as another computer would read it, NULL = not in there. The whole file must be right. */
static const uint8_t *in_file(uint32_t block) {
    static uint8_t out[0x10000];
    const int32_t n = vb_card_get(save_path, got, sizeof(got));
    if (n < 0) return NULL;
    assert(n >= 4 * 512 && n % 512 == 0 && memcmp(got, "JES-68K TI FLASH", 16) == 0);
    assert(at32(got + 16) == 1u && at32(got + 20) == param(6) && at32(got + 24) == param(7));
    uint32_t at = 3u * 512u;
    bool there = false;
    memset(out, 0xFF, sizeof(out));
    for (uint32_t b = 0; b < 64u; b++) {
        const bool listed = ((at32(got + 28 + 4u * (b / 32u)) >> (b % 32u)) & 1u) != 0u;
        for (uint32_t s = 0; s < 128u; s++) {
            if (((at32(got + 512 + 16u * b + 4u * (s / 32u)) >> (s % 32u)) & 1u) == 0u) continue;
            assert(listed && at + 1024u <= (uint32_t)n);
            if (b == block) memcpy(out + 512u * s, got + at, 512u);
            at += 512u;
        }
        if (b == block) there = listed;
    }
    uint64_t sum = 0xCBF29CE484222325u;
    for (uint32_t i = 0; i < at; i++) sum = (sum ^ got[i]) * 0x100000001B3u;
    assert(at + 512u == (uint32_t)n && at32(got + at) == (uint32_t)(sum >> 32) && at32(got + at + 4u) == (uint32_t)sum);
    return there ? out : NULL;
}
static bool archived(const uint8_t *p, uint8_t v) {
    for (uint32_t i = 0; i < 0x10000u; i++) if (p[i] != (uint8_t)(v ^ i ^ (i >> 7))) return false;
    return true;
}
static bool in_flash(uint32_t block, uint8_t v) { return archived(&vb_whole[block * 0x10000u], v); }
static bool saved(uint32_t block, uint8_t v) { const uint8_t *p = in_file(block); return p && archived(p, v); }
static void titanium(uint8_t version) {
    console();
    const uint32_t n = make_dump(0x800000u, 9u, 3u, 4u << 20);
    img[0x20000] = version;
    vb_card_add("TI68K      ", "ONE     ROM", img, n);
    to_menu();
    assert(start());
    snprintf(save_path, sizeof(save_path), "/TI68K/SAVES/T89T%04X.FLS", (unsigned)(param(7) & 0xFFFFu));
}

static void test_archive(void) {
    titanium(1u);
    const uint32_t holds = vb.holds;
    run_s(5u);
    assert(vb.card_writes == 0u && vb_card_get(save_path, got, 1u) < 0);        /* nothing archived, nothing written */

    /* Two blocks: on the card while the calculator goes on */
    archive(0x20u, 1u); archive(0x05u, 2u);
    run_s(6u);
    assert(saved(0x05u, 2u) && saved(0x20u, 1u) && !in_file(0x06u));
    assert(!bm.open && !vb.cpu_hold && vb.holds == holds && vb.violations == 0u && !bm.saves.dirty);
    uint32_t writes = vb.card_writes;
    run_s(20u);
    assert(vb.card_writes == writes);

    /* While it is still being changed, it is not written; and the first moment of rest is not enough */
    for (uint32_t i = 0; i < 40u; i++) { archive(0x20u, (uint8_t)(3u + i)); for (uint32_t t = 0; t < 50u; t++) jes68k_bootmenu_autosave(&bm, now += 10u); }
    assert(vb.card_writes == writes);
    run_s(6u);
    assert(saved(0x20u, 42u) && saved(0x05u, 2u));

    /* Back to the menu before that second is over, then the same calculator again: everything is there */
    archive(0x3Fu, 9u);
    vb_clear_screen(); to_menu();
    assert(saved(0x3Fu, 9u) && saved(0x20u, 42u) && saved(0x05u, 2u));
    assert(vb_on_screen("archived"));
    assert(start() && vb_on_screen("microSD card"));
    assert(in_flash(0x05u, 2u) && in_flash(0x20u, 42u) && in_flash(0x3Fu, 9u));
    assert(memcmp(&vb_whole[0x60000], &img[0x60000], 0x1A0000u) == 0 && memcmp(vb_whole, img, 0x50000u) == 0);
    assert(param(8) == 0x20u && param(9) == 0x80000001u && param(10) == 0u);
    writes = vb.card_writes;
    run_s(5u);
    assert(vb.card_writes == writes && !bm.saves.dirty);
    archive(0x05u, 77u); run_s(6u);                                             /* and all blocks stay in the file */
    assert(saved(0x05u, 77u) && saved(0x20u, 42u) && saved(0x3Fu, 9u));

    /* The reset button and another system save first */
    archive(0x05u, 78u);
    jes68k_bootmenu_leave_game(&bm, now);
    assert(saved(0x05u, 78u) && vb.violations == 0u);
    printf("  [PASS] Archived variables go to the card by themselves and are back at the next start\n");
}

/* TI's own software formats the archive at its first start: 41 blocks of 64 KB, almost all of it empty */
static uint32_t most, saving_seen;
static void on_idle_look(void *ctx) { (void)ctx; if (vb_on_screen("Saving")) saving_seen++; }
static void test_first_start(void) {
    titanium(1u);
    for (uint32_t b = 23u; b < 64u; b++) tidy(b, (uint8_t)b);
    tidy(0x05u, 0x55u);                                                         /* the ROM dump has something else there */
    const uint32_t writes = vb.card_writes, before = vb.link_bytes;
    uint32_t calls = 0u;
    for (most = 0u; vb.card_writes == writes; calls++) {                        /* the controller does other things between the calls */
        const uint32_t n = vb.link_bytes;
        jes68k_bootmenu_autosave(&bm, now += 1u);
        if (vb.card_writes == writes && vb.link_bytes - n > most) most = vb.link_bytes - n;
        assert(calls < 30000u);
    }
    assert(most <= 1200u);                                                      /* 4 ms at 2.5 Mbit/s */
    const uint32_t all = vb.link_bytes - before;
    assert(!bm.saves.dirty && vb.card_writes - writes < 160u && all < 42u * 70000u);
    assert(tidied(in_file(23u), 23u) && tidied(in_file(63u), 63u) && tidied(in_file(5u), 0x55u) && vb_card_get(save_path, got, sizeof(got)) == (3 + 42 + 1) * 512);

    /* One more variable: only its block is looked at again */
    const uint32_t then = vb.link_bytes;
    archive(0x18u, 3u); run_s(6u);
    assert(saved(0x18u, 3u) && tidied(in_file(63u), 63u) && vb.link_bytes - then < 65536u * 2u + 42u * 1024u + 20000u);

    /* On the way to the menu it takes as long as it takes, and says so */
    archive(0x19u, 4u); bm.idle = on_idle_look; saving_seen = 0u; vb_clear_screen(); to_menu();
    assert(saving_seen > 0u && saved(0x19u, 4u));
    saving_seen = 0u; vb_clear_screen(); assert(start()); run_s(3u); vb_clear_screen(); to_menu();
    assert(saving_seen == 0u && !vb_on_screen("Saving"));
    bm.idle = NULL;
    assert(start() && in_flash(0x18u, 3u) && in_flash(0x19u, 4u) && tidied(&vb_whole[0x50000], 0x55u) && tidied(&vb_whole[63u * 0x10000u], 63u));
    assert(vb.violations == 0u);
    printf("  [PASS] The first start of the real software: 42 changed blocks fit in 23 KB, and nothing waits for them\n");
}

static bool     busy_changes;
static uint32_t busy_n;
static void on_idle(void *ctx) { (void)ctx; if (busy_changes && ++busy_n == 100u) archive(0x20u, 200u); }

/* The software tidies up its archive for a second: ten steps, and only after the last one is it complete */
static uint32_t steps;
static void on_delay(void) { static uint32_t last; if (steps < 10u && !vb.cpu_hold && vb.now_ms - last >= 100u) { last = vb.now_ms; steps++; archive(0x20u, (uint8_t)steps); } }

static bool other_name(void) {
    char p[40]; strcpy(p, save_path); strcpy(strrchr(p, '.'), ".NW1");
    return vb_card_get(p, got, 1u) >= 0;
}

static void test_archive_trouble(void) {
    /* The software changes the memory while it is being saved: the half copy is not used, the next one is complete */
    titanium(1u);
    archive(0x20u, 1u); run_s(6u);
    bm.idle = on_idle; busy_changes = true; busy_n = 0u;
    archive(0x20u, 2u);
    while (busy_n < 100u) jes68k_bootmenu_autosave(&bm, now += 10u);             /* the call in which it changes */
    assert(bm.saves.dirty);
    assert(saved(0x20u, 1u) || saved(0x20u, 200u));
    run_s(20u);
    assert(saved(0x20u, 200u) && vb.violations == 0u);
    bm.idle = NULL;

    /* The menu is asked for in the middle of it: the calculator may finish */
    vb.on_delay = on_delay; steps = 0u;
    on_delay(); to_menu();
    vb.on_delay = NULL;
    assert(steps == 10u && saved(0x20u, 10u));
    assert(start() && in_flash(0x20u, 10u));

    /* Other software in a file of the same name has a save of its own */
    char first[40]; strcpy(first, save_path);
    titanium(2u);
    assert(strcmp(first, save_path) != 0);

    /* No card, or a write-protected one: it says so, and a card that is put in later gets the save */
    titanium(1u);
    archive(0x07u, 5u);
    vb.card_in = false; vb_clear_screen(); to_menu();
    assert(vb_on_screen("NOT saved") && bm.saves.dirty);
    vb.card_in = true; vb.card_locked = true;
    now += 400000u; vb_clear_screen(); to_menu();
    assert(vb_on_screen("NOT saved") && bm.saves.dirty);
    vb.card_locked = false;
    now += 400000u; to_menu();
    assert(!bm.saves.dirty && saved(0x07u, 5u));

    /* A damaged save: the calculator is not started without it, and the file stays as it is */
    const uint32_t lba = vb_card_where(save_path);
    const int32_t  size = vb_card_get(save_path, got, sizeof(got));
    assert(size == (3 + 128 + 1) * 512);
    static const uint32_t spot[] = { 0u, 19u, 40u, 500u, 512u + 7u * 16u, 512u + 9u * 16u, 1536u, 1536u + 65535u, 1536u + 65536u, 1536u + 65536u + 100u };
    for (uint32_t i = 0; i < sizeof(spot) / sizeof(spot[0]); i++) {             /* mark, version, list, unused, which sectors (two), data (two), sum, unused */
        uint8_t sec[512], bad[512];
        assert(vb_card_get(save_path, got, sizeof(got)) == size);
        memcpy(sec, &got[spot[i] & ~511u], 512u); memcpy(bad, sec, 512u); bad[spot[i] & 511u] ^= 0x40u;
        vb.sd_claimed = true; assert(vb_card_write(NULL, lba + spot[i] / 512u, bad) == 0); vb.sd_claimed = false;
        assert(!start() && bm.open && vb_on_screen("not readable"));
        vb.sd_claimed = true; assert(vb_card_write(NULL, lba + spot[i] / 512u, sec) == 0); vb.sd_claimed = false;
    }
    vb.bad_lba = lba + 60u;
    assert(!start() && bm.open && vb_on_screen("not readable"));
    vb.bad_lba = 0u;
    assert(start() && in_flash(0x07u, 5u));

    /* An FPGA that has stopped answering must not become a save */
    const uint32_t writes = vb.card_writes;
    vb.foreign[JES68K_MODE_TI68K_CAS] = true;
    run_s(5u);
    assert(vb.card_writes == writes && !bm.saves.dirty);
    printf("  [PASS] No half saves: changes during saving, other software, missing, locked and damaged cards\n");
}

/* The card is pulled after any of the writes of a save, more is archived meanwhile, and the card comes back; and any single
 * read goes wrong. The file must have the latest afterwards, not one beside it that nobody reads. */
static void test_archive_at_every_step(void) {
    titanium(1u);
    tidy(0x20u, 1u); run_s(6u);
    uint32_t n = vb.card_writes, reads = vb.card_reads;
    tidy(0x20u, 2u); run_s(6u);
    const uint32_t all = vb.card_writes - n, all_reads = vb.card_reads - reads;
    assert(all > 6u && all < 40u && all_reads > 10u);
    uint8_t v = 3u;
    for (uint32_t i = 1u; i <= all; i++) {
        tidy(0x20u, v); vb.pull_after = i; run_s(6u);
        assert(vb.pull_after == 0u && !vb.card_in);
        tidy(0x20u, ++v); run_s(3u);
        vb.card_in = true; run_s(15u);
        assert(tidied(in_file(0x20u), v) && !bm.saves.dirty && !other_name());
        v++;
    }
    for (uint32_t i = 1u; i <= all_reads; i++) {
        tidy(0x20u, v); vb.fail_read = i;
        while (vb.fail_read) jes68k_bootmenu_autosave(&bm, now += 10u);
        tidy(0x20u, ++v); run_s(30u);
        assert(tidied(in_file(0x20u), v) && !bm.saves.dirty && !other_name());
        v++;
    }
    /* At the start: with the archive or not at all */
    to_menu(); reads = vb.card_reads; assert(start());
    const uint32_t start_reads = vb.card_reads - reads;
    uint32_t refused_starts = 0u;
    for (uint32_t i = start_reads - 60u; i <= start_reads; i++) {
        to_menu(); vb.fail_read = i;
        if (start()) assert(tidied(&vb_whole[0x200000], (uint8_t)(v - 1u)));
        else refused_starts++;
        vb.fail_read = 0u;
    }
    assert(refused_starts > 10u && vb.violations == 0u);
    printf("  [PASS] Card pulled after each of the %u writes of a save, each of its %u reads failing once: the latest archive is in the file\n", (unsigned)all, (unsigned)all_reads);
}

int main(void) {
    test_files();
    test_keys();
    test_archive();
    test_first_start();
    test_archive_trouble();
    test_archive_at_every_step();
    printf("ALL CALCULATOR SYSTEM TESTS PASSED!\n");
    return 0;
}
