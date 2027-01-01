/*
 * A Macintosh IIci on the console: its ROM, hard disk, settings and date from the microSD card, and the settings back to it.
 * No Apple software is needed or included, the ROM here is made up.
 */
#include "virtual_board.h"
#include "jes68k_bootmenu.h"
#include "jes68k_mac_boot.h"
#include "jes68k_rtc.h"

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t           rom[JES68K_MAC_ROM_SIZE], disk[16u * 512u];
static jes68k_menu_t      menu;
static jes68k_sys_state_t sys;
static jes68k_bootmenu_t  bm;
static uint32_t          now;

static void on_leaving(void *ctx) { jes68k_bootmenu_leave_game((jes68k_bootmenu_t *)ctx, now); }
static void power_up(void) {
    memset(&sys, 0, sizeof(sys));
    jes68k_sys_init(&sys, &vb_hal);
    sys.active_mode = vb.running_mode;
    memset(&bm, 0, sizeof(bm));
    bm.menu = &menu; bm.sys = &sys; bm.hal = &vb_hal; bm.ipc = &vb_ipc;
    bm.mount = vb_mount;
    bm.write_sector = vb_card_write;
    sys.leaving = on_leaving; sys.leaving_ctx = &bm;
    now = 1000u;
}
static void console(void) {
    vb_reset(JES68K_MODE_NETBSD_VIRT68K);
    vb_large();
    power_up();
}
static void add(const char *dir, const char *name, const void *data, uint32_t len) { vb_card_add(dir, name, (const uint8_t *)data, len); }
static void to_menu(void) { vb_clear_screen(); assert(jes68k_bootmenu_open(&bm, now += 1u, true) == 0 && bm.open && vb.cpu_hold); }
static bool start(uint32_t entry) {
    vb_clear_screen();
    menu.selected = entry;
    jes68k_bootmenu_action(&bm, now += 1u, JES68K_MENU_ACT_BOOT);
    return !bm.open && !vb.cpu_hold && vb.running_mode == JES68K_MODE_MAC_SYSTEM7;
}
static void fails(uint32_t entry, const char *why) {
    const uint32_t before = vb.releases;
    assert(!start(entry) && bm.open && vb.cpu_hold && vb.releases == before);
    if (!vb_on_screen(why)) { printf("not on the screen: %s\n%s\n", why, vb.screen); assert(false); }
}

/* Its first long is the sum of all words after it */
static void make_rom(void) {
    for (uint32_t i = 0u; i < sizeof(rom); i++) rom[i] = (uint8_t)((i * 11u) ^ (i >> 7) ^ (i >> 13));
    rom[8] = 0x06u; rom[9] = 0x7Cu;
    memset(rom, 0, 4u);
    const uint32_t want = JES68K_MAC_ROM_IICI;
    uint32_t sum = 0u;
    for (uint32_t i = 4u; i < sizeof(rom); i += 2u) sum += (uint32_t)rom[i] << 8 | rom[i + 1u];
    for (uint32_t i = 0x100u; sum != want; i += 2u) { /* words at the front take up the difference */
        const uint32_t old = (uint32_t)rom[i] << 8 | rom[i + 1u], room = 0xFFFFu - old, need = want - sum, more = need < room ? need : room;
        assert(i < sizeof(rom));
        rom[i] = (uint8_t)((old + more) >> 8); rom[i + 1u] = (uint8_t)(old + more);
        sum += more;
    }
    for (uint32_t i = 0u; i < 4u; i++) rom[i] = (uint8_t)(want >> (24u - 8u * i));
}
static void make_disk(bool map, bool hfs) {
    for (uint32_t i = 0u; i < sizeof(disk); i++) disk[i] = (uint8_t)(i >> 3);
    memcpy(disk, map ? "ER" : "LK", 2u);
    memcpy(disk + 1024u, hfs ? "BD" : "xx", 2u);
}
static const uint8_t *settings(void) { return &vb_mac[JES68K_MAC_SETTINGS_ADDR - JES68K_MAC_ROM_ADDR]; }
static void mac_writes(uint32_t at, uint8_t v) { vb_mac[JES68K_MAC_SETTINGS_ADDR - JES68K_MAC_ROM_ADDR + at] = v; }

static void test_start(void) {
    console();
    make_disk(true, false);
    add("MAC        ", "IICI    ROM", rom, sizeof(rom));
    add("MAC        ", "MACHD0  IMG", disk, sizeof(disk));
    assert(jes68k_rtc_start(&vb_hal) == JES68K_RTC_OK);
    const jes68k_time_t t = { 1798602300u, -360 };                   /* 2026-12-29 21:45 in Chicago */
    assert(jes68k_rtc_set(&vb_hal, &t) == JES68K_RTC_OK);
    to_menu();
    assert(menu.count == 1u && menu.items[0].mode == JES68K_MODE_MAC_SYSTEM7); /* the ROM alone is enough for an entry; the disk is none */
    assert(start(0u));
    assert(memcmp(vb_mac, rom, sizeof(rom)) == 0);
    assert(vb.disk_start == vb_card_where("/MAC/MACHD0.IMG") && vb.disk_secs == sizeof(disk) / 512u);
    assert(!vb.overlay_en && vb.wrong == 0u && vb.violations == 0u);
    /* The Mac counts seconds since 1904, in local time */
    assert(vb.clocks == 1u && vb.clock_ns == 1798602300u - 21600u + 2082844800u);

    /* The clock is not set: no date, and the Mac starts all the same */
    console();
    add("MAC        ", "IICI    ROM", rom, sizeof(rom));
    to_menu();
    assert(start(0u) && vb.clocks == 0u);
    /* No disk in the folder: the Mac sees none, and never the whole card, where the boot menu's files are */
    assert(vb.disk_secs == 0u && vb.disk_sets == 1u);
    printf("  [PASS] Mac: ROM to 0x06000000, its disk file, date in seconds since 1904 local time; without a disk file it gets no disk\n");
}

static void test_menu_entry(void) {
    static const char cfg[] = "timeout=0\n[System 7]\nmode=mac\nrom=/APPLE/A.ROM\ndisk=/APPLE/HD.IMG\n[Another]\nmode=mac\nrom=/APPLE/A.ROM\nload_addr=0x1000\n"
                              "[Gone]\nmode=mac\nrom=/APPLE/A.ROM\ndisk=/APPLE/NO.IMG\n[Raw]\nmode=mac\nrom=/APPLE/A.ROM\ndisk=/APPLE/RAW.DSK\n"
                              "[Empty]\nmode=mac\nrom=/APPLE/A.ROM\ndisk=/APPLE/EMPTY.IMG\n[No ROM]\nmode=mac\n[Not there]\nmode=mac\nrom=/APPLE/B.ROM\n";
    console();
    add("JES68K     ", "MENU    CFG", cfg, (uint32_t)strlen(cfg));
    add("APPLE      ", "A       ROM", rom, sizeof(rom));
    make_disk(true, true);   add("APPLE      ", "HD      IMG", disk, sizeof(disk));
    make_disk(false, true);  add("APPLE      ", "RAW     DSK", disk, sizeof(disk));
    make_disk(false, false); add("APPLE      ", "EMPTY   IMG", disk, sizeof(disk));
    make_disk(true, false);  add("MAC        ", "MACHD0  IMG", disk, sizeof(disk));
    to_menu();
    assert(menu.count == 7u);
    assert(start(0u) && vb.disk_start == vb_card_where("/APPLE/HD.IMG"));
    to_menu();
    assert(start(1u) && vb.disk_start == vb_card_where("/MAC/MACHD0.IMG")); /* none named: the usual one */
    assert(memcmp(vb_mac, rom, sizeof(rom)) == 0);                          /* its place is fixed */
    to_menu();
    assert(start(4u) && vb.disk_start == vb_card_where("/APPLE/EMPTY.IMG")); /* a new disk, to be formatted */
    to_menu();
    fails(2u, "The file for its disk is not on the microSD card");
    fails(3u, "Its disk image has no partition map");
    fails(5u, "No ROM chosen: put your Mac IIci's in /MAC");
    fails(6u, "File not found on the microSD card");
    assert(vb.violations == 0u && vb.wrong == 0u);
    printf("  [PASS] Mac: entries of MENU.CFG, and what is wrong with a disk file is said in the menu\n");
}

static void test_roms(void) {
    static uint8_t other[JES68K_MAC_ROM_SIZE + 2u];
    const struct { const char *what; uint32_t len, at; uint8_t flip; } bad[] = {
        { "another Mac's", sizeof(rom), 3u, 0x01u }, { "damaged", sizeof(rom), 0x54321u, 0x10u }, { "damaged at the end", sizeof(rom), sizeof(rom) - 1u, 0x01u },
        { "cut off", sizeof(rom) - 512u, 0u, 0u }, { "too long", sizeof(rom) + 2u, 0u, 0u }, { "a few bytes", 6u, 0u, 0u } };
    for (uint32_t i = 0u; i < sizeof(bad) / sizeof(bad[0]); i++) {
        memset(other, 0, sizeof(other));
        memcpy(other, rom, sizeof(rom));
        other[bad[i].at] ^= bad[i].flip;
        console();
        add("MAC        ", "WRONG   ROM", other, bad[i].len);
        to_menu();
        fails(0u, "Not the ROM of a Macintosh IIci, or damaged");
    }
    /* Our own test ROM: 64 KB, and it says so */
    static uint8_t own[JES68K_MAC_OWN_SIZE];
    memset(own, 0x4Eu, sizeof(own));
    memcpy(own + JES68K_MAC_OWN_MARK_AT, JES68K_MAC_OWN_MARK, sizeof(JES68K_MAC_OWN_MARK) - 1u);
    console();
    add("MAC        ", "OWN     ROM", own, sizeof(own));
    to_menu();
    assert(start(0u) && memcmp(vb_mac, own, sizeof(own)) == 0 && vb.wrong == 0u);
    own[JES68K_MAC_OWN_MARK_AT] ^= 1u;
    console();
    add("MAC        ", "OWN     ROM", own, sizeof(own));
    to_menu();
    fails(0u, "Not the ROM of a Macintosh IIci, or damaged");
    /* Half of the memory does not answer */
    console();
    add("MAC        ", "IICI    ROM", rom, sizeof(rom));
    vb.stuck_low = 0x00040000u;
    to_menu();
    fails(0u, "SDRAM check failed");
    printf("  [PASS] Mac: only a whole IIci ROM or our own test ROM starts\n");
}

static void test_settings(void) {
    static const char cfg[] = "timeout=0\n[Mac]\nmode=mac\nrom=/MAC/IICI.ROM\n[NetBSD]\nmode=virt68k\nkernel=/JES68K/KERNEL.BIN\n";
    uint8_t first[JES68K_MAC_SETTINGS_SIZE], file[JES68K_MAC_SETTINGS_SIZE + 1u];
    console();
    add("JES68K     ", "MENU    CFG", cfg, (uint32_t)strlen(cfg));
    add("JES68K     ", "KERNEL  BIN", rom, 4096u);
    add("MAC        ", "IICI    ROM", rom, sizeof(rom));
    to_menu();
    assert(start(0u));
    /* A card without settings: the same ones every time, whatever was in the memory. 4 colors and so on are the Mac's own business. */
    memcpy(first, settings(), sizeof(first));
    uint32_t zeros = 0u;
    for (uint32_t i = 0u; i < sizeof(first); i++) zeros += first[i] == 0u;
    assert(zeros > 200u && first[0x00] == 0xA8u && first[0x10] == 0xA8u && first[0x13] == 0x22u && first[0x79] == 0x01u && first[0x8A] == 0x05u);

    /* Nothing changed: nothing is written. While the Mac runs, the card is the FPGA's, and nobody touches it. */
    for (uint32_t i = 0u; i < 500u; i++) jes68k_bootmenu_autosave(&bm, now += 10u);
    to_menu();
    assert(vb.card_writes == 0u && vb_card_get(JES68K_MAC_SETTINGS_FILE, file, sizeof(file)) == -1);

    /* The Mac changes two of them: they are in the file as soon as the menu is there, and back at the next start */
    assert(start(0u));
    mac_writes(0x08u, 0x77u); mac_writes(0xFFu, 0x12u);
    to_menu();
    assert(vb_card_get(JES68K_MAC_SETTINGS_FILE, file, sizeof(file)) == 256);
    assert(file[0x08] == 0x77u && file[0xFF] == 0x12u && file[0x13] == 0x22u && menu.count == 2u);
    memset(vb_mac, 0xA5, VB_MAC_BYTES);
    power_up();                                                     /* switched off and on */
    to_menu();
    const uint32_t writes = vb.card_writes;
    assert(start(0u) && settings()[0x08] == 0x77u && settings()[0xFF] == 0x12u && settings()[0x20] == 0u);
    to_menu();
    assert(vb.card_writes == writes);

    /* The reset button and another system's bitstream are ways out, too */
    assert(start(0u));
    mac_writes(0x20u, 0x01u);
    jes68k_bootmenu_leave_game(&bm, now);
    assert(vb.cpu_hold && vb_card_get(JES68K_MAC_SETTINGS_FILE, file, sizeof(file)) == 256 && file[0x20] == 0x01u);

    /* The card can't be written: said, and tried again with the next one */
    to_menu();
    assert(start(0u));
    mac_writes(0x21u, 0x02u);
    vb.card_locked = true;
    to_menu();
    assert(vb_on_screen("The Mac's settings are NOT saved"));
    memset(vb_mac, 0xA5, VB_MAC_BYTES);
    vb.card_locked = false;
    to_menu();
    assert(!vb_on_screen("NOT saved") && vb_card_get(JES68K_MAC_SETTINGS_FILE, file, sizeof(file)) == 256 && file[0x20] == 0x01u && file[0x21] == 0x02u);

    /* Or after another system */
    assert(start(0u));
    mac_writes(0x22u, 0x03u);
    vb.card_locked = true;
    to_menu();
    vb.card_locked = false;
    menu.selected = 1u;
    assert(menu.count == 2u);
    jes68k_bootmenu_action(&bm, now += 1u, JES68K_MENU_ACT_BOOT);
    assert(!bm.open && vb.running_mode == JES68K_MODE_NETBSD_VIRT68K);
    memset(vb_mac, 0x5A, VB_MAC_BYTES);
    to_menu();
    assert(vb_card_get(JES68K_MAC_SETTINGS_FILE, file, sizeof(file)) == 256 && file[0x22] == 0x03u && file[0x21] == 0x02u);

    /* A settings file of another size is not one: the first settings again */
    console();
    add("MAC        ", "IICI    ROM", rom, sizeof(rom));
    add("MAC        ", "SETTINGSPRM", disk, 100u);
    to_menu();
    assert(start(0u) && memcmp(settings(), first, sizeof(first)) == 0);

    /* Another system after the Mac: what it has in this memory is not the Mac's settings */
    console();
    add("MAC        ", "IICI    ROM", rom, sizeof(rom));
    add("NETBSD     ", "NETBSD  BIN", rom, 4096u);
    to_menu();
    assert(menu.count == 2u && menu.items[1].mode == JES68K_MODE_MAC_SYSTEM7 && start(1u));
    to_menu();
    menu.selected = 0u;
    jes68k_bootmenu_action(&bm, now += 1u, JES68K_MENU_ACT_BOOT);
    assert(!bm.open && vb.running_mode == JES68K_MODE_NETBSD_VIRT68K);
    memset(vb_mac, 0x5A, VB_MAC_BYTES);
    to_menu();
    assert(vb.card_writes == 0u && vb.violations == 0u);
    printf("  [PASS] Mac: its settings (volume, startup disk, colors) go to %s on the way to the menu and come back\n", JES68K_MAC_SETTINGS_FILE);
}

static void test_keys(void) {
    console();
    add("MAC        ", "IICI    ROM", rom, sizeof(rom));
    to_menu();
    assert(start(0u));
    vb.events = 0u;
    jes68k_ipc_send_key(&vb_ipc, 0x04u, true);                       /* A: a plain key event, the FPGA makes the Mac's out of it */
    assert(vb.events == 2u && vb.event[0] == ((1u << 28) | (30u << 16) | 1u));
    printf("  [PASS] Mac: keys go to the FPGA as they are\n");
}

int main(void) {
    printf("=== Macintosh IIci: from the microSD card and back ===\n");
    make_rom();
    test_start();
    test_menu_entry();
    test_roms();
    test_settings();
    test_keys();
    printf("=== ALL MACINTOSH TESTS PASSED ===\n");
    return 0;
}
