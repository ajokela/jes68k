// ============================================================================
// JES-68K — Full-Board 205-Pin Verilator Co-Simulation Wrapper
// Instantiates the synthesized top-level rtl/jes68k_ecp5_top.v (only its PLL is
// replaced: the clocks come from outside, at their real ratio) with the board's
// pull-ups, the level shifters and the coprocessor's select logic between the
// sockets and the FPGA, external IC tri-state bus drivers, and live electrical
// contention detectors for:
//   - MC68030RC Data Bus D[31:0], on both sides of U_LS1/U_LS2 (SN74LVC16T245)
//   - 2x AS4C32M16SB-7TCN 32-bit SDRAM DQ[31:0]
//   - Shared Hirose microSD SPI Bus (ECP5 Bank 3 <-> RP2350B SPI0)
//   - Shared Dual-LAN8720A Clause-22 MDIO Bus
//   - Open-drain MC68030 /RESET & /HALT lines
//   - Bank 8 RP2350B <-> ECP5 SPI IPC MISO
// ============================================================================
`timescale 1ns/1ps

// Designs without a Linux machine: a Sega Genesis or a TI calculator
`ifdef JES68K_GENESIS
`define JES68K_CONSOLE
`endif
`ifdef JES68K_TI68K
`define JES68K_CONSOLE
`endif

module jes68k_board_tb (
    input  wire        clk_50m,              // Y1
    input  wire        clk_100m,             // from the PLL, in phase with clk_50m
    input  wire        clk_25m,
    input  wire        pll_locked,
    input  wire        keep_clk,             // Y4 and U_KEEPCLK: clocks the CPU while the FPGA does not

    // Socket of the MC68030RC (cosim/chips/mc68030.cpp sits in it)
    input  wire [31:0] cpu_a,
    input  wire [31:0] cpu_d_out,
    input  wire        cpu_d_oe,
    output wire [31:0] cpu_d_in,
    input  wire        cpu_rw,
    input  wire        cpu_as_n,
    input  wire        cpu_ds_n,
    input  wire        cpu_rmc_n,
    input  wire [1:0]  cpu_siz,
    input  wire [2:0]  cpu_fc,
    output wire        cpu_dsack0_n,
    output wire        cpu_dsack1_n,
    output wire        cpu_berr_n,
    output wire [2:0]  cpu_ipl_n,
    output wire        cpu_avec_n,
    output wire        cpu_br_n,
    output wire        cpu_ciin_n,
    output wire        cpu_sterm_n,
    output wire        cpu_bgack_n,
    output wire        cpu_cback_n,
    input  wire        cpu_ecs_n,
    input  wire        cpu_bg_n,
    input  wire        cpu_cbreq_n,
    input  wire        cpu_ciout_n,
    input  wire        cpu_ipend_n,
    input  wire        cpu_reset_low,        // the RESET instruction pulls the line
    output wire        cpu_clk,
    output wire        cpu_data_dir,
    output wire        cpu_data_oe_n,
    output wire        cpu_rst_n_pin,
    output wire        cpu_halt_n_pin,

    // Socket of the MC68882RC (cosim/chips/mc68882.cpp); it shares address, strobes and data with the CPU
    input  wire        fpu_sense_n,          // low while a chip sits in the socket
    output wire        fpu_cs_n,
    input  wire [31:0] fpu_d_out,
    input  wire        fpu_d_oe,
    input  wire        fpu_dsack0_n,
    input  wire        fpu_dsack1_n,

    // 2x AS4C32M16SB-7TCN Physical SDRAM Pins
    output wire        sdram_clk,
    output wire        sdram_cke,
    output wire        sdram_cs_n,
    output wire        sdram_ras_n,
    output wire        sdram_cas_n,
    output wire        sdram_we_n,
    output wire [1:0]  sdram_ba,
    output wire [12:0] sdram_a,
    output wire [3:0]  sdram_dqm,
    input  wire [31:0] sdram_dq_drv,
    input  wire        sdram_dq_drv_oe,
    output wire [31:0] sdram_dq_pin,

    // Shared Hirose microSD Slot (driven by RP2350B SPI0 when rp_sd_oe=1, or ECP5 when ipc_cpu_hold=0)
    input  wire        rp_sd_oe,
    input  wire        rp_sd_clk,
    input  wire        rp_sd_cmd,
    input  wire        rp_sd_cs_n,
    input  wire        sd_card_miso,
    input  wire        sd_cd_n,
    output wire        sd_clk_pin,
    output wire        sd_cmd_pin,
    output wire        sd_cs_n_pin,

    // Dual 100BASE-TX LAN8720A RMII + Shared MDIO Pins
    output wire        eth_rst_n,
    output wire        eth0_txen,
    output wire [1:0]  eth0_txd,
    input  wire [1:0]  eth0_rxd,
    input  wire        eth0_crs_dv,
    input  wire        eth0_rxer,
    output wire        eth1_txen,
    output wire [1:0]  eth1_txd,
    input  wire [1:0]  eth1_rxd,
    input  wire        eth1_crs_dv,
    output wire        eth_mdc,
    input  wire        phy_mdio_drv,
    input  wire        phy_mdio_oe,
    output wire        eth_mdio_pin,

    // Bank 8 RP2350B <-> ECP5 IPC SPI + Console UART
    input  wire        ipc_clk,
    input  wire        ipc_cs_n,
    input  wire        ipc_mosi,
    output wire        ipc_miso_pin,
    output wire        ipc_irq_n,
    input  wire        ipc_uart_rx,
    output wire        ipc_uart_tx,

    // HDMI TMDS + I2S + Front Panel LEDs
    output wire        hdmi_d0_p, hdmi_d0_n,
    output wire        hdmi_d1_p, hdmi_d1_n,
    output wire        hdmi_d2_p, hdmi_d2_n,
    output wire        hdmi_clk_p, hdmi_clk_n,
    output wire        i2s_bck, i2s_lrck, i2s_data, audio_mute_n,
    output wire        led_68k, led_z80, led_eth,

    // Board-level electrical contention monitors & internal probe taps (read-only)
    output wire        conflict_cpu_d,
    output wire        conflict_sdram_dq,
    output wire        conflict_sd_bus,
    output wire        mon_por_done,
    output wire        mon_sdram_init_done,
    output wire        mon_ipc_cpu_hold,
    output wire        mon_sd_ready,
    output wire        mon_eth0_link_up,
    output wire        mon_eth1_link_up,
    output wire [9:0]  mon_hdmi_x,
    output wire [9:0]  mon_hdmi_y,
    output wire [7:0]  mon_vt_r,
    output wire [7:0]  mon_vt_g,
    output wire [7:0]  mon_vt_b,
    output reg         mon_hdmi_px_valid,   // the pixel that the HDMI encoder has just taken
    output reg  [9:0]  mon_hdmi_px_x,
    output reg  [9:0]  mon_hdmi_px_y,
    output reg  [23:0] mon_hdmi_px_rgb,
    output wire [11:0] mon_ipc_pad1,
    output wire [11:0] mon_ipc_pad2,
    output wire [2:0]  mon_ipc_mouse_btn,
    output wire [7:0]  mon_ipc_mouse_dx,
    output wire [7:0]  mon_ipc_mouse_dy
);

    // Tri-state wires matching physical motherboard copper nets
    wire [31:0] fpga_d_bus;
    wire [31:0] sdram_dq_bus;
    wire        rst_n_net;
    wire        halt_n_net;
    wire        sd_clk_net;
    wire        sd_cmd_net;
    wire        sd_d3_net;
    wire        ipc_d1_net;
    wire        eth_mdio_net;

    // Physical board pull-ups (4.7K on /RESET, /HALT, MDIO, SD_CS_N/CMD, IPC_D1)
    pullup (rst_n_net);
    pullup (halt_n_net);
    pullup (eth_mdio_net);
    pullup (sd_cmd_net);
    pullup (sd_d3_net);
`ifdef JES68K_CONSOLE
    pullup (sd_clk_net);   // only here, to see whether the FPGA drives it
`endif
    pullup (ipc_d1_net);

    // External IC drivers onto shared tri-state nets
    assign sdram_dq_bus = sdram_dq_drv_oe ? sdram_dq_drv : 32'hZZZZ_ZZZZ;
    assign sd_clk_net   = rp_sd_oe        ? rp_sd_clk    : 1'bZ;
    assign sd_cmd_net   = rp_sd_oe        ? rp_sd_cmd    : 1'bZ;
    assign sd_d3_net    = rp_sd_oe        ? rp_sd_cs_n   : 1'bZ;
    assign eth_mdio_net = phy_mdio_oe     ? phy_mdio_drv : 1'bZ;

    assign sdram_dq_pin   = sdram_dq_bus;
    assign cpu_rst_n_pin  = rst_n_net;
    assign cpu_halt_n_pin = halt_n_net;
    assign sd_clk_pin     = sd_clk_net;
    assign sd_cmd_pin     = sd_cmd_net;
    assign sd_cs_n_pin    = sd_d3_net;
    assign ipc_miso_pin   = ipc_d1_net;
    assign eth_mdio_pin   = eth_mdio_net;

    assign rst_n_net      = cpu_reset_low ? 1'b0 : 1'bZ;

    // U_LS1/U_LS2: the CPU's 5 V data bus on one side, the FPGA's 3.3 V bus on the other. With them off, each side sees
    // only its own drivers. A bus that nobody drives shows a pattern no test expects.
    wire        ls_to_cpu  = !cpu_data_oe_n &&  cpu_data_dir;
    wire        ls_to_fpga = !cpu_data_oe_n && !cpu_data_dir;
    wire [31:0] cpu_d_net  = cpu_d_oe ? cpu_d_out : fpu_d_oe ? fpu_d_out
                           : (ls_to_cpu && u_dut.fpga_d_oe) ? u_dut.fpga_d_out : 32'hA55A_3CC3;
    assign cpu_d_in   = cpu_d_net;
    assign fpga_d_bus = ls_to_fpga ? cpu_d_net : 32'hZZZZ_ZZZZ;

    // Between CPU and MC68882, without the FPGA: U_FPU_DEC1/DEC2 and U_FPU_CS_GATE select it by function code and address,
    // U_FPU_DEC3 answers with a bus error if the socket is empty, U_FPU_COMB joins both answers
    wire fpga_dsack0_n, fpga_dsack1_n, fpga_berr_n;
    assign fpu_cs_n     = !(cpu_fc == 3'd7 && cpu_a[19:13] == 7'b0010_001 && rst_n_net) || cpu_as_n;
    assign cpu_dsack0_n = fpga_dsack0_n && fpu_dsack0_n;
    assign cpu_dsack1_n = fpga_dsack1_n && fpu_dsack1_n;
    assign cpu_berr_n   = fpga_berr_n && !(fpu_sense_n && !fpu_cs_n);

    // The CPU's clock line: the FPGA drives it once its PLL has locked, until then only Y4 does (through 330 ohm)
    wire fpga_clk_net;
    assign cpu_clk = u_dut.cpu_clk_on ? fpga_clk_net : keep_clk;

    // The 205-pin Lattice ECP5-85F top level
    jes68k_ecp5_top u_dut (
        .clk_50m(clk_50m), .sim_clk_100m(clk_100m), .sim_clk_25m(clk_25m), .sim_pll_locked(pll_locked),

        // Bank 6: MC68030 Data Bus D[31:0]
        .fpga_d0(fpga_d_bus[0]),   .fpga_d1(fpga_d_bus[1]),   .fpga_d2(fpga_d_bus[2]),   .fpga_d3(fpga_d_bus[3]),
        .fpga_d4(fpga_d_bus[4]),   .fpga_d5(fpga_d_bus[5]),   .fpga_d6(fpga_d_bus[6]),   .fpga_d7(fpga_d_bus[7]),
        .fpga_d8(fpga_d_bus[8]),   .fpga_d9(fpga_d_bus[9]),   .fpga_d10(fpga_d_bus[10]), .fpga_d11(fpga_d_bus[11]),
        .fpga_d12(fpga_d_bus[12]), .fpga_d13(fpga_d_bus[13]), .fpga_d14(fpga_d_bus[14]), .fpga_d15(fpga_d_bus[15]),
        .fpga_d16(fpga_d_bus[16]), .fpga_d17(fpga_d_bus[17]), .fpga_d18(fpga_d_bus[18]), .fpga_d19(fpga_d_bus[19]),
        .fpga_d20(fpga_d_bus[20]), .fpga_d21(fpga_d_bus[21]), .fpga_d22(fpga_d_bus[22]), .fpga_d23(fpga_d_bus[23]),
        .fpga_d24(fpga_d_bus[24]), .fpga_d25(fpga_d_bus[25]), .fpga_d26(fpga_d_bus[26]), .fpga_d27(fpga_d_bus[27]),
        .fpga_d28(fpga_d_bus[28]), .fpga_d29(fpga_d_bus[29]), .fpga_d30(fpga_d_bus[30]), .fpga_d31(fpga_d_bus[31]),

        // Bank 7: MC68030 Address Bus A[31:0]
        .fpga_a0(cpu_a[0]),   .fpga_a1(cpu_a[1]),   .fpga_a2(cpu_a[2]),   .fpga_a3(cpu_a[3]),
        .fpga_a4(cpu_a[4]),   .fpga_a5(cpu_a[5]),   .fpga_a6(cpu_a[6]),   .fpga_a7(cpu_a[7]),
        .fpga_a8(cpu_a[8]),   .fpga_a9(cpu_a[9]),   .fpga_a10(cpu_a[10]), .fpga_a11(cpu_a[11]),
        .fpga_a12(cpu_a[12]), .fpga_a13(cpu_a[13]), .fpga_a14(cpu_a[14]), .fpga_a15(cpu_a[15]),
        .fpga_a16(cpu_a[16]), .fpga_a17(cpu_a[17]), .fpga_a18(cpu_a[18]), .fpga_a19(cpu_a[19]),
        .fpga_a20(cpu_a[20]), .fpga_a21(cpu_a[21]), .fpga_a22(cpu_a[22]), .fpga_a23(cpu_a[23]),
        .fpga_a24(cpu_a[24]), .fpga_a25(cpu_a[25]), .fpga_a26(cpu_a[26]), .fpga_a27(cpu_a[27]),
        .fpga_a28(cpu_a[28]), .fpga_a29(cpu_a[29]), .fpga_a30(cpu_a[30]), .fpga_a31(cpu_a[31]),

        // Bank 0: MC68030 Control Bus
        .fpga_rw(cpu_rw), .fpga_as_n(cpu_as_n), .fpga_ds_n(cpu_ds_n),
        .fpga_siz0(cpu_siz[0]), .fpga_siz1(cpu_siz[1]),
        .fpga_fc0(cpu_fc[0]), .fpga_fc1(cpu_fc[1]), .fpga_fc2(cpu_fc[2]),
        .fpga_rmc_n(cpu_rmc_n), .fpga_bg_n(cpu_bg_n), .fpga_cbreq_n(cpu_cbreq_n),
        .fpga_ecs_n(cpu_ecs_n), .fpga_ciout_n(cpu_ciout_n), .fpga_ipend_n(cpu_ipend_n),
        .fpga_dsack0_n(fpga_dsack0_n), .fpga_dsack1_n(fpga_dsack1_n),
        .fpga_sterm_n(cpu_sterm_n), .fpga_berr_n(fpga_berr_n),
        .fpga_ipl0_n(cpu_ipl_n[0]), .fpga_ipl1_n(cpu_ipl_n[1]), .fpga_ipl2_n(cpu_ipl_n[2]),
        .fpga_br_n(cpu_br_n), .fpga_bgack_n(cpu_bgack_n), .fpga_avec_n(cpu_avec_n),
        .fpga_ciin_n(cpu_ciin_n), .fpga_cback_n(cpu_cback_n),
        .fpga_data_dir(cpu_data_dir),

        // Bank 1: HDMI, Dual RMII Ethernet, I2S, CPU Ctrl, Console RX
        .hdmi_d0_p_raw(hdmi_d0_p), .hdmi_d0_n_raw(hdmi_d0_n),
        .hdmi_d1_p_raw(hdmi_d1_p), .hdmi_d1_n_raw(hdmi_d1_n),
        .hdmi_d2_p_raw(hdmi_d2_p), .hdmi_d2_n_raw(hdmi_d2_n),
        .hdmi_clk_p_raw(hdmi_clk_p), .hdmi_clk_n_raw(hdmi_clk_n),
        .eth_txd0(eth0_txd[0]), .eth_txd1(eth0_txd[1]), .eth_txen(eth0_txen),
        .eth_rxd0(eth0_rxd[0]), .eth_rxd1(eth0_rxd[1]), .eth_crs_dv(eth0_crs_dv), .eth_rxer(eth0_rxer),
        .eth_mdc(eth_mdc), .eth_mdio(eth_mdio_net), .eth_rst_n(eth_rst_n),
        .eth1_txd0(eth1_txd[0]), .eth1_txd1(eth1_txd[1]), .eth1_txen(eth1_txen),
        .eth1_rxd0(eth1_rxd[0]), .eth1_rxd1(eth1_rxd[1]), .eth1_crs_dv(eth1_crs_dv),
        .i2s_bck(i2s_bck), .i2s_lrck(i2s_lrck), .i2s_data(i2s_data), .audio_mute_n(audio_mute_n),
        .fpga_data_oe_n(cpu_data_oe_n), .fpga_cpu_clk(fpga_clk_net),
        .fpga_cpu_rst_n(rst_n_net), .fpga_cpu_halt_n(halt_n_net),
        .ipc_uart_rx(ipc_uart_rx),

        // Banks 2 & 3: 128 MB 32-bit SDRAM
        .sdram_a0(sdram_a[0]),   .sdram_a1(sdram_a[1]),   .sdram_a2(sdram_a[2]),   .sdram_a3(sdram_a[3]),
        .sdram_a4(sdram_a[4]),   .sdram_a5(sdram_a[5]),   .sdram_a6(sdram_a[6]),   .sdram_a7(sdram_a[7]),
        .sdram_a8(sdram_a[8]),   .sdram_a9(sdram_a[9]),   .sdram_a10(sdram_a[10]), .sdram_a11(sdram_a[11]),
        .sdram_a12(sdram_a[12]),
        .sdram_ba0(sdram_ba[0]), .sdram_ba1(sdram_ba[1]),
        .sdram_clk(sdram_clk), .sdram_cke(sdram_cke), .sdram_cs_n(sdram_cs_n),
        .sdram_ras_n(sdram_ras_n), .sdram_cas_n(sdram_cas_n), .sdram_we_n(sdram_we_n),
        .sdram_dqm0(sdram_dqm[0]), .sdram_dqm1(sdram_dqm[1]), .sdram_dqm2(sdram_dqm[2]), .sdram_dqm3(sdram_dqm[3]),
        .sdram_dq0(sdram_dq_bus[0]),   .sdram_dq1(sdram_dq_bus[1]),   .sdram_dq2(sdram_dq_bus[2]),   .sdram_dq3(sdram_dq_bus[3]),
        .sdram_dq4(sdram_dq_bus[4]),   .sdram_dq5(sdram_dq_bus[5]),   .sdram_dq6(sdram_dq_bus[6]),   .sdram_dq7(sdram_dq_bus[7]),
        .sdram_dq8(sdram_dq_bus[8]),   .sdram_dq9(sdram_dq_bus[9]),   .sdram_dq10(sdram_dq_bus[10]), .sdram_dq11(sdram_dq_bus[11]),
        .sdram_dq12(sdram_dq_bus[12]), .sdram_dq13(sdram_dq_bus[13]), .sdram_dq14(sdram_dq_bus[14]), .sdram_dq15(sdram_dq_bus[15]),
        .sdram_dq16(sdram_dq_bus[16]), .sdram_dq17(sdram_dq_bus[17]), .sdram_dq18(sdram_dq_bus[18]), .sdram_dq19(sdram_dq_bus[19]),
        .sdram_dq20(sdram_dq_bus[20]), .sdram_dq21(sdram_dq_bus[21]), .sdram_dq22(sdram_dq_bus[22]), .sdram_dq23(sdram_dq_bus[23]),
        .sdram_dq24(sdram_dq_bus[24]), .sdram_dq25(sdram_dq_bus[25]), .sdram_dq26(sdram_dq_bus[26]), .sdram_dq27(sdram_dq_bus[27]),
        .sdram_dq28(sdram_dq_bus[28]), .sdram_dq29(sdram_dq_bus[29]), .sdram_dq30(sdram_dq_bus[30]), .sdram_dq31(sdram_dq_bus[31]),

        // Bank 3: Shared Hirose microSD + LEDs
        .sd_clk(sd_clk_net), .sd_cmd(sd_cmd_net), .sd_d3(sd_d3_net),
        .sd_d0(sd_card_miso), .sd_d1(1'b1), .sd_d2(1'b1), .sd_cd_n(sd_cd_n),
        .led_68k(led_68k), .led_z80(led_z80), .led_eth(led_eth),

        // Bank 8: QSPI Config Flash (idle) + RP2350B Fast IPC
        .fpga_fl_cs_n(1'b1), .fpga_fl_mosi(1'b1), .fpga_fl_miso(1'b1),
        .fpga_fl_wp_n(1'b1), .fpga_fl_hold_n(1'b1),
        .ipc_clk(ipc_clk), .ipc_cs_n(ipc_cs_n), .ipc_d0(ipc_mosi),
        .ipc_d1(ipc_d1_net), .ipc_d2(1'b1), .ipc_d3(1'b1),
        .ipc_irq_n(ipc_irq_n), .ipc_uart_tx(ipc_uart_tx)
    );

    // Live electrical bus-contention monitors: two drivers on the 5 V side, or on the 3.3 V side, of the data bus
    assign conflict_cpu_d      = (cpu_d_oe && fpu_d_oe) || (cpu_d_oe && ls_to_cpu) || (fpu_d_oe && ls_to_cpu) || (ls_to_fpga && u_dut.fpga_d_oe);
    assign conflict_sdram_dq   = sdram_dq_drv_oe && u_dut.sdram_dq_oe;
`ifdef JES68K_CONSOLE
    // This design never drives the card, so the RP2350B may use it while the game runs. Its levels must arrive unchanged,
    // and with nobody driving, the pull-ups must win.
    assign conflict_sd_bus     = rp_sd_oe ? ({sd_clk_net, sd_cmd_net, sd_d3_net} != {rp_sd_clk, rp_sd_cmd, rp_sd_cs_n})
                                          : !(sd_clk_net && sd_cmd_net && sd_d3_net);
`else
    assign conflict_sd_bus     = rp_sd_oe && !u_dut.ipc_cpu_hold;
`endif

    // Non-invasive diagnostic monitors
    assign mon_por_done        = u_dut.por_done;
    assign mon_sdram_init_done = u_dut.sdram_init_done;
    assign mon_ipc_cpu_hold    = u_dut.ipc_cpu_hold;
    assign mon_sd_ready        = u_dut.sd_ready;
`ifdef JES68K_CONSOLE
    assign {mon_eth0_link_up, mon_eth1_link_up} = 2'b00;
`elsif JES68K_MAC
    assign {mon_eth0_link_up, mon_eth1_link_up} = 2'b00;
`elsif JES68K_MVME147
    assign {mon_eth0_link_up, mon_eth1_link_up} = {u_dut.eth0_link_up, 1'b0};
`else
    assign mon_eth0_link_up    = u_dut.eth0_link_up;
    assign mon_eth1_link_up    = u_dut.eth1_link_up;
`endif
    assign mon_hdmi_x          = u_dut.hdmi_pix_x;
    assign mon_hdmi_y          = u_dut.hdmi_pix_y;
    assign mon_vt_r            = u_dut.vt_r;
    assign mon_vt_g            = u_dut.vt_g;
    assign mon_vt_b            = u_dut.vt_b;
    always @(posedge u_dut.clk_pix_25m) begin
        mon_hdmi_px_valid <= u_dut.u_hdmi_audio.pix_de;
        mon_hdmi_px_x     <= u_dut.hdmi_pix_x;
        mon_hdmi_px_y     <= u_dut.hdmi_pix_y;
        mon_hdmi_px_rgb   <= {u_dut.u_hdmi_audio.vid_r, u_dut.u_hdmi_audio.vid_g, u_dut.u_hdmi_audio.vid_b};
    end
    assign mon_ipc_pad1        = u_dut.ipc_pad1_state;
    assign mon_ipc_pad2        = u_dut.ipc_pad2_state;
    assign mon_ipc_mouse_btn   = u_dut.ipc_mouse_btn;
    assign mon_ipc_mouse_dx    = u_dut.ipc_mouse_dx;
    assign mon_ipc_mouse_dy    = u_dut.ipc_mouse_dy;

endmodule
