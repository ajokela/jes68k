// The whole way of a TI calculator on the simulated board: boot menu from the SD card, the software into memory, the
// 68030 runs it with its picture on HDMI, keys through the RP2350B, archived variables to the card and back.
// Included by cosim/jes16_full_cosim.cpp when the FPGA is built with JES16_TI68K.
#pragma once
#include "picture.h"
extern "C" {
#include "jes16_bootmenu.h"
#include "jes16_ti68k_rom.h"
}

#define WANT(cond, ...) do { if (!(cond)) { \
        std::fprintf(stderr, "  [FAIL] TI calculator: " __VA_ARGS__); \
        std::fprintf(stderr, "\n--- its console ---\n%s\n", strip_ansi(board.uart.rx_log).c_str()); \
        std::_Exit(1); } } while (0)                                   /* the firmware may still be working beside it */

// A TI-89 program that fills the screen with the first 32 bits of the flash block at 0x300000. The key 1 erases that block
// and writes new ones, next_archived(), into its first 256 bytes.
static uint32_t next_archived(uint32_t v) {
    if (v == 0xFFFFFFFFu) v = 0x0F33550Fu;
    v = (v << 3) | (v >> 29);
    return (v << 16) | (v >> 16);
}
static std::vector<uint8_t> archive_program() {                      // as one of TI's upgrade files (.89u)
    static const uint8_t code[] = {
        0x46, 0xFC, 0x27, 0x00,                                      //        move.w  #0x2700,%sr
        0x41, 0xFA, 0x00, 0x12, 0x43, 0xF8, 0x10, 0x00,              //        lea     work(%pc),%a0; lea 0x1000,%a1
        0x72, 0x3F, 0x22, 0xD8, 0x51, 0xC9, 0xFF, 0xFC,              //        moveq   #63,%d1; copy: move.l (%a0)+,(%a1)+; dbra %d1,copy
        0x4E, 0xF8, 0x10, 0x00,                                      //        jmp     0x1000        flash memory cannot be read while it is written
        0x45, 0xF9, 0x00, 0x30, 0x00, 0x00,                          // work:  lea     0x300000,%a2
        0x20, 0x12, 0x41, 0xF8, 0x4C, 0x00,                          // main:  move.l  (%a2),%d0; lea 0x4C00,%a0
        0x32, 0x3C, 0x03, 0xBF, 0x20, 0xC0, 0x51, 0xC9, 0xFF, 0xFC,  //        move.w  #959,%d1; fill: move.l %d0,(%a0)+; dbra %d1,fill
        0x33, 0xFC, 0xFF, 0xEF, 0x00, 0x60, 0x00, 0x18,              //        move.w  #0xFFEF,0x600018
        0x72, 0x28, 0x51, 0xC9, 0xFF, 0xFE,                          // key:   moveq   #40,%d1; wait: dbra %d1,wait
        0x08, 0x39, 0x00, 0x01, 0x00, 0x60, 0x00, 0x1B, 0x66, 0xF0,  //        btst    #1,0x60001B; bne.s key
        0x08, 0x39, 0x00, 0x01, 0x00, 0x60, 0x00, 0x1B, 0x67, 0xF6,  // up:    btst    #1,0x60001B; beq.s up
        0x26, 0x00, 0x52, 0x80, 0x66, 0x06,                          //        move.l  %d0,%d3; addq.l #1,%d0; bne.s 1f
        0x26, 0x3C, 0x0F, 0x33, 0x55, 0x0F, 0xE7, 0x9B,              //        move.l  #0x0F33550F,%d3; 1: rol.l #3,%d3
        0x34, 0xBC, 0x20, 0x20, 0x34, 0xBC, 0xD0, 0xD0, 0x61, 0x18,  //        move.w  #0x2020,(%a2); move.w #0xD0D0,(%a2); bsr.s ready
        0x20, 0x4A, 0x72, 0x7F,                                      //        move.l  %a2,%a0; moveq #127,%d1
        0x30, 0xBC, 0x10, 0x10, 0x30, 0xC3, 0x61, 0x0C, 0x48, 0x43,  // write: move.w  #0x1010,(%a0); move.w %d3,(%a0)+; bsr.s ready; swap %d3
        0x51, 0xC9, 0xFF, 0xF4, 0x34, 0xBC, 0xFF, 0xFF, 0x60, 0x9E,  //        dbra    %d1,write; move.w #0xFFFF,(%a2); bra.s main
        0x08, 0x2A, 0x00, 0x07, 0x00, 0x01, 0x67, 0xF8, 0x4E, 0x75   // ready: btst    #7,1(%a2); beq.s ready; rts
    };
    const uint32_t size = 0x2000u;
    std::vector<uint8_t> f(78u + size, 0u);
    std::memcpy(&f[0], "**TIFL**", 8);
    f[48] = 0x98u; f[49] = 0x23u; f[74] = (uint8_t)size; f[75] = (uint8_t)(size >> 8);
    uint8_t *os = &f[78];
    os[0] = 0x80u; os[1] = 0x0Fu;
    static const uint8_t vectors[12] = { 0xCC, 0xCC, 0xCC, 0xCC, 0x00, 0x00, 0x4C, 0x00, 0x00, 0x21, 0x22, 0x00 }; // stack 0x4C00, start 0x212200
    std::memcpy(&os[0x84], vectors, sizeof(vectors));
    std::memcpy(&os[0x200], code, sizeof(code));
    return f;
}
static int write_archive_program(const char *name) {
    const std::vector<uint8_t> f = archive_program();
    std::ofstream o(name, std::ios::binary);
    return o.write((const char *)f.data(), (std::streamsize)f.size()).flush() ? 0 : 1;
}

// The archive as a PC would read it from the card: its first 32 bits; 0 = there is no such file, 1 = the rest is not right
static uint32_t archive_on_card(Jes16VirtualBoard &board, const char *path) {
    jes16_fat32_t fs; jes16_fat32_file_t f;
    static uint8_t b[5u * 512u + 1u];                   // front, two sectors of bits, the only one with something in it, check
    auto rd = [](void *c, uint32_t lba, uint8_t out[512]) {
        auto &img = ((Jes16VirtualBoard *)c)->sdcard.img;
        if ((lba + 1u) * 512u > img.size()) return -1;
        std::memcpy(out, &img[lba * 512u], 512u); return 0;
    };
    if (jes16_fat32_mount(&fs, rd, &board) != 0 || jes16_fat32_open(&fs, path, &f) != 0) return 0u;
    if (jes16_fat32_read(&fs, &f, b, sizeof(b)) != 5 * 512) return 1u;
    const uint8_t *d = b + 3u * 512u;
    for (uint32_t i = 0u; i < 512u; i++) if (d[i] != (i < 256u ? d[i & 3u] : 0xFFu)) return 1u;
    return (uint32_t)d[0] << 24 | (uint32_t)d[1] << 16 | (uint32_t)d[2] << 8 | d[3];
}

static int ti_mount(void *ctx, jes16_fat32_t *fs) {
    int rc = ((Jes16VirtualBoard *)ctx)->rp_sd_init();
    return rc ? rc : jes16_fat32_mount(fs, hal_sd_read_sector, ctx);
}

// what: "own" = our program, pictures and keys; "archive" = the program above; "rom" = any calculator software, named by
// keyed: does it run for as many pictures as there are in the list?
// known, keyed: "test_core reference" without any key, and with the key 1 at picture 40 ("archive": at 100 and 200)
static int run_ti(const char *what, const char *known_file, const char *keyed_file, const char *picture) {
    const bool own = !std::strcmp(what, "own"), any = !std::strcmp(what, "rom");
    std::vector<uint8_t> software = archive_program();
    if (any && !read_file_bytes(keyed_file, software)) { std::fprintf(stderr, "cannot read %s\n", keyed_file); return 1; }
    auto t_start = std::chrono::steady_clock::now();
    static Jes16VirtualBoard board;
    g_board = &board;
    g_prog_restarts = true;
    board.sized.reset(new M68030Pins<Vjes16_board_tb, Jes16VirtualBoard::Tick>(board.dut, { &board }));
    start_cpu_model();
    auto seconds = [&]() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count(); };

    std::vector<uint64_t> known, keyed;                 // the emulator's pictures
    auto list = [](const char *name, std::vector<uint64_t> &v) { std::ifstream f(name); size_t i; std::string h; while (f >> i >> h) v.push_back(std::stoull(h, nullptr, 16)); };
    list(known_file, known); if (!any) list(keyed_file, keyed);
    WANT(known.size() >= 60u && (any || keyed.size() >= (own ? 100u : 280u)), "no pictures to compare with in %s or %s", known_file, keyed_file);
    std::vector<uint8_t> bit(16384u, 0xFFu);
    bit[1] = 0x00u; bit[2] = 0xBDu; bit[3] = 0xB3u;
    const std::string cfg =
        "default=1\ntimeout=0\n"
        "[Boot monitor]\nmode=virt68k\noverlay=true\n"
        "[Our own program]\nmode=ti68k\nrom=/JES16/OWN.ROM\n"
        "[Archive]\nmode=ti68k\nrom=/JES16/ARCHIVE.89U\n";
    if (any) { board.sdcard.img.resize(6u << 20); board.sdcard.total_sectors = (6u << 20) / 512u; }
    build_microsd_fat32(board.sdcard, {
        { "/JES16/BIT", "TI68K   BIT", bit },
        { "/JES16",     "OWN     ROM", std::vector<uint8_t>(JES16_TI68K_BUILTIN_ROM, JES16_TI68K_BUILTIN_ROM + sizeof(JES16_TI68K_BUILTIN_ROM)) },
        { "/JES16",     "ARCHIVE 89U", software },
        { "/JES16",     "MENU    CFG", std::vector<uint8_t>(cfg.begin(), cfg.end()) },
    });
    // the firmware makes no directories itself unless it has something to save
    board.scramble_memory();
    power_on(board);

    static const jes16_ipc_hal_t ipc = { hal_ipc_cs, hal_ipc_txrx, &board };
    const jes16_sys_hal_t hal = {
        hal_sys_set_prog_n, hal_sys_get_init_n, hal_sys_get_done, hal_sys_sd_claim, hal_sys_sd_present, NULL, NULL,
        hal_sys_stream_sd_to_flash, hal_sys_usb_pwr, hal_sys_usb_fault_n, hal_sys_hub_rst_n, hal_sys_delay_ms
    };
    jes16_sys_state_t sys;
    jes16_sys_init(&sys, &hal);
    sys.fpga_configured = true;                         // the other board test covers loading the FPGA
    sys.active_mode     = JES16_MODE_TI68K_CAS;
    static jes16_menu_t menu;
    static jes16_bootmenu_t bm;
    bm = {};
    bm.menu = &menu; bm.sys = &sys; bm.hal = &hal; bm.ipc = &ipc; bm.mount = ti_mount; bm.ctx = &board;
    bm.write_sector = hal_sd_write_sector;
    uint32_t now_ms = 1000u;                            // the RP2350B's clock; its waiting times are not simulated

    // The 68030 works until the next picture has left for the HDMI encoder. The board counts them: a calculator that waits
    // for a key sleeps, and that is one access to the bus that can take longer than a picture.
    auto next_picture = [&]() {
        for (const uint64_t n = board.pictures; board.pictures == n;) {
            uint64_t t0 = board.ticks_50m;
            m68k_set_irq((~board.dut.cpu_ipl_n) & 7);
            int c = m68k_execute(1);
            while (board.ticks_50m - t0 < 2ull * c) board.tick_50m();
        }
        return ti_picture(board.picture.data(), own);
    };
    struct Seen { int same; std::set<uint64_t> shown; };
    auto play = [&](int count, const std::set<uint64_t> &of) {
        Seen s = { 0, {} };
        for (int i = 0; i < count; i++) {
            uint64_t h = next_picture();
            if (of.count(h)) { s.same++; s.shown.insert(h); }
            if (i % 50 == 0 && std::getenv("VERBOSE")) std::fprintf(stderr, "picture %d: %d the same, %zu different, %.0f s, %.0fM ticks\n", i, s.same, s.shown.size(), seconds(), board.ticks_50m / 1e6);
        }
        return s;
    };
    auto until = [&](uint64_t h, int limit) { for (int i = 0; i < limit; i++) if (next_picture() == h) return true; return false; };
    auto save_picture = [&](const std::string &name) {
        std::ofstream f(name, std::ios::binary);
        f << "P6\n640 480\n255\n";
        for (uint32_t p : board.picture) f.put((char)(p >> 16)).put((char)(p >> 8)).put((char)p);
    };
    auto menu_shows = [&]() {
        board.run_ticks(2u * 800u * 525u * 2u);
        uint32_t text = 0, dark = 0;
        for (uint32_t p : board.screen) { text += (p >> 8 & 0xFFu) > 100u; dark += (p & 0xFFFFFFu) == 0x0C1017u; }
        return board.dut.cpu_rst_n_pin == 0 && text > 2000u && dark > 200000u;
    };
    auto start = [&]() {
        menu.selected = own ? 1u : 2u;
        jes16_bootmenu_action(&bm, now_ms, JES16_MENU_ACT_BOOT);
        if (bm.open || !board.dut.cpu_rst_n_pin) return false;
        m68k_pulse_reset();
        return true;
    };
    // Beside the running calculator the firmware sends the keys and looks after the archive, as main_pico.c does
    static bool stop, key, key_sent;
    key = key_sent = false;
    bm.idle = [](void *) { if (key != key_sent) { key_sent = key; jes16_ti_input_key(&bm.ti, &ipc, 0x1Eu, 0u, key); } }; // HID usage of the key 1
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
    auto back_to_menu = [&]() {                         // Ctrl+Alt+Home, held for a second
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
        return asked && jes16_bootmenu_open(&bm, now_ms, true) == 0;
    };

    WANT(jes16_bootmenu_open(&bm, now_ms, false) == 0 && menu.count >= 3u, "no boot menu (%u entries)", menu.count);
    WANT(menu_shows(), "the boot menu is not on the screen");
    uint64_t t0 = board.ticks_50m;
    WANT(start(), "the boot menu could not start it: %s", menu.status_msg);
    const double load_s = (board.ticks_50m - t0) / 50e6;
    if (std::getenv("VERBOSE")) std::fprintf(stderr, "loaded after %.0f s, %.0fM ticks\n", seconds(), board.ticks_50m / 1e6);

    if (own) {
        const std::set<uint64_t> before(known.begin(), known.end());
        std::set<uint64_t> after;                       // only with the key
        for (uint64_t h : keyed) if (!before.count(h)) after.insert(h);
        WANT(!after.empty(), "the key changes nothing in the emulator");
        firmware_on();
        Seen first = play(40, before);
        key = true;  Seen typed = play(6, after);
        key = false; Seen rest = play(20, after); typed.same += rest.same;
        firmware_off();
        if (picture) save_picture(picture);
        WANT(first.same >= 30 && first.shown.size() >= 2u, "only %d of 40 pictures are the emulator's, %zu different ones", first.same, first.shown.size());
        WANT(typed.same >= 10, "the key 1 on the keyboard: only %d of 26 pictures are the emulator's after it", typed.same);
        WANT(!bm.saves.dirty && board.sdcard.cmd24_writes == 0u, "something was saved that nobody archived");
        WANT(back_to_menu(), "Ctrl+Alt+Home does not bring the boot menu");
        WANT(menu_shows(), "the boot menu is not on the screen after the calculator");
        if (picture) save_picture(std::string(picture) + ".menu.ppm");
        WANT(menu.count >= 3u, "the SD card cannot be read after the calculator");
        WANT(start(), "the boot menu could not start it again: %s", menu.status_msg);
        Seen again = play(30, before);
        WANT(again.same >= 20, "second start: only %d of 30 pictures are the emulator's", again.same);
        WANT(board.sized->berrs == 0u, "%llu bus errors", (unsigned long long)board.sized->berrs);
        std::printf("  [PASS] TI calculator on the board: boot menu on HDMI, our program from the SD card in %.1f s of board time, %d of 40 pictures exactly the emulator's (%zu different),\n"
                    "         a key through the RP2350B (%d of 26), back to the boot menu with Ctrl+Alt+Home, second start %d of 30 (%.0fM ticks in %.0f s)\n",
                    load_s, first.same, first.shown.size(), typed.same, again.same, board.ticks_50m / 1e6, seconds());
        return 0;
    }

    if (any) {
        const std::set<uint64_t> all(known.begin(), known.end());
        firmware_on();
        Seen s = play((int)known.size() - 60, all);
        const uint64_t end = next_picture();
        for (int i = 0; i < 900 && bm.saves.dirty; i++) next_picture();     // what it formatted is still on its way to the card
        firmware_off();
        if (picture) save_picture(picture);
        WANT(board.sized->berrs == 0u, "%llu bus errors", (unsigned long long)board.sized->berrs);
        WANT(s.same * 2 > (int)known.size() - 60 && s.shown.size() >= 6u && end == known.back(), "%d of %zu pictures are the emulator's, %zu different ones, the last one is%s",
             s.same, known.size() - 60u, s.shown.size(), end == known.back() ? "" : " not");
        WANT(!bm.saves.dirty, "what it archived did not get to the card: %s", menu.status_msg);
        std::printf("  [PASS] TI calculator on the board: %zu KB of real calculator software from the SD card (%.1f s), %d of %zu pictures exactly the emulator's (%zu different),\n"
                    "         the last one too; %u sectors saved to %s (%.0fM ticks in %.0f s)\n",
                    software.size() / 1024u, load_s, s.same, known.size() - 60u, s.shown.size(), board.sdcard.cmd24_writes, bm.saves.path, board.ticks_50m / 1e6, seconds());
        return 0;
    }

    const uint64_t empty = keyed[60], once = keyed[160], twice = keyed[260];
    WANT(empty != once && once != twice && empty != twice, "the emulator archives nothing");
    const uint32_t v1 = next_archived(0xFFFFFFFFu), v2 = next_archived(v1);
    char file[40];
    std::snprintf(file, sizeof(file), "%s", bm.saves.path);
    firmware_on();
    WANT(until(empty, 40), "it does not start as in the emulator");
    key = true; for (int i = 0; i < 6; i++) next_picture(); key = false;
    WANT(until(once, 40), "the key 1 archives nothing, or something else than in the emulator");
    for (int i = 0; i < 120 && archive_on_card(board, file) != v1; i++) next_picture();
    if (archive_on_card(board, file) != v1) firmware_off();
    WANT(archive_on_card(board, file) == v1, "%s did not get to the card while the calculator ran (%08X, %u sectors written, active %d dirty %d; %s)",
         file, archive_on_card(board, file), board.sdcard.cmd24_writes, bm.saves.active, bm.saves.dirty, menu.status_msg);
    while (board.rp_sd_claimed) next_picture();
    WANT(board.dut.cpu_rst_n_pin == 1 && next_picture() == once, "the calculator was disturbed by the saving");
    firmware_off();                                     // once more, and to the menu before it was saved
    jes16_ti_input_key(&bm.ti, &ipc, 0x1Eu, 0u, true);  for (int i = 0; i < 6; i++) next_picture();
    jes16_ti_input_key(&bm.ti, &ipc, 0x1Eu, 0u, false);
    WANT(until(twice, 40), "the second time it does not archive what it does in the emulator");
    if (picture) save_picture(picture);
    WANT(archive_on_card(board, file) == v1, "the card changed although nobody saved");
    WANT(back_to_menu(), "Ctrl+Alt+Home does not bring the boot menu");
    WANT(archive_on_card(board, file) == v2, "on the way to the menu it was not saved (%08X; %s)", archive_on_card(board, file), menu.status_msg);
    board.scramble_memory();
    WANT(start(), "it does not start again: %s", menu.status_msg);
    WANT(until(twice, 40), "what was archived is not back after the restart");
    WANT(board.sized->berrs == 0u, "%llu bus errors", (unsigned long long)board.sized->berrs);
    std::printf("  [PASS] TI calculator on the board: a .89u file from the SD card (%.1f s), what it archives goes to %s\n"
                "         while it runs and on the way to the menu, and is back after the next start (%.0fM ticks in %.0f s)\n",
                load_s, file, board.ticks_50m / 1e6, seconds());
    return 0;
}
#undef WANT
