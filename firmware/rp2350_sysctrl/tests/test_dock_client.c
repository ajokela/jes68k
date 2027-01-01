/*
 * Cartridge in the dock -> SDRAM of the console. The dock's own command handler and cartridge reader
 * (firmware/cart_dock_genesis) run here on one end of a wire, the console's client on the other; the cartridge, the
 * wire's faults and the console's board are virtual.
 */
#include "jes68k_dock.h"
#include "virtual_board.h"
#include "../../cart_dock_genesis/include/dg64_dock.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ cartridge */
static struct {
    uint8_t  header[0x100];
    uint8_t  sram[0x10000];
    uint32_t rom_size;
    bool     inserted, powered, fault, sram_on;
    uint8_t  mid, hi, bank7;
    uint32_t power_ons;
    uint32_t reads, pull_at_read; /* 0 = stays in */
} cart;

static uint8_t rom_byte(uint32_t a) {
    if (a >= 0x100u && a < 0x200u) return cart.header[a - 0x100u];
    if (a >= cart.rom_size) return 0xFFu;
    return (uint8_t)((a * 37u) ^ (a >> 7) ^ (a >> 15) ^ (a >> 20));
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static void make_cart(uint32_t rom_size, uint8_t ram_type, uint32_t ram_first, uint32_t ram_last, const char *region) {
    memset(&cart, 0, sizeof(cart));
    cart.rom_size = rom_size;
    cart.inserted = true;
    cart.bank7    = 7u;
    memset(cart.header, ' ', sizeof(cart.header));
    memcpy(cart.header, "SEGA MEGA DRIVE ", 16);
    memcpy(cart.header + 0x20, "\x83\x5C\x83\x6A", 4);                    /* domestic name in Japanese letters */
    memcpy(cart.header + 0x50, "VIRTUAL  THE        CARTRIDGE", 29);
    put_be32(cart.header + 0xA0, 0u);
    put_be32(cart.header + 0xA4, rom_size - 1u);
    if (ram_type != 0u) {
        cart.header[0xB0] = 'R'; cart.header[0xB1] = 'A'; cart.header[0xB2] = ram_type; cart.header[0xB3] = 0x20u;
        put_be32(cart.header + 0xB4, ram_first);
        put_be32(cart.header + 0xB8, ram_last);
    }
    memcpy(cart.header + 0xF0, region, strlen(region));
    uint16_t sum = 0u;
    for (uint32_t a = 0x200u; a < rom_size; a += 2u) sum = (uint16_t)(sum + ((rom_byte(a) << 8) | rom_byte(a + 1u)));
    cart.header[0x8E] = (uint8_t)(sum >> 8);
    cart.header[0x8F] = (uint8_t)sum;
    for (uint32_t i = 0; i < sizeof(cart.sram); i++) cart.sram[i] = (uint8_t)((i * 11u) ^ (i >> 8));
}

static uint32_t slot_addr(uint8_t low) { return ((uint32_t)(cart.hi & 0x7Fu) << 17) | ((uint32_t)cart.mid << 9) | ((uint32_t)low << 1); }

static bool c_power(bool on) {
    if (on && !cart.powered) cart.power_ons++;
    cart.powered = on && !cart.fault;
    if (!cart.powered) { cart.sram_on = false; cart.bank7 = 7u; }
    return cart.powered == on;
}
static bool c_powered(void)       { return cart.powered; }
static bool c_fault(void)         { return cart.fault; }
static bool c_inserted(void)      { return cart.inserted; }
static void c_ignore(bool on)     { (void)on; }
static void c_mid(uint8_t v)      { cart.mid = v; }
static void c_hi(uint8_t v)       { cart.hi = v; }
static void c_leds(bool a, bool e) { (void)a; (void)e; }

static uint16_t c_rom(uint8_t low) {
    assert(cart.powered);
    if (++cart.reads == cart.pull_at_read) cart.inserted = false;
    if (!cart.inserted) return 0xFFFFu;
    uint32_t a = slot_addr(low);
    if (a >= 0x380000u) a = (uint32_t)cart.bank7 * 0x80000u + (a - 0x380000u);
    return (uint16_t)((rom_byte(a) << 8) | rom_byte(a + 1u));
}
static void c_time(uint8_t reg, uint8_t val) {
    if (reg == 0x78u) cart.sram_on = (val & 1u) != 0u;
    if (reg == 0x7Fu) cart.bank7 = val;
}
static uint8_t c_sram(uint8_t low, bool odd) {
    uint32_t a = slot_addr(low) + (odd ? 1u : 0u);
    assert(cart.powered && cart.sram_on && a >= 0x200000u && a <= 0x20FFFFu);
    return cart.sram[a - 0x200000u];
}
static void c_sram_write(uint8_t low, uint8_t val, bool odd) {
    (void)low; (void)val; (void)odd;
    assert(!"the console wrote to a cartridge");
}

static const dg64_hal_t CART_HAL = {
    .power_set = c_power, .is_powered = c_powered, .is_fault = c_fault, .is_cart_inserted = c_inserted,
    .bus_oe_set = c_ignore, .set_reset_n = c_ignore, .latch_mid = c_mid, .latch_hi = c_hi, .rom_read_word = c_rom,
    .time_write_byte = c_time, .sram_read_byte = c_sram, .sram_write_byte = c_sram_write, .set_leds = c_leds,
};

/* ------------------------------------------------------------------ wire */
typedef enum { WIRE_OK, WIRE_DROP, WIRE_BIT_ERROR, WIRE_CUT_SHORT, WIRE_LATE, WIRE_COMMAND_LOST } wire_fault_t;

static struct {
    bool     connected, silent, old_firmware;
    uint8_t  fifo[8192];
    uint32_t rd, wr;
    uint8_t  late[JECD_FRAME_MAX];
    uint32_t late_len;
    uint32_t replies;                 /* counts READ replies */
    uint32_t fault_every;
    uint32_t faults;
    wire_fault_t next;                /* walks through all kinds */
    uint32_t unplug_at_reply;
    uint32_t timeouts;
    uint32_t noise_byte;
} wire;

static dg64_dock_t dock;

static void to_console(const uint8_t *d, uint32_t len) {
    for (uint32_t i = 0; i < len; i++) wire.fifo[wire.wr++ % sizeof(wire.fifo)] = d[i];
    assert(wire.wr - wire.rd <= sizeof(wire.fifo));
}

static void dock_send(void *ctx, const uint8_t *frame, uint32_t len) {
    (void)ctx;
    if (wire.old_firmware && frame[4] == JECD_CMD_PING) {
        const uint8_t pong[5] = { JECD_DOCK_GENESIS_64, 'D', 'G', '6', '4' };
        uint8_t old[32];
        to_console(old, (uint32_t)jecd_encode_frame(JECD_CMD_PING, 0u, pong, 5u, old, sizeof(old)));
        return;
    }
    bool is_read = frame[4] == JECD_CMD_READ_ROM || frame[4] == JECD_CMD_READ_SRAM;
    wire_fault_t f = WIRE_OK;
    if (is_read && ++wire.replies == wire.unplug_at_reply) wire.connected = false;
    if (is_read && wire.fault_every != 0u && wire.replies % wire.fault_every == 0u) {
        f = wire.next;
        wire.faults++;
        wire.next = (wire.next == WIRE_LATE) ? WIRE_DROP : (wire_fault_t)(wire.next + 1);
    }
    uint8_t copy[JECD_FRAME_MAX];
    memcpy(copy, frame, len);
    if (f == WIRE_DROP) return;
    if (f == WIRE_LATE) { memcpy(wire.late, frame, len); wire.late_len = len; return; }
    if (f == WIRE_BIT_ERROR) copy[len / 2u] ^= 0x10u;
    if (f == WIRE_CUT_SHORT) len -= len / 3u;
    to_console(copy, len);
}

static bool w_send(void *ctx, const uint8_t *data, uint32_t len) {
    (void)ctx;
    if (!wire.connected) return false;
    assert(len >= 5u && data[4] != JECD_CMD_WRITE_SRAM);
    if (wire.silent) return true;
    dg64_dock_receive(&dock, data, len, vb.now_ms);
    dg64_dock_poll(&dock, vb.now_ms, false, wire.connected);
    return true;
}

static int w_receive(void *ctx, uint8_t *buf, uint32_t max, uint32_t timeout_ms) {
    (void)ctx;
    if (wire.noise_byte) { buf[0] = (uint8_t)wire.noise_byte; return 1; }
    if (wire.rd == wire.wr) {
        if (!wire.connected) { dg64_dock_poll(&dock, vb.now_ms, false, false); return -1; }
        vb.now_ms += timeout_ms;
        wire.timeouts++;
        dg64_dock_poll(&dock, vb.now_ms, false, true);
        if (wire.late_len > 0u) { /* arrives when the client has given up on it */
            to_console(wire.late, wire.late_len);
            wire.late_len = 0u;
        }
        return 0;
    }
    uint32_t n = 0u;
    while (n < max && wire.rd != wire.wr) buf[n++] = wire.fifo[wire.rd++ % sizeof(wire.fifo)];
    return (int)n;
}

static const jes68k_dock_io_t IO = { .send = w_send, .receive = w_receive, .ctx = NULL };

static jes68k_sys_state_t sys;
static uint32_t progress_done, progress_total, cancel_at;

static bool on_progress(void *ctx, uint32_t done, uint32_t total) {
    (void)ctx;
    assert(done >= progress_done && done <= total && vb.cpu_hold);
    progress_done  = done;
    progress_total = total;
    return cancel_at == 0u || done < cancel_at;
}

static void plug_in(void) {
    memset(&wire, 0, sizeof(wire));
    wire.connected = true;
    wire.next      = WIRE_DROP;
    dg64_dock_init(&dock, &CART_HAL, dock_send, NULL);
    vb_reset(JES68K_MODE_NETBSD_VIRT68K);
    vb.rom_byte = rom_byte;
    jes68k_sys_init(&sys, &vb_hal);
    progress_done = progress_total = cancel_at = 0u;
}

static int start(jes68k_dock_cart_t *c) { return jes68k_dock_start(&IO, &sys, &vb_hal, &vb_ipc, c, on_progress, NULL); }

static void check_rom(uint32_t size) {
    assert(vb.wrong == 0u && vb.violations == 0u);
    for (uint32_t a = 0; a < size && a < VB_LOW_BYTES; a++) assert(vb.low[a] == rom_byte(a));
    for (uint32_t kb = VB_LOW_BYTES >> 10; kb < (size >> 10); kb++) assert(vb.kb_ok[kb] >= 1024u);
}

static void check_ram(uint32_t first, uint32_t last, uint32_t step) {
    for (uint32_t i = 0; i < JES68K_GEN_RAM_SIZE; i++) {
        uint32_t a = 0x200000u + i;
        bool fitted = last != 0u && a >= first && a <= last && ((a - first) % step) == 0u;
        assert(vb_byte(JES68K_GEN_RAM_ADDR + i) == (fitted ? cart.sram[i] : 0xFFu));
    }
}

static void check_params(uint32_t size, uint32_t first, uint32_t last, uint32_t flags) {
    const uint32_t want[8] = { 0x4A47454Eu, 1u, size, first, last, flags, 0u, 0u };
    for (uint32_t i = 0; i < 8u; i++) assert(vb_word(0x00810000u + 4u * i) == want[i]);
}

/* After every failure: no 5 V in the slot, CPU held, and nothing that looks like a complete game */
static void check_failed(void) {
    assert(!cart.powered && vb.releases == 0u && vb.violations == 0u);
    assert(vb_word(JES68K_GEN_PARAM_ADDR) != JES68K_GEN_PARAM_MAGIC);
}

int test_dock_client_main(void) {
    static jes68k_dock_cart_t c;
    bool present = true;

    /* 1. Dock not there, dock without a cartridge */
    make_cart(0x20000u, 0u, 0u, 0u, "JUE");
    plug_in();
    wire.connected = false;
    assert(jes68k_dock_ping(&IO, &present) == JES68K_DOCK_ERR_GONE && !present);
    assert(start(&c) == JES68K_DOCK_ERR_GONE);
    plug_in();
    cart.inserted = false;
    assert(jes68k_dock_ping(&IO, &present) == 0 && !present);
    assert(jes68k_dock_identify(&IO, &c) == JES68K_DOCK_ERR_NO_CART);
    assert(start(&c) == JES68K_DOCK_ERR_NO_CART);
    assert(cart.power_ons == 0u && vb.flash_loads == 0u); /* the running bitstream was not touched for nothing */
    check_failed();
    printf("  [PASS] No dock / no cartridge: said so, slot never switched on, bitstream not touched\n");

    /* 2. Title for the menu */
    plug_in();
    cart.inserted = true;
    assert(jes68k_dock_ping(&IO, &present) == 0 && present && cart.power_ons == 0u);
    assert(jes68k_dock_identify(&IO, &c) == 0);
    assert(strcmp(c.title, "VIRTUAL THE CARTRIDGE") == 0 && c.rom_size == 0x20000u);
    assert(cart.power_ons == 1u && !cart.powered);
    printf("  [PASS] Title read for the menu, slot off again\n");

    /* 3. 4 MB with 32 KB battery RAM on the odd bytes, start to finish */
    make_cart(0x400000u, 0xF8u, 0x200001u, 0x20FFFFu, "U");
    plug_in();
    assert(start(&c) == 0);
    assert(vb.running_mode == JES68K_MODE_SEGA_GENESIS && sys.active_mode == JES68K_MODE_SEGA_GENESIS);
    assert(!vb.cpu_hold && vb.releases == 1u && !vb.overlay_en && !vb.bootrom_unmap);
    assert(!cart.powered && cart.power_ons == 1u && !cart.sram_on);
    assert(c.ram_copied && c.checksum_ok && progress_done == progress_total && progress_total == 0x400000u + 0x8000u);
    check_rom(0x400000u);
    check_ram(0x200001u, 0x20FFFFu, 2u);
    check_params(0x400000u, 0x200001u, 0x20FFFFu, 1u);
    printf("  [PASS] 4 MB cartridge with battery RAM: every byte, parameter block, bitstream, start; slot off\n");

    /* 4. The wire loses, damages, cuts and delays replies */
    make_cart(0x80000u, 0xE0u, 0x200000u, 0x203FFFu, "E");
    plug_in();
    wire.fault_every = 7u;
    assert(start(&c) == 0);
    assert(wire.faults > 60u);
    check_rom(0x80000u);
    check_ram(0x200000u, 0x203FFFu, 1u);
    check_params(0x80000u, 0x200000u, 0x203FFFu, 3u);
    assert(!cart.powered);
    printf("  [PASS] %u lost, damaged, cut-off and late replies: still every byte right\n", (unsigned)wire.faults);

    /* 5. Cartridge pulled / dock unplugged / stopped by the user in the middle */
    make_cart(0x80000u, 0u, 0u, 0u, "J");
    plug_in();
    cart.pull_at_read = 100000u;
    assert(start(&c) == JES68K_DOCK_ERR_NO_CART);
    check_failed();
    make_cart(0x80000u, 0u, 0u, 0u, "J");
    plug_in();
    wire.unplug_at_reply = 200u;
    assert(start(&c) == JES68K_DOCK_ERR_GONE);
    check_failed();
    plug_in();
    assert(start(&c) == 0);  /* a whole game is in SDRAM, */
    vb.keeps_sdram = true;   /* and still is when the next copy fails */
    vb.releases = 0u;
    progress_done = 0u;
    cancel_at = 0x10000u;
    assert(start(&c) == JES68K_DOCK_ERR_CANCELLED);
    check_failed();
    printf("  [PASS] Cartridge pulled, dock unplugged, copy stopped: error, CPU held, slot off, no parameter block\n");

    /* 6. A dock that hangs, and one that sends rubbish without end */
    plug_in();
    wire.silent = true;
    assert(jes68k_dock_ping(&IO, &present) == JES68K_DOCK_ERR_TIMEOUT && !present && wire.timeouts == 1u);
    assert(start(&c) == JES68K_DOCK_ERR_TIMEOUT && vb.now_ms < 5000u);
    check_failed();
    wire.noise_byte = 'J';
    assert(start(&c) == JES68K_DOCK_ERR_TIMEOUT);
    check_failed();
    /* It fails again and again on the same block */
    plug_in();
    wire.fault_every = 1u;
    assert(start(&c) == JES68K_DOCK_ERR_TIMEOUT);
    check_failed();
    printf("  [PASS] Dock that hangs or sends rubbish: gives up\n");

    /* The first dock firmware switched the 5 V in an order that can damage a battery save: not even a probe */
    plug_in();
    wire.old_firmware = true;
    cart.power_ons = 0u;
    assert(jes68k_dock_ping(&IO, &present) == JES68K_DOCK_ERR_WRONG && !present);
    assert(start(&c) == JES68K_DOCK_ERR_WRONG && cart.power_ons == 0u);
    printf("  [PASS] Dock with the first firmware is refused, slot never switched on\n");

    /* 7. SDRAM fault, overload, unusable headers */
    make_cart(0x20000u, 0u, 0u, 0u, "J");
    for (uint32_t line = 2u; line <= 16u; line++) { /* every address line that a 128 KB cartridge uses */
        plug_in();
        vb.stuck_low = 1u << line;
        assert(start(&c) == JES68K_DOCK_ERR_SDRAM);
        check_failed();
    }
    make_cart(0x80000u, 0u, 0u, 0u, "J");
    plug_in();
    cart.fault = true;
    assert(start(&c) == JES68K_DOCK_ERR_FAULT);
    check_failed();
    cart.fault = false;
    plug_in();
    put_be32(cart.header + 0xA4, 0xFFu);
    assert(start(&c) == JES68K_DOCK_ERR_BAD_SIZE);
    check_failed();
    memcpy(cart.header, "NINTENDO", 8);
    plug_in();
    assert(start(&c) == JES68K_DOCK_ERR_BAD_HEADER);
    check_failed();
    printf("  [PASS] Stuck SDRAM address lines, overloaded slot, wrong size and wrong header refused\n");

    /* 8. Bank-switched 5 MB, and header variants */
    make_cart(0x500000u, 0u, 0u, 0u, "4");
    plug_in();
    assert(start(&c) == 0 && !c.ram_copied);
    check_rom(0x500000u);
    check_ram(0u, 0u, 1u);
    check_params(0x500000u, 0u, 0u, 0u);
    make_cart(0x20000u, 0xF0u, 0x200000u, 0x203FFEu, "J"); /* even bytes; Japan only */
    cart.header[0x8E] ^= 1u;
    plug_in();
    assert(start(&c) == 0 && !c.checksum_ok);
    check_ram(0x200000u, 0x203FFEu, 2u);
    check_params(0x20000u, 0x200000u, 0x203FFEu, 5u);
    make_cart(0x20000u, 0xE0u, 0x200000u, 0x21FFFFu, "JUE"); /* more than the 64 KB of the layout */
    plug_in();
    assert(start(&c) == 0 && !c.ram_copied && c.header.has_ram);
    check_ram(0u, 0u, 1u);
    check_params(0x20000u, 0u, 0u, 0u);
    printf("  [PASS] 5 MB bank switching, RAM on even bytes, RAM outside the layout, region flags\n");

    /* 9. The same game again, straight after */
    uint32_t loads = vb.flash_loads, configs = vb.configs;
    assert(sys.fpga_used);
    vb.releases = 0u;
    progress_done = 0u;
    assert(jes68k_ipc_acquire_cpu_hold(&vb_ipc, vb_hal.delay_ms, 25u) && start(&c) == 0);
    assert(vb.flash_loads == loads && vb.configs == configs + 1u && vb.releases == 1u);
    check_params(0x20000u, 0u, 0u, 0u);
    printf("  [PASS] Same cartridge again: FPGA starts fresh from its flash, flash not written\n");

    printf("ALL CARTRIDGE DOCK CLIENT TESTS PASSED!\n");
    return 0;
}
