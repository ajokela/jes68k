// The WD33C93 with the SCSI disk behind it and the PCC's DMA (rtl/mvme/jes68k_wd33c93.v) against our emulator's model.
// Both get the same SCSI commands, step by step as a driver issues them, with random disks, commands, lengths and DMA
// tables. The chip's status after every step, the DMA's registers, memory and the disk have to agree.
//
//   test_scsi <commands> [seed]
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "Vmvme_scsi_tb.h"
#include "verilated.h"
extern "C" {
#include "jes68k_emu.h"
#include "jes68k_mvme147.h"
#include "m68k.h"
}

static Vmvme_scsi_tb d;
static jes68k_emu_t *emu;
static const uint32_t SECTORS = 4096, WINDOW = 1u << 20;       // disk; the memory that commands use
static std::vector<uint8_t> disk(SECTORS * 512);
static std::vector<uint8_t> ram(WINDOW);
static uint8_t  buf[512];
static uint64_t now, commands, dma_bytes, pio_bytes, reads, writes, checks;
static int      mem_wait, disk_wait;
static uint32_t bad_sector = ~0u;                              // this one cannot be read or written
static const char *step = "";

[[noreturn]] static void differ(const char *what, uint32_t is, uint32_t want) {
    std::fprintf(stderr, "  [FAIL] SCSI command %llu (", (unsigned long long)commands);
    for (int i = 0; emu && i < emu->mvme.wd.cdb_len; i++) std::fprintf(stderr, "%02X ", emu->mvme.wd.cdb[i]);
    std::fprintf(stderr, "unit %d), %s: %s %X instead of %X\n", emu ? emu->mvme.wd.lun : 0, step, what, is, want);
    std::exit(1);
}
static int rnd(int n) { return std::rand() % n; }

static void clk() {                                            // memory and disk answer after a random time
    static uint8_t next_rdata;
    d.clk = 0; d.eval();
    next_rdata = buf[d.buf_raddr];
    if (d.buf_we) { if (disk_wait) differ("the buffer is written during a transfer at", d.buf_waddr, 0); buf[d.buf_waddr] = d.buf_wdata; }
    const bool req = d.mem_req && !d.mem_ack, disk_req = d.disk_req;
    d.clk = 1; d.eval();
    d.buf_rdata = next_rdata;
    d.mem_ack = d.disk_done = d.disk_err = 0;
    if (req && !mem_wait) mem_wait = 4 + rnd(12);
    else if (mem_wait && --mem_wait == 0) {
        const uint32_t a = d.mem_word_addr * 4u;
        if (a >= WINDOW) differ("DMA to address", a, 0);
        if (d.mem_we) { for (int b = 0; b < 4; b++) if (d.mem_be >> (3 - b) & 1) ram[a + b] = d.mem_wdata >> (24 - 8 * b); }
        else d.mem_rdata = (uint32_t)ram[a] << 24 | ram[a + 1] << 16 | ram[a + 2] << 8 | ram[a + 3];
        d.mem_ack = 1;
    }
    if (disk_req) { if (disk_wait) differ("a second sector at once", d.disk_lba, 0); disk_wait = 50 + rnd(200); }
    else if (disk_wait && --disk_wait == 0) {
        d.disk_done = 1;
        if (d.disk_lba >= SECTORS || d.disk_lba == bad_sector) d.disk_err = 1;
        else if (d.disk_write) std::memcpy(&disk[d.disk_lba * 512u], buf, 512);
        else std::memcpy(buf, &disk[d.disk_lba * 512u], 512);
    }
    d.eval(); now++;
}
static uint32_t pcc(bool we, uint32_t off, int size, uint32_t v = 0) {
    const int s = 8 * (4 - size - (off & 3));
    d.pcc_cs = 1; d.we = we; d.addr = off >> 2; d.be = ((1 << size) - 1) << (4 - size - (off & 3)); d.wdata = v << s; d.eval();
    const uint32_t r = d.pcc_rdata >> s & (size == 4 ? ~0u : (1u << 8 * size) - 1);
    clk(); d.pcc_cs = 0; d.eval();
    return r;
}
static uint8_t wd(bool we, int reg, uint8_t v = 0) {
    d.wd_cs = 1; d.we = we; d.wd_addr = reg; d.wdata = v; d.eval();
    const uint8_t r = d.wd_rdata;
    clk(); d.wd_cs = 0; d.eval();
    for (int i = rnd(4); i; i--) clk();
    return r;
}
static void set_reg(uint8_t r, uint8_t v) {
    wd(true, 0, r); wd(true, 1, v);
    jes68k_mvme147_write8(emu, 0xFFFE4000u, r); jes68k_mvme147_write8(emu, 0xFFFE4001u, v);
}
static void set_count(uint32_t n) {                            // three registers in a row
    wd(true, 0, 18); jes68k_mvme147_write8(emu, 0xFFFE4000u, 18);
    for (int s = 16; s >= 0; s -= 8) { wd(true, 1, n >> s); jes68k_mvme147_write8(emu, 0xFFFE4001u, n >> s); }
}
static uint8_t get_reg(uint8_t r) {
    wd(true, 0, r); jes68k_mvme147_write8(emu, 0xFFFE4000u, r);
    const uint8_t is = wd(false, 1), want = jes68k_mvme147_read8(emu, 0xFFFE4001u);
    if (is != want) differ(("register " + std::to_string(r) + " is").c_str(), is, want);
    return is;
}
static void settle() {                                         // until neither has anything left to do
    for (int n = 0, quiet = 0; quiet < 4; n++) {
        clk(); quiet = d.busy ? 0 : quiet + 1;
        if (n > 20000000) differ("still busy with phase", 0, emu->mvme.wd.phase);
    }
    emu->total_cycles += 1000;
    jes68k_mvme147_tick_cycles(emu, 0);
}
// After every step: status, interrupt, DMA. Returns the chip's status register, or -1 if it has nothing to say.
static int finish(const char *what) {
    step = what; settle();
    const uint8_t is = wd(false, 0), want = jes68k_mvme147_read8(emu, 0xFFFE4000u);
    if (is != want) differ("ASR", is, want);
    for (uint32_t r : { 0x20u, 0x21u, 0x2Au }) {
        const uint32_t p = pcc(false, r, 1), q = jes68k_mvme147_read8(emu, 0xFFFE1000u + r);
        if (p != q) differ(("PCC register " + std::to_string(r) + " is").c_str(), p, q);
    }
    get_reg(18); get_reg(19); get_reg(20);
    if (!(want & 0x80)) return -1;
    const int csr = get_reg(23);
    if (wd(false, 0) & 0x80) differ("the interrupt stays after reading the status", 1, 0);
    pcc(true, 0x2A, 1, 0x8C); jes68k_mvme147_write8(emu, 0xFFFE102Au, 0x8C);
    return csr;
}
static void command(uint8_t c) { set_reg(24, c); }
static bool byte_ready() { for (int n = 0; n < 100000; n++) { if (wd(false, 0) & 1) return true; clk(); } return false; }

static void out_bytes(const uint8_t *p, int n, const char *what) {   // by the CPU, one by one
    step = what;
    set_reg(1, 0);
    const bool one = n == 1 && rnd(2);
    if (!one) set_count(n);
    command(one ? 0xA0 : 0x20);
    for (int i = 0; i < n; i++) {
        if (!byte_ready()) differ("does not ask for byte", i, n);
        set_reg(25, p[i]);
    }
    pio_bytes += n;
}
static uint32_t phase() { return emu->mvme.wd.phase; }
static uint32_t left() { return emu->mvme.wd.data_len - emu->mvme.wd.data_pos; }

static void by_dma(bool to_disk) {
    step = "DMA";
    uint32_t want = left(), count = rnd(6) ? want : rnd(3) ? want + rnd(300) : 1 + rnd(want);
    set_reg(1, 0x80);
    set_count(count);
    command(0x20);
    const bool table = rnd(4) != 0;
    const uint32_t entries = 0x1000 + 4 * rnd(64);
    std::vector<uint32_t> regs = { entries, 0, 0 };
    uint32_t sum = 0;
    const int segments = table ? 1 + rnd(12) : 1;
    for (int i = 0; i < segments; i++) {
        uint32_t len = i == segments - 1 ? (count > sum ? count - sum : 1) : 1 + rnd(2 * want / segments + 1);
        if (rnd(3)) len = (len + 3) & ~3u;
        uint32_t a = 0x4000 + rnd(WINDOW - 0x4000 - len);
        if (rnd(3)) a &= ~3u;
        sum += len;
        if (!table) { regs[1] = a; regs[2] = len; break; }
        const uint32_t w[2] = { a, len | (i < segments - 1 ? 0x80000000u : 0) };
        for (int k = 0; k < 8; k++) { const uint8_t b = w[k / 4] >> (24 - 8 * (k & 3)); ram[entries + 8 * i + k] = b; emu->ram[entries + 8 * i + k] = b; }
    }
    for (int i = 0; i < 3; i++) { pcc(true, 4 * i, 4, regs[i]); jes68k_mvme147_write32(emu, 0xFFFE1000u + 4 * i, regs[i]); }
    const uint8_t go = 1 | (table ? 2 : 0) | (to_disk ? 4 : 0);
    const uint32_t before = left();
    pcc(true, 0x21, 1, go); jes68k_mvme147_write8(emu, 0xFFFE1021u, go);
    finish("DMA");
    dma_bytes += before - left();
    pcc(true, 0x20, 1, 0x8C); jes68k_mvme147_write8(emu, 0xFFFE1020u, 0x8C);
    if (std::memcmp(ram.data(), emu->ram, WINDOW)) {
        uint32_t a = 0; while (ram[a] == emu->ram[a]) a++;
        differ(("memory at " + std::to_string(a) + " is").c_str(), ram[a], emu->ram[a]);
    }
}
static void by_cpu(bool to_disk) {
    step = "bytes by the CPU";
    uint32_t n = left();
    if (n > 700) n = 700;
    if (rnd(4) == 0) n = 1 + rnd(n);
    if (rnd(8) == 0) n += 5;
    set_reg(1, 0);
    set_count(n);
    command(0x20);
    for (uint32_t i = 0; i < n && (to_disk ? phase() == 0 : phase() == 1) && emu->mvme.wd.pio_active; i++) {
        if (!byte_ready()) differ("no byte", i, n);
        if (to_disk) set_reg(25, rnd(256)); else get_reg(25);
        pio_bytes++;
    }
    finish("bytes by the CPU");
}

static std::vector<uint8_t> random_command() {
    static const uint8_t ops[] = { 0x00, 0x01, 0x15, 0x1B, 0x1E, 0x2F, 0x35, 0x03, 0x03, 0x12, 0x12, 0x12, 0x25, 0x25, 0x1A, 0x1A, 0x1A, 0x1A,
                                   0x08, 0x08, 0x28, 0x28, 0x28, 0x28, 0x28, 0x0A, 0x2A, 0x2A, 0x2A, 0x2A, 0x04, 0xC1, 0x3E };
    const uint8_t op = ops[rnd(sizeof ops)];
    const uint32_t count = rnd(12) == 0 ? 0 : 1 + rnd(rnd(8) ? 8 : 40), lba = rnd(16) ? rnd(SECTORS - 256) : SECTORS - 20 + rnd(40);
    std::vector<uint8_t> c(op >= 0x20 && op < 0x60 ? 10 : 6, 0);
    c[0] = op;
    switch (op) {
        case 0x08: case 0x0A: c[1] = lba >> 16 & 0x1F; c[2] = lba >> 8; c[3] = lba; c[4] = count; break;
        case 0x28: case 0x2A: case 0x2F: for (int i = 0; i < 4; i++) c[2 + i] = lba >> (24 - 8 * i); c[7] = count >> 8; c[8] = count; break;
        case 0x12: if (rnd(4) == 0) { c[1] = 1; c[2] = rnd(3) ? (rnd(2) ? 0x80 : 0) : rnd(256); } c[4] = rnd(3) ? 36 : rnd(256); break;
        case 0x1A: { static const uint8_t pages[] = { 3, 4, 8, 0x3F, 0, 1 }; c[2] = pages[rnd(6)] | rnd(4) << 6; c[4] = rnd(3) ? 36 : rnd(256); break; }
        case 0x03: c[4] = rnd(3) ? 18 : rnd(256); break;
        default: c[4] = rnd(256);
    }
    return c;
}

static void one_command() {
    set_reg(21, rnd(10) ? 0 : 1 + rnd(6));
    const bool atn = rnd(5) != 0;
    command(atn ? 0x06 : 0x07);
    if (finish("selection") == 0x42) return;                   // nobody there
    if (atn) {
        const uint8_t identify = 0x80 | (rnd(12) ? 0 : 1 + rnd(7));
        if (rnd(10) == 0) {                                    // asks for synchronous transfers, which the disk declines
            const uint8_t m[6] = { identify, 1, 3, 1, 50, 15 };
            out_bytes(m, 6, "message"); finish("message");
            step = "rejection"; set_reg(1, 0); command(0xA0);
            if (!byte_ready()) differ("no message", 0, 7);
            get_reg(25); finish("rejection");
            command(0x03); finish("end of the message");
        } else { out_bytes(&identify, 1, "message"); finish("message"); }
    }
    const std::vector<uint8_t> c = random_command();
    out_bytes(c.data(), c.size(), "command"); finish("command");
    reads += c[0] == 0x28 || c[0] == 0x08; writes += c[0] == 0x2A || c[0] == 0x0A;
    while (phase() < 2) {
        const bool to_disk = phase() == 0;
        if (left() > 1500 || rnd(3)) by_dma(to_disk); else by_cpu(to_disk);
    }
    set_reg(16, 0x46); command(rnd(2) ? 0x08 : 0x09);
    finish("status");
    checks += get_reg(15) == 2; get_reg(16);
}

// What the emulator cannot show: a sector that the card does not give or take
static void bad_card() {
    auto run = [](std::vector<uint8_t> c, bool data, uint32_t bytes) {
        wd(true, 0, 21); wd(true, 1, 0); wd(true, 0, 24); wd(true, 1, 0x07); settle(); wd(true, 0, 23); wd(false, 1);
        auto cpu = [&](uint8_t *p, uint32_t n, bool out) {
            wd(true, 0, 1); wd(true, 1, 0); wd(true, 0, 18); wd(true, 1, 0); wd(true, 1, n >> 8); wd(true, 1, n); wd(true, 0, 24); wd(true, 1, 0x20);
            wd(true, 0, 25);
            for (uint32_t i = 0; i < n; i++) { if (!byte_ready()) return i; if (out) wd(true, 1, p[i]); else p[i] = wd(false, 1); }
            return n;
        };
        cpu(c.data(), c.size(), true); settle(); wd(true, 0, 23); wd(false, 1);
        std::vector<uint8_t> in(bytes);
        uint32_t got = data ? cpu(in.data(), bytes, c[0] == 0x2A) : 0;
        settle(); wd(true, 0, 23); const uint8_t csr = wd(false, 1);
        wd(true, 0, 24); wd(true, 1, 0x09); settle(); wd(true, 0, 23); wd(false, 1); wd(true, 0, 15);
        return std::vector<uint32_t>{ got, csr, wd(false, 1), data && bytes > 12 ? in[2] : 0u, data && bytes > 12 ? in[12] : 0u };
    };
    step = "a bad sector"; bad_sector = 101;
    auto r = run({ 0x28, 0, 0, 0, 0, 100, 0, 0, 3, 0 }, true, 1536);
    if (r[0] != 512) differ("bytes before the error", r[0], 512);
    if (r[1] != 0x8B) differ("CSR", r[1], 0x8B);
    if (r[2] != 2) differ("SCSI status", r[2], 2);
    r = run({ 3, 0, 0, 0, 18, 0 }, true, 18);
    if (r[2] != 0 || r[3] != 3 || r[4] != 0x11) differ("sense for reading", r[3] << 8 | r[4], 0x311);
    r = run({ 0x2A, 0, 0, 0, 0, 101, 0, 0, 1, 0 }, true, 512);
    if (r[2] != 2) differ("SCSI status", r[2], 2);
    r = run({ 3, 0, 0, 0, 18, 0 }, true, 18);
    if (r[3] != 3 || r[4] != 0x0C) differ("sense for writing", r[3] << 8 | r[4], 0x30C);
    bad_sector = ~0u; d.disk_ready = 0;
    r = run({ 0, 0, 0, 0, 0, 0 }, false, 0);
    if (r[2] != 2) differ("SCSI status without a card", r[2], 2);
    r = run({ 3, 0, 0, 0, 18, 0 }, true, 18);
    if (r[3] != 2 || r[4] != 0x3A) differ("sense without a card", r[3] << 8 | r[4], 0x23A);
    d.disk_ready = 1;
}

int main(int argc, char **argv) {
    const uint64_t count = argc > 1 ? std::strtoull(argv[1], nullptr, 0) : 1000;
    std::srand(argc > 2 ? std::atoi(argv[2]) : 1);
    emu = (jes68k_emu_t *)std::calloc(1, sizeof *emu);
    jes68k_emu_init(emu);
    for (auto &b : disk) b = rnd(256);
    jes68k_emu_attach_disk(emu, disk.data(), disk.size());
    jes68k_mvme147_reset(emu);
    jes68k_emu_set_mode(emu, JES68K_EMU_MODE_MVME147);
    std::memset(emu->ram, 0, WINDOW);
    d.disk_secs = SECTORS; d.disk_ready = 1; d.rst_n = 0; clk(); clk(); d.rst_n = 1; clk();
    set_reg(0, 0x0F); command(0x00);
    if (finish("reset") != 0x01) differ("CSR after a reset", 0, 1);
    for (; commands < count; commands++) one_command();
    std::vector<uint8_t> want(512);
    for (uint32_t s = 0; s < SECTORS; s++) {
        const uint32_t off = s * 512, ci = off >> JES68K_DISK_CHUNK_SHIFT;
        if (emu->blk.disk_chunks[ci]) std::memcpy(want.data(), emu->blk.disk_chunks[ci] + (off & (JES68K_DISK_CHUNK_SIZE - 1)), 512); else std::memset(want.data(), 0, 512);
        if (std::memcmp(want.data(), &disk[off], 512)) differ("the disk differs in sector", s, s);
    }
    bad_card();
    if (reads < count / 10 || writes < count / 12 || checks < count / 20) { std::fprintf(stderr, "  [FAIL] this run tested too little\n"); return 1; }
    std::printf("  [PASS] MVME147 SCSI disk as in the emulator: %llu commands (%llu reads, %llu writes, %llu refused), %llu KB by DMA, %llu bytes by the CPU, bad sectors reported\n",
                (unsigned long long)commands, (unsigned long long)reads, (unsigned long long)writes, (unsigned long long)checks, (unsigned long long)dma_bytes >> 10, (unsigned long long)pio_bytes);
    return 0;
}
