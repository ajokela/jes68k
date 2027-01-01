// A Macintosh IIci on the simulated board: boot menu from the SD card, ROM and settings into memory, the 68030 runs it with its
// picture on HDMI, key and mouse through the RP2350B, its hard disk on the card, and the way back to the menu.
// Included by cosim/jes68k_full_cosim.cpp when the FPGA is built with JES68K_MAC.
#pragma once
#include "picture.h"
extern "C" {
#include "jes68k_bootmenu.h"
#include "jes68k_mac_boot.h"
}

#define WANT(cond, ...) do { if (!(cond)) { std::fprintf(stderr, "  [FAIL] Mac on the board: " __VA_ARGS__); std::fprintf(stderr, "\n"); save_picture("failed.ppm"); std::_Exit(1); } } while (0)

static void mac_ppm(const Jes68kVirtualBoard &board, const std::string &name) {
    std::ofstream f(name, std::ios::binary);
    f << "P6\n640 480\n255\n";
    for (uint32_t p : board.picture) f.put((char)(p >> 16)).put((char)(p >> 8)).put((char)p);
}
static int mac_mount(void *ctx, jes68k_fat32_t *fs) {
    int rc = ((Jes68kVirtualBoard *)ctx)->rp_sd_init();
    return rc ? rc : jes68k_fat32_mount(fs, hal_sd_read_sector, ctx);
}

// Our own test ROM, without Apple's software. folder: what cosim/mac/reference.cpp has written
static int run_mac_own(const std::string &folder) {
    auto t_start = std::chrono::steady_clock::now();
    static Jes68kVirtualBoard board;
    g_board = &board;
    auto save_picture = [&](const char *name) { mac_ppm(board, folder + "/board_" + name); };
    std::vector<uint8_t> rom, disk, settings;
    WANT(read_file_bytes((folder + "/own.rom").c_str(), rom) && read_file_bytes((folder + "/disk.img").c_str(), disk) && read_file_bytes((folder + "/settings.bin").c_str(), settings), "no files in %s", folder.c_str());
    uint64_t at_start = 0, typed = 0, moved = 0;
    { std::ifstream f(folder + "/pictures.txt"); f >> std::hex >> at_start >> typed >> moved; }
    WANT(moved != 0, "no pictures to compare with");

    std::vector<uint8_t> bit(16384u, 0xFFu);
    bit[1] = 0x00u; bit[2] = 0xBDu; bit[3] = 0xB3u;
    const std::string cfg = "default=1\ntimeout=0\n[Boot monitor]\nmode=virt68k\noverlay=true\n[Our own ROM]\nmode=mac\nrom=/MAC/OWN.ROM\ndisk=/MAC/MACHD0.IMG\n";
    build_microsd_fat32(board.sdcard, {
        { "/JES68K/BIT", "MAC68K  BIT", bit },
        { "/MAC",        "OWN     ROM", rom },
        { "/MAC",        "MACHD0  IMG", disk },
        { "/JES68K",     "MENU    CFG", std::vector<uint8_t>(cfg.begin(), cfg.end()) },
    });
    board.scramble_memory();
    power_on(board);

    static const jes68k_ipc_hal_t ipc = { hal_ipc_cs, hal_ipc_txrx, &board };
    const jes68k_sys_hal_t hal = {
        hal_sys_set_prog_n, hal_sys_get_init_n, hal_sys_get_done, hal_sys_sd_claim, hal_sys_sd_present, NULL, NULL,
        hal_sys_stream_sd_to_flash, hal_sys_usb_pwr, hal_sys_usb_fault_n, hal_sys_hub_rst_n, hal_sys_delay_ms
    };
    jes68k_sys_state_t sys;
    jes68k_sys_init(&sys, &hal);
    sys.fpga_configured = true;                         // the other board test covers loading the FPGA
    sys.active_mode     = JES68K_MODE_MAC_SYSTEM7;
    static jes68k_menu_t menu;
    static jes68k_bootmenu_t bm;
    bm = {};
    bm.menu = &menu; bm.sys = &sys; bm.hal = &hal; bm.ipc = &ipc; bm.mount = mac_mount; bm.ctx = &board;
    bm.write_sector = hal_sd_write_sector;
    uint32_t now_ms = 1000u;

    auto next_picture = [&]() { for (const uint64_t n = board.pictures; board.pictures == n;) board.cpu->run(); return mac_picture(board.picture.data()); };
    auto until = [&](uint64_t h, int limit) { for (int i = 0; i < limit; i++) if (next_picture() == h) return true; return false; };
    auto stays = [&](uint64_t h) { for (int i = 0; i < 5; i++) if (next_picture() != h) return false; return true; };
    auto menu_shows = [&]() {
        board.run_ticks(2u * 800u * 525u * 2u);
        uint32_t text = 0, dark = 0;
        for (uint32_t p : board.screen) { text += (p >> 8 & 0xFFu) > 100u; dark += (p & 0xFFFFFFu) == 0x0C1017u; }
        return board.dut.cpu_rst_n_pin == 0 && text > 2000u && dark > 200000u;
    };
    auto start = [&]() {
        menu.selected = 1u;
        jes68k_bootmenu_action(&bm, now_ms, JES68K_MENU_ACT_BOOT);
        return !bm.open && board.dut.cpu_rst_n_pin && board.cpu_starts();
    };
    WANT(jes68k_bootmenu_open(&bm, now_ms, false) == 0 && menu.count >= 2u, "no boot menu (%u entries)", menu.count);
    WANT(menu_shows(), "the boot menu is not on the screen");
    const uint64_t t0 = board.ticks_50m;
    WANT(start(), "the boot menu could not start it: %s", menu.status_msg);
    const double load_s = (board.ticks_50m - t0) / 50e6;
    for (uint32_t i = 0; i < 256u; i += 4u) WANT(board.sdram.peek_word(JES68K_MAC_SETTINGS_ADDR + i) == be32_r(&settings[i]), "setting %u is not what a new Mac has", i);

    WANT(until(at_start, 90) && stays(at_start), "its picture is not the emulator's");
    save_picture("start.ppm");
    jes68k_ipc_send_key(&ipc, 0x04u, true); for (int i = 0; i < 4; i++) next_picture(); jes68k_ipc_send_key(&ipc, 0x04u, false);
    WANT(until(typed, 30) && stays(typed), "after the key A its picture is not the emulator's");
    jes68k_ipc_send_mouse(&ipc, 40, 25, 0, 0u, 0u);
    WANT(until(moved, 30) && stays(moved), "after the mouse has moved its picture is not the emulator's");
    save_picture("moved.ppm");

    // Two sectors from its disk and back to another place, through the SCSI chip; the ROM leaves it alone by now
    jes68k_fat32_t fs; jes68k_fat32_file_t f; uint32_t first = 0, count = 0;
    auto rd_img = [](void *c, uint32_t lba, uint8_t out[512]) { std::memcpy(out, &((Jes68kVirtualBoard *)c)->sdcard.img[lba * 512u], 512u); return 0; };
    WANT(jes68k_fat32_mount(&fs, rd_img, &board) == 0 && jes68k_fat32_open(&fs, "/MAC/MACHD0.IMG", &f) == 0 && jes68k_fat32_in_one_piece(&fs, &f, &first, &count) == 0 && count == 2000u, "where is its disk?");
    const std::vector<uint8_t> card = board.sdcard.img;
    const uint32_t chip = 0x50F10000u, port = 0x50F06000u;
    auto rd = [&](uint32_t n) { return board.cpu_access(chip + n * 16u, 1, false, 0u) & 0xFFu; };
    auto wr = [&](uint32_t n, uint8_t v) { board.cpu_access(chip + n * 16u, 1, true, v); };
    auto phase = [&]() { for (int i = 0; i < 400000; i++) { const uint32_t s = rd(4); if (s & 0x20u) return (int)(s >> 2 & 7u); } return -1; };
    auto command = [&](uint8_t op, uint16_t lba) {
        wr(0, 0x81); wr(1, 5); wr(1, 1);
        for (uint8_t v : { op, (uint8_t)0, (uint8_t)0, (uint8_t)0, (uint8_t)(lba >> 8), (uint8_t)lba, (uint8_t)0, (uint8_t)0, (uint8_t)2, (uint8_t)0 }) { if (phase() != 2) return false; wr(0, v); wr(1, 0x11); wr(1, 1); }
        return true;
    };
    auto good = [&]() { if (phase() != 3 || rd(0) != 0u) return false; wr(1, 0x10); wr(1, 0); if (phase() != 7) return false; wr(1, 0x10); wr(1, 0); return true; };
    uint32_t data[256];
    WANT(command(0x28u, 1234u), "its disk takes no command");
    for (uint32_t i = 0; i < 256u; i++) { data[i] = board.cpu_access(port, 4, false, 0u); WANT(data[i] == be32_r(&disk[1234u * 512u + i * 4u]), "long %u from its disk is %08X", i, data[i]); }
    WANT(good(), "reading from its disk ends with an error");
    WANT(command(0x2Au, 1500u), "its disk takes no second command");
    for (uint32_t v : data) board.cpu_access(port, 4, true, ~v);
    WANT(good(), "writing to its disk ends with an error");
    for (size_t i = 0; i < card.size(); i++) {
        const size_t at = (first + 1500u) * 512ull;
        const uint8_t want = i >= at && i < at + 1024u ? (uint8_t)~disk[1234u * 512u + (i - at)] : card[i];
        WANT(board.sdcard.img[i] == want, "byte %zu of sector %zu on the card is wrong", i % 512u, i / 512u);
    }
    WANT(stays(moved), "the disk disturbs the picture");

    // The Mac changes a setting: the menu has to save it on the card, and the next start has to bring it back
    const uint8_t changed = settings[0x40] ^ 0x5Au;
    board.sdram.poke_bytes(JES68K_MAC_SETTINGS_ADDR + 0x40u, &changed, 1u);
    jes68k_hotkey_t hk;                                 // Ctrl+Alt+Home, held for a second
    jes68k_hotkey_init(&hk);
    const uint8_t chord[8] = { 0x05u, 0u, 0x4Au, 0u, 0u, 0u, 0u, 0u };
    uint8_t passed[8];
    bool asked = false;
    for (int i = 0; i < 200 && !asked; i++) { now_ms += 10u; jes68k_hotkey_filter_kbd(&hk, now_ms, chord, passed); asked = jes68k_hotkey_poll(&hk, now_ms, false); }
    WANT(asked && jes68k_bootmenu_open(&bm, now_ms, true) == 0, "Ctrl+Alt+Home does not bring the boot menu");
    WANT(menu_shows(), "the boot menu is not on the screen after the Mac");
    save_picture("menu.ppm");
    board.scramble_memory();
    WANT(start(), "the boot menu could not start it again: %s", menu.status_msg);
    WANT(board.sdram.peek_word(JES68K_MAC_SETTINGS_ADDR + 0x40u) >> 24 == changed, "the changed setting is lost: %08X", board.sdram.peek_word(JES68K_MAC_SETTINGS_ADDR + 0x40u));
    WANT(until(at_start, 90) && stays(at_start), "after the second start its picture is not the emulator's");
    WANT(board.cpu->count.berr == 0u, "%llu bus errors", (unsigned long long)board.cpu->count.berr);
    WANT(board.complaints() == 0u, "the board does not keep to the data sheets");
    std::printf("  [PASS] Mac on the board: boot menu on HDMI, our own ROM from the SD card in %.1f s of board time, its picture exactly the emulator's, also after\n"
                "         a key and a movement of the mouse, two sectors from its disk on the card and back, Ctrl+Alt+Home, second start with the changed setting (%.0fM ticks in %.0f s)\n",
                load_s, board.ticks_50m / 1e6, std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count());
    return 0;
}

// A whole card of tools/jes68k_sd_builder.py with somebody's own ROM and System 7: pictures go to the folder, for a look at them
static int run_mac_card(const char *card, int count, const std::string &folder) {
    static Jes68kVirtualBoard board;
    auto save_picture = [&](const char *name) { mac_ppm(board, folder + "/" + name); };
    uint32_t disk = 0, len = 0;
    const std::string trouble = start_from_card(board, card, "Macintosh", &disk, &len);
    WANT(trouble.empty(), "%s", trouble.c_str());
    const std::vector<uint8_t> before = board.sdcard.img;
    uint64_t last = 0; int same = 0;
    for (int i = 1; i <= count && !board.cpu_dead(); i++) {
        for (const uint64_t n = board.pictures; board.pictures == n && !board.cpu_dead();) board.cpu->run();
        const uint64_t h = mac_picture(board.picture.data());
        same = h == last ? same + 1 : 0; last = h;
        if (i % 60) continue;
        save_picture((std::to_string(i) + ".ppm").c_str());
        std::printf("picture %d: %u sectors read, %u written, PC %08X, the same for %d\n", i, board.sdcard.cmd17_reads, board.sdcard.cmd24_writes, m68k_get_reg(NULL, M68K_REG_PC), same); std::fflush(stdout);
    }
    save_picture("last.ppm");
    WANT(!board.cpu_dead(), "the 68030 has stopped");
    WANT(rest_of_card_is(board.sdcard.img, before, disk, len), "it wrote on the card outside its own disk");
    WANT(board.complaints() == 0u, "the board does not keep to the data sheets");
    std::printf("  [PASS] Mac on the board: %d pictures without a fault; look at the last one\n", count);
    return 0;
}
#undef WANT
