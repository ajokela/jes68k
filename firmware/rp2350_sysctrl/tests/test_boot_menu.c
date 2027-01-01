/*
 * Getting back to the boot menu from a running system, and what the menu does then:
 * jes68k_hotkey.c (which keys, how long, what the system gets to see), jes68k_bootmenu.c (open, no card, dock, start again)
 * and the Genesis part of jes68k_menu.c (ROM files from the microSD card).
 */
#include "jes68k_bootmenu.h"
#include "jes68k_cli.h"
#include "virtual_board.h"
#include "../../cart_dock_genesis/include/jecd_protocol.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ what a running system receives */
static jes68k_hotkey_t hk;
static jes68k_bt_t     bt;
static uint32_t       now;
static char           keys[256];  /* "+E0 -E0 ": key down / up, HID usage */
static char           typed[64];
static uint32_t       typed_len;
static uint16_t       pads[2];

static void on_tty(void *ctx, const uint8_t *data, size_t len) {
    (void)ctx;
    for (size_t i = 0; i < len && typed_len + 1u < sizeof(typed); i++) typed[typed_len++] = (char)data[i];
}
static void on_key(void *ctx, uint8_t code, uint8_t mods, bool down) {
    (void)ctx; (void)mods;
    size_t n = strlen(keys);
    snprintf(keys + n, sizeof(keys) - n, "%c%02X ", down ? '+' : '-', code);
}
static void on_pad(void *ctx, uint8_t player, uint16_t mask) { (void)ctx; pads[player] = mask; }
static void on_raw_pad(void *ctx, uint8_t player, uint16_t raw) { (void)ctx; jes68k_hotkey_pad(&hk, now, player, raw); }
static void on_filter(void *ctx, const uint8_t in[8], uint8_t out[8]) { (void)ctx; jes68k_hotkey_filter_kbd(&hk, now, in, out); }

static void new_input(void) {
    const jes68k_bt_sink_t sink = {
        .on_tty_bytes = on_tty, .on_hid_key = on_key, .on_gamepad_state = on_pad,
        .on_gamepad_raw = on_raw_pad, .filter_kbd = on_filter,
    };
    jes68k_bt_init(&bt, &sink);
    jes68k_hotkey_init(&hk);
    memset(keys, 0, sizeof(keys));
    memset(typed, 0, sizeof(typed));
    typed_len = 0u;
    now = 5000u;
}

static void kbd(uint8_t mods, uint8_t k1, uint8_t k2) {
    const uint8_t r[8] = { mods, 0u, k1, k2, 0u, 0u, 0u, 0u };
    (void)jes68k_bt_ingest_kbd_report(&bt, r);
}

/* As main_pico.c does it */
static bool wants_menu(uint32_t ms, bool button) {
    now += ms;
    bool fire = jes68k_hotkey_poll(&hk, now, button);
    if (fire) jes68k_bt_release_keys(&bt);
    return fire;
}

#define CTRL 0x01u
#define ALT  0x04u
#define HOME 0x4Au
#define KEY_A 0x04u

static void test_keyboard(void) {
    new_input();
    kbd(CTRL, 0u, 0u);
    kbd(CTRL | ALT, 0u, 0u);
    kbd(CTRL | ALT, HOME, 0u);
    assert(!wants_menu(999u, false));
    assert(strcmp(keys, "+E0 +E2 ") == 0);
    assert(wants_menu(1u, false));
    assert(strcmp(keys, "+E0 +E2 -E0 -E2 ") == 0 && typed_len == 0u); /* let go of, and Home never seen */
    /* Still held, then let go one by one: nothing more, and no second menu */
    assert(!wants_menu(3000u, false));
    kbd(CTRL | ALT, HOME, 0u);
    kbd(CTRL | ALT, 0u, 0u);
    kbd(ALT, 0u, 0u);
    kbd(0u, 0u, 0u);
    assert(strcmp(keys, "+E0 +E2 -E0 -E2 ") == 0 && typed_len == 0u);
    kbd(0u, KEY_A, 0u); /* the next key works again */
    assert(strcmp(keys, "+E0 +E2 -E0 -E2 +04 ") == 0 && strcmp(typed, "a") == 0);

    /* Too short: no menu, and Home does not reach the system, also not when Ctrl and Alt are up first */
    new_input();
    kbd(CTRL | ALT, HOME, 0u);
    assert(!wants_menu(900u, false));
    kbd(0u, HOME, 0u);
    assert(!wants_menu(5000u, false));
    kbd(0u, 0u, 0u);
    assert(strcmp(keys, "+E0 +E2 -E0 -E2 ") == 0 && typed_len == 0u);

    /* Home alone, and Ctrl+Alt with another key, belong to the system */
    kbd(0u, HOME, 0u);
    assert(!wants_menu(5000u, false));
    kbd(0u, 0u, 0u);
    kbd(CTRL | ALT, KEY_A, 0u);
    assert(!wants_menu(5000u, false));
    assert(strcmp(keys, "+E0 +E2 -E0 -E2 +4A -4A +E0 +E2 +04 ") == 0);

    /* Home first, then Ctrl+Alt (right-hand ones), with a key that is already down: all of them are let go of */
    new_input();
    kbd(0u, KEY_A, HOME);
    kbd(0x10u | 0x40u, KEY_A, HOME);
    assert(strcmp(keys, "+04 +4A -4A +E4 +E6 ") == 0);
    assert(wants_menu(1000u, false));
    assert(strcmp(keys, "+04 +4A -4A +E4 +E6 -04 -E4 -E6 ") == 0);

    /* The time starts again when the chord was broken */
    new_input();
    kbd(CTRL | ALT, HOME, 0u);
    assert(!wants_menu(800u, false));
    kbd(CTRL, HOME, 0u);
    kbd(CTRL | ALT, HOME, 0u);
    assert(!wants_menu(800u, false) && wants_menu(200u, false));
    printf("  [PASS] Ctrl+Alt+Home for 1 s opens the menu; Home stays hidden, Ctrl and Alt are let go of\n");
}

static void test_gamepads(void) {
    /* Decoders: Home/Guide of each profile */
    uint8_t xbox[16] = { 0, 0x80, 0, 0x80 }, ds4[10] = { 0x80, 0x80, 0x80, 0x80, 0x08 }, usb[6] = { 0x80, 0x80, 0x0F, 0, 0 };
    xbox[14] = 0x10u; ds4[6] = 0x01u; usb[4] = 0x10u;
    assert(jes68k_bt_decode_gamepad_report(JES68K_PAD_PROFILE_XBOX, xbox, sizeof(xbox)) == JES68K_PAD_HOME);
    assert(jes68k_bt_decode_gamepad_report(JES68K_PAD_PROFILE_DS4, ds4, sizeof(ds4)) == JES68K_PAD_HOME);
    assert(jes68k_bt_decode_gamepad_report(JES68K_PAD_PROFILE_GENERIC, usb, sizeof(usb)) == JES68K_PAD_HOME);

    /* Player 2, Home for 2 s; the system never sees the button */
    new_input();
    ds4[6] = 0u;
    (void)jes68k_bt_ingest_gamepad_report(&bt, 1u, JES68K_PAD_PROFILE_DS4, ds4, sizeof(ds4));
    ds4[6] = 0x01u;
    assert(jes68k_bt_ingest_gamepad_report(&bt, 1u, JES68K_PAD_PROFILE_DS4, ds4, sizeof(ds4)) == 0u);
    assert(pads[1] == 0u && bt.pad_state[1] == 0u);
    assert(!wants_menu(1999u, false) && wants_menu(1u, false));
    assert(!wants_menu(9000u, false)); /* once, until it was let go */
    ds4[6] = 0u;
    (void)jes68k_bt_ingest_gamepad_report(&bt, 1u, JES68K_PAD_PROFILE_DS4, ds4, sizeof(ds4));
    ds4[6] = 0x01u;
    (void)jes68k_bt_ingest_gamepad_report(&bt, 1u, JES68K_PAD_PROFILE_DS4, ds4, sizeof(ds4));
    assert(!wants_menu(1999u, false) && wants_menu(1u, false));

    /* Start + Mode on player 1; not with a third button, not when interrupted */
    new_input();
    jes68k_bt_set_gamepad_mask(&bt, 0u, 0u);
    jes68k_bt_set_gamepad_mask(&bt, 0u, JES68K_PAD_START);
    assert(!wants_menu(5000u, false));
    jes68k_bt_set_gamepad_mask(&bt, 0u, JES68K_PAD_START | JES68K_PAD_MODE | JES68K_PAD_A);
    assert(!wants_menu(5000u, false));
    jes68k_bt_set_gamepad_mask(&bt, 0u, JES68K_PAD_START | JES68K_PAD_MODE);
    assert(!wants_menu(1500u, false));
    jes68k_bt_set_gamepad_mask(&bt, 0u, JES68K_PAD_START);
    jes68k_bt_set_gamepad_mask(&bt, 0u, JES68K_PAD_START | JES68K_PAD_MODE);
    assert(!wants_menu(1999u, false) && wants_menu(1u, false));

    /* A pad that goes away while the button is down, and one that seems to hold the combination from the start */
    new_input();
    jes68k_bt_set_gamepad_mask(&bt, 0u, JES68K_PAD_START | JES68K_PAD_MODE);
    assert(!wants_menu(5000u, false));
    jes68k_bt_set_gamepad_mask(&bt, 0u, 0u);
    jes68k_bt_set_gamepad_mask(&bt, 0u, JES68K_PAD_HOME);
    assert(!wants_menu(1000u, false) && pads[0] == 0u);
    jes68k_bt_set_radio(&bt, false, false);
    assert(!wants_menu(5000u, false));
    printf("  [PASS] Home for 2 s, or Start+Mode, on either pad opens the menu; Home is never passed on\n");
}

static void test_button_and_cli(void) {
    new_input();
    assert(!wants_menu(100u, true));
    assert(wants_menu(30u, true) && !wants_menu(500u, true));  /* once for one press */
    assert(!wants_menu(1u, false) && !wants_menu(5u, true) && !wants_menu(500u, true)); /* contact bounce */
    assert(!wants_menu(1u, false) && !wants_menu(40u, false));
    assert(!wants_menu(1u, true) && wants_menu(30u, true));

    jes68k_sys_state_t st;
    char resp[640];
    vb_reset(JES68K_MODE_NETBSD_VIRT68K);
    jes68k_sys_init(&st, &vb_hal);
    assert(jes68k_cli_exec(&st, &vb_hal, "help", resp, sizeof(resp)) == 0 && strstr(resp, "  menu ") && strstr(resp, "unpair"));
    assert(!st.menu_requested);
    assert(jes68k_cli_exec(&st, &vb_hal, "menu", resp, sizeof(resp)) == 0 && st.menu_requested && strncmp(resp, "OK", 2) == 0);
    st.menu_requested = false;
    assert(jes68k_cli_exec(&st, &vb_hal, "menus", resp, sizeof(resp)) != 0 && !st.menu_requested);
    printf("  [PASS] SW_MODE (debounced, once per press) and the CLI command 'menu'\n");
}

/* ------------------------------------------------------------------ the menu itself */
static jes68k_menu_t      menu;
static jes68k_sys_state_t sys;
static jes68k_bootmenu_t  bm;

/* What main_pico.c does with keyboard and gamepads while the card is busy */
static uint32_t idle_at, idle_gap;
static void on_idle(void *ctx) {
    (void)ctx;
    uint32_t n = vb.card_reads + vb.card_writes - idle_at;
    if (n > idle_gap) idle_gap = n;
    idle_at = vb.card_reads + vb.card_writes;
}
static void on_leaving(void *ctx) { jes68k_bootmenu_leave_game((jes68k_bootmenu_t *)ctx, now); }

/* A system has been running for a while */
static void running(jes68k_mode_t mode) {
    static const uint8_t kernel[600] = { 0x11u, 0x22u, 0x33u, 0x44u };
    vb_reset(mode);
    vb_card_add("NETBSD     ", "KERNEL  BIN", kernel, sizeof(kernel));
    memset(&sys, 0, sizeof(sys));
    jes68k_sys_init(&sys, &vb_hal);
    sys.active_mode = mode;
    memset(&bm, 0, sizeof(bm));
    bm.menu = &menu; bm.sys = &sys; bm.hal = &vb_hal; bm.ipc = &vb_ipc;
    bm.mount = vb_mount;
    bm.write_sector = vb_card_write;
    bm.idle = on_idle;
    sys.leaving = on_leaving;
    sys.leaving_ctx = &bm;
    vb.low[0] = 0x11u; vb.low[1] = 0x22u; vb.low[2] = 0x33u; vb.low[3] = 0x44u;
    vb.pads[0] = 0x880u;
    now = 1000u;
}

static void wait_s(uint32_t s) {
    for (uint32_t i = 0; i < s * 20u; i++) { now += 50u; jes68k_bootmenu_poll(&bm, now); }
}

static void act(jes68k_menu_action_t a) { jes68k_bootmenu_action(&bm, now, a); }

static void test_open(void) {
    /* By hand: CPU held, no countdown, also not after a rescan */
    running(JES68K_MODE_NETBSD_VIRT68K);
    assert(jes68k_bootmenu_open(&bm, now, true) == 0);
    assert(bm.open && vb.cpu_hold && menu.count == 1u && !menu.countdown_active);
    assert(vb_on_screen("NetBSD: KERNEL.BIN") && !vb_on_screen("Auto-booting"));
    assert(vb.pads[0] == 0u);
    wait_s(20u);
    assert(bm.open && vb.cpu_hold && vb.releases == 0u);
    act(jes68k_menu_handle_byte(&menu, 'r'));
    wait_s(20u);
    assert(bm.open);

    /* The same system again: the FPGA starts from scratch, its flash is not written */
    act(jes68k_menu_handle_byte(&menu, '\r'));
    assert(!bm.open && !vb.cpu_hold && vb.configs == 1u && vb.flash_loads == 0u && vb_word(0u) == 0x11223344u);
    assert(vb.violations == 0u);

    /* At power-on the countdown runs and starts it */
    running(JES68K_MODE_NETBSD_VIRT68K);
    assert(jes68k_bootmenu_open(&bm, now, false) == 0);
    assert(menu.countdown_active && vb_on_screen("Auto-booting"));
    wait_s(6u);
    assert(!bm.open && !vb.cpu_hold && vb.configs == 0u && vb.violations == 0u);

    /* After power-on nobody knows what is in the flash: it was the Genesis yesterday */
    running(JES68K_MODE_SEGA_GENESIS);
    sys.active_mode  = JES68K_MODE_NETBSD_VIRT68K;
    sys.mode_unknown = true;
    assert(jes68k_bootmenu_open(&bm, now, false) == 0);
    wait_s(6u);
    assert(!bm.open && vb.running_mode == JES68K_MODE_NETBSD_VIRT68K && !sys.mode_unknown);
    printf("  [PASS] Menu by hand: CPU held, no countdown; the same system starts again cleanly\n");
}

static void test_foreign_bitstream(void) {
    running(JES68K_MODE_MAC_SYSTEM7);
    vb.foreign[JES68K_MODE_MAC_SYSTEM7] = true;
    assert(jes68k_bootmenu_open(&bm, now, true) == 0);
    assert(bm.open && vb.running_mode == JES68K_MODE_NETBSD_VIRT68K && vb.flash_loads == 1u);
    assert(vb_on_screen("NetBSD: KERNEL.BIN") && !menu.countdown_active && vb.violations == 0u);

    /* Starting one that does not answer is an error, and the menu is back */
    static const uint8_t rom[64] = { 1u };
    vb_card_add("MAC        ", "SYSTEM7 ROM", rom, sizeof(rom));
    act(JES68K_MENU_ACT_RESCAN);
    assert(menu.count == 2u);
    menu.selected = 1u;
    vb_clear_screen();
    act(JES68K_MENU_ACT_BOOT);
    assert(bm.open && vb.cpu_hold && vb.running_mode == JES68K_MODE_NETBSD_VIRT68K && vb_on_screen("does not answer"));

    /* No card to load anything from: no menu possible, and that is reported */
    running(JES68K_MODE_MAC_SYSTEM7);
    vb.foreign[JES68K_MODE_MAC_SYSTEM7] = true;
    vb.card_in = false;
    assert(jes68k_bootmenu_open(&bm, now, true) < 0 && !bm.open);
    printf("  [PASS] FPGA design without IPC: replaced with VIRT68K.BIT, and never taken for a start that worked\n");
}

static void test_no_card(void) {
    running(JES68K_MODE_NETBSD_VIRT68K);
    vb.card_in = false;
    assert(jes68k_bootmenu_open(&bm, now, true) == 0);
    assert(bm.open && vb.cpu_hold && menu.count == 0u && vb_on_screen("No microSD card"));
    act(jes68k_menu_handle_byte(&menu, '\r')); /* nothing to start */
    act(jes68k_menu_handle_byte(&menu, 'r'));
    assert(bm.open && vb.cpu_hold);
    vb_clear_screen();
    vb.card_in = true;
    jes68k_bootmenu_poll(&bm, now += 10u);
    vb.card_in = false;                       /* bounces */
    jes68k_bootmenu_poll(&bm, now += 10u);
    vb.card_in = true;
    wait_s(1u);
    assert(menu.count == 1u && vb_on_screen("NetBSD: KERNEL.BIN") && !menu.countdown_active);
    vb.card_unreadable = true;
    act(JES68K_MENU_ACT_RESCAN);
    assert(menu.count == 0u && vb_on_screen("not readable"));
    vb.card_unreadable = false;

    /* Pulled while the countdown runs */
    running(JES68K_MODE_NETBSD_VIRT68K);
    assert(jes68k_bootmenu_open(&bm, now, false) == 0);
    vb.card_in = false;
    wait_s(10u);
    assert(bm.open && vb.cpu_hold && vb_on_screen("No microSD card"));
    act(jes68k_menu_handle_byte(&menu, 'm')); /* the monitor needs no card */
    assert(!bm.open && !vb.cpu_hold && vb.overlay_en && vb.violations == 0u);
    printf("  [PASS] No card: said on the screen, list appears when one is put in; the monitor starts without one\n");
}

/* ------------------------------------------------------------------ Genesis files */
static uint8_t rom_raw[0xC000], rom_smd[512u + 0xC000];

static void make_rom(void) {
    for (uint32_t i = 0; i < sizeof(rom_raw); i++) rom_raw[i] = (uint8_t)((i * 5u) ^ (i >> 8));
    memset(rom_raw + 0x100, ' ', 0x100u);
    memcpy(rom_raw + 0x100, "SEGA GENESIS", 12);
    static const uint8_t ram[12] = { 'R', 'A', 0xF8, 0x20, 0x00, 0x20, 0x00, 0x01, 0x00, 0x20, 0x3F, 0xFF };
    memcpy(rom_raw + 0x1B0, ram, 12);
    rom_raw[0x1F0] = 'E';
    memset(rom_smd, 0, 512u);
    rom_smd[0] = 3u; rom_smd[8] = 0xAAu; rom_smd[9] = 0xBBu;
    for (uint32_t i = 0; i < sizeof(rom_raw); i++) {
        uint32_t block = i / 0x4000u, k = i % 0x4000u;
        rom_smd[512u + block * 0x4000u + k / 2u + ((k & 1u) ? 0u : 0x2000u)] = rom_raw[i];
    }
}

static void check_genesis(uint32_t size) {
    assert(!bm.open && vb.running_mode == JES68K_MODE_SEGA_GENESIS && vb.violations == 0u && vb.wrong == 0u);
    assert(memcmp(vb.low, rom_raw, size) == 0);
    for (uint32_t i = 0; i < JES68K_GEN_RAM_SIZE; i++) assert(vb.high[i] == 0xFFu);
    const uint32_t want[8] = { 0x4A47454Eu, 1u, size, 0x200001u, 0x203FFFu, 3u, 0u, 0u };
    for (uint32_t i = 0; i < 8u; i++) assert(vb_word(0x00810000u + 4u * i) == want[i]);
}

static void test_genesis_files(void) {
    static const char *names[4] = { "ONE     BIN", "TWO     GEN", "THREE   MD ", "FOUR    SMD" };
    make_rom();
    for (uint32_t n = 0; n < 4u; n++) {
        running(JES68K_MODE_NETBSD_VIRT68K);
        vb_card_clear();
        if (n == 3u) vb_card_add("GENESIS    ", names[n], rom_smd, sizeof(rom_smd));
        else         vb_card_add("GENESIS    ", names[n], rom_raw, sizeof(rom_raw) - n * 1022u);
        assert(jes68k_bootmenu_open(&bm, now, true) == 0 && menu.count == 1u && menu.items[0].mode == JES68K_MODE_SEGA_GENESIS);
        act(jes68k_menu_handle_byte(&menu, '1'));
        check_genesis(n == 3u ? sizeof(rom_raw) : (uint32_t)sizeof(rom_raw) - n * 1022u);
    }

    /* A menu entry without a file: nothing to run, so say so */
    static const char cfg[] = "[Sega Genesis]\nmode=genesis\n";
    running(JES68K_MODE_NETBSD_VIRT68K);
    vb_card_clear();
    vb_card_add("JES68K     ", "MENU    CFG", (const uint8_t *)cfg, sizeof(cfg) - 1u);
    assert(jes68k_bootmenu_open(&bm, now, true) == 0 && menu.count == 1u);
    act(JES68K_MENU_ACT_BOOT);
    assert(bm.open && vb.cpu_hold && vb.flash_loads == 0u && vb_on_screen("/GENESIS"));

    /* Bitstream file missing: the running one stays */
    running(JES68K_MODE_NETBSD_VIRT68K);
    vb_card_clear();
    vb_card_add("GENESIS    ", names[0], rom_raw, sizeof(rom_raw));
    vb.no_bitstream[JES68K_MODE_SEGA_GENESIS] = true;
    assert(jes68k_bootmenu_open(&bm, now, true) == 0);
    act(JES68K_MENU_ACT_BOOT);
    assert(bm.open && vb.cpu_hold && vb.configs == 0u && vb_on_screen("Bitstream file missing"));
    printf("  [PASS] Genesis files .BIN .GEN .MD .SMD from the card: same memory layout as from the dock\n");
}

/* ------------------------------------------------------------------ battery RAM */
#define SAVE "/GENESIS/SAVES/AGAM1234.SRM"
static uint8_t got[0x4000];

static void play_s(uint32_t s) {
    for (uint32_t i = 0; i < s * 1000u; i++) jes68k_bootmenu_autosave(&bm, now += 1u);
}
/* The game writes to its battery RAM, which sits on the odd bytes */
static void game_saves(uint8_t v) { for (uint32_t i = 1u; i < 0x4000u; i += 2u) vb.high[i] = (uint8_t)(v + i / 2u); }
static bool file_has(uint8_t v) {
    if (vb_card_get(SAVE, got, sizeof(got)) != 0x4000) return false;
    for (uint32_t i = 0; i < 0x4000u; i++) if (got[i] != ((i & 1u) ? (uint8_t)(v + i / 2u) : 0xFFu)) return false;
    return true;
}
static bool ram_has(uint8_t v) {
    for (uint32_t i = 0; i < 0x4000u; i++) if (vb.high[i] != ((i & 1u) ? (uint8_t)(v + i / 2u) : 0xFFu)) return false;
    return vb.high[0x4000] == 0xFFu;
}
static void card_with_game(void) {
    make_rom();
    memcpy(rom_raw + 0x120, " A GAME!", 8);
    rom_raw[0x18E] = 0x12u; rom_raw[0x18F] = 0x34u;
    running(JES68K_MODE_NETBSD_VIRT68K);
    vb_card_clear();
    vb_card_add("GENESIS    ", "ONE     BIN", rom_raw, sizeof(rom_raw));
}
static void start_it(void) {
    act(JES68K_MENU_ACT_BOOT);
    assert(!bm.open && !vb.cpu_hold && vb.running_mode == JES68K_MODE_SEGA_GENESIS);
}
static void to_menu(void) { assert(jes68k_bootmenu_open(&bm, now += 1u, true) == 0 && bm.open && vb.cpu_hold); }

static bool other_file_has(const char *path, uint8_t v) {
    if (vb_card_get(path, got, sizeof(got)) != 0x4000) return false;
    for (uint32_t i = 1u; i < 0x4000u; i += 2u) if (got[i] != (uint8_t)(v + i / 2u)) return false;
    return true;
}
/* The same save file, but not the one that this console has read or written */
static void another_card(uint8_t v) {
    uint32_t lba = vb_card_where(SAVE);
    uint8_t  sec[512];
    vb.sd_claimed = true;
    for (uint32_t off = 0u; off < 0x4000u; off += 512u) {
        for (uint32_t i = 0u; i < 512u; i++) sec[i] = ((off + i) & 1u) ? (uint8_t)(v + (off + i) / 2u) : 0xFFu;
        assert(vb_card_write(NULL, lba + off / 512u, sec) == 0);
    }
    vb.sd_claimed = false;
}

static int real_check(jes68k_mode_t mode) { return jes68k_bootmenu_check_bitstream(&bm, mode); }

/* 'mode x' without a usable file for x: the running system goes on as if nothing had been asked */
static void test_check_before_leaving(void) {
    char resp[640];
    jes68k_sys_hal_t hal = vb_hal;
    hal.validate_sd_bitstream = real_check;
    static const jes68k_mode_t from[] = { JES68K_MODE_SEGA_GENESIS, JES68K_MODE_TI68K_CAS, JES68K_MODE_NETBSD_VIRT68K };
    for (uint32_t i = 0u; i < 3u; i++) {
        running(from[i]);
        sys.mode_unknown = false;
        bm.open = false; vb.cpu_hold = false;
        const uint32_t holds = vb.holds;
        assert(jes68k_cli_exec(&sys, &hal, "mode mac", resp, sizeof(resp)) != 0);                                    /* no file */
        assert(vb.holds - holds == (i == 2u ? 1u : 0u) && !vb.cpu_hold && !vb.sd_claimed && vb.violations == 0u);    /* virt68k uses the card itself */
        vb.card_in = false;
        assert(jes68k_cli_exec(&sys, &hal, "mode mac", resp, sizeof(resp)) != 0 && !vb.cpu_hold);
    }
    printf("  [PASS] A system that cannot be started leaves the running one alone\n");
}

static void test_saves_beside_the_game(void) {
    /* A CLI command that does not load anything leaves the game alone: holding the CPU would start it again */
    char resp[640];
    card_with_game();
    to_menu(); start_it(); game_saves(1u);
    const uint32_t holds = vb.holds;
    assert(jes68k_cli_exec(&sys, &vb_hal, "mode snes", resp, sizeof(resp)) != 0);
    vb.no_bitstream[JES68K_MODE_TI68K_CAS] = true;
    assert(jes68k_cli_exec(&sys, &vb_hal, "  mode ti", resp, sizeof(resp)) != 0);
    assert(vb.holds == holds && !vb.cpu_hold);
    play_s(4u);
    assert(file_has(1u));
    /* One that does saves first */
    game_saves(2u);
    assert(jes68k_cli_exec(&sys, &vb_hal, "mode netbsd", resp, sizeof(resp)) == 0);
    assert(file_has(2u) && vb.running_mode == JES68K_MODE_NETBSD_VIRT68K && vb.violations == 0u);

    /* Keyboard and gamepads are served between any two sectors, and a well filled card is not searched from the front each time */
    card_with_game();
    vb_card_fill(600u);
    to_menu(); start_it(); game_saves(3u);
    idle_at = vb.card_reads + vb.card_writes; idle_gap = 0u;
    play_s(4u);
    assert(file_has(3u) && idle_gap >= 1u && idle_gap <= 4u);  /* 4: mounting */

    /* Another card with an older save of this game goes in: that one is not touched */
    another_card(100u);
    game_saves(4u); play_s(4u);
    assert(file_has(100u) && other_file_has("/GENESIS/SAVES/AGAM1234.NW1", 4u));
    game_saves(5u); play_s(4u);
    assert(file_has(100u) && other_file_has("/GENESIS/SAVES/AGAM1234.NW1", 5u));
    assert(vb_card_get("/GENESIS/SAVES/AGAM1234.NW2", got, 1u) < 0);
    vb_clear_screen(); to_menu();
    assert(vb_on_screen("Other save kept") && vb_on_screen("AGAM1234.NW1"));
    start_it(); assert(ram_has(100u));
    /* From here on it is the one we know */
    game_saves(6u); play_s(4u); assert(file_has(6u));
    /* The same as on the card already: nothing to write */
    another_card(7u); game_saves(7u);
    uint32_t writes = vb.card_writes; play_s(4u);
    assert(vb.card_writes == writes && file_has(7u) && !bm.saves.dirty);

    assert(vb.violations == 0u);
    printf("  [PASS] Saving beside the running game: controls served, a wrong command changes nothing, a save it does not know is kept\n");
}

/* An error can leave the old or the new copy behind without a name. That is harmless, but this card has only 0.5 MB. */
static void fresh_card(uint8_t v) { card_with_game(); to_menu(); start_it(); game_saves(v); play_s(4u); }

/* The card is pulled after any of the writes of a save, the game saves again meanwhile, and the card comes back; and any
 * single read goes wrong. The file has the latest afterwards, and there is none beside it that nobody would read. */
static void test_saves_at_every_step(void) {
    card_with_game();
    to_menu(); start_it(); game_saves(1u); play_s(4u);
    uint32_t n = vb.card_writes, reads = vb.card_reads;
    game_saves(2u); play_s(4u);
    const uint32_t all = vb.card_writes - n, all_reads = vb.card_reads - reads;
    assert(all > 32u && all < 250u && all_reads > 40u);
    uint8_t v = 3u;
    for (uint32_t i = 1u; i <= all; i++) {
        if (i % 16u == 0u) fresh_card((uint8_t)(v - 1u));
        game_saves(v); vb.pull_after = i; play_s(4u);
        assert(vb.pull_after == 0u && !vb.card_in);
        game_saves(++v); play_s(2u);
        vb.card_in = true; play_s(14u);
        assert(file_has(v) && !bm.saves.dirty && vb_card_get("/GENESIS/SAVES/AGAM1234.NW1", got, 1u) < 0);
        v++;
    }
    for (uint32_t i = 1u; i <= all_reads; i++) {
        if (i % 16u == 0u) fresh_card((uint8_t)(v - 1u));
        game_saves(v); vb.fail_read = i;
        while (vb.fail_read) play_s(1u);
        game_saves(++v); play_s(24u);
        assert(file_has(v) && !bm.saves.dirty && vb_card_get("/GENESIS/SAVES/AGAM1234.NW1", got, 1u) < 0);
        v++;
    }
    to_menu(); reads = vb.card_reads; start_it();
    const uint32_t start_reads = vb.card_reads - reads;
    uint32_t refused_starts = 0u;
    for (uint32_t i = start_reads - 50u; i <= start_reads; i++) {
        to_menu(); vb.fail_read = i;
        act(JES68K_MENU_ACT_BOOT);
        if (!bm.open) assert(ram_has((uint8_t)(v - 1u)));
        else refused_starts++;
        vb.fail_read = 0u;
    }
    assert(refused_starts > 10u && vb.violations == 0u);
    printf("  [PASS] Card pulled after each of the %u writes of a save, each of its %u reads failing once: the latest save is in the file\n", (unsigned)all, (unsigned)all_reads);
}

static void test_saves(void) {
    /* The game changes nothing: no file */
    card_with_game();
    to_menu(); start_it(); play_s(5u);
    to_menu();
    assert(vb.card_writes == 0u && vb_card_get(SAVE, got, 1u) < 0);

    /* It saves, and a few seconds later the console is switched off: the file is there */
    start_it(); game_saves(10u); play_s(4u);
    assert(file_has(10u) && !vb.cpu_hold && vb.releases == 2u);
    uint32_t writes = vb.card_writes;
    play_s(20u);
    assert(vb.card_writes == writes);                  /* once for one save */

    /* Never in the middle of saving: as long as it keeps writing, the file stays the old one */
    for (uint32_t i = 0; i < 20u; i++) { vb.high[1u + 2u * i] = 0x77u; play_s(1u); }
    assert(file_has(10u));
    game_saves(20u); play_s(4u);
    assert(file_has(20u));

    /* Straight to the menu after saving; the next start has it back before the CPU runs */
    game_saves(30u); to_menu();
    assert(file_has(30u) && !vb_on_screen("NOT"));
    start_it();
    assert(ram_has(30u) && vb.violations == 0u);
    writes = vb.card_writes; play_s(5u); to_menu();
    assert(vb.card_writes == writes);                  /* what came from the card need not go back */

    /* The card refuses: the menu says so, and tries again when a card is put in */
    start_it(); game_saves(40u); vb.card_locked = true; play_s(3u); vb_clear_screen(); to_menu();
    assert(file_has(30u) && vb_on_screen("NOT saved"));
    vb.card_in = false; wait_s(2u); vb.card_locked = false; vb.card_in = true; vb_clear_screen(); wait_s(2u);
    assert(file_has(40u) && !vb_on_screen("NOT saved") && menu.count == 1u);

    /* A save that can't be read must not be replaced by an empty one: the game does not start */
    vb.bad_lba = vb_card_where(SAVE) + 3u; vb_clear_screen();
    act(JES68K_MENU_ACT_BOOT);
    assert(bm.open && vb.cpu_hold && vb_on_screen("save on the microSD card is not readable"));
    vb.bad_lba = 0u; assert(file_has(40u));
    start_it(); assert(ram_has(40u));

    /* Card pulled while playing, then put in again; nothing on the way stops the game */
    vb.card_in = false; game_saves(50u); play_s(15u); assert(file_has(40u)); vb.card_in = true; play_s(12u); assert(file_has(50u));

    /* The FPGA stops answering: everything reads as FF then, and that is not a new save */
    start_it(); vb.foreign[JES68K_MODE_SEGA_GENESIS] = true; play_s(5u); assert(file_has(50u)); vb.foreign[JES68K_MODE_SEGA_GENESIS] = false;

    /* Front reset button right after saving */
    game_saves(60u); jes68k_bootmenu_leave_game(&bm, now += 1u); assert(file_has(60u));
    memset(vb.high, 0x31, 0x4000u); play_s(5u); assert(file_has(60u)); /* the memory is no longer the game's */
    game_saves(50u);

    /* Another system runs: the card is not ours, whatever is still in memory */
    to_menu();
    static const uint8_t kernel[600] = { 1u };
    vb_card_add("NETBSD     ", "KERNEL  BIN", kernel, sizeof(kernel));
    act(JES68K_MENU_ACT_RESCAN);
    for (menu.selected = 0u; menu.items[menu.selected].mode != JES68K_MODE_NETBSD_VIRT68K; menu.selected++) assert(menu.selected < menu.count);
    act(JES68K_MENU_ACT_BOOT);
    assert(!bm.open && vb.running_mode == JES68K_MODE_NETBSD_VIRT68K);
    writes = vb.card_writes; memset(vb.high, 0x31, 0x4000u); play_s(5u); to_menu();
    assert(vb.card_writes == writes && file_has(60u) && vb.violations == 0u);

    /* No battery RAM in the header */
    card_with_game();
    vb_card_clear(); rom_raw[0x1B0] = ' '; vb_card_add("GENESIS    ", "ONE     BIN", rom_raw, sizeof(rom_raw));
    to_menu(); start_it(); memset(vb.high, 0x31, 0x4000u); play_s(5u); to_menu();
    assert(vb.card_writes == 0u && vb.violations == 0u);
    printf("  [PASS] Battery RAM: on the card 1 s after the game has saved or when the menu opens, back before the next start, never lost to a bad card\n");
}

/* ------------------------------------------------------------------ dock entry */
static struct { bool connected, cart, answers; uint32_t starts, asked; } fake;

static uint8_t  f_out[1200];
static uint32_t f_len, f_pos;

static bool f_send(void *ctx, const uint8_t *d, uint32_t len) {
    (void)ctx; (void)len;
    if (!fake.connected) return false;
    if (!fake.answers) return true;
    fake.asked++;
    static uint8_t block[1024];
    const uint8_t pong[6] = { 3u, 'D', 'G', '6', '4', fake.cart ? 1u : 0u };
    uint16_t n = 0u;
    uint8_t  st = fake.cart ? 0u : 1u;
    if (d[4] == 1u) { memcpy(block, pong, 6u); n = 6u; st = 0u; }
    if (d[4] == 2u && fake.cart) { memset(block, 0, 52u); block[50] = 0xC0u; n = 52u; }
    if (d[4] == 3u && fake.cart) {
        uint32_t a = d[8] | ((uint32_t)d[9] << 8);
        n = (uint16_t)(d[12] | (d[13] << 8));
        memcpy(block, rom_raw + a, n);
    }
    if (d[4] == 4u) { n = (uint16_t)(d[12] | (d[13] << 8)); memset(block, 0xFF, n); }
    f_len = (uint32_t)jecd_encode_frame(d[4], st, block, n, f_out, sizeof(f_out));
    f_pos = 0u;
    return true;
}
static int f_receive(void *ctx, uint8_t *buf, uint32_t max, uint32_t timeout_ms) {
    (void)ctx; (void)timeout_ms;
    if (!fake.connected) return -1;
    uint32_t n = f_len - f_pos < max ? f_len - f_pos : max;
    memcpy(buf, f_out + f_pos, n);
    f_pos += n;
    return (int)n;
}

static void test_dock_entry(void) {
    static const jes68k_dock_io_t io = { .send = f_send, .receive = f_receive };
    memset(&fake, 0, sizeof(fake));
    fake.answers = true;
    make_rom();
    memcpy(rom_raw + 0x150, "A GAME IN THE DOCK", 18);
    rom_raw[0x1A4] = 0u; rom_raw[0x1A5] = 0u; rom_raw[0x1A6] = 0xBFu; rom_raw[0x1A7] = 0xFFu;
    memset(rom_raw + 0x1A0, 0, 4u);

    running(JES68K_MODE_NETBSD_VIRT68K);
    bm.dock = &io;
    assert(jes68k_bootmenu_open(&bm, now, true) == 0);
    wait_s(3u);
    assert(menu.count == 1u);
    fake.connected = true;
    wait_s(3u);
    assert(menu.count == 1u);
    vb_clear_screen();
    fake.cart = true;
    wait_s(3u);
    assert(menu.count == 2u && menu.items[1].from_dock && menu.selected == 0u);
    assert(vb_on_screen("Cartridge in dock") && vb_on_screen("A GAME IN THE DOCK"));

    /* It survives a rescan, goes with the cartridge, and comes back */
    act(JES68K_MENU_ACT_RESCAN);
    assert(menu.count == 2u && menu.items[1].from_dock);
    menu.selected = 1u;
    fake.cart = false;
    wait_s(2u);
    assert(menu.count == 1u && menu.selected == 0u);
    fake.cart = true;
    wait_s(3u);
    assert(menu.count == 2u);

    /* Without a microSD card too, once the Genesis bitstream is in the flash. Then start it. */
    vb_clear_screen();
    act(jes68k_menu_handle_byte(&menu, '2'));
    check_genesis(sizeof(rom_raw));
    assert(vb.flash_loads == 1u && vb_on_screen("100 %"));
    /* It gets the same save file as from the card, and the file counts, not what is in the cartridge */
    char name[40];
    memcpy(name, bm.saves.path, sizeof(name));
    game_saves(70u); play_s(4u); assert(vb_card_get(name, got, sizeof(got)) == 0x4000);
    assert(jes68k_bootmenu_open(&bm, now, true) == 0);
    wait_s(3u); menu.selected = menu.count - 1u;
    act(JES68K_MENU_ACT_BOOT);
    assert(!bm.open && ram_has(70u));
    vb.card_in = false;
    vb_clear_screen();
    assert(jes68k_bootmenu_open(&bm, now, true) == 0);
    wait_s(3u);
    assert(menu.count == 1u && menu.items[0].from_dock && vb_on_screen("No microSD card"));
    act(JES68K_MENU_ACT_BOOT);
    check_genesis(sizeof(rom_raw));

    /* Started without a card, and then one with an older save goes in: kept, the new one beside it */
    vb.card_in = true;
    game_saves(80u); play_s(4u);
    assert(vb_card_get(name, got, sizeof(got)) == 0x4000 && got[1] == 70u);
    memcpy(strrchr(name, '.'), ".NW1", 5u);
    assert(vb_card_get(name, got, sizeof(got)) == 0x4000 && got[1] == 80u);

    /* A card that can't be read at all does not stop a cartridge from being played */
    vb.card_unreadable = true;
    assert(jes68k_bootmenu_open(&bm, now, true) == 0);
    wait_s(3u);
    vb_clear_screen();
    menu.selected = menu.count - 1u;
    act(JES68K_MENU_ACT_BOOT);
    assert(!bm.open && vb_on_screen("microSD card not readable"));
    vb.card_unreadable = false;
    vb.card_in = false;

    /* A dock that stops answering does not block the menu, and the entry goes */
    assert(jes68k_bootmenu_open(&bm, now, true) == 0);
    wait_s(3u);
    fake.answers = false;
    wait_s(3u);
    assert(menu.count == 0u);

    /* The list is full: there is still room for the cartridge */
    fake.answers = true;
    running(JES68K_MODE_NETBSD_VIRT68K);
    char cfg[400] = "";
    for (uint32_t i = 0; i < 20u; i++) strcat(cfg, "[Entry]\nrom=/X/Y\n");
    vb_card_add("JES68K     ", "MENU    CFG", (const uint8_t *)cfg, (uint32_t)strlen(cfg));
    bm.dock = &io;
    assert(jes68k_bootmenu_open(&bm, now, true) == 0 && menu.count == JES68K_MENU_MAX_ITEMS);
    wait_s(3u);
    assert(menu.count == JES68K_MENU_MAX_ITEMS + 1u && menu.items[JES68K_MENU_MAX_ITEMS].from_dock);
    printf("  [PASS] Entry 'Cartridge in dock' comes and goes with the cartridge and starts it, also without a card\n");
}

int test_boot_menu_main(void) {
    test_keyboard();
    test_gamepads();
    test_button_and_cli();
    test_open();
    test_foreign_bitstream();
    test_no_card();
    test_genesis_files();
    test_saves_at_every_step();
    test_saves();
    test_check_before_leaving();
    test_saves_beside_the_game();
    test_dock_entry();
    printf("ALL BOOT MENU TESTS PASSED!\n");
    return 0;
}
