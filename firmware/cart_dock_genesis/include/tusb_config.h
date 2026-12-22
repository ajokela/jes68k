#ifndef DG64_TUSB_CONFIG_H
#define DG64_TUSB_CONFIG_H

#ifdef __cplusplus
extern "C" {
#endif

#define CFG_TUSB_OS               OPT_OS_PICO
#define CFG_TUD_ENABLED           1

#ifndef CFG_TUSB_MEM_SECTION
#define CFG_TUSB_MEM_SECTION
#endif
#ifndef CFG_TUSB_MEM_ALIGN
#define CFG_TUSB_MEM_ALIGN        __attribute__((aligned(4)))
#endif

#define CFG_TUD_ENDPOINT0_SIZE    64

/* Single High-Throughput CDC Stream for JECD Binary Cartridge Protocol */
#define CFG_TUD_CDC               1
#define CFG_TUD_CDC_RX_BUFSIZE    4096
#define CFG_TUD_CDC_TX_BUFSIZE    4096
#define CFG_TUD_CDC_EP_BUFSIZE    64

#ifdef __cplusplus
}
#endif

#endif /* DG64_TUSB_CONFIG_H */
