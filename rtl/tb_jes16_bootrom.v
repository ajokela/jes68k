// ============================================================================
// JES-16 (jes68k) — Unit Testbench for ECP5 Stage-1 MC68030 Boot ROM,
// Power-On Reset Vector Overlay & System Control Register (0xFF00_9000)
//
// Verifies:
//   1. On power-on reset, reads to 0x0000_0000/0x0000_0004 return MC68030
//      Boot ROM vectors (SSP=0x07FFFFF0, PC=0xFF004040)
//   2. Permanent Boot ROM reads at 0xFF00_4040..0xFF00_4170 return exact
//      stage-1 MC68030 opcodes & ANSI boot banner strings
//   3. Writes to 0x0000_0000..0x0000_0007 pass straight through to SDRAM even
//      while rom_overlay==1 (so bootloader can stage NetBSD vectors first!)
//   4. Writing CTRL_CLEAR_OVERLAY (1) to 0xFF00_9000 exposes SDRAM at 0x0000_0000
//   5. Writing CTRL_RESET (2) re-arms Boot ROM overlay; CTRL_HALT (3) asserts /HALT
// ============================================================================
`timescale 1ns/1ps

module tb_jes16_bootrom;
    reg clk_50m = 1'b0;
    reg rst_n   = 1'b0;
    always #10 clk_50m = ~clk_50m;

    reg  [31:0] fpga_a    = 32'h0;
    reg  [31:0] fpga_d_in = 32'h0;
    wire [31:0] fpga_d_out;
    wire        fpga_d_oe;
    reg         fpga_rw   = 1'b1;
    reg         fpga_as_n = 1'b1;
    reg         fpga_ds_n = 1'b1;
    wire        fpga_dsack0_n, fpga_dsack1_n, fpga_berr_n, fpga_cpu_halt_n, cpu_sw_rst_n;

    wire        mem_req, mem_we;
    wire [24:0] mem_word_addr;
    wire [3:0]  mem_be;
    wire [31:0] mem_wdata;
    reg  [31:0] mem_rdata = 32'h0;
    reg         mem_ack   = 1'b0;
    reg  [31:0] sdram [0:255];

    always @(posedge clk_50m) begin
        mem_ack <= 1'b0;
        if (mem_req && !mem_ack) begin
            if (mem_we) begin
                if (mem_be[3]) sdram[mem_word_addr[7:0]][31:24] <= mem_wdata[31:24];
                if (mem_be[2]) sdram[mem_word_addr[7:0]][23:16] <= mem_wdata[23:16];
                if (mem_be[1]) sdram[mem_word_addr[7:0]][15:8]  <= mem_wdata[15:8];
                if (mem_be[0]) sdram[mem_word_addr[7:0]][7:0]   <= mem_wdata[7:0];
            end else begin
                mem_rdata <= sdram[mem_word_addr[7:0]];
            end
            mem_ack <= 1'b1;
        end
    end

    jes16_m68030_virt68k_bridge dut (
        .clk_50m(clk_50m), .clk_periph_tick(1'b1), .rst_n(rst_n), .cpu_isolate(1'b0),
        .fpga_a(fpga_a), .fpga_d_in(fpga_d_in), .fpga_d_out(fpga_d_out), .fpga_d_oe(fpga_d_oe),
        .fpga_rw(fpga_rw), .fpga_as_n(fpga_as_n), .fpga_ds_n(fpga_ds_n),
        .fpga_siz(2'b00), .fpga_fc(3'b101), .fpga_rmc_n(1'b1),
        .fpga_data_dir(), .fpga_data_oe_n(),
        .fpga_dsack0_n(fpga_dsack0_n), .fpga_dsack1_n(fpga_dsack1_n), .fpga_berr_n(fpga_berr_n),
        .fpga_ciin_n(), .fpga_ipl_n(), .fpga_br_n(), .fpga_cpu_halt_n(fpga_cpu_halt_n), .fpga_avec_n(),
        .cpu_sw_rst_n(cpu_sw_rst_n), .fpga_cpu_rst_in_n(1'b1),
        .ipc_overlay_set(1'b0), .ipc_overlay_val(1'b1), .ipc_bootrom_unmap(1'b0), .ipc_clock_set(1'b0), .ipc_clock_ns(64'd0),
        .mem_req(mem_req), .mem_we(mem_we), .mem_word_addr(mem_word_addr),
        .mem_be(mem_be), .mem_wdata(mem_wdata), .mem_rdata(mem_rdata), .mem_ack(mem_ack),
        .ext_irq_in(8'h0),
        .tty_tx_valid(), .tty_tx_data(), .tty_tx_busy(1'b0), .tty_rx_valid(1'b0), .tty_rx_data(8'h0), .tty_irq(),
        .vio0_ext_en(1'b0), .vio0_cs(), .vio0_we(), .vio0_addr(), .vio0_be(), .vio0_wdata(), .vio0_rdata(32'h0),
        .vio1_ext_en(1'b0), .vio1_cs(), .vio1_we(), .vio1_addr(), .vio1_be(), .vio1_wdata(), .vio1_rdata(32'h0),
        .vio2_ext_en(1'b0), .vio2_cs(), .vio2_we(), .vio2_addr(), .vio2_be(), .vio2_wdata(), .vio2_rdata(32'h0),
        .jdev_cs(), .jdev_we(), .jdev_addr(), .jdev_be(), .jdev_wdata(), .jdev_rdata(32'h0), .jdev_rst()
    );

    task cpu_read32;
        input  [31:0] addr;
        output [31:0] val;
        begin
            @(posedge clk_50m);
            fpga_a <= addr; fpga_rw <= 1'b1; fpga_as_n <= 1'b0; fpga_ds_n <= 1'b0;
            wait (fpga_dsack0_n == 1'b0 && fpga_dsack1_n == 1'b0);
            #1; val = fpga_d_out;
            @(posedge clk_50m);
            fpga_as_n <= 1'b1; fpga_ds_n <= 1'b1;
            @(posedge clk_50m);
        end
    endtask

    task cpu_write32;
        input [31:0] addr;
        input [31:0] val;
        begin
            @(posedge clk_50m);
            fpga_a <= addr; fpga_d_in <= val; fpga_rw <= 1'b0; fpga_as_n <= 1'b0; fpga_ds_n <= 1'b0;
            wait (fpga_dsack0_n == 1'b0 && fpga_dsack1_n == 1'b0);
            @(posedge clk_50m);
            fpga_as_n <= 1'b1; fpga_ds_n <= 1'b1;
            @(posedge clk_50m);
        end
    endtask

    reg [31:0] v0, v1, v2;
    integer i, errors = 0;

    initial begin
        for (i = 0; i < 256; i = i + 1) sdram[i] = 32'hDEAD_DEAD;
        rst_n = 1'b0;
        repeat (5) @(posedge clk_50m);
        rst_n = 1'b1;
        repeat (3) @(posedge clk_50m);

        // 1. Reset vector overlay check
        cpu_read32(32'h0000_0000, v0);
        cpu_read32(32'h0000_0004, v1);
        if (v0 !== 32'h07FF_FFF0 || v1 !== 32'hFF00_4040) begin
            $display("  [FAIL] Reset vector overlay mismatch: SSP=%h PC=%h", v0, v1);
            errors = errors + 1;
        end else
            $display("  [PASS] Power-on MC68030 reset vectors overlaid at 0x00000000 (SSP=0x07FFFFF0, PC=0xFF004040)");

        // 2. Permanent Boot ROM code & string check at 0xFF00_4040
        cpu_read32(32'hFF00_4040, v0);
        cpu_read32(32'hFF00_4100, v1);
        if (v0 !== 32'h227C_FF00 || v1 !== 32'h1B5B_313B) begin
            $display("  [FAIL] Boot ROM high alias mismatch: %h %h", v0, v1);
            errors = errors + 1;
        end else
            $display("  [PASS] Permanent 4KB Boot ROM @ 0xFF004000 opcodes & ANSI banner verified");

        // 2b. The memory test covers the top of 128 MB and the banner says so
        cpu_read32(32'hFF00_4068, v0);
        cpu_read32(32'hFF00_4128, v1);
        cpu_read32(32'hFF00_412C, v2);
        if (v0 !== 32'h247C_07FF || {v1[15:0], v2} !== "128MB ") begin
            $display("  [FAIL] Boot ROM still tests or announces another memory size: %h %h %h", v0, v1, v2);
            errors = errors + 1;
        end else
            $display("  [PASS] Boot ROM tests 0x07FF0000 and announces 128MB");

        // 3. Write NetBSD vectors to 0x0000_0000 while overlay active, then clear overlay!
        cpu_write32(32'h0000_0000, 32'h0100_0000);
        cpu_write32(32'h0000_0004, 32'h0000_2000);
        cpu_read32(32'h0000_0000, v0); // Still reads Boot ROM until overlay cleared!
        if (v0 !== 32'h07FF_FFF0) begin $display("  [FAIL] Overlay cleared prematurely"); errors = errors + 1; end

        cpu_read32(32'hFF00_9000, v2); // Status: bit 2 = rom_overlay = 1
        if (v2[31:8] !== 24'h4A16_01 || v2[2] !== 1'b1) begin
            $display("  [FAIL] CTRL_STATUS mismatch: %h", v2); errors = errors + 1;
        end

        cpu_write32(32'hFF00_9000, 32'd1); // CTRL_CLEAR_OVERLAY
        cpu_read32(32'h0000_0000, v0);
        cpu_read32(32'h0000_0004, v1);
        if (v0 !== 32'h0100_0000 || v1 !== 32'h0000_2000) begin
            $display("  [FAIL] SDRAM vectors not exposed after overlay clear: %h %h", v0, v1);
            errors = errors + 1;
        end else
            $display("  [PASS] Write-through SDRAM vector staging + CTRL_CLEAR_OVERLAY (0xFF009000) verified");

        // 4. CTRL_RESET re-arms overlay AND pulses cpu_sw_rst_n LOW for >= 2400 clocks (>= 600 CPU clks >= Spec 59 520 min); CTRL_HALT asserts /HALT
        cpu_write32(32'hFF00_9000, 32'd2); // CTRL_RESET
        if (cpu_sw_rst_n !== 1'b0) begin $display("  [FAIL] CTRL_RESET did not pulse cpu_sw_rst_n LOW"); errors = errors + 1; end
        repeat (2390) @(posedge clk_50m);
        #1;
        if (cpu_sw_rst_n !== 1'b0) begin $display("  [FAIL] CTRL_RESET sw_rst_cnt < 2400 clocks (Spec 59 violation!)"); errors = errors + 1; end
        repeat (20) @(posedge clk_50m);
        #1;
        if (cpu_sw_rst_n !== 1'b1) begin $display("  [FAIL] CTRL_RESET cpu_sw_rst_n did not release HIGH after 2400 clocks"); errors = errors + 1; end
        cpu_read32(32'h0000_0000, v0);
        if (v0 !== 32'h07FF_FFF0) begin $display("  [FAIL] CTRL_RESET did not re-arm overlay"); errors = errors + 1; end
        cpu_write32(32'hFF00_9000, 32'd3); // CTRL_HALT
        @(posedge clk_50m); #1;
        if (fpga_cpu_halt_n !== 1'b0) begin $display("  [FAIL] CTRL_HALT did not assert /HALT"); errors = errors + 1; end
        else
            $display("  [PASS] BI_VIRT_CTRL_BASE (0xFF009000) CTRL_RESET (2400-clk Spec 59 pulse) & CTRL_HALT verified");

        if (errors == 0) begin
            $display("ALL JES-16 BOOT ROM OVERLAY & SYSTEM CONTROL TESTS PASSED!");
            $finish;
        end else
            $fatal(1);
    end
endmodule
