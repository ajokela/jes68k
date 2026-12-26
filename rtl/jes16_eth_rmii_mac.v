// ============================================================================
// JES-16 (jes68k) — IEEE 802.3 10/100 RMII Ethernet MAC + CRC-32 + MDIO
// Target Hardware: Lattice LFE5U-85F (caBGA-381) <-> Microchip LAN8720A RMII PHY
// Shared 50.000 MHz Reference Clock (Y1 ASE-50.000MHZ-LC-T -> ECP5 G2 & PHY)
//
// Features:
//   - 100BASE-TX (1 dibit / clk_50m) and 10BASE-T (1 dibit / 10 clk_50m)
//   - IEEE 802.3 32-bit CRC (0x04C11DB7 / reflected 0xEDB88320) 2-bit/clk LFSR
//   - TX: Preamble (7x 0x55) + SFD (0xD5), automatic zero-padding to 60 bytes,
//         4-byte FCS append, and mandatory 96-bit Interframe Gap (IFG)
//   - RX: RMII 1.2 lookahead CRS_DV decoder (handles both clean & toggling EOF),
//         SFD sync, on-the-fly CRC-32 validation (residue 0xDEBB20E3), runt/err
//         filtering, and 4-byte FCS stripping into a 2048-byte EBR packet RAM
//   - Clause-22 MDIO controller (~2.08 MHz MDC) + LAN8720A reset & link poller
// ============================================================================
`timescale 1ns/1ps

module jes16_eth_rmii_mac #(
    parameter integer PHY_RST_CYCLES   = 5000,   // 100 us @ 50 MHz (LAN8720A min >= 100 us)
    parameter integer MDIO_POLL_CYCLES = 250000, // 5 ms @ 50 MHz (override small in sim)
    parameter [4:0]   PHY_ADDR         = 5'd0,   // Primary LAN8720A PHYAD0 = 0
    parameter [4:0]   PHY1_ADDR        = 5'd1,   // Secondary LAN8720A PHYAD0 = 1
    parameter         MDIO_ENABLE      = 1'b1,   // 0 on secondary MAC sharing MDIO bus
    parameter         DUAL_PHY_POLL    = 1'b0    // 1 to round-robin poll both PHY0 & PHY1
) (
    input  wire        clk_50m,
    input  wire        rst_n,

    // RMII + Management pins to LAN8720A (ECP5 Bank 1)
    output reg         eth_rst_n,
    output reg         eth_txen,
    output reg  [1:0]  eth_txd,
    input  wire [1:0]  eth_rxd,
    input  wire        eth_crs_dv,
    input  wire        eth_rxer,
    output reg         eth_mdc,
    input  wire        eth_mdio_i,
    output reg         eth_mdio_o,
    output reg         eth_mdio_oe,

    // Link status (live from LAN8720A MDIO polling; PHY1 outputs active when DUAL_PHY_POLL=1)
    output reg         link_up,
    output reg         speed_100,       // 1 = 100BASE-TX, 0 = 10BASE-T
    output reg         full_duplex,
    output reg         link_up_phy1,
    output reg         speed_100_phy1,
    output reg         full_duplex_phy1,
    input  wire        ext_speed_100,   // Used only when MDIO_ENABLE=0 (fed from MAC0 speed_100_phy1)

    // TX Packet Buffer Interface (client writes complete frame into 2KB TX RAM, then pulses tx_start)
    input  wire        tx_ram_we,
    input  wire [10:0] tx_ram_waddr,
    input  wire [7:0]  tx_ram_wdata,
    input  wire        tx_start,
    input  wire [10:0] tx_len,          // Payload length excluding FCS (14..1518)
    output wire        tx_busy,

    // RX Packet Buffer Interface (MAC stores 1 validated frame with FCS stripped; holds until rx_consume)
    output reg         rx_frame_ready,
    output reg  [10:0] rx_frame_len,    // Validated frame length excluding 4-byte FCS
    input  wire [10:0] rx_ram_raddr,
    output reg  [7:0]  rx_ram_rdata,
    input  wire        rx_consume,      // Pulse 1 cycle after DMA reads frame from RX RAM

    // Optional on-demand MDIO management port (priority over background link poller)
    input  wire        mdio_req,
    input  wire        mdio_write,
    input  wire [4:0]  mdio_reg_addr,
    input  wire [15:0] mdio_wdata,
    output reg         mdio_done,
    output reg  [15:0] mdio_rdata,

    // Diagnostic counters
    output reg  [15:0] tx_ok_cnt,
    output reg  [15:0] rx_ok_cnt,
    output reg  [15:0] rx_crc_err_cnt,
    output reg  [15:0] rx_drop_cnt
);

    // ------------------------------------------------------------------------
    // IEEE 802.3 Reflected CRC-32 (2-bit-per-clock RMII dibit LFSR)
    // Polynomial: 0x04C11DB7 -> bit-reflected 0xEDB88320
    // Valid frame + FCS residue: 32'hDEBB20E3 (~32'h2144DF1C)
    // ------------------------------------------------------------------------
    localparam [31:0] CRC32_INIT    = 32'hFFFF_FFFF;
    localparam [31:0] CRC32_RESIDUE = 32'hDEBB_20E3;

    function [31:0] crc32_bit;
        input [31:0] c;
        input        b;
        begin
            crc32_bit = (c[0] ^ b) ? ((c >> 1) ^ 32'hEDB8_8320) : (c >> 1);
        end
    endfunction

    function [31:0] crc32_dibit;
        input [31:0] c;
        input [1:0]  d;
        reg   [31:0] c1;
        begin
            c1          = crc32_bit(c, d[0]);
            crc32_dibit = crc32_bit(c1, d[1]);
        end
    endfunction

    // ------------------------------------------------------------------------
    // RMII 10/100 Baud Tick Generators (1 tick/clk at 100M, 1 tick/10 clks at 10M)
    // Dedicated RX 10BASE-T divider locks to CRS_DV rising edge (mid-symbol @ div=4)!
    // ------------------------------------------------------------------------
    wire      active_speed_100 = MDIO_ENABLE ? speed_100 : ext_speed_100;
    reg [3:0] rmii_div;
    wire      rmii_tx_tick = active_speed_100 ? 1'b1 : (rmii_div == 4'd9);

    always @(posedge clk_50m or negedge rst_n) begin
        if (!rst_n) begin
            rmii_div <= 4'd0;
        end else if (active_speed_100 || rmii_div == 4'd9) begin
            rmii_div <= 4'd0;
        end else begin
            rmii_div <= rmii_div + 4'd1;
        end
    end

    // ------------------------------------------------------------------------
    // 2 KB TX EBR + 4-Slot (8 KB) RX Ring EBR (absorbs 4 back-to-back TCP frames!)
    // ------------------------------------------------------------------------
    reg [7:0] tx_ram [0:2047];
    reg [7:0] rx_ram [0:8191]; // 4 x 2048-byte ring slots (4 DP16KD EBRs)

    reg [10:0] tx_ram_raddr;
    reg [7:0]  tx_ram_rdata;
    always @(posedge clk_50m) begin
        if (tx_ram_we)
            tx_ram[tx_ram_waddr] <= tx_ram_wdata;
        tx_ram_rdata <= tx_ram[tx_ram_raddr];
    end

    reg        rx_ram_we;
    reg [1:0]  rx_wr_slot;
    reg [1:0]  rx_rd_slot;
    reg [2:0]  rx_slot_cnt;
    reg [10:0] rx_slot_len [0:3];
    reg [10:0] rx_ram_waddr;
    reg [7:0]  rx_ram_wdata;

    always @(posedge clk_50m) begin
        if (rx_ram_we)
            rx_ram[{rx_wr_slot, rx_ram_waddr}] <= rx_ram_wdata;
        rx_ram_rdata <= rx_ram[{rx_rd_slot, rx_ram_raddr}];
    end

    // ------------------------------------------------------------------------
    // RMII Transmit FSM (Preamble + SFD + Data + Pad-to-60 + FCS + 96-bit IFG)
    // ------------------------------------------------------------------------
    localparam [2:0]
        TX_IDLE     = 3'd0,
        TX_PREAMBLE = 3'd1,
        TX_DATA     = 3'd2,
        TX_PAD      = 3'd3,
        TX_FCS      = 3'd4,
        TX_IFG      = 3'd5;

    reg [2:0]  tx_state;
    reg [10:0] tx_byte_idx;
    reg [10:0] tx_frame_len;
    reg [5:0]  tx_dibit_cnt;    // Preamble (32), FCS (16), IFG (48)
    reg [1:0]  tx_sub_dibit;    // 0..3 dibits per byte
    reg [7:0]  tx_shift;
    reg [31:0] tx_crc;

    assign tx_busy = (tx_state != TX_IDLE);

    // Select current TX dibit cleanly
    wire [1:0] tx_data_dibit = tx_shift[1:0];
    wire [31:0] tx_fcs_inv   = ~tx_crc;

    always @(posedge clk_50m or negedge rst_n) begin
        if (!rst_n) begin
            tx_state     <= TX_IDLE;
            eth_txen     <= 1'b0;
            eth_txd      <= 2'b00;
            tx_byte_idx  <= 11'd0;
            tx_frame_len <= 11'd0;
            tx_dibit_cnt <= 6'd0;
            tx_sub_dibit <= 2'd0;
            tx_shift     <= 8'h00;
            tx_crc       <= CRC32_INIT;
            tx_ram_raddr <= 11'd0;
            tx_ok_cnt    <= 16'd0;
        end else begin
            case (tx_state)
                TX_IDLE: begin
                    eth_txen <= 1'b0;
                    eth_txd  <= 2'b00;
                    if (tx_start && tx_len >= 11'd14 && tx_len <= 11'd1518) begin
                        tx_frame_len <= tx_len;
                        tx_byte_idx  <= 11'd0;
                        tx_ram_raddr <= 11'd0; // Prefetch byte 0 during preamble
                        tx_dibit_cnt <= 6'd0;
                        tx_crc       <= CRC32_INIT;
                        tx_state     <= TX_PREAMBLE;
                    end
                end

                TX_PREAMBLE: begin
                    if (rmii_tx_tick) begin
                        eth_txen <= 1'b1;
                        // 31 dibits of 2'b01 (7x 0x55 + 3 dibits of 0xD5), then final SFD dibit 2'b11
                        if (tx_dibit_cnt == 6'd31) begin
                            eth_txd      <= 2'b11;
                            tx_shift     <= tx_ram_rdata;
                            tx_ram_raddr <= 11'd1;
                            tx_byte_idx  <= 11'd0;
                            tx_sub_dibit <= 2'd0;
                            tx_state     <= TX_DATA;
                        end else begin
                            eth_txd      <= 2'b01;
                            tx_dibit_cnt <= tx_dibit_cnt + 6'd1;
                        end
                    end
                end

                TX_DATA: begin
                    if (rmii_tx_tick) begin
                        eth_txen <= 1'b1;
                        eth_txd  <= tx_data_dibit;
                        tx_crc   <= crc32_dibit(tx_crc, tx_data_dibit);

                        if (tx_sub_dibit == 2'd3) begin
                            tx_sub_dibit <= 2'd0;
                            if (tx_byte_idx + 11'd1 >= tx_frame_len) begin
                                // Done with payload; pad to 60 bytes if runt
                                if (tx_frame_len < 11'd60) begin
                                    tx_byte_idx <= tx_frame_len;
                                    tx_shift    <= 8'h00;
                                    tx_state    <= TX_PAD;
                                end else begin
                                    tx_dibit_cnt <= 6'd0;
                                    tx_state     <= TX_FCS;
                                end
                            end else begin
                                tx_byte_idx  <= tx_byte_idx + 11'd1;
                                tx_shift     <= tx_ram_rdata;
                                tx_ram_raddr <= tx_byte_idx + 11'd2;
                            end
                        end else begin
                            tx_sub_dibit <= tx_sub_dibit + 2'd1;
                            tx_shift     <= {2'b00, tx_shift[7:2]};
                        end
                    end
                end

                TX_PAD: begin
                    if (rmii_tx_tick) begin
                        eth_txen <= 1'b1;
                        eth_txd  <= 2'b00;
                        tx_crc   <= crc32_dibit(tx_crc, 2'b00);

                        if (tx_sub_dibit == 2'd3) begin
                            tx_sub_dibit <= 2'd0;
                            if (tx_byte_idx + 11'd1 >= 11'd60) begin
                                tx_dibit_cnt <= 6'd0;
                                tx_state     <= TX_FCS;
                            end else begin
                                tx_byte_idx <= tx_byte_idx + 11'd1;
                            end
                        end else begin
                            tx_sub_dibit <= tx_sub_dibit + 2'd1;
                        end
                    end
                end

                TX_FCS: begin
                    if (rmii_tx_tick) begin
                        eth_txen <= 1'b1;
                        // Emit ~tx_crc LSB-first (2 bits per tick, 16 ticks = 32 bits)
                        eth_txd  <= tx_fcs_inv[tx_dibit_cnt[3:0]*2 +: 2];
                        if (tx_dibit_cnt == 6'd15) begin
                            tx_dibit_cnt <= 6'd0;
                            tx_ok_cnt    <= tx_ok_cnt + 16'd1;
                            tx_state     <= TX_IFG;
                        end else begin
                            tx_dibit_cnt <= tx_dibit_cnt + 6'd1;
                        end
                    end
                end

                TX_IFG: begin
                    if (rmii_tx_tick) begin
                        eth_txen <= 1'b0;
                        eth_txd  <= 2'b00;
                        // IEEE 802.3 mandatory 96-bit Interframe Gap = 48 dibits
                        if (tx_dibit_cnt == 6'd47) begin
                            tx_state <= TX_IDLE;
                        end else begin
                            tx_dibit_cnt <= tx_dibit_cnt + 6'd1;
                        end
                    end
                end

                default: tx_state <= TX_IDLE;
            endcase
        end
    end

    // ------------------------------------------------------------------------
    // RMII Receive FSM (Strict RMII 1.2 Sec 5.3.2 CRS_DV EOF + 4-Slot Ring FIFO)
    // ------------------------------------------------------------------------
    // Double-register raw pins to eliminate metastability; lock 10BASE-T RX divider
    // directly to CRS_DV assertion so 10M dibits are always sampled mid-symbol!
    reg [1:0] rxd_s1, rxd_s2;
    reg       crs_s1, crs_s2, crs_s2_prev;
    reg       rxer_s1, rxer_s2;
    reg [3:0] rmii_rx_div;

    always @(posedge clk_50m or negedge rst_n) begin
        if (!rst_n) begin
            rxd_s1      <= 2'b00; rxd_s2      <= 2'b00;
            crs_s1      <= 1'b0;  crs_s2      <= 1'b0;  crs_s2_prev <= 1'b0;
            rxer_s1     <= 1'b0;  rxer_s2     <= 1'b0;
            rmii_rx_div <= 4'd0;
        end else begin
            rxd_s1      <= eth_rxd;
            crs_s1      <= eth_crs_dv;
            rxer_s1     <= eth_rxer;
            rxd_s2      <= rxd_s1;
            crs_s2      <= crs_s1;
            crs_s2_prev <= crs_s2;
            rxer_s2     <= rxer_s1;
            if (active_speed_100) begin
                rmii_rx_div <= 4'd0;
            end else if (crs_s1 && !crs_s2) begin
                // Sync 10BASE-T RX sampling phase to rising CRS_DV (sample at div==4)
                rmii_rx_div <= 4'd0;
            end else if (rmii_rx_div == 4'd9) begin
                rmii_rx_div <= 4'd0;
            end else begin
                rmii_rx_div <= rmii_rx_div + 4'd1;
            end
        end
    end

    wire rmii_rx_tick = active_speed_100 ? 1'b1 : (rmii_rx_div == 4'd4);

    localparam [1:0]
        RX_IDLE     = 2'd0,
        RX_PREAMBLE = 2'd1,
        RX_DATA     = 2'd2,
        RX_WAIT_END = 2'd3;

    reg [1:0]  rx_state;
    reg        rx_saw_pre;
    reg [1:0]  rx_sub_dibit;
    reg [7:0]  rx_byte_acc;
    reg [11:0] rx_byte_cnt;
    reg [31:0] rx_crc;
    reg        rx_err_seen;

    wire       rx_push_ok   = (rx_state == RX_DATA) && rmii_rx_tick &&
                              (rx_sub_dibit[0] == 1'b0) && !crs_s2 &&
                              !rx_err_seen && (rx_byte_cnt >= 12'd64) &&
                              (rx_byte_cnt <= 12'd1522) && (rx_sub_dibit == 2'd0) &&
                              (rx_crc == CRC32_RESIDUE);
    wire       rx_pop_ok    = rx_consume && (rx_slot_cnt != 3'd0);

    always @(posedge clk_50m or negedge rst_n) begin
        if (!rst_n) begin
            rx_state       <= RX_IDLE;
            rx_saw_pre     <= 1'b0;
            rx_sub_dibit   <= 2'd0;
            rx_byte_acc    <= 8'h00;
            rx_byte_cnt    <= 12'd0;
            rx_crc         <= CRC32_INIT;
            rx_err_seen    <= 1'b0;
            rx_ram_we      <= 1'b0;
            rx_ram_waddr   <= 11'd0;
            rx_ram_wdata   <= 8'h00;
            rx_wr_slot     <= 2'd0;
            rx_rd_slot     <= 2'd0;
            rx_slot_cnt    <= 3'd0;
            rx_slot_len[0] <= 11'd0; rx_slot_len[1] <= 11'd0;
            rx_slot_len[2] <= 11'd0; rx_slot_len[3] <= 11'd0;
            rx_frame_ready <= 1'b0;
            rx_frame_len   <= 11'd0;
            rx_ok_cnt      <= 16'd0;
            rx_crc_err_cnt <= 16'd0;
            rx_drop_cnt    <= 16'd0;
        end else begin
            rx_ram_we <= 1'b0;

            // Update 4-slot RX FIFO pointers & head status cleanly (handles simultaneous push + consume!)
            if (rx_push_ok) begin
                rx_slot_len[rx_wr_slot] <= rx_byte_cnt[10:0] - 11'd4; // Strip 4-byte FCS
                rx_wr_slot              <= rx_wr_slot + 2'd1;
            end
            if (rx_pop_ok) begin
                rx_rd_slot <= rx_rd_slot + 2'd1;
            end
            case ({rx_push_ok, rx_pop_ok})
                2'b10: begin
                    rx_slot_cnt    <= rx_slot_cnt + 3'd1;
                    rx_frame_ready <= 1'b1;
                    if (rx_slot_cnt == 3'd0)
                        rx_frame_len <= rx_byte_cnt[10:0] - 11'd4;
                end
                2'b01: begin
                    rx_slot_cnt    <= rx_slot_cnt - 3'd1;
                    rx_frame_ready <= (rx_slot_cnt > 3'd1);
                    rx_frame_len   <= rx_slot_len[rx_rd_slot + 2'd1];
                end
                2'b11: begin
                    rx_frame_ready <= 1'b1;
                    rx_frame_len   <= (rx_slot_cnt == 3'd1) ? (rx_byte_cnt[10:0] - 11'd4) : rx_slot_len[rx_rd_slot + 2'd1];
                end
                default: begin
                    rx_frame_ready <= (rx_slot_cnt != 3'd0);
                    rx_frame_len   <= rx_slot_len[rx_rd_slot];
                end
            endcase

            if (rmii_rx_tick) begin
                case (rx_state)
                    RX_IDLE: begin
                        if (crs_s2) begin
                            if (rx_slot_cnt >= 3'd4) begin
                                // All 4 RX slots full -> drop incoming cleanly
                                rx_drop_cnt <= rx_drop_cnt + 16'd1;
                                rx_state    <= RX_WAIT_END;
                            end else begin
                                rx_saw_pre <= (rxd_s2 == 2'b01);
                                rx_state   <= RX_PREAMBLE;
                            end
                        end
                    end

                    RX_PREAMBLE: begin
                        if (!crs_s2) begin
                            rx_state <= RX_IDLE;
                        end else if (rxd_s2 == 2'b01) begin
                            rx_saw_pre <= 1'b1;
                        end else if (rx_saw_pre && rxd_s2 == 2'b11) begin
                            // SFD (0xD5) end dibit detected! Next dibit is even dibit 0 of Dest MAC[0]
                            rx_sub_dibit <= 2'd0;
                            rx_byte_cnt  <= 12'd0;
                            rx_crc       <= CRC32_INIT;
                            rx_err_seen  <= 1'b0;
                            rx_state     <= RX_DATA;
                        end else if (rxd_s2 != 2'b00) begin
                            rx_state <= RX_WAIT_END;
                        end
                    end

                    RX_DATA: begin
                        // RMII 1.2 Sec 5.3.2: CRS_DV may toggle at 25 MHz during EOF (HIGH on even dibits,
                        // LOW on odd dibits while RXD[1:0] still carries the valid odd dibit!).
                        // Therefore odd dibits (rx_sub_dibit[0]==1) are ALWAYS valid; EOF occurs ONLY when
                        // CRS_DV==0 on an even dibit (rx_sub_dibit[0]==0)!
                        if (rx_sub_dibit[0] == 1'b0 && !crs_s2) begin
                            if (rx_push_ok) begin
                                rx_ok_cnt <= rx_ok_cnt + 16'd1;
                            end else begin
                                rx_crc_err_cnt <= rx_crc_err_cnt + 16'd1;
                            end
                            rx_state <= RX_IDLE;
                        end else begin
                            if (rxer_s2)
                                rx_err_seen <= 1'b1;

                            rx_crc <= crc32_dibit(rx_crc, rxd_s2);

                            if (rx_sub_dibit == 2'd3) begin
                                rx_sub_dibit <= 2'd0;
                                if (rx_byte_cnt < 12'd2048) begin
                                    rx_ram_we    <= 1'b1;
                                    rx_ram_waddr <= rx_byte_cnt[10:0];
                                    rx_ram_wdata <= {rxd_s2, rx_byte_acc[7:2]};
                                    rx_byte_cnt  <= rx_byte_cnt + 12'd1;
                                end else begin
                                    rx_err_seen <= 1'b1;
                                end
                            end else begin
                                rx_sub_dibit <= rx_sub_dibit + 2'd1;
                                rx_byte_acc  <= {rxd_s2, rx_byte_acc[7:2]};
                            end
                        end
                    end

                    RX_WAIT_END: begin
                        if (!crs_s2 && !crs_s2_prev)
                            rx_state <= RX_IDLE;
                    end
                endcase
            end
        end
    end

    // ------------------------------------------------------------------------
    // LAN8720A Hardware Reset + IEEE 802.3 Clause-22 MDIO Controller
    //   MDC = 50 MHz / 24 = 2.083 MHz (IEEE 802.3 max = 2.5 MHz)
    //   Auto-polls LAN8720A Reg 0x01 (BMSR) & Reg 0x1F (PHY Special Ctrl/Stat)
    // ------------------------------------------------------------------------
    localparam [2:0]
        MDIO_RST_HOLD = 3'd0,
        MDIO_IDLE     = 3'd1,
        MDIO_SHIFT    = 3'd2,
        MDIO_DONE_ST  = 3'd3;

    reg [2:0]  mdio_state;
    reg [19:0] mdio_timer;
    reg [3:0]  mdc_div;
    reg [6:0]  mdio_bit_idx;
    reg [63:0] mdio_tx_frame;
    reg [15:0] mdio_rx_shift;
    reg        mdio_cur_write;
    reg        mdio_is_user;
    reg [1:0]  mdio_poll_step; // 0=PHY0 BMSR, 1=PHY0 SCSR, 2=PHY1 BMSR, 3=PHY1 SCSR
    reg [4:0]  mdio_cur_reg;
    reg        mdio_cur_phy1;

    always @(posedge clk_50m or negedge rst_n) begin
        if (!rst_n) begin
            mdio_state       <= MDIO_RST_HOLD;
            mdio_timer       <= 20'd0;
            eth_rst_n        <= 1'b0;
            eth_mdc          <= 1'b0;
            eth_mdio_o       <= 1'b1;
            eth_mdio_oe      <= 1'b0;
            mdc_div          <= 4'd0;
            mdio_bit_idx     <= 7'd0;
            mdio_tx_frame    <= 64'hFFFF_FFFF_FFFF_FFFF;
            mdio_rx_shift    <= 16'h0000;
            mdio_cur_write   <= 1'b0;
            mdio_is_user     <= 1'b0;
            mdio_poll_step   <= 2'd0;
            mdio_cur_reg     <= 5'd0;
            mdio_cur_phy1    <= 1'b0;
            mdio_done        <= 1'b0;
            mdio_rdata       <= 16'h0000;
            link_up          <= 1'b0;
            speed_100        <= 1'b1;
            full_duplex      <= 1'b1;
            link_up_phy1     <= 1'b0;
            speed_100_phy1   <= 1'b1;
            full_duplex_phy1 <= 1'b1;
        end else if (!MDIO_ENABLE) begin
            eth_rst_n   <= 1'b1;
            eth_mdc     <= 1'b0;
            eth_mdio_oe <= 1'b0;
            mdio_done   <= 1'b0;
            speed_100   <= ext_speed_100;
        end else begin
            mdio_done <= 1'b0;

            case (mdio_state)
                MDIO_RST_HOLD: begin
                    eth_rst_n   <= 1'b0;
                    eth_mdc     <= 1'b0;
                    eth_mdio_oe <= 1'b0;
                    if (mdio_timer >= PHY_RST_CYCLES) begin
                        eth_rst_n  <= 1'b1;
                        mdio_timer <= 20'd0;
                        mdio_state <= MDIO_IDLE;
                    end else begin
                        mdio_timer <= mdio_timer + 20'd1;
                    end
                end

                MDIO_IDLE: begin
                    eth_rst_n   <= 1'b1;
                    eth_mdc     <= 1'b0;
                    eth_mdio_oe <= 1'b0;
                    mdc_div     <= 4'd0;

                    if (mdio_req) begin
                        mdio_is_user   <= 1'b1;
                        mdio_cur_write <= mdio_write;
                        mdio_cur_reg   <= mdio_reg_addr;
                        mdio_cur_phy1  <= 1'b0;
                        mdio_tx_frame  <= {
                            32'hFFFF_FFFF,
                            2'b01,
                            (mdio_write ? 2'b01 : 2'b10),
                            PHY_ADDR,
                            mdio_reg_addr,
                            2'b10,
                            mdio_wdata
                        };
                        mdio_bit_idx   <= 7'd0;
                        mdio_rx_shift  <= 16'h0000;
                        mdio_state     <= MDIO_SHIFT;
                    end else if (mdio_timer >= MDIO_POLL_CYCLES) begin
                        // Background LAN8720A link/speed poller (supports 1 or 2 PHYs on shared MDIO!)
                        mdio_timer     <= 20'd0;
                        mdio_is_user   <= 1'b0;
                        mdio_cur_write <= 1'b0;
                        mdio_cur_phy1  <= DUAL_PHY_POLL ? mdio_poll_step[1] : 1'b0;
                        mdio_cur_reg   <= mdio_poll_step[0] ? 5'd31 : 5'd1;
                        mdio_tx_frame  <= {
                            32'hFFFF_FFFF,
                            2'b01,
                            2'b10,
                            ((DUAL_PHY_POLL && mdio_poll_step[1]) ? PHY1_ADDR : PHY_ADDR),
                            (mdio_poll_step[0] ? 5'd31 : 5'd1),
                            2'b11,
                            16'hFFFF
                        };
                        mdio_bit_idx   <= 7'd0;
                        mdio_rx_shift  <= 16'h0000;
                        mdio_state     <= MDIO_SHIFT;
                    end else begin
                        mdio_timer <= mdio_timer + 20'd1;
                    end
                end

                MDIO_SHIFT: begin
                    if (mdc_div == 4'd11) begin
                        mdc_div <= 4'd0;
                        if (!eth_mdc) begin
                            eth_mdc <= 1'b1;
                            if (!mdio_cur_write && mdio_bit_idx >= 7'd48 && mdio_bit_idx <= 7'd63) begin
                                mdio_rx_shift <= {mdio_rx_shift[14:0], eth_mdio_i};
                            end
                        end else begin
                            eth_mdc <= 1'b0;
                            if (mdio_bit_idx == 7'd63) begin
                                eth_mdio_oe <= 1'b0;
                                mdio_state  <= MDIO_DONE_ST;
                            end else begin
                                mdio_bit_idx <= mdio_bit_idx + 7'd1;
                            end
                        end
                    end else begin
                        mdc_div <= mdc_div + 4'd1;
                        if (!eth_mdc && mdc_div == 4'd0) begin
                            if (mdio_cur_write || mdio_bit_idx < 7'd46) begin
                                eth_mdio_oe <= 1'b1;
                                eth_mdio_o  <= mdio_tx_frame[63 - mdio_bit_idx];
                            end else begin
                                eth_mdio_oe <= 1'b0;
                                eth_mdio_o  <= 1'b1;
                            end
                        end
                    end
                end

                MDIO_DONE_ST: begin
                    eth_mdc     <= 1'b0;
                    eth_mdio_oe <= 1'b0;
                    if (mdio_is_user) begin
                        mdio_rdata <= mdio_rx_shift;
                        mdio_done  <= 1'b1;
                    end else begin
                        if (!mdio_cur_phy1) begin
                            if (mdio_cur_reg == 5'd1)
                                link_up <= mdio_rx_shift[2];
                            else if (mdio_cur_reg == 5'd31 && mdio_rx_shift[12]) begin
                                speed_100   <= mdio_rx_shift[3];
                                full_duplex <= mdio_rx_shift[4];
                            end
                        end else begin
                            if (mdio_cur_reg == 5'd1)
                                link_up_phy1 <= mdio_rx_shift[2];
                            else if (mdio_cur_reg == 5'd31 && mdio_rx_shift[12]) begin
                                speed_100_phy1   <= mdio_rx_shift[3];
                                full_duplex_phy1 <= mdio_rx_shift[4];
                            end
                        end
                        mdio_poll_step <= DUAL_PHY_POLL ? (mdio_poll_step + 2'd1) : {1'b0, ~mdio_poll_step[0]};
                    end
                    mdio_state <= MDIO_IDLE;
                end

                default: mdio_state <= MDIO_IDLE;
            endcase
        end
    end

endmodule
