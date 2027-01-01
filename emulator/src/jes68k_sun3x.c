/*
 * JES-68K — Sun-3/80 ("Hydra", sun3x) Complete Hardware Chipset
 *
 * Emulates the exact Sun-3/80 physical bus, 2048-entry IOMMU, Mostek MK48T02
 * NVRAM/IDPROM/RTC, Dual Zilog Z8530 SCC (kbd/ms + ttya/ttyb), NCR 53C90 /
 * Emulex ESP100 SCSI + Sun-3/80 Rev 0 DMA engine, AMD Am7990 LANCE Ethernet
 * (bridged into jes68k_net.c), bwtwo 1152x900 framebuffer, and a clean-room
 * Sun-3/80 OpenMON Rev 3.0.3 Boot PROM compatible with real SunOS 4.1.1!
 */
#include "jes68k_sun3x.h"
#include "jes68k_emu.h"
#include "m68k.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * 1. Clean-Room Sun-3/80 OpenMON 3.0.3 PROM Memory Map (top 256 KB of 32 MB RAM)
 * ============================================================================ */
#define SUN3X_PROM_PHYS_BASE    0x63000000u
#define SUN3X_PROM_VIRT_BASE    0xFEFE0000u
#define SUN3X_PROM_TRAP_PA      0x6301FF00u /* Internal hypercall page inside clean-room PROM */
#define SUN3X_PROM_TRAP_VA      0xFEFFFF00u

/* Top 256 KB of 32 MB RAM reserved for PROM page tables & globals (0x01FC0000..0x01FFFFFF) */
#define SUN3X_MON_RAM_PA        0x01FC0000u
#define SUN3X_MON_RAM_VA        0xFEF40000u /* Mapped inside mon_l3pt[192..223] (256 KB) */

#define SUN3X_L1PT_PA           (SUN3X_MON_RAM_PA + 0x0000u) /* 1024 B: 128 x 8B long desc */
#define SUN3X_L2PT_LO_PA        (SUN3X_MON_RAM_PA + 0x0400u) /*  256 B: 64 x 4B short desc (0x00000000) */
#define SUN3X_L2PT_K0_PA        (SUN3X_MON_RAM_PA + 0x0500u) /*  256 B: 64 x 4B short desc (0xF8000000) */
#define SUN3X_L2PT_MON_PA       (SUN3X_MON_RAM_PA + 0x0600u) /*  256 B: 64 x 4B short desc (0xFE000000) */
#define SUN3X_MON_L3PT_PA       (SUN3X_MON_RAM_PA + 0x2000u) /* 1024 B: 256 x 4B (0xFEE00000..0xFEFFFFFF) */
#define SUN3X_MON_L3PT_VA       (SUN3X_MON_RAM_VA + 0x2000u)
#define SUN3X_SHADOW_L3PT_PA    (SUN3X_MON_RAM_PA + 0x3000u) /*  512 B: 128 x 4B (0xFFF00000..0xFFFFFFFF) */
#define SUN3X_SHADOW_L3PT_VA    (SUN3X_MON_RAM_VA + 0x3000u)
#define SUN3X_LO_L3PT_PA        (SUN3X_MON_RAM_PA + 0x4000u) /* 2048 B: 512 x 4B (low 4 MB 1:1) */
#define SUN3X_LO_L3PT_VA        (SUN3X_MON_RAM_VA + 0x4000u)
#define SUN3X_OBIO_L3PT_PA      (SUN3X_MON_RAM_PA + 0x5000u) /*  256 B: 64 x 4B (0xFED80000..0xFEDFFFFF) */

/* PROM global variables area (PA 0x01FC6000 / VA 0xFEF46000) */
#define SUN3X_GLOB_PA           (SUN3X_MON_RAM_PA + 0x6000u)
#define SUN3X_GLOB_VA           (SUN3X_MON_RAM_VA + 0x6000u)
#define SUN3X_NMICLOCK_PA       (SUN3X_GLOB_PA + 0x0050u)

/* Big-endian RAM/buffer helpers */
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

/* Forward declarations */
static void sun3x_tty_tx_byte(jes68k_emu_t *emu, uint8_t ch);
static void sun3x_lance_try_rx(jes68k_emu_t *emu);

/* ============================================================================
 * 2. Sun-3x IOMMU Translation (24-bit DVMA -> 32-bit Physical RAM)
 * ============================================================================ */
static bool sun3x_iommu_translate(const jes68k_sun3x_t *s, uint32_t dvma_addr, uint32_t *pa_out) {
    uint32_t idx = (dvma_addr & 0x00FFFFFFu) >> 13;
    uint32_t pde = s->iommu[idx];
    if ((pde & 3u) != 1u) return false;
    *pa_out = (pde & 0xFFFFE000u) | (dvma_addr & 0x1FFFu);
    return true;
}

static uint8_t sun3x_dvma_read8(jes68k_emu_t *emu, uint32_t dvma_addr) {
    uint32_t pa = 0u;
    if (sun3x_iommu_translate(&emu->sun3x, dvma_addr, &pa) && pa < JES68K_SUN3X_RAM_SIZE) {
        return emu->ram[pa];
    }
    return 0u;
}

static void sun3x_dvma_write8(jes68k_emu_t *emu, uint32_t dvma_addr, uint8_t val) {
    uint32_t pa = 0u;
    if (sun3x_iommu_translate(&emu->sun3x, dvma_addr, &pa) && pa < JES68K_SUN3X_RAM_SIZE) {
        emu->ram[pa] = val;
    }
}

static uint16_t sun3x_dvma_read16(jes68k_emu_t *emu, uint32_t dvma_addr) {
    return (uint16_t)(((uint16_t)sun3x_dvma_read8(emu, dvma_addr) << 8) |
                       sun3x_dvma_read8(emu, dvma_addr + 1u));
}

static void sun3x_dvma_write16(jes68k_emu_t *emu, uint32_t dvma_addr, uint16_t val) {
    sun3x_dvma_write8(emu, dvma_addr, (uint8_t)(val >> 8));
    sun3x_dvma_write8(emu, dvma_addr + 1u, (uint8_t)(val & 0xFFu));
}

/* ============================================================================
 * 3. Mostek MK48T02 NVRAM + Sun-3/80 IDPROM + BCD TOD Clock (0x64000000)
 * ============================================================================ */
static void sun3x_init_nvram_idprom(jes68k_sun3x_t *s) {
    memset(s->nvram, 0, sizeof(s->nvram));

    /* Standard Sun-3/80 EEPROM defaults (ttya serial console, sd(0,0,0) boot, 32 MB RAM) */
    s->nvram[0x014] = 32u;   /* Installed memory (MB) */
    s->nvram[0x015] = 32u;   /* Memory to test (MB) */
    s->nvram[0x016] = 0x00u; /* Monitor screen size: 1152x900 */
    s->nvram[0x018] = 0x00u; /* Watchdog -> monitor */
    s->nvram[0x019] = 0x00u; /* Normal boot (non-diagnostic) */
    s->nvram[0x01A] = 's';   /* Default boot device: sd(0,0,0) */
    s->nvram[0x01B] = 'd';
    s->nvram[0x01F] = 0x10u; /* Console = ttya (0x10 = ttya, 0x00 = bwtwo) */
    s->nvram[0x058] = 0x25u; /* ttya baud 9600 (0x2580 BE) */
    s->nvram[0x059] = 0x80u;
    s->nvram[0x060] = 0x25u; /* ttyb baud 9600 */
    s->nvram[0x061] = 0x80u;

    /* Sun-3/80 IDPROM @ offset 0x7D8..0x7E7 (16 bytes) */
    uint8_t *id = &s->nvram[0x7D8];
    id[0]  = 0x01u; /* IDPROM format version 1 */
    id[1]  = 0x42u; /* CPU_SUN3X_80 (Sun 3/80 "Hydra"!) */
    id[2]  = 0x08u; /* Authentic Sun Microsystems OUI MAC: 08:00:20:16:38:80 */
    id[3]  = 0x00u;
    id[4]  = 0x20u;
    id[5]  = 0x16u;
    id[6]  = 0x38u;
    id[7]  = 0x80u;
    id[8]  = 0x27u; /* Manufacturing date (1990) */
    id[9]  = 0x00u;
    id[10] = 0x00u;
    id[11] = 0x00u;
    id[12] = 0x16u; /* Serial -> HostID = 0x42163880 */
    id[13] = 0x38u;
    id[14] = 0x80u;
    uint8_t xsum = 0u;
    for (int i = 0; i < 15; i++) xsum ^= id[i];
    id[15] = xsum;

    s->unix_time_sec = jes68k_start_date(676987200ull, false); /* fixed: 1991-06-15 12:00 */
}

static void sun3x_sync_mk48t02_clock(jes68k_sun3x_t *s) {
    /* Only refresh BCD registers when READ-freeze bit (0x40) & WRITE bit (0x80) are clear */
    if (s->nvram[0x7F8] & 0xC0u) return;
    uint64_t t = s->unix_time_sec;
    uint32_t sec  = (uint32_t)(t % 60ull); t /= 60ull;
    uint32_t min  = (uint32_t)(t % 60ull); t /= 60ull;
    uint32_t hour = (uint32_t)(t % 24ull); t /= 24ull;
    uint32_t days = (uint32_t)t;
    uint32_t dow  = ((days + 4u) % 7u) + 1u; /* 1..7 */

    /* Convert days since 1970-01-01 -> (year, month, mday) */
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
    for (int m = 0; m < 12; m++) {
        uint32_t md = (uint32_t)mdays[m] + ((m == 1 && leap) ? 1u : 0u);
        if (days < md) break;
        days -= md;
        mon++;
    }
    uint32_t mday = days + 1u;
    /* SunOS 4.1.1 MK48T02 year base is 1968! (year - 1968 stored as BCD 0..99) */
    uint32_t yr_off = (year >= 1968u) ? ((year - 1968u) % 100u) : 0u;

    s->nvram[0x7F9] = to_bcd(sec)  & 0x7Fu;
    s->nvram[0x7FA] = to_bcd(min)  & 0x7Fu;
    s->nvram[0x7FB] = to_bcd(hour) & 0x3Fu;
    s->nvram[0x7FC] = (uint8_t)(dow & 0x07u);
    s->nvram[0x7FD] = to_bcd(mday) & 0x3Fu;
    s->nvram[0x7FE] = to_bcd(mon)  & 0x1Fu;
    s->nvram[0x7FF] = to_bcd(yr_off);
}

/* ============================================================================
 * 4. Zilog Z8530 SCC (SCC1 kbd/ms @ 0x62000000, SCC2 ttya/ttyb @ 0x62002000)
 * ============================================================================ */
static bool sun3x_scc_irq_active(const jes68k_sun3x_scc_t *scc) {
    /* Master Interrupt Enable is WR9 bit 3 (0x08) on channel A */
    if (!(scc->ch[0].wr[9] & 0x08u)) return false;
    for (int c = 0; c < 2; c++) {
        const jes68k_sun3x_scc_ch_t *ch = &scc->ch[c];
        if (ch->rx_ip && (ch->wr[1] & 0x18u)) return true;
        if (ch->tx_ip && (ch->wr[1] & 0x02u)) return true;
        if (ch->ext_ip && (ch->wr[1] & 0x01u)) return true;
    }
    return false;
}

static void sun3x_scc_push_rx(jes68k_sun3x_scc_ch_t *ch, uint8_t b) {
    if (ch->rx_cnt >= JES68K_SUN3X_SCC_FIFO) return;
    ch->rx_fifo[ch->rx_tail] = b;
    ch->rx_tail = (uint16_t)((ch->rx_tail + 1u) % JES68K_SUN3X_SCC_FIFO);
    ch->rx_cnt++;
    ch->rx_ip = true;
}

static uint8_t sun3x_scc_pop_rx(jes68k_sun3x_scc_ch_t *ch) {
    if (ch->rx_cnt == 0u) return 0u;
    uint8_t b = ch->rx_fifo[ch->rx_head];
    ch->rx_head = (uint16_t)((ch->rx_head + 1u) % JES68K_SUN3X_SCC_FIFO);
    ch->rx_cnt--;
    if (ch->rx_cnt == 0u) ch->rx_ip = false;
    return b;
}

static uint8_t sun3x_scc_read(jes68k_emu_t *emu, int scc_idx, uint32_t off) {
    jes68k_sun3x_scc_t *scc = &emu->sun3x.scc[scc_idx];
    /* Sun-3/80 Z8530 layout: +0=ChB Ctrl, +2=ChB Data, +4=ChA Ctrl, +6=ChA Data */
    int ch_idx = (off & 4u) ? 0 : 1; /* 0 = Ch A, 1 = Ch B */
    bool is_data = (off & 2u) != 0u;
    jes68k_sun3x_scc_ch_t *ch = &scc->ch[ch_idx];

    if (is_data) {
        uint8_t v = sun3x_scc_pop_rx(ch);
        jes68k_emu_update_irqs(emu);
        return v;
    }

    uint8_t reg = ch->reg_ptr;
    ch->reg_ptr = 0u;
    switch (reg) {
        case 0: {
            /* RR0: bit0=RX_AVAIL, bit2=TX_EMPTY, bit3=DCD, bit5=CTS */
            uint8_t r = 0x2Cu; /* TX_EMPTY | DCD | CTS */
            if (ch->rx_cnt > 0u) r |= 0x01u;
            return r;
        }
        case 1:
            return 0x01u; /* All Sent = 1, no parity/framing/overrun errors */
        case 2:
            /* Modified interrupt vector (Ch B returns vector with status encoded) */
            if (ch_idx == 1) {
                uint8_t vec = scc->ch[0].wr[2] & 0xF1u;
                if (scc->ch[0].rx_ip  && (scc->ch[0].wr[1] & 0x18u)) vec |= 0x0Cu;
                else if (scc->ch[0].tx_ip  && (scc->ch[0].wr[1] & 0x02u)) vec |= 0x08u;
                else if (scc->ch[0].ext_ip && (scc->ch[0].wr[1] & 0x01u)) vec |= 0x0Au;
                else if (scc->ch[1].rx_ip  && (scc->ch[1].wr[1] & 0x18u)) vec |= 0x04u;
                else if (scc->ch[1].tx_ip  && (scc->ch[1].wr[1] & 0x02u)) vec |= 0x00u;
                else if (scc->ch[1].ext_ip && (scc->ch[1].wr[1] & 0x01u)) vec |= 0x02u;
                else vec |= 0x06u;
                return vec;
            }
            return scc->ch[0].wr[2];
        case 3:
            /* RR3 (Ch A only): Interrupt Pending bits (gated by WR1 enables) */
            if (ch_idx == 0) {
                uint8_t ip = 0u;
                if (scc->ch[0].rx_ip  && (scc->ch[0].wr[1] & 0x18u)) ip |= 0x20u;
                if (scc->ch[0].tx_ip  && (scc->ch[0].wr[1] & 0x02u)) ip |= 0x10u;
                if (scc->ch[0].ext_ip && (scc->ch[0].wr[1] & 0x01u)) ip |= 0x08u;
                if (scc->ch[1].rx_ip  && (scc->ch[1].wr[1] & 0x18u)) ip |= 0x04u;
                if (scc->ch[1].tx_ip  && (scc->ch[1].wr[1] & 0x02u)) ip |= 0x02u;
                if (scc->ch[1].ext_ip && (scc->ch[1].wr[1] & 0x01u)) ip |= 0x01u;
                return ip;
            }
            return 0u;
        case 8:
            return sun3x_scc_pop_rx(ch);
        case 12:
            return ch->wr[12];
        case 13:
            return ch->wr[13];
        case 15:
            return ch->wr[15];
        default:
            return 0u;
    }
}

static void sun3x_scc_write(jes68k_emu_t *emu, int scc_idx, uint32_t off, uint8_t val) {
    jes68k_sun3x_scc_t *scc = &emu->sun3x.scc[scc_idx];
    int ch_idx = (off & 4u) ? 0 : 1; /* 0 = Ch A, 1 = Ch B */
    bool is_data = (off & 2u) != 0u;
    jes68k_sun3x_scc_ch_t *ch = &scc->ch[ch_idx];

    if (is_data) {
        /* SCC2 Channel A = ttya serial console! Strip bit-7 software parity (SunOS getty 7E1!) */
        if (scc_idx == 1 && ch_idx == 0) {
            sun3x_tty_tx_byte(emu, (uint8_t)(val & 0x7Fu));
        } else if (scc_idx == 0 && ch_idx == 0) {
            /* Sun Type-4 keyboard command (0x01 = reset -> reply 0xFF 0x04 0x7F) */
            if (val == 0x01u) {
                sun3x_scc_push_rx(ch, 0xFFu);
                sun3x_scc_push_rx(ch, 0x04u);
                sun3x_scc_push_rx(ch, 0x7Fu);
            } else if (val == 0x0Fu) {
                /* Layout request -> reply 0xFE 0x00 */
                sun3x_scc_push_rx(ch, 0xFEu);
                sun3x_scc_push_rx(ch, 0x00u);
            }
        }
        /* Instantaneous TX complete -> assert TX_IP if TX interrupts enabled */
        if (ch->wr[1] & 0x02u) ch->tx_ip = true;
        jes68k_emu_update_irqs(emu);
        return;
    }

    uint8_t reg = ch->reg_ptr;
    ch->reg_ptr = 0u;
    if (reg == 0u) {
        uint8_t cmd = (val >> 3) & 7u;
        ch->reg_ptr = (cmd == 1u) ? (uint8_t)((val & 7u) | 8u) : (uint8_t)(val & 7u);
        if (cmd == 2u) {
            /* Reset Ext/Status Interrupts */
            ch->ext_ip = false;
        } else if (cmd == 5u) {
            /* Reset TX Interrupt Pending */
            ch->tx_ip = false;
        } else if (cmd == 7u) {
            /* Reset Highest IUS */
        }
        jes68k_emu_update_irqs(emu);
        return;
    }

    ch->wr[reg] = val;
    if (reg == 9u) {
        /* WR9 shared across A & B; bits 7:6 reset A/B/hardware */
        scc->ch[0].wr[9] = val;
        scc->ch[1].wr[9] = val;
        uint8_t rst = (val >> 6) & 3u;
        if (rst == 3u) {
            for (int i = 0; i < 2; i++) {
                scc->ch[i].rx_ip = scc->ch[i].tx_ip = scc->ch[i].ext_ip = false;
                scc->ch[i].wr[1] = 0u;
            }
        } else if (rst == 2u) {
            scc->ch[0].rx_ip = scc->ch[0].tx_ip = scc->ch[0].ext_ip = false;
            scc->ch[0].wr[1] = 0u;
        } else if (rst == 1u) {
            scc->ch[1].rx_ip = scc->ch[1].tx_ip = scc->ch[1].ext_ip = false;
            scc->ch[1].wr[1] = 0u;
        }
    } else if (reg == 8u) {
        if (scc_idx == 1 && ch_idx == 0) {
            sun3x_tty_tx_byte(emu, (uint8_t)(val & 0x7Fu));
        }
        if (ch->wr[1] & 0x02u) ch->tx_ip = true;
    }
    jes68k_emu_update_irqs(emu);
}

/* ============================================================================
 * 5. NCR 53C90 / Emulex ESP100 SCSI (0x66000000) + Sun-3/80 Rev 0 DMA (0x66001000)
 * ============================================================================ */
#define ESP_STAT_INT     0x80u
#define ESP_STAT_TC      0x10u
#define ESP_PHASE_DOUT   0u
#define ESP_PHASE_DIN    1u
#define ESP_PHASE_CMD    2u
#define ESP_PHASE_STAT   3u
#define ESP_PHASE_MOUT   6u
#define ESP_PHASE_MIN    7u

#define ESP_INTR_RST     0x80u
#define ESP_INTR_ILL     0x40u
#define ESP_INTR_DIS     0x20u
#define ESP_INTR_BS      0x10u
#define ESP_INTR_FC      0x08u

#define DMA_CSR_INT_PEND 0x00000001u
#define DMA_CSR_ERR_PEND 0x00000002u
#define DMA_CSR_INT_EN   0x00000010u
#define DMA_CSR_FLUSH    0x00000020u
#define DMA_CSR_DRAIN    0x00000040u
#define DMA_CSR_RESET    0x00000080u
#define DMA_CSR_WRITE    0x00000100u /* 1 = Device -> Memory (SCSI READ) */
#define DMA_CSR_EN_DMA   0x00000200u

static void esp_fifo_push(jes68k_sun3x_esp_t *e, uint8_t b) {
    if (e->fifo_cnt < 16u) e->fifo[e->fifo_cnt++] = b;
}

static uint8_t esp_fifo_pop(jes68k_sun3x_esp_t *e) {
    if (e->fifo_cnt == 0u) return 0u;
    uint8_t v = e->fifo[0];
    if (e->fifo_cnt > 1u) memmove(&e->fifo[0], &e->fifo[1], e->fifo_cnt - 1u);
    e->fifo_cnt--;
    return v;
}

static void esp_raise_irq(jes68k_emu_t *emu, uint8_t intr_bits, uint8_t step_bits, bool tc) {
    jes68k_sun3x_esp_t *e = &emu->sun3x.esp;
    e->intr  = intr_bits;
    e->step  = step_bits;
    e->stat  = (uint8_t)(ESP_STAT_INT | (tc ? ESP_STAT_TC : 0u) | (e->phase & 7u));
    e->dma_csr |= DMA_CSR_INT_PEND;
    jes68k_emu_update_irqs(emu);
}

static void esp_disk_read_sectors(jes68k_emu_t *emu, uint32_t lba, uint32_t count, uint8_t *dst) {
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

static void esp_disk_write_sectors(jes68k_emu_t *emu, uint32_t lba, uint32_t count, const uint8_t *src) {
    for (uint32_t i = 0u; i < count; i++) {
        jes68k_emu_disk_write_bytes(emu, (uint64_t)(lba + i) * 512ull, src + i * 512u, 512u);
    }
    emu->blk.sectors_written += count;
}

static void esp_execute_scsi_cdb(jes68k_emu_t *emu) {
    jes68k_sun3x_esp_t *e = &emu->sun3x.esp;
    uint8_t op = e->cdb[0];
    uint8_t lun = (e->cdb[1] >> 5) & 7u;

    e->data_len      = 0u;
    e->data_pos      = 0u;
    e->data_is_write = false;
    e->status_byte   = 0x00u; /* GOOD */
    e->msg_in_byte   = 0x00u; /* COMMAND COMPLETE */

    /* Only LUN 0 exists on SCSI target 0 (sd0) */
    if (lun != 0u && op != 0x12u && op != 0x03u) {
        e->status_byte = 0x02u; /* CHECK CONDITION */
        e->sense_key   = 0x05u; /* ILLEGAL REQUEST */
        e->sense_asc   = 0x25u; /* LOGICAL UNIT NOT SUPPORTED */
        e->phase       = ESP_PHASE_STAT;
        return;
    }

    uint64_t sectors = emu->blk.disk_sectors ? emu->blk.disk_sectors : 65536ull;

    switch (op) {
        case 0x00u: /* TEST UNIT READY */
        case 0x01u: /* REZERO UNIT */
        case 0x1Bu: /* START/STOP UNIT */
        case 0x1Eu: /* PREVENT/ALLOW MEDIUM REMOVAL */
        case 0x35u: /* SYNCHRONIZE CACHE */
            e->phase = ESP_PHASE_STAT;
            break;

        case 0x03u: { /* REQUEST SENSE */
            uint32_t alloc = e->cdb[4] ? e->cdb[4] : 18u;
            if (alloc > 64u) alloc = 64u;
            memset(e->data_buf, 0, alloc);
            e->data_buf[0]  = 0x70u; /* Current error */
            e->data_buf[2]  = e->sense_key;
            e->data_buf[7]  = 10u;
            e->data_buf[12] = e->sense_asc;
            e->sense_key = 0u;
            e->sense_asc = 0u;
            e->data_len  = alloc;
            e->phase     = ESP_PHASE_DIN;
            break;
        }

        case 0x12u: { /* INQUIRY */
            uint32_t alloc = e->cdb[4] ? e->cdb[4] : 36u;
            if (alloc > 96u) alloc = 96u;
            memset(e->data_buf, 0, alloc);
            e->data_buf[0] = (lun == 0u) ? 0x00u : 0x7Fu; /* Direct-access disk */
            e->data_buf[1] = 0x00u;
            e->data_buf[2] = 0x01u; /* SCSI-1 / CCS (SunOS 4.1.1 sd driver friendly!) */
            e->data_buf[3] = 0x01u; /* CCS response format */
            e->data_buf[4] = 31u;
            if (alloc >= 36u) {
                memcpy(&e->data_buf[8],  "QUANTUM ", 8);
                memcpy(&e->data_buf[16], "PD210S  JES68K  ", 16);
                memcpy(&e->data_buf[32], "0100", 4);
            }
            e->data_len = alloc;
            e->phase    = ESP_PHASE_DIN;
            break;
        }

        case 0x25u: { /* READ CAPACITY(10) */
            uint32_t last_lba = (sectors > 0u) ? (uint32_t)(sectors - 1ull) : 0u;
            be32_w(&e->data_buf[0], last_lba);
            be32_w(&e->data_buf[4], 512u);
            e->data_len = 8u;
            e->phase    = ESP_PHASE_DIN;
            break;
        }

        case 0x1Au: { /* MODE SENSE(6) */
            uint32_t alloc = e->cdb[4] ? e->cdb[4] : 32u;
            if (alloc > 128u) alloc = 128u;
            memset(e->data_buf, 0, alloc);
            uint8_t page = e->cdb[2] & 0x3Fu;
            e->data_buf[0] = (uint8_t)(alloc - 1u);
            e->data_buf[3] = 8u; /* 1 block descriptor */
            be32_w(&e->data_buf[4], (uint32_t)(sectors & 0x00FFFFFFu));
            be32_w(&e->data_buf[8], 512u);
            if (alloc >= 36u && (page == 0x03u || page == 0x3Fu)) {
                e->data_buf[12] = 0x03u; /* Format device page */
                e->data_buf[13] = 0x16u;
                be16_w(&e->data_buf[22], 32u);  /* 32 sectors/track */
                be16_w(&e->data_buf[24], 512u); /* 512 bytes/sector */
            } else if (alloc >= 36u && page == 0x04u) {
                uint32_t cyls = (uint32_t)(sectors / (16u * 32u));
                if (cyls < 1u) cyls = 1u;
                e->data_buf[12] = 0x04u; /* Rigid disk geometry */
                e->data_buf[13] = 0x16u;
                e->data_buf[14] = (uint8_t)((cyls >> 16) & 0xFFu);
                e->data_buf[15] = (uint8_t)((cyls >> 8) & 0xFFu);
                e->data_buf[16] = (uint8_t)(cyls & 0xFFu);
                e->data_buf[17] = 16u; /* 16 heads */
            }
            e->data_len = alloc;
            e->phase    = ESP_PHASE_DIN;
            break;
        }

        case 0x08u: { /* READ(6) */
            uint32_t lba = ((uint32_t)(e->cdb[1] & 0x1Fu) << 16) | ((uint32_t)e->cdb[2] << 8) | e->cdb[3];
            uint32_t cnt = e->cdb[4] ? e->cdb[4] : 256u;
            if (cnt > 128u) cnt = 128u;
            esp_disk_read_sectors(emu, lba, cnt, e->data_buf);
            e->data_len = cnt * 512u;
            e->phase    = ESP_PHASE_DIN;
            break;
        }

        case 0x28u: { /* READ(10) */
            uint32_t lba = be32_r(&e->cdb[2]);
            uint32_t cnt = be16_r(&e->cdb[7]);
            if (cnt > 128u) cnt = 128u;
            if (cnt == 0u) {
                e->phase = ESP_PHASE_STAT;
            } else {
                esp_disk_read_sectors(emu, lba, cnt, e->data_buf);
                e->data_len = cnt * 512u;
                e->phase    = ESP_PHASE_DIN;
            }
            break;
        }

        case 0x0Au: { /* WRITE(6) */
            uint32_t lba = ((uint32_t)(e->cdb[1] & 0x1Fu) << 16) | ((uint32_t)e->cdb[2] << 8) | e->cdb[3];
            uint32_t cnt = e->cdb[4] ? e->cdb[4] : 256u;
            if (cnt > 128u) cnt = 128u;
            e->write_lba     = lba;
            e->write_blocks  = cnt;
            e->data_len      = cnt * 512u;
            e->data_is_write = true;
            e->phase         = ESP_PHASE_DOUT;
            break;
        }

        case 0x2Au: { /* WRITE(10) */
            uint32_t lba = be32_r(&e->cdb[2]);
            uint32_t cnt = be16_r(&e->cdb[7]);
            if (cnt > 128u) cnt = 128u;
            if (cnt == 0u) {
                e->phase = ESP_PHASE_STAT;
            } else {
                e->write_lba     = lba;
                e->write_blocks  = cnt;
                e->data_len      = cnt * 512u;
                e->data_is_write = true;
                e->phase         = ESP_PHASE_DOUT;
            }
            break;
        }

        default:
            /* Benign unknown mode-select/verify -> GOOD */
            if (op == 0x15u || op == 0x2Fu) {
                e->phase = ESP_PHASE_STAT;
            } else {
                e->status_byte = 0x02u;
                e->sense_key   = 0x05u;
                e->sense_asc   = 0x20u;
                e->phase       = ESP_PHASE_STAT;
            }
            break;
    }
}

static void esp_handle_command(jes68k_emu_t *emu, uint8_t cmd_byte) {
    jes68k_sun3x_esp_t *e = &emu->sun3x.esp;
    bool is_dma = (cmd_byte & 0x80u) != 0u;
    uint8_t op  = cmd_byte & 0x7Fu;
    e->cmd = cmd_byte;

    uint32_t tc = (uint32_t)e->tcl | ((uint32_t)e->tcm << 8);
    if (is_dma && tc == 0u) tc = 65536u;

    switch (op) {
        case 0x00u: /* NOP */
            break;

        case 0x01u: /* FLUSH FIFO */
            e->fifo_cnt = 0u;
            break;

        case 0x02u: /* RESET CHIP */
            e->fifo_cnt = 0u;
            e->stat     = 0u;
            e->intr     = 0u;
            e->step     = 0u;
            e->tcl = e->tcm = 0u;
            e->target_id = -1;
            e->dma_csr &= ~DMA_CSR_INT_PEND;
            jes68k_emu_update_irqs(emu);
            break;

        case 0x03u: /* RESET SCSI BUS */
            e->fifo_cnt  = 0u;
            e->target_id = -1;
            e->phase     = 0u;
            if (!(e->cfg1 & 0x40u)) {
                esp_raise_irq(emu, ESP_INTR_RST, 0u, false);
            }
            break;

        case 0x41u: /* SELECT WITHOUT ATN */
        case 0x42u: /* SELECT WITH ATN */
        case 0x43u: { /* SELECT WITH ATN AND STOP */
            int tid = (int)(e->bus_id & 7u);
            /* Only Target 0 (sd0) is populated on the Sun-3/80 SCSI bus! */
            if (tid != 0) {
                e->fifo_cnt  = 0u;
                e->target_id = -1;
                esp_raise_irq(emu, ESP_INTR_DIS, 0u, false);
                break;
            }
            e->target_id = 0;

            if (op == 0x43u) {
                /* Select with ATN & Stop: consume identify byte, enter MSG_OUT */
                if (is_dma) {
                    (void)sun3x_dvma_read8(emu, e->dma_addr++);
                    if (tc > 0u) tc--;
                    e->tcl = (uint8_t)(tc & 0xFFu);
                    e->tcm = (uint8_t)((tc >> 8) & 0xFFu);
                } else {
                    (void)esp_fifo_pop(e);
                }
                e->phase = ESP_PHASE_MOUT;
                esp_raise_irq(emu, ESP_INTR_BS | ESP_INTR_FC, 1u, (tc == 0u));
                break;
            }

            /* Collect CDB bytes (extracting LUN from leading IDENTIFY byte for SELECT WITH ATN) */
            uint8_t msg_lun = 0u;
            e->cdb_len = 0u;
            if (is_dma) {
                uint32_t total = tc;
                if (total > 16u) total = 16u;
                uint32_t start = 0u;
                if (op == 0x42u && total > 0u) {
                    uint8_t idm = sun3x_dvma_read8(emu, e->dma_addr++);
                    if (idm & 0x80u) msg_lun = idm & 7u;
                    start = 1u;
                }
                for (uint32_t i = start; i < total; i++) {
                    e->cdb[e->cdb_len++] = sun3x_dvma_read8(emu, e->dma_addr++);
                }
                e->tcl = e->tcm = 0u;
            } else {
                if (op == 0x42u && e->fifo_cnt > 0u) {
                    uint8_t idm = esp_fifo_pop(e);
                    if (idm & 0x80u) msg_lun = idm & 7u;
                }
                while (e->fifo_cnt > 0u && e->cdb_len < 16u) {
                    e->cdb[e->cdb_len++] = esp_fifo_pop(e);
                }
            }
            if (e->cdb_len >= 2u && msg_lun != 0u) {
                e->cdb[1] = (uint8_t)((e->cdb[1] & 0x1Fu) | (msg_lun << 5));
            }
            esp_execute_scsi_cdb(emu);
            esp_raise_irq(emu, ESP_INTR_BS | ESP_INTR_FC, 4u, is_dma);
            break;
        }

        case 0x10u: { /* TRANSFER INFORMATION */
            if (e->phase == ESP_PHASE_DIN) {
                uint32_t rem = (e->data_pos < e->data_len) ? (e->data_len - e->data_pos) : 0u;
                if (is_dma) {
                    uint32_t n = (tc < rem) ? tc : rem;
                    for (uint32_t i = 0u; i < n; i++) {
                        sun3x_dvma_write8(emu, e->dma_addr++, e->data_buf[e->data_pos++]);
                    }
                    uint32_t left = (tc >= n) ? (tc - n) : 0u;
                    e->tcl = (uint8_t)(left & 0xFFu);
                    e->tcm = (uint8_t)((left >> 8) & 0xFFu);
                    if (e->data_pos >= e->data_len) e->phase = ESP_PHASE_STAT;
                    esp_raise_irq(emu, ESP_INTR_BS, 0u, (left == 0u));
                } else {
                    if (rem > 0u) esp_fifo_push(e, e->data_buf[e->data_pos++]);
                    if (e->data_pos >= e->data_len) e->phase = ESP_PHASE_STAT;
                    esp_raise_irq(emu, ESP_INTR_BS, 0u, false);
                }
            } else if (e->phase == ESP_PHASE_DOUT) {
                uint32_t rem = (e->data_pos < e->data_len) ? (e->data_len - e->data_pos) : 0u;
                if (is_dma) {
                    uint32_t n = (tc < rem) ? tc : rem;
                    for (uint32_t i = 0u; i < n; i++) {
                        e->data_buf[e->data_pos++] = sun3x_dvma_read8(emu, e->dma_addr++);
                    }
                    uint32_t left = (tc >= n) ? (tc - n) : 0u;
                    e->tcl = (uint8_t)(left & 0xFFu);
                    e->tcm = (uint8_t)((left >> 8) & 0xFFu);
                    if (e->data_pos >= e->data_len) {
                        if (e->data_is_write) {
                            esp_disk_write_sectors(emu, e->write_lba, e->write_blocks, e->data_buf);
                        }
                        e->phase = ESP_PHASE_STAT;
                    }
                    esp_raise_irq(emu, ESP_INTR_BS, 0u, (left == 0u));
                } else {
                    while (e->fifo_cnt > 0u && e->data_pos < e->data_len) {
                        e->data_buf[e->data_pos++] = esp_fifo_pop(e);
                    }
                    if (e->data_pos >= e->data_len) {
                        if (e->data_is_write) {
                            esp_disk_write_sectors(emu, e->write_lba, e->write_blocks, e->data_buf);
                        }
                        e->phase = ESP_PHASE_STAT;
                    }
                    esp_raise_irq(emu, ESP_INTR_BS, 0u, false);
                }
            } else if (e->phase == ESP_PHASE_CMD) {
                e->cdb_len = 0u;
                if (is_dma) {
                    uint32_t n = (tc > 16u) ? 16u : tc;
                    for (uint32_t i = 0u; i < n; i++) {
                        e->cdb[e->cdb_len++] = sun3x_dvma_read8(emu, e->dma_addr++);
                    }
                    e->tcl = e->tcm = 0u;
                } else {
                    while (e->fifo_cnt > 0u && e->cdb_len < 16u) {
                        e->cdb[e->cdb_len++] = esp_fifo_pop(e);
                    }
                }
                esp_execute_scsi_cdb(emu);
                esp_raise_irq(emu, ESP_INTR_BS, 0u, is_dma);
            } else if (e->phase == ESP_PHASE_MOUT) {
                e->fifo_cnt = 0u;
                e->phase = ESP_PHASE_CMD;
                esp_raise_irq(emu, ESP_INTR_BS, 0u, is_dma);
            } else if (e->phase == ESP_PHASE_STAT) {
                esp_fifo_push(e, e->status_byte);
                e->phase = ESP_PHASE_MIN;
                esp_raise_irq(emu, ESP_INTR_BS, 0u, false);
            } else if (e->phase == ESP_PHASE_MIN) {
                esp_fifo_push(e, e->msg_in_byte);
                esp_raise_irq(emu, ESP_INTR_FC, 0u, false);
            }
            break;
        }

        case 0x11u: /* INITIATOR COMMAND COMPLETE SEQUENCE */
            e->fifo_cnt = 0u;
            esp_fifo_push(e, e->status_byte);
            esp_fifo_push(e, e->msg_in_byte);
            e->phase = ESP_PHASE_MIN;
            esp_raise_irq(emu, ESP_INTR_FC, 0u, false);
            break;

        case 0x12u: /* MESSAGE ACCEPTED */
            e->target_id = -1;
            e->phase     = 0u;
            esp_raise_irq(emu, ESP_INTR_DIS, 0u, false);
            break;

        case 0x18u: /* TRANSFER PAD */
            e->tcl = e->tcm = 0u;
            e->phase = ESP_PHASE_STAT;
            esp_raise_irq(emu, ESP_INTR_BS, 0u, true);
            break;

        case 0x1Au: /* SET ATN */
        case 0x1Bu: /* RESET ATN */
        case 0x44u: /* ENABLE SELECTION / RESELECTION */
        case 0x45u: /* DISABLE SELECTION / RESELECTION */
            break;

        default:
            break;
    }
}

static uint8_t sun3x_esp_read(jes68k_emu_t *emu, uint32_t reg) {
    jes68k_sun3x_esp_t *e = &emu->sun3x.esp;
    switch (reg) {
        case 0: return e->tcl;
        case 1: return e->tcm;
        case 2: return esp_fifo_pop(e);
        case 3: return e->cmd;
        case 4: return e->stat;
        case 5: {
            /* Reading INTR clears STAT.INT, INTR, STEP, and DMA_CSR_INT_PEND! */
            uint8_t iv = e->intr;
            e->intr = 0u;
            e->step = 0u;
            e->stat &= (uint8_t)~ESP_STAT_INT;
            e->dma_csr &= ~DMA_CSR_INT_PEND;
            jes68k_emu_update_irqs(emu);
            return iv;
        }
        case 6: return e->step;
        case 7: return (uint8_t)(e->fifo_cnt & 0x1Fu);
        case 8: return e->cfg1;
        case 11: return 0x00u; /* ESP100 has no CFG2 */
        default: return 0u;
    }
}

static void sun3x_esp_write(jes68k_emu_t *emu, uint32_t reg, uint8_t val) {
    jes68k_sun3x_esp_t *e = &emu->sun3x.esp;
    switch (reg) {
        case 0: e->tcl = val; e->tc_load = (uint16_t)((e->tc_load & 0xFF00u) | val); break;
        case 1: e->tcm = val; e->tc_load = (uint16_t)((e->tc_load & 0x00FFu) | ((uint16_t)val << 8)); break;
        case 2: esp_fifo_push(e, val); break;
        case 3: esp_handle_command(emu, val); break;
        case 4: e->bus_id = val; break;
        case 5: e->timeout = val; break;
        case 6: e->synctp = val; break;
        case 7: e->syncoff = val; break;
        case 8: e->cfg1 = val; break;
        case 9: e->clk_conv = val; break;
        default: break;
    }
}

static uint32_t sun3x_dma_read32(jes68k_emu_t *emu, uint32_t off) {
    jes68k_sun3x_esp_t *e = &emu->sun3x.esp;
    switch (off & 0x0Cu) {
        case 0x00u: return e->dma_csr & 0x0FFFFFFFu; /* DMAREV_0 = 0x00000000 */
        case 0x04u: return e->dma_addr;
        case 0x08u: return e->dma_bcnt;
        case 0x0Cu: return e->dma_test;
        default:    return 0u;
    }
}

static void sun3x_dma_write32(jes68k_emu_t *emu, uint32_t off, uint32_t val) {
    jes68k_sun3x_esp_t *e = &emu->sun3x.esp;
    switch (off & 0x0Cu) {
        case 0x00u: {
            if (val & DMA_CSR_RESET) {
                e->dma_csr = 0u;
                e->fifo_cnt = 0u;
            } else {
                uint32_t pend = e->dma_csr & DMA_CSR_INT_PEND;
                e->dma_csr = (val & ~(DMA_CSR_FLUSH | DMA_CSR_DRAIN | DMA_CSR_ERR_PEND | DMA_CSR_INT_PEND)) | pend;
            }
            jes68k_emu_update_irqs(emu);
            break;
        }
        case 0x04u: e->dma_addr = val; break;
        case 0x08u: e->dma_bcnt = val & 0x00FFFFFFu; break;
        case 0x0Cu: e->dma_test = val; break;
        default: break;
    }
}

/* ============================================================================
 * 6. AMD Am7990 LANCE Ethernet (le0 @ 0x65002000, IPL 3) -> jes68k_net.c
 * ============================================================================ */
#define LE_CSR0_ERR   0x8000u
#define LE_CSR0_RINT  0x0400u
#define LE_CSR0_TINT  0x0200u
#define LE_CSR0_IDON  0x0100u
#define LE_CSR0_INTR  0x0080u
#define LE_CSR0_INEA  0x0040u
#define LE_CSR0_RXON  0x0020u
#define LE_CSR0_TXON  0x0010u
#define LE_CSR0_TDMD  0x0008u
#define LE_CSR0_STOP  0x0004u
#define LE_CSR0_STRT  0x0002u
#define LE_CSR0_INIT  0x0001u

static void sun3x_lance_update_intr(jes68k_emu_t *emu) {
    jes68k_sun3x_lance_t *le = &emu->sun3x.lance;
    if (le->csr[0] & (LE_CSR0_RINT | LE_CSR0_TINT | LE_CSR0_IDON | LE_CSR0_ERR)) {
        le->csr[0] |= LE_CSR0_INTR;
    } else {
        le->csr[0] &= (uint16_t)~LE_CSR0_INTR;
    }
    jes68k_emu_update_irqs(emu);
}

static void sun3x_lance_do_init(jes68k_emu_t *emu) {
    jes68k_sun3x_lance_t *le = &emu->sun3x.lance;
    uint32_t iadr = (((uint32_t)(le->csr[2] & 0xFFu)) << 16) | le->csr[1];

    /* Read Am7990 24-byte Initialization Block (Big-Endian BSWP=1 word layout!) */
    le->mode = sun3x_dvma_read16(emu, iadr + 0u);
    /* PADR is stored in 16-bit LE-swapped pairs inside BE words when BSWP=1! */
    uint16_t p0 = sun3x_dvma_read16(emu, iadr + 2u);
    uint16_t p1 = sun3x_dvma_read16(emu, iadr + 4u);
    uint16_t p2 = sun3x_dvma_read16(emu, iadr + 6u);
    le->padr[0] = (uint8_t)(p0 & 0xFFu); le->padr[1] = (uint8_t)(p0 >> 8);
    le->padr[2] = (uint8_t)(p1 & 0xFFu); le->padr[3] = (uint8_t)(p1 >> 8);
    le->padr[4] = (uint8_t)(p2 & 0xFFu); le->padr[5] = (uint8_t)(p2 >> 8);

    uint16_t rlo = sun3x_dvma_read16(emu, iadr + 16u);
    uint16_t rhi = sun3x_dvma_read16(emu, iadr + 18u);
    le->rx_ring_dvma = (((uint32_t)(rhi & 0xFFu)) << 16) | rlo;
    le->rx_ring_len  = (uint16_t)(1u << ((rhi >> 13) & 7u));
    le->rx_idx       = 0u;

    uint16_t tlo = sun3x_dvma_read16(emu, iadr + 20u);
    uint16_t thi = sun3x_dvma_read16(emu, iadr + 22u);
    le->tx_ring_dvma = (((uint32_t)(thi & 0xFFu)) << 16) | tlo;
    le->tx_ring_len  = (uint16_t)(1u << ((thi >> 13) & 7u));
    le->tx_idx       = 0u;

    le->initialized = true;
    le->csr[0] &= (uint16_t)~LE_CSR0_STOP;
    le->csr[0] |= LE_CSR0_IDON;
    sun3x_lance_update_intr(emu);
}

static void sun3x_lance_poll_tx(jes68k_emu_t *emu) {
    jes68k_sun3x_lance_t *le = &emu->sun3x.lance;
    if (!le->initialized || !(le->csr[0] & LE_CSR0_TXON) || le->tx_ring_len == 0u) return;

    uint8_t frame[2048];
    uint32_t flen = 0u;
    bool sent_any = false;

    for (uint16_t iter = 0u; iter < le->tx_ring_len; iter++) {
        uint32_t daddr = le->tx_ring_dvma + (uint32_t)le->tx_idx * 8u;
        uint16_t tmd0  = sun3x_dvma_read16(emu, daddr + 0u);
        uint16_t tmd1  = sun3x_dvma_read16(emu, daddr + 2u);
        uint16_t tmd2  = sun3x_dvma_read16(emu, daddr + 4u);

        if (!(tmd1 & 0x8000u)) break; /* OWN=0 -> CPU owns descriptor */

        uint32_t baddr = (((uint32_t)(tmd1 & 0xFFu)) << 16) | tmd0;
        uint16_t bcnt  = (uint16_t)((-(int16_t)tmd2) & 0x0FFFu);
        if (tmd1 & 0x0200u) flen = 0u; /* STP = Start of Packet */

        for (uint16_t i = 0u; i < bcnt && flen < sizeof(frame); i++) {
            frame[flen++] = sun3x_dvma_read8(emu, baddr + i);
        }

        /* Release descriptor back to guest (clear OWN=0x8000) */
        sun3x_dvma_write16(emu, daddr + 2u, (uint16_t)(tmd1 & ~0x8000u));
        sun3x_dvma_write16(emu, daddr + 6u, 0x0000u);
        le->tx_idx = (uint16_t)((le->tx_idx + 1u) % le->tx_ring_len);
        sent_any = true;

        if ((tmd1 & 0x0100u) && flen >= 14u) { /* ENP = End of Packet */
            le->tx_packets++;
            emu->net[0].tx_packets++;
            jes68k_net_handle_guest_tx(emu, 0, frame, (uint16_t)flen);
            flen = 0u;
        }
    }

    if (sent_any) {
        le->csr[0] |= LE_CSR0_TINT;
        sun3x_lance_update_intr(emu);
    }
    sun3x_lance_try_rx(emu);
}

static void sun3x_lance_try_rx(jes68k_emu_t *emu) {
    jes68k_sun3x_lance_t *le = &emu->sun3x.lance;
    if (!le->initialized || !(le->csr[0] & LE_CSR0_RXON) || le->rx_ring_len == 0u) return;

    bool got_any = false;
    while (le->rx_q_cnt > 0u) {
        uint32_t daddr = le->rx_ring_dvma + (uint32_t)le->rx_idx * 8u;
        uint16_t rmd0  = sun3x_dvma_read16(emu, daddr + 0u);
        uint16_t rmd1  = sun3x_dvma_read16(emu, daddr + 2u);
        uint16_t rmd2  = sun3x_dvma_read16(emu, daddr + 4u);
        if (!(rmd1 & 0x8000u)) break; /* OWN=0 -> ring full */

        uint32_t baddr = (((uint32_t)(rmd1 & 0xFFu)) << 16) | rmd0;
        uint16_t bsize = (uint16_t)((-(int16_t)rmd2) & 0x0FFFu);
        uint16_t flen  = le->rx_q_len[le->rx_q_head];
        const uint8_t *src = le->rx_q[le->rx_q_head];

        /* Minimum Ethernet frame 60 bytes + 4-byte FCS = 64 bytes for LANCE MCNT */
        uint16_t pad_len = (flen < 60u) ? 60u : flen;
        uint16_t mcnt    = (uint16_t)(pad_len + 4u);
        if (mcnt > bsize) mcnt = bsize;

        for (uint16_t i = 0u; i < mcnt; i++) {
            sun3x_dvma_write8(emu, baddr + i, (i < flen) ? src[i] : 0u);
        }
        /* Clear OWN (0x8000), set STP|ENP (0x0300), write MCNT to RMD3 */
        sun3x_dvma_write16(emu, daddr + 2u, (uint16_t)((rmd1 & 0x00FFu) | 0x0300u));
        sun3x_dvma_write16(emu, daddr + 6u, mcnt & 0x0FFFu);

        le->rx_idx    = (uint16_t)((le->rx_idx + 1u) % le->rx_ring_len);
        le->rx_q_head = (uint8_t)((le->rx_q_head + 1u) % JES68K_SUN3X_LANCE_RX_MAX);
        le->rx_q_cnt--;
        le->rx_packets++;
        emu->net[0].rx_packets++;
        got_any = true;
    }
    if (got_any) {
        le->csr[0] |= LE_CSR0_RINT;
        sun3x_lance_update_intr(emu);
    }
}

void jes68k_sun3x_lance_rx(jes68k_emu_t *emu, const uint8_t *frame, uint16_t len) {
    if (!emu || !frame || len < 14u || len > 1596u) return;
    jes68k_sun3x_lance_t *le = &emu->sun3x.lance;
    if (le->rx_q_cnt < JES68K_SUN3X_LANCE_RX_MAX) {
        memcpy(le->rx_q[le->rx_q_tail], frame, len);
        le->rx_q_len[le->rx_q_tail] = len;
        le->rx_q_tail = (uint8_t)((le->rx_q_tail + 1u) % JES68K_SUN3X_LANCE_RX_MAX);
        le->rx_q_cnt++;
    }
    sun3x_lance_try_rx(emu);
}

static uint16_t sun3x_lance_read16(jes68k_emu_t *emu, uint32_t off) {
    jes68k_sun3x_lance_t *le = &emu->sun3x.lance;
    if ((off & 2u) != 0u) return le->rap;
    return le->csr[le->rap & 3u];
}

static void sun3x_lance_write16(jes68k_emu_t *emu, uint32_t off, uint16_t val) {
    jes68k_sun3x_lance_t *le = &emu->sun3x.lance;
    if ((off & 2u) != 0u) {
        le->rap = val & 3u;
        return;
    }
    uint16_t r = le->rap & 3u;
    if (r == 0u) {
        if (val & LE_CSR0_STOP) {
            le->csr[0] = LE_CSR0_STOP;
            sun3x_lance_update_intr(emu);
            return;
        }
        /* W1C interrupt status bits */
        le->csr[0] &= (uint16_t)~(val & (LE_CSR0_RINT | LE_CSR0_TINT | LE_CSR0_IDON | 0x7800u));
        if (val & LE_CSR0_INEA) le->csr[0] |= LE_CSR0_INEA;
        else                    le->csr[0] &= (uint16_t)~LE_CSR0_INEA;

        if (val & LE_CSR0_INIT) {
            sun3x_lance_do_init(emu);
        }
        if (val & LE_CSR0_STRT) {
            le->csr[0] &= (uint16_t)~LE_CSR0_STOP;
            le->csr[0] |= (LE_CSR0_RXON | LE_CSR0_TXON);
            sun3x_lance_try_rx(emu);
        }
        if (val & LE_CSR0_TDMD) {
            sun3x_lance_poll_tx(emu);
        }
        sun3x_lance_update_intr(emu);
    } else if (le->csr[0] & LE_CSR0_STOP) {
        le->csr[r] = val;
    }
}

/* ============================================================================
 * 7. Clean-Room Sun-3/80 OpenMON 3.0.3 Boot PROM + Hypercall Service Handler
 * ============================================================================ */
static void sun3x_tty_tx_byte(jes68k_emu_t *emu, uint8_t ch) {
    jes68k_vt100_putc(&emu->vt, ch);
    if (emu->tty_tx_cnt < sizeof(emu->tty_tx_log)) {
        emu->tty_tx_log[emu->tty_tx_tail] = ch;
        emu->tty_tx_tail = (emu->tty_tx_tail + 1u) % sizeof(emu->tty_tx_log);
        emu->tty_tx_cnt++;
    }
}

static uint8_t sun3x_va_read8(jes68k_emu_t *emu, uint32_t va) {
    uint32_t pa = m68k_pmmu_peek_pa(va);
    if (pa < JES68K_SUN3X_RAM_SIZE) return emu->ram[pa];
    if (pa >= SUN3X_PROM_PHYS_BASE && pa < SUN3X_PROM_PHYS_BASE + JES68K_SUN3X_PROM_SIZE) {
        return emu->sun3x.prom[pa - SUN3X_PROM_PHYS_BASE];
    }
    return 0u;
}

static uint32_t sun3x_va_read32(jes68k_emu_t *emu, uint32_t va) {
    return ((uint32_t)sun3x_va_read8(emu, va) << 24) |
           ((uint32_t)sun3x_va_read8(emu, va + 1u) << 16) |
           ((uint32_t)sun3x_va_read8(emu, va + 2u) << 8) |
           (uint32_t)sun3x_va_read8(emu, va + 3u);
}

static void sun3x_prom_printf(jes68k_emu_t *emu, uint32_t sp_va) {
    /* Stack at trap entry: [sp+0]=ret_addr, [sp+4]=fmt_va, [sp+8]=arg0, ... */
    uint32_t fmt_va = sun3x_va_read32(emu, sp_va + 4u);
    uint32_t arg_va = sp_va + 8u;
    for (int guard = 0; guard < 512; guard++) {
        uint8_t c = sun3x_va_read8(emu, fmt_va++);
        if (c == 0u) break;
        if (c != '%') {
            if (c == '\n') sun3x_tty_tx_byte(emu, '\r');
            sun3x_tty_tx_byte(emu, c);
            continue;
        }
        uint8_t spec = sun3x_va_read8(emu, fmt_va++);
        while ((spec >= '0' && spec <= '9') || spec == '-' || spec == 'l') {
            spec = sun3x_va_read8(emu, fmt_va++);
        }
        if (spec == 0u) break;
        if (spec == '%') {
            sun3x_tty_tx_byte(emu, '%');
        } else if (spec == 'c') {
            uint32_t v = sun3x_va_read32(emu, arg_va); arg_va += 4u;
            sun3x_tty_tx_byte(emu, (uint8_t)(v & 0xFFu));
        } else if (spec == 's') {
            uint32_t sva = sun3x_va_read32(emu, arg_va); arg_va += 4u;
            for (int k = 0; k < 256 && sva; k++) {
                uint8_t sc = sun3x_va_read8(emu, sva++);
                if (!sc) break;
                if (sc == '\n') sun3x_tty_tx_byte(emu, '\r');
                sun3x_tty_tx_byte(emu, sc);
            }
        } else if (spec == 'x' || spec == 'X' || spec == 'd' || spec == 'u') {
            uint32_t v = sun3x_va_read32(emu, arg_va); arg_va += 4u;
            char tmp[32];
            if (spec == 'd')      snprintf(tmp, sizeof(tmp), "%d", (int32_t)v);
            else if (spec == 'u') snprintf(tmp, sizeof(tmp), "%u", v);
            else if (spec == 'X') snprintf(tmp, sizeof(tmp), "%X", v);
            else                  snprintf(tmp, sizeof(tmp), "%x", v);
            for (const char *p = tmp; *p; p++) sun3x_tty_tx_byte(emu, (uint8_t)*p);
        }
    }
}

static uint32_t sun3x_prom_trap_read32(jes68k_emu_t *emu, uint32_t off) {
    jes68k_sun3x_scc_ch_t *ttya = &emu->sun3x.scc[1].ch[0];
    switch (off & 0xFCu) {
        case 0x04u: /* mayGet -> char or -1 */
            if (ttya->rx_cnt > 0u) return (uint32_t)sun3x_scc_pop_rx(ttya);
            return 0xFFFFFFFFu;
        default:
            return 0u;
    }
}

static void sun3x_prom_trap_write32(jes68k_emu_t *emu, uint32_t off, uint32_t val) {
    switch (off & 0xFCu) {
        case 0x00u: { /* putChar(int ch) */
            sun3x_tty_tx_byte(emu, (uint8_t)(val & 0xFFu));
            break;
        }
        case 0x08u: /* printf(sp) */
            sun3x_prom_printf(emu, val);
            break;
        case 0x0Cu: /* fbWriteStr(sp): [sp+4]=buf, [sp+8]=len */
        {
            uint32_t bva = sun3x_va_read32(emu, val + 4u);
            uint32_t len = sun3x_va_read32(emu, val + 8u);
            if (len > 512u) len = 512u;
            for (uint32_t i = 0u; i < len; i++) {
                uint8_t c = sun3x_va_read8(emu, bva + i);
                if (c == '\n') sun3x_tty_tx_byte(emu, '\r');
                sun3x_tty_tx_byte(emu, c);
            }
            break;
        }
        case 0x10u: /* exitToMon / reBoot */
            jes68k_vt100_puts(&emu->vt, "\r\n\x1B[1;33mSun-3/80 OpenMON>\x1B[0m Halted.\r\n");
            emu->sys_halted = true;
            break;
        default:
            break;
    }
}

static void emit16(uint8_t *buf, uint32_t *pos, uint16_t w) {
    be16_w(buf + *pos, w);
    *pos += 2u;
}

static void emit32(uint8_t *buf, uint32_t *pos, uint32_t w) {
    be32_w(buf + *pos, w);
    *pos += 4u;
}

/* Build the 100% clean-room Sun-3/80 OpenMON Rev 3.0.3 PROM & initial 68030 PMMU tables */
static void sun3x_build_openmon_prom(jes68k_emu_t *emu, const char *bootargs) {
    jes68k_sun3x_t *s = &emu->sun3x;
    uint8_t *prom = s->prom;
    uint8_t *ram  = emu->ram;

    memset(prom, 0, JES68K_SUN3X_PROM_SIZE);
    memset(ram + SUN3X_MON_RAM_PA, 0, 256u * 1024u);

    /* ------------------------------------------------------------------------
     * A. Build Sun-3x 3-Level 68030 PMMU Tables (TC = 0x80D07660: PS=13/8KB, TIA=7, TIB=6, TIC=6)
     * ------------------------------------------------------------------------ */
    /* 1. L1PT @ SUN3X_L1PT_PA: 128 x 8-byte Long Descriptors (default invalid 0x7FFFFC00) */
    for (uint32_t i = 0u; i < 128u; i++) {
        be32_w(ram + SUN3X_L1PT_PA + i * 8u + 0u, 0x7FFFFC00u);
        be32_w(ram + SUN3X_L1PT_PA + i * 8u + 4u, 0x00000000u);
    }
    /* L1[0]   (0x00000000..0x01FFFFFF): valid Short L2 table @ SUN3X_L2PT_LO_PA */
    be32_w(ram + SUN3X_L1PT_PA + 0u * 8u + 0u, 0x7FFFFC02u);
    be32_w(ram + SUN3X_L1PT_PA + 0u * 8u + 4u, SUN3X_L2PT_LO_PA);
    /* L1[49]  (0x62000000..0x63FFFFFF): early-term 1:1 page so PROM @ 0x63000200 stays mapped across PMOVE TC! */
    be32_w(ram + SUN3X_L1PT_PA + 49u * 8u + 0u, 0x7FFFFC01u);
    be32_w(ram + SUN3X_L1PT_PA + 49u * 8u + 4u, 0x62000000u);
    /* L1[124] (0xF8000000..0xF9FFFFFF): valid Short L2 table @ SUN3X_L2PT_K0_PA */
    be32_w(ram + SUN3X_L1PT_PA + 124u * 8u + 0u, 0x7FFFFD02u); /* S=1, DT=2 */
    be32_w(ram + SUN3X_L1PT_PA + 124u * 8u + 4u, SUN3X_L2PT_K0_PA);
    /* L1[127] (0xFE000000..0xFFFFFFFF): valid Short L2 table @ SUN3X_L2PT_MON_PA */
    be32_w(ram + SUN3X_L1PT_PA + 127u * 8u + 0u, 0x7FFFFD02u); /* S=1, DT=2 */
    be32_w(ram + SUN3X_L1PT_PA + 127u * 8u + 4u, SUN3X_L2PT_MON_PA);

    /* 2. Low 4 MB L3PT (512 x 8 KB pages = 4 MB, 1:1 physical RAM) */
    for (uint32_t i = 0u; i < 512u; i++) {
        be32_w(ram + SUN3X_LO_L3PT_PA + i * 4u, (i << 13) | 0x00000001u); /* DT=1 page */
    }
    for (uint32_t seg = 0u; seg < 8u; seg++) { /* 8 x 512 KB = 4 MB */
        uint32_t l3_pa = SUN3X_LO_L3PT_PA + seg * 256u;
        be32_w(ram + SUN3X_L2PT_LO_PA + seg * 4u, l3_pa | 0x00000002u);
        be32_w(ram + SUN3X_L2PT_K0_PA + seg * 4u, l3_pa | 0x00000002u);
    }

    /* 3. Monitor 2 MB L3PT (0xFEE00000..0xFEFFFFFF = 256 x 8 KB pages @ SUN3X_MON_L3PT_PA)
     *    Note: mon_l3pt[0] MUST remain 0 (invalid) so SunOS knows kadb is NOT loaded! */
    /* Map 0xFEF40000..0xFEF7FFFF (pages 160..191? Wait: (0xFEF40000 - 0xFEE00000) >> 13 = 0x140000 >> 13 = 160!) */
    for (uint32_t p = 0u; p < 32u; p++) { /* 32 x 8 KB = 256 KB PROM RAM */
        uint32_t idx = ((SUN3X_MON_RAM_VA - 0xFEE00000u) >> 13) + p; /* 160..191 */
        be32_w(ram + SUN3X_MON_L3PT_PA + idx * 4u, (SUN3X_MON_RAM_PA + (p << 13)) | 0x00000001u);
    }
    /* Map 0xFEFE0000..0xFEFFFFFF (pages 240..255 = 128 KB Boot PROM @ PA 0x63000000) */
    for (uint32_t p = 0u; p < 16u; p++) {
        uint32_t idx = ((SUN3X_PROM_VIRT_BASE - 0xFEE00000u) >> 13) + p; /* 240..255 */
        be32_w(ram + SUN3X_MON_L3PT_PA + idx * 4u, (SUN3X_PROM_PHYS_BASE + (p << 13)) | 0x00000041u);
    }
    /* Wire L2[28..31] of 0xFE000000 (= 0xFEE00000..0xFEFFFFFF, 4 x 512 KB) -> SUN3X_MON_L3PT_PA */
    for (uint32_t seg = 0u; seg < 4u; seg++) {
        be32_w(ram + SUN3X_L2PT_MON_PA + (28u + seg) * 4u, (SUN3X_MON_L3PT_PA + seg * 256u) | 0x00000002u);
    }

    /* 4. Early OBIO L3PT for 0xFED80000..0xFEDFFFFF (L2[27] of 0xFE000000):
     *    Maps 0xFEDF8000 -> PA 0x61000000 (Enable/BusErr/IntReg) & 0xFEDFA000 -> PA 0x64000000 (MK48T02) */
    be32_w(ram + SUN3X_OBIO_L3PT_PA + ((0xFEDF2000u - 0xFED80000u) >> 13) * 4u, 0x60000041u);
    be32_w(ram + SUN3X_OBIO_L3PT_PA + ((0xFEDF8000u - 0xFED80000u) >> 13) * 4u, 0x61000041u);
    be32_w(ram + SUN3X_OBIO_L3PT_PA + ((0xFEDFA000u - 0xFED80000u) >> 13) * 4u, 0x64000041u);
    be32_w(ram + SUN3X_L2PT_MON_PA + 27u * 4u, SUN3X_OBIO_L3PT_PA | 0x00000002u);

    /* 5. Shadow DVMA L3PT (0xFFF00000..0xFFFFFFFF = 128 x 8 KB pages = L2[62..63] of 0xFE000000) */
    be32_w(ram + SUN3X_L2PT_MON_PA + 62u * 4u, (SUN3X_SHADOW_L3PT_PA +   0u) | 0x00000002u);
    be32_w(ram + SUN3X_L2PT_MON_PA + 63u * 4u, (SUN3X_SHADOW_L3PT_PA + 256u) | 0x00000002u);

    /* ------------------------------------------------------------------------
     * B. Populate PROM Global Variables @ SUN3X_GLOB_PA / SUN3X_GLOB_VA
     * ------------------------------------------------------------------------ */
    uint8_t *g = ram + SUN3X_GLOB_PA;
    /* +0x00: memorySize (32 MB) */
    be32_w(g + 0x00u, JES68K_SUN3X_RAM_SIZE);
    /* +0x04: memoryAvail (31.75 MB — reserves top 256 KB for PROM) */
    be32_w(g + 0x04u, SUN3X_MON_RAM_PA);
    /* +0x08: echo(1), inSource(1=ttya), outSink(1=ttya), leds(0) */
    g[0x08u] = 1u; /* echo */
    g[0x09u] = 1u; /* inSource: 1 = INUARTA (ttya) */
    g[0x0Au] = 1u; /* outSink:  1 = OUTUARTA (ttya) */
    g[0x0Bu] = 0u; /* leds */
    /* +0x0C: fbAddr, +0x10: fbThere, +0x14: fbType (2 = FBTYPE_SUN2BW) */
    be32_w(g + 0x0Cu, 0x50400000u);
    be32_w(g + 0x10u, 1u);
    be32_w(g + 0x14u, 2u);
    /* +0x18: memorybitmap (NULL), +0x1C: vector_cmd (NULL) */
    be32_w(g + 0x18u, 0u);
    be32_w(g + 0x1Cu, 0u);
    /* +0x20: lomemptaddr, +0x24: monptaddr, +0x28: dvmaptaddr, +0x2C: monptphysaddr, +0x30: shadowpteaddr */
    be32_w(g + 0x20u, SUN3X_LO_L3PT_VA);
    be32_w(g + 0x24u, SUN3X_MON_L3PT_VA);
    be32_w(g + 0x28u, SUN3X_SHADOW_L3PT_VA);
    be32_w(g + 0x2Cu, SUN3X_MON_L3PT_PA);
    be32_w(g + 0x30u, SUN3X_SHADOW_L3PT_VA);
    /* +0x34: struct physmemory { addr=0, size=32MB, next=NULL } */
    be32_w(g + 0x34u, 0x00000000u);
    be32_w(g + 0x38u, JES68K_SUN3X_RAM_SIZE);
    be32_w(g + 0x3Cu, 0x00000000u);
    /* +0x40: bootParam pointer (-> +0x100) */
    be32_w(g + 0x40u, SUN3X_GLOB_VA + 0x100u);
    /* +0x44: lineSize/screen_x/screen_y/keyBid/translation */
    be32_w(g + 0x44u, 0u);
    be32_w(g + 0x48u, 0u);
    be32_w(g + 0x4Cu, 0u);
    /* +0x50: nmiClock (incremented in ms) */
    be32_w(g + 0x50u, 0u);
    /* +0x60: monId string */
    memcpy(g + 0x60u, "JES-68K Sun-3/80 OpenMON 3.0.3", 31);

    /* +0x100: struct bootparam (exact SunOS 4.1.1 / mon.h layout) */
    uint8_t *bp = g + 0x100u;
    const char *args = (bootargs && bootargs[0]) ? bootargs : "sd(0,0,0)vmunix";
    /* Copy tokenized args into bp->strings (+0x20..+0x83) */
    uint32_t str_pos = 0u;
    int argc = 0;
    const char *p = args;
    while (*p && argc < 7 && str_pos < 90u) {
        while (*p == ' ') p++;
        if (!*p) break;
        be32_w(bp + (uint32_t)argc * 4u, SUN3X_GLOB_VA + 0x120u + str_pos);
        while (*p && *p != ' ' && str_pos < 96u) {
            bp[0x20u + str_pos++] = (uint8_t)*p++;
        }
        bp[0x20u + str_pos++] = 0u;
        argc++;
    }
    /* bp->devName (+0x84, 2 bytes): "sd", plus parse optional sd(c,u,p) from bootargs! */
    uint32_t bp_ctlr = 0u, bp_unit = 0u, bp_part = 0u;
    if (args[0] == 's' && args[1] == 'd' && args[2] == '(') {
        unsigned c = 0u, u = 0u, pt = 0u;
        if (sscanf(args + 3, "%u,%u,%u)", &c, &u, &pt) == 3) {
            bp_ctlr = c;
            bp_unit = u;
            bp_part = pt;
        }
    }
    bp[0x84u] = 's';
    bp[0x85u] = 'd';
    /* Note: in packed Sun-3/80 bootparam (mon.h), 16-bit alignment puts ctlrNum at +0x86! */
    be32_w(bp + 0x86u, bp_ctlr); /* ctlrNum */
    be32_w(bp + 0x8Au, bp_unit); /* unitNum (SCSI target 0 = sd0!) */
    be32_w(bp + 0x8Eu, bp_part); /* partNum (0=sd0a, 1=sd0b, ...) */
    /* fileName (+0x92): "vmunix" */
    bp[0x20u + str_pos] = 0u;
    uint32_t fn_va = SUN3X_GLOB_VA + 0x120u + str_pos;
    memcpy(bp + 0x20u + str_pos, "vmunix", 7);
    be32_w(bp + 0x92u, fn_va);
    be32_w(bp + 0x96u, 0u); /* bootDevice */

    /* ------------------------------------------------------------------------
     * C. Emit Clean-Room 68030 PROM Callbacks @ PROM +0x200..+0x400
     * ------------------------------------------------------------------------ */
    uint32_t pos = 0x200u;

    /* 1. Cold Entry Stub (+0x200): sets VBR=0xFEF41000, CRP, TC=0x80D07660, jumps to kernel_entry */
    uint32_t entry_va = SUN3X_PROM_VIRT_BASE + pos;
    /* move #$2700, SR */
    emit16(prom, &pos, 0x46FCu); emit16(prom, &pos, 0x2700u);
    /* lea (SUN3X_MON_RAM_VA + 0x1000), A0 ; movec A0, VBR (0x4E7B 0x8801) */
    emit16(prom, &pos, 0x41F9u); emit32(prom, &pos, SUN3X_MON_RAM_VA + 0x1000u);
    emit16(prom, &pos, 0x4E7Bu); emit16(prom, &pos, 0x8801u);
    /* lea (SUN3X_PROM_PHYS_BASE + 0x380), A0  -> CRP descriptor */
    emit16(prom, &pos, 0x41F9u); emit32(prom, &pos, SUN3X_PROM_PHYS_BASE + 0x380u);
    /* pmove (A0), CRP  (0xF010 0x4C00) */
    emit16(prom, &pos, 0xF010u); emit16(prom, &pos, 0x4C00u);
    /* lea (SUN3X_PROM_PHYS_BASE + 0x388), A0  -> TC descriptor (0x80D07660) */
    emit16(prom, &pos, 0x41F9u); emit32(prom, &pos, SUN3X_PROM_PHYS_BASE + 0x388u);
    /* pmove (A0), TC   (0xF010 0x4000) */
    emit16(prom, &pos, 0xF010u); emit16(prom, &pos, 0x4000u);
    /* jmp (kernel_phys_entry).l (patched at +0x224 by jes68k_sun3x_boot_kernel) */
    emit16(prom, &pos, 0x4EF9u); emit32(prom, &pos, 0x00004000u);

    /* 2. putChar(int ch) @ +0x240: move.l 4(sp), $FEFFFF00.l; moveq #0, d0; rts */
    pos = 0x240u;
    uint32_t putchar_va = SUN3X_PROM_VIRT_BASE + pos;
    emit16(prom, &pos, 0x23EFu); emit16(prom, &pos, 0x0004u); emit32(prom, &pos, SUN3X_PROM_TRAP_VA + 0x00u);
    emit16(prom, &pos, 0x7000u);
    emit16(prom, &pos, 0x4E75u);

    /* 3. mayGet() @ +0x250: move.l $FEFFFF04.l, d0; rts */
    pos = 0x250u;
    uint32_t mayget_va = SUN3X_PROM_VIRT_BASE + pos;
    emit16(prom, &pos, 0x2039u); emit32(prom, &pos, SUN3X_PROM_TRAP_VA + 0x04u);
    emit16(prom, &pos, 0x4E75u);

    /* 4. getChar() @ +0x260: loop: move.l $FEFFFF04.l, d0; bmi loop; rts */
    pos = 0x260u;
    uint32_t getchar_va = SUN3X_PROM_VIRT_BASE + pos;
    emit16(prom, &pos, 0x2039u); emit32(prom, &pos, SUN3X_PROM_TRAP_VA + 0x04u);
    emit16(prom, &pos, 0x6BF8u);
    emit16(prom, &pos, 0x4E75u);

    /* 5. printf(fmt, ...) @ +0x270: move.l sp, $FEFFFF08.l; moveq #0, d0; rts */
    pos = 0x270u;
    uint32_t printf_va = SUN3X_PROM_VIRT_BASE + pos;
    emit16(prom, &pos, 0x23CFu); emit32(prom, &pos, SUN3X_PROM_TRAP_VA + 0x08u);
    emit16(prom, &pos, 0x7000u);
    emit16(prom, &pos, 0x4E75u);

    /* 6. fbWriteStr(buf, len) @ +0x280: move.l sp, $FEFFFF0C.l; moveq #0, d0; rts */
    pos = 0x280u;
    uint32_t fbstr_va = SUN3X_PROM_VIRT_BASE + pos;
    emit16(prom, &pos, 0x23CFu); emit32(prom, &pos, SUN3X_PROM_TRAP_VA + 0x0Cu);
    emit16(prom, &pos, 0x7000u);
    emit16(prom, &pos, 0x4E75u);

    /* 7. exitToMon() / reBoot() @ +0x290: move.l #1, $FEFFFF10.l; stop #$2700; bra -4 */
    pos = 0x290u;
    uint32_t exitmon_va = SUN3X_PROM_VIRT_BASE + pos;
    emit16(prom, &pos, 0x23FCu); emit32(prom, &pos, 1u); emit32(prom, &pos, SUN3X_PROM_TRAP_VA + 0x10u);
    emit16(prom, &pos, 0x4E72u); emit16(prom, &pos, 0x2700u);
    emit16(prom, &pos, 0x60FAu);

    /* 8. Default no-op stub (returns 0) @ +0x2B0 */
    pos = 0x2B0u;
    uint32_t noop_va = SUN3X_PROM_VIRT_BASE + pos;
    emit16(prom, &pos, 0x7000u);
    emit16(prom, &pos, 0x4E75u);

    /* 9. Default NMI RTE handler @ +0x2C0 */
    pos = 0x2C0u;
    uint32_t nmi_va = SUN3X_PROM_VIRT_BASE + pos;
    emit16(prom, &pos, 0x4E73u); /* rte */

    /* Descriptors @ PROM +0x380 for cold boot PMOVE */
    be32_w(prom + 0x380u, 0x7FFF0003u);   /* CRP upper: L/U=0, limit=0x7FFF, DT=3 (Long L1) */
    be32_w(prom + 0x384u, SUN3X_L1PT_PA); /* CRP lower: L1PT physical address */
    be32_w(prom + 0x388u, 0x80D07660u);   /* TC: E=1, PS=13 (8KB), IS=0, TIA=7, TIB=6, TIC=6 */

    /* ------------------------------------------------------------------------
     * D. Populate Exact struct sunromvec @ PROM +0x00..+0xF0 (0xFEFE0000)
     * ------------------------------------------------------------------------ */
    be32_w(prom + 0x00u, 0x00002FF0u);           /* init_SP (safe low RAM stack below 0x3800 u-area!) */
    be32_w(prom + 0x04u, SUN3X_PROM_PHYS_BASE + 0x200u); /* init_PC (physical entry before MMU!) */
    be32_w(prom + 0x08u, nmi_va);                /* diagberr */
    be32_w(prom + 0x0Cu, SUN3X_GLOB_VA + 0x40u); /* bootParam (struct bootparam **) */
    be32_w(prom + 0x10u, SUN3X_GLOB_VA + 0x00u); /* memorySize (u_int *) */
    be32_w(prom + 0x14u, getchar_va);            /* getChar */
    be32_w(prom + 0x18u, putchar_va);            /* putChar */
    be32_w(prom + 0x1Cu, mayget_va);             /* mayGet */
    be32_w(prom + 0x20u, putchar_va);            /* mayPut */
    be32_w(prom + 0x24u, SUN3X_GLOB_VA + 0x08u); /* echo */
    be32_w(prom + 0x28u, SUN3X_GLOB_VA + 0x09u); /* inSource */
    be32_w(prom + 0x2Cu, SUN3X_GLOB_VA + 0x0Au); /* outSink */
    be32_w(prom + 0x30u, mayget_va);             /* getKey */
    be32_w(prom + 0x34u, noop_va);               /* initGetKey */
    be32_w(prom + 0x38u, SUN3X_GLOB_VA + 0x44u); /* translation */
    be32_w(prom + 0x3Cu, SUN3X_GLOB_VA + 0x48u); /* keyBid */
    be32_w(prom + 0x40u, SUN3X_GLOB_VA + 0x44u); /* screen_x */
    be32_w(prom + 0x44u, SUN3X_GLOB_VA + 0x48u); /* screen_y */
    be32_w(prom + 0x48u, 0u);                    /* keyBuf */
    be32_w(prom + 0x4Cu, SUN3X_GLOB_VA + 0x60u); /* monId */
    be32_w(prom + 0x50u, putchar_va);            /* fbWriteChar (wait: +0x50 vs +0x54! Check mon.h!) */
    /* Exact field offsets from struct sunromvec (mon.h, 4 bytes per pointer/int):
     *   0x00: init_SP, 0x04: init_PC, 0x08: diagberr, 0x0C: bootParam, 0x10: memorySize
     *   0x14: getChar, 0x18: putChar, 0x1C: mayGet, 0x20: mayPut, 0x24: echo, 0x28: inSource, 0x2C: outSink
     *   0x30: getKey, 0x34: initGetKey, 0x38: translation, 0x3C: keyBid, 0x40: screen_x, 0x44: screen_y, 0x48: keyBuf
     *   0x4C: monId
     *   0x50: fbWriteChar, 0x54: fbAddr, 0x58: font, 0x5C: fbWriteStr, 0x60: reBoot
     *   0x64: lineBuf, 0x68: linePtr, 0x6C: lineSize, 0x70: getLine, 0x74: getNextChar, 0x78: peekNextChar, 0x7C: fbThere, 0x80: getNum
     *   0x84: printf, 0x88: printHex, 0x8C: leds, 0x90: setLeds
     *   0x94: nmiAddr, 0x98: abortEntry, 0x9C: nmiClock, 0xA0: fbType
     *   0xA4: romvecVersion, 0xA8: globRam, 0xAC: kbdZscc, 0xB0: keyrInit, 0xB4: keyrTick
     *   0xB8: memoryAvail, 0xBC: resetAddr, 0xC0: resetMap, 0xC4: exitToMon, 0xC8: memorybitmap
     *   0xCC: un3x_vector_cmd, 0xD0: un3x_lomemptaddr, 0xD4: un3x_monptaddr, 0xD8: un3x_dvmaptaddr
     *   0xDC: un3x_monptphysaddr, 0xE0: un3x_shadowpteaddr, 0xE4: un3x_physmemory */
    be32_w(prom + 0x50u, putchar_va);            /* fbWriteChar */
    be32_w(prom + 0x54u, SUN3X_GLOB_VA + 0x0Cu); /* fbAddr */
    be32_w(prom + 0x58u, 0u);                    /* font */
    be32_w(prom + 0x5Cu, fbstr_va);              /* fbWriteStr */
    be32_w(prom + 0x60u, exitmon_va);            /* reBoot */
    be32_w(prom + 0x64u, SUN3X_GLOB_VA + 0x200u);/* lineBuf */
    be32_w(prom + 0x68u, SUN3X_GLOB_VA + 0x4Cu); /* linePtr */
    be32_w(prom + 0x6Cu, SUN3X_GLOB_VA + 0x4Cu); /* lineSize */
    be32_w(prom + 0x70u, noop_va);               /* getLine */
    be32_w(prom + 0x74u, noop_va);               /* getNextChar */
    be32_w(prom + 0x78u, noop_va);               /* peekNextChar */
    be32_w(prom + 0x7Cu, SUN3X_GLOB_VA + 0x10u); /* fbThere */
    be32_w(prom + 0x80u, noop_va);               /* getNum */
    be32_w(prom + 0x84u, printf_va);             /* printf */
    be32_w(prom + 0x88u, noop_va);               /* printHex */
    be32_w(prom + 0x8Cu, SUN3X_GLOB_VA + 0x0Bu); /* leds */
    be32_w(prom + 0x90u, noop_va);               /* setLeds */
    be32_w(prom + 0x94u, nmi_va);                /* nmiAddr */
    be32_w(prom + 0x98u, exitmon_va);            /* abortEntry */
    be32_w(prom + 0x9Cu, SUN3X_GLOB_VA + 0x50u); /* nmiClock */
    be32_w(prom + 0xA0u, SUN3X_GLOB_VA + 0x14u); /* fbType */
    be32_w(prom + 0xA4u, 3u);                    /* romvecVersion = 3 (Sun-3/80 Rev 3!) */
    be32_w(prom + 0xA8u, SUN3X_GLOB_VA);         /* globRam */
    be32_w(prom + 0xACu, 0u);                    /* kbdZscc */
    be32_w(prom + 0xB0u, SUN3X_GLOB_VA + 0x44u); /* keyrInit */
    be32_w(prom + 0xB4u, SUN3X_GLOB_VA + 0x48u); /* keyrTick */
    be32_w(prom + 0xB8u, SUN3X_GLOB_VA + 0x04u); /* memoryAvail */
    be32_w(prom + 0xBCu, SUN3X_GLOB_VA + 0x44u); /* resetAddr */
    be32_w(prom + 0xC0u, SUN3X_GLOB_VA + 0x48u); /* resetMap */
    be32_w(prom + 0xC4u, exitmon_va);            /* exitToMon */
    be32_w(prom + 0xC8u, SUN3X_GLOB_VA + 0x18u); /* memorybitmap */
    be32_w(prom + 0xCCu, SUN3X_GLOB_VA + 0x1Cu); /* un3x_vector_cmd */
    be32_w(prom + 0xD0u, SUN3X_GLOB_VA + 0x20u); /* un3x_lomemptaddr */
    be32_w(prom + 0xD4u, SUN3X_GLOB_VA + 0x24u); /* un3x_monptaddr */
    be32_w(prom + 0xD8u, SUN3X_GLOB_VA + 0x28u); /* un3x_dvmaptaddr */
    be32_w(prom + 0xDCu, SUN3X_GLOB_VA + 0x2Cu); /* un3x_monptphysaddr */
    be32_w(prom + 0xE0u, SUN3X_GLOB_VA + 0x30u); /* un3x_shadowpteaddr */
    be32_w(prom + 0xE4u, SUN3X_GLOB_VA + 0x34u); /* un3x_physmemory (1 deref!) */

    (void)entry_va;
}

/* ============================================================================
 * 8. Lifecycle & Boot Loaders
 * ============================================================================ */
bool jes68k_sun3x_init(jes68k_sun3x_t *s) {
    memset(s, 0, sizeof(*s));
    s->prom = (uint8_t *)calloc(1u, JES68K_SUN3X_PROM_SIZE);
    s->vram = (uint8_t *)calloc(1u, JES68K_SUN3X_VRAM_SIZE);
    s->esp.data_buf = (uint8_t *)calloc(1u, 65536u);
    if (!s->prom || !s->vram || !s->esp.data_buf) {
        jes68k_sun3x_destroy(s);
        return false;
    }
    sun3x_init_nvram_idprom(s);
    s->esp.target_id = -1;
    s->esp.cfg1      = 7u; /* Host SCSI ID 7 */
    s->lance.csr[0]  = LE_CSR0_STOP;
    return true;
}

void jes68k_sun3x_destroy(jes68k_sun3x_t *s) {
    if (!s) return;
    free(s->prom);         s->prom = NULL;
    free(s->vram);         s->vram = NULL;
    free(s->esp.data_buf); s->esp.data_buf = NULL;
}

void jes68k_sun3x_reset(jes68k_emu_t *emu) {
    jes68k_sun3x_t *s = &emu->sun3x;
    memset(s->iommu, 0, sizeof(s->iommu));
    memset(s->vram, 0, JES68K_SUN3X_VRAM_SIZE);
    memset(s->scc, 0, sizeof(s->scc));
    s->enable_reg   = 0u;
    s->buserr_reg   = 0u;
    s->diag_reg     = 0u;
    s->mem_reg      = 0u;
    s->mem_err_addr = 0u;
    s->inter_reg    = 0u;
    s->clk5_pending = false;
    s->clk7_pending = false;
    s->vid4_pending = false;
    s->tick_cycles  = 0u;
    s->rtc_ms       = 0u;
    s->esp.fifo_cnt = 0u;
    s->esp.stat     = 0u;
    s->esp.intr     = 0u;
    s->esp.step     = 0u;
    s->esp.dma_csr  = 0u;
    s->esp.target_id = -1;
    s->lance.csr[0] = LE_CSR0_STOP;
    s->lance.initialized = false;
    s->lance.rx_q_head = s->lance.rx_q_tail = s->lance.rx_q_cnt = 0u;
    sun3x_init_nvram_idprom(s);
    sun3x_sync_mk48t02_clock(s);

    /* OpenMON PROM initializes SCC1 (kbd/ms) to 1200 baud (TC=0x007E) and SCC2 (ttya/ttyb)
     * to 9600 baud (TC=0x000E) so SunOS _zsgetspeed() detects B9600 instead of B0 (hangup)! */
    for (int c = 0; c < 2; c++) {
        s->scc[0].ch[c].wr[3]  = 0xC1u;
        s->scc[0].ch[c].wr[4]  = 0x44u;
        s->scc[0].ch[c].wr[5]  = 0xEAu;
        s->scc[0].ch[c].wr[11] = 0x50u;
        s->scc[0].ch[c].wr[12] = 0x7Eu; /* 1200 baud */
        s->scc[0].ch[c].wr[13] = 0x00u;
        s->scc[0].ch[c].wr[14] = 0x03u;

        s->scc[1].ch[c].wr[3]  = 0xC1u;
        s->scc[1].ch[c].wr[4]  = 0x44u;
        s->scc[1].ch[c].wr[5]  = 0xEAu;
        s->scc[1].ch[c].wr[11] = 0x50u;
        s->scc[1].ch[c].wr[12] = 0x0Eu; /* 9600 baud (SunOS _zs_speeds[B9600] = 0x000E!) */
        s->scc[1].ch[c].wr[13] = 0x00u;
        s->scc[1].ch[c].wr[14] = 0x03u;
    }
}

bool jes68k_sun3x_boot_kernel(jes68k_emu_t *emu, const uint8_t *aout, size_t len, const char *bootargs) {
    if (!emu || !aout || len < 32u) return false;
    uint32_t midmag = be32_r(aout + 0u);
    uint32_t a_text = be32_r(aout + 4u);
    uint32_t a_data = be32_r(aout + 8u);
    uint32_t a_bss  = be32_r(aout + 12u);
    uint32_t a_entry = be32_r(aout + 20u);

    /* Accept SunOS 4.1.1 mc68020/sun3x OMAGIC(0x107), NMAGIC(0x108), ZMAGIC(0x10B) */
    uint16_t magic = (uint16_t)(midmag & 0xFFFFu);
    if (magic != 0x0107u && magic != 0x0108u && magic != 0x010Bu) return false;

    /* Reset board & clear first 32 MB RAM */
    jes68k_sun3x_reset(emu);
    memset(emu->ram, 0, JES68K_SUN3X_RAM_SIZE);
    jes68k_vt100_reset(&emu->vt);
    emu->tty_rx_head = emu->tty_rx_tail = emu->tty_rx_cnt = 0u;
    emu->tty_tx_head = emu->tty_tx_tail = emu->tty_tx_cnt = 0u;
    emu->sys_halted  = false;
    emu->cpu_idle    = false;

    /* Load SunOS 4.1.1 vmunix at physical 0x00004000 (VA 0xF8004000) */
    uint32_t load_pa = (a_entry & 0x07FFFFFFu);
    if (load_pa == 0u) load_pa = 0x00004000u;

    /* For SunOS OMAGIC (0x00020107): text+data starts immediately after 32-byte header!
     * For ZMAGIC (0x010B): header is included in first page (text at offset 0 or 32). */
    size_t hdr_skip = (magic == 0x010Bu) ? 0u : 32u;
    size_t copy_len = (size_t)a_text + (size_t)a_data;
    if (hdr_skip + copy_len > len) copy_len = len - hdr_skip;
    if (load_pa + copy_len + a_bss >= SUN3X_MON_RAM_PA) return false;

    memcpy(emu->ram + load_pa, aout + hdr_skip, copy_len);
    memset(emu->ram + load_pa + copy_len, 0, a_bss);

    /* Build clean-room Sun-3/80 OpenMON 3.0.3 PROM & PMMU tables, patch entry jump to load_pa */
    sun3x_build_openmon_prom(emu, bootargs);
    be32_w(emu->sun3x.prom + 0x224u, load_pa);

    /* Copy initial SSP/PC reset vector from PROM to 0x00000000 and set ENA_NOTBOOT=0 (boot overlay) */
    emu->sun3x.enable_reg       = SUN3X_ENA_NOTBOOT | SUN3X_ENA_FPP | SUN3X_ENA_SDVMA | SUN3X_ENA_VIDEO;
    emu->sun3x.real_prom_loaded = false;
    emu->sun3x.active           = true;
    emu->sun3x.kernel_entry     = a_entry;
    memcpy(emu->ram, emu->sun3x.prom, 8u); /* Reset SSP=0x3FF0, PC=0x63000200 (PROM cold stub) */

    /* Configure NIC0 MAC to match Sun-3/80 IDPROM 08:00:20:16:38:80 */
    memcpy(emu->net[0].mac, &emu->sun3x.nvram[0x7DA], 6u);
    emu->net[0].link_up = true;

    jes68k_vt100_puts(&emu->vt,
        "\x1B[1;36mSun Workstation, Model Sun-3/80 Series (JES-68K OpenMON 3.0.3)\x1B[0m\r\n"
        "MC68030 + MC68882 FPU, 32MB Memory, HostID 42163880, Ethernet 08:00:20:16:38:80\r\n"
        "Booting: sd(0,0,0)vmunix ...\r\n\r\n");

    emu->mode = JES68K_EMU_MODE_SUN3X;
    emu->total_cycles = 0ull;
    m68k_set_cpu_type(M68K_CPU_TYPE_68030);
    m68k_set_irq(M68K_IRQ_NONE);
    m68k_pulse_reset();
    return true;
}

bool jes68k_sun3x_load_prom(jes68k_emu_t *emu, const uint8_t *prom, size_t len) {
    if (!emu || !prom || len < 65536u || len > JES68K_SUN3X_PROM_SIZE) return false;
    jes68k_sun3x_reset(emu);
    memset(emu->ram, 0, JES68K_SUN3X_RAM_SIZE);
    memset(emu->sun3x.prom, 0xFF, JES68K_SUN3X_PROM_SIZE);
    memcpy(emu->sun3x.prom, prom, len);
    jes68k_vt100_reset(&emu->vt);
    emu->sys_halted = false;
    emu->cpu_idle   = false;
    emu->sun3x.real_prom_loaded = true;
    emu->sun3x.active           = true;
    emu->sun3x.enable_reg       = 0u; /* Boot overlay active! */
    memcpy(emu->net[0].mac, &emu->sun3x.nvram[0x7DA], 6u);
    emu->net[0].link_up = true;
    emu->mode = JES68K_EMU_MODE_SUN3X;
    emu->total_cycles = 0ull;
    m68k_set_cpu_type(M68K_CPU_TYPE_68030);
    m68k_set_irq(M68K_IRQ_NONE);
    m68k_pulse_reset();
    return true;
}

/* ============================================================================
 * 9. Sun-3/80 Physical Memory Map Read/Write Dispatch
 * ============================================================================ */
static void sun3x_bus_error(jes68k_emu_t *emu, uint32_t addr, bool is_write) {
    emu->sun3x.buserr_reg |= 0x20u; /* BE_TIMEOUT */
    emu->bus_errors++;
    m68k_trigger_bus_error(addr, is_write ? 1 : 0);
}

uint8_t jes68k_sun3x_read8(jes68k_emu_t *emu, uint32_t addr) {
    jes68k_sun3x_t *s = &emu->sun3x;

    /* Boot PROM overlay at 0x00000000..0x0001FFFF when !ENA_NOTBOOT */
    if (!(s->enable_reg & SUN3X_ENA_NOTBOOT) && addr < JES68K_SUN3X_PROM_SIZE) {
        return s->prom[addr];
    }
    /* 32 MB Main RAM */
    if (addr < JES68K_SUN3X_RAM_SIZE) {
        return emu->ram[addr];
    }
    /* Out-of-bounds RAM (32 MB..1 GB) -> Bus Error for SunOS RAM sizing! */
    if (addr < 0x40000000u) {
        sun3x_bus_error(emu, addr, false);
        return 0xFFu;
    }
    /* P4 Display ID (0x50300000): 0x01 = bwtwo 1152x900 monochrome */
    if ((addr & 0xFFFFF000u) == 0x50300000u) {
        return ((addr & 3u) == 0u) ? 0x01u : 0x00u;
    }
    /* bwtwo VRAM (0x50400000..0x504FFFFF) */
    if (addr >= 0x50400000u && addr < 0x50500000u) {
        uint32_t off = addr - 0x50400000u;
        return (off < JES68K_SUN3X_VRAM_SIZE) ? s->vram[off] : 0u;
    }
    /* IOMMU (0x60000000..0x60001FFF) */
    if (addr >= 0x60000000u && addr < 0x60002000u) {
        uint32_t w = s->iommu[(addr - 0x60000000u) >> 2];
        return (uint8_t)(w >> ((3u - (addr & 3u)) * 8u));
    }
    /* System Board Registers (0x61000000..0x61001FFF) */
    if (addr >= 0x61000000u && addr < 0x61002000u) {
        uint32_t sub = addr & 0x1C00u;
        if (sub == 0x0000u) { /* Enable Reg (16-bit BE) */
            return (addr & 1u) ? (uint8_t)(s->enable_reg & 0xFFu) : (uint8_t)(s->enable_reg >> 8);
        }
        if (sub == 0x0400u) { /* Bus Error Reg (clear on read) */
            uint8_t v = s->buserr_reg;
            s->buserr_reg = 0u;
            return v;
        }
        if (sub == 0x0800u) return s->diag_reg;
        if (sub == 0x0C00u) { /* IDPROM1 (3/470 only — absent on 3/80!) */
            sun3x_bus_error(emu, addr, false);
            return 0xFFu;
        }
        if (sub == 0x1000u) { /* MemReg / MemErrAddr */
            uint32_t w = (addr & 4u) ? s->mem_err_addr : s->mem_reg;
            return (uint8_t)(w >> ((3u - (addr & 3u)) * 8u));
        }
        if (sub == 0x1400u) return s->inter_reg;
    }
    /* Z8530 SCC1 (0x62000000) & SCC2 (0x62002000) */
    if (addr >= 0x62000000u && addr < 0x62000010u) return sun3x_scc_read(emu, 0, addr & 0x0Fu);
    if (addr >= 0x62002000u && addr < 0x62002010u) return sun3x_scc_read(emu, 1, addr & 0x0Fu);

    /* 128 KB Boot PROM (0x63000000..0x6301FFFF or 0xFEFE0000..0xFEFFFFFF) */
    if (addr >= SUN3X_PROM_PHYS_BASE && addr < SUN3X_PROM_PHYS_BASE + JES68K_SUN3X_PROM_SIZE) {
        if (!s->real_prom_loaded && addr >= SUN3X_PROM_TRAP_PA) {
            uint32_t w = sun3x_prom_trap_read32(emu, addr - SUN3X_PROM_TRAP_PA);
            return (uint8_t)(w >> ((3u - (addr & 3u)) * 8u));
        }
        return s->prom[addr - SUN3X_PROM_PHYS_BASE];
    }
    if (addr >= SUN3X_PROM_VIRT_BASE && addr < SUN3X_PROM_VIRT_BASE + JES68K_SUN3X_PROM_SIZE) {
        return s->prom[addr - SUN3X_PROM_VIRT_BASE];
    }
    /* Mostek MK48T02 NVRAM + IDPROM + TOD Clock (0x64000000..0x640007FF) */
    if (addr >= 0x64000000u && addr < 0x64000800u) {
        uint32_t off = addr - 0x64000000u;
        if (off >= 0x7F8u) sun3x_sync_mk48t02_clock(s);
        return s->nvram[off];
    }
    /* AMD Am7990 LANCE (0x65002000..0x65002003) */
    if (addr >= 0x65002000u && addr < 0x65002004u) {
        uint16_t w = sun3x_lance_read16(emu, addr & 2u);
        return (addr & 1u) ? (uint8_t)(w & 0xFFu) : (uint8_t)(w >> 8);
    }
    /* NCR 53C90 / ESP100 SCSI (0x66000000..0x6600003F) */
    if (addr >= 0x66000000u && addr < 0x66000040u) {
        return sun3x_esp_read(emu, (addr & 0x3Fu) >> 2);
    }
    /* Sun-3/80 ESP DMA (0x66001000..0x6600100F) */
    if (addr >= 0x66001000u && addr < 0x66001010u) {
        uint32_t w = sun3x_dma_read32(emu, addr & 0x0Fu);
        return (uint8_t)(w >> ((3u - (addr & 3u)) * 8u));
    }
    /* Benign Sun-3x board registers (CLOCK1 0x64002000 alias, Cache/ECC/IOC/Printer) */
    if ((addr >= 0x64002000u && addr < 0x64002100u) ||
        (addr >= 0x68000000u && addr < 0x68010000u) ||
        (addr >= 0x6A1E0000u && addr < 0x6A1E2000u) ||
        (addr >= 0x6C000000u && addr < 0x6D002000u) ||
        (addr >= 0x6F000000u && addr < 0x6F000100u)) {
        return 0u;
    }

    /* Absent devices (FPA 0x5C000000, Intel ie0 0x65000000, Intersil 0x64002000, FDC 0x6E000000, VME) -> Bus Error! */
    sun3x_bus_error(emu, addr, false);
    return 0xFFu;
}

uint16_t jes68k_sun3x_read16(jes68k_emu_t *emu, uint32_t addr) {
    jes68k_sun3x_t *s = &emu->sun3x;
    if (!(s->enable_reg & SUN3X_ENA_NOTBOOT) && addr + 1u < JES68K_SUN3X_PROM_SIZE) {
        return be16_r(s->prom + addr);
    }
    if (addr + 1u < JES68K_SUN3X_RAM_SIZE) {
        return be16_r(emu->ram + addr);
    }
    if (addr >= 0x65002000u && addr < 0x65002004u) {
        return sun3x_lance_read16(emu, addr & 2u);
    }
    if (addr >= 0x61000000u && addr < 0x61000002u) {
        return s->enable_reg;
    }
    uint8_t hi = jes68k_sun3x_read8(emu, addr);
    uint8_t lo = jes68k_sun3x_read8(emu, addr + 1u);
    return (uint16_t)(((uint16_t)hi << 8) | lo);
}

uint32_t jes68k_sun3x_read32(jes68k_emu_t *emu, uint32_t addr) {
    jes68k_sun3x_t *s = &emu->sun3x;
    if (!(s->enable_reg & SUN3X_ENA_NOTBOOT) && addr + 3u < JES68K_SUN3X_PROM_SIZE) {
        return be32_r(s->prom + addr);
    }
    if (addr + 3u < JES68K_SUN3X_RAM_SIZE) {
        return be32_r(emu->ram + addr);
    }
    if (addr >= 0x60000000u && addr < 0x60002000u) {
        return s->iommu[(addr - 0x60000000u) >> 2];
    }
    if (addr >= 0x66001000u && addr < 0x66001010u) {
        return sun3x_dma_read32(emu, addr & 0x0Fu);
    }
    if (!s->real_prom_loaded && addr >= SUN3X_PROM_TRAP_PA && addr < SUN3X_PROM_TRAP_PA + 0x100u) {
        return sun3x_prom_trap_read32(emu, addr - SUN3X_PROM_TRAP_PA);
    }
    uint16_t hi = jes68k_sun3x_read16(emu, addr);
    uint16_t lo = jes68k_sun3x_read16(emu, addr + 2u);
    return ((uint32_t)hi << 16) | lo;
}

void jes68k_sun3x_write8(jes68k_emu_t *emu, uint32_t addr, uint8_t val) {
    jes68k_sun3x_t *s = &emu->sun3x;
    if (addr < JES68K_SUN3X_RAM_SIZE) {
        emu->ram[addr] = val;
        return;
    }
    if (addr < 0x40000000u) {
        sun3x_bus_error(emu, addr, true);
        return;
    }
    if (addr >= 0x50400000u && addr < 0x50500000u) {
        uint32_t off = addr - 0x50400000u;
        if (off < JES68K_SUN3X_VRAM_SIZE) s->vram[off] = val;
        return;
    }
    if (addr >= 0x60000000u && addr < 0x60002000u) {
        uint32_t idx = (addr - 0x60000000u) >> 2;
        uint32_t sh  = (3u - (addr & 3u)) * 8u;
        s->iommu[idx] = (s->iommu[idx] & ~(0xFFu << sh)) | ((uint32_t)val << sh);
        return;
    }
    if (addr >= 0x61000000u && addr < 0x61002000u) {
        uint32_t sub = addr & 0x1C00u;
        if (sub == 0x0000u) {
            if (addr & 1u) s->enable_reg = (uint16_t)((s->enable_reg & 0xFF00u) | val);
            else           s->enable_reg = (uint16_t)((s->enable_reg & 0x00FFu) | ((uint16_t)val << 8));
            return;
        }
        if (sub == 0x0400u) { s->buserr_reg = val; return; }
        if (sub == 0x0800u) { s->diag_reg = val; return; }
        if (sub == 0x1000u) {
            uint32_t sh = (3u - (addr & 3u)) * 8u;
            if (addr & 4u) s->mem_err_addr = (s->mem_err_addr & ~(0xFFu << sh)) | ((uint32_t)val << sh);
            else           s->mem_reg      = (s->mem_reg      & ~(0xFFu << sh)) | ((uint32_t)val << sh);
            return;
        }
        if (sub == 0x1400u) {
            /* Exact Sun-3/80 clock flip-flop acknowledge: clearing CLK5/CLK7/VID clears latch! */
            if (!(val & SUN3X_IREG_CLK5))  s->clk5_pending = false;
            if (!(val & SUN3X_IREG_CLK7))  s->clk7_pending = false;
            if (!(val & SUN3X_IREG_VIDEO)) s->vid4_pending = false;
            s->inter_reg = val;
            jes68k_emu_update_irqs(emu);
            return;
        }
    }
    if (addr >= 0x62000000u && addr < 0x62000010u) { sun3x_scc_write(emu, 0, addr & 0x0Fu, val); return; }
    if (addr >= 0x62002000u && addr < 0x62002010u) { sun3x_scc_write(emu, 1, addr & 0x0Fu, val); return; }

    /* MK48T02 NVRAM (protect IDPROM bytes 0x7D8..0x7E7 from accidental overwrite) */
    if (addr >= 0x64000000u && addr < 0x64000800u) {
        uint32_t off = addr - 0x64000000u;
        if (off < 0x7D8u || off >= 0x7F8u) s->nvram[off] = val;
        return;
    }
    if (addr >= 0x66000000u && addr < 0x66000040u) {
        sun3x_esp_write(emu, (addr & 0x3Fu) >> 2, val);
        return;
    }
    if ((addr >= 0x64002000u && addr < 0x64002100u) ||
        (addr >= 0x68000000u && addr < 0x68010000u) ||
        (addr >= 0x6A1E0000u && addr < 0x6A1E2000u) ||
        (addr >= 0x6C000000u && addr < 0x6D002000u) ||
        (addr >= 0x6F000000u && addr < 0x6F000100u)) {
        return;
    }
    sun3x_bus_error(emu, addr, true);
}

void jes68k_sun3x_write16(jes68k_emu_t *emu, uint32_t addr, uint16_t val) {
    jes68k_sun3x_t *s = &emu->sun3x;
    if (addr + 1u < JES68K_SUN3X_RAM_SIZE) {
        be16_w(emu->ram + addr, val);
        return;
    }
    if (addr >= 0x61000000u && addr < 0x61000002u) {
        s->enable_reg = val;
        return;
    }
    if (addr >= 0x65002000u && addr < 0x65002004u) {
        sun3x_lance_write16(emu, addr & 2u, val);
        return;
    }
    jes68k_sun3x_write8(emu, addr, (uint8_t)(val >> 8));
    jes68k_sun3x_write8(emu, addr + 1u, (uint8_t)(val & 0xFFu));
}

void jes68k_sun3x_write32(jes68k_emu_t *emu, uint32_t addr, uint32_t val) {
    jes68k_sun3x_t *s = &emu->sun3x;
    if (addr + 3u < JES68K_SUN3X_RAM_SIZE) {
        be32_w(emu->ram + addr, val);
        return;
    }
    if (addr >= 0x60000000u && addr < 0x60002000u) {
        s->iommu[(addr - 0x60000000u) >> 2] = val;
        return;
    }
    if (addr >= 0x66001000u && addr < 0x66001010u) {
        sun3x_dma_write32(emu, addr & 0x0Fu, val);
        return;
    }
    if (!s->real_prom_loaded && addr >= SUN3X_PROM_TRAP_PA && addr < SUN3X_PROM_TRAP_PA + 0x100u) {
        sun3x_prom_trap_write32(emu, addr - SUN3X_PROM_TRAP_PA, val);
        return;
    }
    jes68k_sun3x_write16(emu, addr, (uint16_t)(val >> 16));
    jes68k_sun3x_write16(emu, addr + 2u, (uint16_t)(val & 0xFFFFu));
}

uint8_t jes68k_sun3x_peek8(const jes68k_emu_t *emu, uint32_t addr) {
    const jes68k_sun3x_t *s = &emu->sun3x;
    uint32_t pa = m68k_pmmu_peek_pa(addr);
    if (!(s->enable_reg & SUN3X_ENA_NOTBOOT) && pa < JES68K_SUN3X_PROM_SIZE) return s->prom[pa];
    if (pa < JES68K_SUN3X_RAM_SIZE) return emu->ram[pa];
    if (pa >= SUN3X_PROM_PHYS_BASE && pa < SUN3X_PROM_PHYS_BASE + JES68K_SUN3X_PROM_SIZE) {
        return s->prom[pa - SUN3X_PROM_PHYS_BASE];
    }
    return 0u;
}

/* ============================================================================
 * 10. Interrupt Arbiter, 100 Hz Clock Tick, Keyboard RX & bwtwo Video Renderer
 * ============================================================================ */
int jes68k_sun3x_active_ipl(const jes68k_sun3x_t *s) {
    if (!(s->inter_reg & SUN3X_IREG_ALL)) return M68K_IRQ_NONE;

    if ((s->inter_reg & SUN3X_IREG_CLK7) && s->clk7_pending) return M68K_IRQ_7;
    if (sun3x_scc_irq_active(&s->scc[0]) || sun3x_scc_irq_active(&s->scc[1])) return M68K_IRQ_6;
    if ((s->inter_reg & SUN3X_IREG_CLK5) && s->clk5_pending) return M68K_IRQ_5;
    if ((s->inter_reg & SUN3X_IREG_VIDEO) && s->vid4_pending) return M68K_IRQ_4;
    if ((s->inter_reg & SUN3X_IREG_SOFT3) ||
        ((s->lance.csr[0] & (LE_CSR0_INTR | LE_CSR0_INEA)) == (LE_CSR0_INTR | LE_CSR0_INEA))) {
        return M68K_IRQ_3;
    }
    if ((s->inter_reg & SUN3X_IREG_SOFT2) ||
        ((s->esp.dma_csr & (DMA_CSR_INT_PEND | DMA_CSR_INT_EN)) == (DMA_CSR_INT_PEND | DMA_CSR_INT_EN))) {
        return M68K_IRQ_2;
    }
    if (s->inter_reg & SUN3X_IREG_SOFT1) return M68K_IRQ_1;
    return M68K_IRQ_NONE;
}

void jes68k_sun3x_tick_cycles(jes68k_emu_t *emu, uint32_t cycles) {
    jes68k_sun3x_t *s = &emu->sun3x;
    s->tick_cycles += cycles;
    /* 100 Hz system clock tick = 250,000 cycles @ 25 MHz */
    const uint32_t tick_period = JES68K_EMU_CPU_HZ / 100u;
    if (s->tick_cycles >= tick_period) {
        s->tick_cycles -= tick_period;
        s->rtc_ms += 10u;
        if ((s->rtc_ms % 1000u) == 0u) s->unix_time_sec++;
        if (!s->real_prom_loaded) {
            be32_w(emu->ram + SUN3X_NMICLOCK_PA, s->rtc_ms);
        }
        if (s->inter_reg & SUN3X_IREG_CLK5) s->clk5_pending = true;
        if (s->inter_reg & SUN3X_IREG_CLK7) s->clk7_pending = true;
        if ((s->rtc_ms % 20u) == 0u && (s->inter_reg & SUN3X_IREG_VIDEO)) {
            s->vid4_pending = true;
        }
        sun3x_lance_try_rx(emu);
        jes68k_emu_update_irqs(emu);
    }
}

void jes68k_sun3x_tty_push_rx(jes68k_emu_t *emu, uint8_t ch) {
    sun3x_scc_push_rx(&emu->sun3x.scc[1].ch[0], ch);
    jes68k_emu_update_irqs(emu);
}

void jes68k_sun3x_render_bwtwo(const jes68k_sun3x_t *s, uint32_t *fb_rgba) {
    /* Downsample Sun 1152x900 1-bit bwtwo cleanly onto 640x480 canvas (centered 640x480 letterbox) */
    const uint32_t bg = 0xFF181818u;
    const uint32_t fg = 0xFFF2F2ECu;
    for (uint32_t dy = 0u; dy < JES68K_EMU_FB_H; dy++) {
        uint32_t sy = (dy * 900u) / JES68K_EMU_FB_H;
        const uint8_t *row = s->vram + sy * (1152u / 8u);
        uint32_t *dst = fb_rgba + dy * JES68K_EMU_FB_W;
        for (uint32_t dx = 0u; dx < JES68K_EMU_FB_W; dx++) {
            uint32_t sx = (dx * 1152u) / JES68K_EMU_FB_W;
            /* Sun bwtwo: bit=0 is white paper, bit=1 is black ink */
            bool ink = ((row[sx >> 3] >> (7u - (sx & 7u))) & 1u) != 0u;
            dst[dx] = ink ? bg : fg;
        }
    }
}
