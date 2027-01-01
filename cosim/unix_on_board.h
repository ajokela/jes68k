// Linux, NetBSD and OpenBSD on the simulated board. load_linux() only puts the kernel where the RP2350B would, for its first line.
// run_linux() and run_netbsd() start from a card of tools/jes68k_sd_builder.py --image, through the boot menu. Linux goes on to
// its shell, makes a file system on its disk and sends network frames from one port to the other; NetBSD goes on to its login
// and copies a file. OpenBSD runs on the MVME147's chips, an FPGA design of its own (JES68K_MVME147): to a shell or to its login,
// ping, a copied file, halt, and back to the boot menu. None of them may touch anything on the card but its own disk.
// Included by cosim/jes68k_full_cosim.cpp.
#pragma once

static bool load_kernel(Jes68kVirtualBoard &board, const jes68k_ipc_hal_t &ipc, const char *kernel, const char *ramdisk, const char *cmdline) {
    std::vector<uint8_t> elf, initrd;
    if (!read_gzip_file(kernel, elf)) return false;
    if (ramdisk && !read_gzip_file(ramdisk, initrd)) return false;      // unpacked here: that alone takes Linux 8 s
    assert(elf.size() >= 52u && elf[0] == 0x7Fu && elf[1] == 'E');
    const uint32_t entry = be32_r(&elf[24]), phoff = be32_r(&elf[28]);
    const uint16_t phentsz = be16_r(&elf[42]), phnum = be16_r(&elf[44]);

    jes68k_ipc_set_cpu_hold(&ipc, true);
    std::fill(board.sdram.mem.begin(), board.sdram.mem.end(), 0u);
    uint32_t max_end = 0u;
    for (uint16_t i = 0; i < phnum; i++) {
        const uint8_t *ph = &elf[phoff + (size_t)i * phentsz];
        if (be32_r(ph) != 1u) continue;
        const uint32_t paddr = be32_r(ph + 12);
        board.sdram.poke_bytes(paddr, &elf[be32_r(ph + 4)], be32_r(ph + 16));
        max_end = std::max(max_end, paddr + be32_r(ph + 20));
    }
    const uint32_t bi_addr = (max_end + 1u) & ~1u;
    const uint32_t rd_addr = initrd.empty() ? 0u : (JES68K_SDRAM_SIZE - (uint32_t)initrd.size()) & ~0x1FFFu;
    if (rd_addr) board.sdram.poke_bytes(rd_addr, initrd.data(), initrd.size());
    uint8_t bi[1024];
    const jes68k_boot_params_t bp = { JES68K_SDRAM_BASE, JES68K_SDRAM_SIZE, FPU_68882, cmdline, rd_addr, (uint32_t)initrd.size() };
    const size_t bi_len = jes68k_build_virt68k_bootinfo(bi, sizeof(bi), &bp);
    assert(bi_len > 0u);
    board.sdram.poke_bytes(bi_addr, bi, bi_len);
    uint8_t vectors[8];
    put_be32(&vectors[0], rd_addr ? rd_addr - 16u : JES68K_SDRAM_SIZE - 16u);
    put_be32(&vectors[4], entry);
    board.sdram.poke_bytes(0u, vectors, 8u);
    jes68k_ipc_set_overlay(&ipc, false, true);           // no overlay, no boot ROM: the interrupt controllers can be seen
    jes68k_ipc_set_cpu_hold(&ipc, false);

    board.uart.rx_log.clear();
    assert(board.cpu_starts());
    assert(m68k_get_reg(NULL, M68K_REG_PC) == entry);
    return true;
}
static bool load_linux(Jes68kVirtualBoard &board, const jes68k_ipc_hal_t &ipc, const char *cmdline, bool with_initrd) {
    return load_kernel(board, ipc, "emulator/web/os/linux-vmlinux.gz", with_initrd ? "emulator/web/os/linux-initrd.cpio.gz" : nullptr, cmdline);
}

// Waits for a text on the serial console, and says where the 68030 is meanwhile (COSIM_VERBOSE=1)
struct Console {
    Jes68kVirtualBoard &board;
    bool     verbose = getenv("COSIM_VERBOSE") != nullptr;
    size_t   seen = 0, from = 0;
    uint64_t next_line = 0;
    std::chrono::steady_clock::time_point t_start = std::chrono::steady_clock::now();
    double seconds() const { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count(); }
    double board_s() const { return board.ticks_50m / 50e6; }
    bool until(const char *text, int max_s) {           // seconds of board time
        const uint64_t end = board.ticks_50m + 50000000ull * max_s;
        while (board.ticks_50m < end && !board.cpu_dead()) {
            board.cpu_run(50000);
            const std::string &l = board.uart.rx_log;
            const size_t line = l.rfind('\n');
            if (verbose && line != std::string::npos && line + 1 > seen) {
                std::fprintf(stderr, "[%6.2f s of board time, %4.0f s, CACR %08X] %s", board_s(), seconds(), m68k_get_reg(NULL, M68K_REG_CACR), strip_ansi(l.substr(seen, line + 1 - seen)).c_str());
                seen = line + 1;
            }
            const size_t at = l.find(text, from);
            if (at != std::string::npos) { from = at + std::strlen(text); return true; }
            if (verbose && board.ticks_50m >= next_line) {
                next_line = board.ticks_50m + 50000000u;
                std::fprintf(stderr, "[%6.2f s of board time, %4.0f s] PC %08X SR %04X, %.1fM instructions, %zu stale\n", board_s(), seconds(),
                             m68k_get_reg(NULL, M68K_REG_PC), m68k_get_reg(NULL, M68K_REG_SR), board.cpu->instructions / 1e6, board.cpu->stale.size());
            }
        }
        return false;
    }
};

#define WANT(cond, ...) do { if (!(cond)) { \
        std::fprintf(stderr, "  [FAIL] " __VA_ARGS__); \
        std::fprintf(stderr, " (%.1f s of board time, %.0f s, PC %08X, CACR %08X)\n--- its console ---\n%s\n", con.board_s(), con.seconds(), \
                     m68k_get_reg(NULL, M68K_REG_PC), m68k_get_reg(NULL, M68K_REG_CACR), strip_ansi(board.uart.rx_log).c_str()); \
        board.complaints(); return 1; } } while (0)

// Is everything on the card outside this disk as it was?
static bool rest_of_card_is(const std::vector<uint8_t> &card, const std::vector<uint8_t> &before, uint32_t disk, uint32_t len) {
    const size_t a = (size_t)disk * 512u, b = a + (size_t)len * 512u;
    return card.size() == before.size() && b <= card.size() && std::equal(card.begin(), card.begin() + a, before.begin()) && std::equal(card.begin() + b, card.end(), before.begin() + b);
}

// `date` against the clock chip, which has been without power for three days
#define WANT_DATE(system) do { \
        board.uart.send_str("date +NOW%s\n"); \
        WANT(con.until("NOW1", 30), system " does not tell the time"); \
        WANT(con.until("\n", 5), system " does not tell the time"); \
        const size_t now_at = board.uart.rx_log.rfind("NOW1"); \
        const long long its = std::atoll(board.uart.rx_log.c_str() + now_at + 3), want_s = rtc_now(); \
        WANT(its >= want_s - 3 && its <= want_s + 3, system "'s clock says %lld, the clock chip %lld", its, want_s); \
        std::printf("  its clock: %lld, the clock chip: %lld (seconds since 1970)\n", its, want_s); \
    } while (0)

static int run_linux(const char *card_file) {
    Jes68kVirtualBoard board;
    Console con{ board };
    uint32_t disk = 0, len = 0;
    const std::string trouble = start_from_card(board, card_file, "Linux", &disk, &len);
    WANT(trouble.empty(), "Linux: %s", trouble.c_str());
    uint32_t x = 0x2545F491u;                           // on its disk: 8 MB of numbers that appear nowhere else
    const size_t at = (size_t)disk * 512u;
    WANT(len == 65536u, "Linux's disk has %u sectors", len);
    for (size_t i = 0; i < (8u << 20); i++) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; board.sdcard.img[at + i] = (uint8_t)(x >> 24); }
    const std::vector<uint8_t> card = board.sdcard.img;

    WANT(con.until("Linux version 6.12.22-jes68k", 5), "it does not start");
    WANT(con.until("Try: ping", 60), "no shell");
    const double prompt_s = con.board_s();
    WANT_DATE("Linux");
    // 256 KB from the start of the card to 4 MB and back out of the card's own answer, not out of Linux's memory
    board.uart.send_str("dd if=/dev/vda of=/dev/vda bs=32k count=8 seek=128 conv=notrunc,fsync 2>/dev/null; echo 3 >/proc/sys/vm/drop_caches; echo COPIED$((6*7))\n");
    WANT(con.until("COPIED42", 30), "the copy on the card does not end");
    WANT(std::equal(card.begin() + at, card.begin() + at + 262144, board.sdcard.img.begin() + at + 4194304), "what it copied on the card is not what was there");
    WANT(std::equal(card.begin(), card.begin() + at + 4194304, board.sdcard.img.begin()), "it wrote where it should not");
    board.uart.send_str("dd if=/dev/vda bs=32k count=8 2>/dev/null >/tmp/a; dd if=/dev/vda bs=32k count=8 skip=128 2>/dev/null | cmp - /tmp/a && echo SAME$((6*7))\n");
    WANT(con.until("SAME42", 30), "it reads something else than what is on the card");
    board.uart.send_str("cat /sys/block/vda/size; mkfs.ext2 /dev/vda >/dev/null && mount /dev/vda /mnt && cp /bin/busybox /mnt/b && umount /mnt && mount /dev/vda /mnt && cmp /mnt/b /bin/busybox && umount /mnt && echo KEPT$((6*7))\n");
    WANT(con.until("65536", 30), "its disk is not the 32 MB file on the card");
    WANT(con.until("KEPT42", 120), "a file on its disk is not the same after mounting it again");
    WANT(rest_of_card_is(board.sdcard.img, card, disk, len), "it wrote on the card outside its own disk");
    board.uart.send_str("arping -D -c 3 -I eth0 10.16.1.1; arping -D -c 3 -I eth1 10.16.0.1; echo SENT$((6*7))\n");
    WANT(con.until("SENT42", 30), "arping does not end");
    size_t answers = 0;
    for (size_t p = 0; (p = board.uart.rx_log.find("reply from", p)) != std::string::npos; p++) answers++;
    WANT(answers >= 2u, "%zu answers over the network cable between its two ports", answers);
    WANT(board.complaints() == 0u, "the board does not keep to the data sheets");
    WANT(board.cpu->count.berr == 0u, "%llu bus errors", (unsigned long long)board.cpu->count.berr);
    const size_t stale = board.stale();
    const auto &c = board.cpu->count;
    std::printf("  [PASS] Linux 6.12 from the boot menu: shell after %.1f s of board time, 256 KB from the SD card and back on it, a file system on its own disk,\n"
                "         nothing else on the card touched, %zu answers between the two network ports,\n"
                "         caches on (CACR %08X; instructions %.0f%%, data %.0f%% out of the cache), %.0fM instructions in %.0f s;\n"
                "         %zu stale values out of the caches\n",
                prompt_s, answers, m68k_get_reg(NULL, M68K_REG_CACR), 100.0 * c.ihit / (c.ihit + c.imiss + 1), 100.0 * c.dhit / (c.dhit + c.dmiss + 1), board.cpu->instructions / 1e6, con.seconds(), stale);
    return 0;
}

// Every block of `what` as one piece somewhere on the card behind `from`? (a file system puts a file where it likes)
static size_t blocks_on_card(const std::vector<uint8_t> &img, size_t from, const std::vector<uint8_t> &what, size_t block) {
    size_t found = 0;
    for (size_t o = 0; o + block <= what.size(); o += block)
        for (size_t p = from; p + block <= img.size(); p += 1024)
            if (img[p] == what[o] && !std::memcmp(&img[p], &what[o], block)) { found++; break; }
    return found;
}
static uint32_t posix_cksum(const uint8_t *p, size_t n) {
    uint32_t c = 0;
    auto add = [&](uint8_t b) { c ^= (uint32_t)b << 24; for (int i = 0; i < 8; i++) c = c << 1 ^ (c >> 31 ? 0x04C11DB7u : 0u); };
    for (size_t i = 0; i < n; i++) add(p[i]);
    for (size_t l = n; l; l >>= 8) add((uint8_t)l);
    return ~c;
}

static int run_netbsd(const char *card_file) {
    Jes68kVirtualBoard board;
    Console con{ board };
    uint32_t disk = 0, len = 0;
    const std::string trouble = start_from_card(board, card_file, "NetBSD", &disk, &len);
    WANT(trouble.empty(), "NetBSD: %s", trouble.c_str());
    // 256 KB of random numbers in its swap partition, which it does not use here
    const size_t at = (size_t)disk * 512u, label = at + 64u;
    std::vector<uint8_t> &img = board.sdcard.img;
    WANT(be32_r(&img[label]) == 0x82564557u, "no disk label");
    const size_t numbers = at + ((size_t)be32_r(&img[label + 148u + 16u + 4u]) + 4096u) * 512u;
    WANT(numbers + 262144u <= at + (size_t)len * 512u, "no swap partition");
    uint32_t x = 0x2545F491u;
    for (size_t i = 0; i < 262144u; i++) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; img[numbers + i] = (uint8_t)(x >> 24); }
    const std::vector<uint8_t> card = img, first(img.begin() + numbers, img.begin() + numbers + 262144);

    WANT(con.until("NetBSD 11", 20), "NetBSD does not start");
    WANT(con.until("root on ld0a", 60), "NetBSD does not find its root");
    WANT(con.until("login: ", 240), "NetBSD does not get to its login prompt");
    const double login_s = con.board_s();
    board.uart.send_str("root\n");
    WANT(con.until("jes68k# ", 120), "NetBSD lets nobody in");
    WANT_DATE("NetBSD");
    char want[32]; std::snprintf(want, sizeof want, "%u 262144", posix_cksum(first.data(), first.size()));
    board.uart.send_str("dd if=/dev/rld0b bs=32k skip=64 count=8 2>/dev/null | cksum\n");
    WANT(con.until(want, 60), "NetBSD reads something else than what is on the card (%s)", want);
    board.uart.send_str("dd if=/dev/rld0b of=/copy bs=32k skip=64 count=8 2>/dev/null; sync; sync; sleep 2; cksum /copy; echo WRITTEN$((6*7))\n");
    WANT(con.until("WRITTEN42", 90), "NetBSD does not end its copy");
    WANT(board.uart.rx_log.rfind(want) != board.uart.rx_log.find(want), "NetBSD's copy is not the same");
    std::vector<uint8_t> its_disk(img.begin() + at, img.begin() + at + (size_t)len * 512u);
    std::fill(its_disk.begin() + (numbers - at), its_disk.begin() + (numbers - at) + 262144, 0);     // the copy, not the original
    const size_t there = blocks_on_card(its_disk, 0, first, 8192);
    WANT(there == 32u, "only %zu of the 32 blocks of NetBSD's copy are on the card", there);
    WANT(rest_of_card_is(board.sdcard.img, card, disk, len), "it wrote on the card outside its own disk");
    WANT(board.complaints() == 0u, "the board does not keep to the data sheets");
    const size_t stale = board.stale();
    const auto &c = board.cpu->count;
    std::printf("  [PASS] NetBSD 11 from the boot menu: login after %.1f s of board time, 256 KB from the SD card, copied into a file and found on its disk,\n"
                "         nothing else on the card touched,\n"
                "         caches (CACR %08X; instructions %.0f%%, data %.0f%% out of the cache), %.0fM instructions in %.0f s;\n"
                "         %zu stale values out of the caches, %llu bus errors\n",
                login_s, m68k_get_reg(NULL, M68K_REG_CACR), 100.0 * c.ihit / (c.ihit + c.imiss + 1), 100.0 * c.dhit / (c.dhit + c.dmiss + 1), board.cpu->instructions / 1e6, con.seconds(), stale,
                (unsigned long long)c.berr);
    return 0;
}
static int run_openbsd(const char *card_file, bool single_user) {
    Jes68kVirtualBoard board;
    Console con{ board };
    NetworkPeer *peer = new NetworkPeer;
    board.phys.peer.reset(peer);
    uint32_t disk = 0, len = 0;
    const std::string trouble = start_from_card(board, card_file, "OpenBSD", &disk, &len, [&](std::vector<uint8_t> &img) {
        if (!single_user) return;                       // boothowto in the start-up program, 0x104; "BDID" is at 0x400
        const uint8_t id[] = { 'B', 'D', 'I', 'D', 1, 5, 1, 0x94 };
        const auto at = std::search(img.begin(), img.end(), id, id + sizeof id);
        if (at != img.end()) at[0x104 - 0x400 + 3] = 2;
    });
    WANT(trouble.empty(), "OpenBSD: %s", trouble.c_str());
    const std::vector<uint8_t> card = board.sdcard.img;

    WANT(con.until("JES-68K: OpenBSD/mvme68k", 2), "the start-up program does not start");
    WANT(con.until("MC68030 CPU+MMU, MC68882 FPU", 10), "OpenBSD does not find its processors");
    WANT(con.until("address 08:00:3e:4a:14:70", 10), "no network chip");
    WANT(con.until("sd0 at scsibus0 targ 0 lun 0: <JES68K, MVME147-SD", 60), "no disk");
    WANT(con.until("root on sd0a", 60), "no root");
    if (single_user) {
        WANT(con.until("Enter pathname of shell", 60), "no single user mode");
        board.uart.send_str("\n");
        WANT(con.until("# ", 60), "no shell");
        board.uart.send_str("mount -uw / && ifconfig le0 inet 10.16.0.10 netmask 255.255.255.0; echo READY$((6*7))\n");
    } else {
        WANT(con.until("login: ", 400), "no login prompt");
        board.uart.send_str("root\n");
        WANT(con.until("Password:", 60), "it does not ask for the password");
        board.uart.send_str("\n");                      // it is empty
        WANT(con.until("# ", 120), "it lets nobody in");
        board.uart.send_str("echo READY$((6*7))\n");
    }
    WANT(con.until("READY42", 60), "the shell does not answer");
    const double ready_s = con.board_s();
    WANT_DATE("OpenBSD");
    board.uart.send_str("ping -c 3 10.16.0.254; ping -c 2 -s 1400 10.16.0.254; echo PINGED$((6*7))\n");
    WANT(con.until("3 packets transmitted, 3 packets received", 60), "ping: %u frames, %u bad ones, %u ARP, %u pings arrived", peer->frames, peer->bad, peer->arps, peer->pings);
    WANT(con.until("2 packets transmitted, 2 packets received", 60), "long pings: %u frames, %u bad ones", peer->frames, peer->bad);
    WANT(peer->pings == 5u && peer->bad == 0u, "%u pings, %u bad frames", peer->pings, peer->bad);
    WANT(con.until("PINGED42", 30), "ping does not end");
    board.uart.send_str("dd if=/bsd of=/copy bs=32k count=8 2>/dev/null; sync; dd if=/bsd bs=32k count=8 2>/dev/null | cmp - /copy && echo SAME$((6*7))\n");
    WANT(con.until("SAME42", 90), "a copied file is not the same");
    board.uart.send_str("halt\n");
    WANT(con.until("System halted. Press any key to reboot", 200), "it does not halt");
    // The copy is on its disk, and nothing else on the card has changed
    std::vector<uint8_t> kernel;
    WANT(read_gzip_file("emulator/web/os/openbsd55-bsd.gz", kernel) && kernel.size() > 262144u, "no kernel to compare with");
    kernel.resize(262144u);
    const std::vector<uint8_t> its_disk(board.sdcard.img.begin() + (size_t)disk * 512u, board.sdcard.img.begin() + (size_t)(disk + len) * 512u);
    size_t twice = 0;                                   // every block now is there two times: in /bsd and in /copy
    for (size_t o = 0; o < kernel.size(); o += 8192) {
        size_t n = 0;
        for (size_t p = 0; p + 8192 <= its_disk.size(); p += 1024) n += its_disk[p] == kernel[o] && !std::memcmp(&its_disk[p], &kernel[o], 8192);
        twice += n >= 2;
    }
    WANT(twice >= 32u, "only %zu of the 32 blocks of its copy are on the card", twice);
    WANT(rest_of_card_is(board.sdcard.img, card, disk, len), "it wrote on the card outside its own disk");
    board.uart.send_str("\n");
    WANT(con.until("Stopped. Ctrl+Alt+Home brings the boot menu back.", 10), "the restart does not end in the start-up program");
    // Back to the boot menu: the RP2350B stops the 68030 and reads the card again
    const jes68k_ipc_hal_t ipc = { hal_ipc_cs, hal_ipc_txrx, &board };
    jes68k_ipc_set_cpu_hold(&ipc, true);
    board.rp_sd_claim(true);
    jes68k_fat32_t fs; jes68k_menu_t menu;
    WANT(board.rp_sd_init() == 0 && jes68k_fat32_mount(&fs, hal_sd_read_sector, &board) == 0 && jes68k_menu_load_from_fat32(&menu, &fs) == 0 && menu.count > 1u, "the boot menu cannot read the card afterwards");
    board.rp_sd_claim(false);
    WANT(board.complaints() == 0u, "the board does not keep to the data sheets");
    const size_t stale = board.stale();
    const auto &c = board.cpu->count;
    std::printf("  [PASS] OpenBSD 5.5 from the boot menu: %s after %.1f s of board time, 5 pings over the network cable, 256 KB copied and found on its disk,\n"
                "         nothing else on the card touched, halted, back to the boot menu,\n"
                "         caches (CACR %08X; instructions %.0f%%, data %.0f%% out of the cache), %.0fM instructions in %.0f s;\n"
                "         %zu stale values out of the caches, %llu bus errors while it looked for hardware\n",
                single_user ? "shell" : "logged in", ready_s, m68k_get_reg(NULL, M68K_REG_CACR), 100.0 * c.ihit / (c.ihit + c.imiss + 1), 100.0 * c.dhit / (c.dhit + c.dmiss + 1), board.cpu->instructions / 1e6,
                con.seconds(), stale, (unsigned long long)c.berr);
    return 0;
}
#undef WANT_DATE
#undef WANT
