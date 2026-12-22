/*
 * JES-16 (jes68k) Rev 0.1 — TinyUSB Device Descriptors (Dual CDC on USB-C J_PWR)
 *   CDC 0: MC68030 Goldfish TTY Console / RP2350B Boot Menu (115200 8N1)
 *   CDC 1: JES-16 System Controller CLI (status, mode switching, USB power)
 */
#include "pico/unique_id.h"
#include "tusb.h"

#include <string.h>

#define JES16_USB_VID  0x1209u
#define JES16_USB_PID  0x6830u
#define JES16_USB_BCD  0x0200u

static tusb_desc_device_t const desc_device = {
    .bLength            = sizeof(tusb_desc_device_t),
    .bDescriptorType    = TUSB_DESC_DEVICE,
    .bcdUSB             = JES16_USB_BCD,
    .bDeviceClass       = TUSB_CLASS_MISC,
    .bDeviceSubClass    = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol    = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0    = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor           = JES16_USB_VID,
    .idProduct          = JES16_USB_PID,
    .bcdDevice          = 0x0100u,
    .iManufacturer      = 0x01u,
    .iProduct           = 0x02u,
    .iSerialNumber      = 0x03u,
    .bNumConfigurations = 0x01u,
};

uint8_t const *tud_descriptor_device_cb(void) {
    return (uint8_t const *)&desc_device;
}

enum {
    ITF_NUM_CDC_0 = 0,
    ITF_NUM_CDC_0_DATA,
    ITF_NUM_CDC_1,
    ITF_NUM_CDC_1_DATA,
    ITF_NUM_TOTAL
};

#define EPNUM_CDC_0_NOTIF  0x81u
#define EPNUM_CDC_0_OUT    0x02u
#define EPNUM_CDC_0_IN     0x82u

#define EPNUM_CDC_1_NOTIF  0x83u
#define EPNUM_CDC_1_OUT    0x04u
#define EPNUM_CDC_1_IN     0x84u

#define CONFIG_TOTAL_LEN   (TUD_CONFIG_DESC_LEN + 2u * TUD_CDC_DESC_LEN)

static uint8_t const desc_fs_configuration[] = {
    /* Config 1, 4 interfaces, no string, self-powered-capable, 500 mA max */
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, CONFIG_TOTAL_LEN, 0x00, 500),
    /* CDC 0: MC68030 Goldfish TTY Console */
    TUD_CDC_DESCRIPTOR(ITF_NUM_CDC_0, 4, EPNUM_CDC_0_NOTIF, 8, EPNUM_CDC_0_OUT, EPNUM_CDC_0_IN, 64),
    /* CDC 1: RP2350B System Controller CLI */
    TUD_CDC_DESCRIPTOR(ITF_NUM_CDC_1, 5, EPNUM_CDC_1_NOTIF, 8, EPNUM_CDC_1_OUT, EPNUM_CDC_1_IN, 64),
};

uint8_t const *tud_descriptor_configuration_cb(uint8_t index) {
    (void)index;
    return desc_fs_configuration;
}

static char const *const string_desc_arr[] = {
    (const char[]){ 0x09, 0x04 },          /* 0: English (0x0409) */
    "JES Hardware",                        /* 1: Manufacturer */
    "JES-16 MC68030 System Controller",    /* 2: Product */
    NULL,                                  /* 3: Serial (RP2350B unique flash ID) */
    "JES-16 Goldfish TTY Console",         /* 4: CDC 0 */
    "JES-16 System Controller CLI",        /* 5: CDC 1 */
};

static uint16_t desc_str_buf[36];

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid) {
    (void)langid;
    size_t chr_count = 0u;

    if (index == 0u) {
        memcpy(&desc_str_buf[1], string_desc_arr[0], 2u);
        chr_count = 1u;
    } else {
        char serial_str[2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES + 1];
        const char *str = NULL;
        if (index == 3u) {
            pico_get_unique_board_id_string(serial_str, sizeof(serial_str));
            str = serial_str;
        } else if (index < (sizeof(string_desc_arr) / sizeof(string_desc_arr[0]))) {
            str = string_desc_arr[index];
        } else {
            return NULL;
        }
        if (!str) return NULL;

        chr_count = strlen(str);
        if (chr_count > 35u) chr_count = 35u;
        for (size_t i = 0u; i < chr_count; i++) {
            desc_str_buf[1u + i] = (uint16_t)(uint8_t)str[i];
        }
    }

    desc_str_buf[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2u * chr_count + 2u));
    return desc_str_buf;
}
