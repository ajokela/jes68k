// ============================================================================
// JES-68K Rev 0.1 — Pin-Locked Lattice LFE5U-85F (caBGA-381) Top-Level SoC
// 100% 1:1 Port Parity with hardware/jes68k_rev01.lpf (All 205/205 ECP5 User I/Os!)
//
// Red-Team Hardened Real-Silicon Architecture (All RTL-C1..C8 & H1..H7 Closed):
//   - Single 500 MHz VCO EHXPLLL (0.000% exact, phase-locked to 50 MHz Y1):
//       * CLKOP  =  50.000 MHz (0 deg aligned: SDRAM, Dual RMII MACs, VirtIO, VT100, IPC, UART)
//       * CLKOS  = 100.000 MHz (2x phase-locked: MC68030RC bridge w/ 10ns /AS capture & 2-FF sync!)
//       * CLKOS2 = 125.000 MHz (5x DDR HDMI TMDS via dedicated ECP5 ODDRX1F IOLOGIC!)
//       * CLKOS3 =  25.000 MHz (1x global pixel clock + MC68030/FPU clock, ZERO ripple clocks!)
//   - Dedicated ODDRX1F for SDRAM_CLK (~clk_50m) + CL=2 dead-center 60ns sampling!
//   - Fair 5-Port SDRAM Arbiter: RP2350B QSPI IPC Loader <-> CPU <-> vioif0 <-> vioif1 <-> ld0 SD
//   - RP2350B MicroSD On-Screen Boot Menu Bridge (holds 68030 in reset + releases SD_* pins
//     to Hi-Z + injects ANSI/VT100 menu directly to HDMI & UART + streams kernels to 128MB SDRAM!)
//   - 4 KB DP16KD EBR FIFOs on BOTH HDMI VT100 & 115200 UART TX w/ live VT100 backpressure!
//   - Dual 100M RMII Ethernet (vioif0/1) w/ RMII 1.2 odd-dibit EOF & 4-frame 8KB RX ring FIFOs!
//   - One bitstream per system: JES68K_GENESIS builds the Genesis chips and JES68K_TI68K the TI calculators' instead of the
//     virt68k machine. The CPU is always the real MC68030, and the controller link, the text screen and the boot menu are the same in every bitstream.
//   - Hardened microSD SPI engine (CMD58 SDSC/SDHC, N_RC/N_WR gaps, 128ms timeout, scatter-gather!)
// ============================================================================
`timescale 1ns/1ps

// The FPGA and the simulated board (JES68K_SIM_CLOCKS: it brings the PLL's clocks along) have all clocks at their real ratio.
// Without either, everything runs from clk_50m, which is enough for syntax checks.
`ifdef SYNTHESIS
`define JES68K_ALL_CLOCKS
`endif
`ifdef JES68K_SIM_CLOCKS
`define JES68K_ALL_CLOCKS
`endif

module jes68k_ecp5_top (
`ifdef JES68K_SIM_CLOCKS
    input  wire sim_clk_100m, sim_clk_25m, sim_pll_locked,
`endif
    // Bank 6: Master 50.000 MHz PCLK (G2) + MC68030 Bidirectional Data Bus D[31:0]
    input  wire clk_50m,
    inout  wire fpga_d0,  fpga_d1,  fpga_d2,  fpga_d3,  fpga_d4,  fpga_d5,  fpga_d6,  fpga_d7,
    inout  wire fpga_d8,  fpga_d9,  fpga_d10, fpga_d11, fpga_d12, fpga_d13, fpga_d14, fpga_d15,
    inout  wire fpga_d16, fpga_d17, fpga_d18, fpga_d19, fpga_d20, fpga_d21, fpga_d22, fpga_d23,
    inout  wire fpga_d24, fpga_d25, fpga_d26, fpga_d27, fpga_d28, fpga_d29, fpga_d30, fpga_d31,

    // Bank 7: MC68030 Address Bus A[31:0]
    input  wire fpga_a0,  fpga_a1,  fpga_a2,  fpga_a3,  fpga_a4,  fpga_a5,  fpga_a6,  fpga_a7,
    input  wire fpga_a8,  fpga_a9,  fpga_a10, fpga_a11, fpga_a12, fpga_a13, fpga_a14, fpga_a15,
    input  wire fpga_a16, fpga_a17, fpga_a18, fpga_a19, fpga_a20, fpga_a21, fpga_a22, fpga_a23,
    input  wire fpga_a24, fpga_a25, fpga_a26, fpga_a27, fpga_a28, fpga_a29, fpga_a30, fpga_a31,

    // Bank 0: MC68030 Control Bus (14 CPU->FPGA + 12 FPGA->CPU + DATA_DIR)
    input  wire fpga_rw, fpga_as_n, fpga_ds_n, fpga_siz0, fpga_siz1,
    input  wire fpga_fc0, fpga_fc1, fpga_fc2, fpga_rmc_n, fpga_bg_n,
    input  wire fpga_cbreq_n, fpga_ecs_n, fpga_ciout_n, fpga_ipend_n,
    output wire fpga_dsack0_n, fpga_dsack1_n, fpga_sterm_n, fpga_berr_n,
    output wire fpga_ipl0_n, fpga_ipl1_n, fpga_ipl2_n, fpga_br_n,
    output wire fpga_bgack_n, fpga_avec_n, fpga_ciin_n, fpga_cback_n,
    output wire fpga_data_dir,

    // Bank 1: HDMI LVCMOS33D + Dual 100M RMII Ethernet + I2S Audio + CPU Ctrl + Console RX
    output wire hdmi_d0_p_raw, hdmi_d0_n_raw,
    output wire hdmi_d1_p_raw, hdmi_d1_n_raw,
    output wire hdmi_d2_p_raw, hdmi_d2_n_raw,
    output wire hdmi_clk_p_raw, hdmi_clk_n_raw,
    output wire eth_txd0, eth_txd1, eth_txen,
    input  wire eth_rxd0, eth_rxd1, eth_crs_dv, eth_rxer,
    output wire eth_mdc,
    inout  wire eth_mdio,
    output wire eth_rst_n,
    output wire eth1_txd0, eth1_txd1, eth1_txen,
    input  wire eth1_rxd0, eth1_rxd1, eth1_crs_dv,
    output wire i2s_bck, i2s_lrck, i2s_data, audio_mute_n,
    output wire fpga_data_oe_n, fpga_cpu_clk,
    inout  wire fpga_cpu_rst_n, fpga_cpu_halt_n,
    input  wire ipc_uart_rx,

    // Banks 2 & 3: 128 MB 32-bit SDRAM (2x AS4C32M16SB-7TCN)
    output wire sdram_a0, sdram_a1, sdram_a2, sdram_a3, sdram_a4, sdram_a5, sdram_a6,
    output wire sdram_a7, sdram_a8, sdram_a9, sdram_a10, sdram_a11, sdram_a12,
    output wire sdram_ba0, sdram_ba1,
    output wire sdram_clk, sdram_cke, sdram_cs_n, sdram_ras_n, sdram_cas_n, sdram_we_n,
    output wire sdram_dqm0, sdram_dqm1, sdram_dqm2, sdram_dqm3,
    inout  wire sdram_dq0,  sdram_dq1,  sdram_dq2,  sdram_dq3,  sdram_dq4,  sdram_dq5,  sdram_dq6,  sdram_dq7,
    inout  wire sdram_dq8,  sdram_dq9,  sdram_dq10, sdram_dq11, sdram_dq12, sdram_dq13, sdram_dq14, sdram_dq15,
    inout  wire sdram_dq16, sdram_dq17, sdram_dq18, sdram_dq19, sdram_dq20, sdram_dq21, sdram_dq22, sdram_dq23,
    inout  wire sdram_dq24, sdram_dq25, sdram_dq26, sdram_dq27, sdram_dq28, sdram_dq29, sdram_dq30, sdram_dq31,

    // Bank 3: Hirose DM3AT microSD Slot (tri-stated when RP2350B holds CPU for Boot Menu!) + 3 LEDs
    inout  wire sd_clk, sd_cmd, sd_d3,
    input  wire sd_d0, sd_d1, sd_d2, sd_cd_n,
    output wire led_68k, led_z80, led_eth,

    // Bank 8: Shared QSPI Config Flash (kept idle in user mode) + RP2350B Fast IPC
    input  wire fpga_fl_cs_n, fpga_fl_mosi, fpga_fl_miso, fpga_fl_wp_n, fpga_fl_hold_n,
    input  wire ipc_clk,
    (* PULLMODE="UP" *) input  wire ipc_cs_n,
    input  wire ipc_d0,
    inout  wire ipc_d1,
    input  wire ipc_d2, ipc_d3,
    output wire ipc_irq_n, ipc_uart_tx
);

    // ------------------------------------------------------------------------
    // 1. Unified 500 MHz-VCO EHXPLLL (0.000% Exact Phase-Locked Clocks!)
    //    CLKOP  =  50.000 MHz (0 deg aligned to clk_50m G2)
    //    CLKOS  = 100.000 MHz (2x MC68030 bridge)
    //    CLKOS2 = 125.000 MHz (5x DDR HDMI TMDS via ODDRX1F)
    //    CLKOS3 =  25.000 MHz (1x HDMI pixel clock & MC68030/FPU clock)
    // ------------------------------------------------------------------------
    wire clk_sys_50m;
    wire clk_bus_100m;
    wire clk_tmds_125m;
    wire clk_pix_25m;
    wire pll_locked;

`ifdef SYNTHESIS
    (* FREQUENCY_PIN_CLKI="50" *)
    (* FREQUENCY_PIN_CLKOP="50" *)
    (* FREQUENCY_PIN_CLKOS="100" *)
    (* FREQUENCY_PIN_CLKOS2="125" *)
    (* FREQUENCY_PIN_CLKOS3="25" *)
    (* ICP_CURRENT="12" *) (* LPF_RESISTOR="8" *) (* MFG_ENABLE_FILTEROPAMP="1" *) (* MFG_GMCREF_SEL="2" *)
    EHXPLLL #(
        .PLLRST_ENA("DISABLED"),
        .INTFB_WAKE("DISABLED"),
        .STDBY_ENABLE("DISABLED"),
        .DPHASE_SOURCE("DISABLED"),
        .OUTDIVIDER_MUXA("DIVA"),
        .OUTDIVIDER_MUXB("DIVB"),
        .OUTDIVIDER_MUXC("DIVC"),
        .OUTDIVIDER_MUXD("DIVD"),
        .CLKI_DIV(1),
        .CLKFB_DIV(1),
        .FEEDBK_PATH("CLKOP"),
        .CLKOP_ENABLE("ENABLED"),  .CLKOP_DIV(10),  .CLKOP_CPHASE(9),  .CLKOP_FPHASE(0),
        .CLKOS_ENABLE("ENABLED"),  .CLKOS_DIV(5),   .CLKOS_CPHASE(4),  .CLKOS_FPHASE(0),
        .CLKOS2_ENABLE("ENABLED"), .CLKOS2_DIV(4),  .CLKOS2_CPHASE(3), .CLKOS2_FPHASE(0),
        .CLKOS3_ENABLE("ENABLED"), .CLKOS3_DIV(20), .CLKOS3_CPHASE(19),.CLKOS3_FPHASE(0)
    ) u_pll_soc (
        .RST(1'b0),
        .STDBY(1'b0),
        .CLKI(clk_50m),
        .CLKFB(clk_sys_50m),
        .CLKOP(clk_sys_50m),
        .CLKOS(clk_bus_100m),
        .CLKOS2(clk_tmds_125m),
        .CLKOS3(clk_pix_25m),
        .CLKINTFB(),
        .PHASESEL0(1'b0), .PHASESEL1(1'b0), .PHASEDIR(1'b1), .PHASESTEP(1'b1),
        .PHASELOADREG(1'b1), .PLLWAKESYNC(1'b0), .ENCLKOP(1'b0),
        .LOCK(pll_locked)
    );
`elsif JES68K_SIM_CLOCKS
    assign clk_sys_50m   = clk_50m;
    assign clk_bus_100m  = sim_clk_100m;
    assign clk_pix_25m   = sim_clk_25m;
    assign clk_tmds_125m = clk_50m;          // only the HDMI encoder's last stage uses it, and the simulation looks at the pixels before that
    assign pll_locked    = sim_pll_locked;
`else
    assign clk_sys_50m   = clk_50m;
    assign clk_bus_100m  = clk_50m;
    assign clk_tmds_125m = clk_50m;
    reg clk_div2 = 1'b0;                     // pixels and the CPU run at half the system clock here too
    always @(posedge clk_50m) clk_div2 <= ~clk_div2;
    assign clk_pix_25m   = clk_div2;
    assign pll_locked    = 1'b1;
`endif

    // Power-On Reset (gated on PLL lock, registered cleanly on clk_sys_50m for 125 MHz recovery margin!)
    // It also waits until the CPU clock pin has taken over (jes68k_cpu_clk_out). A loss of lock shorter than one clock could be
    // missed here, but it switches that pin off for 10 us, and that is never missed.
    wire cpu_clk_on;
    reg [15:0] por_cnt   = 16'd0;
    reg        sys_rst_n = 1'b0;
    wire       por_done  = (por_cnt == 16'hFFFF);
    always @(posedge clk_sys_50m) begin
        if (!pll_locked || !cpu_clk_on) begin
            por_cnt   <= 16'd0;
            sys_rst_n <= 1'b0;
        end else if (!por_done) begin
            por_cnt   <= por_cnt + 16'd1;
            sys_rst_n <= 1'b0;
        end else begin
            sys_rst_n <= 1'b1;
        end
    end

    reg [1:0] rst_100m_sync;
    always @(posedge clk_bus_100m or negedge sys_rst_n) begin
        if (!sys_rst_n) rst_100m_sync <= 2'b00;
        else            rst_100m_sync <= {rst_100m_sync[0], 1'b1};
    end
    wire rst_100m_n = rst_100m_sync[1];

    // Phase-locked 50 MHz pre-edge strobe in 100 MHz domain (exact 1:2 toggle!)
    // High during the 2nd 10ns half of each 50MHz cycle (immediately before posedge clk_sys_50m):
    //   - 100MHz -> 50MHz strobes (tty_tx_valid, vio*_cs) are captured EXACTLY ONCE at posedge clk_sys_50m
    //   - 50MHz -> 100MHz pulses (cpu_ack, tty_rx_valid) settle a full 20ns & are sampled EXACTLY ONCE
`ifdef JES68K_ALL_CLOCKS
    reg half_tog_50m;
    always @(posedge clk_sys_50m or negedge sys_rst_n) begin
        if (!sys_rst_n) half_tog_50m <= 1'b0;
        else            half_tog_50m <= ~half_tog_50m;
    end
    reg half_tog_100m;
    always @(posedge clk_bus_100m or negedge rst_100m_n) begin
        if (!rst_100m_n) half_tog_100m <= 1'b0;
        else             half_tog_100m <= half_tog_50m;
    end
    wire clk_50m_tick_100m = (half_tog_50m == half_tog_100m);
`else
    wire clk_50m_tick_100m = 1'b1;
`endif

    // Clean dedicated ECP5 IOLOGIC ODDRX1F clock forwarding for MC68030 CLK (25 MHz) & SDRAM CLK (~50 MHz).
    // The CPU clock pin stays Hi-Z until the PLL is locked: until then the board's own 25 MHz clock (Y4, U_KEEPCLK) drives the line.
    wire clk_cpu_25m = clk_pix_25m;
`ifdef SYNTHESIS
    ODDRX1F u_oddr_sdram_clk (
        .D0(1'b0), .D1(1'b1), .SCLK(clk_sys_50m), .RST(1'b0), .Q(sdram_clk)
    );
`else
    assign sdram_clk = ~clk_sys_50m;
`endif
    jes68k_cpu_clk_out u_cpu_clk_out (.clk_25m(clk_cpu_25m), .pll_locked(pll_locked), .pin(fpga_cpu_clk), .on(cpu_clk_on));

    // ------------------------------------------------------------------------
    // 2. Pack/Unpack Scalar LPF Pins into Clean Verilog Buses + Tri-State Pads
    // ------------------------------------------------------------------------
    wire [31:0] fpga_a_bus = {
        fpga_a31, fpga_a30, fpga_a29, fpga_a28, fpga_a27, fpga_a26, fpga_a25, fpga_a24,
        fpga_a23, fpga_a22, fpga_a21, fpga_a20, fpga_a19, fpga_a18, fpga_a17, fpga_a16,
        fpga_a15, fpga_a14, fpga_a13, fpga_a12, fpga_a11, fpga_a10, fpga_a9,  fpga_a8,
        fpga_a7,  fpga_a6,  fpga_a5,  fpga_a4,  fpga_a3,  fpga_a2,  fpga_a1,  fpga_a0
    };

    wire [31:0] fpga_d_out;
    wire        fpga_d_oe;
    wire [31:0] fpga_d_in = {
        fpga_d31, fpga_d30, fpga_d29, fpga_d28, fpga_d27, fpga_d26, fpga_d25, fpga_d24,
        fpga_d23, fpga_d22, fpga_d21, fpga_d20, fpga_d19, fpga_d18, fpga_d17, fpga_d16,
        fpga_d15, fpga_d14, fpga_d13, fpga_d12, fpga_d11, fpga_d10, fpga_d9,  fpga_d8,
        fpga_d7,  fpga_d6,  fpga_d5,  fpga_d4,  fpga_d3,  fpga_d2,  fpga_d1,  fpga_d0
    };
    assign {
        fpga_d31, fpga_d30, fpga_d29, fpga_d28, fpga_d27, fpga_d26, fpga_d25, fpga_d24,
        fpga_d23, fpga_d22, fpga_d21, fpga_d20, fpga_d19, fpga_d18, fpga_d17, fpga_d16,
        fpga_d15, fpga_d14, fpga_d13, fpga_d12, fpga_d11, fpga_d10, fpga_d9,  fpga_d8,
        fpga_d7,  fpga_d6,  fpga_d5,  fpga_d4,  fpga_d3,  fpga_d2,  fpga_d1,  fpga_d0
    } = fpga_d_oe ? fpga_d_out : 32'hZZZZ_ZZZZ;

    assign fpga_sterm_n = 1'b1;
    assign fpga_bgack_n = 1'b1;
    assign fpga_cback_n = 1'b1;

    wire [2:0] fpga_ipl_n;
    assign {fpga_ipl2_n, fpga_ipl1_n, fpga_ipl0_n} = fpga_ipl_n;

    wire sdram_init_done;
    wire cpu_halt_req_n;
    wire cpu_sw_rst_n;
    wire ipc_cpu_hold;
    wire cpu_hold_reset = !sys_rst_n || !sdram_init_done || !pll_locked || !cpu_sw_rst_n || ipc_cpu_hold;
    // MC68030UM Section 7.8: assert BOTH /RESET and /HALT low together on power-up / IPC load reset
    assign fpga_cpu_rst_n  = cpu_hold_reset ? 1'b0 : 1'bZ;
    assign fpga_cpu_halt_n = (cpu_hold_reset || !cpu_halt_req_n) ? 1'b0 : 1'bZ;

    // ------------------------------------------------------------------------
    // 3. SDRAM Arbiter (RP2350B IPC, CPU, vioif0, vioif1, ld0 in turn + graphics screen)
    // ------------------------------------------------------------------------
    wire        ipc_req,  ipc_we,  ipc_ack;
    wire [24:0] ipc_addr;
    wire [3:0]  ipc_be;
    wire [31:0] ipc_wdata;

    wire        cpu_req,  cpu_we,  cpu_ack;
    wire [24:0] cpu_addr;
    wire [3:0]  cpu_be;
    wire [31:0] cpu_wdata;

    wire        net0_req, net0_we, net0_ack;
    wire [24:0] net0_addr;
    wire [3:0]  net0_be;
    wire [31:0] net0_wdata;

    wire        net1_req, net1_we, net1_ack;
    wire [24:0] net1_addr;
    wire [3:0]  net1_be;
    wire [31:0] net1_wdata;

    wire        blk_req,  blk_we,  blk_ack;
    wire [24:0] blk_addr;
    wire [3:0]  blk_be;
    wire [31:0] blk_wdata;

    wire        sdram_req, sdram_we, sdram_ack;
    wire [24:0] sdram_word_addr;
    wire [3:0]  sdram_be;
    wire [31:0] sdram_wdata, sdram_rdata;

    wire        vid_req, vid_urgent, vid_ack, sdram_burst, sdram_rvalid;
    wire [24:0] vid_addr;

    jes68k_sdram_arbiter u_arbiter (
        .clk(clk_sys_50m), .rst_n(sys_rst_n), .cpu_rmc_n(fpga_rmc_n),
        .ipc_req(ipc_req), .ipc_we(ipc_we), .ipc_addr(ipc_addr), .ipc_be(ipc_be), .ipc_wdata(ipc_wdata), .ipc_ack(ipc_ack),
        .cpu_req(cpu_req), .cpu_we(cpu_we), .cpu_addr(cpu_addr), .cpu_be(cpu_be), .cpu_wdata(cpu_wdata), .cpu_ack(cpu_ack),
        .net0_req(net0_req), .net0_we(net0_we), .net0_addr(net0_addr), .net0_be(net0_be), .net0_wdata(net0_wdata), .net0_ack(net0_ack),
        .net1_req(net1_req), .net1_we(net1_we), .net1_addr(net1_addr), .net1_be(net1_be), .net1_wdata(net1_wdata), .net1_ack(net1_ack),
        .blk_req(blk_req), .blk_we(blk_we), .blk_addr(blk_addr), .blk_be(blk_be), .blk_wdata(blk_wdata), .blk_ack(blk_ack),
        .vid_req(vid_req), .vid_urgent(vid_urgent), .vid_addr(vid_addr), .vid_ack(vid_ack),
        .sdram_req(sdram_req), .sdram_we(sdram_we), .sdram_burst(sdram_burst), .sdram_word_addr(sdram_word_addr),
        .sdram_be(sdram_be), .sdram_wdata(sdram_wdata), .sdram_ack(sdram_ack)
    );

    // ------------------------------------------------------------------------
    // 4. 128 MB 32-Bit SDRAM Controller (2x AS4C32M16SB-7TCN, CL=2 60ns Sample!)
    // ------------------------------------------------------------------------
    wire [1:0]  sdram_ba_bus;
    wire [12:0] sdram_a_bus;
    wire [3:0]  sdram_dqm_bus;
    wire [31:0] sdram_dq_o;
    wire        sdram_dq_oe;
    wire [31:0] sdram_dq_i = {
        sdram_dq31, sdram_dq30, sdram_dq29, sdram_dq28, sdram_dq27, sdram_dq26, sdram_dq25, sdram_dq24,
        sdram_dq23, sdram_dq22, sdram_dq21, sdram_dq20, sdram_dq19, sdram_dq18, sdram_dq17, sdram_dq16,
        sdram_dq15, sdram_dq14, sdram_dq13, sdram_dq12, sdram_dq11, sdram_dq10, sdram_dq9,  sdram_dq8,
        sdram_dq7,  sdram_dq6,  sdram_dq5,  sdram_dq4,  sdram_dq3,  sdram_dq2,  sdram_dq1,  sdram_dq0
    };
    assign {
        sdram_dq31, sdram_dq30, sdram_dq29, sdram_dq28, sdram_dq27, sdram_dq26, sdram_dq25, sdram_dq24,
        sdram_dq23, sdram_dq22, sdram_dq21, sdram_dq20, sdram_dq19, sdram_dq18, sdram_dq17, sdram_dq16,
        sdram_dq15, sdram_dq14, sdram_dq13, sdram_dq12, sdram_dq11, sdram_dq10, sdram_dq9,  sdram_dq8,
        sdram_dq7,  sdram_dq6,  sdram_dq5,  sdram_dq4,  sdram_dq3,  sdram_dq2,  sdram_dq1,  sdram_dq0
    } = sdram_dq_oe ? sdram_dq_o : 32'hZZZZ_ZZZZ;

    assign {sdram_ba1, sdram_ba0} = sdram_ba_bus;
    assign {
        sdram_a12, sdram_a11, sdram_a10, sdram_a9, sdram_a8, sdram_a7, sdram_a6,
        sdram_a5,  sdram_a4,  sdram_a3,  sdram_a2, sdram_a1, sdram_a0
    } = sdram_a_bus;
    assign {sdram_dqm3, sdram_dqm2, sdram_dqm1, sdram_dqm0} = sdram_dqm_bus;

    jes68k_sdram_ctrl u_sdram (
        .clk(clk_sys_50m), .rst_n(sys_rst_n), .init_done(sdram_init_done),
        .req(sdram_req), .we(sdram_we), .burst(sdram_burst), .word_addr(sdram_word_addr), .be(sdram_be),
        .wdata(sdram_wdata), .rdata(sdram_rdata), .ack(sdram_ack), .rvalid(sdram_rvalid),
        .sdram_cke(sdram_cke), .sdram_cs_n(sdram_cs_n), .sdram_ras_n(sdram_ras_n),
        .sdram_cas_n(sdram_cas_n), .sdram_we_n(sdram_we_n), .sdram_ba(sdram_ba_bus),
        .sdram_a(sdram_a_bus), .sdram_dqm(sdram_dqm_bus),
        .sdram_dq_i(sdram_dq_i), .sdram_dq_o(sdram_dq_o), .sdram_dq_oe(sdram_dq_oe),
        .refresh_cnt()
    );

    // ------------------------------------------------------------------------
    // 4B. RP2350B QSPI/SPI IPC SDRAM Loader & Boot Menu Console Injector (RTL-H1)
    // ------------------------------------------------------------------------
    wire       ipc_miso_o, ipc_miso_oe;
    wire       ipc_overlay_set, ipc_overlay_val, ipc_bootrom_unmap;
    wire        ipc_clock_set;                   // the date from the clock chip, before the CPU starts
    wire [63:0] ipc_clock_ns;
    wire       ipc_tty_valid;
    wire [7:0] ipc_tty_data;
    wire [11:0] ipc_pad1_state, ipc_pad2_state;
    wire [2:0]  ipc_mouse_btn;
    wire [7:0]  ipc_mouse_dx, ipc_mouse_dy;
    wire        ipc_mouse_valid;
    wire        evt_valid;                       // keyboard and mouse events for the CPU
    wire [31:0] evt_data;
    wire       sd_ready;

    assign ipc_d1 = ipc_miso_oe ? ipc_miso_o : 1'bZ;

    wire [31:0] disk_start, disk_secs;           // the system's part of the SD card
    jes68k_ipc_sdram_loader u_ipc_loader (
        .clk_50m(clk_sys_50m), .rst_n(sys_rst_n),
        .ipc_clk(ipc_clk), .ipc_cs_n(ipc_cs_n), .ipc_mosi(ipc_d0),
        .ipc_miso(ipc_miso_o), .ipc_miso_oe(ipc_miso_oe),
        .sd_ready(sd_ready), .sdram_init_done(sdram_init_done), .pll_locked(pll_locked),
        .cpu_hold_req(ipc_cpu_hold),
        .ipc_clock_set(ipc_clock_set), .ipc_clock_ns(ipc_clock_ns),
        .ipc_overlay_set(ipc_overlay_set), .ipc_overlay_val(ipc_overlay_val),
        .ipc_bootrom_unmap(ipc_bootrom_unmap),
        .ipc_tty_valid(ipc_tty_valid), .ipc_tty_data(ipc_tty_data),
        .ipc_pad1_state(ipc_pad1_state), .ipc_pad2_state(ipc_pad2_state),
        .ipc_mouse_btn(ipc_mouse_btn), .ipc_mouse_dx(ipc_mouse_dx),
        .ipc_mouse_dy(ipc_mouse_dy), .ipc_mouse_valid(ipc_mouse_valid), .evt_valid(evt_valid), .evt_data(evt_data),
        .disk_start(disk_start), .disk_secs(disk_secs),
        .dma_req(ipc_req), .dma_we(ipc_we), .dma_word_addr(ipc_addr),
        .dma_be(ipc_be), .dma_wdata(ipc_wdata), .dma_rdata(sdram_rdata), .dma_ack(ipc_ack)
    );

    wire [9:0]  hdmi_pix_x, hdmi_pix_y;
    wire        tty_tx_valid;
    wire [7:0]  tty_tx_data;
    wire        vt100_fifo_full;
    wire        tty_rx_valid;
    wire [7:0]  tty_rx_data;
    wire        sys_pic;                         // 1 = the system's own picture instead of the text screen
    wire [7:0]  sys_r, sys_g, sys_b;
    wire        pcm_req;
    wire [15:0] pcm_left, pcm_right;

`ifdef JES68K_GENESIS
`define JES68K_CONSOLE
`endif
`ifdef JES68K_TI68K
`define JES68K_CONSOLE
`endif
    wire        cpu_rests;                       // the system has stopped the 68030 in the middle of an access

`ifdef JES68K_CONSOLE
    // ------------------------------------------------------------------------
    // 5. A game console or a calculator around the MC68030. The microSD card belongs to the RP2350B all the time, only the
    //    boot menu writes text, and the network sleeps.
    // ------------------------------------------------------------------------
`ifdef JES68K_GENESIS
    // Sega Genesis: picture chip, Z80, sound chips and joypads
    jes68k_genesis_core u_genesis (
        .clk_sys(clk_sys_50m), .clk_bus(clk_bus_100m), .rst_n(sys_rst_n), .rst_bus_n(rst_100m_n), .hold(ipc_cpu_hold),
        .cpu_a(fpga_a_bus), .cpu_d_out(fpga_d_in), .cpu_d_in(fpga_d_out), .fpga_d_oe(fpga_d_oe),
        .cpu_rw(fpga_rw), .cpu_as_n(fpga_as_n), .cpu_ds_n(fpga_ds_n), .cpu_siz({fpga_siz1, fpga_siz0}),
        .cpu_fc({fpga_fc2, fpga_fc1, fpga_fc0}), .cpu_rmc_n(fpga_rmc_n),
        .cpu_data_dir(fpga_data_dir), .cpu_data_oe_n(fpga_data_oe_n), .cpu_dsack0_n(fpga_dsack0_n), .cpu_dsack1_n(fpga_dsack1_n),
        .cpu_berr_n(fpga_berr_n), .cpu_ciin_n(fpga_ciin_n), .cpu_avec_n(fpga_avec_n), .ipl_n(fpga_ipl_n),
        .cpu_req(cpu_req), .cpu_we(cpu_we), .cpu_word_addr(cpu_addr), .cpu_be(cpu_be), .cpu_wdata(cpu_wdata), .cpu_ack(cpu_ack),
        .dma_req(net0_req), .dma_word_addr(net0_addr), .dma_ack(net0_ack),
        .z80_req(net1_req), .z80_word_addr(net1_addr), .z80_ack(net1_ack), .sdram_rdata(sdram_rdata),
        .pad1(ipc_pad1_state), .pad2(ipc_pad2_state),
        .pix_x(hdmi_pix_x), .pix_y(hdmi_pix_y), .vid_r(sys_r), .vid_g(sys_g), .vid_b(sys_b),
        .pcm_req(pcm_req), .pcm_left(pcm_left), .pcm_right(pcm_right), .z80_runs(led_z80)
    );
    assign cpu_rests = 1'b0;
`else
    // TI-89, TI-92 Plus and Voyage 200: flash memory, ports, timers, keys and display
    jes68k_ti_core u_ti (
        .clk_sys(clk_sys_50m), .clk_bus(clk_bus_100m), .rst_n(sys_rst_n), .rst_bus_n(rst_100m_n), .hold(ipc_cpu_hold),
        .cpu_a(fpga_a_bus), .cpu_d_out(fpga_d_in), .cpu_d_in(fpga_d_out), .fpga_d_oe(fpga_d_oe),
        .cpu_rw(fpga_rw), .cpu_as_n(fpga_as_n), .cpu_ds_n(fpga_ds_n), .cpu_siz({fpga_siz1, fpga_siz0}),
        .cpu_fc({fpga_fc2, fpga_fc1, fpga_fc0}), .cpu_rmc_n(fpga_rmc_n),
        .cpu_data_dir(fpga_data_dir), .cpu_data_oe_n(fpga_data_oe_n), .cpu_dsack0_n(fpga_dsack0_n), .cpu_dsack1_n(fpga_dsack1_n),
        .cpu_berr_n(fpga_berr_n), .cpu_ciin_n(fpga_ciin_n), .cpu_avec_n(fpga_avec_n), .ipl_n(fpga_ipl_n),
        .cpu_req(cpu_req), .cpu_we(cpu_we), .cpu_word_addr(cpu_addr), .cpu_be(cpu_be), .cpu_wdata(cpu_wdata), .cpu_ack(cpu_ack), .sdram_rdata(sdram_rdata),
        .key_valid(evt_valid), .key_event(evt_data),
        .pix_x(hdmi_pix_x), .pix_y(hdmi_pix_y), .vid_r(sys_r), .vid_g(sys_g), .vid_b(sys_b),
        .pcm_req(pcm_req), .pcm_left(pcm_left), .pcm_right(pcm_right), .cpu_sleeps(cpu_rests)
    );
    assign {net0_req, net0_addr, net1_req, net1_addr} = 52'd0;
    assign led_z80 = 1'b0;
`endif
    assign sys_pic        = !ipc_cpu_hold;
    assign fpga_br_n      = 1'b1;
    assign cpu_halt_req_n = 1'b1;
    assign cpu_sw_rst_n   = 1'b1;
    assign tty_tx_valid   = ipc_tty_valid;
    assign tty_tx_data    = ipc_tty_data;

    // Only reads on these two, nobody on the others
    assign {net0_we, net0_be, net0_wdata} = {1'b0, 4'hF, 32'd0};
    assign {net1_we, net1_be, net1_wdata} = {1'b0, 4'hF, 32'd0};
    assign {blk_req, blk_we, blk_addr, blk_be, blk_wdata} = 63'd0;
    assign {vid_req, vid_urgent, vid_addr} = 27'd0;

    assign {sd_clk, sd_cmd, sd_d3} = 3'bZZZ;
    assign sd_ready  = 1'b0;
    assign {eth_txd1, eth_txd0, eth_txen, eth1_txd1, eth1_txd0, eth1_txen, eth_mdc, eth_rst_n} = 8'd0;
    assign eth_mdio  = 1'bZ;
    assign ipc_irq_n = 1'b1;
    assign led_eth   = 1'b0;
`elsif JES68K_MAC
    // ------------------------------------------------------------------------
    // 5. The chips of a Macintosh IIci around the MC68030. Its hard disk is a file on the microSD card, and it has no network.
    // ------------------------------------------------------------------------
    wire        op_req, op_write, op_done, op_err, buf_we;
    wire [31:0] op_lba;
    wire [8:0]  buf_waddr, buf_raddr;
    wire [7:0]  buf_wdata, buf_rdata;

    jes68k_mac_core u_mac (
        .clk_sys(clk_sys_50m), .clk_bus(clk_bus_100m), .rst_n(sys_rst_n), .rst_bus_n(rst_100m_n), .hold(ipc_cpu_hold),
        .clock_set(ipc_clock_set), .clock_seconds(ipc_clock_ns[31:0]),          // the RP2350B sends the Mac's own seconds
        .evt_valid(evt_valid), .evt_data(evt_data), .pcm_left(pcm_left), .pcm_right(pcm_right),
        .cpu_a(fpga_a_bus), .cpu_d_out(fpga_d_in), .cpu_d_in(fpga_d_out), .fpga_d_oe(fpga_d_oe),
        .cpu_rw(fpga_rw), .cpu_as_n(fpga_as_n), .cpu_ds_n(fpga_ds_n), .cpu_siz({fpga_siz1, fpga_siz0}),
        .cpu_fc({fpga_fc2, fpga_fc1, fpga_fc0}), .cpu_rmc_n(fpga_rmc_n),
        .cpu_data_dir(fpga_data_dir), .cpu_data_oe_n(fpga_data_oe_n), .cpu_dsack0_n(fpga_dsack0_n), .cpu_dsack1_n(fpga_dsack1_n),
        .cpu_berr_n(fpga_berr_n), .cpu_ciin_n(fpga_ciin_n), .cpu_avec_n(fpga_avec_n), .ipl_n(fpga_ipl_n),
        .cpu_req(cpu_req), .cpu_we(cpu_we), .cpu_word_addr(cpu_addr), .cpu_be(cpu_be), .cpu_wdata(cpu_wdata), .cpu_ack(cpu_ack),
        .vid_req(vid_req), .vid_urgent(vid_urgent), .vid_word_addr(vid_addr), .vid_rvalid(sdram_rvalid), .vid_ack(vid_ack), .sdram_rdata(sdram_rdata),
        .disk_secs(disk_secs), .disk_req(op_req), .disk_write(op_write), .disk_lba(op_lba), .disk_done(op_done), .disk_err(op_err),
        .buf_we(buf_we), .buf_waddr(buf_waddr), .buf_wdata(buf_wdata), .buf_raddr(buf_raddr), .buf_rdata(buf_rdata),
        .pix_x(hdmi_pix_x), .pix_y(hdmi_pix_y), .vid_r(sys_r), .vid_g(sys_g), .vid_b(sys_b)
    );
    assign sys_pic = !ipc_cpu_hold;

    // The microSD card belongs to the RP2350B while the boot menu is on the screen
    wire sd_clk_drv, sd_cmd_drv, sd_d3_drv;
    assign sd_clk = ipc_cpu_hold ? 1'bZ : sd_clk_drv;
    assign sd_cmd = ipc_cpu_hold ? 1'bZ : sd_cmd_drv;
    assign sd_d3  = ipc_cpu_hold ? 1'bZ : sd_d3_drv;
    jes68k_sd_spi u_sd (
        .clk_50m(clk_sys_50m), .rst_n(sys_rst_n && !ipc_cpu_hold), .area_start(disk_start), .area_secs(disk_secs),
        .op_req(op_req), .op_write(op_write), .op_lba(op_lba), .op_done(op_done), .op_err(op_err),
        .buf_we(buf_we), .buf_waddr(buf_waddr), .buf_wdata(buf_wdata), .buf_raddr(buf_raddr), .buf_rdata(buf_rdata),
        .sd_clk(sd_clk_drv), .sd_mosi(sd_cmd_drv), .sd_miso(sd_d0), .sd_cs_n(sd_d3_drv), .sd_cd_n(sd_cd_n),
        .sd_ready(sd_ready), .sectors_read_cnt(), .sectors_written_cnt()
    );

    assign tty_tx_valid   = ipc_tty_valid;
    assign tty_tx_data    = ipc_tty_data;
    assign cpu_rests      = 1'b0;
    assign fpga_br_n      = 1'b1;
    assign cpu_halt_req_n = 1'b1;
    assign cpu_sw_rst_n   = 1'b1;
    assign {blk_req, blk_we, blk_addr, blk_be, blk_wdata}      = 63'd0;
    assign {net0_req, net0_we, net0_addr, net0_be, net0_wdata} = 63'd0;
    assign {net1_req, net1_we, net1_addr, net1_be, net1_wdata} = 63'd0;
    assign {eth_txd1, eth_txd0, eth_txen, eth1_txd1, eth1_txd0, eth1_txen, eth_mdc, eth_rst_n} = 8'd0;
    assign eth_mdio  = 1'bZ;
    assign ipc_irq_n = 1'b1;
    assign led_z80   = 1'b0;
    assign led_eth   = sd_ready;
`elsif JES68K_MVME147
    // ------------------------------------------------------------------------
    // 5. A Motorola MVME147 around the MC68030, for OpenBSD/mvme68k: serial console, SCSI disk (a file on the microSD card),
    //    network. Its picture is the text screen.
    // ------------------------------------------------------------------------
    wire        op_req, op_write, op_done, op_err, buf_we;
    wire [31:0] op_lba;
    wire [8:0]  buf_waddr, buf_raddr;
    wire [7:0]  buf_wdata, buf_rdata;
    wire        m0_tx_we, m0_tx_start, m0_tx_busy, m0_rx_rdy, m0_rx_cons;
    wire [10:0] m0_tx_waddr, m0_tx_len, m0_rx_len, m0_rx_raddr;
    wire [7:0]  m0_tx_wdata, m0_rx_rdata;
    wire        console_valid;
    wire [7:0]  console_data;

    jes68k_mvme_core u_mvme (
        .clk_sys(clk_sys_50m), .clk_bus(clk_bus_100m), .rst_n(sys_rst_n), .rst_bus_n(rst_100m_n), .hold(ipc_cpu_hold), .cpu_rst_n(cpu_sw_rst_n),
        .cpu_a(fpga_a_bus), .cpu_d_out(fpga_d_in), .cpu_d_in(fpga_d_out), .fpga_d_oe(fpga_d_oe),
        .cpu_rw(fpga_rw), .cpu_as_n(fpga_as_n), .cpu_ds_n(fpga_ds_n), .cpu_siz({fpga_siz1, fpga_siz0}),
        .cpu_fc({fpga_fc2, fpga_fc1, fpga_fc0}), .cpu_rmc_n(fpga_rmc_n),
        .cpu_data_dir(fpga_data_dir), .cpu_data_oe_n(fpga_data_oe_n), .cpu_dsack0_n(fpga_dsack0_n), .cpu_dsack1_n(fpga_dsack1_n),
        .cpu_berr_n(fpga_berr_n), .cpu_ciin_n(fpga_ciin_n), .cpu_avec_n(fpga_avec_n), .ipl_n(fpga_ipl_n),
        .cpu_req(cpu_req), .cpu_we(cpu_we), .cpu_word_addr(cpu_addr), .cpu_be(cpu_be), .cpu_wdata(cpu_wdata), .cpu_ack(cpu_ack),
        .scsi_req(blk_req), .scsi_we(blk_we), .scsi_word_addr(blk_addr), .scsi_be(blk_be), .scsi_wdata(blk_wdata), .scsi_ack(blk_ack),
        .net_req(net0_req), .net_we(net0_we), .net_word_addr(net0_addr), .net_be(net0_be), .net_wdata(net0_wdata), .net_ack(net0_ack), .sdram_rdata(sdram_rdata),
        .disk_req(op_req), .disk_write(op_write), .disk_lba(op_lba), .disk_done(op_done), .disk_err(op_err), .disk_ready(sd_ready), .disk_secs(disk_secs),
        .buf_we(buf_we), .buf_waddr(buf_waddr), .buf_wdata(buf_wdata), .buf_raddr(buf_raddr), .buf_rdata(buf_rdata),
        .tx_we(m0_tx_we), .tx_waddr(m0_tx_waddr), .tx_wdata(m0_tx_wdata), .tx_start(m0_tx_start), .tx_len(m0_tx_len), .tx_busy(m0_tx_busy),
        .rx_ready(m0_rx_rdy), .rx_len(m0_rx_len), .rx_raddr(m0_rx_raddr), .rx_rdata(m0_rx_rdata), .rx_consume(m0_rx_cons),
        .tty_tx_valid(console_valid), .tty_tx_data(console_data), .tty_rx_valid(tty_rx_valid), .tty_rx_data(tty_rx_data)
    );
    assign tty_tx_valid = ipc_tty_valid || console_valid;
    assign tty_tx_data  = ipc_tty_valid ? ipc_tty_data : console_data;

    // The microSD card belongs to the RP2350B while the boot menu is on the screen
    wire sd_clk_drv, sd_cmd_drv, sd_d3_drv;
    assign sd_clk = ipc_cpu_hold ? 1'bZ : sd_clk_drv;
    assign sd_cmd = ipc_cpu_hold ? 1'bZ : sd_cmd_drv;
    assign sd_d3  = ipc_cpu_hold ? 1'bZ : sd_d3_drv;
    jes68k_sd_spi u_sd (
        .clk_50m(clk_sys_50m), .rst_n(sys_rst_n && !ipc_cpu_hold), .area_start(disk_start), .area_secs(disk_secs),
        .op_req(op_req), .op_write(op_write), .op_lba(op_lba), .op_done(op_done), .op_err(op_err),
        .buf_we(buf_we), .buf_waddr(buf_waddr), .buf_wdata(buf_wdata), .buf_raddr(buf_raddr), .buf_rdata(buf_rdata),
        .sd_clk(sd_clk_drv), .sd_mosi(sd_cmd_drv), .sd_miso(sd_d0), .sd_cs_n(sd_d3_drv), .sd_cd_n(sd_cd_n),
        .sd_ready(sd_ready), .sectors_read_cnt(), .sectors_written_cnt()
    );

    // J_ETH. The second socket is not used: the board that OpenBSD knows had one.
    wire        eth0_link_up, eth_mdio_o, eth_mdio_oe;
    wire [1:0]  eth0_txd_bus;
    assign {eth_txd1, eth_txd0} = eth0_txd_bus;
    assign eth_mdio = eth_mdio_oe ? eth_mdio_o : 1'bZ;
    jes68k_eth_rmii_mac #(.PHY_ADDR(5'd0), .MDIO_ENABLE(1'b1)) u_eth_mac0 (
        .clk_50m(clk_sys_50m), .rst_n(sys_rst_n),
        .eth_rst_n(eth_rst_n), .eth_txen(eth_txen), .eth_txd(eth0_txd_bus),
        .eth_rxd({eth_rxd1, eth_rxd0}), .eth_crs_dv(eth_crs_dv), .eth_rxer(eth_rxer),
        .eth_mdc(eth_mdc), .eth_mdio_i(eth_mdio), .eth_mdio_o(eth_mdio_o), .eth_mdio_oe(eth_mdio_oe),
        .link_up(eth0_link_up), .speed_100(), .full_duplex(), .link_up_phy1(), .speed_100_phy1(), .full_duplex_phy1(), .ext_speed_100(1'b1),
        .tx_ram_we(m0_tx_we), .tx_ram_waddr(m0_tx_waddr), .tx_ram_wdata(m0_tx_wdata),
        .tx_start(m0_tx_start), .tx_len(m0_tx_len), .tx_busy(m0_tx_busy),
        .rx_frame_ready(m0_rx_rdy), .rx_frame_len(m0_rx_len), .rx_ram_raddr(m0_rx_raddr), .rx_ram_rdata(m0_rx_rdata), .rx_consume(m0_rx_cons),
        .mdio_req(1'b0), .mdio_write(1'b0), .mdio_reg_addr(5'd0), .mdio_wdata(16'h0), .mdio_done(), .mdio_rdata(),
        .tx_ok_cnt(), .rx_ok_cnt(), .rx_crc_err_cnt(), .rx_drop_cnt()
    );

    assign cpu_rests      = 1'b0;
    assign fpga_br_n      = 1'b1;
    assign cpu_halt_req_n = 1'b1;
    assign {eth1_txd1, eth1_txd0, eth1_txen} = 3'd0;
    assign {net1_req, net1_we, net1_addr, net1_be, net1_wdata} = 63'd0;
    assign {vid_req, vid_urgent, vid_addr} = 27'd0;
    assign {sys_pic, sys_r, sys_g, sys_b}  = 25'd0;
    assign {pcm_left, pcm_right} = 32'd0;
    assign ipc_irq_n = 1'b1;
    assign led_z80   = 1'b0;
    assign led_eth   = eth0_link_up | sd_ready;
`else
    assign cpu_rests = 1'b0;
    // ------------------------------------------------------------------------
    // 5. 100 MHz MC68030 Bridge + ld(4) microSD + Dual 100M Ethernet (vioif0/1)
    // ------------------------------------------------------------------------
    wire        vio0_cs, vio0_we, vio0_irq;
    wire [8:0]  vio0_addr;
    wire [3:0]  vio0_be;
    wire [31:0] vio0_wdata, vio0_rdata;

    wire        vio1_cs, vio1_we, vio1_irq;
    wire [8:0]  vio1_addr;
    wire [3:0]  vio1_be;
    wire [31:0] vio1_wdata, vio1_rdata;

    wire        jdev_cs, jdev_we, jdev_rst;
    wire [8:0]  jdev_addr;
    wire [3:0]  jdev_be;
    wire [31:0] jdev_wdata, jdev_rdata;
    wire        vio2_cs, vio2_we, vio2_irq;
    wire [8:0]  vio2_addr;
    wire [3:0]  vio2_be;
    wire [31:0] vio2_wdata, vio2_rdata;

    wire        bridge_tty_tx_valid, tty_irq;
    wire [7:0]  bridge_tty_tx_data;

    jes68k_m68030_virt68k_bridge #(
        .CLK_NS(10),
        .BUS_2X_MODE(1'b1),
        .USE_INPUT_SYNC(1'b1)
    ) u_bridge (
        .clk_50m(clk_bus_100m), .clk_periph_tick(clk_50m_tick_100m),
        .rst_n(rst_100m_n), .cpu_isolate(ipc_cpu_hold),
        .fpga_a(fpga_a_bus), .fpga_d_in(fpga_d_in), .fpga_d_out(fpga_d_out), .fpga_d_oe(fpga_d_oe),
        .fpga_rw(fpga_rw), .fpga_as_n(fpga_as_n), .fpga_ds_n(fpga_ds_n),
        .fpga_siz({fpga_siz1, fpga_siz0}), .fpga_fc({fpga_fc2, fpga_fc1, fpga_fc0}),
        .fpga_rmc_n(fpga_rmc_n),
        .fpga_data_dir(fpga_data_dir), .fpga_data_oe_n(fpga_data_oe_n),
        .fpga_dsack0_n(fpga_dsack0_n), .fpga_dsack1_n(fpga_dsack1_n), .fpga_berr_n(fpga_berr_n),
        .fpga_ciin_n(fpga_ciin_n),
        .fpga_ipl_n(fpga_ipl_n), .fpga_br_n(fpga_br_n), .fpga_cpu_halt_n(cpu_halt_req_n),
        .fpga_avec_n(fpga_avec_n), .cpu_sw_rst_n(cpu_sw_rst_n), .fpga_cpu_rst_in_n(fpga_cpu_rst_n),
        .ipc_clock_set(ipc_clock_set), .ipc_clock_ns(ipc_clock_ns),
        .ipc_overlay_set(ipc_overlay_set), .ipc_overlay_val(ipc_overlay_val),
        .ipc_bootrom_unmap(ipc_bootrom_unmap),
        .mem_req(cpu_req), .mem_we(cpu_we), .mem_word_addr(cpu_addr), .mem_be(cpu_be),
        .mem_wdata(cpu_wdata), .mem_rdata(sdram_rdata), .mem_ack(cpu_ack),
        .ext_irq_in({4'd0, vio2_irq, vio1_irq, vio0_irq, tty_irq}),
        .tty_tx_valid(bridge_tty_tx_valid), .tty_tx_data(bridge_tty_tx_data),
        .tty_tx_busy(vt100_fifo_full),
        .tty_rx_valid(tty_rx_valid), .tty_rx_data(tty_rx_data), .tty_irq(tty_irq),
        .vio0_ext_en(1'b1), .vio0_cs(vio0_cs), .vio0_we(vio0_we), .vio0_addr(vio0_addr),
        .vio0_be(vio0_be), .vio0_wdata(vio0_wdata), .vio0_rdata(vio0_rdata),
        .vio1_ext_en(1'b1), .vio1_cs(vio1_cs), .vio1_we(vio1_we), .vio1_addr(vio1_addr),
        .vio1_be(vio1_be), .vio1_wdata(vio1_wdata), .vio1_rdata(vio1_rdata),
        .vio2_ext_en(1'b1), .vio2_cs(vio2_cs), .vio2_we(vio2_we), .vio2_addr(vio2_addr),
        .vio2_be(vio2_be), .vio2_wdata(vio2_wdata), .vio2_rdata(vio2_rdata),
        .jdev_cs(jdev_cs), .jdev_we(jdev_we), .jdev_addr(jdev_addr), .jdev_be(jdev_be),
        .jdev_wdata(jdev_wdata), .jdev_rdata(jdev_rdata), .jdev_rst(jdev_rst)
    );

    // Multiplex console TX: RP2350B Boot Menu (via IPC) OR MC68030 Goldfish TTY!
    assign     tty_tx_valid = ipc_tty_valid || bridge_tty_tx_valid;
    assign     tty_tx_data  = ipc_tty_valid ? ipc_tty_data : bridge_tty_tx_data;

    // Clean MicroSD Bus Handoff: when RP2350B asserts ipc_cpu_hold=1 for Boot Menu FAT32 reads,
    // ECP5 holds u_vio_blk in reset and tri-states sd_clk / sd_cmd / sd_d3 (zero SPI contention!).
    wire sd_clk_drv, sd_cmd_drv, sd_d3_drv;
    assign sd_clk = ipc_cpu_hold ? 1'bZ : sd_clk_drv;
    assign sd_cmd = ipc_cpu_hold ? 1'bZ : sd_cmd_drv;
    assign sd_d3  = ipc_cpu_hold ? 1'bZ : sd_d3_drv;

    jes68k_virtio_blk_sd u_vio_blk (
        .clk_50m(clk_sys_50m), .rst_n(sys_rst_n && !ipc_cpu_hold), .area_start(disk_start), .area_secs(disk_secs),
        .reg_cs(vio0_cs), .reg_we(vio0_we), .reg_addr(vio0_addr), .reg_be(vio0_be),
        .reg_wdata(vio0_wdata), .reg_rdata(vio0_rdata), .irq_out(vio0_irq),
        .dma_req(blk_req), .dma_we(blk_we), .dma_word_addr(blk_addr),
        .dma_be(blk_be), .dma_wdata(blk_wdata), .dma_rdata(sdram_rdata), .dma_ack(blk_ack),
        .sd_clk(sd_clk_drv), .sd_mosi(sd_cmd_drv), .sd_miso(sd_d0), .sd_cs_n(sd_d3_drv), .sd_cd_n(sd_cd_n),
        .sd_ready(sd_ready), .sectors_read_cnt(), .sectors_written_cnt()
    );

    // NIC #0: vioif0 (0xFF01_0200, MAC 02:4A:45:53:68:01, J_ETH / LAN8720A PHYAD=0 + Shared Dual-PHY MDIO)
    wire        eth0_link_up, eth1_link_up, eth1_speed_100;
    wire        eth_mdio_o, eth_mdio_oe;
    wire        m0_tx_we, m0_tx_start, m0_tx_busy, m0_rx_rdy, m0_rx_cons;
    wire [10:0] m0_tx_waddr, m0_tx_len, m0_rx_len, m0_rx_raddr;
    wire [7:0]  m0_tx_wdata, m0_rx_rdata;
    wire [1:0]  eth0_txd_bus;

    assign {eth_txd1, eth_txd0} = eth0_txd_bus;
    assign eth_mdio = eth_mdio_oe ? eth_mdio_o : 1'bZ;

    jes68k_virtio_net_mmio #(
        .MAC_ADDR(48'h02_4A_45_53_68_01)
    ) u_vio_net0 (
        .clk_50m(clk_sys_50m), .rst_n(sys_rst_n),
        .reg_cs(vio1_cs), .reg_we(vio1_we), .reg_addr(vio1_addr), .reg_be(vio1_be),
        .reg_wdata(vio1_wdata), .reg_rdata(vio1_rdata), .irq_out(vio1_irq),
        .dma_req(net0_req), .dma_we(net0_we), .dma_word_addr(net0_addr),
        .dma_be(net0_be), .dma_wdata(net0_wdata), .dma_rdata(sdram_rdata), .dma_ack(net0_ack),
        .eth_link_up(eth0_link_up),
        .mac_tx_ram_we(m0_tx_we), .mac_tx_ram_waddr(m0_tx_waddr), .mac_tx_ram_wdata(m0_tx_wdata),
        .mac_tx_start(m0_tx_start), .mac_tx_len(m0_tx_len), .mac_tx_busy(m0_tx_busy),
        .mac_rx_frame_ready(m0_rx_rdy), .mac_rx_frame_len(m0_rx_len),
        .mac_rx_ram_raddr(m0_rx_raddr), .mac_rx_ram_rdata(m0_rx_rdata), .mac_rx_consume(m0_rx_cons)
    );

    jes68k_eth_rmii_mac #(
        .PHY_ADDR(5'd0),
        .PHY1_ADDR(5'd1),
        .MDIO_ENABLE(1'b1),
        .DUAL_PHY_POLL(1'b1)
    ) u_eth_mac0 (
        .clk_50m(clk_sys_50m), .rst_n(sys_rst_n),
        .eth_rst_n(eth_rst_n), .eth_txen(eth_txen), .eth_txd(eth0_txd_bus),
        .eth_rxd({eth_rxd1, eth_rxd0}), .eth_crs_dv(eth_crs_dv), .eth_rxer(eth_rxer),
        .eth_mdc(eth_mdc), .eth_mdio_i(eth_mdio), .eth_mdio_o(eth_mdio_o), .eth_mdio_oe(eth_mdio_oe),
        .link_up(eth0_link_up), .speed_100(), .full_duplex(),
        .link_up_phy1(eth1_link_up), .speed_100_phy1(eth1_speed_100), .full_duplex_phy1(),
        .ext_speed_100(1'b1),
        .tx_ram_we(m0_tx_we), .tx_ram_waddr(m0_tx_waddr), .tx_ram_wdata(m0_tx_wdata),
        .tx_start(m0_tx_start), .tx_len(m0_tx_len), .tx_busy(m0_tx_busy),
        .rx_frame_ready(m0_rx_rdy), .rx_frame_len(m0_rx_len),
        .rx_ram_raddr(m0_rx_raddr), .rx_ram_rdata(m0_rx_rdata), .rx_consume(m0_rx_cons),
        .mdio_req(1'b0), .mdio_write(1'b0), .mdio_reg_addr(5'd0), .mdio_wdata(16'h0),
        .mdio_done(), .mdio_rdata(),
        .tx_ok_cnt(), .rx_ok_cnt(), .rx_crc_err_cnt(), .rx_drop_cnt()
    );

    // NIC #1: vioif1 (0xFF01_0400, MAC 02:4A:45:53:68:02, J_ETH1 / LAN8720A PHYAD=1)
    wire        m1_tx_we, m1_tx_start, m1_tx_busy, m1_rx_rdy, m1_rx_cons;
    wire [10:0] m1_tx_waddr, m1_tx_len, m1_rx_len, m1_rx_raddr;
    wire [7:0]  m1_tx_wdata, m1_rx_rdata;
    wire [1:0]  eth1_txd_bus;

    assign {eth1_txd1, eth1_txd0} = eth1_txd_bus;

    jes68k_virtio_net_mmio #(
        .MAC_ADDR(48'h02_4A_45_53_68_02)
    ) u_vio_net1 (
        .clk_50m(clk_sys_50m), .rst_n(sys_rst_n),
        .reg_cs(vio2_cs), .reg_we(vio2_we), .reg_addr(vio2_addr), .reg_be(vio2_be),
        .reg_wdata(vio2_wdata), .reg_rdata(vio2_rdata), .irq_out(vio2_irq),
        .dma_req(net1_req), .dma_we(net1_we), .dma_word_addr(net1_addr),
        .dma_be(net1_be), .dma_wdata(net1_wdata), .dma_rdata(sdram_rdata), .dma_ack(net1_ack),
        .eth_link_up(eth1_link_up),
        .mac_tx_ram_we(m1_tx_we), .mac_tx_ram_waddr(m1_tx_waddr), .mac_tx_ram_wdata(m1_tx_wdata),
        .mac_tx_start(m1_tx_start), .mac_tx_len(m1_tx_len), .mac_tx_busy(m1_tx_busy),
        .mac_rx_frame_ready(m1_rx_rdy), .mac_rx_frame_len(m1_rx_len),
        .mac_rx_ram_raddr(m1_rx_raddr), .mac_rx_ram_rdata(m1_rx_rdata), .mac_rx_consume(m1_rx_cons)
    );

    jes68k_eth_rmii_mac #(
        .MDIO_ENABLE(1'b0),
        .DUAL_PHY_POLL(1'b0)
    ) u_eth_mac1 (
        .clk_50m(clk_sys_50m), .rst_n(sys_rst_n),
        .eth_rst_n(), .eth_txen(eth1_txen), .eth_txd(eth1_txd_bus),
        .eth_rxd({eth1_rxd1, eth1_rxd0}), .eth_crs_dv(eth1_crs_dv), .eth_rxer(1'b0),
        .eth_mdc(), .eth_mdio_i(1'b1), .eth_mdio_o(), .eth_mdio_oe(),
        .link_up(), .speed_100(), .full_duplex(),
        .link_up_phy1(), .speed_100_phy1(), .full_duplex_phy1(),
        .ext_speed_100(eth1_speed_100),
        .tx_ram_we(m1_tx_we), .tx_ram_waddr(m1_tx_waddr), .tx_ram_wdata(m1_tx_wdata),
        .tx_start(m1_tx_start), .tx_len(m1_tx_len), .tx_busy(m1_tx_busy),
        .rx_frame_ready(m1_rx_rdy), .rx_frame_len(m1_rx_len),
        .rx_ram_raddr(m1_rx_raddr), .rx_ram_rdata(m1_rx_rdata), .rx_consume(m1_rx_cons),
        .mdio_req(1'b0), .mdio_write(1'b0), .mdio_reg_addr(5'd0), .mdio_wdata(16'h0),
        .mdio_done(), .mdio_rdata(),
        .tx_ok_cnt(), .rx_ok_cnt(), .rx_crc_err_cnt(), .rx_drop_cnt()
    );

    jes68k_video_input u_video_input (
        .clk_50m(clk_sys_50m), .rst_n(sys_rst_n), .dev_rst(jdev_rst),
        .reg_cs(jdev_cs), .reg_we(jdev_we), .reg_addr(jdev_addr), .reg_be(jdev_be),
        .reg_wdata(jdev_wdata), .reg_rdata(jdev_rdata),
        .evt_valid(evt_valid), .evt_data(evt_data),
        .pix_x(hdmi_pix_x), .pix_y(hdmi_pix_y),
        .fb_active(sys_pic), .fb_r(sys_r), .fb_g(sys_g), .fb_b(sys_b),
        .vid_req(vid_req), .vid_urgent(vid_urgent), .vid_word_addr(vid_addr),
        .vid_rvalid(sdram_rvalid), .vid_ack(vid_ack), .vid_rdata(sdram_rdata)
    );

    assign {pcm_left, pcm_right} = 32'd0;
    assign ipc_irq_n = ~(vio0_irq | vio1_irq | vio2_irq | tty_irq);
    assign led_z80   = eth1_link_up;
    assign led_eth   = eth0_link_up | sd_ready;
`endif

    // ------------------------------------------------------------------------
    // 6. HDMI 640x480@60Hz Live 80x30 VT100 Console + PCM5102A Stereo I2S Audio
    // ------------------------------------------------------------------------
    wire [7:0] vt_r, vt_g, vt_b;

    jes68k_hdmi_vt100 u_hdmi_vt100 (
        .clk_50m(clk_sys_50m), .rst_n(sys_rst_n),
        .tx_valid(tty_tx_valid), .tx_data(tty_tx_data), .fifo_full(vt100_fifo_full),
        .pix_x(hdmi_pix_x), .pix_y(hdmi_pix_y),
        .vid_r(vt_r), .vid_g(vt_g), .vid_b(vt_b),
        .ready(), .cursor_col(), .cursor_row()
    );

    jes68k_hdmi_audio u_hdmi_audio (
        .clk_50m(clk_sys_50m), .clk_pix_25m(clk_pix_25m), .clk_tmds_125m(clk_tmds_125m),
        .rst_n(sys_rst_n),
        .test_pattern_en(1'b0), .ext_r(sys_pic ? sys_r : vt_r), .ext_g(sys_pic ? sys_g : vt_g), .ext_b(sys_pic ? sys_b : vt_b),
        .pix_x(hdmi_pix_x), .pix_y(hdmi_pix_y), .pix_de(), .pix_hsync(), .pix_vsync(),
        .tmds_ch0(), .tmds_ch1(), .tmds_ch2(),
        .hdmi_d0_p(hdmi_d0_p_raw), .hdmi_d0_n(hdmi_d0_n_raw),
        .hdmi_d1_p(hdmi_d1_p_raw), .hdmi_d1_n(hdmi_d1_n_raw),
        .hdmi_d2_p(hdmi_d2_p_raw), .hdmi_d2_n(hdmi_d2_n_raw),
        .hdmi_clk_p(hdmi_clk_p_raw), .hdmi_clk_n(hdmi_clk_n_raw),
        .audio_enable(sys_rst_n), .pcm_left(pcm_left), .pcm_right(pcm_right),
        .pcm_req(pcm_req), .i2s_bck(i2s_bck), .i2s_lrck(i2s_lrck), .i2s_data(i2s_data), .audio_mute_n(audio_mute_n)
    );

    // ------------------------------------------------------------------------
    // 7. Full-Duplex Goldfish TTY 115200 8N1 UART (Cisco RJ45 + RP2350B CDC/KBD)
    //    4096-byte DP16KD EBR TX FIFO absorbs entire dmesg screens without drops!
    // ------------------------------------------------------------------------
    localparam [8:0] UART_DIV      = 9'd434; // 50 MHz / 115200 = 434.03
    localparam [8:0] UART_HALF_DIV = 9'd217;

    reg [7:0]  utx_fifo [0:4095];
    reg [11:0] utx_wptr, utx_rptr;
    reg [12:0] utx_cnt;
    reg [7:0]  utx_head_reg;
    wire       utx_push = tty_tx_valid && (utx_cnt < 13'd4096);
    reg [8:0]  uart_cnt;
    reg [3:0]  uart_bits;
    reg [9:0]  uart_sh;
    reg        utx_load_pend;
    wire       utx_pop  = (uart_bits == 4'd0) && !utx_load_pend && (utx_cnt != 13'd0);

    always @(posedge clk_sys_50m) begin
        if (utx_push)
            utx_fifo[utx_wptr] <= tty_tx_data;
        if (utx_pop)
            utx_head_reg <= utx_fifo[utx_rptr];
    end

    always @(posedge clk_sys_50m or negedge sys_rst_n) begin
        if (!sys_rst_n) begin
            utx_wptr      <= 12'd0;
            utx_rptr      <= 12'd0;
            utx_cnt       <= 13'd0;
            utx_load_pend <= 1'b0;
            uart_cnt      <= 9'd0;
            uart_bits     <= 4'd0;
            uart_sh       <= 10'h3FF;
        end else begin
            if (utx_push) utx_wptr <= utx_wptr + 12'd1;
            if (utx_pop)  utx_rptr <= utx_rptr + 12'd1;
            case ({utx_push, utx_pop})
                2'b10: utx_cnt <= utx_cnt + 13'd1;
                2'b01: utx_cnt <= utx_cnt - 13'd1;
                default: ;
            endcase

            if (utx_load_pend) begin
                utx_load_pend <= 1'b0;
                uart_sh       <= {1'b1, utx_head_reg, 1'b0};
                uart_bits     <= 4'd10;
                uart_cnt      <= 9'd0;
            end else if (uart_bits == 4'd0) begin
                if (utx_pop)
                    utx_load_pend <= 1'b1;
            end else if (uart_cnt == UART_DIV) begin
                uart_cnt  <= 9'd0;
                uart_sh   <= {1'b1, uart_sh[9:1]};
                uart_bits <= uart_bits - 4'd1;
            end else begin
                uart_cnt <= uart_cnt + 9'd1;
            end
        end
    end

    // 115200 8N1 UART RX -> Goldfish TTY RX FIFO (receives J_CON, J_PWR CDC & J_USBA KBD!)
    reg [2:0] urx_sync;
    reg [8:0] urx_cnt;
    reg [3:0] urx_bit;
    reg [7:0] urx_sh;
    reg       urx_active;
    reg       urx_valid_r;
    reg [7:0] urx_data_r;

    assign tty_rx_valid = urx_valid_r;
    assign tty_rx_data  = urx_data_r;

    always @(posedge clk_sys_50m or negedge sys_rst_n) begin
        if (!sys_rst_n) begin
            urx_sync    <= 3'b111;
            urx_cnt     <= 9'd0;
            urx_bit     <= 4'd0;
            urx_sh      <= 8'h00;
            urx_active  <= 1'b0;
            urx_valid_r <= 1'b0;
            urx_data_r  <= 8'h00;
        end else begin
            urx_sync    <= {urx_sync[1:0], ipc_uart_rx};
            urx_valid_r <= 1'b0;
            if (!urx_active) begin
                if (urx_sync[2:1] == 2'b10) begin
                    urx_active <= 1'b1;
                    urx_cnt    <= UART_HALF_DIV;
                    urx_bit    <= 4'd0;
                end
            end else if (urx_cnt == 9'd0) begin
                if (urx_bit == 4'd0) begin
                    if (urx_sync[2] == 1'b0) begin
                        urx_bit <= 4'd1;
                        urx_cnt <= UART_DIV;
                    end else begin
                        urx_active <= 1'b0;
                    end
                end else if (urx_bit <= 4'd8) begin
                    urx_sh  <= {urx_sync[2], urx_sh[7:1]};
                    urx_bit <= urx_bit + 4'd1;
                    urx_cnt <= UART_DIV;
                end else begin
                    if (urx_sync[2] == 1'b1) begin
                        urx_data_r  <= urx_sh;
                        urx_valid_r <= 1'b1;
                    end
                    urx_active <= 1'b0;
                end
            end else begin
                urx_cnt <= urx_cnt - 9'd1;
            end
        end
    end

    assign ipc_uart_tx = uart_sh[0];
    assign led_68k     = ~fpga_as_n && !cpu_rests;

endmodule
