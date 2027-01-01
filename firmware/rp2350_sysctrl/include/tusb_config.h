#ifndef JES68K_TUSB_CONFIG_H
#define JES68K_TUSB_CONFIG_H

#ifdef __cplusplus
extern "C" {
#endif

#define CFG_TUSB_OS               OPT_OS_PICO

/* Dual-Role USB on RP2350B:
 *   RhPort 0 (Native USB PHY -> J_PWR USB-C) : Device Dual-CDC (Console + SysCtrl CLI)
 *   RhPort 1 (PIO-USB GPIO30/31 -> FE1.1s)   : Host (Hub + HID Keyboard/Mouse/Gamepad + JES-DG64 dock)
 */
#define CFG_TUD_ENABLED           1
#define CFG_TUH_ENABLED           1
#define CFG_TUH_RPI_PIO_USB       1

#ifndef CFG_TUSB_MEM_SECTION
#define CFG_TUSB_MEM_SECTION
#endif
#ifndef CFG_TUSB_MEM_ALIGN
#define CFG_TUSB_MEM_ALIGN        __attribute__((aligned(4)))
#endif

/* Device Stack (J_PWR USB-C Dual CDC) */
#define CFG_TUD_ENDPOINT0_SIZE    64
#define CFG_TUD_CDC               2
#define CFG_TUD_CDC_RX_BUFSIZE    1024
#define CFG_TUD_CDC_TX_BUFSIZE    1024
#define CFG_TUD_CDC_EP_BUFSIZE    64

/* Host Stack (PIO-USB -> FE1.1s 4-Port Hub -> J_USBA x3 + J_ACC) */
#define CFG_TUH_ENUMERATION_BUFSIZE 256
#define CFG_TUH_HUB               1
#define CFG_TUH_DEVICE_MAX        5
#define CFG_TUH_HID               4
#define CFG_TUH_HID_EPIN_BUFSIZE  64
#define CFG_TUH_HID_EPOUT_BUFSIZE 64

/* JES-DG64 cartridge dock (CDC). It only answers when the host has set DTR (0x01) and RTS (0x02).
 * RX and TX buffer must have the same size: TinyUSB 0.18 lays out the RX buffer with the TX size (cdc_host.c). */
#define CFG_TUH_CDC               2
#define CFG_TUH_CDC_RX_BUFSIZE    512
#define CFG_TUH_CDC_TX_BUFSIZE    512
#define CFG_TUH_CDC_LINE_CONTROL_ON_ENUM 0x03

#ifdef __cplusplus
}
#endif

#endif /* JES68K_TUSB_CONFIG_H */
