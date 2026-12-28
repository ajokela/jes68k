// The whole way of a Genesis game on the simulated board: boot menu from the SD card, the game into memory, the
// 68030 plays it on HDMI, the joypad moves it, Ctrl+Alt+Home brings the boot menu back, and the game starts again.
// Included by cosim/jes16_full_cosim.cpp when the FPGA is built with JES16_GENESIS.
#pragma once
extern "C" {
#include "jes16_bootmenu.h"
}

#include "dock_slot.h"

#define WANT(cond, ...) do { if (!(cond)) { \
        std::fprintf(stderr, "  [FAIL] Genesis: " __VA_ARGS__); \
        std::fprintf(stderr, "\n--- its console ---\n%s\n", strip_ansi(board.uart.rx_log).c_str()); \
        return 1; } } while (0)

// A cartridge with battery RAM whose background colour is the first byte of that RAM (its lowest 3 bits: how much red).
// RIGHT on the joypad writes the next pattern into all of it: byte i = first byte + 3 * i.
static std::vector<uint8_t> save_cartridge() {
    static const uint8_t code[] = {
        0x46, 0xFC, 0x27, 0x00,                                      //        move.w  #0x2700,%sr
        0x13, 0xFC, 0x00, 0x01, 0x00, 0xA1, 0x30, 0xF1,              //        move.b  #1,0xA130F1       battery RAM on
        0x43, 0xF9, 0x00, 0xC0, 0x00, 0x04,                          //        lea     0xC00004,%a1
        0x32, 0xBC, 0x80, 0x04, 0x32, 0xBC, 0x81, 0x44,              //        move.w  #0x8004,(%a1); #0x8144: picture on
        0x32, 0xBC, 0x87, 0x00, 0x32, 0xBC, 0x8C, 0x81,              //        move.w  #0x8700,(%a1); #0x8C81
        0x13, 0xFC, 0x00, 0x40, 0x00, 0xA1, 0x00, 0x09,              //        move.b  #0x40,0xA10009
        0x13, 0xFC, 0x00, 0x40, 0x00, 0xA1, 0x00, 0x03,              //        move.b  #0x40,0xA10003
        0x76, 0x00,                                                  //        moveq   #0,%d3
        0x41, 0xF9, 0x00, 0x20, 0x00, 0x01,                          // loop:  lea     0x200001,%a0
        0x10, 0x10, 0x72, 0x07, 0xC2, 0x00, 0xD2, 0x41,              //        move.b  (%a0),%d0; moveq #7,%d1; and.b %d0,%d1; add.w %d1,%d1
        0x22, 0xBC, 0xC0, 0x00, 0x00, 0x00, 0x33, 0x41, 0xFF, 0xFC,  //        move.l  #0xC0000000,(%a1); move.w %d1,-4(%a1)
        0x08, 0x39, 0x00, 0x03, 0x00, 0xA1, 0x00, 0x03,              //        btst    #3,0xA10003
        0x57, 0xC2, 0x18, 0x03, 0x16, 0x02, 0x4A, 0x02, 0x67, 0xD6,  //        seq     %d2; move.b %d3,%d4; move.b %d2,%d3; tst.b %d2; beq.s loop
        0x4A, 0x04, 0x66, 0xD2,                                      //        tst.b   %d4; bne.s loop
        0x52, 0x00, 0x32, 0x3C, 0x01, 0xFF,                          //        addq.b  #1,%d0; move.w #511,%d1
        0x10, 0x80, 0x56, 0x00, 0x54, 0x88, 0x51, 0xC9, 0xFF, 0xF8,  // fill:  move.b  %d0,(%a0); addq.b #3,%d0; addq.l #2,%a0; dbra %d1,fill
        0x60, 0xC0                                                   //        bra.s   loop
    };
    std::vector<uint8_t> rom(0x10000u, 0u);
    rom[2] = 0xFFu; rom[6] = 0x02u;                                  // stack 0x00FF0000, start 0x00000200
    std::memset(&rom[0x100], ' ', 0x100u);
    std::memcpy(&rom[0x100], "SEGA GENESIS", 12);
    std::memcpy(&rom[0x120], "BATTERY RAM TEST", 16);
    rom[0x18E] = 0x12u; rom[0x18F] = 0x34u;
    std::memcpy(&rom[0x1F0], "JUE", 3);
    std::memcpy(&rom[0x200], code, sizeof(code));
    return rom;
}
static void add_battery_ram(std::vector<uint8_t> &rom) {             // 512 bytes on the odd addresses from 0x200001
    const uint32_t last = (uint32_t)rom.size() - 1u;                 // the dock reads as much as the header says
    for (int i = 0; i < 4; i++) { rom[0x1A0 + i] = 0u; rom[0x1A4 + i] = (uint8_t)(last >> (24 - 8 * i)); }
    static const uint8_t ram[12] = { 'R', 'A', 0xF8, 0x20, 0x00, 0x20, 0x00, 0x01, 0x00, 0x20, 0x03, 0xFF };
    std::memcpy(&rom[0x1B0], ram, sizeof(ram));
}
// The save file as a PC would read it from the card; -1 = there is none, else the first byte, or -2 if the rest does not fit it
static int save_on_card(Jes16VirtualBoard &board, const char *path) {
    jes16_fat32_t fs; jes16_fat32_file_t f; uint8_t b[0x401];
    auto rd = [](void *c, uint32_t lba, uint8_t out[512]) {
        auto &img = ((Jes16VirtualBoard *)c)->sdcard.img;
        if ((lba + 1u) * 512u > img.size()) return -1;
        std::memcpy(out, &img[lba * 512u], 512u); return 0;
    };
    if (jes16_fat32_mount(&fs, rd, &board) != 0 || jes16_fat32_open(&fs, path, &f) != 0) return -1;
    if (jes16_fat32_read(&fs, &f, b, sizeof(b)) != 0x400) return -2;
    for (int i = 0; i < 0x400; i++) if (b[i] != ((i & 1) ? (uint8_t)(b[1] + 3 * (i / 2)) : 0xFFu)) return -2;
    return b[1];
}

static int genesis_mount(void *ctx, jes16_fat32_t *fs) {
    int rc = ((Jes16VirtualBoard *)ctx)->rp_sd_init();
    return rc ? rc : jes16_fat32_mount(fs, hal_sd_read_sector, ctx);
}

// game: cartridge file; pictures: list written by "test_core reference"; picture: where to put the last one
// Three parts that do not need each other, so they can run side by side: "saves" = battery RAM, "dock" = games from the
// cartridge dock, else the pictures and the menu. "game" = any cartridge file, from the dock, for four seconds
static int run_genesis(const char *game, const char *pictures, const char *picture) {
    const bool saves_only = picture && !std::strcmp(picture, "saves"), any_game = picture && !std::strcmp(picture, "game");
    const bool dock_only = any_game || (picture && !std::strcmp(picture, "dock"));
    if (saves_only || dock_only) picture = nullptr;
    auto t_start = std::chrono::steady_clock::now();
    Jes16VirtualBoard board;
    g_board = &board;
    g_prog_restarts = true;
    board.sized.reset(new M68030Pins<Vjes16_board_tb, Jes16VirtualBoard::Tick>(board.dut, { &board }));
    start_cpu_model();

    std::vector<uint8_t> rom, bit(16384u, 0xFFu);
    WANT(read_file_bytes(game, rom), "cannot read %s", game);
    std::vector<uint8_t> save = save_cartridge();
    add_battery_ram(save);
    if (!any_game) add_battery_ram(rom);                // the demo never uses it, but it is looked at all the time
    std::set<uint64_t> known[2];                        // the emulator's pictures without a button, and with RIGHT held down
    { std::ifstream f(pictures); int k; std::string h; while (f >> k >> h) known[k & 1].insert(std::stoull(h, nullptr, 16)); }
    WANT(known[0].size() > 5 && known[1].size() > 5, "no pictures to compare with in %s", pictures);
    bit[1] = 0x00u; bit[2] = 0xBDu; bit[3] = 0xB3u;
    const std::string cfg =
        "default=1\ntimeout=0\n"
        "[Boot monitor]\nmode=virt68k\noverlay=true\n"
        "[Demo cartridge]\nmode=genesis\nrom=/JES16/GAME.BIN\n"
        "[Battery RAM]\nmode=genesis\nrom=/JES16/SAVE.BIN\n";
    build_microsd_fat32(board.sdcard, {
        { "/JES16/BIT", "GENESIS BIT", bit },
        { "/JES16",     "GAME    BIN", any_game ? save : rom },
        { "/JES16",     "SAVE    BIN", save },
        { "/JES16",     "MENU    CFG", std::vector<uint8_t>(cfg.begin(), cfg.end()) },
    });
    board.scramble_memory();
    power_on(board);

    const jes16_ipc_hal_t ipc = { hal_ipc_cs, hal_ipc_txrx, &board };
    const jes16_sys_hal_t hal = {
        hal_sys_set_prog_n, hal_sys_get_init_n, hal_sys_get_done, hal_sys_sd_claim, hal_sys_sd_present, NULL, NULL,
        hal_sys_stream_sd_to_flash, hal_sys_usb_pwr, hal_sys_usb_fault_n, hal_sys_hub_rst_n, hal_sys_delay_ms
    };
    jes16_sys_state_t sys;
    jes16_sys_init(&sys, &hal);
    sys.fpga_configured = true;                         // the other board test covers loading the FPGA
    sys.active_mode     = JES16_MODE_SEGA_GENESIS;
    static jes16_menu_t menu;
    static jes16_bootmenu_t bm;
    bm = {};
    bm.menu = &menu; bm.sys = &sys; bm.hal = &hal; bm.ipc = &ipc; bm.mount = genesis_mount; bm.ctx = &board;
    bm.write_sector = hal_sd_write_sector;
    uint32_t now_ms = 1000u;                            // the RP2350B's clock; its waiting times are not simulated

    auto hash = [&]() { uint64_t h = 1469598103934665603ull; for (uint32_t p : board.screen) h = (h ^ (p & 0xFFFFFFu)) * 1099511628211ull; return h; };
    // The 68030 works until the last pixel of the next picture has left for the HDMI encoder
    auto next_picture = [&]() {
        for (bool top = false;;) {
            uint64_t t0 = board.ticks_50m;
            m68k_set_irq((~board.dut.cpu_ipl_n) & 7);
            int c = m68k_execute(1);
            while (board.ticks_50m - t0 < 2ull * c) board.tick_50m();
            if (board.dut.mon_hdmi_y < 100u) top = true;
            if (top && board.dut.mon_hdmi_y >= 480u) return;
        }
    };
    struct Seen { int same; std::set<uint64_t> shown; };
    auto play = [&](int count, const std::set<uint64_t> &list) {
        Seen s = { 0, {} };
        for (int i = 0; i < count; i++) { next_picture(); uint64_t h = hash(); if (list.count(h)) { s.same++; s.shown.insert(h); } }
        return s;
    };
    auto save_picture = [&](const char *name) {
        std::ofstream f(name, std::ios::binary);
        f << "P6\n640 480\n255\n";
        for (uint32_t p : board.screen) f.put((char)(p >> 16)).put((char)(p >> 8)).put((char)p);
    };
    // The menu on HDMI: light text on the dark background of the text screen, and the 68030 in reset
    auto menu_shows = [&]() {
        board.run_ticks(2u * 800u * 525u * 2u);
        uint32_t text = 0, dark = 0;
        for (uint32_t p : board.screen) { text += (p >> 8 & 0xFFu) > 100u; dark += (p & 0xFFFFFFu) == 0x0C1017u; }
        return board.dut.cpu_rst_n_pin == 0 && text > 2000u && dark > 200000u;
    };
    auto start_game = [&]() {
        jes16_bootmenu_action(&bm, now_ms, jes16_menu_handle_gamepad(&menu, JES16_PAD_START, 0u));
        if (bm.open || !board.dut.cpu_rst_n_pin) return false;
        m68k_pulse_reset();
        return true;
    };

    WANT(jes16_bootmenu_open(&bm, now_ms, false) == 0 && menu.count >= 3u, "no boot menu (%u entries)", menu.count);
    WANT(menu_shows(), "the boot menu is not on the screen");
    auto seconds = [&]() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count(); };

    // Beside the running game the firmware sends the joypad and looks after the battery RAM, as main_pico.c does
    static uint16_t pad, pad_sent;
    static const jes16_ipc_hal_t *link;
    static bool stop;
    pad = pad_sent = 0u; link = &ipc;
    bm.idle = [](void *) { if (pad != pad_sent) { pad_sent = pad; jes16_ipc_send_hid_input(link, pad, 0u, 0u, 0, 0); } };
    auto firmware = [&]() {
        while (!stop) {
            bm.idle(NULL);
            jes16_bootmenu_autosave(&bm, now_ms);
            now_ms += 50u;                              // its clock runs 100 times as fast as the board's
            board.run_ticks(25000u);
        }
    };
    auto firmware_on  = [&]() { stop = false; board.start_beside(firmware); };
    auto firmware_off = [&]() { stop = true; board.end_beside(); };

    if (!saves_only && !dock_only) {
    uint64_t t0 = board.ticks_50m;
    WANT(start_game(), "the boot menu could not start it: %s", menu.status_msg);
    double load_s = (board.ticks_50m - t0) / 50e6;
    firmware_on();
    Seen first = play(24, known[0]);
    firmware_off();
    WANT(bm.saves.active && !bm.saves.dirty && board.sdcard.cmd24_writes == 0u, "the battery RAM is not looked after, or something was saved that the game did not write");
    if (picture) save_picture(picture);
    WANT(first.same >= 18 && first.shown.size() >= 6u, "only %d of 24 pictures are the emulator's, %zu different ones", first.same, first.shown.size());

    // RIGHT on the joypad, as the RP2350B sends it: the picture must become one that only shows up with the button
    jes16_ipc_send_hid_input(&ipc, JES16_PAD_RIGHT, 0u, 0u, 0, 0);
    Seen moved = play(12, known[0]);
    WANT(moved.same < 6, "the joypad does nothing: %d of 12 pictures are as without a button", moved.same);

    WANT(board.loudest[0] < 40 && board.loudest[1] < 40, "sound before any button (%d, %d)", board.loudest[0], board.loudest[1]);
    jes16_ipc_send_hid_input(&ipc, JES16_PAD_A, 0u, 0u, 0, 0);
    for (int i = 0; i < 6; i++) next_picture();
    WANT(board.loudest[0] > 500 && board.loudest[1] > 500, "button A makes no sound at the pins of the sound chip (%d, %d)", board.loudest[0], board.loudest[1]);

    // Back to the menu while the game runs: Ctrl+Alt+Home, held for a second
    jes16_hotkey_t hk;
    jes16_hotkey_init(&hk);
    const uint8_t chord[8] = { 0x05u, 0u, 0x4Au, 0u, 0u, 0u, 0u, 0u };
    uint8_t passed[8];
    bool asked = false;
    for (int i = 0; i < 200 && !asked; i++) {
        now_ms += 10u;
        jes16_hotkey_filter_kbd(&hk, now_ms, chord, passed);
        asked = jes16_hotkey_poll(&hk, now_ms, false);
    }
    WANT(asked, "Ctrl+Alt+Home does not ask for the menu");
    WANT(jes16_bootmenu_open(&bm, now_ms, true) == 0, "the boot menu does not come back");
    WANT(menu_shows(), "the boot menu is not on the screen after the game");
    board.loudest[0] = board.loudest[1] = 0;
    board.run_ticks(500000u);
    WANT(board.loudest[0] < 40 && board.loudest[1] < 40, "the game can still be heard in the menu (%d, %d)", board.loudest[0], board.loudest[1]);
    WANT(menu.count >= 2u, "the SD card cannot be read after the game");
    if (picture) save_picture((std::string(picture) + ".menu.ppm").c_str());

    // And the game once more, from a fresh FPGA
    menu.selected = 1u;
    WANT(start_game(), "the boot menu could not start it again: %s", menu.status_msg);
    Seen again = play(16, known[0]);
    WANT(again.same >= 10 && again.shown.size() >= 4u, "second start: only %d of 16 pictures are the emulator's", again.same);
    WANT(board.sized->berrs == 0u, "%llu bus errors", (unsigned long long)board.sized->berrs);

    std::printf("  [PASS] Genesis on the board: boot menu on HDMI, %zu KB from the SD card in %.1f s of board time, %d of 24 pictures exactly the emulator's (%zu different),\n"
                "         joypad through the RP2350B, sound at the pins of the DAC, back to the boot menu with Ctrl+Alt+Home, second start %d of 16 (%.0fM ticks in %.0f s)\n",
                rom.size() / 1024u, load_s, first.same, first.shown.size(), again.same, board.ticks_50m / 1e6, seconds());
    return 0;
    }

    auto colour = [&]() -> int64_t { for (uint32_t p : board.screen) if (p != board.screen[0]) return -1; return board.screen[0] & 0xFFFFFFu; };
    const char *file = "/GENESIS/SAVES/BATT1234.SRM";
    auto press = [&]() { pad = JES16_PAD_RIGHT; next_picture(); next_picture(); pad = 0u; next_picture(); next_picture(); };

    // Cartridges: slot pins -> dock firmware -> USB -> console firmware -> FPGA -> SDRAM -> 68030
    if (dock_only) {
        auto wait_for_cartridge = [&](const char *title) {
            for (int i = 0; i < 4; i++) { now_ms += 1000u; jes16_bootmenu_poll(&bm, now_ms); }
            const jes16_menu_item_t &it = menu.items[menu.count - 1u];
            if (!it.from_dock || !std::strstr(it.args, title)) return false;
            menu.selected = menu.count - 1u;
            return !g_slot.level[DG64_PIN_CART_PWR_EN];
        };
        dock_plug_in();
        bm.dock = &DOCK_CABLE;
        now_ms += 2000u; jes16_bootmenu_poll(&bm, now_ms);
        WANT(!menu.items[menu.count - 1u].from_dock, "a cartridge in the menu although the dock is empty");
        g_slot.insert(rom);
        WANT(wait_for_cartridge(any_game ? "" : "DEMO"), "the cartridge does not show up in the menu, or the slot stays on: %s", menu.status_msg);
        const uint32_t before = g_slot.rom_reads;
        WANT(start_game(), "the cartridge does not start: %s", menu.status_msg);
        WANT(g_slot.rom_reads - before >= rom.size() / 2u && !g_slot.level[DG64_PIN_CART_PWR_EN], "the game does not come from the cartridge, or the slot stays on");
        g_slot.pull();                                  // it runs from SDRAM
        if (any_game) {
            const std::string title = menu.items[menu.selected].args;
            board.loudest[0] = board.loudest[1] = 0;
            firmware_on();
            Seen s = play(240, known[0]);
            firmware_off();
            save_picture((std::string(pictures) + ".ppm").c_str());
            WANT(g_slot.bad == 0u && board.sized->berrs == 0u, "%u accesses that cannot work on the real slot, %llu bus errors", g_slot.bad, (unsigned long long)board.sized->berrs);
            WANT(s.same >= 180 && s.shown.size() >= 6u, "%s: only %d of 240 pictures are the emulator's, %zu different ones", title.c_str(), s.same, s.shown.size());
            WANT(std::max(board.loudest[0], board.loudest[1]) > 500, "%s: no sound (%d, %d)", title.c_str(), board.loudest[0], board.loudest[1]);
            std::printf("  [PASS] Genesis on the board: \"%s\", %zu KB from the pins of the dock's slot: %d of 240 pictures exactly the emulator's (%zu different),\n"
                        "         sound at the pins of the DAC up to %d left, %d right (%.0fM ticks in %.0f s)\n",
                        title.c_str(), rom.size() / 1024u, s.same, s.shown.size(), board.loudest[0], board.loudest[1], board.ticks_50m / 1e6, seconds());
            return 0;
        }
        firmware_on();
        Seen shown = play(16, known[0]);
        firmware_off();
        WANT(shown.same >= 10 && shown.shown.size() >= 4u, "cartridge: only %d of 16 pictures are the emulator's", shown.same);

        // One with a saved game in its own RAM: that comes along, new saves go to the card, the cartridge is never written
        now_ms += 1000u;
        WANT(jes16_bootmenu_open(&bm, now_ms, true) == 0, "no boot menu after the first cartridge");
        for (int i = 0; i < 0x400; i++) g_slot.ram[i] = (uint8_t)(5 + 3 * (i / 2));
        uint8_t own[0x400]; std::memcpy(own, g_slot.ram, sizeof(own));
        g_slot.insert(save);
        WANT(wait_for_cartridge("BATTERY"), "the second cartridge does not show up in the menu: %s", menu.status_msg);
        WANT(start_game(), "the second cartridge does not start: %s", menu.status_msg);
        firmware_on();
        for (int i = 0; i < 3; i++) next_picture();
        const int64_t five = colour();
        press();
        const int64_t six = colour();
        for (int i = 0; i < 15 && save_on_card(board, file) != 6; i++) next_picture();
        firmware_off();
        WANT(five > 0 && six > five, "the saved game of the cartridge did not come along (colours %llX, %llX)", (long long)five, (long long)six);
        WANT(save_on_card(board, file) == 6, "the new save is not on the card (%d; %s)", save_on_card(board, file), menu.status_msg);
        now_ms += 1000u;
        WANT(jes16_bootmenu_open(&bm, now_ms, true) == 0 && wait_for_cartridge("BATTERY"), "the cartridge is gone from the menu: %s", menu.status_msg);
        board.scramble_memory();
        WANT(start_game(), "the cartridge does not start again: %s", menu.status_msg);
        for (int i = 0; i < 3; i++) next_picture();
        WANT(colour() == six, "the save on the card does not count over the cartridge's (colour %llX, not %llX)", (long long)colour(), (long long)six);
        WANT(g_slot.ram_writes == 0u && !std::memcmp(own, g_slot.ram, sizeof(own)), "the cartridge was written to (%u times)", g_slot.ram_writes);
        WANT(g_slot.bad == 0u && board.sized->berrs == 0u, "%u accesses that cannot work on the real slot, %llu bus errors", g_slot.bad, (unsigned long long)board.sized->berrs);
        std::printf("  [PASS] Genesis on the board: two cartridges from the pins of the dock's slot to the picture (%d of 16 pictures the emulator's), a cartridge's own save\n"
                    "         comes along, new ones go to the SD card, slot off while the game runs, cartridge never written (%.0fM ticks in %.0f s)\n",
                    shown.same, board.ticks_50m / 1e6, seconds());
        return 0;
    }

    // Battery RAM: the 68030 writes it, the firmware puts it on the card while the game goes on
    menu.selected = 2u;
    WANT(start_game(), "the battery RAM cartridge does not start: %s", menu.status_msg);
    firmware_on();
    for (int i = 0; i < 3; i++) next_picture();
    const int64_t empty = colour();
    WANT(empty >= 0x800000 && (empty & 0xFFFF) == 0, "empty battery RAM: the picture should be all red, not %llX", (long long)empty);
    press(); press();                                   // 0xFF -> 0 -> 1
    const int64_t one = colour();
    WANT(one > 0 && one < empty && (one & 0xFFFF) == 0, "the game does not write its battery RAM (colour %llX)", (long long)one);
    for (int i = 0; i < 15 && save_on_card(board, file) != 1; i++) next_picture();
    if (save_on_card(board, file) != 1) firmware_off();
    WANT(save_on_card(board, file) == 1, "the save did not get to the card while the game ran (%d, %u sectors written, active %d dirty %d at %u of %u, %s, again in %u ms; %s)",
         save_on_card(board, file), board.sdcard.cmd24_writes, bm.saves.active, bm.saves.dirty, bm.saves.pos, bm.saves.size, bm.saves.path, bm.saves.retry_ms, menu.status_msg);
    while (board.rp_sd_claimed) next_picture();
    WANT(board.dut.cpu_rst_n_pin == 1 && colour() == one, "the game was disturbed by the saving");
    firmware_off();                                     // -> 2, and to the menu before the look through the RAM has seen it
    for (uint16_t b : { (uint16_t)JES16_PAD_RIGHT, (uint16_t)0u }) { jes16_ipc_send_hid_input(&ipc, b, 0u, 0u, 0, 0); next_picture(); next_picture(); }
    const int64_t two = colour();
    WANT(save_on_card(board, file) == 1, "the card changed although nobody saved (%d)", save_on_card(board, file));
    now_ms += 1000u;
    WANT(jes16_bootmenu_open(&bm, now_ms, true) == 0, "no boot menu after the battery RAM test");
    WANT(two > one && save_on_card(board, file) == 2, "on the way to the menu it was not saved (%d)", save_on_card(board, file));
    board.scramble_memory();
    menu.selected = 2u;
    WANT(start_game(), "the battery RAM cartridge does not start again: %s", menu.status_msg);
    for (int i = 0; i < 3; i++) next_picture();
    WANT(colour() == two, "the save is not back: colour %llX, not %llX", (long long)colour(), (long long)two);
    WANT(board.sized->berrs == 0u, "%llu bus errors", (unsigned long long)board.sized->berrs);

    std::printf("  [PASS] Genesis on the board: battery RAM on the SD card while the game runs, on the way to the menu, and back after the next start (%.0fM ticks in %.0f s)\n",
                board.ticks_50m / 1e6, seconds());
    return 0;
}
#undef WANT
