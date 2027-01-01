#ifndef JES68K_SUN3X_H
#define JES68K_SUN3X_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * JES-68K — Sun-3/80 ("Hydra", sun3x) Hardware Chipset Subsystem
 * ============================================================================
 * Native MC68030 + MC68882 + 32 MB RAM + Sun-3x Hardware Map:
 *   0x00000000..0x01FFFFFF : 32 MB RAM (with Boot PROM overlay when !ENA_NOTBOOT)
 *   0x50300000             : P4 Display ID (bwtwo 1152x900 monochrome = 0x01)
 *   0x50400000..0x504FFFFF : bwtwo 1-bit Framebuffer VRAM (1152x900)
 *   0x60000000..0x60001FFF : Sun-3x IOMMU (2048 x 8 KB DVMA PTEs)
 *   0x61000000             : System Enable Register (16-bit)
 *   0x61000400             : Bus Error Register (8-bit, clear-on-read)
 *   0x61000800             : Diagnostic LED Register (8-bit)
 *   0x61001000..0x61001007 : Memory Parity Control & Error Address
 *   0x61001400             : Interrupt Control Register (8-bit)
 *   0x62000000..0x6200000F : Zilog Z8530 SCC1 (Sun Type-4 Keyboard / Mouse, IPL 6)
 *   0x62002000..0x6200200F : Zilog Z8530 SCC2 (ttya / ttyb Serial Console, IPL 6)
 *   0x63000000..0x6301FFFF : 128 KB Boot PROM (Clean-Room OpenMON 3.0.3 or real PROM)
 *   0x64000000..0x640007FF : Mostek MK48T02 (2 KB NVRAM + IDPROM 0x42 + BCD RTC)
 *   0x65002000..0x65002003 : AMD Am7990 LANCE Ethernet le0 (RDP/RAP, IPL 3)
 *   0x66000000..0x6600003F : NCR 53C90 / Emulex ESP100 SCSI Controller esp0 (IPL 2)
 *   0x66001000..0x6600100F : Sun-3/80 ESP Rev-0 DMA Controller (CSR/ADDR/BCNT/TEST)
 *   0xFEFE0000..0xFEFFFFFF : Boot PROM Virtual/Physical Alias
 * ============================================================================ */

#define JES68K_SUN3X_RAM_SIZE     (32u * 1024u * 1024u) /* 32 MB Sun-3/80 RAM */
#define JES68K_SUN3X_PROM_SIZE    (128u * 1024u)        /* 128 KB Boot PROM */
#define JES68K_SUN3X_VRAM_SIZE    (256u * 1024u)        /* bwtwo 1152x900/8 = 129,600 B */
#define JES68K_SUN3X_IOMMU_NENT   2048u                 /* 2048 x 8 KB = 16 MB DVMA */
#define JES68K_SUN3X_SCC_FIFO     512u
#define JES68K_SUN3X_LANCE_RX_MAX 64u

/* Sun-3/80 System Enable Register (0x61000000, 16-bit) */
#define SUN3X_ENA_CACHE          0x0040u
#define SUN3X_ENA_DIAG           0x0100u
#define SUN3X_ENA_FPA            0x0200u
#define SUN3X_ENA_RES            0x0400u
#define SUN3X_ENA_VIDEO          0x0800u
#define SUN3X_ENA_SDVMA          0x2000u
#define SUN3X_ENA_FPP            0x4000u
#define SUN3X_ENA_NOTBOOT        0x8000u

/* Sun-3/80 Interrupt Control Register (0x61001400, 8-bit) */
#define SUN3X_IREG_ALL           0x01u
#define SUN3X_IREG_SOFT1         0x02u
#define SUN3X_IREG_SOFT2         0x04u
#define SUN3X_IREG_SOFT3         0x08u
#define SUN3X_IREG_VIDEO         0x10u
#define SUN3X_IREG_CLK5          0x20u
#define SUN3X_IREG_CLK7          0x80u

struct jes68k_emu;

/* Zilog Z8530 SCC Channel State */
typedef struct {
    uint8_t  wr[16];
    uint8_t  rr0;
    uint8_t  reg_ptr;
    bool     rx_ip;
    bool     tx_ip;
    bool     ext_ip;
    uint8_t  rx_fifo[JES68K_SUN3X_SCC_FIFO];
    uint16_t rx_head;
    uint16_t rx_tail;
    uint16_t rx_cnt;
} jes68k_sun3x_scc_ch_t;

typedef struct {
    jes68k_sun3x_scc_ch_t ch[2]; /* 0 = Ch A, 1 = Ch B */
} jes68k_sun3x_scc_t;

/* NCR 53C90 / ESP100 SCSI + Sun-3/80 Rev 0 DMA State */
typedef struct {
    /* ESP100 registers */
    uint8_t  tcl;
    uint8_t  tcm;
    uint16_t tc_load;
    uint8_t  cmd;
    uint8_t  stat;
    uint8_t  intr;
    uint8_t  step;
    uint8_t  cfg1;
    uint8_t  clk_conv;
    uint8_t  bus_id;
    uint8_t  timeout;
    uint8_t  synctp;
    uint8_t  syncoff;

    /* 16-byte hardware FIFO */
    uint8_t  fifo[16];
    uint8_t  fifo_cnt;

    /* Active SCSI transaction state */
    int      target_id;
    uint8_t  phase;      /* 0=DOUT, 1=DIN, 2=CMD, 3=STATUS, 6=MOUT, 7=MIN */
    uint8_t  cdb[16];
    uint8_t  cdb_len;
    uint8_t  status_byte;
    uint8_t  msg_in_byte;
    uint8_t  sense_key;
    uint8_t  sense_asc;

    /* Data transfer buffer (up to 64 KB per SCSI command) */
    uint8_t *data_buf;
    uint32_t data_len;
    uint32_t data_pos;
    bool     data_is_write;
    uint32_t write_lba;
    uint32_t write_blocks;

    /* Sun-3/80 Rev 0 ESP DMA (0x66001000) */
    uint32_t dma_csr;
    uint32_t dma_addr;
    uint32_t dma_bcnt;
    uint32_t dma_test;
} jes68k_sun3x_esp_t;

/* AMD Am7990 LANCE Ethernet (le0 @ 0x65002000) */
typedef struct {
    uint16_t rap;
    uint16_t csr[4];
    bool     initialized;
    uint16_t mode;
    uint8_t  padr[6];
    uint32_t rx_ring_dvma;
    uint16_t rx_ring_len;
    uint16_t rx_idx;
    uint32_t tx_ring_dvma;
    uint16_t tx_ring_len;
    uint16_t tx_idx;
    uint32_t tx_packets;
    uint32_t rx_packets;

    /* Host->LANCE pending RX frame queue (when guest temporarily out of RX descriptors) */
    uint8_t  rx_q[JES68K_SUN3X_LANCE_RX_MAX][1600];
    uint16_t rx_q_len[JES68K_SUN3X_LANCE_RX_MAX];
    uint8_t  rx_q_head;
    uint8_t  rx_q_tail;
    uint8_t  rx_q_cnt;
} jes68k_sun3x_lance_t;

typedef struct {
    bool                 active;
    bool                 real_prom_loaded;
    bool                 show_bwtwo;       /* false = VT100 ttya console, true = bwtwo 1152x900 */

    uint8_t             *prom;             /* 128 KB Boot PROM (0x63000000 / 0xFEFE0000) */
    uint8_t             *vram;             /* 256 KB bwtwo monochrome VRAM (0x50400000) */
    uint32_t             iommu[JES68K_SUN3X_IOMMU_NENT];
    uint8_t              nvram[2048];      /* Mostek MK48T02 (0x64000000..0x640007FF) */

    /* Core Sun-3/80 board registers */
    uint16_t             enable_reg;       /* 0x61000000 */
    uint8_t              buserr_reg;       /* 0x61000400 */
    uint8_t              diag_reg;         /* 0x61000800 */
    uint32_t             mem_reg;          /* 0x61001000 */
    uint32_t             mem_err_addr;     /* 0x61001004 */
    uint8_t              inter_reg;        /* 0x61001400 */

    /* Clock & Interrupt latch state */
    bool                 clk5_pending;     /* 100 Hz hardclock flip-flop (IPL 5) */
    bool                 clk7_pending;     /* NMI clock flip-flop (IPL 7) */
    bool                 vid4_pending;     /* Vertical retrace (IPL 4) */
    uint32_t             tick_cycles;      /* Cycle accumulator toward 100 Hz (250k cycles @ 25MHz) */
    uint32_t             rtc_ms;           /* Monotonic ms for PROM nmiClock & TOD */
    uint64_t             unix_time_sec;    /* Wall-clock UNIX seconds for MK48T02 BCD RTC */

    /* Peripherals */
    jes68k_sun3x_scc_t    scc[2];           /* 0 = SCC1 (kbd/ms), 1 = SCC2 (ttya/ttyb) */
    jes68k_sun3x_esp_t    esp;              /* ESP100 SCSI + Rev 0 DMA */
    jes68k_sun3x_lance_t  lance;            /* AMD Am7990 LANCE le0 */

    /* Boot command string & clean-room PROM state */
    char                 boot_args[96];
    uint32_t             kernel_entry;
} jes68k_sun3x_t;

/* Lifecycle */
bool     jes68k_sun3x_init(jes68k_sun3x_t *s);
void     jes68k_sun3x_destroy(jes68k_sun3x_t *s);
void     jes68k_sun3x_reset(struct jes68k_emu *emu);

/* Bootloaders */
bool     jes68k_sun3x_boot_kernel(struct jes68k_emu *emu, const uint8_t *aout, size_t len, const char *bootargs);
bool     jes68k_sun3x_load_prom(struct jes68k_emu *emu, const uint8_t *prom, size_t len);

/* Bus Access (called from jes68k_soc.c when mode == JES68K_EMU_MODE_SUN3X) */
uint8_t  jes68k_sun3x_read8(struct jes68k_emu *emu, uint32_t addr);
uint16_t jes68k_sun3x_read16(struct jes68k_emu *emu, uint32_t addr);
uint32_t jes68k_sun3x_read32(struct jes68k_emu *emu, uint32_t addr);
void     jes68k_sun3x_write8(struct jes68k_emu *emu, uint32_t addr, uint8_t val);
void     jes68k_sun3x_write16(struct jes68k_emu *emu, uint32_t addr, uint16_t val);
void     jes68k_sun3x_write32(struct jes68k_emu *emu, uint32_t addr, uint32_t val);
uint8_t  jes68k_sun3x_peek8(const struct jes68k_emu *emu, uint32_t addr);

/* Interrupts, Timing, Console, Video & LANCE Ethernet */
int      jes68k_sun3x_active_ipl(const jes68k_sun3x_t *s);
void     jes68k_sun3x_tick_cycles(struct jes68k_emu *emu, uint32_t cycles);
void     jes68k_sun3x_tty_push_rx(struct jes68k_emu *emu, uint8_t ch);
void     jes68k_sun3x_lance_rx(struct jes68k_emu *emu, const uint8_t *frame, uint16_t len);
void     jes68k_sun3x_render_bwtwo(const jes68k_sun3x_t *s, uint32_t *fb_rgba);

#ifdef __cplusplus
}
#endif

#endif /* JES68K_SUN3X_H */
