/*
 * What TI's own software archives, through the controller's own code to the card and back.  test_ti_software ROM [DIR]
 *
 * The software runs in the emulator. After each picture, whatever it changed in its flash memory is put into the virtual
 * board's SDRAM and noted there as the FPGA does it (cosim/ti/test_core.cpp tests that part), and the controller's main
 * loop looks after it. The ROM dump is your own; it stays out of the project. DIR gets the calculator's pictures.
 */
#include "virtual_board.h"
#include "jes68k_bootmenu.h"
#include "jes68k_emu.h"
#include "jes68k_ti_boot.h"

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FLASH (4u << 20)
#define BLOCK 0x10000u

static uint8_t           rom[FLASH + 1u], got[FLASH], old[FLASH], kept[FLASH];
static uint32_t          rom_len, now, pictures;
static jes68k_emu_t       emu;
static jes68k_menu_t      menu;
static jes68k_sys_state_t sys;
static jes68k_bootmenu_t  bm;
static const char       *dir;

static uint32_t param(uint32_t n) { return vb_word(JES68K_TI_PARAM_ADDR + 4u * n); }
static void set_param(uint32_t n, uint32_t v) { for (uint32_t i = 0; i < 4u; i++) vb_whole[JES68K_TI_PARAM_ADDR + 4u * n + i] = (uint8_t)(v >> (24u - 8u * i)); }

/* One picture of the calculator, and what goes on around it meanwhile. Returns how many blocks it changed. */
static uint32_t picture(void) {
    uint32_t changed = 0u;
    for (uint32_t i = 0u; i < vb.events; i++) { /* the controller's keys */
        const uint32_t code = (vb.event[i] >> 16) & 0xFFFu, v = vb.event[i] & 0xFFFFu;
        if (code == JES68K_TI_EVT_ON) jes68k_ti68k_set_on_key(&emu.ti, v != 0u);
        else for (int r = 0; r < 8; r++) jes68k_ti68k_set_key(&emu.ti, (int)code, r, ((v >> r) & 1u) != 0u);
    }
    vb.events = 0u;
    jes68k_emu_step_frame(&emu);
    pictures++;
    for (uint32_t b = 0u; b < FLASH / BLOCK; b++) {
        uint8_t *there = &vb_whole[JES68K_TI_FLASH_ADDR + b * BLOCK];
        if (memcmp(there, &emu.ti.rom[b * BLOCK], BLOCK) == 0) continue;
        memcpy(there, &emu.ti.rom[b * BLOCK], BLOCK);
        const uint32_t no = param(JES68K_TI_PARAM_COUNT) + 1u;
        set_param(JES68K_TI_PARAM_BLOCK_NO + b, no);
        set_param(JES68K_TI_PARAM_CHANGED + b / 32u, param(JES68K_TI_PARAM_CHANGED + b / 32u) | (1u << (b % 32u)));
        set_param(JES68K_TI_PARAM_COUNT, no);
        changed++;
    }
    for (uint32_t i = 0u; i < 8u; i++) jes68k_bootmenu_autosave(&bm, now += 2u);
    return changed;
}
static uint32_t wait_s(uint32_t s) { uint32_t n = 0u; for (uint32_t i = 0u; i < s * 60u; i++) n += picture(); return n; }

static void key(uint8_t usage) {
    jes68k_ti_input_key(&bm.ti, &vb_ipc, usage, 0u, true);  for (int i = 0; i < 8; i++) (void)picture();
    jes68k_ti_input_key(&bm.ti, &vb_ipc, usage, 0u, false); for (int i = 0; i < 12; i++) (void)picture();
}
static void type(const char *s) {
    for (; *s; s++) key(*s == ' ' ? 0x2Cu : *s == '\n' ? 0x28u : *s == '0' ? 0x27u : *s <= '9' ? (uint8_t)(0x1E + *s - '1') : (uint8_t)(0x04 + *s - 'a'));
}

static void to_menu(void) { assert(jes68k_bootmenu_open(&bm, now += 1u, true) == 0 && bm.open); }

/* The boot menu starts it, and the emulator gets exactly what lies in the board's memory then, with empty RAM */
static void start(void) {
    jes68k_bootmenu_action(&bm, now += 1u, JES68K_MENU_ACT_BOOT);
    assert(!bm.open && vb.running_mode == JES68K_MODE_TI68K_CAS && bm.ti.active);
    memset(&emu, 0, sizeof(emu));
    jes68k_emu_init(&emu);
    assert(jes68k_emu_boot_ti68k_rom(&emu, rom, rom_len, "own.rom"));
    memcpy(emu.ti.rom, &vb_whole[JES68K_TI_FLASH_ADDR], FLASH);
    vb.events = 0u;
}
static void console(void) { /* switched on, with a card that has only the software on it */
    vb_reset(JES68K_MODE_NETBSD_VIRT68K); vb_large();
    memset(&sys, 0, sizeof(sys));
    jes68k_sys_init(&sys, &vb_hal);
    sys.active_mode = JES68K_MODE_NETBSD_VIRT68K;
    memset(&bm, 0, sizeof(bm));
    bm.menu = &menu; bm.sys = &sys; bm.hal = &vb_hal; bm.ipc = &vb_ipc; bm.mount = vb_mount; bm.write_sector = vb_card_write;
    now = 1000u;
    vb_card_add("TI68K      ", "OWN     ROM", rom, rom_len);
    to_menu();
}
static uint64_t shown(const char *name) {
    static uint32_t fb[640u * 480u];
    uint64_t sum = 0xCBF29CE484222325u;
    jes68k_ti68k_render_fb(&emu.ti, fb);
    for (uint32_t i = 0u; i < 640u * 480u; i++) sum = (sum ^ fb[i]) * 0x100000001B3u;
    if (dir) {
        char path[512];
        snprintf(path, sizeof(path), "%s/ti_software_%s.pgm", dir, name);
        FILE *f = fopen(path, "wb"); assert(f);
        fprintf(f, "P5 640 480 255\n");
        for (uint32_t i = 0u; i < 640u * 480u; i++) fputc((int)((fb[i] >> 8) & 0xFFu), f);
        fclose(f);
    }
    return sum;
}

int main(int argc, char **argv) {
    FILE *f = argc > 1 ? fopen(argv[1], "rb") : NULL;
    if (!f) { fprintf(stderr, "test_ti_software ROM [DIR]\n"); return 2; }
    rom_len = (uint32_t)fread(rom, 1u, sizeof(rom), f); fclose(f);
    dir = argc > 2 ? argv[2] : NULL;

    console(); start();

    /* The very first start formats the archive. Nobody archives anything, and yet there is something to keep. */
    const uint32_t formatted = wait_s(45u);
    char path[40];
    static const char model[4][5] = { "TI92", "TI89", "T89T", "V200" };
    snprintf(path, sizeof(path), "/TI68K/SAVES/%s%04X.FLS", model[param(2) & 3u], (unsigned)(param(JES68K_TI_PARAM_FILE + 1u) & 0xFFFFu));
    const int32_t first = (int32_t)vb_card_get(path, got, sizeof(got));
    printf("first start: %u changes of blocks, %s has %d bytes\n", formatted, path, (int)first);
    assert(formatted > 0u && first > 0 && !bm.saves.dirty);

    /* 137 into the variable jes, and that into the archive */
    type("\n"); key(0x29u); type("137"); key(0x2Bu); type("jes\n"); (void)wait_s(2u);
    const uint32_t before = param(JES68K_TI_PARAM_COUNT);
    memcpy(old, got, sizeof(old));
    type("archive jes\n"); (void)wait_s(8u);
    const uint32_t changes = param(JES68K_TI_PARAM_COUNT) - before;
    (void)shown("1_archived");
    const int32_t second = vb_card_get(path, got, sizeof(got)); /* saved while the calculator goes on */
    assert(changes > 0u && !bm.saves.dirty && second >= first && memcmp(old, got, (size_t)first) != 0);
    to_menu();
    memcpy(kept, &vb_whole[JES68K_TI_FLASH_ADDR], FLASH);
    printf("archived: %u changes, now %d bytes\n", changes, (int)second);

    /* The console was off meanwhile */
    memset(&vb_whole[JES68K_TI_FLASH_ADDR], 0xA5, FLASH);
    start();
    assert(memcmp(kept, &vb_whole[JES68K_TI_FLASH_ADDR], FLASH) == 0);
    const uint32_t again = wait_s(45u);
    type("\n"); key(0x29u); type("jes\n"); (void)wait_s(2u);
    const uint64_t with = shown("2_after_restart");
    to_menu();

    /* The same without the card's file: there the name stands for nothing */
    console(); start(); (void)wait_s(45u);
    type("\n"); key(0x29u); type("jes\n"); (void)wait_s(2u);
    const uint64_t without = shown("3_without_file");
    printf("second start: %u changes of blocks\n", again);
    assert(with != without && again < formatted / 4u && vb.violations == 0u);
    printf("  [PASS] TI's software: what it archives is on the card and back after the next start, and it formats nothing again (%u pictures)\n", pictures);
    return 0;
}
