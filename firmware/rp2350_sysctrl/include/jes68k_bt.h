#ifndef JES68K_BT_H
#define JES68K_BT_H

#include "jes68k_hid_kbd.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * JES-68K — First-Class Built-In Bluetooth 5.2 (Classic BR/EDR + BLE)
 * & Seamless Multi-OS Hardware Input Bridge (Raspberry Pi RM2 / CYW43439)
 *
 * Architecture:
 *   All Bluetooth Classic + BLE radio management, pairing, bonding, reconnection,
 *   and HID/HOGP/SPP/NUS protocol handling run natively on the RP2350B + RM2
 *   (CYW43439) — completely transparent to every 68030 OS and ROM:
 *     - NetBSD / Linux / OpenBSD / Boot Menu : BT/USB Keyboard + SPP/NUS Console
 *     - Classic Mac System 7                 : BT/USB Keyboard + Mouse -> Native ADB
 *     - Amiga 3000 / AROS                    : BT/USB Keyboard + Mouse + BT Gamepad -> Native CIA/JOY0/JOY1
 *     - Sun-3/80 (SunOS 4.1.1)               : BT/USB Keyboard + Mouse -> Native Sun Type-4 / zsc0
 *     - Sega Genesis / Mega Drive            : BT/USB Game Controller -> Native 6-Button $A10003/$A10005
 *     - TI-89 / TI-92 Plus                   : BT/USB Keyboard -> Native TI-68k Key Matrix
 */

#ifdef __cplusplus
extern "C" {
#endif

#define JES68K_BT_MAX_DEVICES   8u
#define JES68K_BT_NAME_MAX      28u

/* Canonical 12-bit JES-68K / Sega Genesis 6-Button + Amiga Game Controller Bitmask
 * Matches emulator/include/jes68k_genesis.h & rtl/jes68k_ipc_sdram_loader.v 1:1! */
#ifndef JES68K_PAD_UP
#define JES68K_PAD_UP           (1u << 0)
#define JES68K_PAD_DOWN         (1u << 1)
#define JES68K_PAD_LEFT         (1u << 2)
#define JES68K_PAD_RIGHT        (1u << 3)
#define JES68K_PAD_B            (1u << 4)
#define JES68K_PAD_C            (1u << 5)
#define JES68K_PAD_A            (1u << 6)
#define JES68K_PAD_START        (1u << 7)
#define JES68K_PAD_Z            (1u << 8)
#define JES68K_PAD_Y            (1u << 9)
#define JES68K_PAD_X            (1u << 10)
#define JES68K_PAD_MODE         (1u << 11)
#endif
/* Home/Guide/PS button: opens the boot menu (jes68k_hotkey.h). Never part of pad_state, so no system sees it. */
#ifndef JES68K_PAD_HOME
#define JES68K_PAD_HOME         (1u << 12)
#endif

/* Mouse button bits */
#define JES68K_MOUSE_BTN_LEFT   (1u << 0)
#define JES68K_MOUSE_BTN_RIGHT  (1u << 1)
#define JES68K_MOUSE_BTN_MIDDLE (1u << 2)

typedef enum {
    JES68K_BT_TRANS_CLASSIC = 0,  /* Bluetooth Classic BR/EDR (HID Host / SPP RFCOMM) */
    JES68K_BT_TRANS_BLE     = 1,  /* Bluetooth Low Energy 5.2 (HOGP / Nordic UART Service) */
    JES68K_BT_TRANS_USB     = 2   /* Unified Wired USB HID (FE1.1s Hub PIO-USB Host) */
} jes68k_bt_transport_t;

typedef enum {
    JES68K_BT_DEV_KEYBOARD  = 0,
    JES68K_BT_DEV_MOUSE     = 1,
    JES68K_BT_DEV_GAMEPAD   = 2,
    JES68K_BT_DEV_COMBO     = 3,  /* Keyboard + Mouse combo */
    JES68K_BT_DEV_CONSOLE   = 4   /* Classic SPP / BLE NUS wireless serial console */
} jes68k_bt_dev_class_t;

typedef enum {
    JES68K_PAD_PROFILE_GENERIC = 0, /* Standard HID Gamepad (8BitDo / DInput / USB) */
    JES68K_PAD_PROFILE_XBOX    = 1, /* Xbox One / Series X|S BLE Gamepad */
    JES68K_PAD_PROFILE_DS4     = 2, /* Sony DualShock 4 / DualSense */
    JES68K_PAD_PROFILE_SWITCH  = 3  /* Nintendo Switch Pro / 8BitDo Switch Mode */
} jes68k_pad_profile_t;

typedef struct {
    bool                 in_use;
    bool                 bonded;
    bool                 connected;
    uint8_t              addr[6];       /* 48-bit IEEE BD_ADDR */
    jes68k_bt_transport_t transport;
    jes68k_bt_dev_class_t dev_class;
    jes68k_pad_profile_t  pad_profile;
    uint8_t              player_slot;   /* 0 = Player 1, 1 = Player 2 (for gamepads) */
    int8_t               rssi_dbm;
    uint8_t              battery_pct;   /* 0..100 (255 = unknown/wired) */
    char                 name[JES68K_BT_NAME_MAX];
} jes68k_bt_device_t;

/* Seamless Hardware Output Callbacks (routed to ECP5 FPGA IPC / UART or Emulator SoC) */
typedef struct {
    void (*on_tty_bytes)(void *ctx, const uint8_t *data, size_t len);
    void (*on_hid_key)(void *ctx, uint8_t hid_code, uint8_t modifiers, bool pressed);
    void (*on_mouse_event)(void *ctx, int8_t dx, int8_t dy, int8_t wheel, uint8_t buttons);
    void (*on_gamepad_state)(void *ctx, uint8_t player, uint16_t pad_mask);
    void (*on_led_update)(void *ctx, bool on);
    void *ctx;
    /* Optional, for the boot menu's hot keys: every pad state with JES68K_PAD_HOME in it, and every keyboard report
     * before anything is made of it (in = from the keyboard, out = what counts) */
    void (*on_gamepad_raw)(void *ctx, uint8_t player, uint16_t raw_mask);
    void (*filter_kbd)(void *ctx, const uint8_t in[8], uint8_t out[8]);
} jes68k_bt_sink_t;

typedef struct {
    bool              radio_enabled;
    bool              classic_enabled;
    bool              ble_enabled;
    bool              scanning;
    bool              discoverable;
    uint8_t           local_addr[6];
    char              local_name[24];
    jes68k_bt_device_t devices[JES68K_BT_MAX_DEVICES];
    uint32_t          device_count;

    /* Live aggregated seamless hardware state (OR of all active BT + USB sources) */
    jes68k_hid_kbd_t   kbd_decoder;
    uint8_t           prev_kbd_keys[6];
    uint8_t           prev_kbd_mods;
    uint8_t           mouse_buttons;
    int16_t           mouse_acc_dx;
    int16_t           mouse_acc_dy;
    uint16_t          pad_state[2];     /* Player 1 [0] & Player 2 [1] 12-bit masks */

    /* Telemetry counters */
    uint32_t          rx_kbd_reports;
    uint32_t          rx_mouse_reports;
    uint32_t          rx_gamepad_reports;
    uint32_t          rx_console_bytes;
    uint32_t          tx_console_bytes;

    jes68k_bt_sink_t   sink;
} jes68k_bt_t;

/* Lifecycle & radio control */
void jes68k_bt_init(jes68k_bt_t *bt, const jes68k_bt_sink_t *sink);
void jes68k_bt_set_radio(jes68k_bt_t *bt, bool enable_classic, bool enable_ble);
void jes68k_bt_set_scanning(jes68k_bt_t *bt, bool enable);
void jes68k_bt_set_discoverable(jes68k_bt_t *bt, bool enable);

/* Bonded / paired device management */
int  jes68k_bt_pair_device(
    jes68k_bt_t          *bt,
    const uint8_t        addr[6],
    jes68k_bt_transport_t transport,
    jes68k_bt_dev_class_t dev_class,
    jes68k_pad_profile_t  pad_profile,
    const char          *name,
    int8_t               rssi_dbm
);
int  jes68k_bt_set_connected(jes68k_bt_t *bt, const uint8_t addr[6], bool connected);
int  jes68k_bt_unpair_device(jes68k_bt_t *bt, const uint8_t addr[6]);
void jes68k_bt_unpair_all(jes68k_bt_t *bt);
uint32_t jes68k_bt_connected_count(const jes68k_bt_t *bt);
uint32_t jes68k_bt_connected_gamepads(const jes68k_bt_t *bt);

/* Seamless HID input ingestion (works identically from BT Classic HID, BLE HOGP, or USB HID!) */
size_t jes68k_bt_ingest_kbd_report(jes68k_bt_t *bt, const uint8_t report[8]);
void   jes68k_bt_release_keys(jes68k_bt_t *bt); /* lets go of every key that was passed on as pressed */
void   jes68k_bt_ingest_mouse_report(jes68k_bt_t *bt, const uint8_t *report, size_t len);
uint16_t jes68k_bt_decode_gamepad_report(
    jes68k_pad_profile_t profile,
    const uint8_t      *report,
    size_t              len
);
uint16_t jes68k_bt_ingest_gamepad_report(
    jes68k_bt_t         *bt,
    uint8_t             player_slot,
    jes68k_pad_profile_t profile,
    const uint8_t      *report,
    size_t              len
);
void jes68k_bt_set_gamepad_mask(jes68k_bt_t *bt, uint8_t player_slot, uint16_t pad_mask);

/* Classic SPP / BLE Nordic UART Service (NUS) wireless serial console bridge */
void jes68k_bt_ingest_console_rx(jes68k_bt_t *bt, const uint8_t *data, size_t len);

/* Front-panel Blue BT LED state (D_BT on GPIO41): solid=connected, fast blink=scan, slow=idle */
bool jes68k_bt_led_state(const jes68k_bt_t *bt, uint32_t uptime_ms);

/* Format concise human-readable BT status / device summary for CLI & Boot Menu */
size_t jes68k_bt_format_status(const jes68k_bt_t *bt, char *dst, size_t cap);
size_t jes68k_bt_format_devices(const jes68k_bt_t *bt, char *dst, size_t cap);

/* CYW43439 / RM2 BTstack Hardware Controller Backend (real CYW43 on RP2350B, #ifdef stubs on host) */
bool jes68k_bt_cyw43_init(jes68k_bt_t *bt);
void jes68k_bt_cyw43_poll(void);
void jes68k_bt_cyw43_set_power(bool on);
void jes68k_bt_cyw43_start_pairing(void);
void jes68k_bt_cyw43_start_scan(void);
void jes68k_bt_cyw43_clear_bonds(void);
void jes68k_bt_cyw43_spp_putc(uint8_t ch);

#ifdef __cplusplus
}
#endif

#endif /* JES68K_BT_H */
