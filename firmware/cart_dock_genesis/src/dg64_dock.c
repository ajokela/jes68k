#include "dg64_dock.h"
#include <string.h>

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t le16(const uint8_t *p) { return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8)); }

static void reply(dg64_dock_t *d, uint8_t cmd, uint8_t status, const uint8_t *payload, uint16_t plen) {
    int n = jecd_encode_frame(cmd, status, payload, plen, d->frame, (uint32_t)sizeof(d->frame));
    if (n > 0) d->send(d->send_ctx, d->frame, (uint32_t)n);
}

/* JECD_ST_OK while the slot is on and in order; otherwise it is switched off */
static uint8_t slot_state(dg64_dock_t *d) {
    const dg64_hal_t *h = d->reader.hal;
    if (!d->reader.session_open) return JECD_ST_NOT_OPEN;
    uint8_t st = !h->is_cart_inserted() ? JECD_ST_NO_CART : h->is_fault() ? JECD_ST_FAULT : JECD_ST_OK;
    if (st != JECD_ST_OK) {
        dg64_power_down(&d->reader);
        if (st == JECD_ST_FAULT) h->set_leds(false, true);
    }
    return st;
}

static uint8_t do_probe(dg64_dock_t *d) {
    int up = dg64_power_up(&d->reader);
    if (up != 0) return (up == -1) ? JECD_ST_NO_CART : JECD_ST_FAULT;
    bool good = (dg64_probe_header(&d->reader, &d->cart) == 0);
    uint8_t st = slot_state(d);
    if (st != JECD_ST_OK) return st;
    if (!good) {
        dg64_power_down(&d->reader);
        d->reader.hal->set_leds(false, true);
        return JECD_ST_BAD_HEADER;
    }
    memset(d->chunk, 0, 52u);
    memcpy(d->chunk, d->cart.domestic_name, 48u);
    d->chunk[48] = (uint8_t)(d->cart.rom_size >> 24);
    d->chunk[49] = (uint8_t)(d->cart.rom_size >> 16);
    d->chunk[50] = (uint8_t)(d->cart.rom_size >> 8);
    d->chunk[51] = (uint8_t)(d->cart.rom_size);
    return JECD_ST_OK;
}

/* READ_ROM and READ_SRAM: LE32 offset + LE16 length. READ_SRAM without a payload = the whole RAM up to 1 KB. */
static uint8_t do_read(dg64_dock_t *d, uint8_t cmd, const uint8_t *payload, uint16_t plen, uint16_t *out_len) {
    uint8_t st = slot_state(d);
    if (st != JECD_ST_OK) return st;
    uint32_t off = 0u, len = d->cart.sram_size;
    if (plen == 6u) {
        off = le32(payload);
        len = le16(payload + 4);
    } else if (plen != 0u || cmd != JECD_CMD_READ_SRAM) {
        return JECD_ST_BAD_REQUEST;
    }
    if (len > JECD_MAX_PAYLOAD) return JECD_ST_BAD_REQUEST;
    int rc = (cmd == JECD_CMD_READ_ROM) ? dg64_read_rom_range(&d->reader, &d->cart, off, d->chunk, len)
                                        : dg64_read_sram_range(&d->reader, &d->cart, off, d->chunk, len);
    if (rc != 0) return JECD_ST_BAD_REQUEST;
    st = slot_state(d); /* pulled while it was read: what is in the buffer is not from the cartridge */
    if (st == JECD_ST_OK) *out_len = (uint16_t)len;
    return st;
}

static uint8_t do_write_sram(dg64_dock_t *d, const uint8_t *payload, uint16_t plen) {
    uint8_t st = slot_state(d);
    if (st != JECD_ST_OK) return st;
    if (plen <= 4u) return JECD_ST_BAD_REQUEST;
    if (dg64_write_sram_range(&d->reader, &d->cart, le32(payload), payload + 4, (uint32_t)plen - 4u) != 0) {
        return JECD_ST_BAD_REQUEST;
    }
    return slot_state(d);
}

static void handle_command(dg64_dock_t *d, uint8_t cmd, const uint8_t *payload, uint16_t plen, uint32_t now_ms) {
    const dg64_hal_t *h = d->reader.hal;
    uint8_t  st   = JECD_ST_OK;
    uint16_t olen = 0u;
    if (cmd != JECD_CMD_PING) d->use_ms = now_ms;
    switch (cmd) {
    case JECD_CMD_PING: {
        const uint8_t pong[6] = {
            JECD_DOCK_GENESIS_64, 'D', 'G', '6', '4',
            (uint8_t)((h->is_cart_inserted() ? JECD_PING_CART : 0u) | (d->reader.session_open ? JECD_PING_POWERED : 0u))
        };
        reply(d, cmd, JECD_ST_OK, pong, sizeof(pong));
        return;
    }
    case JECD_CMD_POWER_OFF:
        dg64_power_down(&d->reader);
        break;
    case JECD_CMD_PROBE_CART:
        st = do_probe(d);
        if (st == JECD_ST_OK) olen = 52u;
        break;
    case JECD_CMD_READ_ROM:
    case JECD_CMD_READ_SRAM:
        st = do_read(d, cmd, payload, plen, &olen);
        break;
    case JECD_CMD_WRITE_SRAM:
        st = do_write_sram(d, payload, plen);
        break;
    default:
        return;
    }
    reply(d, cmd, st, d->chunk, olen);
}

void dg64_dock_init(dg64_dock_t *d, const dg64_hal_t *hal, dg64_send_fn send, void *send_ctx) {
    memset(d, 0, sizeof(*d));
    d->send     = send;
    d->send_ctx = send_ctx;
    dg64_init(&d->reader, hal);
}

void dg64_dock_receive(dg64_dock_t *d, const uint8_t *data, uint32_t len, uint32_t now_ms) {
    if (len > 0u) d->rx_ms = now_ms;
    for (uint32_t i = 0; i < len; i++) {
        uint8_t cmd = 0u, status = 0u;
        const uint8_t *payload = NULL;
        uint16_t plen = 0u;
        jecd_rx_add(&d->rx, data[i]);
        while (jecd_rx_take(&d->rx, &cmd, &status, &payload, &plen)) {
            handle_command(d, cmd, payload, plen, now_ms);
        }
    }
}

void dg64_dock_poll(dg64_dock_t *d, uint32_t now_ms, bool action_pressed, bool host_connected) {
    if (d->rx.len > 0u && now_ms - d->rx_ms >= DG64_PARTIAL_FRAME_MS) jecd_rx_reset(&d->rx);
    if (slot_state(d) != JECD_ST_OK) return;
    if (action_pressed || !host_connected || now_ms - d->use_ms >= DG64_IDLE_OFF_MS) dg64_power_down(&d->reader);
}
