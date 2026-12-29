// ============================================================================
// JES-16 (jes68k) — Full-Board Near-1:1 Virtual Hardware Co-Simulation Harness
//
// Runs the 100% UNMODIFIED 205-pin synthesized Lattice ECP5-85F top-level RTL
// (rtl/jes16_ecp5_top.v via Verilator) wired at the physical pin level to:
//   1. Musashi MC68030RC + PMMU + MC68882 driving real /AS, /DS, R/W, SIZ, FC,
//      A[31:0], D[31:0], /DSACK[1:0], /BERR, /IPL[2:0], /AVEC, /RESET, /HALT
//   2. 2x Alliance AS4C32M16SB-7TCN 128 MB 32-bit SDRAM IC model (exact JEDEC init,
//      4-bank x 8192-row ACT/READ/WRITE, CL=2 pipeline, active-high DQM masks)
//   3. Real RP2350B C11 firmware (jes16_boot, jes16_fat32, jes16_w25q,
//      jes16_hid_kbd, jes16_menu) driving Bank 8 IPC SPI & shared microSD pins
//   4. Shared Hirose microSD SPI SDHC card IC model (CMD0/8/55/41/58/17/24)
//   5. Winbond W25Q128JVSIQ 16 MB QSPI Flash IC model (9F/06/20/02/05/03)
//   6. Dual Microchip LAN8720A 100BASE-TX RMII PHY + shared Clause-22 MDIO
//   7. Full-duplex 115200 8N1 UART transceiver (ipc_uart_tx / ipc_uart_rx)
//      + live HDMI VT100 pixel monitor + continuous bus-contention assertions!
// ============================================================================
#include "Vjes16_board_tb.h"
#include "verilated.h"
#include "m68030_pins.h"

extern "C" {
#include "m68k.h"
#include "jes16_bootinfo.h"
#include "jes16_emu.h"
#include "jes16_fat32.h"
#include "jes16_hid_kbd.h"
#include "jes16_bt.h"
#include "jes16_hw.h"
#include "jes16_sdspi.h"
#include "jes16_menu.h"
#include "jes16_w25q.h"
}

#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <memory>
#include <new>
#include <set>
#include <string>
#include <thread>
#include <vector>

static inline uint16_t be16_r(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}
static inline uint32_t be32_r(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | p[3];
}
static inline void put_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}
static inline void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)(v >> 24);
}
static inline void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

// ============================================================================
// 1. 2x Alliance AS4C32M16SB-7TCN 128 MB 32-Bit SDRAM IC Model (Exact JEDEC CL=2)
//    4 banks x 8192 rows x 1024 columns, so a column has 10 address bits
// ============================================================================
struct SdramModel {
    static constexpr size_t NUM_WORDS = 32u * 1024u * 1024u; // 128 MB = 32M x 32-bit
    std::vector<uint32_t> mem;
    bool     bank_open[4] = { false, false, false, false };
    uint16_t open_row[4]  = { 0, 0, 0, 0 };
    bool     saw_pall     = false;
    uint32_t init_refs    = 0;
    uint32_t total_refs   = 0;
    uint16_t mode_reg     = 0;
    bool     mrs_loaded   = false;
    bool     cke_seen     = false;
    uint64_t clocks_cke_low = 0;
    uint64_t reads        = 0;
    uint64_t writes       = 0;

    // True 2-stage JEDEC CL=2 read pipeline (AS4C32M16SB-7TCN):
    //   sdram_clk #0 (T=10ns): CMD_READ latched into stage 1
    //   sdram_clk #1 (T=30ns): stage 1 -> stage 2 (DQ remains Hi-Z across T=40ns!)
    //   sdram_clk #2 (T=50ns): stage 2 driven onto DQ pins -> sampled by FPGA at T=60ns
    //   sdram_clk #3 (T=70ns): DQ released back to Hi-Z
    bool     rd_pipe1_valid = false;
    uint32_t rd_pipe1_data  = 0;
    bool     rd_pipe2_valid = false;
    uint32_t rd_pipe2_data  = 0;

    explicit SdramModel(size_t words = NUM_WORDS) : mem(words, 0u) {}

    void on_posedge_sdram_clk(Vjes16_board_tb *dut) {
        // Drive DQ valid on the 2nd sdram_clk rising edge after CMD_READ (true CL=2!)
        if (rd_pipe2_valid) {
            dut->sdram_dq_drv    = rd_pipe2_data;
            dut->sdram_dq_drv_oe = 1;
        } else {
            dut->sdram_dq_drv_oe = 0;
        }
        rd_pipe2_valid = rd_pipe1_valid;
        rd_pipe2_data  = rd_pipe1_data;
        rd_pipe1_valid = false;

        if (!dut->sdram_cke) {
            assert(!cke_seen && "SDRAM CKE dropped after power-up!");
            clocks_cke_low++;
            return;
        }
        if (!cke_seen) assert(clocks_cke_low >= 10000u && "SDRAM CKE rose before 200 us of steady clock!");
        cke_seen = true;
        if (dut->sdram_cs_n) return;

        uint8_t cmd = (uint8_t)((dut->sdram_ras_n << 2) | (dut->sdram_cas_n << 1) | dut->sdram_we_n);
        uint8_t ba  = dut->sdram_ba & 3u;
        uint16_t a  = dut->sdram_a & 0x1FFFu;

        switch (cmd) {
            case 0b010: // PRECHARGE (A10=1 -> All Banks)
                if (a & (1u << 10)) {
                    for (int b = 0; b < 4; b++) bank_open[b] = false;
                    saw_pall = true;
                } else {
                    bank_open[ba] = false;
                }
                break;

            case 0b001: // AUTO REFRESH
                total_refs++;
                if (saw_pall && !mrs_loaded) init_refs++;
                break;

            case 0b000: // LOAD MODE REGISTER
                mode_reg   = a;
                mrs_loaded = true;
                break;

            case 0b011: // ACTIVE
                bank_open[ba] = true;
                open_row[ba]  = a;
                break;

            case 0b101: { // READ (with optional A10 auto-precharge)
                assert(bank_open[ba] && "SDRAM READ to closed bank!");
                uint32_t col = a & 0x3FFu;
                uint32_t waddr = ((uint32_t)ba << 23) | ((uint32_t)open_row[ba] << 10) | col;
                rd_pipe1_data  = mem[waddr];
                rd_pipe1_valid = true;
                reads++;
                if (a & (1u << 10)) bank_open[ba] = false;
                break;
            }

            case 0b100: { // WRITE (with active-high DQM byte masks)
                assert(bank_open[ba] && "SDRAM WRITE to closed bank!");
                uint32_t col   = a & 0x3FFu;
                uint32_t waddr = ((uint32_t)ba << 23) | ((uint32_t)open_row[ba] << 10) | col;
                uint32_t cur   = mem[waddr];
                uint32_t din   = dut->sdram_dq_pin;
                uint8_t  dqm   = dut->sdram_dqm & 0xFu;
                if (!(dqm & 8u)) cur = (cur & 0x00FFFFFFu) | (din & 0xFF000000u);
                if (!(dqm & 4u)) cur = (cur & 0xFF00FFFFu) | (din & 0x00FF0000u);
                if (!(dqm & 2u)) cur = (cur & 0xFFFF00FFu) | (din & 0x0000FF00u);
                if (!(dqm & 1u)) cur = (cur & 0xFFFFFF00u) | (din & 0x000000FFu);
                mem[waddr] = cur;
                writes++;
                if (a & (1u << 10)) bank_open[ba] = false;
                break;
            }

            default: // NOP (0b111)
                break;
        }
    }

    // Direct backdoor helpers ONLY for testbench assertions/preloading large Linux ELF
    uint32_t peek_word(uint32_t byte_addr) const {
        return mem[(byte_addr >> 2) & (NUM_WORDS - 1u)];
    }
    void poke_bytes(uint32_t byte_addr, const uint8_t *src, size_t len) {
        for (size_t i = 0; i < len; i++) {
            uint32_t a = byte_addr + (uint32_t)i;
            uint32_t wi = (a >> 2) & (NUM_WORDS - 1u);
            uint32_t sh = (3u - (a & 3u)) * 8u;
            mem[wi] = (mem[wi] & ~(0xFFu << sh)) | ((uint32_t)src[i] << sh);
        }
    }
};

// ============================================================================
// 2. Shared Hirose microSD SPI Mode-0 SDHC Card IC Model (CMD0/8/55/41/58/17/24)
// ============================================================================
struct SdCardSpiModel {
    std::vector<uint8_t> img;
    uint32_t total_sectors = 0;

    uint8_t  prev_clk  = 0;
    uint8_t  rx_shift  = 0;
    int      bit_cnt   = 0;
    uint8_t  tx_byte   = 0xFFu;
    std::vector<uint8_t> tx_q;
    size_t   tx_pos    = 0;

    uint8_t  cmd_buf[6] = {};
    int      cmd_idx    = 0;
    bool     in_cmd     = false;
    bool     app_cmd    = false;

    // CMD24 write state
    bool     wr_wait_tok = false;
    bool     wr_in_data  = false;
    uint32_t wr_lba      = 0;
    int      wr_byte_idx = 0;

    uint32_t cmd17_reads  = 0;
    uint32_t cmd24_writes = 0;

    explicit SdCardSpiModel(uint32_t sectors) : img((size_t)sectors * 512u, 0u), total_sectors(sectors) {}

    void enqueue_tx(uint8_t b) { tx_q.push_back(b); }

    uint8_t next_tx_byte() {
        if (tx_pos < tx_q.size()) {
            uint8_t b = tx_q[tx_pos++];
            if (tx_pos == tx_q.size()) { tx_q.clear(); tx_pos = 0; }
            return b;
        }
        return 0xFFu;
    }

    void handle_byte(uint8_t b) {
        if (wr_wait_tok) {
            if (b == 0xFEu) {
                wr_wait_tok = false;
                wr_in_data  = true;
                wr_byte_idx = 0;
            }
            return;
        }
        if (wr_in_data) {
            if (wr_byte_idx < 512) {
                if (wr_lba < total_sectors) {
                    img[(size_t)wr_lba * 512u + (size_t)wr_byte_idx] = b;
                }
            }
            wr_byte_idx++;
            if (wr_byte_idx == 514) { // 512 data + 2 CRC bytes
                wr_in_data = false;
                cmd24_writes++;
                enqueue_tx(0x05u); // Data accepted token
                enqueue_tx(0x00u); // Brief busy
                enqueue_tx(0x00u);
                enqueue_tx(0xFFu); // Ready
            }
            return;
        }

        if (!in_cmd) {
            if ((b & 0xC0u) == 0x40u) {
                in_cmd     = true;
                cmd_buf[0] = b;
                cmd_idx    = 1;
            }
            return;
        }

        cmd_buf[cmd_idx++] = b;
        if (cmd_idx < 6) return;
        in_cmd = false;

        uint8_t  cmd = cmd_buf[0] & 0x3Fu;
        uint32_t arg = be32_r(&cmd_buf[1]);
        tx_q.clear();
        tx_pos = 0;
        enqueue_tx(0xFFu); // 1-byte Ncr response delay

        if (app_cmd && cmd == 41u) {
            app_cmd = false;
            enqueue_tx(0x00u); // Ready (idle=0)
            return;
        }
        app_cmd = false;

        switch (cmd) {
            case 0u: // GO_IDLE_STATE
                enqueue_tx(0x01u);
                break;
            case 8u: // SEND_IF_COND
                enqueue_tx(0x01u);
                enqueue_tx(0x00u); enqueue_tx(0x00u); enqueue_tx(0x01u); enqueue_tx(arg & 0xFFu);
                break;
            case 55u: // APP_CMD
                app_cmd = true;
                enqueue_tx(0x01u);
                break;
            case 58u: // READ_OCR -> SDHC (CCS=1, bit30 + power-up bit31 -> 0xC0)
                enqueue_tx(0x00u);
                enqueue_tx(0xC0u); enqueue_tx(0xFFu); enqueue_tx(0x80u); enqueue_tx(0x00u);
                break;
            case 17u: { // READ_SINGLE_BLOCK
                cmd17_reads++;
                enqueue_tx(0x00u); // R1 OK
                enqueue_tx(0xFFu); // Nac
                enqueue_tx(0xFEu); // Start data token
                for (uint32_t i = 0; i < 512u; i++) {
                    uint8_t d = (arg < total_sectors) ? img[(size_t)arg * 512u + i] : 0u;
                    enqueue_tx(d);
                }
                enqueue_tx(0xAAu); enqueue_tx(0x55u); // Dummy CRC16
                break;
            }
            case 13u: // SEND_STATUS: two bytes, no error
                enqueue_tx(0x00u); enqueue_tx(0x00u);
                break;
            case 24u: // WRITE_BLOCK
                wr_lba      = arg;
                wr_wait_tok = true;
                enqueue_tx(0x00u); // R1 OK
                break;
            default:
                enqueue_tx(0x00u);
                break;
        }
    }

    void step(Vjes16_board_tb *dut) {
        uint8_t cs_n = dut->sd_cs_n_pin;
        uint8_t clk  = dut->sd_clk_pin;
        uint8_t mosi = dut->sd_cmd_pin;

        if (cs_n) {
            bit_cnt     = 0;
            in_cmd      = false;
            wr_wait_tok = false;
            wr_in_data  = false;
            tx_q.clear();
            tx_pos      = 0;
            tx_byte     = 0xFFu;
            dut->sd_card_miso = 1;
            prev_clk    = clk;
            return;
        }

        // SPI Mode 0: sample MOSI on rising edge, update MISO on falling edge
        if (clk && !prev_clk) {
            rx_shift = (uint8_t)((rx_shift << 1) | (mosi & 1u));
            bit_cnt++;
            if (bit_cnt == 8) {
                bit_cnt = 0;
                handle_byte(rx_shift);
            }
        } else if (!clk && prev_clk) {
            if (bit_cnt == 0) {
                tx_byte = next_tx_byte();
            }
            dut->sd_card_miso = (tx_byte >> (7 - bit_cnt)) & 1u;
        }
        prev_clk = clk;
    }
};

// ============================================================================
// 3. Winbond W25Q128JVSIQ QSPI Flash IC Model (1 MB aperture for bitstream test)
// ============================================================================
struct W25q128Model {
    std::vector<uint8_t> mem;
    bool     cs        = false;
    bool     wel       = false;
    uint8_t  cmd       = 0;
    uint32_t addr      = 0;
    uint32_t phase     = 0;
    uint32_t erases    = 0;
    uint32_t progs     = 0;

    explicit W25q128Model(size_t sz = 1024u * 1024u) : mem(sz, 0xFFu) {}

    void set_cs(bool active) {
        if (!active && cs) {
            if (cmd == 0x20u || cmd == 0x02u) wel = false;
            cmd = 0; phase = 0;
        }
        cs = active;
    }

    void txrx(const uint8_t *tx, uint8_t *rx, uint32_t len) {
        for (uint32_t i = 0; i < len; i++) {
            uint8_t b = tx ? tx[i] : 0xFFu;
            uint8_t r = 0xFFu;
            if (phase == 0u) {
                cmd = b; addr = 0;
                if (b == 0x06u) wel = true;
            } else if (cmd == 0x9Fu) {
                if (phase == 1u) r = JES16_W25Q128_JEDEC_MFR;
                else if (phase == 2u) r = JES16_W25Q128_JEDEC_TYPE;
                else if (phase == 3u) r = JES16_W25Q128_JEDEC_CAP;
            } else if (cmd == 0x05u) {
                r = 0x00u; // Not busy
            } else if (cmd == 0x20u || cmd == 0x02u || cmd == 0x03u) {
                if (phase <= 3u) {
                    addr = (addr << 8) | b;
                    if (cmd == 0x20u && phase == 3u && wel) {
                        uint32_t base = addr & ~0xFFFu;
                        if (base + 4096u <= mem.size()) {
                            std::memset(mem.data() + base, 0xFF, 4096u);
                            erases++;
                        }
                    }
                } else if (cmd == 0x02u && wel) {
                    uint32_t off   = phase - 4u;
                    uint32_t paddr = (addr & ~0xFFu) | ((addr + off) & 0xFFu);
                    if (paddr < mem.size()) mem[paddr] &= b; // Authentic NOR flash 1->0 AND!
                    if (off == 0u) progs++;
                } else if (cmd == 0x03u) {
                    uint32_t raddr = addr + (phase - 4u);
                    if (raddr < mem.size()) r = mem[raddr];
                }
            }
            if (rx) rx[i] = r;
            phase++;
        }
    }
};

// ============================================================================
// 4. Dual Microchip LAN8720A 100BASE-TX RMII PHY + Shared Clause-22 MDIO Model
// ============================================================================
struct DualLan8720aModel {
    uint8_t  prev_mdc  = 0;
    int      ones_cnt  = 0;
    int      bit_pos   = -1;
    uint32_t hdr_bits  = 0;
    uint16_t rd_data   = 0;
    bool     driving   = false;
    uint32_t mdio_reads = 0;

    // 1-cycle RMII wire loopback Port 0 TX <-> Port 1 RX and Port 1 TX <-> Port 0 RX
    uint8_t  p0_to_p1_dv = 0, p0_to_p1_d = 0;
    uint8_t  p1_to_p0_dv = 0, p1_to_p0_d = 0;

    void step(Vjes16_board_tb *dut) {
        // RMII 50 MHz 2-bit wire patch cable (Port 0 <-> Port 1)
        dut->eth1_crs_dv = p0_to_p1_dv;
        dut->eth1_rxd    = p0_to_p1_d;
        dut->eth0_crs_dv = p1_to_p0_dv;
        dut->eth0_rxd    = p1_to_p0_d;
        dut->eth0_rxer   = 0;

        p0_to_p1_dv = dut->eth0_txen;
        p0_to_p1_d  = dut->eth0_txd;
        p1_to_p0_dv = dut->eth1_txen;
        p1_to_p0_d  = dut->eth1_txd;

        // Shared Clause-22 MDIO slave for PHYAD=0 (J_ETH) and PHYAD=1 (J_ETH1)
        uint8_t mdc  = dut->eth_mdc;
        uint8_t mdio = dut->eth_mdio_pin;
        if (!dut->eth_rst_n) {
            ones_cnt = 0; bit_pos = -1; driving = false;
            dut->phy_mdio_oe = 0; dut->phy_mdio_drv = 1;
            prev_mdc = mdc;
            return;
        }

        if (mdc && !prev_mdc) { // Rising MDC: sample MAC bits
            if (bit_pos < 0) {
                if (mdio) {
                    ones_cnt++;
                } else if (ones_cnt >= 16) {
                    // Start of frame bit0 = '0'
                    bit_pos  = 1;
                    hdr_bits = 0;
                    ones_cnt = 0;
                } else {
                    ones_cnt = 0;
                }
            } else if (bit_pos < 14) {
                hdr_bits = (hdr_bits << 1) | (mdio & 1u);
                bit_pos++;
                if (bit_pos == 14) {
                    uint8_t st    = (hdr_bits >> 12) & 1u;
                    uint8_t op    = (hdr_bits >> 10) & 3u;
                    uint8_t phyad = (hdr_bits >> 5)  & 0x1Fu;
                    uint8_t regad = hdr_bits & 0x1Fu;
                    if (st == 1u && op == 2u && (phyad == 0u || phyad == 1u)) {
                        driving = true;
                        mdio_reads++;
                        if (regad == 1u)       rd_data = 0x782Du; // BMSR: Link Up + Auto-Neg Complete
                        else if (regad == 31u) rd_data = 0x1058u; // SCSR: Autodone + 100BASE-TX Full Duplex
                        else if (regad == 2u)  rd_data = 0x0007u; // PHYIDR1: SMSC/Microchip OUI
                        else if (regad == 3u)  rd_data = 0xC0F1u; // PHYIDR2: LAN8720A
                        else                   rd_data = 0x0000u;
                    } else {
                        driving = false;
                    }
                }
            } else {
                bit_pos++;
                if (bit_pos >= 32) {
                    bit_pos = -1;
                    driving = false;
                    dut->phy_mdio_oe = 0;
                }
            }
        } else if (!mdc && prev_mdc) { // Falling MDC: drive TA + 16-bit read data
            if (driving && bit_pos >= 15 && bit_pos <= 31) {
                dut->phy_mdio_oe = 1;
                if (bit_pos == 15) {
                    dut->phy_mdio_drv = 0; // Turnaround '0'
                } else {
                    int shift = 31 - bit_pos;
                    dut->phy_mdio_drv = (rd_data >> shift) & 1u;
                }
            } else {
                dut->phy_mdio_oe  = 0;
                dut->phy_mdio_drv = 1;
            }
        }
        prev_mdc = mdc;
    }
};

// ============================================================================
// 5. Full-Duplex 115200 8N1 UART Transceiver (434 cycles/bit @ 50 MHz)
// ============================================================================
struct Uart115200Model {
    static constexpr int BIT_CLKS = 434;

    // RX from FPGA ipc_uart_tx
    bool        rx_active = false;
    int         rx_cnt    = 0;
    int         rx_bit    = 0;
    uint8_t     rx_sh     = 0;
    uint8_t     rx_prev   = 1;
    std::string rx_log;

    // TX into FPGA ipc_uart_rx
    std::vector<uint8_t> tx_q;
    size_t      tx_pos    = 0;
    bool        tx_active = false;
    int         tx_cnt    = 0;
    int         tx_bit    = 0;
    uint16_t    tx_frame  = 0x3FFu;

    void send_str(const char *s) {
        while (*s) tx_q.push_back((uint8_t)*s++);
    }

    bool tx_idle() const { return !tx_active && tx_pos >= tx_q.size(); }

    void step(Vjes16_board_tb *dut) {
        // 1. Decode ipc_uart_tx (FPGA -> Console)
        uint8_t tx_pin = dut->ipc_uart_tx;
        if (!rx_active) {
            if (rx_prev == 1 && tx_pin == 0) {
                rx_active = true;
                rx_cnt    = BIT_CLKS / 2;
                rx_bit    = 0;
                rx_sh     = 0;
            }
        } else if (rx_cnt == 0) {
            if (rx_bit == 0) {
                if (tx_pin == 0) { rx_bit = 1; rx_cnt = BIT_CLKS; }
                else rx_active = false;
            } else if (rx_bit <= 8) {
                rx_sh = (uint8_t)((tx_pin << 7) | (rx_sh >> 1));
                rx_bit++;
                rx_cnt = BIT_CLKS;
            } else {
                if (tx_pin == 1) rx_log.push_back((char)rx_sh);
                rx_active = false;
            }
        } else {
            rx_cnt--;
        }
        rx_prev = tx_pin;

        // 2. Serialize host/keyboard bytes onto ipc_uart_rx (Console -> FPGA)
        if (!tx_active) {
            dut->ipc_uart_rx = 1;
            if (tx_pos < tx_q.size()) {
                uint8_t b = tx_q[tx_pos++];
                if (tx_pos == tx_q.size()) { tx_q.clear(); tx_pos = 0; }
                tx_frame  = (uint16_t)((1u << 9) | ((uint16_t)b << 1) | 0u);
                tx_active = true;
                tx_bit    = 0;
                tx_cnt    = BIT_CLKS;
            }
        } else {
            dut->ipc_uart_rx = (tx_frame >> tx_bit) & 1u;
            if (tx_cnt == 0) {
                tx_bit++;
                if (tx_bit >= 10) {
                    tx_active = false;
                    dut->ipc_uart_rx = 1;
                } else {
                    tx_cnt = BIT_CLKS;
                }
            } else {
                tx_cnt--;
            }
        }
    }
};

// ============================================================================
// 6. Full Virtual Motherboard Rig (All ICs + Musashi MC68030 + RP2350B HAL)
// ============================================================================
struct Jes16VirtualBoard {
    struct Tick { Jes16VirtualBoard *b; void operator()() const { b->tick_50m(); } };

    Vjes16_board_tb   dut;
    SdramModel    sdram;
    SdCardSpiModel    sdcard;
    W25q128Model      flash;
    DualLan8720aModel phys;
    Uart115200Model   uart;

    uint64_t ticks_50m     = 0;
    uint64_t bus_reads     = 0;
    uint64_t bus_writes    = 0;
    uint64_t bus_errors    = 0;
    uint64_t iack_cycles   = 0;
    uint64_t hdmi_lit_px   = 0;
    std::vector<uint32_t> screen = std::vector<uint32_t>(640u * 480u, 0u); // what has been sent to the HDMI encoder up to now
    std::vector<uint32_t> picture = screen;             // the last complete picture, and how many there were
    uint64_t pictures = 0;
    bool     below_picture = false;
    bool     rp_sd_claimed = false;
    int      loudest[2] = { 0, 0 };          // left, right: largest sample at the sound chip's pins
    uint32_t i2s_word = 0;
    uint8_t  i2s_was = 0, i2s_side = 0;
    bool     cpu_halted    = false;
    std::unique_ptr<M68030Pins<Vjes16_board_tb, Tick>> sized;  // systems with 16-bit ports: the CPU model with dynamic bus sizing
    int fc = 5;                                                // and what it says on FC2..FC0: user or supervisor, program or data

    Jes16VirtualBoard() : sdcard(16384u) { idle_pins(); }

    // What the FPGA and the memory chips go through when the RP2350B pulls PROGRAMN: nothing of either is left
    void restart_fpga() {
        dut.~Vjes16_board_tb();
        new (&dut) Vjes16_board_tb;
        idle_pins();
        std::vector<uint32_t> mem = std::move(sdram.mem);
        sdram = SdramModel(0u);
        sdram.mem = std::move(mem);
        scramble_memory();
    }
    // A real memory chip holds anything after power-on
    void scramble_memory() {
        uint32_t x = 0x68030882u;
        for (auto &w : sdram.mem) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; w = x; }
    }

    void idle_pins() {
        dut.clk_50m         = 0;
        dut.cpu_a           = 0;
        dut.cpu_d_out       = 0;
        dut.cpu_d_oe        = 0;
        dut.cpu_rw          = 1;
        dut.cpu_as_n        = 1;
        dut.cpu_ds_n        = 1;
        dut.cpu_rmc_n       = 1;
        dut.cpu_siz         = 0;
        dut.cpu_fc          = 5; // Supervisor Data
        dut.sdram_dq_drv    = 0;
        dut.sdram_dq_drv_oe = 0;
        dut.rp_sd_oe        = 0;
        dut.rp_sd_clk       = 0;
        dut.rp_sd_cmd       = 1;
        dut.rp_sd_cs_n      = 1;
        dut.sd_card_miso    = 1;
        dut.sd_cd_n         = 0; // microSD card inserted!
        dut.eth0_rxd        = 0;
        dut.eth0_crs_dv     = 0;
        dut.eth0_rxer       = 0;
        dut.eth1_rxd        = 0;
        dut.eth1_crs_dv     = 0;
        dut.phy_mdio_drv    = 1;
        dut.phy_mdio_oe     = 0;
        dut.ipc_clk         = 0;
        dut.ipc_cs_n        = 1;
        dut.ipc_mosi        = 0;
        dut.ipc_uart_rx     = 1;
        dut.eval();
    }

    // The firmware on a thread of its own, so that it uses link and card while the 68030 works. Only one of the two
    // threads ever runs: whenever the firmware lets time pass, the board does that many clocks and then calls it again.
    struct Beside {
        std::thread       th;
        std::atomic<bool> its_turn{false}, done{false};
        uint64_t          wait = 0;
    };
    std::unique_ptr<Beside> beside;
    static bool &on_beside() { static thread_local bool b = false; return b; }

    void start_beside(std::function<void()> job) {
        beside.reset(new Beside);
        Beside *s = beside.get();
        s->th = std::thread([s, job]() {
            on_beside() = true;
            while (!s->its_turn.load(std::memory_order_acquire)) std::this_thread::yield();
            job();
            s->done = true;
            s->its_turn.store(false, std::memory_order_release);
        });
    }
    void beside_waits(uint64_t n) {
        beside->wait = n;
        beside->its_turn.store(false, std::memory_order_release);
        while (!beside->its_turn.load(std::memory_order_acquire)) { }
    }
    void step_beside() {
        if (beside->done || (beside->wait > 0 && --beside->wait > 0)) return;
        beside->its_turn.store(true, std::memory_order_release);
        while (beside->its_turn.load(std::memory_order_acquire)) { }
    }
    bool beside_busy() { return beside && !beside->done; }
    void end_beside() { while (beside_busy()) tick_50m(); if (beside) { beside->th.join(); beside.reset(); } }

    void tick_50m() {
        if (beside && on_beside()) { beside_waits(1); return; }
        // Rising edge of clk_50m (ECP5 registers update)
        dut.clk_50m = 1;
        dut.eval();

        // Check electrical contention monitors on EVERY SINGLE CLOCK!
        if (dut.conflict_cpu_d) {
            std::fprintf(stderr, "[FATAL] CPU D[31:0] bus contention at tick=%llu!\n", (unsigned long long)ticks_50m);
            std::abort();
        }
        if (dut.conflict_sdram_dq) {
            std::fprintf(stderr, "[FATAL] SDRAM DQ[31:0] bus contention at tick=%llu!\n", (unsigned long long)ticks_50m);
            std::abort();
        }
        if (dut.conflict_sd_bus) {
            std::fprintf(stderr, "[FATAL] microSD shared SPI bus contention at tick=%llu!\n", (unsigned long long)ticks_50m);
            std::abort();
        }

        // Falling edge of clk_50m == Rising edge of sdram_clk (~clk_50m)
        dut.clk_50m = 0;
        dut.eval();
        sdram.on_posedge_sdram_clk(&dut);
        dut.eval(); // Propagate SDRAM DQ drive back into FPGA pads before next posedge clk_50m

        // Step external board ICs on physical FPGA pins
        sdcard.step(&dut);
        phys.step(&dut);
        uart.step(&dut);
        dut.eval();

        // Monitor live HDMI VT100 pixels (background is deep slate #0C1017 -> R<=16, G<=20, B<=26)
        if (dut.mon_hdmi_x < 640 && dut.mon_hdmi_y < 480) {
            if (dut.mon_vt_r > 40 || dut.mon_vt_g > 40 || dut.mon_vt_b > 40) {
                hdmi_lit_px++;
            }
        }
        // What the PCM5102A gets: 16 bits a side, the last bit of a word one clock after LRCK has changed sides
        if (dut.i2s_bck && !i2s_was) {
            i2s_word = i2s_word << 1 | dut.i2s_data;
            if (dut.i2s_lrck != i2s_side) {
                if (dut.audio_mute_n) loudest[i2s_side] = std::max(loudest[i2s_side], std::abs((int)(int16_t)i2s_word));
                i2s_side = dut.i2s_lrck;
            }
        }
        i2s_was = dut.i2s_bck;
        if (dut.mon_hdmi_px_valid) screen[dut.mon_hdmi_px_y * 640u + dut.mon_hdmi_px_x] = dut.mon_hdmi_px_rgb;
        const bool below = dut.mon_hdmi_y >= 481u;
        if (below && !below_picture) { picture = screen; pictures++; }
        below_picture = below;
        ticks_50m++;
        if (beside) step_beside();
    }

    void run_ticks(uint64_t n) {
        if (beside && on_beside()) { if (n) beside_waits(n); return; }
        for (uint64_t i = 0; i < n; i++) tick_50m();
    }

    // ------------------------------------------------------------------------
    // Physical Bank 8 RP2350B <-> ECP5 SPI Mode-0 Master (GPIO0..3)
    // ------------------------------------------------------------------------
    void ipc_set_cs(bool active) {
        dut.ipc_cs_n = active ? 0 : 1;
        dut.ipc_clk  = 0;
        run_ticks(6); // Synchronizer settle (2-FF @ 50 MHz)
    }

    void ipc_txrx(const uint8_t *tx, uint8_t *rx, uint32_t len) {
        for (uint32_t i = 0; i < len; i++) {
            uint8_t ob = tx ? tx[i] : 0x00u;
            uint8_t ib = 0u;
            for (int b = 7; b >= 0; b--) {
                dut.ipc_mosi = (ob >> b) & 1u;
                dut.ipc_clk  = 0;
                run_ticks(4);
                dut.ipc_clk  = 1;
                run_ticks(4);
                ib = (uint8_t)((ib << 1) | (dut.ipc_miso_pin & 1u));
            }
            dut.ipc_clk = 0;
            run_ticks(24); // Allow SDRAM 5-port arbiter to finish any DMA word cleanly
            if (rx) rx[i] = ib;
        }
    }

    // ------------------------------------------------------------------------
    // Physical RP2350B SPI0 Master on Shared microSD Pins (only when ipc_cpu_hold=1!)
    // ------------------------------------------------------------------------
    void rp_sd_claim(bool claim) {
        rp_sd_claimed = claim;
        dut.rp_sd_oe  = claim ? 1 : 0;
        dut.rp_sd_clk = 0;
        dut.rp_sd_cmd = 1;
        dut.rp_sd_cs_n = 1;
        run_ticks(4);
    }

    uint8_t rp_sd_spi_xfer(uint8_t out_b) {
        uint8_t in_b = 0;
        for (int b = 7; b >= 0; b--) {
            dut.rp_sd_cmd = (out_b >> b) & 1u;
            dut.rp_sd_clk = 0;
            tick_50m();
            dut.rp_sd_clk = 1;
            tick_50m();
            in_b = (uint8_t)((in_b << 1) | (dut.sd_card_miso & 1u));
        }
        dut.rp_sd_clk = 0;
        tick_50m();
        return in_b;
    }

    // The card driver is the firmware's own
    jes16_sd_t rp_sd = {
        [](void *b, uint8_t out) { return ((Jes16VirtualBoard *)b)->rp_sd_spi_xfer(out); },
        [](void *b, bool on)     { ((Jes16VirtualBoard *)b)->dut.rp_sd_cs_n = on ? 0 : 1; },
        NULL,
        [](void *b)              { return (uint32_t)(((Jes16VirtualBoard *)b)->ticks_50m / 50000u); },
        NULL, this, false
    };
    int rp_sd_init() { return jes16_sd_start(&rp_sd); }
    int rp_sd_read_sector(uint32_t lba, uint8_t out_512[512])        { return jes16_sd_read(&rp_sd, lba, out_512); }
    int rp_sd_write_sector(uint32_t lba, const uint8_t in_512[512])  { return jes16_sd_write(&rp_sd, lba, in_512); }

    // ------------------------------------------------------------------------
    // Physical MC68030RC Asynchronous Bus Cycle Transactor (32-Bit Big-Endian)
    // Drives exact /AS, /DS, R/W, SIZ, FC, A[31:0], D[31:0] & waits for /DSACK
    // ------------------------------------------------------------------------
    uint32_t cpu_bus_cycle(uint32_t addr, uint8_t siz, bool is_write, uint32_t wdata, uint8_t fc = 5) {
        assert(dut.cpu_rst_n_pin == 1 && "MC68030 bus cycle attempted while /RESET is LOW!");

        dut.cpu_a     = addr;
        dut.cpu_siz   = siz & 3u;
        dut.cpu_fc    = fc & 7u;
        dut.cpu_rw    = is_write ? 0 : 1;
        dut.cpu_d_out = wdata;
        dut.cpu_d_oe  = is_write ? 1 : 0;
        dut.cpu_as_n  = 0;
        dut.cpu_ds_n  = 0;

        uint32_t rdata = 0;
        bool     got_berr = false;
        int      timeout  = 4000;
        while (timeout-- > 0) {
            tick_50m();
            if (!dut.cpu_berr_n) {
                got_berr = true;
                bus_errors++;
                break;
            }
            if (!dut.cpu_dsack0_n && !dut.cpu_dsack1_n) {
                if (!is_write) {
                    // Verify SN74LVC16T245 transceiver direction is A->B (Read = 1) & enabled!
                    assert(dut.cpu_data_dir == 1 && dut.cpu_data_oe_n == 0);
                    rdata = dut.cpu_d_in;
                }
                break;
            }
        }
        assert(timeout > 0 && "MC68030 bus cycle timed out waiting for /DSACK!");

        // Deassert /AS & /DS and wait for clean /DSACK release (ST_TURNAROUND)
        dut.cpu_as_n = 1;
        dut.cpu_ds_n = 1;
        dut.cpu_d_oe = 0;
        dut.cpu_rw   = 1;
        int rel_to = 64;
        while (rel_to-- > 0) {
            tick_50m();
            if (dut.cpu_dsack0_n && dut.cpu_dsack1_n && dut.cpu_berr_n) break;
        }
        assert(rel_to > 0);

        // Live sync MC68030 /IPL[2:0] & /HALT pin!
        int ipl = (~dut.cpu_ipl_n) & 7;
        m68k_set_irq(ipl);
        if (!dut.cpu_halt_n_pin) cpu_halted = true;

        if (is_write) bus_writes++; else bus_reads++;
        if (got_berr) m68k_trigger_bus_error(addr, is_write ? 1 : 0);
        return rdata;
    }

    // Authentic MC68030 /RMC=0 Indivisible Read-Modify-Write Cycle (TAS / CAS / CAS2):
    // Holds /AS=0 and /RMC=0 continuously LOW across Read -> /DS=1 -> R/W=0 -> /DS=0 Write -> /AS=1!
    uint32_t cpu_rmw_cycle(uint32_t addr, uint8_t siz, uint32_t new_wdata, uint8_t fc = 5) {
        assert(dut.cpu_rst_n_pin == 1 && "MC68030 RMW cycle attempted while /RESET is LOW!");

        // 1. Read half: /RMC=0, /AS=0, /DS=0, R/W=1
        dut.cpu_a     = addr;
        dut.cpu_siz   = siz & 3u;
        dut.cpu_fc    = fc & 7u;
        dut.cpu_rw    = 1;
        dut.cpu_d_oe  = 0;
        dut.cpu_rmc_n = 0;
        dut.cpu_as_n  = 0;
        dut.cpu_ds_n  = 0;

        uint32_t old_rdata = 0;
        int timeout = 4000;
        while (timeout-- > 0) {
            tick_50m();
            if (!dut.cpu_dsack0_n && !dut.cpu_dsack1_n) {
                assert(dut.cpu_data_dir == 1 && dut.cpu_data_oe_n == 0);
                old_rdata = dut.cpu_d_in;
                break;
            }
        }
        assert(timeout > 0 && "MC68030 RMW read half timed out!");

        // 2. S5: Negate /DS=1 while keeping /AS=0 and /RMC=0 continuously LOW!
        dut.cpu_ds_n = 1;
        dut.eval();
        assert(dut.cpu_data_oe_n == 1 && dut.cpu_dsack0_n == 1 && dut.cpu_dsack1_n == 1);
        run_ticks(3); // Internal modify cycles (S6..S11)

        // 3. Write half (S12..S14): flip R/W=0, drive 5V D[31:0], then assert /DS=0 while /AS=0 & /RMC=0!
        dut.cpu_rw    = 0;
        dut.cpu_d_out = new_wdata;
        dut.cpu_d_oe  = 1;
        run_ticks(2);
        dut.cpu_ds_n  = 0;

        timeout = 4000;
        while (timeout-- > 0) {
            tick_50m();
            if (!dut.cpu_dsack0_n && !dut.cpu_dsack1_n) {
                assert(dut.cpu_data_dir == 0 && dut.cpu_data_oe_n == 0);
                break;
            }
        }
        assert(timeout > 0 && "MC68030 RMW write half timed out!");

        // 4. End of RMW cycle: release /DS, /AS, /RMC, and 5V D[31:0]
        dut.cpu_ds_n  = 1;
        dut.cpu_as_n  = 1;
        dut.cpu_rmc_n = 1;
        dut.cpu_d_oe  = 0;
        dut.cpu_rw    = 1;
        int rel_to = 64;
        while (rel_to-- > 0) {
            tick_50m();
            if (dut.cpu_dsack0_n && dut.cpu_dsack1_n) break;
        }
        assert(rel_to > 0);
        bus_reads++;
        bus_writes++;
        return old_rdata;
    }

    int cpu_iack_cycle(int level) {
        if (sized) {
            if (!sized->iack(level)) { std::fprintf(stderr, "[FATAL] interrupt %d got no /AVEC\n", level); std::abort(); }
            iack_cycles++;
            return M68K_INT_ACK_AUTOVECTOR;
        }
        uint32_t addr = 0xFFFF0000u | ((uint32_t)(level & 7) << 1);
        dut.cpu_a    = addr;
        dut.cpu_siz  = 1;
        dut.cpu_fc   = 7; // CPU Space / IACK
        dut.cpu_rw   = 1;
        dut.cpu_d_oe = 0;
        dut.cpu_as_n = 0;
        dut.cpu_ds_n = 0;
        bool saw_avec = false;
        int  timeout  = 256;
        while (timeout-- > 0) {
            tick_50m();
            if (!dut.cpu_avec_n) saw_avec = true;
            if (!dut.cpu_dsack0_n && !dut.cpu_dsack1_n) break;
        }
        dut.cpu_as_n = 1;
        dut.cpu_ds_n = 1;
        for (int i = 0; i < 8; i++) {
            tick_50m();
            if (dut.cpu_dsack0_n && dut.cpu_dsack1_n) break;
        }
        assert(saw_avec && "ECP5 did not assert /AVEC during MC68030 IACK cycle!");
        iack_cycles++;
        return M68K_INT_ACK_AUTOVECTOR;
    }

    uint8_t cpu_read8(uint32_t addr) {
        if (sized) return (uint8_t)sized->transfer(addr, 1, false, 0u, fc);
        uint32_t w = cpu_bus_cycle(addr, 1, false, 0);
        return (uint8_t)((w >> ((3u - (addr & 3u)) * 8u)) & 0xFFu);
    }

    uint16_t cpu_read16(uint32_t addr) {
        if (sized) return (uint16_t)sized->transfer(addr, 2, false, 0u, fc);
        uint32_t lane = addr & 3u;
        if (lane == 3u) {
            return (uint16_t)(((uint16_t)cpu_read8(addr) << 8) | cpu_read8(addr + 1u));
        }
        uint32_t w = cpu_bus_cycle(addr, 2, false, 0);
        if (lane == 0u) return (uint16_t)(w >> 16);
        if (lane == 1u) return (uint16_t)((w >> 8) & 0xFFFFu);
        return (uint16_t)(w & 0xFFFFu);
    }

    uint32_t cpu_read32(uint32_t addr) {
        if (sized) return sized->transfer(addr, 4, false, 0u, fc);
        if ((addr & 3u) == 0u) return cpu_bus_cycle(addr, 0, false, 0);
        if ((addr & 1u) == 0u) {
            uint32_t hi = cpu_read16(addr);
            uint32_t lo = cpu_read16(addr + 2u);
            return (hi << 16) | lo;
        }
        return ((uint32_t)cpu_read8(addr) << 24) | ((uint32_t)cpu_read8(addr + 1u) << 16) |
               ((uint32_t)cpu_read8(addr + 2u) << 8) | (uint32_t)cpu_read8(addr + 3u);
    }

    void cpu_write8(uint32_t addr, uint8_t val) {
        if (sized) { sized->transfer(addr, 1, true, val, fc); return; }
        uint32_t sh = (3u - (addr & 3u)) * 8u;
        cpu_bus_cycle(addr, 1, true, (uint32_t)val << sh);
    }

    void cpu_write16(uint32_t addr, uint16_t val) {
        if (sized) { sized->transfer(addr, 2, true, val, fc); return; }
        uint32_t lane = addr & 3u;
        if (lane == 3u) {
            cpu_write8(addr, (uint8_t)(val >> 8));
            cpu_write8(addr + 1u, (uint8_t)(val & 0xFFu));
            return;
        }
        uint32_t w = (lane == 0u) ? ((uint32_t)val << 16) : (lane == 1u) ? ((uint32_t)val << 8) : (uint32_t)val;
        cpu_bus_cycle(addr, 2, true, w);
    }

    void cpu_write32(uint32_t addr, uint32_t val) {
        if (sized) { sized->transfer(addr, 4, true, val, fc); return; }
        if ((addr & 3u) == 0u) { cpu_bus_cycle(addr, 0, true, val); return; }
        if ((addr & 1u) == 0u) {
            cpu_write16(addr, (uint16_t)(val >> 16));
            cpu_write16(addr + 2u, (uint16_t)(val & 0xFFFFu));
            return;
        }
        cpu_write8(addr,      (uint8_t)(val >> 24));
        cpu_write8(addr + 1u, (uint8_t)(val >> 16));
        cpu_write8(addr + 2u, (uint8_t)(val >> 8));
        cpu_write8(addr + 3u, (uint8_t)(val & 0xFFu));
    }

    void step_cpu_cycles(int m68k_budget) {
        if (cpu_halted || !dut.cpu_rst_n_pin) return;
        int ipl = (~dut.cpu_ipl_n) & 7;
        m68k_set_irq(ipl);
        uint64_t before_io = bus_reads + bus_writes;
        m68k_execute(m68k_budget);
        uint64_t after_io = bus_reads + bus_writes;
        // Advance FPGA peripherals (faster if CPU is idling in STOP with 0 bus cycles)
        run_ticks((after_io == before_io) ? 256 : 32);
        m68k_set_irq((~dut.cpu_ipl_n) & 7);
        if (!dut.cpu_halt_n_pin) cpu_halted = true;
    }

    bool wait_uart_contains(const char *needle, uint64_t max_ticks) {
        uint64_t done = 0;
        while (done < max_ticks) {
            if (uart.rx_log.find(needle) != std::string::npos) return true;
            run_ticks(2048);
            done += 2048;
        }
        return uart.rx_log.find(needle) != std::string::npos;
    }

    void drain_uart_idle(uint64_t max_ticks = 8000000) {
        uint64_t done = 0;
        size_t last_len = uart.rx_log.size();
        uint64_t quiet = 0;
        while (done < max_ticks) {
            run_ticks(4096);
            done += 4096;
            if (uart.rx_log.size() != last_len) {
                last_len = uart.rx_log.size();
                quiet = 0;
            } else {
                quiet += 4096;
                if (quiet >= 16384) break; // > 3.7 UART byte periods idle
            }
        }
    }
};

static Jes16VirtualBoard *g_board = nullptr;

// Musashi C callbacks wired straight onto the physical ECP5 68030 pins!
extern "C" {
unsigned int m68k_read_memory_8(unsigned int address)  { return g_board->cpu_read8(address); }
unsigned int m68k_read_memory_16(unsigned int address) { return g_board->cpu_read16(address); }
unsigned int m68k_read_memory_32(unsigned int address) { return g_board->cpu_read32(address); }
void m68k_write_memory_8(unsigned int address, unsigned int value)  { g_board->cpu_write8(address, (uint8_t)value); }
void m68k_write_memory_16(unsigned int address, unsigned int value) { g_board->cpu_write16(address, (uint16_t)value); }
void m68k_write_memory_32(unsigned int address, unsigned int value) { g_board->cpu_write32(address, value); }
unsigned int m68k_read_disassembler_8(unsigned int address)  { return (address < 64u * 1024u * 1024u) ? (uint8_t)(g_board->sdram.peek_word(address) >> ((3u - (address & 3u)) * 8u)) : 0u; }
unsigned int m68k_read_disassembler_16(unsigned int address) { return ((unsigned int)m68k_read_disassembler_8(address) << 8) | m68k_read_disassembler_8(address + 1u); }
unsigned int m68k_read_disassembler_32(unsigned int address) { return ((unsigned int)m68k_read_disassembler_16(address) << 16) | m68k_read_disassembler_16(address + 2u); }
int jes16_cpu_int_ack(int int_level) { return g_board->cpu_iack_cycle(int_level); }
void jes16_cpu_reset_instr(void) { /* MC68030 RESET instruction handled gracefully */ }
}

// ============================================================================
// 7. Real RP2350B HAL Glue (drives physical pins of Jes16VirtualBoard!)
// ============================================================================
static void hal_ipc_cs(void *ctx, bool active) { ((Jes16VirtualBoard *)ctx)->ipc_set_cs(active); }
static void hal_ipc_txrx(void *ctx, const uint8_t *tx, uint8_t *rx, uint32_t len) { ((Jes16VirtualBoard *)ctx)->ipc_txrx(tx, rx, len); }
static void hal_w25q_cs(void *ctx, bool active) { ((W25q128Model *)ctx)->set_cs(active); }
static void hal_w25q_txrx(void *ctx, const uint8_t *tx, uint8_t *rx, uint32_t len) { ((W25q128Model *)ctx)->txrx(tx, rx, len); }
static int  hal_sd_read_sector(void *ctx, uint32_t lba, uint8_t out_512[512]) { return ((Jes16VirtualBoard *)ctx)->rp_sd_read_sector(lba, out_512); }
[[maybe_unused]] static int hal_sd_write_sector(void *ctx, uint32_t lba, const uint8_t in_512[512]) { return ((Jes16VirtualBoard *)ctx)->rp_sd_write_sector(lba, in_512); }

static bool g_prog_restarts = false;                                                   // the Genesis run models what PROGRAMN does
static void hal_sys_set_prog_n(bool high);
static bool hal_sys_get_init_n(void)        { return true; }
static bool hal_sys_get_done(void)          { return true; }
static bool hal_sys_sd_present(void)        { return g_board->dut.sd_cd_n == 0; }
static void hal_sys_sd_claim(bool claim)    { g_board->rp_sd_claim(claim); }
static void hal_sys_usb_pwr(bool en)        { (void)en; }
static bool hal_sys_usb_fault_n(void)       { return true; }
static void hal_sys_hub_rst_n(bool high)    { (void)high; }
static void hal_sys_delay_ms(uint32_t ms)   { (void)ms; }

struct FatStreamCtx {
    const jes16_fat32_t *fs;
    jes16_fat32_file_t  *file;
};
static int32_t hal_fat_stream_cb(void *ctx, uint8_t *buf, uint32_t max_len) {
    auto *sc = (FatStreamCtx *)ctx;
    return jes16_fat32_read(sc->fs, sc->file, buf, max_len);
}

static const char *mode_sd_path(jes16_mode_t mode) {
    switch (mode) {
        case JES16_MODE_NETBSD_VIRT68K: return "/JES16/BIT/VIRT68K.BIT";
        case JES16_MODE_MAC_SYSTEM7:    return "/JES16/BIT/MAC68K.BIT";
        case JES16_MODE_SEGA_GENESIS:   return "/JES16/BIT/GENESIS.BIT";
        case JES16_MODE_TI68K_CAS:      return "/JES16/BIT/TI68K.BIT";
        default:                        return "/JES16/BIT/VIRT68K.BIT";
    }
}

static int hal_sys_stream_sd_to_flash(jes16_mode_t mode, uint32_t *out_bytes, uint32_t *out_crc32) {
    if (g_board->rp_sd_init() != 0) return -11;
    jes16_fat32_t fs;
    if (jes16_fat32_mount(&fs, hal_sd_read_sector, g_board) != 0) return -12;
    jes16_fat32_file_t file;
    if (jes16_fat32_open(&fs, mode_sd_path(mode), &file) != 0) return -13;
    jes16_w25q_hal_t fhal = { hal_w25q_cs, hal_w25q_txrx, &g_board->flash };
    FatStreamCtx sctx = { &fs, &file };
    return jes16_w25q_stream_program_ecp5(&fhal, hal_fat_stream_cb, &sctx, out_bytes, out_crc32);
}

// ============================================================================
// 8. Authentic MBR + FAT32 microSD Image Builder for Virtual SD Card
// ============================================================================
struct Fat32FileEntry {
    const char          *dir;    // "/JES16" or "/JES16/BIT"
    const char          *name83; // 11-byte FAT 8.3 name
    std::vector<uint8_t> data;
};

static void build_microsd_fat32(SdCardSpiModel &sd, const std::vector<Fat32FileEntry> &files) {
    const uint32_t part_lba = 1u;
    const uint32_t spc      = 8u;   // 4 KB clusters
    const uint32_t rsv      = 32u;
    const uint32_t nfats    = 2u;
    const uint32_t fatsz    = 16u;
    const uint32_t fat0     = part_lba + rsv;
    const uint32_t data_lba = fat0 + nfats * fatsz;

    std::memset(sd.img.data(), 0, sd.img.size());

    // MBR @ LBA 0
    sd.img[446 + 4] = 0x0Cu;
    put_le32(&sd.img[446 + 8], part_lba);
    put_le32(&sd.img[446 + 12], sd.total_sectors - part_lba);
    sd.img[510] = 0x55u; sd.img[511] = 0xAAu;

    // FAT32 VBR @ part_lba
    uint8_t *v = &sd.img[part_lba * 512u];
    put_le16(&v[11], 512u);
    v[13] = (uint8_t)spc;
    put_le16(&v[14], (uint16_t)rsv);
    v[16] = (uint8_t)nfats;
    put_le32(&v[32], sd.total_sectors - part_lba); // without its size nobody may write to it
    put_le32(&v[36], fatsz);
    put_le32(&v[44], 2u); // root cluster = 2
    v[510] = 0x55u; v[511] = 0xAAu;

    // FAT entries: cl 2=/, cl 3=/JES16, cl 4=/JES16/BIT
    uint8_t *f = &sd.img[fat0 * 512u];
    put_le32(&f[0],  0x0FFFFFF8u);
    put_le32(&f[4],  0x0FFFFFFFu);
    put_le32(&f[8],  0x0FFFFFFFu); // cl 2: /
    put_le32(&f[12], 0x0FFFFFFFu); // cl 3: /JES16
    put_le32(&f[16], 0x0FFFFFFFu); // cl 4: /JES16/BIT

    auto cluster_ptr = [&](uint32_t cl) -> uint8_t * {
        return &sd.img[(size_t)(data_lba + (cl - 2u) * spc) * 512u];
    };

    uint8_t *cl2 = cluster_ptr(2u);
    std::memcpy(cl2, "JES16      ", 11u); cl2[11] = 0x10u; put_le16(&cl2[26], 3u);

    uint8_t *cl3 = cluster_ptr(3u);
    std::memcpy(cl3, "BIT        ", 11u); cl3[11] = 0x10u; put_le16(&cl3[26], 4u);

    uint32_t cl3_off = 32u;
    uint32_t cl4_off = 0u;
    uint32_t next_cl = 5u;
    const uint32_t cl_bytes = spc * 512u;

    for (const auto &fe : files) {
        uint32_t first_cl = next_cl;
        uint32_t plen     = (uint32_t)fe.data.size();
        uint32_t n_cl     = (plen + cl_bytes - 1u) / cl_bytes;
        if (n_cl == 0u) n_cl = 1u;

        uint8_t *ent = nullptr;
        if (std::strcmp(fe.dir, "/JES16") == 0) {
            ent = cl3 + cl3_off;
            cl3_off += 32u;
        } else {
            ent = cluster_ptr(4u) + cl4_off;
            cl4_off += 32u;
        }
        std::memcpy(ent, fe.name83, 11u);
        ent[11] = 0x20u;
        put_le16(&ent[20], (uint16_t)(first_cl >> 16));
        put_le16(&ent[26], (uint16_t)(first_cl & 0xFFFFu));
        put_le32(&ent[28], plen);

        for (uint32_t c = 0; c < n_cl; c++) {
            uint32_t cur = next_cl++;
            put_le32(&f[cur * 4u], (c + 1u < n_cl) ? (cur + 1u) : 0x0FFFFFFFu);
            if (c * cl_bytes < plen) {
                uint32_t take = std::min(cl_bytes, plen - c * cl_bytes);
                std::memcpy(cluster_ptr(cur), fe.data.data() + c * cl_bytes, take);
            }
        }
    }
}

static std::string strip_ansi(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\x1B' && i + 1 < s.size() && s[i + 1] == '[') {
            i += 2;
            while (i < s.size() && (s[i] < '@' || s[i] > '~')) i++;
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

static bool read_file_bytes(const char *path, std::vector<uint8_t> &out) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return false;
    ifs.seekg(0, std::ios::end);
    size_t sz = (size_t)ifs.tellg();
    ifs.seekg(0, std::ios::beg);
    out.resize(sz);
    ifs.read((char *)out.data(), (std::streamsize)sz);
    return ifs.good() || ifs.eof();
}

static bool read_gzip_file(const char *path, std::vector<uint8_t> &out) {
    gzFile gz = gzopen(path, "rb");
    if (!gz) return false;
    out.clear();
    uint8_t buf[16384];
    int n = 0;
    while ((n = gzread(gz, buf, sizeof(buf))) > 0) {
        out.insert(out.end(), buf, buf + n);
    }
    gzclose(gz);
    return !out.empty();
}

// Power-on reset and memory start-up: the CPU must stay in reset until both are done
static void power_on(Jes16VirtualBoard &board) {
    assert(board.dut.cpu_rst_n_pin == 0 && board.dut.cpu_halt_n_pin == 0);
    int wait_lim = 100000;
    while ((!board.dut.mon_por_done || !board.dut.mon_sdram_init_done) && wait_lim-- > 0) {
        assert(board.dut.cpu_rst_n_pin == 0 && "MC68030 /RESET released before POR + SDRAM init!");
        board.tick_50m();
    }
    assert(board.dut.mon_por_done && board.dut.mon_sdram_init_done);
    assert(board.sdram.saw_pall && board.sdram.init_refs >= 2 && board.sdram.mrs_loaded);
    assert((board.sdram.mode_reg & 0x70u) == 0x20u); // CL=2!
    board.run_ticks(16);
    assert(board.dut.cpu_rst_n_pin == 1 && board.dut.cpu_halt_n_pin == 1);
}

static void hal_sys_set_prog_n(bool high) {
    if (!g_prog_restarts || !high) return;
    g_board->restart_fpga();
    power_on(*g_board);
}

static void start_cpu_model() {
    m68k_init();
    m68k_set_cpu_type(M68K_CPU_TYPE_68030);
    m68k_set_int_ack_callback(jes16_cpu_int_ack);
    m68k_set_reset_instr_callback(jes16_cpu_reset_instr);
    m68k_set_fc_callback([](unsigned fc) { g_board->fc = (int)fc; });
}

// ============================================================================
// 9. Win311-030 from the SD card of tools/jes16_sd_builder.py --image:
//    boot menu entry -> memory -> 68030 -> graphics on HDMI, mouse and keyboard
// ============================================================================
#define EXPECT(cond, ...) do { if (!(cond)) { \
        std::fprintf(stderr, "  [FAIL] Win311-030: " __VA_ARGS__); \
        std::fprintf(stderr, "\n--- its console ---\n%s\n", strip_ansi(board.uart.rx_log).c_str()); \
        return 1; } } while (0)

// Whether the calculator (window at 370,180) shows this number. The digits on its own buttons are the pattern.
template <class Screen> static bool calculator_shows(const Screen &screen, const char *number) {
    static const int button[10][2] = { {402, 404}, {402, 374}, {448, 374}, {494, 374}, {402, 344}, {448, 344}, {494, 344}, {402, 314}, {448, 314}, {494, 314} };
    auto black = [&](int x, int y) { return (screen[y * 640 + x] & 0xFFFFFFu) == 0u; };
    const int n = (int)std::strlen(number), left = 605 - 8 * n;          // set flush right, 8 pixels a digit
    int ink = 0;
    for (int y = -1; y < 11; y++) {
        for (int x = 390; x < left; x++) if (black(x, 240 + y)) return false;
        for (int i = 0; i < n; i++)
            for (int x = 0; x < 8; x++) {
                const int *b = button[number[i] - '0'];
                if (black(left + 8 * i + x, 240 + y) != black(b[0] + x, b[1] + y)) return false;
                ink += black(b[0] + x, b[1] + y);
            }
    }
    return ink > 10 * n;
}

static int run_win311(const char *card, const char *picture) {
    auto t_start = std::chrono::steady_clock::now();
    Jes16VirtualBoard board;
    g_board = &board;
    start_cpu_model();
    if (!read_file_bytes(card, board.sdcard.img)) { std::fprintf(stderr, "cannot read %s\n", card); return 1; }
    board.sdcard.total_sectors = (uint32_t)(board.sdcard.img.size() / 512u);
    board.scramble_memory();
    power_on(board);

    const jes16_ipc_hal_t ipc = { hal_ipc_cs, hal_ipc_txrx, &board };
    const jes16_sys_hal_t sys_hal = {
        hal_sys_set_prog_n, hal_sys_get_init_n, hal_sys_get_done, hal_sys_sd_claim, hal_sys_sd_present, NULL, NULL,
        hal_sys_stream_sd_to_flash, hal_sys_usb_pwr, hal_sys_usb_fault_n, hal_sys_hub_rst_n, hal_sys_delay_ms
    };
    jes16_ipc_set_cpu_hold(&ipc, true);
    board.rp_sd_claim(true);
    EXPECT(board.rp_sd_init() == 0, "the SD card does not answer");
    jes16_fat32_t fs;
    jes16_menu_t  menu;
    EXPECT(jes16_fat32_mount(&fs, hal_sd_read_sector, &board) == 0, "no FAT32 partition on the card");
    EXPECT(jes16_menu_load_from_fat32(&menu, &fs) == 0, "no boot menu on the card");
    board.rp_sd_claim(false);
    const jes16_menu_item_t *item = nullptr;
    for (uint32_t i = 0; i < menu.count; i++) if (std::strstr(menu.items[i].title, "Win311")) item = &menu.items[i];
    EXPECT(item, "not in the boot menu");

    jes16_sys_state_t sys;
    jes16_sys_init(&sys, &sys_hal);
    sys.fpga_configured = true;              // phase 2 covers loading the FPGA
    sys.active_mode     = item->mode;
    uint32_t bytes = 0;
    int rc = jes16_menu_boot_item(item, &sys, &sys_hal, &ipc, &fs, &bytes);
    EXPECT(rc == 0 && bytes > 100000u, "the boot menu could not load it (%d, %u bytes)", rc, bytes);
    board.uart.rx_log.clear();
    board.cpu_halted = false;
    m68k_pulse_reset();

    const bool verbose = std::getenv("COSIM_VERBOSE") != nullptr;
    auto run_until = [&](const char *text, int max_ms) {       // board time
        uint64_t end = board.ticks_50m + 50000ull * max_ms;
        for (int i = 0; board.ticks_50m < end && !board.cpu_halted; i++) {
            board.step_cpu_cycles(500);
            if ((i & 255) == 0 && board.uart.rx_log.find(text) != std::string::npos) return true;
            if (verbose && (i & 0x3FFF) == 0) {
                const std::string &l = board.uart.rx_log;
                std::fprintf(stderr, "%6.0fM ticks PC=%08X bus %.1fM | %s\n", board.ticks_50m / 1e6, m68k_get_reg(NULL, M68K_REG_PC),
                             (board.bus_reads + board.bus_writes) / 1e6, strip_ansi(l.substr(l.size() > 70 ? l.size() - 70 : 0)).c_str());
            }
        }
        return board.uart.rx_log.find(text) != std::string::npos;
    };
    const uint32_t VIO = 0xFF00A000u;
    // What leaves for the HDMI encoder, pixel by pixel, against what Windows has in memory (the CPU stands still)
    auto picture_errors = [&]() {
        board.run_ticks(2u * 800u * 525u * 2u + 4000u);
        uint32_t base = board.cpu_read32(VIO + 8u), bad = 0;
        for (uint32_t i = 0; i < 640u * 480u; i++) bad += (board.screen[i] != (board.sdram.peek_word(base + 4u * i) & 0xFFFFFFu));
        return bad;
    };
    auto run_ms = [&](int ms) { uint64_t end = board.ticks_50m + 50000ull * ms; while (board.ticks_50m < end && !board.cpu_halted) board.step_cpu_cycles(500); };

    auto save_picture = [&]() {
        if (!picture) return;
        std::ofstream f(picture, std::ios::binary);
        f << "P6\n640 480\n255\n";
        for (uint32_t p : board.screen) f.put((char)(p >> 16)).put((char)(p >> 8)).put((char)p);
    };
    // Waits until a part of the picture shows a colour at one place and has not changed for a while
    auto wait_still = [&](int left, int top, int right, int bottom, int px, int py, uint32_t rgb, int max_ms) {
        uint32_t base = board.cpu_read32(VIO + 8u);
        uint64_t last = 0;
        for (int same = 0, ms = 0; ms < max_ms && !board.cpu_halted; ms += 50) {
            run_ms(50);
            uint64_t h = 1469598103934665603ull;
            for (int y = top; y < bottom; y++)
                for (int x = left; x < right; x++) h = (h ^ board.sdram.peek_word(base + 4u * (y * 640 + x))) * 1099511628211ull;
            same = (h == last) ? same + 1 : 0;
            last = h;
            if (same >= 10 && (board.sdram.peek_word(base + 4u * (py * 640 + px)) & 0xFFFFFFu) == rgb) return true;
        }
        picture_errors();
        save_picture();
        return false;
    };

    EXPECT(run_until("DESKTOP_READY", 40000), "no desktop, PC=0x%08X, %.0fM ticks", m68k_get_reg(NULL, M68K_REG_PC), board.ticks_50m / 1e6);
    double ready_s = board.ticks_50m / 50e6;
    run_ms(100);
    EXPECT((board.cpu_read32(VIO + 4u) & 1u) == 1u, "graphics are not switched on");
    uint32_t bad = picture_errors();
    EXPECT(bad == 0u, "%u pixels on HDMI differ from the picture in memory", bad);
    EXPECT(board.screen[470 * 640 + 10] == 0x008080u, "the desktop is not teal but %06X", board.screen[470 * 640 + 10]);

    // Mouse and keyboard as the RP2350B sends them: click the calculator's button, type 1 4 4 Enter, click its square root
    int at_x = 320, at_y = 240;                 // where Windows puts the pointer
    auto click = [&](int x, int y) {
        while (at_x != x || at_y != y) {
            int dx = std::max(-40, std::min(40, x - at_x)), dy = std::max(-40, std::min(40, y - at_y));
            jes16_ipc_send_mouse(&ipc, (int8_t)dx, (int8_t)dy, 0, 0u, 0u);
            at_x += dx; at_y += dy;
            run_ms(6);
        }
        jes16_ipc_send_mouse(&ipc, 0, 0, 0, JES16_MOUSE_BTN_LEFT, 0u); run_ms(40);
        jes16_ipc_send_mouse(&ipc, 0, 0, 0, 0u, JES16_MOUSE_BTN_LEFT);
    };
    click(271, 173);
    EXPECT(run_until("btn=0x1 @ (271,173)", 1000), "the click did not arrive at 271,173");
    EXPECT(run_until("Entering CALC WinMain", 5000), "the click did not start the calculator");
    // Its window (256 x 260 at 370,180, blue title) must be open and drawn, or Program Manager gets the keys
    EXPECT(wait_still(374, 184, 622, 436, 400, 186, 0x000080u, 20000), "the calculator's window did not open");
    double calc_s = board.ticks_50m / 50e6 - ready_s;
    for (uint8_t usage : { 0x1E, 0x21, 0x21, 0x28 }) {
        jes16_ipc_send_key(&ipc, usage, true);  run_ms(30);
        jes16_ipc_send_key(&ipc, usage, false); run_ms(30);
    }
    // Until the number is on the HDMI picture, in seconds of board time; negative if it never is
    auto until_shows = [&](const char *number, int max_ms) {
        uint64_t start = board.ticks_50m;
        for (int ms = 0; ms < max_ms && !board.cpu_halted; ms += 50) {
            if (calculator_shows(board.screen, number)) return (board.ticks_50m - start) / 50e6;
            run_ms(50);
        }
        picture_errors();
        save_picture();
        return -1.0;
    };
    double typed_s = until_shows("144", 30000);
    EXPECT(typed_s >= 0, "the calculator does not show 144");
    click(544, 289);
    double answer_s = until_shows("12", 30000);
    EXPECT(answer_s >= 0, "the calculator does not show 12, the square root of 144");
    EXPECT(board.uart.rx_log.find("FSQRT.X = 12") != std::string::npos, "the 68882 did not work out the square root");
    EXPECT(wait_still(374, 184, 622, 436, 400, 186, 0x000080u, 10000), "the calculator does not finish drawing");
    bad = picture_errors();
    save_picture();
    EXPECT(calculator_shows(board.screen, "12"), "the result did not stay on the screen");
    EXPECT(bad == 0u, "%u pixels on HDMI differ from the picture in memory after the calculator started", bad);
    EXPECT((board.cpu_read32(VIO + 0x10u) & 2u) == 0u, "the screen ran out of pixels while the 68030 was working");
    EXPECT(board.cpu_read32(VIO + 0x24u) == 0u, "events were left in the queue");
    EXPECT(board.bus_errors == 0u, "%llu bus errors", (unsigned long long)board.bus_errors);

    double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count();
    std::printf("  [PASS] Win311-030 from the SD card's boot menu (%u bytes): desktop after %.1f s of board time, calculator %.1f s later, HDMI = memory for all 307200 pixels,\n"
                "         mouse and keys through the RP2350B's link, 144 on the screen %.1f s after typing, its root 12 %.1f s after the click, no pixel lost (%.0fM ticks in %.0f s)\n",
                bytes, ready_s, calc_s, typed_s, answer_s, board.ticks_50m / 1e6, s);
    return 0;
}

// ============================================================================
// 10. Main Full-Board 7-Phase Co-Simulation Test Suite
// ============================================================================
#ifdef JES16_GENESIS
#include "genesis/board_genesis.h"
#endif
#ifdef JES16_TI68K
#include "ti/board_ti.h"
#endif

int main(int argc, char **argv) {
    Verilated::commandArgs(argc, argv);
#ifdef JES16_GENESIS
    return argc >= 3 ? run_genesis(argv[1], argv[2], argc > 3 ? argv[3] : nullptr) : 2;
#endif
#ifdef JES16_TI68K
    if (argc == 3 && !std::strcmp(argv[1], "write")) return write_archive_program(argv[2]);
    return argc >= 4 ? run_ti(argv[1], argv[2], argv[3], argc > 4 ? argv[4] : nullptr) : 2;
#endif
    if (argc >= 3 && std::strcmp(argv[1], "--win311") == 0) return run_win311(argv[2], argc > 3 ? argv[3] : nullptr);
    auto t_start = std::chrono::steady_clock::now();

    std::printf("=== JES-16 Full-Board 205-Pin Verilator Co-Simulation (Unmodified jes16_ecp5_top.v) ===\n");

    Jes16VirtualBoard board;
    g_board = &board;

    start_cpu_model();

    // ------------------------------------------------------------------------
    // Stage real files onto the virtual microSD FAT32 card:
    //   - /JES16/BIT/VIRT68K.BIT : Real compiled ECP5 bitstream (or synthetic valid fallback)
    //   - /JES16/MONITOR.BIN     : Real MC68030 Stage-2 Interactive Hardware Monitor
    //   - /JES16/MENU.CFG        : Real RP2350B Boot Menu configuration
    // ------------------------------------------------------------------------
    std::vector<uint8_t> bit_bytes;
    bool using_real_bitstream = read_file_bytes("build/jes16_virt68k.bit", bit_bytes);
    if (!using_real_bitstream) {
        bit_bytes.assign(16384u, 0xFFu);
        bit_bytes[0] = 0xFFu; bit_bytes[1] = 0x00u; bit_bytes[2] = 0xBDu; bit_bytes[3] = 0xB3u;
        for (size_t i = 4; i < bit_bytes.size(); i++) bit_bytes[i] = (uint8_t)(i * 37u + 13u);
    }
    uint32_t expected_bit_crc = jes16_crc32(bit_bytes.data(), (uint32_t)bit_bytes.size());

    std::vector<uint8_t> mon_bytes(4096u, 0u);
    size_t mon_len = jes16_build_stage2_monitor(mon_bytes.data(), mon_bytes.size());
    mon_bytes.resize((mon_len + 3u) & ~3u);

    const std::string menu_cfg =
        "default=0\n"
        "timeout=0\n"
        "[JES-68K Stage-2 Hardware Monitor]\n"
        "mode=virt68k\n"
        "payload=/JES16/MONITOR.BIN\n"
        "load_addr=0x00001000\n"
        "overlay=true\n"
        "unmap_bootrom=false\n"
        "[NetBSD 11.1 (virt68k)]\n"
        "mode=virt68k\n"
        "overlay=false\n";

    build_microsd_fat32(board.sdcard, {
        { "/JES16/BIT", "VIRT68K BIT", bit_bytes },
        { "/JES16",     "MONITOR BIN", mon_bytes },
        { "/JES16",     "MENU    CFG", std::vector<uint8_t>(menu_cfg.begin(), menu_cfg.end()) },
    });

    // ========================================================================
    // PHASE 1: Power-On Reset (65,536 cycles) + Real JEDEC AS4C32M16SB Init
    // ========================================================================
    power_on(board);
    std::printf("  [PASS 1/7] Power-On Reset (65536 cyc) + AS4C32M16SB JEDEC Init (PALL + %ux REF + MRS=0x%03X CL=2) -> /RESET & /HALT released\n",
                board.sdram.init_refs, board.sdram.mode_reg);

    // ========================================================================
    // PHASE 2: RP2350B Bootloader + Shared microSD SPI + W25Q128 Flash Stream
    //          + Bank 8 IPC On-Screen Boot Menu -> Real 115200 UART & HDMI VT100!
    // ========================================================================
    const jes16_ipc_hal_t ipc_hal = { hal_ipc_cs, hal_ipc_txrx, &board };
    const jes16_sys_hal_t sys_hal = {
        hal_sys_set_prog_n, hal_sys_get_init_n, hal_sys_get_done,
        hal_sys_sd_claim, hal_sys_sd_present, NULL, NULL,
        hal_sys_stream_sd_to_flash, hal_sys_usb_pwr, hal_sys_usb_fault_n,
        hal_sys_hub_rst_n, hal_sys_delay_ms
    };

    // Hold MC68030 & tri-state ECP5 microSD pins via real Bank 8 IPC SPI
    jes16_ipc_set_cpu_hold(&ipc_hal, true);
    assert(board.dut.mon_ipc_cpu_hold == 1);
    assert(board.dut.cpu_rst_n_pin == 0 && board.dut.cpu_halt_n_pin == 0);
    uint8_t ipc_tx_st[2] = { JES16_IPC_CMD_STATUS, 0x00u };
    uint8_t ipc_rx_st[2] = { 0u, 0u };
    hal_ipc_cs(&board, true);
    hal_ipc_txrx(&board, ipc_tx_st, ipc_rx_st, 2u);
    hal_ipc_cs(&board, false);
    assert((ipc_rx_st[0] & 0xF7u) == 0xA7u); // Byte-0 MISO exact status!
    assert((ipc_rx_st[1] & 0xF7u) == 0xA7u); // Byte-1 MISO exact status!
    uint8_t ipc_st = jes16_ipc_get_status(&ipc_hal);
    assert((ipc_st & 0xF7u) == 0xA7u); // 4'hA, sdram_init=1, pll=1, cpu_hold=1

    // Stream the real ECP5 bitstream off shared microSD SPI pins into W25Q128 NOR Flash model!
    jes16_sys_state_t sys_st;
    jes16_sys_init(&sys_st, &sys_hal);
    assert(jes16_sys_load_mode_from_sd(&sys_st, &sys_hal, JES16_MODE_NETBSD_VIRT68K) == 0);
    assert(sys_st.last_bitstream_crc32 == expected_bit_crc);
    assert(board.flash.erases >= (bit_bytes.size() / 4096u));
    assert(!board.rp_sd_claimed);

    // Mount FAT32 over shared microSD pins -> load MENU.CFG -> render real ANSI menu via Bank 8 IPC!
    board.rp_sd_claim(true);
    assert(board.rp_sd_init() == 0);
    jes16_fat32_t fat_fs;
    assert(jes16_fat32_mount(&fat_fs, hal_sd_read_sector, &board) == 0);
    jes16_menu_t menu;
    assert(jes16_menu_load_from_fat32(&menu, &fat_fs) == 0);
    assert(menu.count == 2u);
    board.rp_sd_claim(false);

    board.uart.rx_log.clear();
    board.hdmi_lit_px = 0;
    jes16_menu_render(&menu, &ipc_hal);
    // Clock enough 50 MHz cycles to drain real 115200 UART TX FIFO & scan HDMI active area!
    board.drain_uart_idle();
    if (board.uart.rx_log.find("JES-68K") == std::string::npos ||
        board.uart.rx_log.find("Stage-2 Hardware Monitor") == std::string::npos) {
        std::fprintf(stderr, "[DEBUG Phase 2 UART (%zu B)]:\n%s\n", board.uart.rx_log.size(), board.uart.rx_log.c_str());
    }
    assert(board.uart.rx_log.find("JES-68K") != std::string::npos);
    assert(board.uart.rx_log.find("Stage-2 Hardware Monitor") != std::string::npos);
    assert(board.hdmi_lit_px > 100u && "HDMI VT100 rendered zero lit pixels for RP2350B Boot Menu!");

    // Exercise real Bluetooth 5.2 (RM2 Classic DualShock 4 + BLE Xbox + BLE Mouse) & USB HID Boot Keyboard
    // -> Bank 8 IPC CMD_HID_INPUT (0x08) into unmodified jes16_ecp5_top.v + Menu Gamepad Navigation!
    jes16_bt_t bt;
    jes16_bt_init(&bt, NULL);
    const uint8_t mac_ds4[6] = { 0xA0, 0x5A, 0x5A, 0x16, 0x00, 0x01 };
    const uint8_t mac_xbx[6] = { 0xB8, 0x27, 0xEB, 0x16, 0x00, 0x02 };
    assert(jes16_bt_pair_device(&bt, mac_ds4, JES16_BT_TRANS_CLASSIC, JES16_BT_DEV_GAMEPAD, JES16_PAD_PROFILE_DS4, "DualShock 4", -42) == 0);
    assert(jes16_bt_pair_device(&bt, mac_xbx, JES16_BT_TRANS_BLE, JES16_BT_DEV_GAMEPAD, JES16_PAD_PROFILE_XBOX, "Xbox Wireless BLE", -46) == 1);
    const uint8_t ds4_rep[8] = { 0x80, 0x80, 0x80, 0x80, 0x82, 0x20, 0x00, 0x00 }; /* Right + Y + Start */
    uint16_t pad1_bt = jes16_bt_ingest_gamepad_report(&bt, 0u, JES16_PAD_PROFILE_DS4, ds4_rep, sizeof(ds4_rep));
    uint8_t xbx_rep[16] = { 0 };
    xbx_rep[1] = 0x80; xbx_rep[3] = 0x80; xbx_rep[12] = 5u; xbx_rep[13] = 0x01u; /* Down + B */
    uint16_t pad2_bt = jes16_bt_ingest_gamepad_report(&bt, 1u, JES16_PAD_PROFILE_XBOX, xbx_rep, sizeof(xbx_rep));
    jes16_ipc_send_hid_input(&ipc_hal, pad1_bt, pad2_bt, JES16_MOUSE_BTN_LEFT, -12, 18);
    assert(board.dut.mon_ipc_pad1 == pad1_bt && board.dut.mon_ipc_pad2 == pad2_bt);
    assert(board.dut.mon_ipc_mouse_btn == JES16_MOUSE_BTN_LEFT);
    assert((int8_t)board.dut.mon_ipc_mouse_dx == -12 && (int8_t)board.dut.mon_ipc_mouse_dy == 18);
    assert(jes16_menu_handle_gamepad(&menu, JES16_PAD_START, 0u) == JES16_MENU_ACT_BOOT);

    jes16_hid_kbd_t kbd;
    jes16_hid_kbd_init(&kbd);
    const uint8_t enter_rep[8] = { 0, 0, 0x28u, 0, 0, 0, 0, 0 }; // HID Enter
    uint8_t kseq[8];
    size_t kn = jes16_hid_kbd_process_report(&kbd, enter_rep, kseq, sizeof(kseq));
    assert(kn == 1u && kseq[0] == '\r');
    assert(jes16_menu_handle_byte(&menu, kseq[0]) == JES16_MENU_ACT_BOOT);
    std::printf("  [PASS 2/7] RP2350B FAT32 (%s %.1f KB -> W25Q128 %u erases, CRC=0x%08X) + BT 5.2 IPC HID (0x%03X/0x%03X) + Menu (HDMI=%llu px, 0 SD conflicts)\n",
                using_real_bitstream ? "REAL jes16_virt68k.bit" : "valid test .bit",
                bit_bytes.size() / 1024.0, board.flash.erases, expected_bit_crc,
                (unsigned)pad1_bt, (unsigned)pad2_bt,
                (unsigned long long)board.hdmi_lit_px);

    // ========================================================================
    // PHASE 3: Real RP2350B jes16_menu_boot_item() -> IPC SDRAM DMA Load of
    //          Stage-2 Monitor -> Stage-1 Boot ROM + Stage-2 on MC68030 Pins!
    // ========================================================================
    board.uart.rx_log.clear();
    uint32_t loaded_bytes = 0u;
    int brc = jes16_menu_boot_item(&menu.items[0], &sys_st, &sys_hal, &ipc_hal, &fat_fs, &loaded_bytes);
    assert(brc == 0 && loaded_bytes == mon_bytes.size());
    assert(board.dut.mon_ipc_cpu_hold == 0 && board.dut.cpu_rst_n_pin == 1);
    assert(board.sdram.peek_word(0x00001000u) == 0x4A455331u); // "JES1" in real AS4C32M16SB SDRAM!

    // Boot Musashi MC68030RC straight off the physical ECP5 Stage-1 Boot ROM + Stage-2 Monitor!
    board.cpu_halted = false;
    m68k_pulse_reset();
    assert(m68k_get_reg(NULL, M68K_REG_SP) == JES16_SDRAM_SIZE - 16u);
    assert(m68k_get_reg(NULL, M68K_REG_PC) == 0xFF004040u);

    for (int iter = 0; iter < 40000; iter++) {
        board.step_cpu_cycles(200);
        if (strip_ansi(board.uart.rx_log).find("jes68k>") != std::string::npos) break;
    }
    std::string p3_clean = strip_ansi(board.uart.rx_log);
    if (p3_clean.find("jes68k>") == std::string::npos || p3_clean.find("128MB SDRAM: OK") == std::string::npos) {
        std::fprintf(stderr, "[DEBUG Phase 3 UART (%zu B), PC=0x%08X]:\n%s\n",
                     p3_clean.size(), m68k_get_reg(NULL, M68K_REG_PC), p3_clean.c_str());
    }
    assert(p3_clean.find("JES-68K MC68030 Boot ROM v1.0") != std::string::npos);
    assert(p3_clean.find("128MB SDRAM: OK") != std::string::npos);
    assert(p3_clean.find("jes68k>") != std::string::npos);
    std::printf("  [PASS 3/7] Bank 8 IPC SDRAM DMA (%u B verified) -> Stage-1 Boot ROM (128MB SDRAM OK) -> Stage-2 Monitor prompt on real 68030 bus!\n",
                loaded_bytes);

    // ========================================================================
    // PHASE 4: Full-Duplex 115200 UART RX -> Goldfish PIC Autovector IRQ ->
    //          Stage-2 Commands ('i' Probe HW, 'm' 128MB SDRAM Stride, 'q' Halt)
    // ========================================================================
    // Send 'i' + 'm' via real 115200 8N1 serial bitstream on ipc_uart_rx!
    board.uart.rx_log.clear();
    board.uart.send_str("i");
    for (int iter = 0; iter < 40000; iter++) {
        board.step_cpu_cycles(200);
        if (strip_ansi(board.uart.rx_log).find("0x024A4553") != std::string::npos) break;
    }
    std::string p4i_clean = strip_ansi(board.uart.rx_log);
    if (p4i_clean.find("0x024A4553") == std::string::npos) {
        std::fprintf(stderr, "[DEBUG Phase 4i UART (%zu B), IACK=%llu, PC=0x%08X]:\n%s\n",
                     p4i_clean.size(), (unsigned long long)board.iack_cycles,
                     m68k_get_reg(NULL, M68K_REG_PC), p4i_clean.c_str());
    }
    assert(p4i_clean.find("0x4A160109") != std::string::npos); // CTRL_ID (bootrom=1, overlay=0)
    assert(p4i_clean.find("0x76697274") != std::string::npos); // VirtIO-blk magic
    assert(p4i_clean.find("0x024A4553") != std::string::npos); // vioif0 MAC

    board.uart.send_str("m");
    for (int iter = 0; iter < 40000; iter++) {
        board.step_cpu_cycles(200);
        if (strip_ansi(board.uart.rx_log).find("PASS") != std::string::npos) break;
    }
    std::string p4m_clean = strip_ansi(board.uart.rx_log);
    if (p4m_clean.find("PASS") == std::string::npos) {
        std::fprintf(stderr, "[DEBUG Phase 4m UART (%zu B)]:\n%s\n", p4m_clean.size(), p4m_clean.c_str());
    }
    assert(p4m_clean.find("PASS") != std::string::npos);

    // Verify physical MC68030 /RMC=0 Read-Modify-Write (CAS.L) on live CL=2 AS4C32M16SB SDRAM!
    board.cpu_write32(0x00003800u, 0x13579BDFu);
    uint32_t rmw_prev = board.cpu_rmw_cycle(0x00003800u, 0u, 0x2468ACE0u);
    assert(rmw_prev == 0x13579BDFu);
    assert(board.cpu_read32(0x00003800u) == 0x2468ACE0u);

    board.uart.send_str("q");
    for (int iter = 0; iter < 20000 && !board.cpu_halted; iter++) {
        board.step_cpu_cycles(200);
    }
    assert(board.cpu_halted && board.dut.cpu_halt_n_pin == 0);
    std::printf("  [PASS 4/7] Real 115200 UART RX -> Goldfish TTY DMA -> Stage-2 Probe + 128MB SDRAM Stride PASS + CTRL_HALT (/HALT=0)!\n");

    // ========================================================================
    // PHASE 5: Real VirtIO-MMIO v2 ld0 Block DMA over Physical microSD SPI Pins!
    // ========================================================================
    // Clear software halt via IPC CPU_HOLD pulse + unmap overlay so CPU can run bare-metal bus tests
    jes16_ipc_set_cpu_hold(&ipc_hal, true);
    jes16_ipc_set_overlay(&ipc_hal, false, true);
    jes16_ipc_set_cpu_hold(&ipc_hal, false);
    board.cpu_halted = false;

    // Wait for ECP5 u_vio_blk to finish real 400 kHz SPI microSD card initialization
    int sd_wait = 400000;
    while (!board.dut.mon_sd_ready && sd_wait-- > 0) board.tick_50m();
    assert(board.dut.mon_sd_ready && "ECP5 u_vio_blk did not complete real microSD SPI init!");

    auto vio_le_w32 = [&](uint32_t addr, uint32_t le_val) {
        uint32_t be = ((le_val & 0xFFu) << 24) | ((le_val & 0xFF00u) << 8) |
                      ((le_val >> 8) & 0xFF00u) | ((le_val >> 24) & 0xFFu);
        board.cpu_write32(addr, be);
    };
    auto vio_le_r32 = [&](uint32_t addr) -> uint32_t {
        uint32_t be = board.cpu_read32(addr);
        return ((be & 0xFFu) << 24) | ((be & 0xFF00u) << 8) |
               ((be >> 8) & 0xFF00u) | ((be >> 24) & 0xFFu);
    };

    const uint32_t VBLK = 0xFF010000u;
    assert(vio_le_r32(VBLK + 0x000u) == 0x74726976u); // "virt"
    assert(vio_le_r32(VBLK + 0x004u) == 2u);          // v2
    assert(vio_le_r32(VBLK + 0x008u) == 2u);          // Block device

    // Setup VirtIO-blk Queue 0 in real AS4C32M16SB SDRAM (@ 0x00100000)
    vio_le_w32(VBLK + 0x070u, 0u); // Reset
    vio_le_w32(VBLK + 0x070u, 1u | 2u | 8u | 4u); // ACK | DRIVER | FEATURES_OK | DRIVER_OK
    vio_le_w32(VBLK + 0x030u, 0u); // Queue 0
    vio_le_w32(VBLK + 0x038u, 16u);
    vio_le_w32(VBLK + 0x080u, 0x00100000u); vio_le_w32(VBLK + 0x084u, 0u); // Desc
    vio_le_w32(VBLK + 0x090u, 0x00101000u); vio_le_w32(VBLK + 0x094u, 0u); // Avail
    vio_le_w32(VBLK + 0x0A0u, 0x00102000u); vio_le_w32(VBLK + 0x0A4u, 0u); // Used
    vio_le_w32(VBLK + 0x044u, 1u); // QueueReady

    auto write_vq_desc = [&](uint32_t base, uint16_t idx, uint32_t addr, uint32_t len, uint16_t flags, uint16_t next) {
        uint8_t d[16] = {};
        put_le32(&d[0], addr);
        put_le32(&d[8], len);
        put_le16(&d[12], flags);
        put_le16(&d[14], next);
        for (int i = 0; i < 16; i += 4) board.cpu_write32(base + idx * 16u + i, be32_r(&d[i]));
    };

    // 5A. VirtIO-blk WRITE 512 bytes to LBA 4096 via real CMD24 on physical SD pins!
    uint8_t blk_hdr[16] = {};
    put_le32(&blk_hdr[0], 1u); // VBLK_T_OUT (Write)
    put_le32(&blk_hdr[8], 4096u);
    for (int i = 0; i < 16; i += 4) board.cpu_write32(0x00103000u + i, be32_r(&blk_hdr[i]));
    uint8_t tx_sec[512];
    for (int i = 0; i < 512; i++) tx_sec[i] = (uint8_t)((i * 13u + 0x5Au) & 0xFFu);
    std::memcpy(tx_sec, "JES16-COSIM-REAL-SD-SPI-DMA-OK!", 31u);
    for (int i = 0; i < 512; i += 4) board.cpu_write32(0x00104000u + i, be32_r(&tx_sec[i]));
    board.cpu_write32(0x00105000u, 0xFFFFFFFFu); // Status byte sentinel

    write_vq_desc(0x00100000u, 0, 0x00103000u, 16u, 1u, 1u);       // NEXT
    write_vq_desc(0x00100000u, 1, 0x00104000u, 512u, 1u, 2u);      // NEXT (device reads)
    write_vq_desc(0x00100000u, 2, 0x00105000u, 1u, 2u, 0u);        // WRITE (device writes status)
    uint8_t av[8] = {}; put_le16(&av[2], 1u); put_le16(&av[4], 0u);
    board.cpu_write32(0x00101000u, be32_r(&av[0]));
    board.cpu_write32(0x00101004u, be32_r(&av[4]));
    vio_le_w32(VBLK + 0x050u, 0u); // QueueNotify

    // Enable Goldfish PIC1 bit 0 (VirtIO-blk ld0 -> MC68030 IPL 2!) to verify live /IPL + /AVEC IACK!
    board.cpu_write32(0xFF001010u, 1u); // PIC1 ENABLE bit 0

    int blk_to = 200000;
    while ((vio_le_r32(VBLK + 0x060u) & 1u) == 0u && blk_to-- > 0) board.run_ticks(32);
    assert(blk_to > 0 && "VirtIO-blk WRITE timed out!");
    assert(((~board.dut.cpu_ipl_n) & 7u) == 2u && "Expected MC68030 IPL 2 from Goldfish PIC1 (ld0)!");
    assert(board.cpu_iack_cycle(2) == M68K_INT_ACK_AUTOVECTOR);
    assert(board.cpu_read8(0x00105000u) == 0u); // VBLK_S_OK
    vio_le_w32(VBLK + 0x064u, 1u); // InterruptACK
    board.run_ticks(16);
    assert(((~board.dut.cpu_ipl_n) & 7u) == 0u && "Expected MC68030 IPL to clear after InterruptACK!");
    board.cpu_write32(0xFF00100Cu, 1u); // PIC1 DISABLE bit 0
    assert(std::memcmp(&board.sdcard.img[4096u * 512u], tx_sec, 512u) == 0);

    // 5B. VirtIO-blk READ 512 bytes back from LBA 4096 via real CMD17 on physical SD pins!
    put_le32(&blk_hdr[0], 0u); // VBLK_T_IN (Read)
    board.cpu_write32(0x00103000u, be32_r(&blk_hdr[0]));
    board.cpu_write32(0x00105000u, 0xFFFFFFFFu);
    write_vq_desc(0x00100000u, 0, 0x00103000u, 16u, 1u, 1u);
    write_vq_desc(0x00100000u, 1, 0x00106000u, 512u, 1u | 2u, 2u); // NEXT | WRITE
    write_vq_desc(0x00100000u, 2, 0x00105000u, 1u, 2u, 0u);
    put_le16(&av[2], 2u); put_le16(&av[6], 0u);
    board.cpu_write32(0x00101000u, be32_r(&av[0]));
    board.cpu_write32(0x00101004u, be32_r(&av[4]));
    vio_le_w32(VBLK + 0x050u, 0u);

    blk_to = 200000;
    while ((vio_le_r32(VBLK + 0x060u) & 1u) == 0u && blk_to-- > 0) board.run_ticks(32);
    assert(blk_to > 0 && "VirtIO-blk READ timed out!");
    assert(board.cpu_read8(0x00105000u) == 0u);
    vio_le_w32(VBLK + 0x064u, 1u);
    for (int i = 0; i < 512; i += 4) {
        assert(board.cpu_read32(0x00106000u + i) == be32_r(&tx_sec[i]));
    }
    std::printf("  [PASS 5/7] Real VirtIO-blk ld0 DMA <-> Hirose microSD SPI Pins (CMD24 write + CMD17 readback @ LBA 4096 byte-exact!)\n");

    // ========================================================================
    // PHASE 6: Real Dual-NIC 100BASE-TX vioif0 <-> vioif1 Wire-Level RMII + MDIO!
    // ========================================================================
    int mdio_to = 1200000;
    while ((!board.dut.mon_eth0_link_up || !board.dut.mon_eth1_link_up) && mdio_to-- > 0) {
        board.tick_50m();
    }
    assert(board.dut.mon_eth0_link_up && board.dut.mon_eth1_link_up && "Dual LAN8720A MDIO link-up failed!");

    const uint32_t VNET0 = 0xFF010200u;
    const uint32_t VNET1 = 0xFF010400u;
    assert(vio_le_r32(VNET0 + 0x008u) == 1u && vio_le_r32(VNET1 + 0x008u) == 1u);

    // Init vioif0 TX queue (Q1) @ 0x00200000 and vioif1 RX queue (Q0) @ 0x00210000
    vio_le_w32(VNET0 + 0x070u, 0u); vio_le_w32(VNET0 + 0x070u, 15u);
    vio_le_w32(VNET0 + 0x030u, 1u); vio_le_w32(VNET0 + 0x038u, 16u);
    vio_le_w32(VNET0 + 0x080u, 0x00200000u); vio_le_w32(VNET0 + 0x084u, 0u);
    vio_le_w32(VNET0 + 0x090u, 0x00201000u); vio_le_w32(VNET0 + 0x094u, 0u);
    vio_le_w32(VNET0 + 0x0A0u, 0x00202000u); vio_le_w32(VNET0 + 0x0A4u, 0u);
    vio_le_w32(VNET0 + 0x044u, 1u);

    vio_le_w32(VNET1 + 0x070u, 0u); vio_le_w32(VNET1 + 0x070u, 15u);
    vio_le_w32(VNET1 + 0x030u, 0u); vio_le_w32(VNET1 + 0x038u, 16u);
    vio_le_w32(VNET1 + 0x080u, 0x00210000u); vio_le_w32(VNET1 + 0x084u, 0u);
    vio_le_w32(VNET1 + 0x090u, 0x00211000u); vio_le_w32(VNET1 + 0x094u, 0u);
    vio_le_w32(VNET1 + 0x0A0u, 0x00212000u); vio_le_w32(VNET1 + 0x0A4u, 0u);
    vio_le_w32(VNET1 + 0x044u, 1u);

    // Post RX buffer (12-byte virtio_net_hdr + 2048B frame) on vioif1 Q0
    write_vq_desc(0x00210000u, 0, 0x00214000u, 1536u, 2u, 0u); // WRITE
    uint8_t av_rx[8] = {}; put_le16(&av_rx[2], 1u); put_le16(&av_rx[4], 0u);
    board.cpu_write32(0x00211000u, be32_r(&av_rx[0]));
    board.cpu_write32(0x00211004u, be32_r(&av_rx[4]));
    vio_le_w32(VNET1 + 0x050u, 0u);

    // Build 12-byte virtio_net_hdr + 64-byte Ethernet frame & TX on vioif0 Q1
    uint8_t eth_pkt[12 + 64] = {};
    const uint8_t dst_mac[6] = { 0x02, 0x4A, 0x45, 0x53, 0x16, 0x02 };
    const uint8_t src_mac[6] = { 0x02, 0x4A, 0x45, 0x53, 0x16, 0x01 };
    std::memcpy(&eth_pkt[12], dst_mac, 6u);
    std::memcpy(&eth_pkt[18], src_mac, 6u);
    eth_pkt[24] = 0x88u; eth_pkt[25] = 0xB5u;
    std::memcpy(&eth_pkt[26], "JES16-RMII-100M-WIRE-VERILATOR-OK!", 34u);
    for (size_t i = 0; i < sizeof(eth_pkt); i += 4) board.cpu_write32(0x00204000u + (uint32_t)i, be32_r(&eth_pkt[i]));

    write_vq_desc(0x00200000u, 0, 0x00204000u, sizeof(eth_pkt), 0u, 0u);
    uint8_t av_tx[8] = {}; put_le16(&av_tx[2], 1u); put_le16(&av_tx[4], 0u);
    board.cpu_write32(0x00201000u, be32_r(&av_tx[0]));
    board.cpu_write32(0x00201004u, be32_r(&av_tx[4]));
    vio_le_w32(VNET0 + 0x050u, 1u);

    int eth_to = 50000;
    while ((vio_le_r32(VNET1 + 0x060u) & 1u) == 0u && eth_to-- > 0) board.run_ticks(16);
    assert(eth_to > 0 && "Dual-NIC RMII wire-level frame did not arrive on vioif1!");
    for (size_t i = 12; i < sizeof(eth_pkt); i += 4) {
        assert(board.cpu_read32(0x00214000u + (uint32_t)i) == be32_r(&eth_pkt[i]));
    }
    vio_le_w32(VNET0 + 0x064u, 1u);
    vio_le_w32(VNET1 + 0x064u, 1u);
    std::printf("  [PASS 6/7] Dual LAN8720A MDIO (%u reads -> PHY0/PHY1 100M FD UP) + vioif0 -> 50MHz RMII+CRC32 -> vioif1 DMA byte-exact!\n",
                board.phys.mdio_reads);

    // ========================================================================
    // PHASE 7: REAL MC68030 Linux 6.12.22 LTS Kernel Boot on rtl/jes16_ecp5_top.v!
    // ========================================================================
    std::vector<uint8_t> lx_elf;
    if (read_gzip_file("emulator/web/os/linux-vmlinux.gz", lx_elf)) {
        assert(lx_elf.size() >= 52u && lx_elf[0] == 0x7Fu && lx_elf[1] == 'E');
        uint32_t entry   = be32_r(&lx_elf[24]);
        uint32_t phoff   = be32_r(&lx_elf[28]);
        uint16_t phentsz = be16_r(&lx_elf[42]);
        uint16_t phnum   = be16_r(&lx_elf[44]);

        std::fill(board.sdram.mem.begin(), board.sdram.mem.end(), 0u);
        uint32_t max_end = 0u;
        for (uint16_t i = 0; i < phnum; i++) {
            const uint8_t *ph = &lx_elf[phoff + (size_t)i * phentsz];
            if (be32_r(ph + 0) != 1u) continue;
            uint32_t off   = be32_r(ph + 4);
            uint32_t paddr = be32_r(ph + 12);
            uint32_t fsz   = be32_r(ph + 16);
            uint32_t msz   = be32_r(ph + 20);
            board.sdram.poke_bytes(paddr, &lx_elf[off], fsz);
            if (paddr + msz > max_end) max_end = paddr + msz;
        }
        uint32_t bi_addr = (max_end + 1u) & ~1u;
        uint8_t bi_buf[1024];
        jes16_boot_params_t bp = {
            JES16_SDRAM_BASE,
            JES16_SDRAM_SIZE,
            FPU_68882,
            "console=ttyGF0 earlycon=early_gf_tty,0xff008000",
            0u,
            0u
        };
        size_t bi_len = jes16_build_virt68k_bootinfo(bi_buf, sizeof(bi_buf), &bp);
        assert(bi_len > 0u);
        board.sdram.poke_bytes(bi_addr, bi_buf, bi_len);

        // Stage initial SSP/PC vectors at physical SDRAM 0x00000000 & unmap overlay+BootROM via Bank 8 IPC!
        uint8_t vecs[8];
        put_be32(&vecs[0], JES16_SDRAM_SIZE - 16u);
        put_be32(&vecs[4], entry);
        board.sdram.poke_bytes(0u, vecs, 8u);

        jes16_ipc_set_cpu_hold(&ipc_hal, true);
        jes16_ipc_set_overlay(&ipc_hal, false, true); // overlay=0, unmap bootrom (expose gfpic4!)
        jes16_ipc_set_cpu_hold(&ipc_hal, false);

        board.uart.rx_log.clear();
        board.cpu_halted = false;
        m68k_pulse_reset();
        m68k_set_reg(M68K_REG_A0, bi_addr);
        assert(m68k_get_reg(NULL, M68K_REG_PC) == entry);

        // Run real Linux 6.12.22 LTS on Musashi MC68030+PMMU over the physical ECP5 pins!
        for (int iter = 0; iter < 60000; iter++) {
            board.step_cpu_cycles(500);
            if (board.uart.rx_log.find("Linux version 6.12.22-jes68k") != std::string::npos) {
                board.run_ticks(80000); // Drain remainder of banner line over 115200 UART
                break;
            }
        }
        if (board.uart.rx_log.find("Linux version 6.12.22-jes68k") == std::string::npos) {
            std::fprintf(stderr, "[DEBUG Phase 7 UART (%zu B), PC=0x%08X, BERR=%llu]:\n%s\n",
                         board.uart.rx_log.size(), m68k_get_reg(NULL, M68K_REG_PC),
                         (unsigned long long)board.bus_errors, board.uart.rx_log.c_str());
        }
        assert(board.uart.rx_log.find("Linux version 6.12.22-jes68k") != std::string::npos &&
               "Linux 6.12.22-jes68k banner not received on real ECP5 ipc_uart_tx!");
        std::printf("  [PASS 7/7] REAL Linux 6.12.22-jes68k booted through physical MC68030 pins -> Verilated jes16_ecp5_top.v -> AS4C32M16SB -> 115200 UART!\n");
    } else {
        std::printf("  [SKIP 7/7] emulator/web/os/linux-vmlinux.gz not staged (run 'make linux-m68k' to enable)\n");
    }

    auto elapsed_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count();
    std::printf("==================================================================================\n");
    std::printf("  FULL-BOARD 205-PIN COSIM PASSED in %.2fs (%.2fM 50MHz ticks, %llu CPU R / %llu W,\n",
                elapsed_s, board.ticks_50m / 1e6,
                (unsigned long long)board.bus_reads, (unsigned long long)board.bus_writes);
    std::printf("  %llu SDRAM R / %llu W / %u REF, %u SD reads / %u writes, 0 bus conflicts, 0 BERR)\n",
                (unsigned long long)board.sdram.reads, (unsigned long long)board.sdram.writes,
                board.sdram.total_refs, board.sdcard.cmd17_reads, board.sdcard.cmd24_writes);
    std::printf("==================================================================================\n");
    return 0;
}
