#ifndef JES68K_MVME147_H
#define JES68K_MVME147_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * JES-68K — Motorola MVME147 (OpenBSD/mvme68k 5.5) Hardware Chipset
 * ============================================================================
 * Authentic MC68030 + MC68882 + 32 MB RAM + MVME147 Physical Bus Map:
 *   0x00000000..0x01FFFFFF : 32 MB RAM
 *   0xFF800000..0xFF800FFF : Clean-Room 147Bug Boot ROM (VBR + TRAP #15 + BRDID)
 *   0xFFFE0000..0xFFFE07FF : Mostek MK48T02 (2 KB NVRAM + emem + MAC + BCD TOD)
 *   0xFFFE1000..0xFFFE102F : Motorola PCC (Peripheral Channel Controller: Timers,
 *                            Vectored IRQs @ 0x40..0x4B, SCSI DMA Table Engine)
 *   0xFFFE1800..0xFFFE1803 : AMD Am7990 LANCE Ethernet le0 (RDP/RAP, IPL 3)
 *   0xFFFE2000..0xFFFE202F : MVME147 VMEchip (vme0)
 *   0xFFFE3000..0xFFFE3003 : Zilog Z8530 SCC0 (zs0: Ch B=+0/+1, Ch A console=+2/+3)
 *   0xFFFE3800..0xFFFE3803 : Zilog Z8530 SCC1 (zs1: Ch B=+0/+1, Ch A=+2/+3)
 *   0xFFFE4000..0xFFFE4001 : Western Digital WD33C93B SCSI (wdsc0: ASR=+0, DATA=+1)
 *   0xFFFF0000..0xFFFFFFFF : VME A16 space (triggers clean Bus Error on probe)
 * ============================================================================ */

#define JES68K_MVME147_RAM_SIZE     (32u * 1024u * 1024u) /* 32 MB MVME147 RAM */
#define JES68K_MVME147_CPU_HZ       30000000u             /* Calibrated so pccspeed() reports 25 MHz */
#define JES68K_MVME147_ROM_BASE     0xFF800000u
#define JES68K_MVME147_ROM_SIZE     4096u
#define JES68K_MVME147_SCC_FIFO     512u
#define JES68K_MVME147_LANCE_RX_MAX 64u

struct jes68k_emu;

/* Zilog Z8530 SCC Channel */
typedef struct {
    uint8_t  wr[16];
    uint8_t  reg_ptr;
    bool     rx_ip;
    bool     tx_ip;
    bool     ext_ip;
    uint8_t  rx_fifo[JES68K_MVME147_SCC_FIFO];
    uint16_t rx_head;
    uint16_t rx_tail;
    uint16_t rx_cnt;
} jes68k_mvme_scc_ch_t;

typedef struct {
    jes68k_mvme_scc_ch_t ch[2]; /* 0 = Ch A, 1 = Ch B */
} jes68k_mvme_scc_t;

/* Motorola PCC 16-bit 160 kHz Timer */
typedef struct {
    uint16_t pload;
    uint16_t count;
    uint8_t  irq;        /* bit 7 = INT (W1C), bit 3 = IEN, bits 2:0 = IPL */
    uint8_t  ctl;        /* bits 1:0 = CEN|COC */
    uint8_t  ovf;        /* 4-bit overflow counter (bits 7:4 of ctl) */
    uint32_t cyc_rem;    /* sub-tick CPU cycle remainder toward 160 kHz */
} jes68k_mvme_timer_t;

/* Motorola PCC Chip (0xFFFE1000..0xFFFE102F) */
typedef struct {
    uint32_t           dmataddr;
    uint32_t           dmadaddr;
    uint32_t           dmabcnt;
    uint32_t           dmahold;
    jes68k_mvme_timer_t t1;
    jes68k_mvme_timer_t t2;
    uint8_t            acfirq;
    uint8_t            dogirq;
    uint8_t            lpirq;
    uint8_t            lpctl;
    uint8_t            dmairq;
    uint8_t            dmacsr;
    uint8_t            busirq;
    uint8_t            dmasr;
    uint8_t            abortirq;
    uint8_t            tafcr;
    uint8_t            zsirq;
    uint8_t            genctl;
    uint8_t            leirq;
    uint8_t            gensr;
    uint8_t            sbicirq;
    uint8_t            slavebase;
    uint8_t            sw1irq;
    uint8_t            vecbase;
    uint8_t            sw2irq;
    uint8_t            chiprev;
    uint64_t           last_sync_cyc;
} jes68k_mvme_pcc_t;

/* AMD Am7990 LANCE Ethernet (le0 @ 0xFFFE1800) */
typedef struct {
    uint16_t rap;
    uint16_t csr[4];
    bool     initialized;
    uint16_t mode;
    uint8_t  padr[6];
    uint32_t rx_ring_pa;
    uint16_t rx_ring_len;
    uint16_t rx_idx;
    uint32_t tx_ring_pa;
    uint16_t tx_ring_len;
    uint16_t tx_idx;
    uint32_t tx_packets;
    uint32_t rx_packets;

    uint8_t  rx_q[JES68K_MVME147_LANCE_RX_MAX][1600];
    uint16_t rx_q_len[JES68K_MVME147_LANCE_RX_MAX];
    uint8_t  rx_q_head;
    uint8_t  rx_q_tail;
    uint8_t  rx_q_cnt;
} jes68k_mvme_lance_t;

/* Western Digital WD33C93B SCSI Controller (wdsc0 @ 0xFFFE4000) */
typedef struct {
    uint8_t  reg_addr;       /* Auto-incrementing register index (0..31) */
    uint8_t  regs[32];       /* Internal register file */
    uint8_t  asr;            /* Auxiliary Status Register (SBIC_ASR_*) */

    /* Active SCSI bus / command state */
    bool     selected;
    int      target_id;
    uint8_t  lun;
    uint8_t  phase;          /* 0=DOUT, 1=DIN, 2=CMD, 3=STATUS, 4=BUS_FREE, 6=MOUT, 7=MIN */
    bool     sbt_mode;       /* Single-Byte Transfer flag on active XFER_INFO */
    bool     pio_active;     /* Active PIO XFER_INFO */
    bool     dma_armed;      /* XFER_INFO issued with SBIC_CTL_DMA waiting for PCC DMA */

    uint8_t  msg_out[16];
    uint8_t  msg_out_len;
    uint8_t  msg_in[16];
    uint8_t  msg_in_len;
    uint8_t  msg_in_pos;

    uint8_t  cdb[16];
    uint8_t  cdb_len;
    uint8_t  status_byte;
    uint8_t  sense_key;
    uint8_t  sense_asc;

    uint8_t *data_buf;       /* 64 KB SCSI sector transfer buffer */
    uint32_t data_len;
    uint32_t data_pos;
    bool     data_is_write;
    uint32_t write_lba;
    uint32_t write_blocks;

    /* Deferred completion timestamp for authentic polled + IRQ timing */
    bool     irq_deferred;
    uint64_t irq_due_cyc;
    uint8_t  deferred_csr;
    bool     deferred_dma_done;
} jes68k_mvme_wd_t;

typedef struct {
    bool                active;
    uint8_t             rom[JES68K_MVME147_ROM_SIZE]; /* Clean-room 147Bug ROM @ 0xFF800000 */
    uint8_t             nvram[2048];                 /* Mostek MK48T02 @ 0xFFFE0000 */
    uint16_t            vme1[24];                    /* VMEchip1 registers @ 0xFFFE2000 */
    jes68k_mvme_pcc_t    pcc;
    jes68k_mvme_scc_t    scc[2];                      /* 0 = zs0 (console), 1 = zs1 */
    jes68k_mvme_lance_t  lance;
    jes68k_mvme_wd_t     wd;

    uint64_t            unix_time_sec;
    uint32_t            sec_cycles;
    uint32_t            chunk_budget;

    /* Optional read-only SCSI Target 1 (sd1) backing image for OS installation builds */
    const uint8_t      *sd1_data;
    uint64_t            sd1_sectors;
} jes68k_mvme147_t;

/* Lifecycle & Boot */
void jes68k_mvme147_init(jes68k_mvme147_t *m);
void jes68k_mvme147_destroy(jes68k_mvme147_t *m);
void jes68k_mvme147_reset(struct jes68k_emu *emu);
bool jes68k_mvme147_boot_elf(struct jes68k_emu *emu, const uint8_t *elf, size_t len, uint32_t boothowto);

/* Bus Access (Physical Addresses from Musashi MC68030 + PMMU) */
uint8_t  jes68k_mvme147_read8(struct jes68k_emu *emu, uint32_t addr);
uint16_t jes68k_mvme147_read16(struct jes68k_emu *emu, uint32_t addr);
uint32_t jes68k_mvme147_read32(struct jes68k_emu *emu, uint32_t addr);
void     jes68k_mvme147_write8(struct jes68k_emu *emu, uint32_t addr, uint8_t val);
void     jes68k_mvme147_write16(struct jes68k_emu *emu, uint32_t addr, uint16_t val);
void     jes68k_mvme147_write32(struct jes68k_emu *emu, uint32_t addr, uint32_t val);
uint8_t  jes68k_mvme147_peek8(const struct jes68k_emu *emu, uint32_t addr);

/* Interrupts, Timers, Serial Console & LANCE Networking */
int  jes68k_mvme147_active_ipl(const struct jes68k_emu *emu);
int  jes68k_mvme147_int_ack(struct jes68k_emu *emu, int int_level);
void jes68k_mvme147_tick_cycles(struct jes68k_emu *emu, uint32_t cycles);
void jes68k_mvme147_tty_push_rx(struct jes68k_emu *emu, uint8_t byte);
void jes68k_mvme147_lance_rx(struct jes68k_emu *emu, const uint8_t *frame, uint16_t len);

#ifdef __cplusplus
}
#endif

#endif /* JES68K_MVME147_H */
