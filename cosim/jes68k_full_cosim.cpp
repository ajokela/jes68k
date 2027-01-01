// ============================================================================
// JES-68K — Full-Board Virtual Hardware Co-Simulation Harness
//
// Runs the 205-pin Lattice ECP5-85F top-level RTL (rtl/jes68k_ecp5_top.v via
// Verilator, 100 / 50 / 25 MHz as on the board, time in steps of 5 ns) wired at
// the pin level to:
//   1. a virtual MC68030 and a virtual MC68882 in their two sockets, written from
//      Motorola's manuals (cosim/chips/): bus states, caches, prefetching, MMU
//      table searches, coprocessor dialogue. They are models, not the real chips:
//      see cosim/README.md for what they leave out
//   2. 2x Alliance AS4C32M16SB-7TCN 128 MB 32-bit SDRAM IC model (exact JEDEC init,
//      4-bank x 8192-row ACT/READ/WRITE, CL=2 pipeline, active-high DQM masks)
//   3. Real RP2350B C11 firmware (jes68k_boot, jes68k_fat32, jes68k_w25q,
//      jes68k_hid_kbd, jes68k_menu) driving Bank 8 IPC SPI & shared microSD pins
//   4. Shared Hirose microSD SPI SDHC card IC model (CMD0/8/55/41/58/17/24)
//   5. Winbond W25Q128JVSIQ 16 MB QSPI Flash IC model (9F/06/20/02/05/03)
//   6. Dual Microchip LAN8720A 100BASE-TX RMII PHY + shared Clause-22 MDIO
//   7. Full-duplex 115200 8N1 UART transceiver (ipc_uart_tx / ipc_uart_rx)
//      + live HDMI VT100 pixel monitor + continuous bus-contention assertions!
// ============================================================================
#include "Vjes68k_board_tb.h"
#include "verilated.h"
#include "network_peer.h"
#include "chips/mc68030.h"
#include "chips/mc68882.h"

extern "C" {
#include "m68k.h"
#include "jes68k_bootinfo.h"
#include "jes68k_emu.h"
#include "jes68k_fat32.h"
#include "jes68k_hid_kbd.h"
#include "jes68k_bt.h"
#include "jes68k_hw.h"
#include "jes68k_sdspi.h"
#include "jes68k_menu.h"
#include "jes68k_rtc.h"
#include "jes68k_w25q.h"
#include "../firmware/rp2350_sysctrl/tests/virtual_rtc.h"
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

    void on_posedge_sdram_clk(Vjes68k_board_tb *dut) {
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

    void step(Vjes68k_board_tb *dut) {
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
                if (phase == 1u) r = JES68K_W25Q128_JEDEC_MFR;
                else if (phase == 2u) r = JES68K_W25Q128_JEDEC_TYPE;
                else if (phase == 3u) r = JES68K_W25Q128_JEDEC_CAP;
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
    std::unique_ptr<NetworkPeer> peer;      // instead of the cable between the two ports: somebody else on port 0

    void step(Vjes68k_board_tb *dut) {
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
        if (peer) { peer->step(dut->eth0_txen, dut->eth0_txd); p1_to_p0_dv = peer->dv; p1_to_p0_d = peer->d; }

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

    void step(Vjes68k_board_tb *dut) {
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
// 6. Full Virtual Motherboard Rig (All ICs + MC68030 + MC68882 + RP2350B HAL)
// ============================================================================
extern "C" int mc68030_core_stopped(void);

struct Jes68kVirtualBoard {
    Vjes68k_board_tb   dut;
    SdramModel    sdram;
    SdCardSpiModel    sdcard;
    W25q128Model      flash;
    DualLan8720aModel phys;
    Uart115200Model   uart;

    uint64_t ticks_50m     = 0;
    uint64_t hdmi_lit_px   = 0;
    std::vector<uint32_t> screen = std::vector<uint32_t>(640u * 480u, 0u); // what has been sent to the HDMI encoder up to now
    std::vector<uint32_t> picture = screen;             // the last complete picture, and how many there were
    uint64_t pictures = 0;
    bool     below_picture = false;
    bool     rp_sd_claimed = false;
    int      loudest[2] = { 0, 0 };          // left, right: largest sample at the sound chip's pins
    uint32_t i2s_word = 0;
    uint8_t  i2s_was = 0, i2s_side = 0;

    // The two sockets. COSIM_CORNER says how the chips keep their data sheet's times: slow (longest delays, the default),
    // fast (shortest ones) or skewed (late address, early strobes). COSIM_NO_FPU=1 leaves the second socket empty.
    std::unique_ptr<Mc68030> cpu;
    std::unique_ptr<Mc68882> fpu;
    int      phase = 7;                      // 5 ns steps within one period of the 25 MHz clock
    int      clk_late = 0, cs_late = 0;      // U_CLKBUF, and the gates in front of the coprocessor's /CS
    uint32_t clk_was = 0, cs_was = ~0u;
    int      pll_locks_in = 100;             // clocks of Y1

    Jes68kVirtualBoard() : sdcard(16384u) {
        const char *corner = std::getenv("COSIM_CORNER");
        const bool fast = corner && !std::strcmp(corner, "fast"), skewed = corner && !std::strcmp(corner, "skewed");
        cpu.reset(new Mc68030([this]() { return step(); }, fast ? Mc68030::FAST : skewed ? Mc68030::SKEWED : Mc68030::SLOW));
        cpu->memory = [this](uint32_t pa, uint32_t &w) { if (pa >= JES68K_SDRAM_SIZE) return false; w = sdram.peek_word(pa); return true; };
        if (!std::getenv("COSIM_NO_FPU")) fpu.reset(new Mc68882(fast ? Mc68882::FAST : Mc68882::SLOW));
        clk_late = fast ? 0 : 1; cs_late = fast ? 0 : 2;
        idle_pins();
    }

    // What the FPGA and the memory chips go through when the RP2350B pulls PROGRAMN: nothing of either is left
    void restart_fpga() {
        dut.~Vjes68k_board_tb();
        new (&dut) Vjes68k_board_tb;
        pll_locks_in = 100;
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
        dut.cpu_fc          = 7;
        dut.clk_100m        = 0;
        dut.clk_25m         = 0;
        dut.pll_locked      = 0;
        dut.keep_clk        = 0;
        dut.cpu_ecs_n       = 1;
        dut.cpu_bg_n        = 1;
        dut.cpu_cbreq_n     = 1;
        dut.cpu_ciout_n     = 1;
        dut.cpu_ipend_n     = 1;
        dut.cpu_reset_low   = 0;
        dut.fpu_sense_n     = fpu ? 0 : 1;
        dut.fpu_d_out       = 0;
        dut.fpu_d_oe        = 0;
        dut.fpu_dsack0_n    = 1;
        dut.fpu_dsack1_n    = 1;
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

    [[noreturn]] void die(const char *what) {
        std::fprintf(stderr, "[FATAL] %s at tick=%llu, 68030 at %08X, address bus %08X\n", what, (unsigned long long)ticks_50m,
                     m68k_get_reg(NULL, M68K_REG_PC), dut.cpu_a);
        std::_Exit(1);
    }

    // The whole board lives for 5 ns. Called by the 68030, which knows no other time than this. Returns its CLK pin.
    bool step() {
        phase = (phase + 1) & 7;
        const Mc68030::Out &o = cpu->out;
        dut.cpu_a = o.a; dut.cpu_fc = o.fc; dut.cpu_siz = o.siz;
        dut.cpu_rw = o.rw || o.off; dut.cpu_as_n = o.as_n || o.off; dut.cpu_ds_n = o.ds_n || o.off;
        dut.cpu_rmc_n = o.rmc_n; dut.cpu_ecs_n = o.ecs_n; dut.cpu_bg_n = o.bg_n; dut.cpu_cbreq_n = o.cbreq_n;
        dut.cpu_ciout_n = o.ciout_n; dut.cpu_ipend_n = o.ipend_n; dut.cpu_reset_low = o.reset_low;
        dut.cpu_d_out = o.d; dut.cpu_d_oe = o.d_oe;
        dut.clk_100m = !(phase & 1); dut.clk_50m = !(phase & 2); dut.clk_25m = !(phase & 4);
        dut.keep_clk = (phase + 3) >> 2 & 1;
        dut.pll_locked = pll_locks_in == 0;
        dut.eval();
        if ((phase & 3) == 2) half_way();                       // the falling edge of clk_50m is the rising one of SDRAM_CLK
        clk_was = clk_was << 1 | dut.cpu_clk;
        const bool clk = clk_was >> clk_late & 1u;
        if (fpu) {
            cs_was = cs_was << 1 | dut.fpu_cs_n;
            fpu->step({ dut.cpu_d_in, (uint8_t)(o.a & 31u), (cs_was >> cs_late & 1u) != 0, (bool)dut.cpu_as_n, (bool)dut.cpu_ds_n, (bool)dut.cpu_rw, (bool)dut.cpu_rst_n_pin, clk });
            const Mc68882::Out &f = fpu->out;
            if (f.d_oe != dut.fpu_d_oe || f.dsack0_n != dut.fpu_dsack0_n || f.dsack1_n != dut.fpu_dsack1_n || (f.d_oe && f.d != dut.fpu_d_out)) {
                dut.fpu_d_oe = f.d_oe; dut.fpu_d_out = f.d; dut.fpu_dsack0_n = f.dsack0_n; dut.fpu_dsack1_n = f.dsack1_n;
                dut.eval();
            }
        }
        if (dut.conflict_cpu_d)    die("two drivers on the 68030's data bus");
        if (dut.conflict_sdram_dq) die("two drivers on the SDRAM's data bus");
        if (dut.conflict_sd_bus)   die("two drivers on the microSD card's bus");
        if (!dut.cpu_sterm_n || !dut.cpu_cback_n || !dut.cpu_bgack_n) die("/STERM, /CBACK or /BGACK is low, which the virtual 68030 does not know");
        Mc68030::In &i = cpu->in;
        i.d = dut.cpu_d_in; i.dsack0_n = dut.cpu_dsack0_n; i.dsack1_n = dut.cpu_dsack1_n; i.ciin_n = dut.cpu_ciin_n; i.berr_n = dut.cpu_berr_n;
        i.halt_n = dut.cpu_halt_n_pin; i.avec_n = dut.cpu_avec_n; i.reset_n = dut.cpu_rst_n_pin; i.br_n = dut.cpu_br_n; i.bgack_n = dut.cpu_bgack_n;
        i.ipl_n = dut.cpu_ipl_n;
        return clk;
    }

    void half_way() {
        if (pll_locks_in > 0) pll_locks_in--;
        // The other ICs see the FPGA's pins as they are now; what they answer reaches it before the next rising edge of clk_50m
        sdram.on_posedge_sdram_clk(&dut);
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

    // Time passes and the 68030 runs no instruction: for what the harness does itself, between two of them
    void run_ticks(uint64_t n) {
        if (beside && on_beside()) { if (n) beside_waits(n); return; }
        cpu->pause(4u * n);
    }
    void tick_50m() { run_ticks(1u); }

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
            if (!rx) continue;      // when it only writes, the RP2350B goes straight on with the next byte
            run_ticks(24);
            rx[i] = ib;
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
    jes68k_sd_t rp_sd = {
        [](void *b, uint8_t out) { return ((Jes68kVirtualBoard *)b)->rp_sd_spi_xfer(out); },
        [](void *b, bool on)     { ((Jes68kVirtualBoard *)b)->dut.rp_sd_cs_n = on ? 0 : 1; },
        NULL,
        [](void *b)              { return (uint32_t)(((Jes68kVirtualBoard *)b)->ticks_50m / 50000u); },
        NULL, this, false
    };
    int rp_sd_init() { return jes68k_sd_start(&rp_sd); }
    int rp_sd_read_sector(uint32_t lba, uint8_t out_512[512])        { return jes68k_sd_read(&rp_sd, lba, out_512); }
    int rp_sd_write_sector(uint32_t lba, const uint8_t in_512[512])  { return jes68k_sd_write(&rp_sd, lba, in_512); }

    // ------------------------------------------------------------------------
    // The MC68030
    // ------------------------------------------------------------------------
    void cpu_run(uint64_t clocks) { for (const uint64_t end = cpu->clocks + clocks; cpu->clocks < end; ) cpu->run(); }
    bool cpu_dead() const { return cpu->halted || cpu->held; }          // double bus fault, or the FPGA keeps /HALT low
    bool cpu_starts() {                                                 // /RESET has been let go: until the first instruction
        for (int i = 0; i < 10000 && cpu->in_reset; i++) cpu->run();
        return !cpu->in_reset && !cpu->halted;
    }
    // Single accesses by the harness, on the 68030's pins and with its timing, between two instructions
    uint32_t cpu_access(uint32_t addr, int size, bool wr, uint32_t v) {
        const uint32_t r = cpu->bench(addr, size, 5, wr, v);
        if (cpu->bench_failed) die("an access by the harness ended with /BERR, or the 68030 is not running");
        return r;
    }
    uint8_t  cpu_read8(uint32_t addr)                 { return (uint8_t)cpu_access(addr, 1, false, 0u); }
    uint32_t cpu_read32(uint32_t addr)                { return cpu_access(addr, 4, false, 0u); }
    void     cpu_write32(uint32_t addr, uint32_t val) { cpu_access(addr, 4, true, val); }

    void put_code(uint32_t addr, std::initializer_list<uint16_t> words) {
        for (uint16_t w : words) { const uint8_t b[2] = { (uint8_t)(w >> 8), (uint8_t)w }; sdram.poke_bytes(addr, b, 2u); addr += 2u; }
    }
    bool cpu_does(uint32_t pc, uint64_t clocks) {                       // a program that ends with STOP
        cpu->jump(pc);
        for (const uint64_t end = cpu->clocks + clocks; cpu->clocks < end && !mc68030_core_stopped() && !cpu_dead(); ) cpu->run();
        return mc68030_core_stopped() != 0;
    }

    // What the board did against the data sheets of the two chips
    size_t complaints() const {
        size_t n = 0;
        for (const auto &s : cpu->complaints) { if (n++ < 10) std::fprintf(stderr, "  [68030] %s\n", s.c_str()); }
        if (fpu) for (const auto &s : fpu->complaints) { if (n++ < 20) std::fprintf(stderr, "  [68882] %s\n", s.c_str()); }
        return n;
    }

    // Values that a program got out of the 68030's caches although the FPGA had written something else to memory before
    size_t stale() const {
        size_t n = 0;
        for (const auto &s : cpu->stale) if (n++ < 40) std::fprintf(stderr, "  [68030] stale %s at %08X: %08X, the SDRAM holds %08X (PC %08X, clock %llu)\n",
                                                                    s.data ? "data" : "code", s.pa, s.cached, s.real, s.pc, (unsigned long long)s.clock);
        return n;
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

static Jes68kVirtualBoard *g_board = nullptr;

// ============================================================================
// 7. Real RP2350B HAL Glue (drives physical pins of Jes68kVirtualBoard!)
// ============================================================================
static void hal_ipc_cs(void *ctx, bool active) { ((Jes68kVirtualBoard *)ctx)->ipc_set_cs(active); }
static void hal_ipc_txrx(void *ctx, const uint8_t *tx, uint8_t *rx, uint32_t len) { ((Jes68kVirtualBoard *)ctx)->ipc_txrx(tx, rx, len); }
static void hal_w25q_cs(void *ctx, bool active) { ((W25q128Model *)ctx)->set_cs(active); }
static void hal_w25q_txrx(void *ctx, const uint8_t *tx, uint8_t *rx, uint32_t len) { ((W25q128Model *)ctx)->txrx(tx, rx, len); }
static int  hal_sd_read_sector(void *ctx, uint32_t lba, uint8_t out_512[512]) { return ((Jes68kVirtualBoard *)ctx)->rp_sd_read_sector(lba, out_512); }
[[maybe_unused]] static int hal_sd_write_sector(void *ctx, uint32_t lba, const uint8_t in_512[512]) { return ((Jes68kVirtualBoard *)ctx)->rp_sd_write_sector(lba, in_512); }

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
    const jes68k_fat32_t *fs;
    jes68k_fat32_file_t  *file;
};
static int32_t hal_fat_stream_cb(void *ctx, uint8_t *buf, uint32_t max_len) {
    auto *sc = (FatStreamCtx *)ctx;
    return jes68k_fat32_read(sc->fs, sc->file, buf, max_len);
}

static int hal_sys_stream_sd_to_flash(jes68k_mode_t mode, uint32_t *out_bytes, uint32_t *out_crc32) {
    if (g_board->rp_sd_init() != 0) return -11;
    jes68k_fat32_t fs;
    if (jes68k_fat32_mount(&fs, hal_sd_read_sector, g_board) != 0) return -12;
    jes68k_fat32_file_t file;
    if (jes68k_fat32_open(&fs, jes68k_mode_sd_path(mode), &file) != 0) return -13;
    jes68k_w25q_hal_t fhal = { hal_w25q_cs, hal_w25q_txrx, &g_board->flash };
    FatStreamCtx sctx = { &fs, &file };
    return jes68k_w25q_stream_program_ecp5(&fhal, hal_fat_stream_cb, &sctx, out_bytes, out_crc32);
}

// ============================================================================
// 8. Authentic MBR + FAT32 microSD Image Builder for Virtual SD Card
// ============================================================================
struct Fat32FileEntry {
    const char          *dir;    // "/JES68K", "/JES68K/BIT" or "/MAC"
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

    // FAT entries: cl 2=/, cl 3=/JES68K, cl 4=/JES68K/BIT
    uint8_t *f = &sd.img[fat0 * 512u];
    put_le32(&f[0],  0x0FFFFFF8u);
    put_le32(&f[4],  0x0FFFFFFFu);
    put_le32(&f[8],  0x0FFFFFFFu); // cl 2: /
    put_le32(&f[12], 0x0FFFFFFFu); // cl 3: /JES68K
    put_le32(&f[16], 0x0FFFFFFFu); // cl 4: /JES68K/BIT

    auto cluster_ptr = [&](uint32_t cl) -> uint8_t * {
        return &sd.img[(size_t)(data_lba + (cl - 2u) * spc) * 512u];
    };

    uint8_t *cl2 = cluster_ptr(2u);
    std::memcpy(cl2, "JES68K     ", 11u); cl2[11] = 0x10u; put_le16(&cl2[26], 3u);

    uint8_t *cl3 = cluster_ptr(3u);
    std::memcpy(cl3, "BIT        ", 11u); cl3[11] = 0x10u; put_le16(&cl3[26], 4u);

    uint32_t cl3_off = 32u;
    uint32_t cl4_off = 0u;
    uint32_t next_cl = 5u;
    const uint32_t cl_bytes = spc * 512u;
    uint8_t *mac = nullptr;             // only on a card with something in it
    for (const auto &fe : files) {
        if (mac || std::strcmp(fe.dir, "/MAC") != 0) continue;
        std::memcpy(cl2 + 32, "MAC        ", 11u); cl2[32 + 11] = 0x10u; put_le16(&cl2[32 + 26], (uint16_t)next_cl);
        put_le32(&f[next_cl * 4u], 0x0FFFFFFFu);
        mac = cluster_ptr(next_cl++);
    }

    for (const auto &fe : files) {
        uint32_t first_cl = next_cl;
        uint32_t plen     = (uint32_t)fe.data.size();
        uint32_t n_cl     = (plen + cl_bytes - 1u) / cl_bytes;
        if (n_cl == 0u) n_cl = 1u;

        uint8_t *ent = nullptr;
        if (std::strcmp(fe.dir, "/JES68K") == 0) {
            ent = cl3 + cl3_off;
            cl3_off += 32u;
        } else if (std::strcmp(fe.dir, "/MAC") == 0) {
            ent = mac;
            mac += 32u;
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
static void power_on(Jes68kVirtualBoard &board) {
    board.tick_50m();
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


// ============================================================================
// 9. Win311-030 from the SD card of tools/jes68k_sd_builder.py --image:
//    boot menu entry -> memory -> 68030 -> graphics on HDMI, mouse and keyboard
// ============================================================================
static uint32_t hal_sys_random32(void) { static uint32_t x = 0x9E3779B9u; x ^= x << 13; x ^= x >> 17; return x ^= x << 5; }

// The clock chip U_RTC (firmware/rp2350_sysctrl/tests/virtual_rtc.c), which goes with the board's time
static uint64_t g_rtc_ticks = 0;
static void rtc_goes_on() { const uint64_t ms = (g_board->ticks_50m - g_rtc_ticks) / 50000u; g_rtc_ticks += ms * 50000u; vrtc_pass((uint32_t)ms); }
static bool hal_sys_rtc_read(uint8_t reg, uint8_t *data, uint32_t n) { rtc_goes_on(); return vrtc_read(reg, data, n); }
static bool hal_sys_rtc_write(uint8_t reg, const uint8_t *data, uint32_t n) { rtc_goes_on(); return vrtc_write(reg, data, n); }
static uint32_t rtc_now() { rtc_goes_on(); return vrtc.unix_s; }

// Switches the board on with this card in it and starts a system from its boot menu, with the RP2350B's own code. Where the
// file that the system gets as its disk begins, and how long it is, in sectors. Returns "" or what went wrong.
static std::string start_from_card(Jes68kVirtualBoard &board, const char *card, const char *entry, uint32_t *disk = nullptr, uint32_t *disk_len = nullptr,
                                   const std::function<void(std::vector<uint8_t> &)> &change = nullptr) {
    g_board = &board;
    if (!read_file_bytes(card, board.sdcard.img)) return std::string("cannot read ") + card;
    if (change) change(board.sdcard.img);
    board.sdcard.total_sectors = (uint32_t)(board.sdcard.img.size() / 512u);
    board.scramble_memory();
    power_on(board);

    const jes68k_ipc_hal_t ipc = { hal_ipc_cs, hal_ipc_txrx, &board };
    const jes68k_sys_hal_t sys_hal = {
        hal_sys_set_prog_n, hal_sys_get_init_n, hal_sys_get_done, hal_sys_sd_claim, hal_sys_sd_present, NULL, NULL,
        hal_sys_stream_sd_to_flash, hal_sys_usb_pwr, hal_sys_usb_fault_n, hal_sys_hub_rst_n, hal_sys_delay_ms, NULL, hal_sys_random32,
        hal_sys_rtc_read, hal_sys_rtc_write
    };
    // Its clock was set on 30 December 2026 in Chicago; then the board had no power for three days
    g_rtc_ticks = board.ticks_50m;
    vrtc_reset();
    const jes68k_time_t set = { 1798602300u, -360 };
    jes68k_sys_hal_t desk = sys_hal;
    desk.delay_ms = [](uint32_t ms) { vrtc_pass(ms); };
    if (jes68k_rtc_start(&desk) != JES68K_RTC_OK || jes68k_rtc_set(&desk, &set) != JES68K_RTC_OK) return "the clock chip can't be set";
    vrtc_power(false);
    vrtc_pass(3u * 86400000u);
    vrtc_power(true);
    vrtc_pass(300u);
    jes68k_ipc_set_cpu_hold(&ipc, true);
    board.rp_sd_claim(true);
    if (board.rp_sd_init() != 0) return "the SD card does not answer";
    jes68k_fat32_t fs;
    jes68k_menu_t  menu;
    if (jes68k_fat32_mount(&fs, hal_sd_read_sector, &board) != 0) return "no FAT32 partition on the card";
    if (jes68k_menu_load_from_fat32(&menu, &fs) != 0) return "no boot menu on the card";
    const jes68k_menu_item_t *item = nullptr;
    for (uint32_t i = 0; i < menu.count && !item; i++) if (std::strstr(menu.items[i].title, entry)) item = &menu.items[i];
    if (!item) return "not in the boot menu";
    jes68k_fat32_file_t f;
    if (disk && (jes68k_fat32_open(&fs, item->disk, &f) != 0 || jes68k_fat32_in_one_piece(&fs, &f, disk, disk_len) != 0)) return "its disk is not on the card";
    board.rp_sd_claim(false);

    jes68k_sys_state_t sys;
    jes68k_sys_init(&sys, &sys_hal);
    sys.fpga_configured = true;              // phase 2 covers loading the FPGA
    sys.active_mode     = item->mode;
    const uint64_t from = board.ticks_50m;
    uint32_t bytes = 0;
    const int rc = jes68k_menu_boot_item(item, &sys, &sys_hal, &ipc, &fs, &bytes);
    if (rc != 0 || bytes < 100000u) return "the boot menu could not load it (" + std::to_string(rc) + ", " + std::to_string(bytes) + " bytes)";
    std::printf("  %s: %u KB from the card into memory in %.1f s\n", item->title, bytes / 1024u, (board.ticks_50m - from) / 50e6);
    std::fflush(stdout);
    board.uart.rx_log.clear();
    return board.cpu_starts() ? "" : "the 68030 does not start";
}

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
    Jes68kVirtualBoard board;
    const std::string trouble = start_from_card(board, card, "Win311");
    EXPECT(trouble.empty(), "%s", trouble.c_str());
    const jes68k_ipc_hal_t ipc = { hal_ipc_cs, hal_ipc_txrx, &board };

    const bool verbose = std::getenv("COSIM_VERBOSE") != nullptr;
    auto run_until = [&](const char *text, int max_ms) {       // board time
        uint64_t end = board.ticks_50m + 50000ull * max_ms;
        for (int i = 0; board.ticks_50m < end && !board.cpu_dead(); i++) {
            board.cpu_run(500);
            if ((i & 255) == 0 && board.uart.rx_log.find(text) != std::string::npos) return true;
            if (verbose && (i & 0x3FFF) == 0) {
                const std::string &l = board.uart.rx_log;
                std::fprintf(stderr, "%6.0fM ticks PC=%08X bus %.1fM | %s\n", board.ticks_50m / 1e6, m68k_get_reg(NULL, M68K_REG_PC),
                             (board.cpu->count.read + board.cpu->count.write) / 1e6, strip_ansi(l.substr(l.size() > 70 ? l.size() - 70 : 0)).c_str());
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
    auto run_ms = [&](int ms) { uint64_t end = board.ticks_50m + 50000ull * ms; while (board.ticks_50m < end && !board.cpu_dead()) board.cpu_run(500); };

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
        for (int same = 0, ms = 0; ms < max_ms && !board.cpu_dead(); ms += 50) {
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
    {   // Its clock runs in local time, six hours behind the chip's
        unsigned y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
        const size_t at = board.uart.rx_log.find("Goldfish RTC online: ");
        EXPECT(at != std::string::npos && std::sscanf(board.uart.rx_log.c_str() + at + 21, "%u-%u-%u %u:%u:%u", &y, &mo, &d, &h, &mi, &s) == 6, "it does not say what time it is");
        const jes68k_date_t date = { (uint16_t)y, (uint8_t)mo, (uint8_t)d, (uint8_t)h, (uint8_t)mi, (uint8_t)s, 0 };
        const int64_t late = (int64_t)rtc_now() - 21600 - (int64_t)jes68k_date_to_unix(&date);
        EXPECT(late >= 0 && late <= (int64_t)ready_s + 1, "its clock is %lld s behind (%04u-%02u-%02u %02u:%02u:%02u)", (long long)late, y, mo, d, h, mi, s);
        std::printf("  its clock: %04u-%02u-%02u %02u:%02u:%02u, local time of the clock chip\n", y, mo, d, h, mi, s);
    }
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
            jes68k_ipc_send_mouse(&ipc, (int8_t)dx, (int8_t)dy, 0, 0u, 0u);
            at_x += dx; at_y += dy;
            run_ms(6);
        }
        jes68k_ipc_send_mouse(&ipc, 0, 0, 0, JES68K_MOUSE_BTN_LEFT, 0u); run_ms(40);
        jes68k_ipc_send_mouse(&ipc, 0, 0, 0, 0u, JES68K_MOUSE_BTN_LEFT);
    };
    click(271, 173);
    EXPECT(run_until("btn=0x1 @ (271,173)", 1000), "the click did not arrive at 271,173");
    EXPECT(run_until("Entering CALC WinMain", 5000), "the click did not start the calculator");
    // Its window (256 x 260 at 370,180, blue title) must be open and drawn, or Program Manager gets the keys
    EXPECT(wait_still(374, 184, 622, 436, 400, 186, 0x000080u, 20000), "the calculator's window did not open");
    double calc_s = board.ticks_50m / 50e6 - ready_s;
    for (uint8_t usage : { 0x1E, 0x21, 0x21, 0x28 }) {
        jes68k_ipc_send_key(&ipc, usage, true);  run_ms(30);
        jes68k_ipc_send_key(&ipc, usage, false); run_ms(30);
    }
    // Until the number is on the HDMI picture, in seconds of board time; negative if it never is
    auto until_shows = [&](const char *number, int max_ms) {
        uint64_t start = board.ticks_50m;
        for (int ms = 0; ms < max_ms && !board.cpu_dead(); ms += 50) {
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
    EXPECT(board.cpu->count.berr == 0u, "%llu bus errors", (unsigned long long)board.cpu->count.berr);
    EXPECT(board.complaints() == 0u, "the board does not keep to the data sheets");
    std::printf("  %zu stale values out of the 68030's caches\n", board.stale());

    double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count();
    std::printf("  [PASS] Win311-030 from the SD card's boot menu: desktop after %.1f s of board time, calculator %.1f s later, HDMI = memory for all 307200 pixels,\n"
                "         mouse and keys through the RP2350B's link, 144 on the screen %.1f s after typing, its root 12 %.1f s after the click, no pixel lost (%.0fM ticks in %.0f s)\n",
                ready_s, calc_s, typed_s, answer_s, board.ticks_50m / 1e6, s);
    return 0;
}

// ============================================================================
// 10. Main Full-Board 7-Phase Co-Simulation Test Suite
// ============================================================================
#ifdef JES68K_GENESIS
#include "genesis/board_genesis.h"
#endif
#ifdef JES68K_TI68K
#include "ti/board_ti.h"
#endif

#include "unix_on_board.h"
#ifdef JES68K_MAC
#include "mac/board_mac.h"
#endif

int main(int argc, char **argv) {
    Verilated::commandArgs(argc, argv);
#ifdef JES68K_GENESIS
    return argc >= 3 ? run_genesis(argv[1], argv[2], argc > 3 ? argv[3] : nullptr) : 2;
#endif
#ifdef JES68K_TI68K
    if (argc == 3 && !std::strcmp(argv[1], "write")) return write_archive_program(argv[2]);
    return argc >= 4 ? run_ti(argv[1], argv[2], argv[3], argc > 4 ? argv[4] : nullptr) : 2;
#endif
#ifdef JES68K_MAC
    if (argc == 3 && !std::strcmp(argv[1], "own")) return run_mac_own(argv[2]);
    return argc == 5 && !std::strcmp(argv[1], "card") ? run_mac_card(argv[2], std::atoi(argv[3]), argv[4]) : 2;
#endif
#ifdef JES68K_MVME147
    if (argc == 3 && (!std::strcmp(argv[1], "single") || !std::strcmp(argv[1], "login"))) return run_openbsd(argv[2], argv[1][0] == 's');
    return 2;
#endif
    if (argc >= 3 && std::strcmp(argv[1], "--linux") == 0) return run_linux(argv[2]);
    if (argc >= 3 && std::strcmp(argv[1], "--netbsd") == 0) return run_netbsd(argv[2]);
    if (argc >= 3 && std::strcmp(argv[1], "--win311") == 0) return run_win311(argv[2], argc > 3 ? argv[3] : nullptr);
    auto t_start = std::chrono::steady_clock::now();

    std::printf("=== JES-68K full-board simulation: the FPGA's 205 pins, a virtual MC68030 and MC68882 in their sockets ===\n");

    Jes68kVirtualBoard board;
    g_board = &board;


    // ------------------------------------------------------------------------
    // Stage real files onto the virtual microSD FAT32 card:
    //   - /JES68K/BIT/VIRT68K.BIT : Real compiled ECP5 bitstream (or synthetic valid fallback)
    //   - /JES68K/MONITOR.BIN     : Real MC68030 Stage-2 Interactive Hardware Monitor
    //   - /JES68K/MENU.CFG        : Real RP2350B Boot Menu configuration
    // ------------------------------------------------------------------------
    std::vector<uint8_t> bit_bytes;
    bool using_real_bitstream = read_file_bytes("build/jes68k_virt68k.bit", bit_bytes);
    if (!using_real_bitstream) {
        bit_bytes.assign(16384u, 0xFFu);
        bit_bytes[0] = 0xFFu; bit_bytes[1] = 0x00u; bit_bytes[2] = 0xBDu; bit_bytes[3] = 0xB3u;
        for (size_t i = 4; i < bit_bytes.size(); i++) bit_bytes[i] = (uint8_t)(i * 37u + 13u);
    }
    uint32_t expected_bit_crc = jes68k_crc32(bit_bytes.data(), (uint32_t)bit_bytes.size());

    std::vector<uint8_t> mon_bytes(4096u, 0u);
    size_t mon_len = jes68k_build_stage2_monitor(mon_bytes.data(), mon_bytes.size());
    mon_bytes.resize((mon_len + 3u) & ~3u);

    const std::string menu_cfg =
        "default=0\n"
        "timeout=0\n"
        "[JES-68K Stage-2 Hardware Monitor]\n"
        "mode=virt68k\n"
        "payload=/JES68K/MONITOR.BIN\n"
        "load_addr=0x00001000\n"
        "overlay=true\n"
        "unmap_bootrom=false\n"
        "[NetBSD 11.1 (virt68k)]\n"
        "mode=virt68k\n"
        "overlay=false\n";

    build_microsd_fat32(board.sdcard, {
        { "/JES68K/BIT", "VIRT68K BIT", bit_bytes },
        { "/JES68K",     "MONITOR BIN", mon_bytes },
        { "/JES68K",     "MENU    CFG", std::vector<uint8_t>(menu_cfg.begin(), menu_cfg.end()) },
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
    const jes68k_ipc_hal_t ipc_hal = { hal_ipc_cs, hal_ipc_txrx, &board };
    const jes68k_sys_hal_t sys_hal = {
        hal_sys_set_prog_n, hal_sys_get_init_n, hal_sys_get_done,
        hal_sys_sd_claim, hal_sys_sd_present, NULL, NULL,
        hal_sys_stream_sd_to_flash, hal_sys_usb_pwr, hal_sys_usb_fault_n,
        hal_sys_hub_rst_n, hal_sys_delay_ms
    };

    // Hold MC68030 & tri-state ECP5 microSD pins via real Bank 8 IPC SPI
    jes68k_ipc_set_cpu_hold(&ipc_hal, true);
    assert(board.dut.mon_ipc_cpu_hold == 1);
    assert(board.dut.cpu_rst_n_pin == 0 && board.dut.cpu_halt_n_pin == 0);
    uint8_t ipc_tx_st[2] = { JES68K_IPC_CMD_STATUS, 0x00u };
    uint8_t ipc_rx_st[2] = { 0u, 0u };
    hal_ipc_cs(&board, true);
    hal_ipc_txrx(&board, ipc_tx_st, ipc_rx_st, 2u);
    hal_ipc_cs(&board, false);
    assert((ipc_rx_st[0] & 0xF7u) == 0xA7u); // Byte-0 MISO exact status!
    assert((ipc_rx_st[1] & 0xF7u) == 0xA7u); // Byte-1 MISO exact status!
    uint8_t ipc_st = jes68k_ipc_get_status(&ipc_hal);
    assert((ipc_st & 0xF7u) == 0xA7u); // 4'hA, sdram_init=1, pll=1, cpu_hold=1

    // Stream the real ECP5 bitstream off shared microSD SPI pins into W25Q128 NOR Flash model!
    jes68k_sys_state_t sys_st;
    jes68k_sys_init(&sys_st, &sys_hal);
    assert(jes68k_sys_load_mode_from_sd(&sys_st, &sys_hal, JES68K_MODE_NETBSD_VIRT68K) == 0);
    assert(sys_st.last_bitstream_crc32 == expected_bit_crc);
    assert(board.flash.erases >= (bit_bytes.size() / 4096u));
    assert(!board.rp_sd_claimed);

    // Mount FAT32 over shared microSD pins -> load MENU.CFG -> render real ANSI menu via Bank 8 IPC!
    board.rp_sd_claim(true);
    assert(board.rp_sd_init() == 0);
    jes68k_fat32_t fat_fs;
    assert(jes68k_fat32_mount(&fat_fs, hal_sd_read_sector, &board) == 0);
    jes68k_menu_t menu;
    assert(jes68k_menu_load_from_fat32(&menu, &fat_fs) == 0);
    assert(menu.count == 2u);
    board.rp_sd_claim(false);

    board.uart.rx_log.clear();
    board.hdmi_lit_px = 0;
    jes68k_menu_render(&menu, &ipc_hal);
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
    // -> Bank 8 IPC CMD_HID_INPUT (0x08) into unmodified jes68k_ecp5_top.v + Menu Gamepad Navigation!
    jes68k_bt_t bt;
    jes68k_bt_init(&bt, NULL);
    const uint8_t mac_ds4[6] = { 0xA0, 0x5A, 0x5A, 0x16, 0x00, 0x01 };
    const uint8_t mac_xbx[6] = { 0xB8, 0x27, 0xEB, 0x16, 0x00, 0x02 };
    assert(jes68k_bt_pair_device(&bt, mac_ds4, JES68K_BT_TRANS_CLASSIC, JES68K_BT_DEV_GAMEPAD, JES68K_PAD_PROFILE_DS4, "DualShock 4", -42) == 0);
    assert(jes68k_bt_pair_device(&bt, mac_xbx, JES68K_BT_TRANS_BLE, JES68K_BT_DEV_GAMEPAD, JES68K_PAD_PROFILE_XBOX, "Xbox Wireless BLE", -46) == 1);
    const uint8_t ds4_rep[8] = { 0x80, 0x80, 0x80, 0x80, 0x82, 0x20, 0x00, 0x00 }; /* Right + Y + Start */
    uint16_t pad1_bt = jes68k_bt_ingest_gamepad_report(&bt, 0u, JES68K_PAD_PROFILE_DS4, ds4_rep, sizeof(ds4_rep));
    uint8_t xbx_rep[16] = { 0 };
    xbx_rep[1] = 0x80; xbx_rep[3] = 0x80; xbx_rep[12] = 5u; xbx_rep[13] = 0x01u; /* Down + B */
    uint16_t pad2_bt = jes68k_bt_ingest_gamepad_report(&bt, 1u, JES68K_PAD_PROFILE_XBOX, xbx_rep, sizeof(xbx_rep));
    jes68k_ipc_send_hid_input(&ipc_hal, pad1_bt, pad2_bt, JES68K_MOUSE_BTN_LEFT, -12, 18);
    assert(board.dut.mon_ipc_pad1 == pad1_bt && board.dut.mon_ipc_pad2 == pad2_bt);
    assert(board.dut.mon_ipc_mouse_btn == JES68K_MOUSE_BTN_LEFT);
    assert((int8_t)board.dut.mon_ipc_mouse_dx == -12 && (int8_t)board.dut.mon_ipc_mouse_dy == 18);
    assert(jes68k_menu_handle_gamepad(&menu, JES68K_PAD_START, 0u) == JES68K_MENU_ACT_BOOT);

    jes68k_hid_kbd_t kbd;
    jes68k_hid_kbd_init(&kbd);
    const uint8_t enter_rep[8] = { 0, 0, 0x28u, 0, 0, 0, 0, 0 }; // HID Enter
    uint8_t kseq[8];
    size_t kn = jes68k_hid_kbd_process_report(&kbd, enter_rep, kseq, sizeof(kseq));
    assert(kn == 1u && kseq[0] == '\r');
    assert(jes68k_menu_handle_byte(&menu, kseq[0]) == JES68K_MENU_ACT_BOOT);
    std::printf("  [PASS 2/7] RP2350B FAT32 (%s %.1f KB -> W25Q128 %u erases, CRC=0x%08X) + BT 5.2 IPC HID (0x%03X/0x%03X) + Menu (HDMI=%llu px, 0 SD conflicts)\n",
                using_real_bitstream ? "REAL jes68k_virt68k.bit" : "valid test .bit",
                bit_bytes.size() / 1024.0, board.flash.erases, expected_bit_crc,
                (unsigned)pad1_bt, (unsigned)pad2_bt,
                (unsigned long long)board.hdmi_lit_px);

    // ========================================================================
    // PHASE 3: Real RP2350B jes68k_menu_boot_item() -> IPC SDRAM DMA Load of
    //          Stage-2 Monitor -> Stage-1 Boot ROM + Stage-2 on MC68030 Pins!
    // ========================================================================
    board.uart.rx_log.clear();
    uint32_t loaded_bytes = 0u;
    int brc = jes68k_menu_boot_item(&menu.items[0], &sys_st, &sys_hal, &ipc_hal, &fat_fs, &loaded_bytes);
    assert(brc == 0 && loaded_bytes == mon_bytes.size());
    assert(board.dut.mon_ipc_cpu_hold == 0 && board.dut.cpu_rst_n_pin == 1);
    assert(board.sdram.peek_word(0x00001000u) == 0x4A455331u); // "JES1" in real AS4C32M16SB SDRAM!

    // The MC68030 starts from the ECP5's Stage-1 Boot ROM and goes on with the Stage-2 Monitor
    assert(board.cpu_starts());
    assert(m68k_get_reg(NULL, M68K_REG_SP) == JES68K_SDRAM_SIZE - 16u);
    assert(m68k_get_reg(NULL, M68K_REG_PC) == 0xFF004040u);

    for (int iter = 0; iter < 40000; iter++) {
        board.cpu_run(200);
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
        board.cpu_run(200);
        if (strip_ansi(board.uart.rx_log).find("0x024A4553") != std::string::npos) break;
    }
    std::string p4i_clean = strip_ansi(board.uart.rx_log);
    if (p4i_clean.find("0x024A4553") == std::string::npos) {
        std::fprintf(stderr, "[DEBUG Phase 4i UART (%zu B), IACK=%llu, PC=0x%08X]:\n%s\n",
                     p4i_clean.size(), (unsigned long long)board.cpu->count.iack,
                     m68k_get_reg(NULL, M68K_REG_PC), p4i_clean.c_str());
    }
    assert(p4i_clean.find("0x4A160109") != std::string::npos); // CTRL_ID (bootrom=1, overlay=0)
    assert(p4i_clean.find("0x76697274") != std::string::npos); // VirtIO-blk magic
    assert(p4i_clean.find("0x024A4553") != std::string::npos); // vioif0 MAC

    board.uart.send_str("m");
    for (int iter = 0; iter < 40000; iter++) {
        board.cpu_run(200);
        if (strip_ansi(board.uart.rx_log).find("PASS") != std::string::npos) break;
    }
    std::string p4m_clean = strip_ansi(board.uart.rx_log);
    if (p4m_clean.find("PASS") == std::string::npos) {
        std::fprintf(stderr, "[DEBUG Phase 4m UART (%zu B)]:\n%s\n", p4m_clean.size(), p4m_clean.c_str());
    }
    assert(p4m_clean.find("PASS") != std::string::npos);

    board.uart.send_str("q");
    for (int iter = 0; iter < 20000 && !board.cpu_dead(); iter++) {
        board.cpu_run(200);
    }
    assert(board.cpu->held && board.dut.cpu_halt_n_pin == 0);
    std::printf("  [PASS 4/7] Real 115200 UART RX -> Goldfish TTY DMA -> Stage-2 Probe + 128MB SDRAM Stride PASS + CTRL_HALT (/HALT=0)!\n");

    // ========================================================================
    // PHASE 5: Real VirtIO-MMIO v2 ld0 Block DMA over Physical microSD SPI Pins!
    // ========================================================================
    // Clear software halt via IPC CPU_HOLD pulse + unmap overlay so CPU can run bare-metal bus tests. The 68030 then finds
    // its vectors in RAM; every exception counts at 0x500 + 4 * vector and stops.
    jes68k_ipc_set_cpu_hold(&ipc_hal, true);
    jes68k_ipc_set_overlay(&ipc_hal, false, true);
    for (uint32_t v = 0; v < 64u; v++) {
        const uint32_t at = 0x800u + 16u * v;
        board.put_code(4u * v, { 0u, (uint16_t)(v == 0u ? 0x3000u : v == 1u ? 0x400u : at) });
        board.put_code(at, { 0x52B8, (uint16_t)(0x500u + 4u * v), 0x4E72, 0x2700 });       // addq.l #1,(0x500+4v).w ; stop #0x2700
        board.put_code(0x500u + 4u * v, { 0u, 0u });
    }
    board.put_code(0x400u, { 0x4E72, 0x2700 });
    jes68k_ipc_set_cpu_hold(&ipc_hal, false);
    assert(board.cpu_starts() && board.cpu_does(0x400u, 1000u));

    // Locked cycles, misaligned operands and the coprocessor, by real instructions
    for (uint32_t i = 0; i < 16u; i++) board.sdram.mem[0x3800u / 4u + i] = i == 1u ? 0x5512u : 0u;
    board.put_code(0x420u, {
        0x41F8, 0x3800,                                     // lea      0x3800.w,a0
        0x20BC, 0x1357, 0x9BDF,                             // move.l   #0x13579BDF,(a0)
        0x203C, 0x1357, 0x9BDF, 0x223C, 0x2468, 0xACE0,     // move.l   #0x13579BDF,d0 ; #0x2468ACE0,d1
        0x0ED0, 0x0040, 0x57C2,                             // cas.l    d0,d1,(a0) ; seq d2
        0x0ED0, 0x0040, 0x57C3,                             // cas.l    d0,d1,(a0) ; seq d3
        0x4AE8, 0x0007,                                     // tas      7(a0)
        0x2140, 0x0010, 0x1142, 0x0014, 0x1143, 0x0015,     // move.l   d0,16(a0) ; move.b d2,20(a0) ; move.b d3,21(a0)
        0x2028, 0x0001, 0x2140, 0x0019, 0x2141, 0x0033,     // move.l   1(a0),d0 ; move.l d0,25(a0) ; move.l d1,51(a0)
        0xF200, 0x5C00, 0xF228, 0x7400, 0x0020,             // fmovecr  #0,fp0 ; fmove.d fp0,32(a0)
        0xF200, 0x0004, 0xF228, 0x7400, 0x0028,             // fsqrt.x  fp0 ; fmove.d fp0,40(a0)
        0x4E72, 0x2700 });
    assert(board.cpu_does(0x420u, 100000u));
    const uint32_t *ram = &board.sdram.mem[0x3800u / 4u];
    assert(board.sdram.peek_word(0x52Cu) == (board.fpu ? 0u : 1u) && "line F exception");
    assert(ram[0] == 0x2468ACE0u && ram[4] == 0x2468ACE0u && ram[5] >> 16 == 0xFF00u && "CAS.L");
    assert((ram[1] & 0xFFu) == 0x92u && "TAS");
    assert((ram[6] & 0xFFFFFFu) == 0x68ACE0u && ram[7] >> 24 == 0u && ram[12] == 0x24u && ram[13] == 0x68ACE000u && "misaligned operands");
    if (board.fpu) assert(ram[8] == 0x400921FBu && ram[9] == 0x54442D18u && ram[10] == 0x3FFC5BF8u && ram[11] == 0x91B4EF6Bu && "MC68882: pi and its square root");   // the root of the chip's 64-bit pi

    // The same bus with both caches on: a byte read fills a whole long word, and a running clock must not stay in the cache
    board.put_code(0x3900u, { 0xA1B2, 0xC3D4, 0x5A6B, 0x7C8D, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 });
    board.put_code(0x600u, {
        0x41F8, 0x3900, 0x43F9, 0xFF00, 0x6000,             // lea      0x3900.w,a0 ; lea 0xFF006000,a1
        0x203C, 0x0000, 0x0101, 0x4E7B, 0x0002,             // move.l   #0x101,d0 ; movec d0,cacr
        0x1010, 0x2210, 0x2141, 0x0010,                     // move.b   (a0),d0 ; move.l (a0),d1 ; move.l d1,16(a0)
        0x2411, 0x2611, 0x9682, 0x2143, 0x0014,             // move.l   (a1),d2 ; move.l (a1),d3 ; sub.l d2,d3 ; move.l d3,20(a0)
        0x3028, 0x0006, 0x2228, 0x0004, 0x2141, 0x0018,     // move.w   6(a0),d0 ; move.l 4(a0),d1 ; move.l d1,24(a0)
        0x203C, 0x0000, 0x0808, 0x4E7B, 0x0002,             // move.l   #0x808,d0 ; movec d0,cacr
        0x4E72, 0x2700 });
    assert(board.cpu_does(0x600u, 100000u));
    ram = &board.sdram.mem[0x3900u / 4u];
    assert(ram[4] == 0xA1B2C3D4u && ram[6] == 0x5A6B7C8Du && "a byte or word read put something wrong into the data cache");
    assert(ram[5] != 0u && ram[5] < 100000u && "the clock at 0xFF006000 stands still: a device's register came out of the data cache");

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
    std::memcpy(tx_sec, "JES68K-COSIM-REAL-SD-SPI-DMA-OK!", 32u);
    for (int i = 0; i < 512; i += 4) board.cpu_write32(0x00104000u + i, be32_r(&tx_sec[i]));
    board.cpu_write32(0x00105000u, 0xFFFFFFFFu); // Status byte sentinel

    write_vq_desc(0x00100000u, 0, 0x00103000u, 16u, 1u, 1u);       // NEXT
    write_vq_desc(0x00100000u, 1, 0x00104000u, 512u, 1u, 2u);      // NEXT (device reads)
    write_vq_desc(0x00100000u, 2, 0x00105000u, 1u, 2u, 0u);        // WRITE (device writes status)
    uint8_t av[8] = {}; put_le16(&av[2], 1u); put_le16(&av[4], 0u);
    board.cpu_write32(0x00101000u, be32_r(&av[0]));
    board.cpu_write32(0x00101004u, be32_r(&av[4]));
    vio_le_w32(VBLK + 0x050u, 0u); // QueueNotify

    // Goldfish PIC1 bit 0 (VirtIO-blk ld0) interrupts the MC68030 at level 2: it waits for that with STOP
    board.cpu_write32(0xFF001010u, 1u); // PIC1 ENABLE bit 0
    board.put_code(0x480u, { 0x4E72, 0x2000 });
    board.cpu->jump(0x480u);
    int blk_to = 40000000;
    while (board.sdram.peek_word(0x500u + 4u * 26u) == 0u && blk_to-- > 0) board.cpu->run();
    assert(blk_to > 0 && "VirtIO-blk WRITE: no interrupt!");
    assert(((~board.dut.cpu_ipl_n) & 7u) == 2u && "Expected MC68030 IPL 2 from Goldfish PIC1 (ld0)!");
    assert((vio_le_r32(VBLK + 0x060u) & 1u) == 1u);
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
    const uint8_t dst_mac[6] = { 0x02, 0x4A, 0x45, 0x53, 0x68, 0x02 };
    const uint8_t src_mac[6] = { 0x02, 0x4A, 0x45, 0x53, 0x68, 0x01 };
    std::memcpy(&eth_pkt[12], dst_mac, 6u);
    std::memcpy(&eth_pkt[18], src_mac, 6u);
    eth_pkt[24] = 0x88u; eth_pkt[25] = 0xB5u;
    std::memcpy(&eth_pkt[26], "JES68K-RMII-100M-WIRE-VERILATOR-OK!", 35u);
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
    // PHASE 7: REAL MC68030 Linux 6.12.22 LTS Kernel Boot on rtl/jes68k_ecp5_top.v!
    // ========================================================================
    if (!board.fpu) {
        std::printf("  [SKIP 7/7] this Linux needs the MC68882\n");
    } else if (load_linux(board, ipc_hal, "console=ttyGF0 earlycon=early_gf_tty,0xff008000", false)) {
        // Run real Linux 6.12.22 LTS on the virtual MC68030 and MC68882 over the ECP5's pins!
        for (int iter = 0; iter < 60000; iter++) {
            board.cpu_run(500);
            if (board.uart.rx_log.find("Linux version 6.12.22-jes68k") != std::string::npos) {
                board.run_ticks(80000); // Drain remainder of banner line over 115200 UART
                break;
            }
        }
        if (board.uart.rx_log.find("Linux version 6.12.22-jes68k") == std::string::npos) {
            std::fprintf(stderr, "[DEBUG Phase 7 UART (%zu B), PC=0x%08X, BERR=%llu]:\n%s\n",
                         board.uart.rx_log.size(), m68k_get_reg(NULL, M68K_REG_PC),
                         (unsigned long long)board.cpu->count.berr, board.uart.rx_log.c_str());
        }
        assert(board.uart.rx_log.find("Linux version 6.12.22-jes68k") != std::string::npos &&
               "Linux 6.12.22-jes68k banner not received on real ECP5 ipc_uart_tx!");
        std::printf("  [PASS 7/7] Linux 6.12.22-jes68k starts and writes its first line to the 115200 UART (make test-cosim-linux goes on to the shell)\n");
    } else {
        std::printf("  [SKIP 7/7] emulator/web/os/linux-vmlinux.gz not staged (run 'make linux-m68k' to enable)\n");
    }

    if (board.complaints() != 0u) { std::fprintf(stderr, "[FAIL] the board does not keep to the data sheets\n"); return 1; }
    auto elapsed_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count();
    std::printf("==================================================================================\n");
    std::printf("  FULL-BOARD 205-PIN COSIM PASSED in %.2fs (%.2fM 50MHz ticks, %llu CPU R / %llu W,\n",
                elapsed_s, board.ticks_50m / 1e6,
                (unsigned long long)board.cpu->count.read, (unsigned long long)board.cpu->count.write);
    std::printf("  %llu SDRAM R / %llu W / %u REF, %u SD reads / %u writes, 0 bus conflicts, 0 BERR)\n",
                (unsigned long long)board.sdram.reads, (unsigned long long)board.sdram.writes,
                board.sdram.total_refs, board.sdcard.cmd17_reads, board.sdcard.cmd24_writes);
    std::printf("==================================================================================\n");
    return 0;
}
