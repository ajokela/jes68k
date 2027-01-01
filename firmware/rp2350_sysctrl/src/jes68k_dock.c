#include "jes68k_dock.h"
#include "jes68k_genesis_boot.h"
#include "../../cart_dock_genesis/include/jecd_protocol.h"

#include <string.h>

#define TRIES       4u
#define PING_MS     100u
#define REPLY_MS    300u   /* the dock needs about 2 ms for 1 KB, the wire about 20 ms */
#define PROBE_MS    1000u  /* supply on, header, and perhaps supply off and on again */
#define BLOCK       JECD_MAX_PAYLOAD
#define SAMPLES     160u

/* One dock, one caller: static, because this is more than the stack of the RP2350 holds */
static struct {
    jecd_rx_t rx;
    uint8_t   in[64];
    uint32_t  in_pos, in_len;
    uint8_t   ram[JES68K_GEN_RAM_SIZE];
    uint32_t  sample_addr[SAMPLES], sample_word[SAMPLES];
    uint32_t  samples;
} g;

/* ---- questions and answers ---- */

static int wait_reply(
    const jes68k_dock_io_t *io, uint8_t want_cmd, uint32_t timeout_ms,
    uint8_t *status, const uint8_t **payload, uint16_t *plen
) {
    uint32_t received = 0u;
    while (true) {
        while (g.in_pos < g.in_len) {
            uint8_t cmd = 0u;
            jecd_rx_add(&g.rx, g.in[g.in_pos++]);
            while (jecd_rx_take(&g.rx, &cmd, status, payload, plen)) {
                if (cmd == want_cmd) return 0;
            }
        }
        if (received > 8u * JECD_FRAME_MAX) return JES68K_DOCK_ERR_TIMEOUT; /* only rubbish */
        int n = io->receive(io->ctx, g.in, (uint32_t)sizeof(g.in), timeout_ms);
        if (n < 0) return JES68K_DOCK_ERR_GONE;
        if (n == 0) return JES68K_DOCK_ERR_TIMEOUT;
        g.in_pos  = 0u;
        g.in_len  = (uint32_t)n;
        received += (uint32_t)n;
    }
}

static bool send_command(const jes68k_dock_io_t *io, uint8_t cmd, const uint8_t *payload, uint16_t plen) {
    uint8_t f[JECD_HEADER_LEN + 6u + 2u];
    int n = jecd_encode_frame(cmd, 0u, payload, plen, f, (uint32_t)sizeof(f));
    return n > 0 && io->send(io->ctx, f, (uint32_t)n);
}

/*
 * A reply does not say which block it carries. So after a lost one the next question must not go out before it is sure
 * that no old reply is still on its way: the dock answers in order, and when the answer to a PING is here, everything
 * before it is too.
 */
static int sync_dock(const jes68k_dock_io_t *io, uint32_t tries, bool *out_cart) {
    int rc = JES68K_DOCK_ERR_TIMEOUT;
    for (uint32_t t = 0u; t < tries && rc == JES68K_DOCK_ERR_TIMEOUT; t++) {
        uint8_t st = 0u;
        const uint8_t *p = NULL;
        uint16_t n = 0u;
        jecd_rx_reset(&g.rx);
        g.in_pos = g.in_len = 0u;
        if (!send_command(io, JECD_CMD_PING, NULL, 0u)) return JES68K_DOCK_ERR_GONE;
        rc = wait_reply(io, JECD_CMD_PING, PING_MS, &st, &p, &n);
        if (rc == 0) {
            if (st != JECD_ST_OK || n < 6u || p[0] != JECD_DOCK_GENESIS_64) return JES68K_DOCK_ERR_WRONG;
            if (out_cart) *out_cart = (p[5] & JECD_PING_CART) != 0u;
        }
    }
    return rc;
}

static int status_to_error(uint8_t st) {
    switch (st) {
    case JECD_ST_OK:          return 0;
    case JECD_ST_NO_CART:
    case JECD_ST_NOT_OPEN:    return JES68K_DOCK_ERR_NO_CART; /* the dock has switched the slot off meanwhile */
    case JECD_ST_FAULT:       return JES68K_DOCK_ERR_FAULT;
    case JECD_ST_BAD_HEADER:  return JES68K_DOCK_ERR_BAD_HEADER;
    default:                  return JES68K_DOCK_ERR_WRONG;
    }
}

static int ask(
    const jes68k_dock_io_t *io, uint8_t cmd, const uint8_t *req, uint16_t req_len, uint32_t timeout_ms,
    const uint8_t **out, uint16_t want_len
) {
    int rc = JES68K_DOCK_ERR_TIMEOUT;
    for (uint32_t t = 0u; t < TRIES && rc == JES68K_DOCK_ERR_TIMEOUT; t++) {
        uint8_t st = 0u;
        uint16_t n = 0u;
        if (t > 0u) {
            rc = sync_dock(io, TRIES, NULL);
            if (rc != 0) return rc;
        }
        if (!send_command(io, cmd, req, req_len)) return JES68K_DOCK_ERR_GONE;
        rc = wait_reply(io, cmd, timeout_ms, &st, out, &n);
        if (rc == 0) {
            rc = status_to_error(st);
            if (rc == 0 && n != want_len) rc = JES68K_DOCK_ERR_WRONG;
        }
    }
    return rc;
}

static int read_block(const jes68k_dock_io_t *io, uint8_t cmd, uint32_t off, uint32_t len, const uint8_t **out) {
    const uint8_t req[6] = {
        (uint8_t)off, (uint8_t)(off >> 8), (uint8_t)(off >> 16), (uint8_t)(off >> 24), (uint8_t)len, (uint8_t)(len >> 8)
    };
    return ask(io, cmd, req, 6u, REPLY_MS, out, (uint16_t)len);
}

/* ---- the cartridge ---- */

/* The overseas name is in plain letters on nearly all cartridges, the domestic one often is not */
static void make_title(const uint8_t *hdr, char *out, uint32_t cap) {
    uint32_t n = 0u;
    for (uint32_t field = 0x50u; n == 0u; field -= 0x30u) {
        bool space = false;
        for (uint32_t i = 0u; i < 48u && n + 2u < cap; i++) {
            char c = (char)hdr[field + i];
            if (c > ' ' && c < 0x7F) {
                if (space && n > 0u) out[n++] = ' ';
                out[n++] = c;
                space = false;
            } else {
                space = true;
            }
        }
        if (field == 0x20u) break;
    }
    out[n] = '\0';
    if (n == 0u) memcpy(out, "(no name)", 10u);
}

/* Slot on, header read and checked */
static int open_cart(const jes68k_dock_io_t *io, jes68k_dock_cart_t *out) {
    const uint8_t *p = NULL;
    memset(out, 0, sizeof(*out));
    int rc = ask(io, JECD_CMD_PROBE_CART, NULL, 0u, PROBE_MS, &p, 52u);
    if (rc != 0) return rc;
    out->rom_size = genesis_be32(p + 48); /* the dock has worked it out from the header */
    if (out->rom_size > JES68K_GEN_ROM_MAX || out->rom_size < GENESIS_HEADER_ADDR + GENESIS_HEADER_LEN) {
        return JES68K_DOCK_ERR_BAD_SIZE;
    }
    rc = read_block(io, JECD_CMD_READ_ROM, GENESIS_HEADER_ADDR, GENESIS_HEADER_LEN, &p);
    if (rc != 0) return rc;
    if (!genesis_parse_header(p, &out->header)) return JES68K_DOCK_ERR_BAD_HEADER;
    make_title(p, out->title, (uint32_t)sizeof(out->title));
    return 0;
}

/* On every way out. If even this fails, the dock switches the slot off by itself after a few seconds. */
static void close_cart(const jes68k_dock_io_t *io) {
    const uint8_t *p = NULL;
    (void)ask(io, JECD_CMD_POWER_OFF, NULL, 0u, PROBE_MS, &p, 0u);
}

/* ---- to SDRAM ---- */

static void write_block(const jes68k_ipc_hal_t *ipc, uint32_t addr, const uint8_t *data, uint32_t len, bool sample) {
    jes68k_ipc_set_addr(ipc, addr);
    jes68k_ipc_write_stream(ipc, data, len);
    if (sample && len >= 4u && g.samples < SAMPLES) {
        g.sample_addr[g.samples]   = addr;
        g.sample_word[g.samples++] = genesis_be32(data);
    }
}

static bool samples_ok(const jes68k_ipc_hal_t *ipc) {
    for (uint32_t i = 0u; i < g.samples; i++) {
        uint32_t w = 0u;
        if (jes68k_ipc_read_word(ipc, g.sample_addr[i], &w) != 0 || w != g.sample_word[i]) return false;
    }
    return true;
}

static int copy_rom(
    const jes68k_dock_io_t *io, const jes68k_ipc_hal_t *ipc, jes68k_dock_cart_t *c,
    jes68k_dock_progress_fn progress, void *progress_ctx, uint32_t total
) {
    const uint32_t size = (c->rom_size + 1u) & ~1u; /* the slot is 16 bits wide */
    const uint32_t every = (size / BLOCK) / (SAMPLES / 2u) + 1u;
    uint16_t sum = 0u;
    for (uint32_t off = 0u; off < size; off += BLOCK) {
        const uint8_t *p = NULL;
        uint32_t n = (size - off < BLOCK) ? (size - off) : BLOCK;
        int rc = read_block(io, JECD_CMD_READ_ROM, off, n, &p);
        if (rc != 0) return rc;
        for (uint32_t i = (off == 0u) ? 0x200u : 0u; i + 1u < n; i += 2u) {
            sum = (uint16_t)(sum + (((uint32_t)p[i] << 8) | p[i + 1u]));
        }
        write_block(ipc, JES68K_GEN_ROM_ADDR + off, p, n, (off / BLOCK) % every == 0u || off + n == size);
        if (progress && !progress(progress_ctx, off + n, total)) return JES68K_DOCK_ERR_CANCELLED;
    }
    c->checksum_ok = (sum == c->header.checksum);
    return 0;
}

static uint32_t ram_bytes(const genesis_header_t *h) {
    return (h->ram_last - h->ram_first) / ((h->ram_odd || h->ram_even) ? 2u : 1u) + 1u;
}

static int copy_ram(
    const jes68k_dock_io_t *io, const jes68k_ipc_hal_t *ipc, jes68k_dock_cart_t *c,
    jes68k_dock_progress_fn progress, void *progress_ctx, uint32_t done, uint32_t total
) {
    const genesis_header_t *h = &c->header;
    const uint32_t bytes  = ram_bytes(h);
    const uint32_t stride = (h->ram_odd || h->ram_even) ? 2u : 1u;
    memset(g.ram, 0xFF, sizeof(g.ram));
    for (uint32_t off = 0u; off < bytes; off += BLOCK) {
        const uint8_t *p = NULL;
        uint32_t n = (bytes - off < BLOCK) ? (bytes - off) : BLOCK;
        int rc = read_block(io, JECD_CMD_READ_SRAM, off, n, &p);
        if (rc != 0) return rc;
        for (uint32_t i = 0u; i < n; i++) {
            uint32_t a = h->ram_first - JES68K_GEN_RAM_CART_BASE + (off + i) * stride;
            if (h->ram_odd)  a |= 1u;
            if (h->ram_even) a &= ~1u;
            g.ram[a & (JES68K_GEN_RAM_SIZE - 1u)] = p[i];
        }
        if (progress && !progress(progress_ctx, done + off + n, total)) return JES68K_DOCK_ERR_CANCELLED;
    }
    for (uint32_t off = 0u; off < sizeof(g.ram); off += BLOCK) {
        write_block(ipc, JES68K_GEN_RAM_ADDR + off, g.ram + off, BLOCK, true);
    }
    c->ram_copied = true;
    return 0;
}

/* ---- public ---- */

int jes68k_dock_ping(const jes68k_dock_io_t *io, bool *out_cart_present) {
    bool cart = false;
    int rc = sync_dock(io, 1u, &cart);
    if (out_cart_present) *out_cart_present = (rc == 0) && cart;
    return rc;
}

int jes68k_dock_identify(const jes68k_dock_io_t *io, jes68k_dock_cart_t *out) {
    int rc = sync_dock(io, TRIES, NULL);
    if (rc != 0) return rc;
    rc = open_cart(io, out);
    close_cart(io);
    return rc;
}

int jes68k_dock_copy(
    const jes68k_dock_io_t  *io,
    const jes68k_ipc_hal_t  *ipc,
    jes68k_dock_cart_t      *out,
    jes68k_dock_progress_fn  progress,
    void                   *progress_ctx
) {
    int rc = sync_dock(io, TRIES, NULL);
    if (rc != 0) return rc;
    jes68k_genesis_begin(ipc);
    g.samples = 0u;
    rc = open_cart(io, out);
    if (rc == 0) {
        const bool ram = jes68k_genesis_ram_usable(&out->header);
        const uint32_t rom_bytes = (out->rom_size + 1u) & ~1u;
        const uint32_t total = rom_bytes + (ram ? ram_bytes(&out->header) : 0u);
        rc = copy_rom(io, ipc, out, progress, progress_ctx, total);
        if (rc == 0 && ram) rc = copy_ram(io, ipc, out, progress, progress_ctx, rom_bytes, total);
    }
    close_cart(io);
    if (rc != 0) return rc;
    if (!samples_ok(ipc)) return JES68K_DOCK_ERR_SDRAM;
    rc = jes68k_genesis_finish(ipc, &out->header, out->rom_size);
    return (rc == 0) ? 0 : (rc == -6) ? JES68K_DOCK_ERR_SAVE : JES68K_DOCK_ERR_SDRAM;
}

int jes68k_dock_start(
    const jes68k_dock_io_t  *io,
    jes68k_sys_state_t      *sys,
    const jes68k_sys_hal_t  *sys_hal,
    const jes68k_ipc_hal_t  *ipc,
    jes68k_dock_cart_t      *out,
    jes68k_dock_progress_fn  progress,
    void                   *progress_ctx
) {
    bool cart = false;
    int rc = sync_dock(io, TRIES, &cart);
    if (rc != 0) return rc;
    if (!cart) return JES68K_DOCK_ERR_NO_CART;
    rc = jes68k_menu_prepare_system(sys, sys_hal, ipc, JES68K_MODE_SEGA_GENESIS);
    if (rc != 0) return rc;

    jes68k_ipc_tty_puts(ipc, "\r\n\x1B[1;32m[JES-68K] Copying the cartridge in the dock. Leave it in.\x1B[0m\r\n");
    rc = jes68k_dock_copy(io, ipc, out, progress, progress_ctx);
    if (rc != 0) return rc;
    if (!out->checksum_ok) jes68k_ipc_tty_puts(ipc, "\r\n  The checksum in its header does not match. A few games are like that.\r\n");
    if (out->header.has_ram && !out->ram_copied) {
        jes68k_ipc_tty_puts(ipc, "\r\n  Its battery RAM is not where the console expects it: the game starts without it.\r\n");
    }

    jes68k_ipc_set_overlay(ipc, false, false);
    jes68k_ipc_tty_puts(ipc, "\r\n\x1B[1;32m[JES-68K] Copied and checked. The slot is off. Starting.\x1B[0m\r\n");
    jes68k_ipc_set_cpu_hold(ipc, false);
    sys->fpga_used = true;
    return 0;
}
