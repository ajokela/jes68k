#ifndef DG64_TUSB_CONFIG_H
#define DG64_TUSB_CONFIG_H

#define CFG_TUSB_MCU              OPT_MCU_RP2040
#define CFG_TUSB_OS               OPT_OS_PICO
#define CFG_TUSB_RHPORT0_MODE     OPT_MODE_DEVICE
#define CFG_TUD_ENDPOINT0_SIZE    64

/* Single High-Throughput CDC Stream for JECD Binary Cartridge Protocol */
#define CFG_TUD_CDC               1
#define CFG_TUD_CDC_RX_BUFSIZE    4096
#define CFG_TUD_CDC_TX_BUFSIZE    4096
#define CFG_TUD_CDC_EP_BUFSIZE    64

#endif /* DG64_TUSB_CONFIG_H */
