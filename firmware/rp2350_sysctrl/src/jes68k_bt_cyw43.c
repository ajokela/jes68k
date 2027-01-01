/*
 * JES-68K (jes68k) — Built-In Raspberry Pi RM2 (CYW43439) BTstack Hardware Driver
 *
 * Isolated in its own translation unit (no TinyUSB header overlap) to drive
 * physical U_BT (RMC20452T on GPIO37..40 via PIO GPIOBASE=16) with simultaneous:
 *   - Bluetooth Classic BR/EDR : HID Host (Keyboards, Mice, Game Controllers)
 *                                + RFCOMM SPP Wireless Serial Console
 *   - Bluetooth Low Energy 5.2 : GAP Advertising + LE Scan / HOGP pairing
 *
 * Thread-Safety Architecture (H2 fix):
 *   pico_cyw43_arch_none runs BTstack inside a background PendSV IRQ. To eliminate
 *   unsynchronized SPI/SD/Flash/g_bt reentrancy, all PendSV BTstack callbacks push
 *   compact events into a spinlock-protected Pico queue drained synchronously on
 *   Core 0 inside jes68k_bt_cyw43_poll(), and all Core 0 BTstack API calls acquire
 *   cyw43_arch_async_context() lock cleanly.
 */
#include "jes68k_bt.h"

#include "pico/async_context.h"
#include "pico/cyw43_arch.h"
#include "pico/util/queue.h"
#include "btstack.h"
#include <string.h>

typedef enum {
    BT_EVT_HID_REPORT = 0,
    BT_EVT_HID_OPENED = 1,
    BT_EVT_HID_CLOSED = 2,
    BT_EVT_SPP_OPENED = 3,
    BT_EVT_SPP_DATA   = 4,
    BT_EVT_LOCAL_ADDR = 5
} bt_irq_evt_kind_t;

typedef struct {
    uint8_t kind;
    uint8_t len;
    uint8_t data[24];
} bt_irq_evt_t;

static jes68k_bt_t *s_bt = NULL;
static bool        s_ready = false;
static queue_t     s_evt_queue;

static btstack_packet_callback_registration_t s_hci_cb;
static uint8_t  s_hid_desc_storage[256];
static uint16_t s_hid_host_cid = 0u;
static uint16_t s_rfcomm_cid   = 0u;
static uint8_t  s_spp_sdp_buf[150];

static void push_evt(uint8_t kind, const uint8_t *data, size_t len) {
    bt_irq_evt_t ev;
    ev.kind = kind;
    ev.len  = (len > sizeof(ev.data)) ? (uint8_t)sizeof(ev.data) : (uint8_t)len;
    if (data && ev.len > 0u) memcpy(ev.data, data, ev.len);
    (void)queue_try_add(&s_evt_queue, &ev);
}

static void btstack_hid_host_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size) {
    (void)channel;
    (void)size;
    if (packet_type != HCI_EVENT_PACKET || hci_event_packet_get_type(packet) != HCI_EVENT_HID_META) return;

    switch (hci_event_hid_meta_get_subevent_code(packet)) {
    case HID_SUBEVENT_CONNECTION_OPENED: {
        uint8_t status = hid_subevent_connection_opened_get_status(packet);
        bd_addr_t addr;
        hid_subevent_connection_opened_get_bd_addr(packet, addr);
        if (status == ERROR_CODE_SUCCESS) {
            s_hid_host_cid = hid_subevent_connection_opened_get_hid_cid(packet);
            push_evt(BT_EVT_HID_OPENED, addr, 6u);
        }
        break;
    }
    case HID_SUBEVENT_CONNECTION_CLOSED:
        s_hid_host_cid = 0u;
        push_evt(BT_EVT_HID_CLOSED, NULL, 0u);
        break;
    case HID_SUBEVENT_REPORT: {
        const uint8_t *rep = hid_subevent_report_get_report(packet);
        uint16_t rlen = hid_subevent_report_get_report_len(packet);
        if (rep && rlen >= 2u) {
            push_evt(BT_EVT_HID_REPORT, rep, rlen);
        }
        break;
    }
    default:
        break;
    }
}

static void btstack_rfcomm_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size) {
    (void)channel;
    if (packet_type == RFCOMM_DATA_PACKET) {
        size_t off = 0u;
        while (off < size) {
            size_t chunk = ((size - off) > 24u) ? 24u : (size - off);
            push_evt(BT_EVT_SPP_DATA, packet + off, chunk);
            off += chunk;
        }
        return;
    }
    if (packet_type != HCI_EVENT_PACKET) return;
    switch (hci_event_packet_get_type(packet)) {
    case RFCOMM_EVENT_INCOMING_CONNECTION: {
        bd_addr_t addr;
        rfcomm_event_incoming_connection_get_bd_addr(packet, addr);
        uint16_t cid = rfcomm_event_incoming_connection_get_rfcomm_cid(packet);
        rfcomm_accept_connection(cid);
        push_evt(BT_EVT_SPP_OPENED, addr, 6u);
        break;
    }
    case RFCOMM_EVENT_CHANNEL_OPENED:
        if (rfcomm_event_channel_opened_get_status(packet) == 0u) {
            s_rfcomm_cid = rfcomm_event_channel_opened_get_rfcomm_cid(packet);
        }
        break;
    case RFCOMM_EVENT_CHANNEL_CLOSED:
        s_rfcomm_cid = 0u;
        break;
    default:
        break;
    }
}

static void btstack_hci_event_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size) {
    (void)channel;
    (void)size;
    if (packet_type != HCI_EVENT_PACKET) return;
    uint8_t ev = hci_event_packet_get_type(packet);
    if (ev == BTSTACK_EVENT_STATE && btstack_event_state_get_state(packet) == HCI_STATE_WORKING) {
        bd_addr_t local_bd;
        gap_local_bd_addr(local_bd);
        push_evt(BT_EVT_LOCAL_ADDR, local_bd, 6u);
        gap_discoverable_control(1);
        gap_connectable_control(1);
        static const uint8_t adv_data[] = {
            0x02, BLUETOOTH_DATA_TYPE_FLAGS, 0x06,
            0x08, BLUETOOTH_DATA_TYPE_COMPLETE_LOCAL_NAME, 'J', 'E', 'S', '-', '6', '8', 'K'
        };
        gap_advertisements_set_data((uint8_t)sizeof(adv_data), (uint8_t *)adv_data);
        gap_advertisements_enable(1);
    } else if (ev == GAP_EVENT_INQUIRY_RESULT) {
        bd_addr_t addr;
        uint32_t cod = gap_event_inquiry_result_get_class_of_device(packet);
        /* Major Device Class 0x05 = Peripheral (Keyboard / Mouse / Gamepad) -> auto-connect! */
        if (((cod >> 8) & 0x1Fu) == 0x05u && s_hid_host_cid == 0u) {
            gap_event_inquiry_result_get_bd_addr(packet, addr);
            gap_inquiry_stop();
            (void)hid_host_connect(addr, HID_PROTOCOL_MODE_REPORT, &s_hid_host_cid);
        }
    }
}

bool jes68k_bt_cyw43_init(jes68k_bt_t *bt) {
    s_bt = bt;
    queue_init(&s_evt_queue, sizeof(bt_irq_evt_t), 32u);
    if (cyw43_arch_init() != 0) {
        s_ready = false;
        return false;
    }
    s_ready = true;

    async_context_t *ctx = cyw43_arch_async_context();
    async_context_acquire_lock_blocking(ctx);

    l2cap_init();
    sm_init();
    sdp_init();
    rfcomm_init();

    /* Classic Bluetooth SPP Serial Console on RFCOMM Channel 1 */
    rfcomm_register_service(btstack_rfcomm_handler, 1, 0xFFFF);
    memset(s_spp_sdp_buf, 0, sizeof(s_spp_sdp_buf));
    spp_create_sdp_record(s_spp_sdp_buf, 0x10001u, 1, "JES-68K Console");
    sdp_register_service(s_spp_sdp_buf);

    /* Classic Bluetooth HID Host (Keyboards, Mice, Game Controllers) */
    hid_host_init(s_hid_desc_storage, sizeof(s_hid_desc_storage));
    hid_host_register_packet_handler(btstack_hid_host_handler);

    gap_set_local_name("JES-68K (68030)");
    gap_ssp_set_io_capability(SSP_IO_CAPABILITY_NO_INPUT_NO_OUTPUT);
    gap_set_bondable_mode(1);

    s_hci_cb.callback = &btstack_hci_event_handler;
    hci_add_event_handler(&s_hci_cb);
    hci_power_control(HCI_POWER_ON);

    async_context_release_lock(ctx);
    return true;
}

void jes68k_bt_cyw43_poll(void) {
    if (!s_ready || !s_bt) return;
    bt_irq_evt_t ev;
    while (queue_try_remove(&s_evt_queue, &ev)) {
        switch (ev.kind) {
        case BT_EVT_LOCAL_ADDR:
            if (ev.len >= 6u) memcpy(s_bt->local_addr, ev.data, 6u);
            break;
        case BT_EVT_HID_OPENED:
            if (ev.len >= 6u) {
                jes68k_bt_pair_device(s_bt, ev.data, JES68K_BT_TRANS_CLASSIC,
                                     JES68K_BT_DEV_GAMEPAD, JES68K_PAD_PROFILE_GENERIC,
                                     "BT Classic HID", -52);
            }
            break;
        case BT_EVT_HID_CLOSED: {
            static const uint8_t no_keys[8] = { 0u };
            jes68k_bt_set_gamepad_mask(s_bt, 0u, 0u);
            (void)jes68k_bt_ingest_kbd_report(s_bt, no_keys);
            break;
        }
        case BT_EVT_HID_REPORT: {
            const uint8_t *rep = ev.data;
            uint16_t rlen = ev.len;
            if (rlen >= 2u && rep[0] == 0xA1u) { rep++; rlen--; }
            if (rlen == 9u && rep[0] == 0x01u) {
                (void)jes68k_bt_ingest_kbd_report(s_bt, rep + 1);
            } else if (rlen >= 4u && rlen <= 5u && rep[0] == 0x02u) {
                jes68k_bt_ingest_mouse_report(s_bt, rep + 1, (size_t)(rlen - 1u));
            } else if (rlen >= 5u) {
                jes68k_pad_profile_t prof = (rlen >= 10u && rep[0] == 0x01u)
                    ? JES68K_PAD_PROFILE_DS4 : JES68K_PAD_PROFILE_GENERIC;
                const uint8_t *payload = (rep[0] <= 0x11u) ? (rep + 1) : rep;
                size_t plen = (rep[0] <= 0x11u) ? (size_t)(rlen - 1u) : (size_t)rlen;
                (void)jes68k_bt_ingest_gamepad_report(s_bt, 0u, prof, payload, plen);
            }
            break;
        }
        case BT_EVT_SPP_OPENED:
            if (ev.len >= 6u) {
                jes68k_bt_pair_device(s_bt, ev.data, JES68K_BT_TRANS_CLASSIC,
                                     JES68K_BT_DEV_CONSOLE, JES68K_PAD_PROFILE_GENERIC,
                                     "BT SPP Console", -50);
            }
            break;
        case BT_EVT_SPP_DATA:
            if (ev.len > 0u) jes68k_bt_ingest_console_rx(s_bt, ev.data, ev.len);
            break;
        default:
            break;
        }
    }
}

void jes68k_bt_cyw43_set_power(bool on) {
    if (!s_ready) return;
    async_context_t *ctx = cyw43_arch_async_context();
    async_context_acquire_lock_blocking(ctx);
    if (on) {
        hci_power_control(HCI_POWER_ON);
        gap_discoverable_control(1);
        gap_connectable_control(1);
        gap_advertisements_enable(1);
    } else {
        gap_inquiry_stop();
        gap_stop_scan();
        gap_advertisements_enable(0);
        gap_discoverable_control(0);
        hci_power_control(HCI_POWER_OFF);
    }
    async_context_release_lock(ctx);
}

void jes68k_bt_cyw43_start_pairing(void) {
    if (!s_ready) return;
    async_context_t *ctx = cyw43_arch_async_context();
    async_context_acquire_lock_blocking(ctx);
    hci_power_control(HCI_POWER_ON);
    gap_discoverable_control(1);
    gap_connectable_control(1);
    gap_advertisements_enable(1);
    gap_inquiry_start(8);
    gap_start_scan();
    async_context_release_lock(ctx);
}

void jes68k_bt_cyw43_start_scan(void) {
    if (!s_ready) return;
    async_context_t *ctx = cyw43_arch_async_context();
    async_context_acquire_lock_blocking(ctx);
    hci_power_control(HCI_POWER_ON);
    gap_inquiry_start(8);
    gap_start_scan();
    async_context_release_lock(ctx);
}

void jes68k_bt_cyw43_clear_bonds(void) {
    if (!s_ready) return;
    async_context_t *ctx = cyw43_arch_async_context();
    async_context_acquire_lock_blocking(ctx);
    if (s_hid_host_cid != 0u) {
        hid_host_disconnect(s_hid_host_cid);
        s_hid_host_cid = 0u;
    }
    if (s_rfcomm_cid != 0u) {
        (void)rfcomm_disconnect(s_rfcomm_cid);
        s_rfcomm_cid = 0u;
    }
    gap_delete_all_link_keys();
    int max_le = le_device_db_max_count();
    for (int i = 0; i < max_le; i++) {
        le_device_db_remove(i);
    }
    async_context_release_lock(ctx);
}

void jes68k_bt_cyw43_spp_putc(uint8_t ch) {
    if (!s_ready) return;
    async_context_t *ctx = cyw43_arch_async_context();
    async_context_acquire_lock_blocking(ctx);
    if (s_rfcomm_cid != 0u && rfcomm_can_send_packet_now(s_rfcomm_cid)) {
        (void)rfcomm_send(s_rfcomm_cid, &ch, 1u);
        if (s_bt) s_bt->tx_console_bytes++;
    }
    async_context_release_lock(ctx);
}
