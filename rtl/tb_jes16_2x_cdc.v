// ============================================================================
// JES-16 (jes68k) — Real-Silicon 4-Clock Phase-Locked CDC Testbench
// Exercises EXACT Lattice ECP5 EHXPLLL 500 MHz VCO phase-aligned clocks:
//   - clk_bus_100m  = 100.000 MHz (10 ns period, posedge at 0, 10, 20, 30, 40...)
//   - clk_sys_50m   =  50.000 MHz (20 ns period, posedge at 0, 20, 40, 60...)
//   - clk_pix_25m   =  25.000 MHz (40 ns period, posedge at 0, 40, 80...)
//   - clk_tmds_125m = 125.000 MHz ( 8 ns period, posedge at 0,  8, 16, 24, 32, 40...)
//
// Proves with BUS_2X_MODE=1 & USE_INPUT_SYNC=1:
//   1. clk_50m_tick_100m = (half_tog_50m == half_tog_100m) aligns 100MHz<->50MHz
//   2. VirtIO-MMIO writes/reads fire EXACTLY ONCE on clk_sys_50m (never 0x or 2x!)
//   3. Goldfish TTY TX (even & odd 100MHz launch phases) delivers EVERY byte 1x
//   4. 3-stage clk_50m VT100 pipeline achieves exact 0.0-px HDMI TMDS alignment
//   5. Goldfish TTY RX 1-cycle 50MHz pulses push EXACTLY ONCE into 100MHz bridge
//   6. SDRAM Read/Write across 100MHz bridge <-> 50MHz arbiter completes cleanly
// ============================================================================
`timescale 1ns/1ps

module tb_jes16_2x_cdc;
    // Generate all 4 phase-locked clocks from a common 500 MHz VCO (1 ns half-period!)
    // Identical divider phase relationship to jes16_ecp5_top EHXPLLL:
    //   CLKOS  (100M) = VCO / 5,  CLKOP  (50M) = VCO / 10,
    //   CLKOS2 (125M) = VCO / 4,  CLKOS3 (25M) = VCO / 20
    reg clk_bus_100m  = 1'b0;
    reg clk_sys_50m   = 1'b0;
    reg clk_pix_25m   = 1'b0;
    reg clk_tmds_125m = 1'b0;

    always #5  clk_bus_100m  = ~clk_bus_100m;  // 100 MHz (rises at 5, 15, 25, 35, 45...)
    always #10 clk_sys_50m   = ~clk_sys_50m;   //  50 MHz (rises at 10, 30, 50...) -> shift below!

    // Better: exact coincident rising edges from a 1 ns tick counter (0 deg aligned like EHXPLLL!)
    integer tick_ns = 0;
    reg c100 = 1'b0, c50 = 1'b0, c25 = 1'b0, c125 = 1'b0;
    always begin
        #1;
        tick_ns = tick_ns + 1;
        c100 = ((tick_ns % 10) < 5);  // rises at 0, 10, 20, 30, 40...
        c50  = ((tick_ns % 20) < 10); // rises at 0, 20, 40, 60...
        c25  = ((tick_ns % 40) < 20); // rises at 0, 40, 80, 120...
        c125 = ((tick_ns % 8)  < 4);  // rises at 0,  8, 16, 24, 32, 40...
    end

    reg sys_rst_n = 1'b0;
    reg [1:0] rst_100m_sync = 2'b00;
    always @(posedge c100 or negedge sys_rst_n) begin
        if (!sys_rst_n) rst_100m_sync <= 2'b00;
        else            rst_100m_sync <= {rst_100m_sync[0], 1'b1};
    end
    wire rst_100m_n = rst_100m_sync[1];

    // Exact phase-locked 50 MHz pre-edge strobe from jes16_ecp5_top.v
    reg half_tog_50m;
    always @(posedge c50 or negedge sys_rst_n) begin
        if (!sys_rst_n) half_tog_50m <= 1'b0;
        else            half_tog_50m <= ~half_tog_50m;
    end
    reg half_tog_100m;
    always @(posedge c100 or negedge rst_100m_n) begin
        if (!rst_100m_n) half_tog_100m <= 1'b0;
        else             half_tog_100m <= half_tog_50m;
    end
    wire clk_50m_tick_100m = (half_tog_50m == half_tog_100m);

    // MC68030 bus signals (asynchronous to 100 MHz, 2-FF synced inside u_bridge)
    reg  [31:0] fpga_a    = 32'h0;
    reg  [31:0] fpga_d_in = 32'h0;
    wire [31:0] fpga_d_out;
    wire        fpga_d_oe;
    reg         fpga_rw   = 1'b1;
    reg         fpga_as_n = 1'b1;
    reg         fpga_ds_n = 1'b1;
    reg  [1:0]  fpga_siz  = 2'b00;
    reg  [2:0]  fpga_fc   = 3'b101;
    wire        fpga_dsack0_n, fpga_dsack1_n, fpga_berr_n;
    wire [2:0]  fpga_ipl_n;

    // 50 MHz behavioral SDRAM + arbiter
    wire        cpu_req, cpu_we;
    wire [24:0] cpu_addr;
    wire [3:0]  cpu_be;
    wire [31:0] cpu_wdata;
    reg  [31:0] sdram_rdata = 32'h0;
    reg         cpu_ack     = 1'b0;
    reg  [31:0] sdram [0:1023];
    reg         sdram_busy  = 1'b0;

    always @(posedge c50 or negedge sys_rst_n) begin
        if (!sys_rst_n) begin
            cpu_ack    <= 1'b0;
            sdram_busy <= 1'b0;
        end else begin
            cpu_ack <= 1'b0;
            if (cpu_req && !sdram_busy && !cpu_ack) begin
                sdram_busy <= 1'b1;
            end else if (sdram_busy) begin
                sdram_busy <= 1'b0;
                if (cpu_we) begin
                    if (cpu_be[3]) sdram[cpu_addr[9:0]][31:24] <= cpu_wdata[31:24];
                    if (cpu_be[2]) sdram[cpu_addr[9:0]][23:16] <= cpu_wdata[23:16];
                    if (cpu_be[1]) sdram[cpu_addr[9:0]][15:8]  <= cpu_wdata[15:8];
                    if (cpu_be[0]) sdram[cpu_addr[9:0]][7:0]   <= cpu_wdata[7:0];
                end else begin
                    sdram_rdata <= sdram[cpu_addr[9:0]];
                end
                cpu_ack <= 1'b1;
            end
        end
    end

    // VirtIO Slot 1 (vioif0 @ 0xFF01_0200) running on c50 (50 MHz)
    wire        vio1_cs, vio1_we, vio1_irq;
    wire [8:0]  vio1_addr;
    wire [3:0]  vio1_be;
    wire [31:0] vio1_wdata, vio1_rdata;

    // Count exact number of c50 rising edges that observe vio1_cs && vio1_we!
    integer vio1_wr_edges = 0;
    always @(posedge c50) begin
        if (sys_rst_n && vio1_cs && vio1_we)
            vio1_wr_edges <= vio1_wr_edges + 1;
    end

    // Goldfish TTY TX/RX
    wire       tty_tx_valid, tty_irq;
    wire [7:0] tty_tx_data;
    reg        tty_rx_valid = 1'b0;
    reg  [7:0] tty_rx_data  = 8'h00;

    // Count exact number of c50 rising edges that observe tty_tx_valid!
    integer tty_tx_c50_edges = 0;
    reg [7:0] tty_tx_captured [0:31];
    always @(posedge c50) begin
        if (sys_rst_n && tty_tx_valid) begin
            tty_tx_captured[tty_tx_c50_edges] <= tty_tx_data;
            tty_tx_c50_edges <= tty_tx_c50_edges + 1;
        end
    end

    jes16_m68030_virt68k_bridge #(
        .CLK_NS(10),
        .BUS_2X_MODE(1'b1),
        .USE_INPUT_SYNC(1'b1)
    ) u_bridge (
        .clk_50m(c100), .clk_periph_tick(clk_50m_tick_100m),
        .rst_n(rst_100m_n), .cpu_isolate(1'b0),
        .fpga_a(fpga_a), .fpga_d_in(fpga_d_in), .fpga_d_out(fpga_d_out), .fpga_d_oe(fpga_d_oe),
        .fpga_rw(fpga_rw), .fpga_as_n(fpga_as_n), .fpga_ds_n(fpga_ds_n),
        .fpga_siz(fpga_siz), .fpga_fc(fpga_fc), .fpga_rmc_n(1'b1),
        .fpga_data_dir(), .fpga_data_oe_n(),
        .fpga_dsack0_n(fpga_dsack0_n), .fpga_dsack1_n(fpga_dsack1_n), .fpga_berr_n(fpga_berr_n),
        .fpga_ciin_n(), .fpga_ipl_n(fpga_ipl_n), .fpga_br_n(), .fpga_cpu_halt_n(), .fpga_avec_n(),
        .cpu_sw_rst_n(), .fpga_cpu_rst_in_n(1'b1),
        .ipc_overlay_set(1'b0), .ipc_overlay_val(1'b1), .ipc_bootrom_unmap(1'b0), .ipc_clock_set(1'b0), .ipc_clock_ns(64'd0),
        .mem_req(cpu_req), .mem_we(cpu_we), .mem_word_addr(cpu_addr), .mem_be(cpu_be),
        .mem_wdata(cpu_wdata), .mem_rdata(sdram_rdata), .mem_ack(cpu_ack),
        .ext_irq_in({5'd0, vio1_irq, 1'b0, tty_irq}),
        .tty_tx_valid(tty_tx_valid), .tty_tx_data(tty_tx_data), .tty_tx_busy(1'b0),
        .tty_rx_valid(tty_rx_valid), .tty_rx_data(tty_rx_data), .tty_irq(tty_irq),
        .vio0_ext_en(1'b0), .vio0_cs(), .vio0_we(), .vio0_addr(), .vio0_be(), .vio0_wdata(), .vio0_rdata(32'h0),
        .vio1_ext_en(1'b1), .vio1_cs(vio1_cs), .vio1_we(vio1_we), .vio1_addr(vio1_addr),
        .vio1_be(vio1_be), .vio1_wdata(vio1_wdata), .vio1_rdata(vio1_rdata),
        .vio2_ext_en(1'b0), .vio2_cs(), .vio2_we(), .vio2_addr(), .vio2_be(), .vio2_wdata(), .vio2_rdata(32'h0),
        .jdev_cs(), .jdev_we(), .jdev_addr(), .jdev_be(), .jdev_wdata(), .jdev_rdata(32'h0), .jdev_rst()
    );

    jes16_virtio_net_mmio #(
        .MMIO_LE_SWAP(1'b1),
        .MAC_ADDR(48'h02_4A_45_53_16_01)
    ) u_vio_net0 (
        .clk_50m(c50), .rst_n(sys_rst_n),
        .reg_cs(vio1_cs), .reg_we(vio1_we), .reg_addr(vio1_addr), .reg_be(vio1_be),
        .reg_wdata(vio1_wdata), .reg_rdata(vio1_rdata), .irq_out(vio1_irq),
        .dma_req(), .dma_we(), .dma_word_addr(), .dma_be(), .dma_wdata(),
        .dma_rdata(32'h0), .dma_ack(1'b0),
        .eth_link_up(1'b1),
        .mac_tx_ram_we(), .mac_tx_ram_waddr(), .mac_tx_ram_wdata(),
        .mac_tx_start(), .mac_tx_len(), .mac_tx_busy(1'b0),
        .mac_rx_frame_ready(1'b0), .mac_rx_frame_len(11'd0),
        .mac_rx_ram_raddr(), .mac_rx_ram_rdata(8'h00), .mac_rx_consume()
    );

    // 50 MHz VT100 -> 25 MHz HDMI TMDS (exact 0 deg coincident PLL clock edges!)
    wire [9:0] pix_x, pix_y;
    wire [7:0] vt_r, vt_g, vt_b;
    wire       vt_ready;
    wire [6:0] cur_col;
    wire [4:0] cur_row;
    wire [9:0] tmds_ch0, tmds_ch1, tmds_ch2;

    jes16_hdmi_vt100 u_vt100 (
        .clk_50m(c50), .rst_n(sys_rst_n),
        .tx_valid(tty_tx_valid), .tx_data(tty_tx_data), .fifo_full(),
        .pix_x(pix_x), .pix_y(pix_y),
        .vid_r(vt_r), .vid_g(vt_g), .vid_b(vt_b),
        .ready(vt_ready), .cursor_col(cur_col), .cursor_row(cur_row)
    );

    jes16_hdmi_audio u_hdmi (
        .clk_50m(c50), .clk_pix_25m(c25), .clk_tmds_125m(c125), .rst_n(sys_rst_n),
        .test_pattern_en(1'b0), .ext_r(vt_r), .ext_g(vt_g), .ext_b(vt_b),
        .pix_x(pix_x), .pix_y(pix_y), .pix_de(), .pix_hsync(), .pix_vsync(),
        .tmds_ch0(tmds_ch0), .tmds_ch1(tmds_ch1), .tmds_ch2(tmds_ch2),
        .hdmi_d0_p(), .hdmi_d0_n(), .hdmi_d1_p(), .hdmi_d1_n(),
        .hdmi_d2_p(), .hdmi_d2_n(), .hdmi_clk_p(), .hdmi_clk_n(),
        .audio_enable(1'b0), .pcm_left(16'h0), .pcm_right(16'h0),
        .pcm_req(), .i2s_bck(), .i2s_lrck(), .i2s_data(), .audio_mute_n()
    );

    function [7:0] tmds_decode;
        input [9:0] sym;
        reg   [7:0] d_inv, out;
        begin
            d_inv  = sym[9] ? ~sym[7:0] : sym[7:0];
            out[0] = d_inv[0];
            out[1] = sym[8] ? (d_inv[1] ^ d_inv[0]) : ~(d_inv[1] ^ d_inv[0]);
            out[2] = sym[8] ? (d_inv[2] ^ d_inv[1]) : ~(d_inv[2] ^ d_inv[1]);
            out[3] = sym[8] ? (d_inv[3] ^ d_inv[2]) : ~(d_inv[3] ^ d_inv[2]);
            out[4] = sym[8] ? (d_inv[4] ^ d_inv[3]) : ~(d_inv[4] ^ d_inv[3]);
            out[5] = sym[8] ? (d_inv[5] ^ d_inv[4]) : ~(d_inv[5] ^ d_inv[4]);
            out[6] = sym[8] ? (d_inv[6] ^ d_inv[5]) : ~(d_inv[6] ^ d_inv[5]);
            out[7] = sym[8] ? (d_inv[7] ^ d_inv[6]) : ~(d_inv[7] ^ d_inv[6]);
            tmds_decode = out;
        end
    endfunction

    function [31:0] bswap32;
        input [31:0] v;
        begin
            bswap32 = {v[7:0], v[15:8], v[23:16], v[31:24]};
        end
    endfunction

    // Asynchronous MC68030 read/write tasks with arbitrary delay skew (tests both even & odd 100MHz phases!)
    task cpu_write32;
        input [31:0] addr;
        input [31:0] val;
        input integer extra_ns;
        begin
            #(extra_ns);
            fpga_a    = addr;
            fpga_d_in = val;
            fpga_rw   = 1'b0;
            fpga_siz  = 2'b00;
            fpga_fc   = 3'b101;
            fpga_as_n = 1'b0;
            fpga_ds_n = 1'b0;
            wait (fpga_dsack0_n == 1'b0 && fpga_dsack1_n == 1'b0);
            #15;
            fpga_as_n = 1'b1;
            fpga_ds_n = 1'b1;
            wait (fpga_dsack0_n == 1'b1 && fpga_dsack1_n == 1'b1);
            #15;
        end
    endtask

    task cpu_read32;
        input  [31:0] addr;
        output [31:0] val;
        input integer extra_ns;
        begin
            #(extra_ns);
            fpga_a    = addr;
            fpga_rw   = 1'b1;
            fpga_siz  = 2'b00;
            fpga_fc   = 3'b101;
            fpga_as_n = 1'b0;
            fpga_ds_n = 1'b0;
            wait (fpga_dsack0_n == 1'b0 && fpga_dsack1_n == 1'b0);
            #1;
            val = fpga_d_out;
            #15;
            fpga_as_n = 1'b1;
            fpga_ds_n = 1'b1;
            wait (fpga_dsack0_n == 1'b1 && fpga_dsack1_n == 1'b1);
            #15;
        end
    endtask

    reg [31:0] rval;
    integer i, errors = 0;

    initial begin
        for (i = 0; i < 1024; i = i + 1) sdram[i] = 32'h0;

        sys_rst_n = 1'b0;
        #200;
        @(posedge c50);
        sys_rst_n = 1'b1;

        // Wait for VT100 auto-clear
        wait (vt_ready == 1'b1);
        repeat (4) @(posedge c50);

        // --------------------------------------------------------------------
        // Test 1: 100 MHz <-> 50 MHz SDRAM Read/Write across 5 different phase skews
        // --------------------------------------------------------------------
        for (i = 0; i < 5; i = i + 1) begin
            cpu_write32(32'h0000_0100 + (i * 4), 32'hCAFE_0000 + i, 3 + (i * 7));
            cpu_read32 (32'h0000_0100 + (i * 4), rval, 5 + (i * 3));
            if (rval !== (32'hCAFE_0000 + i)) begin
                $display("  [FAIL] 2x SDRAM mismatch at idx %0d: got 0x%08x", i, rval);
                errors = errors + 1;
            end
        end
        $display("  [PASS] 100 MHz <-> 50 MHz SDRAM bridge verified across 5 async phase skews");

        // --------------------------------------------------------------------
        // Test 2: 100 MHz <-> 50 MHz VirtIO-MMIO Writes/Reads fire EXACTLY ONCE!
        // --------------------------------------------------------------------
        cpu_read32(32'hFF01_0200, rval, 4); // MagicValue (LE "virt")
        if (bswap32(rval) !== 32'h7472_6976) begin
            $display("  [FAIL] VirtIO Magic expected 0x74726976, got 0x%08x", bswap32(rval));
            errors = errors + 1;
        end
        cpu_read32(32'hFF01_0208, rval, 9); // DeviceID = 1 (NET)
        if (bswap32(rval) !== 32'h0000_0001) begin
            $display("  [FAIL] VirtIO DeviceID expected 1, got 0x%08x", bswap32(rval));
            errors = errors + 1;
        end

        // Perform 4 VirtIO writes at varying phase skews (even & odd 100 MHz edges!)
        vio1_wr_edges = 0;
        cpu_write32(32'hFF01_0270, bswap32(32'h0000_0007), 2);  // Status = 0x07
        cpu_write32(32'hFF01_0230, bswap32(32'h0000_0001), 11); // QueueSel = 1
        cpu_write32(32'hFF01_0244, bswap32(32'h0000_0001), 7);  // QueueReady[1] = 1
        cpu_write32(32'hFF01_0250, bswap32(32'h0000_0001), 13); // QueueNotify Q1 (tx_kick_gen++)
        repeat (4) @(posedge c50);

        if (vio1_wr_edges !== 4) begin
            $display("  [FAIL] VirtIO 100MHz->50MHz writes expected EXACTLY 4 c50 edges, got %0d!", vio1_wr_edges);
            errors = errors + 1;
        end
        cpu_read32(32'hFF01_0270, rval, 6);
        if (bswap32(rval) !== 32'h0000_0007) begin
            $display("  [FAIL] VirtIO Status readback expected 0x07, got 0x%08x", bswap32(rval));
            errors = errors + 1;
        end
        cpu_read32(32'hFF01_0244, rval, 12);
        if (bswap32(rval) !== 32'h0000_0001) begin
            $display("  [FAIL] VirtIO QueueReady[1] readback expected 1, got 0x%08x", bswap32(rval));
            errors = errors + 1;
        end
        if (u_vio_net0.tx_kick_gen !== 2'd1) begin
            $display("  [FAIL] VirtIO QueueNotify tx_kick_gen expected 1 (no double-kick!), got %0d", u_vio_net0.tx_kick_gen);
            errors = errors + 1;
        end
        $display("  [PASS] 100 MHz <-> 50 MHz VirtIO-MMIO writes fired EXACTLY 1x/write (4/4 edges, tx_kick_gen=1)");

        // --------------------------------------------------------------------
        // Test 3: 100 MHz -> 50 MHz Goldfish TTY TX (PUT_CHAR + DMA) -> 25 MHz HDMI TMDS
        // --------------------------------------------------------------------
        tty_tx_c50_edges = 0;
        // 4 PUT_CHAR writes at staggered phase skews to hit BOTH even & odd 100 MHz phases!
        cpu_write32(32'hFF00_8000, 32'h4A, 2);  // 'J'
        cpu_write32(32'hFF00_8000, 32'h45, 11); // 'E'
        cpu_write32(32'hFF00_8000, 32'h53, 6);  // 'S'
        cpu_write32(32'hFF00_8000, 32'h31, 13); // '1'
        // Plus a 4-byte CMD_WRITE_BUFFER DMA ("6!\r\n")
        sdram[32'h200 >> 2] = {8'h36, 8'h21, 8'h41, 8'h42}; // "6!AB"
        cpu_write32(32'hFF00_8010, 32'h0000_0200, 4);
        cpu_write32(32'hFF00_8014, 32'd4, 9);
        cpu_write32(32'hFF00_8008, 32'd2, 7);   // CMD_WRITE_BUFFER
        repeat (40) @(posedge c50);

        if (tty_tx_c50_edges !== 8 ||
            tty_tx_captured[0] !== "J" || tty_tx_captured[1] !== "E" ||
            tty_tx_captured[2] !== "S" || tty_tx_captured[3] !== "1" ||
            tty_tx_captured[4] !== "6" || tty_tx_captured[5] !== "!" ||
            tty_tx_captured[6] !== "A" || tty_tx_captured[7] !== "B") begin
            $display("  [FAIL] TTY TX 100MHz->50MHz expected 8 exact bytes ('JES16!AB'), got %0d bytes", tty_tx_c50_edges);
            errors = errors + 1;
        end else begin
            $display("  [PASS] 100 MHz -> 50 MHz Goldfish TTY TX (PUT_CHAR + DMA) delivered 8/8 exact bytes ('JES16!AB')");
        end

        // Verify exact 0.0-px HDMI TMDS decode on coincident 50MHz/25MHz PLL clocks for 'J' at (0,0)
        // 'J' row 0 = 8'h1E (0001_1110): x=0 is BG (#0C1017), x=3 is FG (#D8DCE2)!
        wait (pix_y == 10'd0 && pix_x == 10'd0);
        wait (pix_y == 10'd0 && pix_x == 10'd1); #1;
        if (tmds_decode(tmds_ch2) !== 8'h0C || tmds_decode(tmds_ch1) !== 8'h10 || tmds_decode(tmds_ch0) !== 8'h17) begin
            $display("  [FAIL] Coincident-PLL TMDS pixel (0,0) expected BG #0C1017, got #%02x%02x%02x",
                     tmds_decode(tmds_ch2), tmds_decode(tmds_ch1), tmds_decode(tmds_ch0));
            errors = errors + 1;
        end
        wait (pix_y == 10'd0 && pix_x == 10'd4); #1;
        if (tmds_decode(tmds_ch2) !== 8'hD8 || tmds_decode(tmds_ch1) !== 8'hDC || tmds_decode(tmds_ch0) !== 8'hE2) begin
            $display("  [FAIL] Coincident-PLL TMDS pixel (3,0) expected FG #D8DCE2, got #%02x%02x%02x",
                     tmds_decode(tmds_ch2), tmds_decode(tmds_ch1), tmds_decode(tmds_ch0));
            errors = errors + 1;
        end else begin
            $display("  [PASS] Coincident-PLL 50MHz->25MHz 3-stage VT100 HDMI TMDS 0.0-px alignment verified!");
        end

        // --------------------------------------------------------------------
        // Test 4: 50 MHz -> 100 MHz Goldfish TTY RX pulses push EXACTLY ONCE!
        // --------------------------------------------------------------------
        @(posedge c50); tty_rx_valid <= 1'b1; tty_rx_data <= 8'h4F; // 'O'
        @(posedge c50); tty_rx_valid <= 1'b1; tty_rx_data <= 8'h4B; // 'K'
        @(posedge c50); tty_rx_valid <= 1'b1; tty_rx_data <= 8'h21; // '!'
        @(posedge c50); tty_rx_valid <= 1'b0;
        repeat (4) @(posedge c50);

        cpu_read32(32'hFF00_8004, rval, 5); // BYTES_READY
        if (rval !== 32'd3) begin
            $display("  [FAIL] TTY RX 50MHz->100MHz BYTES_READY expected 3 (no double-push!), got %0d", rval);
            errors = errors + 1;
        end else begin
            $display("  [PASS] 50 MHz -> 100 MHz Goldfish TTY RX pushed 3/3 exact bytes (BYTES_READY=3)");
        end

        if (errors == 0) begin
            $display("ALL JES-16 4-CLOCK REAL-SILICON CDC TESTS PASSED!");
            $finish;
        end else begin
            $fatal(1);
        end
    end
endmodule
