/*
 * JES-68K — Motorola MVME147 (OpenBSD/mvme68k 5.5) Complete Chipset
 *
 * Emulates the authentic Motorola MVME147 MC68030 + MC68882 VME SBC:
 *   - 32 MB RAM (0x00000000..0x01FFFFFF)
 *   - Clean-Room 147Bug Boot ROM (0xFF800000: VBR, TRAP #15, mvmeprom_brdid)
 *   - Mostek MK48T02 2 KB NVRAM + MAC + RAM size + BCD TOD (0xFFFE0000)
 *   - Motorola PCC ASIC (0xFFFE1000): 2x 160 kHz timers, vectored IRQs 0x40..0x4B,
 *     32-bit Scatter-Gather SCSI DMA engine
 *   - AMD Am7990 LANCE Ethernet le0 (0xFFFE1800, bridged into jes68k_net.c)
 *   - MVME147 VMEchip1 (0xFFFE2000) + VME A16 bus-error probing (0xFFFF0000)
 *   - Dual Zilog Z8530 SCC zs0/zs1 (0xFFFE3000 / 0xFFFE3800, zs0 Ch A console)
 *   - Western Digital WD33C93B SCSI wdsc0 (0xFFFE4000, sd0 -> virtual microSD)
 */
#include "jes68k_mvme147.h"
#include "jes68k_emu.h"
#include "m68k.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * 1. Helpers & Constants
 * ============================================================================ */
static inline uint16_t be16_r(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}
static inline uint32_t be32_r(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static inline void be16_w(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFu);
}
static inline void be32_w(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}
static uint8_t to_bcd(uint32_t v) {
    return (uint8_t)(((v / 10u) << 4) | (v % 10u));
}

static uint64_t mvme_now_cycles(const jes68k_emu_t *emu) {
    uint64_t now = emu->total_cycles;
    if (emu->mvme.chunk_budget > 0u) {
        int ran = m68k_cycles_run();
        if (ran > 0) now += (uint64_t)ran;
    }
    return now;
}

static void mvme_tty_tx_byte(jes68k_emu_t *emu, uint8_t ch) {
    jes68k_vt100_putc(&emu->vt, ch);
    if (emu->tty_tx_cnt < sizeof(emu->tty_tx_log)) {
        emu->tty_tx_log[emu->tty_tx_tail] = ch;
        emu->tty_tx_tail = (emu->tty_tx_tail + 1u) % sizeof(emu->tty_tx_log);
        emu->tty_tx_cnt++;
    }
}

/* PCC Interrupt Vector Offsets (added to pcc_vecbase & 0xF0) */
#define PCCV_ACFAIL   0u
#define PCCV_BERR     1u
#define PCCV_ABORT    2u
#define PCCV_ZS       3u
#define PCCV_LE       4u
#define PCCV_SBIC     5u
#define PCCV_DMA      6u
#define PCCV_PRINTER  7u
#define PCCV_TIMER1   8u
#define PCCV_TIMER2   9u
#define PCCV_SOFT1    10u
#define PCCV_SOFT2    11u

#define PCC_IRQ_IPL     0x07u
#define PCC_IRQ_IEN     0x08u
#define PCC_IRQ_INT     0x80u
#define PCC_GENCTL_IEN  0x10u

#define DMAC_CSR_ENABLE 0x01u
#define DMAC_CSR_TABLE  0x02u
#define DMAC_CSR_WRITE  0x04u
#define DMAC_CSR_DONE   0x80u

/* WD33C93B Registers & Status Codes */
#define SBIC_REG_MYID       0u
#define SBIC_REG_CONTROL    1u
#define SBIC_REG_TIMEO      2u
#define SBIC_REG_CDB1       3u
#define SBIC_REG_TLUN       15u
#define SBIC_REG_CMD_PHASE  16u
#define SBIC_REG_SYN        17u
#define SBIC_REG_COUNT_HI   18u
#define SBIC_REG_COUNT_MED  19u
#define SBIC_REG_COUNT_LO   20u
#define SBIC_REG_SELID      21u
#define SBIC_REG_RSELID     22u
#define SBIC_REG_CSR        23u
#define SBIC_REG_CMD        24u
#define SBIC_REG_DATA       25u
#define SBIC_REG_QUEUE_TAG  26u

#define SBIC_ASR_INT        0x80u
#define SBIC_ASR_LCI        0x40u
#define SBIC_ASR_BSY        0x20u
#define SBIC_ASR_CIP        0x10u
#define SBIC_ASR_DBR        0x01u

#define SBIC_CTL_DMA        0x80u
#define SBIC_ID_EAF         0x08u

#define SBIC_CSR_RESET      0x00u
#define SBIC_CSR_RESET_AM   0x01u
#define SBIC_CSR_S_XFERRED  0x16u
#define SBIC_CSR_XFERRED    0x18u
#define SBIC_CSR_MSGIN_WACK 0x20u
#define SBIC_CSR_DISC       0x41u
#define SBIC_CSR_SEL_TIMEO  0x42u
#define SBIC_CSR_MIS_2      0x88u

#define SBIC_CMD_RESET          0x00u
#define SBIC_CMD_ABORT          0x01u
#define SBIC_CMD_SET_ATN        0x02u
#define SBIC_CMD_CLR_ACK        0x03u
#define SBIC_CMD_DISC           0x04u
#define SBIC_CMD_SEL_ATN        0x06u
#define SBIC_CMD_SEL            0x07u
#define SBIC_CMD_SEL_ATN_XFER   0x08u
#define SBIC_CMD_SEL_XFER       0x09u
#define SBIC_CMD_XFER_INFO      0x20u

#define SCSI_PH_DOUT        0x00u
#define SCSI_PH_DIN         0x01u
#define SCSI_PH_CMD         0x02u
#define SCSI_PH_STATUS      0x03u
#define SCSI_PH_BUS_FREE    0x04u
#define SCSI_PH_MOUT        0x06u
#define SCSI_PH_MIN         0x07u

/* LANCE CSR0 bits */
#define LE_CSR0_INIT        0x0001u
#define LE_CSR0_STRT        0x0002u
#define LE_CSR0_STOP        0x0004u
#define LE_CSR0_TDMD        0x0008u
#define LE_CSR0_TXON        0x0010u
#define LE_CSR0_RXON        0x0020u
#define LE_CSR0_INEA        0x0040u
#define LE_CSR0_INTR        0x0080u
#define LE_CSR0_IDON        0x0100u
#define LE_CSR0_TINT        0x0200u
#define LE_CSR0_RINT        0x0400u
#define LE_CSR0_ERR         0x8000u

/* Forward declarations */
static void mvme_lance_try_rx(jes68k_emu_t *emu);
static void mvme_wd_check_deferred(jes68k_emu_t *emu);
static void mvme_pcc_sync_timers(jes68k_emu_t *emu);

/* ============================================================================
 * 2. Mostek MK48T02 NVRAM + BCD TOD Clock (0xFFFE0000..0xFFFE07FF)
 * ============================================================================ */
static void mvme_nvram_init(jes68k_mvme147_t *m) {
    memset(m->nvram, 0, sizeof(m->nvram));
    /* struct nvram_147 offsets (verified against OpenBSD 5.5 bsd.rd):
     *   0x0774: emem     (32-bit BE RAM size in bytes)
     *   0x0778: ether[3] (low 3 bytes of 08:00:3e:XX:XX:XX Motorola OUI) */
    be32_w(&m->nvram[0x0774], JES68K_MVME147_RAM_SIZE);
    m->nvram[0x0778] = 0x4Au; /* 08:00:3e:4a:14:70 */
    m->nvram[0x0779] = 0x14u;
    m->nvram[0x077A] = 0x70u;
    m->nvram[0x077B] = 0x00u;
}

static void mvme_rtc_refresh_tod(jes68k_mvme147_t *m) {
    if (m->nvram[0x7F8] & 0xC0u) return; /* Frozen for CLK_READ or CLK_WRITE */
    uint64_t t = m->unix_time_sec;
    uint32_t sec = (uint32_t)(t % 60ull); t /= 60ull;
    uint32_t min = (uint32_t)(t % 60ull); t /= 60ull;
    uint32_t hr  = (uint32_t)(t % 24ull);
    uint64_t days = t / 24ull;
    uint32_t wday = (uint32_t)((days + 4ull) % 7ull) + 1u; /* 1..7 */

    uint32_t year = 1970u;
    for (;;) {
        bool leap = ((year % 4u == 0u) && (year % 100u != 0u)) || (year % 400u == 0u);
        uint32_t yd = leap ? 366u : 365u;
        if (days < yd) break;
        days -= yd;
        year++;
    }
    static const uint8_t mdays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    bool leap = ((year % 4u == 0u) && (year % 100u != 0u)) || (year % 400u == 0u);
    uint32_t mon = 1u;
    for (uint32_t i = 0u; i < 12u; i++) {
        uint32_t md = mdays[i] + ((i == 1u && leap) ? 1u : 0u);
        if (days < md) { mon = i + 1u; break; }
        days -= md;
    }
    uint32_t mday = (uint32_t)days + 1u;
    uint32_t yr2  = year % 100u; /* OpenBSD nvram.c handles <70 as 2000+yr */

    m->nvram[0x7F9] = to_bcd(sec);
    m->nvram[0x7FA] = to_bcd(min);
    m->nvram[0x7FB] = to_bcd(hr);
    m->nvram[0x7FC] = (uint8_t)wday;
    m->nvram[0x7FD] = to_bcd(mday);
    m->nvram[0x7FE] = to_bcd(mon);
    m->nvram[0x7FF] = to_bcd(yr2);
}

/* ============================================================================
 * 3. Zilog Z8530 SCC (zs0 @ 0xFFFE3000, zs1 @ 0xFFFE3800)
 *    MVME147 mapping: +0=Ch B CSR, +1=Ch B DATA, +2=Ch A CSR, +3=Ch A DATA
 * ============================================================================ */
static void mvme_scc_init_one(jes68k_mvme_scc_t *scc) {
    memset(scc, 0, sizeof(*scc));
    for (int i = 0; i < 2; i++) {
        scc->ch[i].wr[4]  = 0x44u; /* x16 clock, 1 stop bit */
        scc->ch[i].wr[12] = 14u;   /* ~9600 bps with 5 MHz PCLK */
        scc->ch[i].wr[13] = 0u;
    }
}

static bool mvme_scc_chip_irq(const jes68k_mvme_scc_t *scc) {
    if (!(scc->ch[0].wr[9] & 0x08u)) return false; /* MIE */
    for (int c = 0; c < 2; c++) {
        const jes68k_mvme_scc_ch_t *ch = &scc->ch[c];
        if (ch->rx_ip && (ch->wr[1] & 0x18u)) return true;
        if (ch->tx_ip && (ch->wr[1] & 0x02u)) return true;
        if (ch->ext_ip && (ch->wr[1] & 0x01u)) return true;
    }
    return false;
}

static uint8_t mvme_scc_pop_rx(jes68k_mvme_scc_ch_t *ch) {
    if (ch->rx_cnt == 0u) return 0u;
    uint8_t b = ch->rx_fifo[ch->rx_head];
    ch->rx_head = (uint16_t)((ch->rx_head + 1u) % JES68K_MVME147_SCC_FIFO);
    ch->rx_cnt--;
    ch->rx_ip = (ch->rx_cnt > 0u);
    return b;
}

void jes68k_mvme147_tty_push_rx(jes68k_emu_t *emu, uint8_t byte) {
    if (!emu || !emu->mvme.active) return;
    jes68k_mvme_scc_ch_t *ch = &emu->mvme.scc[0].ch[0]; /* zs0 Channel A = console */
    if (ch->rx_cnt < JES68K_MVME147_SCC_FIFO) {
        ch->rx_fifo[ch->rx_tail] = byte;
        ch->rx_tail = (uint16_t)((ch->rx_tail + 1u) % JES68K_MVME147_SCC_FIFO);
        ch->rx_cnt++;
    }
    ch->rx_ip = true;
    jes68k_emu_update_irqs(emu);
}

static uint8_t mvme_scc_read(jes68k_emu_t *emu, int scc_idx, uint32_t off) {
    jes68k_mvme_scc_t *scc = &emu->mvme.scc[scc_idx];
    /* MVME147: off 0/1 = Channel B (ch[1]), off 2/3 = Channel A (ch[0]) */
    int ch_idx = ((off & 2u) != 0u) ? 0 : 1;
    bool is_data = (off & 1u) != 0u;
    jes68k_mvme_scc_ch_t *ch = &scc->ch[ch_idx];

    if (is_data) {
        uint8_t v = mvme_scc_pop_rx(ch);
        jes68k_emu_update_irqs(emu);
        return v;
    }

    uint8_t reg = ch->reg_ptr;
    ch->reg_ptr = 0u;
    switch (reg) {
        case 0u: {
            uint8_t rr0 = 0x2Cu; /* TX_READY (0x04) | DCD (0x08) | CTS (0x20) */
            if (ch->rx_cnt > 0u) rr0 |= 0x01u; /* RX_READY */
            return rr0;
        }
        case 1u: return 0x01u; /* ALL_SENT */
        case 2u: return scc->ch[0].wr[2];
        case 3u:
            if (ch_idx == 0) {
                uint8_t rr3 = 0u;
                if (scc->ch[0].rx_ip && (scc->ch[0].wr[1] & 0x18u)) rr3 |= 0x20u;
                if (scc->ch[0].tx_ip && (scc->ch[0].wr[1] & 0x02u)) rr3 |= 0x10u;
                if (scc->ch[0].ext_ip && (scc->ch[0].wr[1] & 0x01u)) rr3 |= 0x08u;
                if (scc->ch[1].rx_ip && (scc->ch[1].wr[1] & 0x18u)) rr3 |= 0x04u;
                if (scc->ch[1].tx_ip && (scc->ch[1].wr[1] & 0x02u)) rr3 |= 0x02u;
                if (scc->ch[1].ext_ip && (scc->ch[1].wr[1] & 0x01u)) rr3 |= 0x01u;
                return rr3;
            }
            return 0u;
        case 8u: {
            uint8_t v = mvme_scc_pop_rx(ch);
            jes68k_emu_update_irqs(emu);
            return v;
        }
        case 10u: return 0u;
        case 12u: return ch->wr[12];
        case 13u: return ch->wr[13];
        case 15u: return (uint8_t)(ch->wr[15] & 0xFAu); /* Classic 8530 (no 85230 enhanced bit0) */
        default:  return 0u;
    }
}

static void mvme_scc_write(jes68k_emu_t *emu, int scc_idx, uint32_t off, uint8_t val) {
    jes68k_mvme_scc_t *scc = &emu->mvme.scc[scc_idx];
    int ch_idx = ((off & 2u) != 0u) ? 0 : 1;
    bool is_data = (off & 1u) != 0u;
    jes68k_mvme_scc_ch_t *ch = &scc->ch[ch_idx];

    if (is_data) {
        if (scc_idx == 0 && ch_idx == 0) {
            mvme_tty_tx_byte(emu, val);
        }
        ch->tx_ip = (ch->wr[1] & 0x02u) != 0u; /* a new byte takes back the old interrupt */
        jes68k_emu_update_irqs(emu);
        return;
    }

    uint8_t reg = ch->reg_ptr;
    ch->reg_ptr = 0u;
    if (reg == 0u) {
        uint8_t cmd = (val >> 3) & 7u;
        if (cmd == 0u) {
            ch->reg_ptr = val & 7u;
        } else if (cmd == 1u) {
            ch->reg_ptr = (uint8_t)(8u | (val & 7u)); /* Point High */
        } else if (cmd == 2u) {
            ch->ext_ip = false; /* Reset Ext/Status */
        } else if (cmd == 5u) {
            ch->tx_ip = false; /* Reset TX Int Pending */
        }
        jes68k_emu_update_irqs(emu);
        return;
    }

    if (reg == 15u) val &= 0xFAu;
    ch->wr[reg & 15u] = val;

    if (reg == 9u) {
        scc->ch[0].wr[9] = val;
        scc->ch[1].wr[9] = val;
        uint8_t rst = (val >> 6) & 3u;
        if (rst == 3u) { /* Force Hardware Reset */
            mvme_scc_init_one(scc);
        } else if (rst == 2u) { /* Channel A Reset */
            scc->ch[0].rx_ip = scc->ch[0].tx_ip = scc->ch[0].ext_ip = false;
            scc->ch[0].rx_head = scc->ch[0].rx_tail = 0u; scc->ch[0].rx_cnt = 0u; /* RR0 bit 0 = 0 after a channel reset */
            scc->ch[0].wr[1] = 0u;
        } else if (rst == 1u) { /* Channel B Reset */
            scc->ch[1].rx_ip = scc->ch[1].tx_ip = scc->ch[1].ext_ip = false;
            scc->ch[1].rx_head = scc->ch[1].rx_tail = 0u; scc->ch[1].rx_cnt = 0u;
            scc->ch[1].wr[1] = 0u;
        }
    } else if (reg == 8u) {
        if (scc_idx == 0 && ch_idx == 0) {
            mvme_tty_tx_byte(emu, val);
        }
        ch->tx_ip = (ch->wr[1] & 0x02u) != 0u;
    }
    jes68k_emu_update_irqs(emu);
}

/* ============================================================================
 * 4. AMD Am7990 LANCE Ethernet (le0 @ 0xFFFE1800, 24-bit physical RAM DMA)
 * ============================================================================ */
static uint8_t lance_ram_r8(const jes68k_emu_t *emu, uint32_t pa) {
    return (pa < JES68K_MVME147_RAM_SIZE) ? emu->ram[pa] : 0u;
}
static uint16_t lance_ram_r16(const jes68k_emu_t *emu, uint32_t pa) {
    if (pa + 1u >= JES68K_MVME147_RAM_SIZE) return 0u;
    return be16_r(&emu->ram[pa]);
}
static void lance_ram_w8(jes68k_emu_t *emu, uint32_t pa, uint8_t v) {
    if (pa < JES68K_MVME147_RAM_SIZE) emu->ram[pa] = v;
}
static void lance_ram_w16(jes68k_emu_t *emu, uint32_t pa, uint16_t v) {
    if (pa + 1u < JES68K_MVME147_RAM_SIZE) be16_w(&emu->ram[pa], v);
}

static void mvme_lance_update_intr(jes68k_emu_t *emu) {
    jes68k_mvme_lance_t *le = &emu->mvme.lance;
    if (le->csr[0] & (LE_CSR0_RINT | LE_CSR0_TINT | LE_CSR0_IDON | LE_CSR0_ERR)) {
        le->csr[0] |= LE_CSR0_INTR;
    } else {
        le->csr[0] &= (uint16_t)~LE_CSR0_INTR;
    }
    jes68k_emu_update_irqs(emu);
}

static void mvme_lance_do_init(jes68k_emu_t *emu) {
    jes68k_mvme_lance_t *le = &emu->mvme.lance;
    uint32_t iadr = (((uint32_t)(le->csr[2] & 0xFFu)) << 16) | le->csr[1];

    le->mode = lance_ram_r16(emu, iadr + 0u);
    uint16_t p0 = lance_ram_r16(emu, iadr + 2u);
    uint16_t p1 = lance_ram_r16(emu, iadr + 4u);
    uint16_t p2 = lance_ram_r16(emu, iadr + 6u);
    le->padr[0] = (uint8_t)(p0 & 0xFFu); le->padr[1] = (uint8_t)(p0 >> 8);
    le->padr[2] = (uint8_t)(p1 & 0xFFu); le->padr[3] = (uint8_t)(p1 >> 8);
    le->padr[4] = (uint8_t)(p2 & 0xFFu); le->padr[5] = (uint8_t)(p2 >> 8);

    uint16_t rlo = lance_ram_r16(emu, iadr + 16u);
    uint16_t rhi = lance_ram_r16(emu, iadr + 18u);
    le->rx_ring_pa  = (((uint32_t)(rhi & 0xFFu)) << 16) | rlo;
    le->rx_ring_len = (uint16_t)(1u << ((rhi >> 13) & 7u));
    le->rx_idx      = 0u;

    uint16_t tlo = lance_ram_r16(emu, iadr + 20u);
    uint16_t thi = lance_ram_r16(emu, iadr + 22u);
    le->tx_ring_pa  = (((uint32_t)(thi & 0xFFu)) << 16) | tlo;
    le->tx_ring_len = (uint16_t)(1u << ((thi >> 13) & 7u));
    le->tx_idx      = 0u;

    le->initialized = true;
    le->csr[0] &= (uint16_t)~LE_CSR0_STOP;
    le->csr[0] |= LE_CSR0_IDON;
    mvme_lance_update_intr(emu);
}

static void mvme_lance_poll_tx(jes68k_emu_t *emu) {
    jes68k_mvme_lance_t *le = &emu->mvme.lance;
    if (!le->initialized || !(le->csr[0] & LE_CSR0_TXON) || le->tx_ring_len == 0u) return;

    uint8_t frame[2048];
    uint32_t flen = 0u;
    bool sent_any = false;

    for (uint16_t iter = 0u; iter < le->tx_ring_len; iter++) {
        uint32_t daddr = le->tx_ring_pa + (uint32_t)le->tx_idx * 8u;
        uint16_t tmd0  = lance_ram_r16(emu, daddr + 0u);
        uint16_t tmd1  = lance_ram_r16(emu, daddr + 2u);
        uint16_t tmd2  = lance_ram_r16(emu, daddr + 4u);

        if (!(tmd1 & 0x8000u)) break;

        uint32_t baddr = (((uint32_t)(tmd1 & 0xFFu)) << 16) | tmd0;
        uint16_t bcnt  = (uint16_t)((-(int16_t)tmd2) & 0x0FFFu);
        if (tmd1 & 0x0200u) flen = 0u;

        for (uint16_t i = 0u; i < bcnt && flen < sizeof(frame); i++) {
            frame[flen++] = lance_ram_r8(emu, baddr + i);
        }

        lance_ram_w16(emu, daddr + 2u, (uint16_t)(tmd1 & ~0x8000u));
        lance_ram_w16(emu, daddr + 6u, 0x0000u);
        le->tx_idx = (uint16_t)((le->tx_idx + 1u) % le->tx_ring_len);
        sent_any = true;

        if ((tmd1 & 0x0100u) && flen >= 14u) {
            le->tx_packets++;
            emu->net[0].tx_packets++;
            jes68k_net_handle_guest_tx(emu, 0, frame, (uint16_t)flen);
            flen = 0u;
        }
    }

    if (sent_any) {
        le->csr[0] |= LE_CSR0_TINT;
        mvme_lance_update_intr(emu);
    }
    mvme_lance_try_rx(emu);
}

static void mvme_lance_try_rx(jes68k_emu_t *emu) {
    jes68k_mvme_lance_t *le = &emu->mvme.lance;
    if (!le->initialized || !(le->csr[0] & LE_CSR0_RXON) || le->rx_ring_len == 0u) return;

    bool got_any = false;
    while (le->rx_q_cnt > 0u) {
        uint32_t daddr = le->rx_ring_pa + (uint32_t)le->rx_idx * 8u;
        uint16_t rmd0  = lance_ram_r16(emu, daddr + 0u);
        uint16_t rmd1  = lance_ram_r16(emu, daddr + 2u);
        uint16_t rmd2  = lance_ram_r16(emu, daddr + 4u);
        if (!(rmd1 & 0x8000u)) break;

        uint32_t baddr = (((uint32_t)(rmd1 & 0xFFu)) << 16) | rmd0;
        uint16_t bsize = (uint16_t)((-(int16_t)rmd2) & 0x0FFFu);
        uint16_t flen  = le->rx_q_len[le->rx_q_head];
        const uint8_t *src = le->rx_q[le->rx_q_head];

        uint16_t pad_len = (flen < 60u) ? 60u : flen;
        uint16_t mcnt    = (uint16_t)(pad_len + 4u);
        if (mcnt > bsize) mcnt = bsize;

        for (uint16_t i = 0u; i < mcnt; i++) {
            lance_ram_w8(emu, baddr + i, (i < flen) ? src[i] : 0u);
        }
        lance_ram_w16(emu, daddr + 2u, (uint16_t)((rmd1 & 0x00FFu) | 0x0300u));
        lance_ram_w16(emu, daddr + 6u, mcnt & 0x0FFFu);

        le->rx_idx    = (uint16_t)((le->rx_idx + 1u) % le->rx_ring_len);
        le->rx_q_head = (uint8_t)((le->rx_q_head + 1u) % JES68K_MVME147_LANCE_RX_MAX);
        le->rx_q_cnt--;
        le->rx_packets++;
        emu->net[0].rx_packets++;
        got_any = true;
    }
    if (got_any) {
        le->csr[0] |= LE_CSR0_RINT;
        mvme_lance_update_intr(emu);
    }
}

void jes68k_mvme147_lance_rx(jes68k_emu_t *emu, const uint8_t *frame, uint16_t len) {
    if (!emu || !emu->mvme.active || !frame || len < 14u || len > 1596u) return;
    jes68k_mvme_lance_t *le = &emu->mvme.lance;
    if (le->rx_q_cnt < JES68K_MVME147_LANCE_RX_MAX) {
        memcpy(le->rx_q[le->rx_q_tail], frame, len);
        le->rx_q_len[le->rx_q_tail] = len;
        le->rx_q_tail = (uint8_t)((le->rx_q_tail + 1u) % JES68K_MVME147_LANCE_RX_MAX);
        le->rx_q_cnt++;
    }
    mvme_lance_try_rx(emu);
}

static uint16_t mvme_lance_read16(jes68k_emu_t *emu, uint32_t off) {
    jes68k_mvme_lance_t *le = &emu->mvme.lance;
    if ((off & 2u) != 0u) return le->rap;
    return le->csr[le->rap & 3u];
}

static void mvme_lance_write16(jes68k_emu_t *emu, uint32_t off, uint16_t val) {
    jes68k_mvme_lance_t *le = &emu->mvme.lance;
    if ((off & 2u) != 0u) {
        le->rap = val & 3u;
        return;
    }
    uint16_t r = le->rap & 3u;
    if (r == 0u) {
        if (val & LE_CSR0_STOP) {
            le->csr[0] = LE_CSR0_STOP;
            mvme_lance_update_intr(emu);
            return;
        }
        le->csr[0] &= (uint16_t)~(val & (LE_CSR0_RINT | LE_CSR0_TINT | LE_CSR0_IDON | 0x7800u));
        if (val & LE_CSR0_INEA) le->csr[0] |= LE_CSR0_INEA;
        else                    le->csr[0] &= (uint16_t)~LE_CSR0_INEA;

        if (val & LE_CSR0_INIT) mvme_lance_do_init(emu);
        if (val & LE_CSR0_STRT) {
            le->csr[0] &= (uint16_t)~LE_CSR0_STOP;
            le->csr[0] |= (LE_CSR0_RXON | LE_CSR0_TXON);
            mvme_lance_try_rx(emu);
        }
        if (val & LE_CSR0_TDMD) mvme_lance_poll_tx(emu);
        mvme_lance_update_intr(emu);
    } else if (le->csr[0] & LE_CSR0_STOP) {
        le->csr[r] = val;
    }
}

/* ============================================================================
 * 5. Western Digital WD33C93B SCSI (wdsc0 @ 0xFFFE4000) + PCC DMA
 * ============================================================================ */
#define MVME_WD_BUF_SIZE (128u * 1024u)

static uint32_t wd_get_tc(const jes68k_mvme_wd_t *w) {
    return ((uint32_t)w->regs[SBIC_REG_COUNT_HI]  << 16) |
           ((uint32_t)w->regs[SBIC_REG_COUNT_MED] << 8)  |
           ((uint32_t)w->regs[SBIC_REG_COUNT_LO]);
}

static void wd_set_tc(jes68k_mvme_wd_t *w, uint32_t tc) {
    w->regs[SBIC_REG_COUNT_HI]  = (uint8_t)((tc >> 16) & 0xFFu);
    w->regs[SBIC_REG_COUNT_MED] = (uint8_t)((tc >> 8)  & 0xFFu);
    w->regs[SBIC_REG_COUNT_LO]  = (uint8_t)(tc & 0xFFu);
}

static void wd_raise_now(jes68k_emu_t *emu, uint8_t csr) {
    jes68k_mvme_wd_t *w = &emu->mvme.wd;
    w->irq_deferred = false;
    w->regs[SBIC_REG_CSR] = csr;
    w->asr |= SBIC_ASR_INT;
    emu->mvme.pcc.sbicirq |= PCC_IRQ_INT;
    jes68k_emu_update_irqs(emu);
}

static void wd_raise_deferred(jes68k_emu_t *emu, uint8_t csr, bool dma_done) {
    jes68k_mvme_wd_t *w = &emu->mvme.wd;
    w->irq_deferred      = true;
    w->irq_due_cyc       = mvme_now_cycles(emu) + 500ull;
    w->deferred_csr      = csr;
    w->deferred_dma_done = dma_done;
}

static void mvme_wd_check_deferred(jes68k_emu_t *emu) {
    jes68k_mvme_wd_t *w = &emu->mvme.wd;
    if (!w->irq_deferred) return;
    if (mvme_now_cycles(emu) < w->irq_due_cyc) return;
    w->irq_deferred = false;
    if (w->deferred_dma_done) {
        emu->mvme.pcc.dmacsr |= DMAC_CSR_DONE;
        emu->mvme.pcc.dmairq |= PCC_IRQ_INT;
    }
    w->regs[SBIC_REG_CSR] = w->deferred_csr;
    w->asr |= SBIC_ASR_INT;
    emu->mvme.pcc.sbicirq |= PCC_IRQ_INT;
    jes68k_emu_update_irqs(emu);
}

static void mvme_disk_read_sectors(jes68k_emu_t *emu, int target_id, uint32_t lba, uint32_t count, uint8_t *dst) {
    if (target_id == 1 && emu->mvme.sd1_data) {
        uint64_t max_bytes = emu->mvme.sd1_sectors * 512ull;
        for (uint32_t i = 0u; i < count; i++) {
            uint64_t off = (uint64_t)(lba + i) * 512ull;
            if (off + 512ull <= max_bytes) {
                memcpy(dst + i * 512u, emu->mvme.sd1_data + off, 512u);
            } else {
                memset(dst + i * 512u, 0, 512u);
            }
        }
        return;
    }
    for (uint32_t i = 0u; i < count; i++) {
        uint64_t off = (uint64_t)(lba + i) * 512ull;
        uint32_t ci  = (uint32_t)(off >> JES68K_DISK_CHUNK_SHIFT);
        uint32_t co  = (uint32_t)(off & (JES68K_DISK_CHUNK_SIZE - 1u));
        if (emu->blk.disk_chunks && ci < emu->blk.disk_num_chunks && emu->blk.disk_chunks[ci]) {
            memcpy(dst + i * 512u, emu->blk.disk_chunks[ci] + co, 512u);
        } else {
            memset(dst + i * 512u, 0, 512u);
        }
    }
    emu->blk.sectors_read += count;
}

static void mvme_disk_write_sectors(jes68k_emu_t *emu, uint32_t lba, uint32_t count, const uint8_t *src) {
    for (uint32_t i = 0u; i < count; i++) {
        jes68k_emu_disk_write_bytes(emu, (uint64_t)(lba + i) * 512ull, src + i * 512u, 512u);
    }
    emu->blk.sectors_written += count;
}

static void wd_execute_cdb(jes68k_emu_t *emu) {
    jes68k_mvme_wd_t *w = &emu->mvme.wd;
    uint8_t op  = w->cdb[0];
    uint8_t lun = (w->lun != 0u) ? w->lun : ((w->cdb[1] >> 5) & 7u);

    w->data_len      = 0u;
    w->data_pos      = 0u;
    w->data_is_write = false;
    w->status_byte   = 0x00u; /* GOOD */

    /* Only LUN 0 is populated on SCSI Target 0 (sd0) */
    if (lun != 0u && op != 0x12u && op != 0x03u) {
        w->status_byte = 0x02u; /* CHECK CONDITION */
        w->sense_key   = 0x05u; /* ILLEGAL REQUEST */
        w->sense_asc   = 0x25u; /* LOGICAL UNIT NOT SUPPORTED */
        w->phase       = SCSI_PH_STATUS;
        return;
    }

    uint64_t sectors = (w->target_id == 1 && emu->mvme.sd1_data)
        ? emu->mvme.sd1_sectors
        : (emu->blk.disk_sectors ? emu->blk.disk_sectors : 262144ull);

    /* Sectors behind the end of the disk are refused, not read as zeros */
    if (op == 0x08u || op == 0x0Au || op == 0x28u || op == 0x2Au) {
        bool     six = op < 0x20u;
        uint64_t lba = six ? ((uint32_t)(w->cdb[1] & 0x1Fu) << 16) | ((uint32_t)w->cdb[2] << 8) | w->cdb[3] : be32_r(&w->cdb[2]);
        uint32_t cnt = six ? (w->cdb[4] ? w->cdb[4] : 256u) : be16_r(&w->cdb[7]);
        if (lba + cnt > sectors) {
            w->status_byte = 0x02u; /* CHECK CONDITION */
            w->sense_key   = 0x05u; /* ILLEGAL REQUEST */
            w->sense_asc   = 0x21u; /* LOGICAL BLOCK ADDRESS OUT OF RANGE */
            w->phase       = SCSI_PH_STATUS;
            return;
        }
    }

    switch (op) {
        case 0x00u: /* TEST UNIT READY */
        case 0x01u: /* REZERO UNIT */
        case 0x15u: /* MODE SELECT(6) */
        case 0x1Bu: /* START/STOP UNIT */
        case 0x1Eu: /* PREVENT/ALLOW MEDIUM REMOVAL */
        case 0x2Fu: /* VERIFY(10) */
        case 0x35u: /* SYNCHRONIZE CACHE(10) */
            w->phase = SCSI_PH_STATUS;
            break;

        case 0x03u: { /* REQUEST SENSE */
            uint32_t alloc = w->cdb[4] ? w->cdb[4] : 18u;
            if (alloc > 64u) alloc = 64u;
            memset(w->data_buf, 0, alloc);
            w->data_buf[0]  = 0x70u; /* Current errors */
            w->data_buf[2]  = w->sense_key;
            w->data_buf[7]  = 10u;
            w->data_buf[12] = w->sense_asc;
            w->sense_key    = 0u;
            w->sense_asc    = 0u;
            w->data_len     = alloc;
            w->phase        = SCSI_PH_DIN;
            break;
        }

        case 0x12u: { /* INQUIRY */
            uint32_t alloc = w->cdb[4] ? w->cdb[4] : 36u;
            if (alloc > 255u) alloc = 255u;
            memset(w->data_buf, 0, alloc);
            if (w->cdb[1] & 0x01u) { /* EVPD */
                uint8_t pg = w->cdb[2];
                if (lun != 0u) {
                    w->data_buf[0] = 0x7Fu;
                    w->data_len    = alloc;
                    w->phase       = SCSI_PH_DIN;
                } else if (pg == 0x00u) {
                    w->data_buf[0] = 0x00u;
                    w->data_buf[1] = 0x00u;
                    w->data_buf[3] = 2u;
                    w->data_buf[4] = 0x00u;
                    w->data_buf[5] = 0x80u;
                    w->data_len    = (alloc < 6u) ? alloc : 6u;
                    w->phase       = SCSI_PH_DIN;
                } else if (pg == 0x80u) {
                    static const char ser[] = "JES68K-MVME14700";
                    w->data_buf[0] = 0x00u;
                    w->data_buf[1] = 0x80u;
                    w->data_buf[3] = 16u;
                    if (alloc > 4u) {
                        uint32_t n = (alloc - 4u < 16u) ? (alloc - 4u) : 16u;
                        memcpy(&w->data_buf[4], ser, n);
                    }
                    w->data_len    = (alloc < 20u) ? alloc : 20u;
                    w->phase       = SCSI_PH_DIN;
                } else {
                    w->status_byte = 0x02u;
                    w->sense_key   = 0x05u;
                    w->sense_asc   = 0x24u; /* INVALID FIELD IN CDB */
                    w->phase       = SCSI_PH_STATUS;
                }
                break;
            }
            w->data_buf[0] = (lun == 0u) ? 0x00u : 0x7Fu;
            w->data_buf[1] = 0x00u;
            w->data_buf[2] = 0x02u; /* SCSI-2 */
            w->data_buf[3] = 0x02u; /* SCSI-2 response format */
            w->data_buf[4] = 31u;   /* Additional length */
            if (alloc >= 36u) {
                memcpy(&w->data_buf[8],  "JES68K  ", 8);
                memcpy(&w->data_buf[16], "MVME147-SD      ", 16);
                memcpy(&w->data_buf[32], "0100", 4);
            }
            w->data_len = (alloc < 36u) ? alloc : 36u;
            w->phase    = SCSI_PH_DIN;
            break;
        }

        case 0x25u: { /* READ CAPACITY(10) */
            uint32_t last_lba = (sectors > 0ull) ? (uint32_t)(sectors - 1ull) : 0u;
            be32_w(&w->data_buf[0], last_lba);
            be32_w(&w->data_buf[4], 512u);
            w->data_len = 8u;
            w->phase    = SCSI_PH_DIN;
            break;
        }

        case 0x1Au: /* MODE SENSE(6) */
        case 0x5Au: { /* MODE SENSE(10) */
            bool ms10 = (op == 0x5Au);
            uint32_t alloc = ms10 ? be16_r(&w->cdb[7]) : w->cdb[4];
            if (alloc == 0u) alloc = 32u;
            if (alloc > 256u) alloc = 256u;
            memset(w->data_buf, 0, alloc);
            uint8_t page = w->cdb[2] & 0x3Fu;
            uint32_t hdr_len = ms10 ? 8u : 4u;
            uint32_t bd_off  = hdr_len;
            uint32_t pg_off  = bd_off + 8u;
            uint32_t total   = pg_off;

            /* Block descriptor: 512 bytes/sector */
            if (alloc >= pg_off) {
                uint32_t blk_cnt = (sectors > 0x00FFFFFFull) ? 0x00FFFFFFu : (uint32_t)sectors;
                be32_w(&w->data_buf[bd_off + 0u], blk_cnt);
                be32_w(&w->data_buf[bd_off + 4u], 512u);
            }
            if ((page == 0x04u || page == 0x3Fu) && alloc >= pg_off + 24u) {
                uint32_t cyls = (uint32_t)(sectors / (16u * 64u));
                if (cyls < 1u) cyls = 1u;
                w->data_buf[pg_off + 0u] = 0x04u; /* Rigid disk geometry */
                w->data_buf[pg_off + 1u] = 22u;
                w->data_buf[pg_off + 2u] = (uint8_t)((cyls >> 16) & 0xFFu);
                w->data_buf[pg_off + 3u] = (uint8_t)((cyls >> 8) & 0xFFu);
                w->data_buf[pg_off + 4u] = (uint8_t)(cyls & 0xFFu);
                w->data_buf[pg_off + 5u] = 16u; /* 16 heads */
                total = pg_off + 24u;
            } else if (page == 0x03u && alloc >= pg_off + 24u) {
                w->data_buf[pg_off + 0u] = 0x03u; /* Format device page */
                w->data_buf[pg_off + 1u] = 22u;
                be16_w(&w->data_buf[pg_off + 10u], 64u);  /* 64 sectors/track */
                be16_w(&w->data_buf[pg_off + 12u], 512u); /* 512 bytes/sector */
                total = pg_off + 24u;
            } else if (page == 0x08u && alloc >= pg_off + 12u) {
                w->data_buf[pg_off + 0u] = 0x08u; /* Caching page */
                w->data_buf[pg_off + 1u] = 10u;
                total = pg_off + 12u;
            }
            if (total > alloc) total = alloc;
            if (ms10) {
                be16_w(&w->data_buf[0], (uint16_t)(total - 2u));
                be16_w(&w->data_buf[6], 8u); /* block desc length */
            } else {
                w->data_buf[0] = (uint8_t)(total - 1u);
                w->data_buf[3] = 8u; /* block desc length */
            }
            w->data_len = total;
            w->phase    = SCSI_PH_DIN;
            break;
        }

        case 0x08u: { /* READ(6) */
            uint32_t lba = ((uint32_t)(w->cdb[1] & 0x1Fu) << 16) | ((uint32_t)w->cdb[2] << 8) | w->cdb[3];
            uint32_t cnt = w->cdb[4] ? w->cdb[4] : 256u;
            if (cnt * 512u > MVME_WD_BUF_SIZE) cnt = MVME_WD_BUF_SIZE / 512u;
            mvme_disk_read_sectors(emu, w->target_id, lba, cnt, w->data_buf);
            w->data_len = cnt * 512u;
            w->phase    = SCSI_PH_DIN;
            break;
        }

        case 0x28u: { /* READ(10) */
            uint32_t lba = be32_r(&w->cdb[2]);
            uint32_t cnt = be16_r(&w->cdb[7]);
            if (cnt * 512u > MVME_WD_BUF_SIZE) cnt = MVME_WD_BUF_SIZE / 512u;
            if (cnt == 0u) {
                w->phase = SCSI_PH_STATUS;
            } else {
                mvme_disk_read_sectors(emu, w->target_id, lba, cnt, w->data_buf);
                w->data_len = cnt * 512u;
                w->phase    = SCSI_PH_DIN;
            }
            break;
        }

        case 0x0Au: { /* WRITE(6) */
            uint32_t lba = ((uint32_t)(w->cdb[1] & 0x1Fu) << 16) | ((uint32_t)w->cdb[2] << 8) | w->cdb[3];
            uint32_t cnt = w->cdb[4] ? w->cdb[4] : 256u;
            if (cnt * 512u > MVME_WD_BUF_SIZE) cnt = MVME_WD_BUF_SIZE / 512u;
            w->write_lba     = lba;
            w->write_blocks  = cnt;
            w->data_len      = cnt * 512u;
            w->data_is_write = true;
            w->phase         = SCSI_PH_DOUT;
            break;
        }

        case 0x2Au: { /* WRITE(10) */
            uint32_t lba = be32_r(&w->cdb[2]);
            uint32_t cnt = be16_r(&w->cdb[7]);
            if (cnt * 512u > MVME_WD_BUF_SIZE) cnt = MVME_WD_BUF_SIZE / 512u;
            if (cnt == 0u) {
                w->phase = SCSI_PH_STATUS;
            } else {
                w->write_lba     = lba;
                w->write_blocks  = cnt;
                w->data_len      = cnt * 512u;
                w->data_is_write = true;
                w->phase         = SCSI_PH_DOUT;
            }
            break;
        }

        default:
            w->status_byte = 0x02u; /* CHECK CONDITION */
            w->sense_key   = 0x05u; /* ILLEGAL REQUEST */
            w->sense_asc   = 0x20u; /* INVALID COMMAND OPERATION CODE */
            w->phase       = SCSI_PH_STATUS;
            break;
    }
}

static void wd_handle_command(jes68k_emu_t *emu, uint8_t cmd_byte) {
    jes68k_mvme_wd_t *w = &emu->mvme.wd;
    bool sbt   = (cmd_byte & 0x80u) != 0u;
    uint8_t op = cmd_byte & 0x7Fu;
    w->regs[SBIC_REG_CMD] = cmd_byte;

    switch (op) {
        case SBIC_CMD_RESET: {
            w->selected    = false;
            w->target_id   = -1;
            w->phase       = SCSI_PH_BUS_FREE;
            w->pio_active  = false;
            w->dma_armed   = false;
            w->irq_deferred = false;
            w->asr         = 0u;
            w->regs[SBIC_REG_CDB1] = 0x0Du; /* WD33C93B microcode rev */
            uint8_t rst_csr = (w->regs[SBIC_REG_MYID] & SBIC_ID_EAF) ? SBIC_CSR_RESET_AM : SBIC_CSR_RESET;
            wd_raise_now(emu, rst_csr);
            break;
        }

        case SBIC_CMD_ABORT:
            w->pio_active = false;
            w->dma_armed  = false;
            w->asr &= (uint8_t)~(SBIC_ASR_DBR | SBIC_ASR_BSY | SBIC_ASR_CIP);
            break;

        case SBIC_CMD_SET_ATN:
            break;

        case SBIC_CMD_CLR_ACK:
            if (w->phase == SCSI_PH_MIN) {
                if (w->msg_in_pos < w->msg_in_len) {
                    wd_raise_now(emu, (uint8_t)(SBIC_CSR_MIS_2 | SCSI_PH_MIN));
                } else {
                    w->phase = SCSI_PH_CMD;
                    wd_raise_now(emu, (uint8_t)(SBIC_CSR_MIS_2 | SCSI_PH_CMD));
                }
            }
            break;

        case SBIC_CMD_DISC:
            w->selected   = false;
            w->phase      = SCSI_PH_BUS_FREE;
            w->pio_active = false;
            w->dma_armed  = false;
            w->asr &= (uint8_t)~SBIC_ASR_DBR;
            wd_raise_now(emu, SBIC_CSR_DISC);
            break;

        case SBIC_CMD_SEL_ATN:
        case SBIC_CMD_SEL: {
            int tid = (int)(w->regs[SBIC_REG_SELID] & 7u);
            w->pio_active  = false;
            w->dma_armed   = false;
            w->msg_out_len = 0u;
            w->msg_in_len  = 0u;
            w->msg_in_pos  = 0u;
            w->cdb_len     = 0u;
            w->lun         = 0u;
            bool present = (tid == 0) || (tid == 1 && emu->mvme.sd1_data != NULL);
            if (!present) {
                w->selected  = false;
                w->target_id = -1;
                w->phase     = SCSI_PH_BUS_FREE;
                wd_raise_now(emu, SBIC_CSR_SEL_TIMEO);
            } else {
                w->selected  = true;
                w->target_id = tid;
                w->phase     = (op == SBIC_CMD_SEL_ATN) ? SCSI_PH_MOUT : SCSI_PH_CMD;
                wd_raise_now(emu, (uint8_t)(SBIC_CSR_MIS_2 | w->phase));
            }
            break;
        }

        case SBIC_CMD_SEL_ATN_XFER:
        case SBIC_CMD_SEL_XFER:
            /* Used by wd33c93_xferdone() with cmd_phase == 0x46 to fetch status + CMD_COMPLETE + disconnect */
            w->pio_active = false;
            w->dma_armed  = false;
            w->selected   = false;
            w->phase      = SCSI_PH_BUS_FREE;
            w->asr &= (uint8_t)~SBIC_ASR_DBR;
            w->regs[SBIC_REG_CMD_PHASE] = 0x60u;
            w->regs[SBIC_REG_TLUN]      = w->status_byte;
            wd_raise_now(emu, SBIC_CSR_S_XFERRED);
            break;

        case SBIC_CMD_XFER_INFO: {
            bool is_dma = ((w->regs[SBIC_REG_CONTROL] & SBIC_CTL_DMA) != 0u) && !sbt;
            if (is_dma) {
                w->dma_armed  = true;
                w->pio_active = false;
                w->asr &= (uint8_t)~SBIC_ASR_DBR;
            } else {
                w->dma_armed  = false;
                w->sbt_mode   = sbt;
                if (sbt) wd_set_tc(w, 1u);
                if (w->phase == SCSI_PH_DIN && w->data_pos >= w->data_len) {
                    w->pio_active = false;
                    w->asr &= (uint8_t)~SBIC_ASR_DBR;
                    w->phase = SCSI_PH_STATUS;
                    wd_raise_now(emu, (uint8_t)(SBIC_CSR_MIS_2 | SCSI_PH_STATUS));
                } else {
                    w->pio_active = true;
                    w->asr |= SBIC_ASR_DBR;
                }
            }
            break;
        }

        default:
            break;
    }
}

static void wd_pcc_run_dma(jes68k_emu_t *emu, uint8_t dmacsr) {
    jes68k_mvme_pcc_t *p = &emu->mvme.pcc;
    jes68k_mvme_wd_t  *w = &emu->mvme.wd;
    if (!w->dma_armed) return;
    w->dma_armed = false;

    bool to_scsi   = (dmacsr & DMAC_CSR_WRITE) != 0u;
    bool use_table = (dmacsr & DMAC_CSR_TABLE) != 0u;
    uint32_t tc    = wd_get_tc(w);
    uint32_t moved = 0u;

    if (use_table) {
        uint32_t taddr = p->dmataddr;
        for (uint32_t seg = 0u; seg < 64u && tc > 0u; seg++) {
            if (taddr + 7u >= JES68K_MVME147_RAM_SIZE) break;
            uint32_t pa  = be32_r(&emu->ram[taddr + 0u]);
            uint32_t raw = be32_r(&emu->ram[taddr + 4u]);
            uint32_t len = raw & 0x00FFFFFFu;
            bool more    = (raw & 0x80000000u) != 0u;
            taddr += 8u;

            uint32_t rem = (w->data_pos < w->data_len) ? (w->data_len - w->data_pos) : 0u;
            uint32_t n   = len;
            if (n > tc)  n = tc;
            if (n > rem) n = rem;

            if (pa + n <= JES68K_MVME147_RAM_SIZE && n > 0u) {
                if (to_scsi) {
                    memcpy(&w->data_buf[w->data_pos], &emu->ram[pa], n);
                } else {
                    memcpy(&emu->ram[pa], &w->data_buf[w->data_pos], n);
                }
            }
            w->data_pos += n;
            tc          -= n;
            moved       += n;
            if (!more || w->data_pos >= w->data_len) break;
        }
    } else {
        uint32_t pa  = p->dmadaddr;
        uint32_t len = p->dmabcnt & 0x00FFFFFFu;
        uint32_t rem = (w->data_pos < w->data_len) ? (w->data_len - w->data_pos) : 0u;
        uint32_t n   = len;
        if (n > tc)  n = tc;
        if (n > rem) n = rem;

        if (pa + n <= JES68K_MVME147_RAM_SIZE && n > 0u) {
            if (to_scsi) {
                memcpy(&w->data_buf[w->data_pos], &emu->ram[pa], n);
            } else {
                memcpy(&emu->ram[pa], &w->data_buf[w->data_pos], n);
            }
        }
        w->data_pos += n;
        tc          -= n;
        moved       += n;
    }

    (void)moved;
    wd_set_tc(w, tc);

    if (to_scsi && w->data_pos >= w->data_len && w->data_is_write) {
        mvme_disk_write_sectors(emu, w->write_lba, w->write_blocks, w->data_buf);
    }
    if (w->data_pos >= w->data_len) {
        w->phase = SCSI_PH_STATUS;
    }
    uint8_t csr = (tc == 0u) ? (uint8_t)(SBIC_CSR_XFERRED | w->phase)
                             : (uint8_t)(SBIC_CSR_MIS_2   | w->phase);
    wd_raise_deferred(emu, csr, true);
}

static uint8_t mvme_wd_read(jes68k_emu_t *emu, uint32_t off) {
    jes68k_mvme_wd_t *w = &emu->mvme.wd;
    mvme_wd_check_deferred(emu);

    if ((off & 1u) == 0u) {
        /* ASR (Auxiliary Status Register) */
        return w->asr;
    }

    uint8_t r = w->reg_addr & 0x1Fu;
    if (r < SBIC_REG_CSR) {
        w->reg_addr = (uint8_t)((r + 1u) & 0x1Fu);
    }

    if (r == SBIC_REG_CSR) {
        /* Reading CSR clears SBIC_ASR_INT */
        w->asr &= (uint8_t)~SBIC_ASR_INT;
        emu->mvme.pcc.sbicirq &= (uint8_t)~PCC_IRQ_INT;       /* the PCC's bit follows the chip's pin: Linux's driver never clears it */
        jes68k_emu_update_irqs(emu);
        return w->regs[SBIC_REG_CSR];
    }

    if (r == SBIC_REG_DATA && w->pio_active) {
        uint8_t val = 0u;
        uint32_t tc = wd_get_tc(w);
        if (w->phase == SCSI_PH_DIN) {
            if (w->data_pos < w->data_len) val = w->data_buf[w->data_pos++];
            if (tc > 0u) { tc--; wd_set_tc(w, tc); }
            if (w->data_pos >= w->data_len || w->sbt_mode || tc == 0u) {
                w->pio_active = false;
                w->asr &= (uint8_t)~SBIC_ASR_DBR;
                if (w->data_pos >= w->data_len) {
                    w->phase = SCSI_PH_STATUS;
                    wd_raise_now(emu, (tc == 0u) ? (uint8_t)(SBIC_CSR_XFERRED | SCSI_PH_STATUS)
                                                 : (uint8_t)(SBIC_CSR_MIS_2   | SCSI_PH_STATUS));
                } else {
                    wd_raise_now(emu, (uint8_t)(SBIC_CSR_XFERRED | SCSI_PH_DIN));
                }
            }
            return val;
        }
        if (w->phase == SCSI_PH_MIN) {
            if (w->msg_in_pos < w->msg_in_len) val = w->msg_in[w->msg_in_pos++];
            if (tc > 0u) { tc--; wd_set_tc(w, tc); }
            w->pio_active = false;
            w->asr &= (uint8_t)~SBIC_ASR_DBR;
            wd_raise_now(emu, SBIC_CSR_MSGIN_WACK);
            return val;
        }
    }

    return w->regs[r];
}

static void mvme_wd_write(jes68k_emu_t *emu, uint32_t off, uint8_t val) {
    jes68k_mvme_wd_t *w = &emu->mvme.wd;
    mvme_wd_check_deferred(emu);

    if ((off & 1u) == 0u) {
        /* Address register write selects internal register index */
        w->reg_addr = val & 0x1Fu;
        return;
    }

    uint8_t r = w->reg_addr & 0x1Fu;
    if (r < SBIC_REG_CSR) {
        w->reg_addr = (uint8_t)((r + 1u) & 0x1Fu);
    }

    if (r == SBIC_REG_CMD) {
        wd_handle_command(emu, val);
        return;
    }

    if (r == SBIC_REG_DATA && w->pio_active) {
        uint32_t tc = wd_get_tc(w);
        if (tc > 0u) { tc--; wd_set_tc(w, tc); }

        if (w->phase == SCSI_PH_MOUT) {
            if (w->msg_out_len < sizeof(w->msg_out)) w->msg_out[w->msg_out_len++] = val;
            if (w->sbt_mode || tc == 0u) {
                w->pio_active = false;
                w->asr &= (uint8_t)~SBIC_ASR_DBR;
                if (w->msg_out_len > 0u && (w->msg_out[0] & 0x80u)) {
                    w->lun = w->msg_out[0] & 7u;
                }
                if (w->msg_out_len >= 4u && w->msg_out[1] == 0x01u) {
                    /* Extended SDTR -> politely reject sync to stay async */
                    w->msg_in[0]  = 0x07u; /* MSG_MESSAGE_REJECT */
                    w->msg_in_len = 1u;
                    w->msg_in_pos = 0u;
                    w->phase      = SCSI_PH_MIN;
                    wd_raise_now(emu, (uint8_t)(SBIC_CSR_MIS_2 | SCSI_PH_MIN));
                } else {
                    w->phase = SCSI_PH_CMD;
                    wd_raise_now(emu, (uint8_t)(SBIC_CSR_MIS_2 | SCSI_PH_CMD));
                }
            }
            return;
        }

        if (w->phase == SCSI_PH_CMD) {
            if (w->cdb_len < sizeof(w->cdb)) w->cdb[w->cdb_len++] = val;
            if (w->sbt_mode || tc == 0u) {
                w->pio_active = false;
                w->asr &= (uint8_t)~SBIC_ASR_DBR;
                wd_execute_cdb(emu);
                wd_raise_deferred(emu, (uint8_t)(SBIC_CSR_XFERRED | w->phase), false);
            }
            return;
        }

        if (w->phase == SCSI_PH_DOUT) {
            if (w->data_pos < w->data_len) w->data_buf[w->data_pos++] = val;
            if (w->data_pos >= w->data_len || w->sbt_mode || tc == 0u) {
                w->pio_active = false;
                w->asr &= (uint8_t)~SBIC_ASR_DBR;
                if (w->data_pos >= w->data_len) {
                    if (w->data_is_write) {
                        mvme_disk_write_sectors(emu, w->write_lba, w->write_blocks, w->data_buf);
                    }
                    w->phase = SCSI_PH_STATUS;
                    wd_raise_now(emu, (uint8_t)(SBIC_CSR_XFERRED | SCSI_PH_STATUS));
                } else {
                    wd_raise_now(emu, (uint8_t)(SBIC_CSR_XFERRED | SCSI_PH_DOUT));
                }
            }
            return;
        }
    }

    w->regs[r] = val;
}

/* ============================================================================
 * 6. Motorola PCC Chip (0xFFFE1000..0xFFFE102F) — 160 kHz Timers & Vectored IRQs
 * ============================================================================ */
static bool mvme_timer_advance(jes68k_mvme_timer_t *t, uint64_t delta_cyc) {
    if ((t->ctl & 0x03u) != 0x03u || delta_cyc == 0ull) return false;
    /* Exact 160,000 Hz from 30,000,000 Hz virtual CPU clock = 2 / 375 ticks per cycle */
    uint64_t scaled = (uint64_t)t->cyc_rem + delta_cyc * 2ull;
    uint64_t ticks  = scaled / 375ull;
    t->cyc_rem      = (uint32_t)(scaled % 375ull);
    if (ticks == 0ull) return false;

    bool ovf_fired = false;
    uint64_t to_ovf = 0x10000ull - (uint64_t)t->count;
    if (ticks < to_ovf) {
        t->count = (uint16_t)(t->count + (uint16_t)ticks);
    } else {
        uint64_t rem = ticks - to_ovf;
        uint64_t period = 0x10000ull - (uint64_t)t->pload;
        if (period == 0ull) period = 0x10000ull;
        uint64_t wraps = 1ull + (rem / period);
        t->count = (uint16_t)((uint64_t)t->pload + (rem % period));
        uint64_t novf = (uint64_t)t->ovf + wraps;
        t->ovf = (novf > 15ull) ? 15u : (uint8_t)novf;
        t->irq |= PCC_IRQ_INT;
        ovf_fired = true;
    }
    return ovf_fired;
}

static void mvme_pcc_sync_timers(jes68k_emu_t *emu) {
    jes68k_mvme_pcc_t *p = &emu->mvme.pcc;
    uint64_t now = mvme_now_cycles(emu);
    if (now <= p->last_sync_cyc) return;
    uint64_t delta = now - p->last_sync_cyc;
    p->last_sync_cyc = now;

    bool f1 = mvme_timer_advance(&p->t1, delta);
    bool f2 = mvme_timer_advance(&p->t2, delta);
    if (f1 || f2) jes68k_emu_update_irqs(emu);
}

static uint8_t mvme_pcc_read8(jes68k_emu_t *emu, uint32_t off) {
    jes68k_mvme_pcc_t *p = &emu->mvme.pcc;
    mvme_pcc_sync_timers(emu);
    mvme_wd_check_deferred(emu);

    switch (off) {
        case 0x00u: return (uint8_t)(p->dmataddr >> 24);
        case 0x01u: return (uint8_t)(p->dmataddr >> 16);
        case 0x02u: return (uint8_t)(p->dmataddr >> 8);
        case 0x03u: return (uint8_t)(p->dmataddr);
        case 0x04u: return (uint8_t)(p->dmadaddr >> 24);
        case 0x05u: return (uint8_t)(p->dmadaddr >> 16);
        case 0x06u: return (uint8_t)(p->dmadaddr >> 8);
        case 0x07u: return (uint8_t)(p->dmadaddr);
        case 0x08u: return (uint8_t)(p->dmabcnt >> 24);
        case 0x09u: return (uint8_t)(p->dmabcnt >> 16);
        case 0x0Au: return (uint8_t)(p->dmabcnt >> 8);
        case 0x0Bu: return (uint8_t)(p->dmabcnt);
        case 0x0Cu: return (uint8_t)(p->dmahold >> 24);
        case 0x0Du: return (uint8_t)(p->dmahold >> 16);
        case 0x0Eu: return (uint8_t)(p->dmahold >> 8);
        case 0x0Fu: return (uint8_t)(p->dmahold);
        case 0x10u: return (uint8_t)(p->t1.pload >> 8);
        case 0x11u: return (uint8_t)(p->t1.pload);
        case 0x12u: return (uint8_t)(p->t1.count >> 8);
        case 0x13u: return (uint8_t)(p->t1.count);
        case 0x14u: return (uint8_t)(p->t2.pload >> 8);
        case 0x15u: return (uint8_t)(p->t2.pload);
        case 0x16u: return (uint8_t)(p->t2.count >> 8);
        case 0x17u: return (uint8_t)(p->t2.count);
        case 0x18u: return p->t1.irq;
        case 0x19u: return (uint8_t)(((p->t1.ovf & 0x0Fu) << 4) | (p->t1.ctl & 0x03u));
        case 0x1Au: return p->t2.irq;
        case 0x1Bu: return (uint8_t)(((p->t2.ovf & 0x0Fu) << 4) | (p->t2.ctl & 0x03u));
        case 0x1Cu: return p->acfirq;
        case 0x1Du: return p->dogirq;
        case 0x1Eu: return p->lpirq;
        case 0x1Fu: return p->lpctl;
        case 0x20u: return p->dmairq;
        case 0x21u: return p->dmacsr;
        case 0x22u: return p->busirq;
        case 0x23u: return p->dmasr;
        case 0x24u: return p->abortirq;
        case 0x25u: return p->tafcr;
        case 0x26u: return p->zsirq;
        case 0x27u: return p->genctl;
        case 0x28u: return p->leirq;
        case 0x29u: return p->gensr;
        case 0x2Au: return p->sbicirq;
        case 0x2Bu: return p->slavebase;
        case 0x2Cu: return p->sw1irq;
        case 0x2Du: return p->vecbase;
        case 0x2Eu: return p->sw2irq;
        case 0x2Fu: return p->chiprev;
        default:    return 0u;
    }
}

static void mvme_pcc_write_w1c_irq(uint8_t *reg, uint8_t val) {
    /* Bit 7 is W1C (writing 1 clears pending INT); bits 0..6 are R/W */
    uint8_t pending = *reg & PCC_IRQ_INT;
    if (val & PCC_IRQ_INT) pending = 0u;
    *reg = (uint8_t)(pending | (val & 0x7Fu));
}

static void mvme_pcc_write_tctl(jes68k_mvme_timer_t *t, uint8_t val) {
    if (val & 0x04u) t->ovf = 0u; /* PCC_TIMER_COVF */
    if ((val & 0x01u) == 0u) {
        /* Disabled -> reset count to preload and clear overflow */
        t->count   = t->pload;
        t->ovf     = 0u;
        t->cyc_rem = 0u;
    } else if ((t->ctl & 0x01u) == 0u) {
        /* 0 -> 1 start transition -> load from preload */
        t->count   = t->pload;
        t->cyc_rem = 0u;
    }
    t->ctl = val & 0x03u;
}

static void mvme_pcc_write8(jes68k_emu_t *emu, uint32_t off, uint8_t val) {
    jes68k_mvme_pcc_t *p = &emu->mvme.pcc;
    mvme_pcc_sync_timers(emu);
    mvme_wd_check_deferred(emu);

    switch (off) {
        case 0x00u: p->dmataddr = (p->dmataddr & 0x00FFFFFFu) | ((uint32_t)val << 24); break;
        case 0x01u: p->dmataddr = (p->dmataddr & 0xFF00FFFFu) | ((uint32_t)val << 16); break;
        case 0x02u: p->dmataddr = (p->dmataddr & 0xFFFF00FFu) | ((uint32_t)val << 8);  break;
        case 0x03u: p->dmataddr = (p->dmataddr & 0xFFFFFF00u) | (uint32_t)val;         break;
        case 0x04u: p->dmadaddr = (p->dmadaddr & 0x00FFFFFFu) | ((uint32_t)val << 24); break;
        case 0x05u: p->dmadaddr = (p->dmadaddr & 0xFF00FFFFu) | ((uint32_t)val << 16); break;
        case 0x06u: p->dmadaddr = (p->dmadaddr & 0xFFFF00FFu) | ((uint32_t)val << 8);  break;
        case 0x07u: p->dmadaddr = (p->dmadaddr & 0xFFFFFF00u) | (uint32_t)val;         break;
        case 0x08u: p->dmabcnt  = (p->dmabcnt  & 0x00FFFFFFu) | ((uint32_t)val << 24); break;
        case 0x09u: p->dmabcnt  = (p->dmabcnt  & 0xFF00FFFFu) | ((uint32_t)val << 16); break;
        case 0x0Au: p->dmabcnt  = (p->dmabcnt  & 0xFFFF00FFu) | ((uint32_t)val << 8);  break;
        case 0x0Bu: p->dmabcnt  = (p->dmabcnt  & 0xFFFFFF00u) | (uint32_t)val;         break;
        case 0x0Cu: p->dmahold  = (p->dmahold  & 0x00FFFFFFu) | ((uint32_t)val << 24); break;
        case 0x0Du: p->dmahold  = (p->dmahold  & 0xFF00FFFFu) | ((uint32_t)val << 16); break;
        case 0x0Eu: p->dmahold  = (p->dmahold  & 0xFFFF00FFu) | ((uint32_t)val << 8);  break;
        case 0x0Fu: p->dmahold  = (p->dmahold  & 0xFFFFFF00u) | (uint32_t)val;         break;
        case 0x10u: p->t1.pload = (uint16_t)((p->t1.pload & 0x00FFu) | ((uint16_t)val << 8)); break;
        case 0x11u: p->t1.pload = (uint16_t)((p->t1.pload & 0xFF00u) | val); break;
        case 0x14u: p->t2.pload = (uint16_t)((p->t2.pload & 0x00FFu) | ((uint16_t)val << 8)); break;
        case 0x15u: p->t2.pload = (uint16_t)((p->t2.pload & 0xFF00u) | val); break;
        case 0x18u: mvme_pcc_write_w1c_irq(&p->t1.irq, val); jes68k_emu_update_irqs(emu); break;
        case 0x19u: mvme_pcc_write_tctl(&p->t1, val); break;
        case 0x1Au: mvme_pcc_write_w1c_irq(&p->t2.irq, val); jes68k_emu_update_irqs(emu); break;
        case 0x1Bu: mvme_pcc_write_tctl(&p->t2, val); break;
        case 0x1Cu: mvme_pcc_write_w1c_irq(&p->acfirq, val); break;
        case 0x1Du: mvme_pcc_write_w1c_irq(&p->dogirq, val); break;
        case 0x1Eu: p->lpirq = (uint8_t)(val & 0x1Fu); break;
        case 0x1Fu: p->lpctl = val; break;
        case 0x20u: mvme_pcc_write_w1c_irq(&p->dmairq, val); jes68k_emu_update_irqs(emu); break;
        case 0x21u:
            p->dmacsr = val;
            if (val & DMAC_CSR_ENABLE) {
                wd_pcc_run_dma(emu, val);
            }
            break;
        case 0x22u: mvme_pcc_write_w1c_irq(&p->busirq, val); break;
        case 0x23u: p->dmasr = val; break;
        case 0x24u: mvme_pcc_write_w1c_irq(&p->abortirq, val); jes68k_emu_update_irqs(emu); break;
        case 0x25u: p->tafcr = val; break;
        case 0x26u: p->zsirq = val; jes68k_emu_update_irqs(emu); break;
        case 0x27u: p->genctl = val; jes68k_emu_update_irqs(emu); break;
        case 0x28u: p->leirq = val; jes68k_emu_update_irqs(emu); break;
        case 0x29u: p->gensr = val; break;
        case 0x2Au:
            mvme_pcc_write_w1c_irq(&p->sbicirq, val);
            if (emu->mvme.wd.asr & SBIC_ASR_INT) p->sbicirq |= PCC_IRQ_INT;
            jes68k_emu_update_irqs(emu);
            break;
        case 0x2Bu: p->slavebase = val; break;
        case 0x2Cu: p->sw1irq = val; jes68k_emu_update_irqs(emu); break;
        case 0x2Du: p->vecbase = val; break;
        case 0x2Eu: p->sw2irq = val; jes68k_emu_update_irqs(emu); break;
        default: break;
    }
}

/* ============================================================================
 * 7. Clean-Room 147Bug ROM (0xFF800000) & TRAP #15 Hypercall Service
 * ============================================================================ */
#define MVME147_BUG_TRAP_ADDR  0xFF800F00u
#define MVME147_BUG_BRDID_ADDR 0xFF800400u

static void mvme_build_147bug_rom(jes68k_mvme147_t *m) {
    memset(m->rom, 0, sizeof(m->rom));
    /* Vector table at 0xFF800000 */
    be32_w(&m->rom[0x000], 0x00008000u); /* Initial SSP */
    be32_w(&m->rom[0x004], 0xFF800220u); /* Reset PC (used by doboot()) */
    be32_w(&m->rom[0x0BC], 0xFF800200u); /* Vector 47 = TRAP #15 */

    /* 0xFF800200: TRAP #15 handler: movl %sp, (0xFF800F00).l ; rte */
    be16_w(&m->rom[0x200], 0x23CFu); /* move.l a7, abs.l */
    be32_w(&m->rom[0x202], MVME147_BUG_TRAP_ADDR);
    be16_w(&m->rom[0x206], 0x4E73u); /* rte */

    /* 0xFF800220: Exit stub: trap #15; .short 0x0063; stop #0x2700; bra.s -6 */
    be16_w(&m->rom[0x220], 0x4E4Fu); /* trap #15 */
    be16_w(&m->rom[0x222], 0x0063u); /* MVMEPROM_EXIT */
    be16_w(&m->rom[0x224], 0x4E72u); /* stop #0x2700 */
    be16_w(&m->rom[0x226], 0x2700u);
    be16_w(&m->rom[0x228], 0x60FAu); /* bra.s -6 */

    /* 0xFF800400: struct mvmeprom_brdid (96 bytes, exact OpenBSD prom.h layout) */
    uint8_t *b = &m->rom[0x400];
    b[0x00] = 'B'; b[0x01] = 'D'; b[0x02] = 'I'; b[0x03] = 'D';
    b[0x04] = 0x01u; /* rev */
    b[0x05] = 0x05u; /* month */
    b[0x06] = 0x01u; /* day */
    b[0x07] = 0x94u; /* year */
    be16_w(&b[0x08], 96u);     /* size */
    be16_w(&b[0x0A], 0u);      /* rsv1 */
    be16_w(&b[0x0C], 0x0147u); /* model = CPU_147 */
    b[0x0E] = 'A'; b[0x0F] = ' '; /* suffix */
    be16_w(&b[0x10], 0u);      /* options */
    b[0x12] = 0x00u;           /* family */
    b[0x13] = 0x30u;           /* cpu = 68030 */
    be32_w(&b[0x1C], 0x02430000u); /* bug rev 2.43 */
}

static uint8_t mvme_va_read8(const jes68k_emu_t *emu, uint32_t va) {
    uint32_t pa = m68k_pmmu_peek_pa(va);
    if (pa < JES68K_MVME147_RAM_SIZE) return emu->ram[pa];
    if (pa >= JES68K_MVME147_ROM_BASE && pa < JES68K_MVME147_ROM_BASE + JES68K_MVME147_ROM_SIZE) {
        return emu->mvme.rom[pa - JES68K_MVME147_ROM_BASE];
    }
    return 0u;
}

static uint16_t mvme_va_read16(const jes68k_emu_t *emu, uint32_t va) {
    return (uint16_t)(((uint16_t)mvme_va_read8(emu, va) << 8) | mvme_va_read8(emu, va + 1u));
}

static uint32_t mvme_va_read32(const jes68k_emu_t *emu, uint32_t va) {
    return ((uint32_t)mvme_va_read8(emu, va) << 24) |
           ((uint32_t)mvme_va_read8(emu, va + 1u) << 16) |
           ((uint32_t)mvme_va_read8(emu, va + 2u) << 8) |
           (uint32_t)mvme_va_read8(emu, va + 3u);
}

static void mvme_va_write32(jes68k_emu_t *emu, uint32_t va, uint32_t val) {
    uint32_t pa = m68k_pmmu_peek_pa(va);
    if (pa + 3u < JES68K_MVME147_RAM_SIZE) {
        be32_w(&emu->ram[pa], val);
    }
}

static void mvme_147bug_trap15(jes68k_emu_t *emu, uint32_t sp_va) {
    /* 68030 Format-0 TRAP #15 stack frame: [sp+0]=SR, [sp+2]=PC(->.short id), [sp+6]=fmtvec, [sp+8]=args */
    uint32_t ret_pc = mvme_va_read32(emu, sp_va + 2u);
    uint16_t func   = mvme_va_read16(emu, ret_pc);
    mvme_va_write32(emu, sp_va + 2u, ret_pc + 2u); /* Skip .short func */

    switch (func) {
        case 0x0070u: /* MVMEPROM_GETBRDID */
            mvme_va_write32(emu, sp_va + 8u, MVME147_BUG_BRDID_ADDR);
            break;

        case 0x0020u: { /* MVMEPROM_OUTCHR */
            uint8_t ch = mvme_va_read8(emu, sp_va + 8u);
            mvme_tty_tx_byte(emu, ch);
            break;
        }

        case 0x0021u: /* MVMEPROM_OUTSTR */
        case 0x0022u: { /* MVMEPROM_OUTSTRCRLF */
            uint32_t s_start = mvme_va_read32(emu, sp_va + 8u);
            uint32_t s_end   = mvme_va_read32(emu, sp_va + 12u);
            uint32_t lim = (s_end > s_start && (s_end - s_start) < 1024u) ? (s_end - s_start) : 0u;
            for (uint32_t i = 0u; i < lim; i++) {
                uint8_t c = mvme_va_read8(emu, s_start + i);
                if (c) mvme_tty_tx_byte(emu, c);
            }
            if (func == 0x0022u) {
                mvme_tty_tx_byte(emu, '\r');
                mvme_tty_tx_byte(emu, '\n');
            }
            break;
        }

        case 0x0063u: /* MVMEPROM_EXIT */
            jes68k_vt100_puts(&emu->vt, "\r\n\x1B[1;33m147-Bug>\x1B[0m Halted.\r\n");
            emu->sys_halted = true;
            break;

        default:
            break;
    }
}

/* ============================================================================
 * 8. Interrupt Priority & Vectored ACK
 * ============================================================================ */
static void mvme_find_top_irq(const jes68k_emu_t *emu, int filter_ipl, int *out_ipl, int *out_vec) {
    const jes68k_mvme147_t *m = &emu->mvme;
    const jes68k_mvme_pcc_t *p = &m->pcc;
    *out_ipl = M68K_IRQ_NONE;
    *out_vec = -1;

    if (!m->active || !(p->genctl & PCC_GENCTL_IEN)) return;

    struct { int ipl; uint8_t vec; bool active; } srcs[9] = {
        { 7,                         PCCV_ABORT,  (p->abortirq & (PCC_IRQ_INT | PCC_IRQ_IEN)) == (PCC_IRQ_INT | PCC_IRQ_IEN) },
        { (int)(p->t1.irq & 7u),     PCCV_TIMER1, (p->t1.irq   & (PCC_IRQ_INT | PCC_IRQ_IEN)) == (PCC_IRQ_INT | PCC_IRQ_IEN) },
        { (int)(p->t2.irq & 7u),     PCCV_TIMER2, (p->t2.irq   & (PCC_IRQ_INT | PCC_IRQ_IEN)) == (PCC_IRQ_INT | PCC_IRQ_IEN) },
        { (int)(p->zsirq & 7u),      PCCV_ZS,     ((p->zsirq & PCC_IRQ_IEN) != 0u) && (mvme_scc_chip_irq(&m->scc[0]) || mvme_scc_chip_irq(&m->scc[1])) },
        { (int)(p->leirq & 7u),      PCCV_LE,     ((p->leirq & PCC_IRQ_IEN) != 0u) && ((m->lance.csr[0] & (LE_CSR0_INTR | LE_CSR0_INEA)) == (LE_CSR0_INTR | LE_CSR0_INEA)) },
        { (int)(p->sbicirq & 7u),    PCCV_SBIC,   (p->sbicirq  & (PCC_IRQ_INT | PCC_IRQ_IEN)) == (PCC_IRQ_INT | PCC_IRQ_IEN) },
        { (int)(p->dmairq & 7u),     PCCV_DMA,    (p->dmairq   & (PCC_IRQ_INT | PCC_IRQ_IEN)) == (PCC_IRQ_INT | PCC_IRQ_IEN) },
        { (int)(p->sw1irq & 7u),     PCCV_SOFT1,  (p->sw1irq   & (PCC_IRQ_INT | PCC_IRQ_IEN)) == (PCC_IRQ_INT | PCC_IRQ_IEN) },
        { (int)(p->sw2irq & 7u),     PCCV_SOFT2,  (p->sw2irq   & (PCC_IRQ_INT | PCC_IRQ_IEN)) == (PCC_IRQ_INT | PCC_IRQ_IEN) },
    };

    int best_ipl = M68K_IRQ_NONE;
    int best_vec = -1;
    for (int i = 0; i < 9; i++) {
        if (!srcs[i].active || srcs[i].ipl == 0) continue;
        if (filter_ipl > 0 && srcs[i].ipl != filter_ipl) continue;
        if (srcs[i].ipl > best_ipl) {
            best_ipl = srcs[i].ipl;
            best_vec = (int)((p->vecbase & 0xF0u) | srcs[i].vec);
        }
    }
    *out_ipl = best_ipl;
    *out_vec = best_vec;
}

int jes68k_mvme147_active_ipl(const jes68k_emu_t *emu) {
    int ipl = M68K_IRQ_NONE, vec = -1;
    mvme_find_top_irq(emu, 0, &ipl, &vec);
    return ipl;
}

int jes68k_mvme147_int_ack(jes68k_emu_t *emu, int int_level) {
    mvme_pcc_sync_timers(emu);
    mvme_wd_check_deferred(emu);
    int ipl = M68K_IRQ_NONE, vec = -1;
    mvme_find_top_irq(emu, int_level, &ipl, &vec);
    if (vec >= 0) return vec;
    return M68K_INT_ACK_SPURIOUS;
}

void jes68k_mvme147_tick_cycles(jes68k_emu_t *emu, uint32_t cycles) {
    if (!emu || !emu->mvme.active) return;
    mvme_pcc_sync_timers(emu);
    mvme_wd_check_deferred(emu);
    mvme_lance_try_rx(emu);

    emu->mvme.sec_cycles += cycles;
    while (emu->mvme.sec_cycles >= JES68K_MVME147_CPU_HZ) {
        emu->mvme.sec_cycles -= JES68K_MVME147_CPU_HZ;
        emu->mvme.unix_time_sec++;
        mvme_rtc_refresh_tod(&emu->mvme);
    }
}

/* ============================================================================
 * 9. Physical Bus Decode (8 / 16 / 32-bit + Bus Error on Unmapped VME Probes)
 * ============================================================================ */
static void mvme_bus_error(jes68k_emu_t *emu, uint32_t addr, bool is_write) {
    emu->bus_errors++;
    m68k_trigger_bus_error(addr, is_write ? 1 : 0);
}

uint8_t jes68k_mvme147_read8(jes68k_emu_t *emu, uint32_t addr) {
    jes68k_mvme147_t *m = &emu->mvme;
    if (addr < JES68K_MVME147_RAM_SIZE) {
        return emu->ram[addr];
    }
    if (addr >= JES68K_MVME147_ROM_BASE && addr < JES68K_MVME147_ROM_BASE + JES68K_MVME147_ROM_SIZE) {
        return m->rom[addr - JES68K_MVME147_ROM_BASE];
    }
    /* MK48T02 NVRAM + TOD @ 0xFFFE0000..0xFFFE07FF */
    if (addr >= 0xFFFE0000u && addr < 0xFFFE0800u) {
        uint32_t off = addr - 0xFFFE0000u;
        if (off >= 0x7F8u) mvme_rtc_refresh_tod(m);
        return m->nvram[off];
    }
    /* Motorola PCC @ 0xFFFE1000..0xFFFE102F */
    if (addr >= 0xFFFE1000u && addr < 0xFFFE1030u) {
        return mvme_pcc_read8(emu, addr - 0xFFFE1000u);
    }
    /* Am7990 LANCE @ 0xFFFE1800..0xFFFE1803 */
    if (addr >= 0xFFFE1800u && addr < 0xFFFE1804u) {
        uint16_t w = mvme_lance_read16(emu, addr - 0xFFFE1800u);
        return (addr & 1u) ? (uint8_t)(w & 0xFFu) : (uint8_t)(w >> 8);
    }
    /* VMEchip1 @ 0xFFFE2000..0xFFFE202F */
    if (addr >= 0xFFFE2000u && addr < 0xFFFE2030u) {
        uint16_t w = m->vme1[(addr - 0xFFFE2000u) >> 1];
        return (addr & 1u) ? (uint8_t)(w & 0xFFu) : (uint8_t)(w >> 8);
    }
    /* Zilog Z8530 SCC0 (zs0) @ 0xFFFE3000..0xFFFE3003 */
    if (addr >= 0xFFFE3000u && addr < 0xFFFE3004u) {
        return mvme_scc_read(emu, 0, addr - 0xFFFE3000u);
    }
    /* Zilog Z8530 SCC1 (zs1) @ 0xFFFE3800..0xFFFE3803 */
    if (addr >= 0xFFFE3800u && addr < 0xFFFE3804u) {
        return mvme_scc_read(emu, 1, addr - 0xFFFE3800u);
    }
    /* WD33C93B SCSI (wdsc0) @ 0xFFFE4000..0xFFFE4001 */
    if (addr >= 0xFFFE4000u && addr < 0xFFFE4002u) {
        return mvme_wd_read(emu, addr - 0xFFFE4000u);
    }
    mvme_bus_error(emu, addr, false);
    return 0xFFu;
}

uint16_t jes68k_mvme147_read16(jes68k_emu_t *emu, uint32_t addr) {
    jes68k_mvme147_t *m = &emu->mvme;
    if (addr + 1u < JES68K_MVME147_RAM_SIZE) {
        return be16_r(&emu->ram[addr]);
    }
    if (addr >= JES68K_MVME147_ROM_BASE && addr + 1u < JES68K_MVME147_ROM_BASE + JES68K_MVME147_ROM_SIZE) {
        return be16_r(&m->rom[addr - JES68K_MVME147_ROM_BASE]);
    }
    if (addr >= 0xFFFE1800u && addr < 0xFFFE1804u) {
        return mvme_lance_read16(emu, addr - 0xFFFE1800u);
    }
    if (addr >= 0xFFFE2000u && addr < 0xFFFE2030u) {
        return m->vme1[(addr - 0xFFFE2000u) >> 1];
    }
    if ((addr >= 0xFFFE0000u && addr < 0xFFFE0800u) ||
        (addr >= 0xFFFE1000u && addr < 0xFFFE1030u)) {
        uint8_t hi = jes68k_mvme147_read8(emu, addr);
        uint8_t lo = jes68k_mvme147_read8(emu, addr + 1u);
        return (uint16_t)(((uint16_t)hi << 8) | lo);
    }
    mvme_bus_error(emu, addr, false);
    return 0xFFFFu;
}

uint32_t jes68k_mvme147_read32(jes68k_emu_t *emu, uint32_t addr) {
    jes68k_mvme147_t *m = &emu->mvme;
    if (addr + 3u < JES68K_MVME147_RAM_SIZE) {
        return be32_r(&emu->ram[addr]);
    }
    if (addr >= JES68K_MVME147_ROM_BASE && addr + 3u < JES68K_MVME147_ROM_BASE + JES68K_MVME147_ROM_SIZE) {
        return be32_r(&m->rom[addr - JES68K_MVME147_ROM_BASE]);
    }
    if ((addr >= 0xFFFE0000u && addr < 0xFFFE0800u) ||
        (addr >= 0xFFFE1000u && addr < 0xFFFE1030u)) {
        uint32_t b0 = jes68k_mvme147_read8(emu, addr);
        uint32_t b1 = jes68k_mvme147_read8(emu, addr + 1u);
        uint32_t b2 = jes68k_mvme147_read8(emu, addr + 2u);
        uint32_t b3 = jes68k_mvme147_read8(emu, addr + 3u);
        return (b0 << 24) | (b1 << 16) | (b2 << 8) | b3;
    }
    mvme_bus_error(emu, addr, false);
    return 0xFFFFFFFFu;
}

void jes68k_mvme147_write8(jes68k_emu_t *emu, uint32_t addr, uint8_t val) {
    jes68k_mvme147_t *m = &emu->mvme;
    if (addr < JES68K_MVME147_RAM_SIZE) {
        emu->ram[addr] = val;
        return;
    }
    if (addr >= 0xFFFE0000u && addr < 0xFFFE0800u) {
        uint32_t off = addr - 0xFFFE0000u;
        m->nvram[off] = val;
        return;
    }
    if (addr >= 0xFFFE1000u && addr < 0xFFFE1030u) {
        mvme_pcc_write8(emu, addr - 0xFFFE1000u, val);
        return;
    }
    if (addr >= 0xFFFE2000u && addr < 0xFFFE2030u) {
        uint32_t idx = (addr - 0xFFFE2000u) >> 1;
        if (addr & 1u) m->vme1[idx] = (uint16_t)((m->vme1[idx] & 0xFF00u) | val);
        else           m->vme1[idx] = (uint16_t)((m->vme1[idx] & 0x00FFu) | ((uint16_t)val << 8));
        return;
    }
    if (addr >= 0xFFFE3000u && addr < 0xFFFE3004u) {
        mvme_scc_write(emu, 0, addr - 0xFFFE3000u, val);
        return;
    }
    if (addr >= 0xFFFE3800u && addr < 0xFFFE3804u) {
        mvme_scc_write(emu, 1, addr - 0xFFFE3800u, val);
        return;
    }
    if (addr >= 0xFFFE4000u && addr < 0xFFFE4002u) {
        mvme_wd_write(emu, addr - 0xFFFE4000u, val);
        return;
    }
    mvme_bus_error(emu, addr, true);
}

void jes68k_mvme147_write16(jes68k_emu_t *emu, uint32_t addr, uint16_t val) {
    jes68k_mvme147_t *m = &emu->mvme;
    if (addr + 1u < JES68K_MVME147_RAM_SIZE) {
        be16_w(&emu->ram[addr], val);
        return;
    }
    if (addr >= 0xFFFE1800u && addr < 0xFFFE1804u) {
        mvme_lance_write16(emu, addr - 0xFFFE1800u, val);
        return;
    }
    if (addr >= 0xFFFE2000u && addr < 0xFFFE2030u) {
        uint32_t idx = (addr - 0xFFFE2000u) >> 1;
        m->vme1[idx] = val;
        if (idx == 0u && (val & 0x0002u)) { /* VME1_SCON_SRESET */
            jes68k_vt100_puts(&emu->vt, "\r\n\x1B[1;33m147-Bug>\x1B[0m System Reset.\r\n");
            emu->sys_halted = true;
        }
        return;
    }
    if ((addr >= 0xFFFE0000u && addr < 0xFFFE0800u) ||
        (addr >= 0xFFFE1000u && addr < 0xFFFE1030u)) {
        jes68k_mvme147_write8(emu, addr,      (uint8_t)(val >> 8));
        jes68k_mvme147_write8(emu, addr + 1u, (uint8_t)(val & 0xFFu));
        return;
    }
    mvme_bus_error(emu, addr, true);
}

void jes68k_mvme147_write32(jes68k_emu_t *emu, uint32_t addr, uint32_t val) {
    if (addr + 3u < JES68K_MVME147_RAM_SIZE) {
        be32_w(&emu->ram[addr], val);
        return;
    }
    if (addr == MVME147_BUG_TRAP_ADDR) {
        mvme_147bug_trap15(emu, val);
        return;
    }
    if ((addr >= 0xFFFE0000u && addr < 0xFFFE0800u) ||
        (addr >= 0xFFFE1000u && addr < 0xFFFE1030u)) {
        jes68k_mvme147_write8(emu, addr,      (uint8_t)(val >> 24));
        jes68k_mvme147_write8(emu, addr + 1u, (uint8_t)(val >> 16));
        jes68k_mvme147_write8(emu, addr + 2u, (uint8_t)(val >> 8));
        jes68k_mvme147_write8(emu, addr + 3u, (uint8_t)(val));
        return;
    }
    mvme_bus_error(emu, addr, true);
}

uint8_t jes68k_mvme147_peek8(const jes68k_emu_t *emu, uint32_t addr) {
    if (addr < JES68K_MVME147_RAM_SIZE) return emu->ram[addr];
    if (addr >= JES68K_MVME147_ROM_BASE && addr < JES68K_MVME147_ROM_BASE + JES68K_MVME147_ROM_SIZE) {
        return emu->mvme.rom[addr - JES68K_MVME147_ROM_BASE];
    }
    return 0u;
}

/* ============================================================================
 * 10. Lifecycle & OpenBSD/mvme68k ELF32 Boot Loader
 * ============================================================================ */
void jes68k_mvme147_init(jes68k_mvme147_t *m) {
    memset(m, 0, sizeof(*m));
    m->wd.data_buf = (uint8_t *)calloc(1u, MVME_WD_BUF_SIZE);
    mvme_build_147bug_rom(m);
    mvme_nvram_init(m);
}

void jes68k_mvme147_destroy(jes68k_mvme147_t *m) {
    if (!m) return;
    if (m->wd.data_buf) {
        free(m->wd.data_buf);
        m->wd.data_buf = NULL;
    }
}

void jes68k_mvme147_reset(jes68k_emu_t *emu) {
    jes68k_mvme147_t *m = &emu->mvme;
    uint8_t *saved_buf = m->wd.data_buf;
    const uint8_t *saved_sd1 = m->sd1_data;
    uint64_t saved_sd1_secs  = m->sd1_sectors;
    memset(m, 0, sizeof(*m));
    m->wd.data_buf = saved_buf;
    m->sd1_data    = saved_sd1;
    m->sd1_sectors = saved_sd1_secs;
    if (!m->wd.data_buf) {
        m->wd.data_buf = (uint8_t *)calloc(1u, MVME_WD_BUF_SIZE);
    }

    m->active        = true;
    m->unix_time_sec = jes68k_start_date(1797850000ull, false); /* fixed: 2026-12-21 */
    m->sec_cycles    = 0u;
    m->chunk_budget  = 0u;

    mvme_build_147bug_rom(m);
    mvme_nvram_init(m);
    mvme_rtc_refresh_tod(m);

    /* VMEchip1: SCON jumper set (bit 0) -> system controller */
    m->vme1[0] = 0x0001u;

    /* PCC defaults */
    m->pcc.vecbase       = 0x40u;
    m->pcc.chiprev       = 0x01u;
    m->pcc.last_sync_cyc = 0ull;

    /* Dual Z8530 SCC */
    mvme_scc_init_one(&m->scc[0]);
    mvme_scc_init_one(&m->scc[1]);

    /* LANCE defaults */
    m->lance.csr[0] = LE_CSR0_STOP;

    /* WD33C93B defaults */
    m->wd.target_id = -1;
    m->wd.phase     = SCSI_PH_BUS_FREE;

    /* Sync host-gateway MAC with MVME147 NVRAM MAC (08:00:3e:4a:14:70) */
    emu->net[0].mac[0] = 0x08u; emu->net[0].mac[1] = 0x00u; emu->net[0].mac[2] = 0x3Eu;
    emu->net[0].mac[3] = m->nvram[0x0778];
    emu->net[0].mac[4] = m->nvram[0x0779];
    emu->net[0].mac[5] = m->nvram[0x077A];
    emu->net[0].link_up = true;
    emu->net[0].tx_packets = 0u;
    emu->net[0].rx_packets = 0u;
    jes68k_net_reset(&emu->net_gw);
}

bool jes68k_mvme147_boot_elf(jes68k_emu_t *emu, const uint8_t *elf, size_t len, uint32_t boothowto) {
    if (!emu || !emu->ram || !elf || len < 52u) return false;
    if (elf[0] != 0x7Fu || elf[1] != 'E' || elf[2] != 'L' || elf[3] != 'F') return false;
    if (elf[4] != 1u || elf[5] != 2u) return false; /* ELF32 Big-Endian */
    if (be16_r(elf + 18) != 4u) return false;       /* EM_68K */

    uint32_t entry   = be32_r(elf + 24);
    uint32_t phoff   = be32_r(elf + 28);
    uint16_t phentsz = be16_r(elf + 42);
    uint16_t phnum   = be16_r(elf + 44);
    if (phoff + (uint32_t)phentsz * phnum > len) return false;

    memset(emu->ram, 0, JES68K_MVME147_RAM_SIZE);

    for (uint16_t i = 0u; i < phnum; i++) {
        const uint8_t *ph = elf + phoff + (uint32_t)i * phentsz;
        uint32_t p_type   = be32_r(ph + 0);
        if (p_type != 1u) continue; /* PT_LOAD */
        uint32_t p_offset = be32_r(ph + 4);
        uint32_t p_paddr  = be32_r(ph + 12);
        uint32_t p_filesz = be32_r(ph + 16);
        uint32_t p_memsz  = be32_r(ph + 20);
        if (p_offset + p_filesz > len) return false;
        if (p_paddr + p_memsz > JES68K_MVME147_RAM_SIZE) return false;
        memcpy(emu->ram + p_paddr, elf + p_offset, p_filesz);
        if (p_memsz > p_filesz) {
            memset(emu->ram + p_paddr + p_filesz, 0, p_memsz - p_filesz);
        }
    }

    emu->sys_halted   = false;
    emu->cpu_idle     = false;
    emu->bus_errors   = 0u;
    emu->irqs_taken   = 0u;
    emu->total_cycles = 0ull;
    emu->tty_tx_head  = emu->tty_tx_tail = emu->tty_tx_cnt = 0u;

    jes68k_vt100_reset(&emu->vt);
    jes68k_vt100_puts(&emu->vt,
        "\x1B[1;33mMotorola MVME147-022B  147-Bug Rev 2.43 (JES-68K Clean-Room)\x1B[0m\r\n"
        "MC68030 + MC68882 FPU | 32MB RAM | PCC | WD33C93B SCSI | Am7990 LANCE\r\n"
        "Booting OpenBSD/mvme68k 5.5 from sd(0,0,0)...\r\n\r\n");

    jes68k_mvme147_reset(emu);
    jes68k_emu_set_mode(emu, JES68K_EMU_MODE_MVME147);

    /* Stack arguments expected by OpenBSD/mvme68k locore.s start():
     *   sp+0 : return address
     *   sp+4 : boothowto
     *   sp+8 : bootaddr    (0xFFFE4000 = wdsc0)
     *   sp+12: bootctrllun (0 = SCSI target 0 on MVME147)
     *   sp+16: bootdevlun  (0)
     *   sp+20: bootpart    (0 = partition a)
     *   sp+24: esyms       (0) */
    uint32_t sp = 0x00008000u;
    be32_w(&emu->ram[sp + 0u],  0xFF800220u);
    be32_w(&emu->ram[sp + 4u],  boothowto);
    be32_w(&emu->ram[sp + 8u],  0xFFFE4000u);
    be32_w(&emu->ram[sp + 12u], 0u);
    be32_w(&emu->ram[sp + 16u], 0u);
    be32_w(&emu->ram[sp + 20u], 0u);
    be32_w(&emu->ram[sp + 24u], 0u);

    m68k_set_cpu_type(M68K_CPU_TYPE_68030);
    m68k_set_irq(M68K_IRQ_NONE);
    m68k_pulse_reset();
    /* Clear all GPRs & control regs to authentic clean 147Bug handoff state
     * (OpenBSD 5.5 locore.s Lmotommu2 writes TC scratch via %a2@ expecting low RAM!) */
    for (int r = 0; r < 8; r++) m68k_set_reg((m68k_register_t)(M68K_REG_D0 + r), 0u);
    for (int r = 0; r < 7; r++) m68k_set_reg((m68k_register_t)(M68K_REG_A0 + r), 0u);
    m68k_set_reg(M68K_REG_CACR, 0u);
    m68k_set_reg(M68K_REG_SFC,  0u);
    m68k_set_reg(M68K_REG_DFC,  0u);
    m68k_set_reg(M68K_REG_SR,   0x2700u);
    m68k_set_reg(M68K_REG_VBR,  JES68K_MVME147_ROM_BASE);
    m68k_set_reg(M68K_REG_SP,   sp);
    m68k_set_reg(M68K_REG_PC,   entry);
    return true;
}
