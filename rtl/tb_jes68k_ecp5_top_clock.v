// The whole FPGA design with the clock and the reset pull-ups of the board: when may the CPU clock pin take over, and does the
// CPU get a full reset each time? Compiled with SYNTHESIS, so that the very lines that go into the FPGA are tested.
`timescale 1ns/1ps
module tb_jes68k_ecp5_top_clock;
    reg  clk_50m = 1'b0;  always #10 clk_50m = ~clk_50m;                          // Y1
    reg  osc = 1'b0;      initial begin #3.7; forever #10.0007 osc = ~osc; end    // Y4, a little slower: every phase comes by
    reg  div = 1'b0;      always @(posedge osc) div <= #3 ~div;                   // U_KEEPCLK
    wire fpga_cpu_clk;    buf (pull1, pull0) r_keepclk (fpga_cpu_clk, div);       // R_KEEPCLK, 330 ohm
    tri1 fpga_cpu_rst_n, fpga_cpu_halt_n;
    supply1 fpga_rw, fpga_as_n, fpga_ds_n, fpga_rmc_n, fpga_bg_n, fpga_cbreq_n, fpga_ecs_n, fpga_ciout_n, fpga_ipend_n,
        ipc_uart_rx, sd_d0, sd_cd_n, fpga_fl_cs_n, fpga_fl_wp_n, fpga_fl_hold_n, ipc_cs_n;
    supply0 fpga_a0, fpga_a1, fpga_a2, fpga_a3, fpga_a4, fpga_a5, fpga_a6, fpga_a7, fpga_a8, fpga_a9, fpga_a10, fpga_a11,
        fpga_a12, fpga_a13, fpga_a14, fpga_a15, fpga_a16, fpga_a17, fpga_a18, fpga_a19, fpga_a20, fpga_a21, fpga_a22, fpga_a23,
        fpga_a24, fpga_a25, fpga_a26, fpga_a27, fpga_a28, fpga_a29, fpga_a30, fpga_a31, fpga_siz0, fpga_siz1, fpga_fc0, fpga_fc1,
        fpga_fc2, eth_rxd0, eth_rxd1, eth_crs_dv, eth_rxer, eth1_rxd0, eth1_rxd1, eth1_crs_dv, sd_d1, sd_d2, fpga_fl_mosi,
        fpga_fl_miso, ipc_clk, ipc_d0, ipc_d2, ipc_d3;
    wire fpga_d0, fpga_d1, fpga_d2, fpga_d3, fpga_d4, fpga_d5, fpga_d6, fpga_d7, fpga_d8, fpga_d9, fpga_d10, fpga_d11, fpga_d12,
        fpga_d13, fpga_d14, fpga_d15, fpga_d16, fpga_d17, fpga_d18, fpga_d19, fpga_d20, fpga_d21, fpga_d22, fpga_d23, fpga_d24,
        fpga_d25, fpga_d26, fpga_d27, fpga_d28, fpga_d29, fpga_d30, fpga_d31, fpga_dsack0_n, fpga_dsack1_n, fpga_sterm_n,
        fpga_berr_n, fpga_ipl0_n, fpga_ipl1_n, fpga_ipl2_n, fpga_br_n, fpga_bgack_n, fpga_avec_n, fpga_ciin_n, fpga_cback_n,
        fpga_data_dir, hdmi_d0_p_raw, hdmi_d0_n_raw, hdmi_d1_p_raw, hdmi_d1_n_raw, hdmi_d2_p_raw, hdmi_d2_n_raw, hdmi_clk_p_raw,
        hdmi_clk_n_raw, eth_txd0, eth_txd1, eth_txen, eth_mdc, eth_mdio, eth_rst_n, eth1_txd0, eth1_txd1, eth1_txen, i2s_bck,
        i2s_lrck, i2s_data, audio_mute_n, fpga_data_oe_n, sdram_a0, sdram_a1, sdram_a2, sdram_a3, sdram_a4, sdram_a5, sdram_a6,
        sdram_a7, sdram_a8, sdram_a9, sdram_a10, sdram_a11, sdram_a12, sdram_ba0, sdram_ba1, sdram_clk, sdram_cke, sdram_cs_n,
        sdram_ras_n, sdram_cas_n, sdram_we_n, sdram_dqm0, sdram_dqm1, sdram_dqm2, sdram_dqm3, sdram_dq0, sdram_dq1, sdram_dq2,
        sdram_dq3, sdram_dq4, sdram_dq5, sdram_dq6, sdram_dq7, sdram_dq8, sdram_dq9, sdram_dq10, sdram_dq11, sdram_dq12,
        sdram_dq13, sdram_dq14, sdram_dq15, sdram_dq16, sdram_dq17, sdram_dq18, sdram_dq19, sdram_dq20, sdram_dq21, sdram_dq22,
        sdram_dq23, sdram_dq24, sdram_dq25, sdram_dq26, sdram_dq27, sdram_dq28, sdram_dq29, sdram_dq30, sdram_dq31, sd_clk,
        sd_cmd, sd_d3, led_68k, led_z80, led_eth, ipc_d1, ipc_irq_n, ipc_uart_tx;
    jes68k_ecp5_top dut (.*);

    integer errors = 0, clocks = 0;  real last = 0.0, gap;  reg fpga = 1'b0;  reg [8*3:1] level;
    task fail(input [8*70:1] what); begin errors = errors + 1; if (errors <= 10) $display("  FAIL at %0.1f us: %0s", $realtime / 1000.0, what); end endtask
    // St0/St1 on the line: the FPGA pin drives it. Pu0/Pu1: only the 330 ohm do
    always @(fpga_cpu_clk) begin
        gap = $realtime - last;  last = $realtime;
        #0.01 $sformat(level, "%v", fpga_cpu_clk);
        if (gap > 41.0) fail("the clock paused");
        if (fpga_cpu_clk === 1'bx || fpga_cpu_clk === 1'bz) fail("the clock line is undefined");
        if (level[8*3:8*2+1] == "S") begin
            if (!fpga) begin                                                      // take-over
                clocks = 0;
                if (fpga_cpu_rst_n !== 1'b0 || fpga_cpu_halt_n !== 1'b0) fail("the pin takes over while the CPU is not in reset");
            end else if (gap < 19.9 || gap > 20.1) fail("the FPGA's clock is not 25 MHz");
            fpga = 1'b1;  clocks = clocks + 1;
        end else fpga = 1'b0;
    end
    always @(posedge fpga_cpu_rst_n) if ($realtime > 0 && clocks / 2 < 32768) fail("reset too short after the take-over");

    initial begin
        #5000  if (fpga) fail("the pin drives before the PLL runs");
        dut.u_pll_soc.scale = 0.61;  dut.u_pll_soc.run = 1'b1;                    // the VCO runs, but not yet at the right speed
        #20000 if (fpga) fail("the pin drives before the PLL has locked");
        dut.u_pll_soc.scale = 1.0;  #1003 dut.u_pll_soc.lock = 1'b1;
        #20000 if (!fpga) fail("the pin does not take over");
        #1600000 if (fpga_cpu_rst_n !== 1'b1) fail("the CPU stays in reset");
        dut.u_pll_soc.lock = 1'b0;  #3 dut.u_pll_soc.lock = 1'b1;                 // lost for 3 ns only
        #1000  if (fpga || fpga_cpu_rst_n !== 1'b0) fail("the pin still drives, or no reset, 1 us after a short loss of lock");
        #400000 if (!fpga || fpga_cpu_rst_n !== 1'b0) fail("second take-over: no pin, or no full reset");
        if (errors == 0) $display("  [PASS] CPU clock pin in the whole FPGA design: off until lock, 25 MHz, a full reset at each take-over");
        else begin $display("  [FAIL] CPU clock pin in the whole FPGA design: %0d error(s)", errors); $fatal(1); end
        $finish;
    end
endmodule

// Stand-ins for Lattice's cells. PLL: 500 MHz VCO, stands still until run = 1; the test decides when it locks.
module EHXPLLL (input CLKI, CLKFB, RST, STDBY, PHASESEL0, PHASESEL1, PHASEDIR, PHASESTEP, PHASELOADREG, PLLWAKESYNC, ENCLKOP,
                output reg CLKOP, CLKOS, CLKOS2, CLKOS3, output CLKINTFB, LOCK);
    parameter PLLRST_ENA = "", INTFB_WAKE = "", STDBY_ENABLE = "", DPHASE_SOURCE = "", FEEDBK_PATH = "";
    parameter OUTDIVIDER_MUXA = "", OUTDIVIDER_MUXB = "", OUTDIVIDER_MUXC = "", OUTDIVIDER_MUXD = "";
    parameter CLKOP_ENABLE = "", CLKOS_ENABLE = "", CLKOS2_ENABLE = "", CLKOS3_ENABLE = "";
    parameter integer CLKI_DIV = 1, CLKFB_DIV = 1, CLKOP_DIV = 1, CLKOS_DIV = 1, CLKOS2_DIV = 1, CLKOS3_DIV = 1;
    parameter integer CLKOP_CPHASE = 0, CLKOS_CPHASE = 0, CLKOS2_CPHASE = 0, CLKOS3_CPHASE = 0;
    parameter integer CLKOP_FPHASE = 0, CLKOS_FPHASE = 0, CLKOS2_FPHASE = 0, CLKOS3_FPHASE = 0;
    reg run = 1'b0, lock = 1'b0;  real scale = 1.0;  integer n = 0;
    assign LOCK = lock;  assign CLKINTFB = 1'b0;
    initial {CLKOP, CLKOS, CLKOS2, CLKOS3} = 4'b0000;
    // CLKI = 50 MHz, so the VCO makes CLKOP_DIV * CLKFB_DIV / CLKI_DIV steps in 20 ns
    always begin
        wait (run);
        CLKOP  = (n % CLKOP_DIV)  * 2 < CLKOP_DIV;   CLKOS  = (n % CLKOS_DIV)  * 2 < CLKOS_DIV;
        CLKOS2 = (n % CLKOS2_DIV) * 2 < CLKOS2_DIV;  CLKOS3 = (n % CLKOS3_DIV) * 2 < CLKOS3_DIV;
        #(20.0 * CLKI_DIV / CLKFB_DIV / CLKOP_DIV * scale) n = n + 1;
    end
endmodule
module ODDRX1F (input D0, D1, SCLK, RST, output Q);
    reg a = 1'b0, b = 1'b0;
    always @(posedge SCLK or posedge RST) if (RST) {a, b} <= 2'b00; else {a, b} <= {D0, D1};
    assign Q = SCLK ? a : b;
endmodule
