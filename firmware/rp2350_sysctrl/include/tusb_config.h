#ifndef JES16_TUSB_CONFIG_H
#define JES16_TUSB_CONFIG_H

#define CFG_TUSB_MCU              OPT_MCU_RP2040
#define CFG_TUSB_OS               OPT_OS_PICO
#define CFG_TUSB_RHPORT0_MODE     OPT_MODE_DEVICE
#define CFG_TUD_ENDPOINT0_SIZE    64

/* USB-C J_PWR: Dual CDC (Port 0 = NetBSD Goldfish TTY Console, Port 1 = System Control CLI) */
#define CFG_TUD_CDC               2
#define CFG_TUD_CDC_RX_BUFSIZE    1024
#define CFG_TUD_CDC_TX_BUFSIZE    1024
#define CFG_TUD_CDC_EP_BUFSIZE    64

#endif /* JES16_TUSB_CONFIG_H */
