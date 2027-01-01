#include "jes68k_bt.h"

#include <stdio.h>
#include <string.h>

static bool addr_eq(const uint8_t a[6], const uint8_t b[6]) {
    return memcmp(a, b, 6u) == 0;
}

static void copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

void jes68k_bt_init(jes68k_bt_t *bt, const jes68k_bt_sink_t *sink) {
    if (!bt) return;
    memset(bt, 0, sizeof(*bt));
    bt->radio_enabled   = true;
    bt->classic_enabled = true;
    bt->ble_enabled     = true;
    bt->discoverable    = true;
    bt->scanning        = false;
    /* Locally-administered IEEE BD_ADDR matching JES-68K OUI 02:4A:45:53:68:BT */
    bt->local_addr[0] = 0x02u; bt->local_addr[1] = 0x4Au; bt->local_addr[2] = 0x45u;
    bt->local_addr[3] = 0x53u; bt->local_addr[4] = 0x68u; bt->local_addr[5] = 0xB7u;
    copy_str(bt->local_name, sizeof(bt->local_name), "JES-68K (68030)");
    jes68k_hid_kbd_init(&bt->kbd_decoder);
    if (sink) bt->sink = *sink;
}

void jes68k_bt_set_radio(jes68k_bt_t *bt, bool enable_classic, bool enable_ble) {
    if (!bt) return;
    bt->classic_enabled = enable_classic;
    bt->ble_enabled     = enable_ble;
    bt->radio_enabled   = enable_classic || enable_ble;
    if (!bt->radio_enabled) {
        bt->scanning     = false;
        bt->discoverable = false;
        for (uint32_t i = 0u; i < JES68K_BT_MAX_DEVICES; i++) {
            if (bt->devices[i].in_use && bt->devices[i].transport != JES68K_BT_TRANS_USB) {
                bt->devices[i].connected = false;
            }
        }
        jes68k_bt_set_gamepad_mask(bt, 0u, 0u);
        jes68k_bt_set_gamepad_mask(bt, 1u, 0u);
    }
}

void jes68k_bt_set_scanning(jes68k_bt_t *bt, bool enable) {
    if (!bt) return;
    bt->scanning = bt->radio_enabled && enable;
}

void jes68k_bt_set_discoverable(jes68k_bt_t *bt, bool enable) {
    if (!bt) return;
    bt->discoverable = bt->radio_enabled && enable;
}

static uint8_t alloc_player_slot(const jes68k_bt_t *bt) {
    bool p0_taken = false;
    for (uint32_t i = 0u; i < JES68K_BT_MAX_DEVICES; i++) {
        if (bt->devices[i].in_use && bt->devices[i].dev_class == JES68K_BT_DEV_GAMEPAD &&
            bt->devices[i].player_slot == 0u) {
            p0_taken = true;
        }
    }
    return p0_taken ? 1u : 0u;
}

int jes68k_bt_pair_device(
    jes68k_bt_t          *bt,
    const uint8_t        addr[6],
    jes68k_bt_transport_t transport,
    jes68k_bt_dev_class_t dev_class,
    jes68k_pad_profile_t  pad_profile,
    const char          *name,
    int8_t               rssi_dbm
) {
    if (!bt || !addr) return -1;
    if (transport == JES68K_BT_TRANS_CLASSIC && !bt->classic_enabled) return -2;
    if (transport == JES68K_BT_TRANS_BLE     && !bt->ble_enabled)     return -3;

    /* Update existing entry if already paired */
    int free_idx = -1;
    for (int i = 0; i < (int)JES68K_BT_MAX_DEVICES; i++) {
        if (bt->devices[i].in_use && addr_eq(bt->devices[i].addr, addr)) {
            jes68k_bt_device_t *d = &bt->devices[i];
            d->bonded      = true;
            d->connected   = true;
            d->transport   = transport;
            d->dev_class   = dev_class;
            d->pad_profile = pad_profile;
            d->rssi_dbm    = rssi_dbm;
            if (name && name[0]) copy_str(d->name, sizeof(d->name), name);
            return i;
        }
        if (!bt->devices[i].in_use && free_idx < 0) free_idx = i;
    }
    if (free_idx < 0) return -4; /* Bond table full */

    uint8_t assigned_slot = (dev_class == JES68K_BT_DEV_GAMEPAD) ? alloc_player_slot(bt) : 0u;
    jes68k_bt_device_t *d = &bt->devices[free_idx];
    memset(d, 0, sizeof(*d));
    d->in_use      = true;
    d->bonded      = true;
    d->connected   = true;
    memcpy(d->addr, addr, 6u);
    d->transport   = transport;
    d->dev_class   = dev_class;
    d->pad_profile = pad_profile;
    d->player_slot = assigned_slot;
    d->rssi_dbm    = rssi_dbm;
    d->battery_pct = (transport == JES68K_BT_TRANS_USB) ? 255u : 96u;
    copy_str(d->name, sizeof(d->name), (name && name[0]) ? name : "BT HID Device");
    bt->device_count++;
    return free_idx;
}

int jes68k_bt_set_connected(jes68k_bt_t *bt, const uint8_t addr[6], bool connected) {
    if (!bt || !addr) return -1;
    for (int i = 0; i < (int)JES68K_BT_MAX_DEVICES; i++) {
        if (bt->devices[i].in_use && addr_eq(bt->devices[i].addr, addr)) {
            bt->devices[i].connected = connected && (bt->radio_enabled || bt->devices[i].transport == JES68K_BT_TRANS_USB);
            if (!bt->devices[i].connected && bt->devices[i].dev_class == JES68K_BT_DEV_GAMEPAD) {
                jes68k_bt_set_gamepad_mask(bt, bt->devices[i].player_slot, 0u);
            }
            return i;
        }
    }
    return -2;
}

int jes68k_bt_unpair_device(jes68k_bt_t *bt, const uint8_t addr[6]) {
    if (!bt || !addr) return -1;
    for (int i = 0; i < (int)JES68K_BT_MAX_DEVICES; i++) {
        if (bt->devices[i].in_use && addr_eq(bt->devices[i].addr, addr)) {
            if (bt->devices[i].dev_class == JES68K_BT_DEV_GAMEPAD) {
                jes68k_bt_set_gamepad_mask(bt, bt->devices[i].player_slot, 0u);
            }
            memset(&bt->devices[i], 0, sizeof(bt->devices[i]));
            if (bt->device_count > 0u) bt->device_count--;
            return 0;
        }
    }
    return -2;
}

void jes68k_bt_unpair_all(jes68k_bt_t *bt) {
    if (!bt) return;
    memset(bt->devices, 0, sizeof(bt->devices));
    bt->device_count = 0u;
    jes68k_bt_set_gamepad_mask(bt, 0u, 0u);
    jes68k_bt_set_gamepad_mask(bt, 1u, 0u);
}

uint32_t jes68k_bt_connected_count(const jes68k_bt_t *bt) {
    if (!bt) return 0u;
    uint32_t n = 0u;
    for (uint32_t i = 0u; i < JES68K_BT_MAX_DEVICES; i++) {
        if (bt->devices[i].in_use && bt->devices[i].connected) n++;
    }
    return n;
}

uint32_t jes68k_bt_connected_gamepads(const jes68k_bt_t *bt) {
    if (!bt) return 0u;
    uint32_t n = 0u;
    for (uint32_t i = 0u; i < JES68K_BT_MAX_DEVICES; i++) {
        if (bt->devices[i].in_use && bt->devices[i].connected &&
            bt->devices[i].dev_class == JES68K_BT_DEV_GAMEPAD) {
            n++;
        }
    }
    return n;
}

/* ----------------------------------------------------------------------------
 * Seamless Keyboard Ingestion (Classic HID / BLE HOGP / USB Boot Keyboard)
 * ---------------------------------------------------------------------------- */
static bool key_in_list(uint8_t k, const uint8_t list[6]) {
    if (k == 0u) return false;
    for (int i = 0; i < 6; i++) {
        if (list[i] == k) return true;
    }
    return false;
}

static size_t apply_kbd_report(jes68k_bt_t *bt, const uint8_t report[8]) {
    /* 1. Emit raw HID key-up/key-down edges for native Mac ADB / Amiga CIA / Sun Type-4 / TI-68k */
    if (bt->sink.on_hid_key) {
        uint8_t mods = report[0];
        for (int i = 0; i < 6; i++) {
            uint8_t oldk = bt->prev_kbd_keys[i];
            if (oldk >= 4u && !key_in_list(oldk, &report[2])) {
                bt->sink.on_hid_key(bt->sink.ctx, oldk, mods, false);
            }
        }
        uint8_t changed = (uint8_t)(mods ^ bt->prev_kbd_mods);
        for (uint8_t b = 0u; b < 8u; b++) { /* after releases, before new keys: Ctrl, Shift, Alt, GUI are keys of their own: usages 0xE0..0xE7 */
            if ((changed >> b) & 1u) bt->sink.on_hid_key(bt->sink.ctx, (uint8_t)(0xE0u + b), mods, ((mods >> b) & 1u) != 0u);
        }
        for (int i = 0; i < 6; i++) {
            uint8_t newk = report[2 + i];
            if (newk >= 4u && !key_in_list(newk, bt->prev_kbd_keys)) {
                bt->sink.on_hid_key(bt->sink.ctx, newk, mods, true);
            }
        }
        bt->prev_kbd_mods = mods;
        memcpy(bt->prev_kbd_keys, &report[2], 6u);
    }

    /* 2. Translate into VT100/ANSI stream for NetBSD / Linux / OpenBSD / Boot Menu */
    uint8_t vt_buf[32];
    size_t n = jes68k_hid_kbd_process_report(&bt->kbd_decoder, report, vt_buf, sizeof(vt_buf));
    if (n > 0u && bt->sink.on_tty_bytes) {
        bt->sink.on_tty_bytes(bt->sink.ctx, vt_buf, n);
    }
    return n;
}

size_t jes68k_bt_ingest_kbd_report(jes68k_bt_t *bt, const uint8_t report[8]) {
    if (!bt || !report) return 0u;
    bt->rx_kbd_reports++;
    if (!bt->sink.filter_kbd) return apply_kbd_report(bt, report);
    uint8_t out[8];
    bt->sink.filter_kbd(bt->sink.ctx, report, out);
    return apply_kbd_report(bt, out);
}

void jes68k_bt_release_keys(jes68k_bt_t *bt) {
    static const uint8_t none[8] = { 0u };
    if (bt) (void)apply_kbd_report(bt, none);
}

/* ----------------------------------------------------------------------------
 * Seamless Mouse Ingestion (Classic HID / BLE HOGP / USB Boot Mouse)
 * Standard 3..4 byte HID boot mouse report: [buttons, int8 dx, int8 dy, (opt) int8 wheel]
 * ---------------------------------------------------------------------------- */
void jes68k_bt_ingest_mouse_report(jes68k_bt_t *bt, const uint8_t *report, size_t len) {
    if (!bt || !report || len < 3u) return;
    bt->rx_mouse_reports++;

    uint8_t buttons = report[0] & 0x07u;
    int8_t  dx      = (int8_t)report[1];
    int8_t  dy      = (int8_t)report[2];
    int8_t  wheel   = (len >= 4u) ? (int8_t)report[3] : 0;

    bt->mouse_buttons = buttons;
    bt->mouse_acc_dx  = (int16_t)(bt->mouse_acc_dx + dx);
    bt->mouse_acc_dy  = (int16_t)(bt->mouse_acc_dy + dy);

    if (bt->sink.on_mouse_event) {
        bt->sink.on_mouse_event(bt->sink.ctx, dx, dy, wheel, buttons);
    }
}

/* ----------------------------------------------------------------------------
 * Seamless Game Controller Decoder (Classic HID + BLE HOGP + USB Gamepads)
 * Maps D-Pad Hat Switch (0..7) + Left Analog Stick + Face/Shoulder/Start/Select
 * transparently into the 12-bit JES-68K / Sega Genesis 6-Button / Amiga Joystick mask!
 * ---------------------------------------------------------------------------- */
static uint16_t decode_hat_switch(uint8_t hat) {
    /* Standard USB/BT HID Hat Switch: 0=N, 1=NE, 2=E, 3=SE, 4=S, 5=SW, 6=W, 7=NW, >=8=center */
    switch (hat & 0x0Fu) {
    case 0u: return JES68K_PAD_UP;
    case 1u: return JES68K_PAD_UP    | JES68K_PAD_RIGHT;
    case 2u: return JES68K_PAD_RIGHT;
    case 3u: return JES68K_PAD_DOWN  | JES68K_PAD_RIGHT;
    case 4u: return JES68K_PAD_DOWN;
    case 5u: return JES68K_PAD_DOWN  | JES68K_PAD_LEFT;
    case 6u: return JES68K_PAD_LEFT;
    case 7u: return JES68K_PAD_UP    | JES68K_PAD_LEFT;
    default: return 0u;
    }
}

static uint16_t decode_analog_xy(uint8_t lx, uint8_t ly) {
    uint16_t m = 0u;
    if (lx < 0x40u) m |= JES68K_PAD_LEFT;
    if (lx > 0xC0u) m |= JES68K_PAD_RIGHT;
    if (ly < 0x40u) m |= JES68K_PAD_UP;
    if (ly > 0xC0u) m |= JES68K_PAD_DOWN;
    return m;
}

uint16_t jes68k_bt_decode_gamepad_report(
    jes68k_pad_profile_t profile,
    const uint8_t      *r,
    size_t              len
) {
    if (!r || len < 4u) return 0u;
    uint16_t mask = 0u;

    if (profile == JES68K_PAD_PROFILE_XBOX && len >= 14u) {
        /* Xbox One / Series X|S BLE HOGP Report (14-16 bytes):
         * [0..1]=LX16, [2..3]=LY16 (0x8000 center), [12]=hat (1=N..8=NW, 0=center), [13]=btn0, [14]=btn1 */
        uint8_t lx = r[1];
        uint8_t ly = r[3];
        mask |= decode_analog_xy(lx, ly);
        uint8_t xhat = r[12] & 0x0Fu;
        if (xhat >= 1u && xhat <= 8u) mask |= decode_hat_switch((uint8_t)(xhat - 1u));
        uint8_t b0 = r[13];
        uint8_t b1 = (len >= 15u) ? r[14] : 0u;
        /* Sega 6-button ergonomic mapping: X->A, A->B, B->C, Y->X, LB->Y, RB->Z, Menu->Start, View->Mode */
        if (b0 & 0x08u) mask |= JES68K_PAD_A;     /* Xbox X */
        if (b0 & 0x01u) mask |= JES68K_PAD_B;     /* Xbox A */
        if (b0 & 0x02u) mask |= JES68K_PAD_C;     /* Xbox B */
        if (b0 & 0x10u) mask |= JES68K_PAD_X;     /* Xbox Y */
        if (b0 & 0x40u) mask |= JES68K_PAD_Y;     /* LB */
        if (b0 & 0x80u) mask |= JES68K_PAD_Z;     /* RB */
        if (b1 & 0x08u) mask |= JES68K_PAD_START; /* Menu */
        if (b1 & 0x04u) mask |= JES68K_PAD_MODE;  /* View */
        if (b1 & 0x10u) mask |= JES68K_PAD_HOME;  /* Guide */
        return mask;
    }

    if (profile == JES68K_PAD_PROFILE_DS4 && len >= 8u) {
        /* Sony DualShock 4 / DualSense HID Report (offset 0 = LX, 1 = LY, 4 = hat+face, 5 = shoulders/options) */
        mask |= decode_analog_xy(r[0], r[1]);
        mask |= decode_hat_switch(r[4] & 0x0Fu);
        /* Face buttons: Square(0x10)->A, Cross(0x20)->B, Circle(0x40)->C, Triangle(0x80)->X */
        if (r[4] & 0x10u) mask |= JES68K_PAD_A;
        if (r[4] & 0x20u) mask |= JES68K_PAD_B;
        if (r[4] & 0x40u) mask |= JES68K_PAD_C;
        if (r[4] & 0x80u) mask |= JES68K_PAD_X;
        if (r[5] & 0x01u) mask |= JES68K_PAD_Y;     /* L1 */
        if (r[5] & 0x02u) mask |= JES68K_PAD_Z;     /* R1 */
        if (r[5] & 0x20u) mask |= JES68K_PAD_START; /* Options */
        if (r[5] & 0x10u) mask |= JES68K_PAD_MODE;  /* Share */
        if (r[6] & 0x01u) mask |= JES68K_PAD_HOME;  /* PS */
        return mask;
    }

    /* Generic / 8BitDo / Switch Pro / Standard USB+BT HID Gamepad:
     * [0]=LX (0x80 center), [1]=LY (0x80 center), [2]=Hat(low nibble) + Btn0..3(high nibble),
     * [3]=Btn4..11 (or [2]=Hat, [3]=Btn0..7, [4]=Btn8..15 when len>=5) */
    mask |= decode_analog_xy(r[0], r[1]);
    mask |= decode_hat_switch(r[2] & 0x0Fu);
    uint8_t b_lo = (len >= 5u) ? r[3] : ((uint8_t)((r[2] >> 4) | ((r[3] & 0x0Fu) << 4)));
    uint8_t b_hi = (len >= 5u) ? r[4] : (uint8_t)(r[3] >> 4);

    if (b_lo & 0x01u) mask |= JES68K_PAD_A;     /* South/West primary -> A/B/C */
    if (b_lo & 0x02u) mask |= JES68K_PAD_B;
    if (b_lo & 0x04u) mask |= JES68K_PAD_C;
    if (b_lo & 0x08u) mask |= JES68K_PAD_X;
    if (b_lo & 0x10u) mask |= JES68K_PAD_Y;     /* L1 */
    if (b_lo & 0x20u) mask |= JES68K_PAD_Z;     /* R1 */
    if (b_lo & 0x40u) mask |= JES68K_PAD_MODE;  /* Select / Mode */
    if (b_lo & 0x80u) mask |= JES68K_PAD_START; /* Start */
    if (b_hi & 0x01u) mask |= JES68K_PAD_MODE;
    if (b_hi & 0x02u) mask |= JES68K_PAD_START;
    if (len >= 5u && (b_hi & 0x10u)) mask |= JES68K_PAD_HOME; /* button 13, after the two stick buttons */
    return mask;
}

uint16_t jes68k_bt_ingest_gamepad_report(
    jes68k_bt_t         *bt,
    uint8_t             player_slot,
    jes68k_pad_profile_t profile,
    const uint8_t      *report,
    size_t              len
) {
    if (!bt || !report) return 0u;
    bt->rx_gamepad_reports++;
    uint16_t mask = jes68k_bt_decode_gamepad_report(profile, report, len);
    jes68k_bt_set_gamepad_mask(bt, player_slot, mask);
    return mask & 0x0FFFu;
}

void jes68k_bt_set_gamepad_mask(jes68k_bt_t *bt, uint8_t player_slot, uint16_t pad_mask) {
    if (!bt) return;
    uint8_t slot = player_slot & 1u;
    bt->pad_state[slot] = pad_mask & 0x0FFFu;
    if (bt->sink.on_gamepad_raw) bt->sink.on_gamepad_raw(bt->sink.ctx, slot, pad_mask);
    if (bt->sink.on_gamepad_state) {
        bt->sink.on_gamepad_state(bt->sink.ctx, slot, bt->pad_state[slot]);
    }
}

void jes68k_bt_ingest_console_rx(jes68k_bt_t *bt, const uint8_t *data, size_t len) {
    if (!bt || !data || len == 0u) return;
    bt->rx_console_bytes += (uint32_t)len;
    if (bt->sink.on_tty_bytes) {
        bt->sink.on_tty_bytes(bt->sink.ctx, data, len);
    }
}

bool jes68k_bt_led_state(const jes68k_bt_t *bt, uint32_t uptime_ms) {
    if (!bt || !bt->radio_enabled) return false;
    if (jes68k_bt_connected_count(bt) > 0u) return true; /* Solid Blue when connected */
    if (bt->scanning || bt->discoverable) return ((uptime_ms / 250u) & 1u) == 0u; /* 2 Hz pairing blink */
    return (uptime_ms % 2000u) < 120u; /* Subtle standby heartbeat */
}

static const char *trans_str(jes68k_bt_transport_t t) {
    switch (t) {
    case JES68K_BT_TRANS_CLASSIC: return "Classic";
    case JES68K_BT_TRANS_BLE:     return "BLE";
    case JES68K_BT_TRANS_USB:     return "USB";
    default:                     return "?";
    }
}

static const char *class_str(jes68k_bt_dev_class_t c) {
    switch (c) {
    case JES68K_BT_DEV_KEYBOARD: return "KBD";
    case JES68K_BT_DEV_MOUSE:    return "MOUSE";
    case JES68K_BT_DEV_GAMEPAD:  return "PAD";
    case JES68K_BT_DEV_COMBO:    return "KBD+MS";
    case JES68K_BT_DEV_CONSOLE:  return "SPP/NUS";
    default:                    return "HID";
    }
}

size_t jes68k_bt_format_status(const jes68k_bt_t *bt, char *dst, size_t cap) {
    if (!bt || !dst || cap == 0u) return 0u;
    int n = snprintf(dst, cap,
        "bt_radio=%s classic=%u ble=%u scan=%u disc=%u addr=%02X:%02X:%02X:%02X:%02X:%02X "
        "paired=%u conn=%u pad1=0x%03X pad2=0x%03X\r\n",
        bt->radio_enabled ? "ON" : "OFF",
        bt->classic_enabled ? 1u : 0u,
        bt->ble_enabled ? 1u : 0u,
        bt->scanning ? 1u : 0u,
        bt->discoverable ? 1u : 0u,
        bt->local_addr[0], bt->local_addr[1], bt->local_addr[2],
        bt->local_addr[3], bt->local_addr[4], bt->local_addr[5],
        (unsigned)bt->device_count,
        (unsigned)jes68k_bt_connected_count(bt),
        (unsigned)bt->pad_state[0],
        (unsigned)bt->pad_state[1]);
    return (n > 0) ? (size_t)n : 0u;
}

size_t jes68k_bt_format_devices(const jes68k_bt_t *bt, char *dst, size_t cap) {
    if (!bt || !dst || cap == 0u) return 0u;
    size_t pos = 0u;
    for (uint32_t i = 0u; i < JES68K_BT_MAX_DEVICES; i++) {
        const jes68k_bt_device_t *d = &bt->devices[i];
        if (!d->in_use) continue;
        int n = snprintf(dst + pos, cap - pos,
            "  [%u] %-20s %-7s %-7s %02X:%02X:%02X:%02X:%02X:%02X %s (%ddBm)\r\n",
            (unsigned)i, d->name, trans_str(d->transport), class_str(d->dev_class),
            d->addr[0], d->addr[1], d->addr[2], d->addr[3], d->addr[4], d->addr[5],
            d->connected ? "CONNECTED" : "BONDED", (int)d->rssi_dbm);
        if (n <= 0 || pos + (size_t)n >= cap) break;
        pos += (size_t)n;
    }
    if (pos == 0u) {
        int n = snprintf(dst, cap, "  (no paired Bluetooth/USB HID devices)\r\n");
        return (n > 0) ? (size_t)n : 0u;
    }
    return pos;
}

/* Host / Emulator / QEMU Unit-Test Stubs when built without Pico CYW43439 BTstack */
#if !defined(CYW43_ENABLE_BLUETOOTH)
bool jes68k_bt_cyw43_init(jes68k_bt_t *bt) {
    (void)bt;
    return true;
}

void jes68k_bt_cyw43_poll(void) {}

void jes68k_bt_cyw43_set_power(bool on) {
    (void)on;
}

void jes68k_bt_cyw43_start_pairing(void) {}

void jes68k_bt_cyw43_start_scan(void) {}

void jes68k_bt_cyw43_clear_bonds(void) {}

void jes68k_bt_cyw43_spp_putc(uint8_t ch) {
    (void)ch;
}
#endif /* !CYW43_ENABLE_BLUETOOTH */
