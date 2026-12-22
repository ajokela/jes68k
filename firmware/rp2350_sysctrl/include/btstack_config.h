#ifndef _BTSTACK_CONFIG_H
#define _BTSTACK_CONFIG_H

/*
 * JES-16 (jes68k) — Dual-Mode Bluetooth 5.2 (Classic BR/EDR + BLE) BTstack Config
 * Runs on RP2350B (U_RP) + Raspberry Pi Radio Module 2 (U_BT / CYW43439):
 *   - Bluetooth Classic BR/EDR : HID Host (Keyboards, Mice, Gamepads) + SPP Console (RFCOMM)
 *   - Bluetooth Low Energy 5.2 : LE Central (BLE HOGP Keyboards/Mice/Xbox/8BitDo)
 *                                + LE Peripheral (BLE Nordic UART Service wireless console)
 *   - Persistent bond storage  : RP2350B W25Q128 flash TLV bank (auto-reconnects on power-up!)
 */

#ifndef ENABLE_CLASSIC
#define ENABLE_CLASSIC
#endif
#ifndef ENABLE_BLE
#define ENABLE_BLE
#endif
#define ENABLE_LE_PERIPHERAL
#define ENABLE_LE_CENTRAL
#define ENABLE_LE_SECURE_CONNECTIONS
#define ENABLE_L2CAP_LE_CREDIT_BASED_FLOW_CONTROL_MODE
#define ENABLE_L2CAP_ENHANCED_RETRANSMISSION_MODE
#define ENABLE_GATT_CLIENT_PAIRING
#define ENABLE_LE_DATA_LENGTH_EXTENSION
#define ENABLE_SOFTWARE_AES128
#define ENABLE_MICRO_ECC_FOR_LE_SECURE_CONNECTIONS
#define ENABLE_PRINTF_HEXDUMP

/* CYW43439 gSPI HCI transport requirements (enforced by btstack_hci_transport_cyw43.c) */
#define HCI_OUTGOING_PRE_BUFFER_SIZE 4
#define HCI_ACL_PAYLOAD_SIZE (1691 + 4)
#define HCI_ACL_CHUNK_SIZE_ALIGNMENT 4

#define MAX_NR_AVDTP_CONNECTIONS 0
#define MAX_NR_AVDTP_STREAM_ENDPOINTS 0
#define MAX_NR_AVRCP_CONNECTIONS 0
#define MAX_NR_BNEP_CHANNELS 0
#define MAX_NR_BNEP_SERVICES 0
#define MAX_NR_BTSTACK_LINK_KEY_DB_MEMORY_ENTRIES 8
#define MAX_NR_GATT_CLIENTS 4
#define MAX_NR_HCI_CONNECTIONS 4
#define MAX_NR_HID_HOST_CONNECTIONS 4
#define MAX_NR_HIDS_CLIENTS 4
#define MAX_NR_L2CAP_CHANNELS 8
#define MAX_NR_L2CAP_SERVICES 4
#define MAX_NR_RFCOMM_CHANNELS 2
#define MAX_NR_RFCOMM_MULTIPLEXERS 2
#define MAX_NR_RFCOMM_SERVICES 2
#define MAX_NR_SERVICE_RECORD_ITEMS 4
#define MAX_NR_SM_LOOKUP_ENTRIES 8
#define MAX_NR_WHITELIST_ENTRIES 8
#define MAX_NR_LE_DEVICE_DB_ENTRIES 8

#define MAX_ATT_DB_SIZE 512

/* RP2350B / Pico SDK hardware abstraction */
#define HAVE_EMBEDDED_TIME_MS
#define HAVE_ASSERT
#define HCI_RESET_RESEND_TIMEOUT_MS 1000
#define ENABLE_SCO_OVER_HCI
#define NVM_NUM_DEVICE_DB_ENTRIES 16
#define NVM_NUM_LINK_KEYS 16

#define MAX_NR_CONTROLLER_ACL_BUFFERS 3
#define MAX_NR_CONTROLLER_SCO_PACKETS 0

#endif /* _BTSTACK_CONFIG_H */
