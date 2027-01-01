/*
 * The date in the boot menu: shown, set with keyboard and gamepad (jes68k_clock_edit.c), over the CLI, and handed to every
 * system right before its CPU is let go.
 */
#include "jes68k_bootmenu.h"
#include "jes68k_cli.h"
#include "jes68k_rtc.h"
#include "virtual_board.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define T_2026 1798602300u /* 2026-12-30 03:45:00 UTC, 21:45 the day before in Chicago */

static jes68k_menu_t      menu;
static jes68k_sys_state_t sys;
static jes68k_bootmenu_t  bm;
static uint32_t          now;

static const char cfg[] =
    "timeout=0\n"
    "[Linux]\nmode=virt68k\nkernel=/A/KERNEL.BIN\n"
    "[Windows]\nmode=virt68k\nkernel=/A/KERNEL.BIN\nclock=local\n"
    "[OpenBSD]\nmode=mvme147\nkernel=/A/KERNEL.BIN\nbootinfo=/A/ROM.BIN\nbootinfo_addr=0x8000\ndate_addr=0x97F0\n"
    "[Genesis]\nmode=genesis\nrom=/A/GAME.BIN\n";

static void start(void) {
    static uint8_t rom[0x1800], game[0x1000];
    memset(rom, 0x77, sizeof(rom));
    memcpy(game + 0x100, "SEGA MEGA DRIVE ", 16u);
    vb_reset(JES68K_MODE_NETBSD_VIRT68K);
    vb_card_add("JES68K     ", "MENU    CFG", (const uint8_t *)cfg, (uint32_t)strlen(cfg));
    vb_card_add("A          ", "KERNEL  BIN", rom, 600u);
    vb_card_add("A          ", "ROM     BIN", rom, sizeof(rom));
    vb_card_add("A          ", "GAME    BIN", game, sizeof(game));
    memset(&sys, 0, sizeof(sys));
    jes68k_sys_init(&sys, &vb_hal);
    memset(&bm, 0, sizeof(bm));
    bm.menu = &menu; bm.sys = &sys; bm.hal = &vb_hal; bm.ipc = &vb_ipc;
    bm.mount = vb_mount;
    now = 1000u;
    assert(jes68k_rtc_start(&vb_hal) == JES68K_RTC_OK);
}

static void set_clock(uint32_t utc, int16_t zone) {
    const jes68k_time_t t = { utc, zone };
    assert(jes68k_rtc_set(&vb_hal, &t) == JES68K_RTC_OK);
}

static void open_menu(void) { vb_clear_screen(); assert(jes68k_bootmenu_open(&bm, now += 1u, true) == 0 && bm.open); }
static void act(jes68k_menu_action_t a) { jes68k_bootmenu_action(&bm, now, a); }
static void key(const char *s) { for (; *s; s++) act(jes68k_menu_handle_byte(&menu, (uint8_t)*s)); }
static void pad(uint16_t mask) { act(jes68k_menu_handle_gamepad(&menu, mask, 0u)); }
static void wait_ms(uint32_t ms) { for (uint32_t i = 0; i < ms; i += 50u) { now += 50u; vrtc_pass(50u); jes68k_bootmenu_poll(&bm, now); } }

static jes68k_time_t chip(int want) {
    jes68k_time_t t = { 0u, 0 };
    assert(jes68k_rtc_get(&vb_hal, &t) == want);
    return t;
}

#define UP    "\x1B[A"
#define DOWN  "\x1B[B"
#define RIGHT "\x1B[C"
#define LEFT  "\x1B[D"

static void test_shown(void) {
    start();
    open_menu();
    assert(vb_on_screen("Clock: not set, press T"));
    set_clock(T_2026, -360);
    open_menu();
    assert(vb_on_screen("Clock: Tue 29 Dec 2026, 21:45 (UTC-06:00)"));

    /* It goes on: one line once a minute, not the whole screen, and nothing in between */
    vb_clear_screen();
    wait_ms(50000u);
    assert(vb.screen_len == 0u);
    wait_ms(12000u);
    assert(vb_on_screen("\x1B[4;1H") && vb_on_screen("21:46 (UTC-06:00)") && !vb_on_screen("\x1B[2J") && vb.screen_len < 120u);

    /* The battery switch is off, or there is no chip at all: said, and the menu works */
    vrtc.ram[0x37] &= 0xF3u;
    open_menu();
    assert(vb_on_screen("21:46 (UTC-06:00), lost when switched off"));
    vrtc.absent = true;
    open_menu();
    assert(vb_on_screen("Clock: its chip does not answer") && vb_on_screen("Linux"));
    key("t");
    assert(!menu.edit.open && vb_on_screen("Clock: its chip does not answer"));

    /* The longest list still fits on 30 lines of 80 characters: nothing scrolls away */
    char many[1200] = "timeout=9\n";
    for (uint32_t i = 0; i < 16u; i++) strcat(many, "[An entry with a name that is much too long]\nrom=/X/Y\n");
    start();
    vb_card_clear();
    vb_card_add("JES68K     ", "MENU    CFG", (const uint8_t *)many, (uint32_t)strlen(many));
    vb_clear_screen();
    assert(jes68k_bootmenu_open(&bm, now, false) == 0 && menu.count == 16u);
    jes68k_menu_set_dock_cart(&menu, "A CARTRIDGE WITH A VERY LONG NAME ON ITS LABEL, LONGER THAN THIS");
    vb_clear_screen();
    act(JES68K_MENU_ACT_REDRAW);
    uint32_t rows = 1u, col = 0u;
    for (const char *p = vb.screen; *p; p++) {
        if (*p == '\x1B') { while (*p && !strchr("mJHK", *p)) p++; continue; }
        if (*p == '\n') rows++;
        else if (*p == '\r') col = 0u;
        else { col++; assert(col <= 79u); }
    }
    assert(menu.count == 17u && rows <= 30u);

    /* The web page has no clock: its menu looks as before, because clicks on it count the rows. The first entry is in row 5. */
    menu.clock[0] = '\0';
    vb_clear_screen();
    jes68k_menu_render(&menu, &vb_ipc);
    const char *at = vb.screen;
    for (uint32_t r = 1u; r < 5u; r++) at = strchr(at, '\n') + 1;
    assert(strncmp(at, " \x1B[7m> [1]", 10u) == 0 && !vb_on_screen("T/X"));
    printf("  [PASS] The menu shows date and time, and says when they are not set or would be lost\n");
}

static void test_keyboard(void) {
    /* A new board: zone first, then the date typed, the time with the arrows. Enter = this minute begins now */
    start();
    open_menu();
    vb_clear_screen();
    key("t");
    assert(menu.edit.open && vb_on_screen("Set the clock"));
    key(DOWN DOWN DOWN DOWN DOWN DOWN);
    vb_clear_screen();
    key(RIGHT);
    assert(vb_on_screen("-06") && vb_on_screen("00"));
    key(RIGHT "2026" "12" "29");
    vb_clear_screen();
    key("21" "44" UP);
    assert(vb_on_screen("Tuesday"));
    vrtc_pass(777u);
    vb_clear_screen();
    key("\r");
    jes68k_time_t t = chip(JES68K_RTC_OK);
    assert(!menu.edit.open && t.utc == T_2026 && t.zone == -360 && vrtc.part_ms == 0u);
    assert(vb_on_screen("Clock: Tue 29 Dec 2026, 21:45 (UTC-06:00)") && vb_on_screen("Linux"));

    /* Summer time: only the zone changes. The time on the screen follows, and the seconds are not touched. */
    vrtc_pass(30500u);
    key("T" UP);
    vb_clear_screen();
    key(RIGHT);
    assert(vb_on_screen("22") && vb_on_screen("-05"));
    vrtc_pass(100u);
    key("\r");
    t = chip(JES68K_RTC_OK);
    assert(t.utc == T_2026 + 30u && t.zone == -300 && vrtc.part_ms == 600u);

    /* Back without a change, three ways */
    static const char *const back[] = { "t", "\x7F", "\x08" };
    for (uint32_t i = 0; i < 3u; i++) {
        key("t" RIGHT RIGHT "2050");
        vb_clear_screen();
        key(back[i]);
        t = chip(JES68K_RTC_OK);
        assert(!menu.edit.open && bm.open && t.utc == T_2026 + 30u && vb_on_screen("Linux") && vb_on_screen("22:45 (UTC-05:00)"));
    }

    /* What can't be: the 31st of a shorter month, hour 77, month 0, year 3 */
    static const struct { const char *typed; uint32_t utc; } odd[] = {
        { "2027" "02" "31" "10" "00", 1803808800u },   /* 28 Feb 2027 10:00 */
        { "2028" "02" "31" "10" "00", 1835431200u },   /* 29 Feb 2028 10:00 */
        { "2027" "00" "00" "77" "88", 1798847940u },   /* 1 Jan 2027 23:59 */
        { "3" RIGHT "01" "01" "00" "00", 1704067200u },/* the first year that can be set: 2024 */
        { "9999" "12" "31" "23" "59", 4102444740u },   /* and the last: 2099 */
    };
    set_clock(T_2026, 0);
    for (uint32_t i = 0; i < sizeof(odd) / sizeof(odd[0]); i++) {
        key("t" RIGHT RIGHT);
        key(odd[i].typed);
        key("\r");
        assert(chip(JES68K_RTC_OK).utc == odd[i].utc);
    }

    key("t" RIGHT RIGHT "2027" "02");
    vb_clear_screen();
    key("31");                                      /* put right on the screen at once, not only when it is saved */
    assert(vb_on_screen("28") && !vb_on_screen("31") && vb_on_screen("Sunday"));
    key("t");

    /* The arrows go round, and the zone stops at its ends */
    set_clock(1798761540u, 0); /* 31 Dec 2026 23:59 */
    key("t" RIGHT RIGHT RIGHT UP RIGHT UP RIGHT UP RIGHT UP "\r");
    assert(chip(JES68K_RTC_OK).utc == 1767225600u); /* 1 Jan 2026 00:00 */
    key("t" LEFT DOWN DOWN "\r");                  /* left of the first field is the last one */
    assert(chip(JES68K_RTC_OK).utc == 1767225600u + 58u * 60u);
    key("t"); for (uint32_t i = 0; i < 30u; i++) key(UP); key("\r");
    assert(chip(JES68K_RTC_OK).zone == JES68K_ZONE_MAX);
    key("t"); for (uint32_t i = 0; i < 40u; i++) key(DOWN); key(RIGHT UP UP "\r");
    assert(chip(JES68K_RTC_OK).zone == JES68K_ZONE_MIN + 30);
    assert(vb.violations == 0u);
    printf("  [PASS] Setting it with a keyboard: typed or with the arrows, nothing impossible gets through\n");
}

static void test_gamepad(void) {
    /* No microSD card in the slot, so no list either */
    start();
    vb.card_in = false;
    open_menu();
    assert(menu.count == 0u);
    vb_clear_screen();
    pad(JES68K_PAD_X);
    assert(menu.edit.open && vb_on_screen("Set the clock"));
    pad(JES68K_PAD_DOWN); pad(JES68K_PAD_RIGHT); pad(JES68K_PAD_UP); pad(JES68K_PAD_LEFT);
    pad(JES68K_PAD_RIGHT); pad(JES68K_PAD_RIGHT); pad(JES68K_PAD_UP);
    pad(JES68K_PAD_START);
    jes68k_time_t t = chip(JES68K_RTC_OK);
    jes68k_date_t d;
    jes68k_date_from_unix(jes68k_time_local(&t), &d);
    assert(!menu.edit.open && t.zone == -45 && d.month == 1u && d.day == 1u && d.year == 2028u);
    pad(JES68K_PAD_X); pad(JES68K_PAD_UP);
    vb_clear_screen();
    pad(JES68K_PAD_A);
    assert(!menu.edit.open && chip(JES68K_RTC_OK).zone == -45 && vb_on_screen("No microSD card"));

    /* With a list the same buttons still choose and start */
    vb.card_in = true;
    wait_ms(1000u);
    assert(menu.count == 4u && menu.selected == 0u);
    pad(JES68K_PAD_DOWN);
    assert(menu.selected == 1u);
    printf("  [PASS] Setting it with a gamepad, also without a microSD card\n");
}

/* The menu does things by itself while somebody sets the clock */
static uint32_t dock_asked;
static bool d_send(void *ctx, const uint8_t *d, uint32_t len) { (void)ctx; (void)d; (void)len; dock_asked++; return true; }
static int  d_receive(void *ctx, uint8_t *buf, uint32_t max, uint32_t timeout_ms) { (void)ctx; (void)buf; (void)max; (void)timeout_ms; return 0; }

static void test_interrupted(void) {
    static const jes68k_dock_io_t io = { .send = d_send, .receive = d_receive };
    start();
    set_clock(T_2026, 0);
    bm.dock = &io;
    open_menu();
    key("t" RIGHT RIGHT "2030");
    vb_clear_screen();
    wait_ms(130000u);
    assert(dock_asked > 0u && menu.edit.open && vb.screen_len == 0u);   /* no clock line in the middle of it */
    jes68k_menu_set_dock_cart(&menu, "A GAME");                          /* the list changes behind it */
    act(JES68K_MENU_ACT_REDRAW);
    assert(menu.edit.open && vb_on_screen("Set the clock") && !vb_on_screen("A GAME"));
    key("\r");
    jes68k_date_t d;
    jes68k_date_from_unix(chip(JES68K_RTC_OK).utc, &d);
    assert(d.year == 2030u && d.month == 12u && d.day == 30u);

    /* The card goes: the list is read again, and nothing half set is written */
    key("t" RIGHT RIGHT "2040");
    vb.card_in = false;
    vb_clear_screen();
    wait_ms(1000u);
    assert(!menu.edit.open && vb_on_screen("No microSD card"));
    key("\r");
    jes68k_date_from_unix(chip(JES68K_RTC_OK).utc, &d);
    assert(d.year == 2030u);

    /* The chip goes away between opening and saving */
    vb.card_in = true;
    wait_ms(1000u);
    key("t");
    vrtc.absent = true;
    key("\r");
    assert(!menu.edit.open && vb_on_screen("Clock: its chip does not answer"));
    printf("  [PASS] Dock, card and a chip that goes away do not get in the way\n");
}

static void boot(uint32_t entry) {
    open_menu();
    menu.selected = entry;
    vb.clocks = 0u;
    act(JES68K_MENU_ACT_BOOT);
    assert(!bm.open && !vb.cpu_hold && vb.violations == 0u);
}

static void test_handed_over(void) {
    const uint64_t s = 1000000000u;
    start();
    set_clock(T_2026, -360);
    boot(0u);
    assert(vb.clocks == 1u && vb.clock_ns / s - T_2026 < 3u);

    /* Loading takes a while: the date is that of the end */
    uint32_t loaded = vb.flash_loads;
    vb.flash_mode = JES68K_MODE_SEGA_GENESIS; sys.active_mode = JES68K_MODE_SEGA_GENESIS;
    boot(0u);
    assert(vb.flash_loads == loaded + 1u);
    assert(vb.clocks == 1u && vb.clock_ns / s == chip(JES68K_RTC_OK).utc && vb.now_ms == vb.clock_ms);

    /* Windows keeps local time, as on every PC */
    boot(1u);
    assert(vb.clocks == 1u && vb.clock_ns / s == chip(JES68K_RTC_OK).utc - 21600u);

    /* OpenBSD's ROM takes it from its settings memory: seconds, minutes, hours, weekday, day, month, year */
    set_clock(1835438399u, 60); /* Tue 29 Feb 2028 11:59:59 UTC */
    boot(2u);
    static const uint8_t bcd[8] = { 0x59, 0x59, 0x11, 0x03, 0x29, 0x02, 0x28, 0x00 };
    assert(vb.clocks == 0u);
    for (uint32_t i = 0; i < 8u; i++) assert(vb_byte(0x97F0u + i) == bcd[i]);
    assert(vb_byte(0x97EFu) == 0x77u && vb_byte(0x97F8u) == 0x77u);

    /* A console has no clock. The monitor has the same FPGA design as Linux. */
    boot(3u);
    assert(vb.clocks == 0u);
    open_menu();
    vb.clocks = 0u;
    key("m");
    assert(!bm.open && vb.clocks == 1u);

    /* Not set, or no chip: everything starts as it did before there was a clock */
    for (uint32_t i = 0; i < 2u; i++) {
        start();
        vrtc.absent = i == 1u;
        boot(0u);
        assert(vb.clocks == 0u);
        boot(2u);
        assert(vb_byte(0x97F0u) == 0x77u);
    }
    printf("  [PASS] Every system gets the date right before it starts: UTC, local time for Windows, BCD for OpenBSD\n");
}

static char resp[640];
static int cli(const char *line) { memset(resp, 0, sizeof(resp)); return jes68k_cli_exec_ext(&sys, &vb_hal, NULL, line, resp, sizeof(resp)); }

static void test_cli(void) {
    start();
    assert(cli("help") == 0 && strstr(resp, "clock"));
    assert(cli("clock") == 0 && strstr(resp, "not set"));
    assert(cli("clock 2026-12-29 21:45 -06:00") == 0 && strstr(resp, "2026-12-29 21:45:00 UTC-06:00"));
    jes68k_time_t t = chip(JES68K_RTC_OK);
    assert(t.utc == T_2026 && t.zone == -360);
    vrtc_pass(7000u);
    assert(cli("  clock  ") == 0 && strstr(resp, "2026-12-29 21:45:07 UTC-06:00") && strstr(resp, "battery switch on"));
    assert(cli("clock 2026-12-29 22:00:30") == 0);                      /* the zone stays */
    t = chip(JES68K_RTC_OK);
    assert(t.utc == T_2026 + 930u && t.zone == -360);
    assert(cli("clock 2027-01-01 05:30 +5:30") == 0 && chip(JES68K_RTC_OK).utc == 1798761600u && chip(JES68K_RTC_OK).zone == 330);
    static const char *const bad[] = {
        "clock 2027-02-29 10:00", "clock 2027-13-01 10:00", "clock 2027-01-01 24:00", "clock 2027-01-01 10:60", "clock 2027-01-01 10:00:60",
        "clock 1999-01-01 10:00", "clock 2100-01-01 10:00", "clock 2027-01-01", "clock now", "clock 2027-01-01 10:00 +15:00",
        "clock 2027-01-01 10:00 +05:20", "clock 2027-01-01 10:00 6", "clock 2027-01-01 10:00 -6:00 x", "clock 2027-01-01 10:00x", "clock 2027-1-0 10:00",
    };
    for (uint32_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) assert(cli(bad[i]) < 0 && strstr(resp, "ERR") && chip(JES68K_RTC_OK).utc == 1798761600u);
    vrtc.ram[0x37] &= 0xF3u;
    assert(cli("clock") == 0 && strstr(resp, "battery switch OFF"));
    vrtc.absent = true;
    assert(cli("clock") < 0 && strstr(resp, "does not answer") && cli("clock 2027-01-01 10:00") < 0);
    printf("  [PASS] CLI command 'clock'\n");
}

int test_clock_menu_main(void) {
    test_shown();
    test_keyboard();
    test_gamepad();
    test_interrupted();
    test_handed_over();
    test_cli();
    printf("ALL CLOCK MENU TESTS PASSED!\n");
    return 0;
}
