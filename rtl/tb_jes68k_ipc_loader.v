// ============================================================================
// JES-68K — Unit Testbench for RP2350B <-> ECP5 SPI IPC SDRAM Loader
// Verifies every command used by the MicroSD On-Screen Boot Menu:
//   0x01 CMD_STATUS       (returns {4'hA, sd_ready, sdram_init_done, pll_locked, cpu_hold})
//   0x02 CMD_CPU_HOLD     (asserts/releases cpu_hold_req -> holds 68030 & tri-states SD!)
//   0x03 CMD_SET_ADDR     (sets 27-bit SDRAM byte address, 128 MB)
//   0x04 CMD_WRITE_STREAM (streams N*4B BE words directly into 64 MB SDRAM!)
//   0x05 CMD_READ_WORD    (reads back 32-bit BE word from SDRAM with auto-inc!)
//   0x06 CMD_SET_OVERLAY  (controls rom_overlay & bootrom_unmap for direct OS boot!)
//   0x07 CMD_TTY_WRITE    (injects ANSI/VT100 boot menu bytes directly onto HDMI!)
//   0x0A CMD_DISK_AREA    (which sectors of the card the system sees as its disk)
//   0x0B CMD_SET_CLOCK    (nanoseconds since 1970 for the system's clock)
// ============================================================================
`timescale 1ns/1ps

module tb_jes68k_ipc_loader;
    reg clk_50m = 1'b0;
    reg rst_n   = 1'b0;
    always #10 clk_50m = ~clk_50m; // 50 MHz

    reg  ipc_clk  = 1'b0;
    reg  ipc_cs_n = 1'b1;
    reg  ipc_mosi = 1'b0;
    wire ipc_miso, ipc_miso_oe;

    wire       cpu_hold_req;
    wire       ipc_overlay_set, ipc_overlay_val, ipc_bootrom_unmap;
    wire        ipc_clock_set;
    wire [63:0] ipc_clock_ns;
    integer     clock_n = 0;
    reg  [63:0] clock_got = 64'd0;
    always @(posedge clk_50m) if (ipc_clock_set) begin clock_n = clock_n + 1; clock_got = ipc_clock_ns; end
    wire       ipc_tty_valid;
    wire [7:0] ipc_tty_data;
    wire [11:0] ipc_pad1_state, ipc_pad2_state;
    wire [2:0]  ipc_mouse_btn;
    wire [7:0]  ipc_mouse_dx, ipc_mouse_dy;
    wire        ipc_mouse_valid;

    wire        dma_req, dma_we;
    wire [24:0] dma_word_addr;
    wire [3:0]  dma_be;
    wire [31:0] dma_wdata;
    reg  [31:0] dma_rdata = 32'h0;
    reg         dma_ack   = 1'b0;

    wire [31:0] disk_start, disk_secs;
    wire        evt_valid;
    wire [31:0] evt_data;
    reg  [31:0] evt_cap [0:7];
    integer     evt_n = 0;
    always @(posedge clk_50m) if (evt_valid) begin evt_cap[evt_n[2:0]] <= evt_data; evt_n <= evt_n + 1; end

    jes68k_ipc_sdram_loader dut (
        .clk_50m(clk_50m), .rst_n(rst_n),
        .ipc_clk(ipc_clk), .ipc_cs_n(ipc_cs_n), .ipc_mosi(ipc_mosi),
        .ipc_miso(ipc_miso), .ipc_miso_oe(ipc_miso_oe),
        .sd_ready(1'b1), .sdram_init_done(1'b1), .pll_locked(1'b1),
        .cpu_hold_req(cpu_hold_req),
        .ipc_overlay_set(ipc_overlay_set), .ipc_overlay_val(ipc_overlay_val),
        .ipc_clock_set(ipc_clock_set), .ipc_clock_ns(ipc_clock_ns),
        .ipc_bootrom_unmap(ipc_bootrom_unmap),
        .ipc_tty_valid(ipc_tty_valid), .ipc_tty_data(ipc_tty_data),
        .ipc_pad1_state(ipc_pad1_state), .ipc_pad2_state(ipc_pad2_state),
        .ipc_mouse_btn(ipc_mouse_btn), .ipc_mouse_dx(ipc_mouse_dx),
        .ipc_mouse_dy(ipc_mouse_dy), .evt_valid(evt_valid), .evt_data(evt_data),
        .disk_start(disk_start), .disk_secs(disk_secs),
        .ipc_mouse_valid(ipc_mouse_valid),
        .dma_req(dma_req), .dma_we(dma_we), .dma_word_addr(dma_word_addr),
        .dma_be(dma_be), .dma_wdata(dma_wdata), .dma_rdata(dma_rdata), .dma_ack(dma_ack)
    );

    // Behavioral 256-word SDRAM + TTY capture + overlay latch
    reg [31:0] sdram [0:255];
    reg [7:0]  tty_cap [0:15];
    integer    tty_n = 0;
    reg [24:0] last_dma = 25'd0;
    reg        ov_latched = 1'b1, unmap_latched = 1'b0;

    always @(posedge clk_50m) begin
        dma_ack <= 1'b0;
        if (dma_req && !dma_ack) begin
            last_dma <= dma_word_addr;
            if (dma_we) sdram[dma_word_addr[7:0]] <= dma_wdata;
            else        dma_rdata <= sdram[dma_word_addr[7:0]];
            dma_ack <= 1'b1;
        end
        if (ipc_tty_valid) begin
            tty_cap[tty_n] <= ipc_tty_data;
            tty_n <= tty_n + 1;
        end
        if (ipc_overlay_set) begin
            ov_latched    <= ipc_overlay_val;
            unmap_latched <= ipc_bootrom_unmap;
        end
    end

    // 4 MHz SPI Mode-0 byte transfer task (125 ns half-period)
    task automatic spi_xfer(input [7:0] tx_b, output [7:0] rx_b);
        integer b;
        begin
            rx_b = 8'h00;
            for (b = 7; b >= 0; b = b - 1) begin
                ipc_mosi = tx_b[b];
                #125;
                ipc_clk = 1'b1;
                #60;
                rx_b[b] = ipc_miso;
                #65;
                ipc_clk = 1'b0;
            end
        end
    endtask

    reg [7:0] r0, r1, r2, r3, r4;
    reg [127:0] stream;
    integer i, errors = 0;

    initial begin
        for (i = 0; i < 256; i = i + 1) sdram[i] = 32'h0;
        rst_n = 1'b0;
        repeat (5) @(posedge clk_50m);
        rst_n = 1'b1;
        repeat (5) @(posedge clk_50m);

        // 1. CMD_CPU_HOLD (assert hold=1) + CMD_STATUS check
        ipc_cs_n = 1'b0; #100;
        spi_xfer(8'h02, r0);
        spi_xfer(8'h01, r0);
        #100; ipc_cs_n = 1'b1; #200;
        if (!cpu_hold_req) begin $display("  [FAIL] cpu_hold_req did not assert"); errors = errors + 1; end

        ipc_cs_n = 1'b0; #100;
        spi_xfer(8'h01, r0); // CMD_STATUS (Byte 0 MISO also shifts out live status_byte!)
        spi_xfer(8'h00, r1);
        #100; ipc_cs_n = 1'b1; #200;
        if (r0 !== 8'hAF || r1 !== 8'hAF) begin
            $display("  [FAIL] CMD_STATUS expected Byte0=0xAF & Byte1=0xAF, got r0=0x%02x r1=0x%02x", r0, r1);
            errors = errors + 1;
        end else $display("  [PASS] IPC CMD_CPU_HOLD & CMD_STATUS (Byte0=0xAF, Byte1=0xAF) verified");

        // 2. CMD_SET_ADDR (0x0000_0080) + CMD_WRITE_STREAM (2 words = 8 bytes)
        ipc_cs_n = 1'b0; #100;
        spi_xfer(8'h03, r0);
        spi_xfer(8'h00, r0); spi_xfer(8'h00, r0); spi_xfer(8'h00, r0); spi_xfer(8'h80, r0);
        #100; ipc_cs_n = 1'b1; #200;

        ipc_cs_n = 1'b0; #100;
        spi_xfer(8'h04, r0); // CMD_WRITE_STREAM
        spi_xfer(8'hDE, r0); spi_xfer(8'hAD, r0); spi_xfer(8'hBE, r0); spi_xfer(8'hEF, r0);
        spi_xfer(8'hCA, r0); spi_xfer(8'hFE, r0); spi_xfer(8'h4A, r0); spi_xfer(8'h16, r0);
        #100; ipc_cs_n = 1'b1; #200;

        if (sdram[32'h20] !== 32'hDEADBEEF || sdram[32'h21] !== 32'hCAFE4A16) begin
            $display("  [FAIL] SDRAM stream write mismatch: %h %h", sdram[32'h20], sdram[32'h21]);
            errors = errors + 1;
        end else
            $display("  [PASS] IPC CMD_SET_ADDR + CMD_WRITE_STREAM SDRAM DMA verified");

        // 3. CMD_SET_ADDR (0x0000_0080) + CMD_READ_WORD readback verify
        ipc_cs_n = 1'b0; #100;
        spi_xfer(8'h03, r0);
        spi_xfer(8'h00, r0); spi_xfer(8'h00, r0); spi_xfer(8'h00, r0); spi_xfer(8'h80, r0);
        #100; ipc_cs_n = 1'b1; #200;

        ipc_cs_n = 1'b0; #100;
        spi_xfer(8'h05, r0); // CMD_READ_WORD
        spi_xfer(8'h00, r0); // Dummy wait while SDRAM read completes
        spi_xfer(8'h00, r1);
        spi_xfer(8'h00, r2);
        spi_xfer(8'h00, r3);
        spi_xfer(8'h00, r4);
        #100; ipc_cs_n = 1'b1; #200;

        if ({r1, r2, r3, r4} !== 32'hDEADBEEF) begin
            $display("  [FAIL] CMD_READ_WORD expected DEADBEEF, got %02x%02x%02x%02x", r1, r2, r3, r4);
            errors = errors + 1;
        end else
            $display("  [PASS] IPC CMD_READ_WORD SDRAM verify (0xDEADBEEF) verified");

        // 3a. Any number of words in one go: that is how the controller reads a calculator's memory fast enough
        ipc_cs_n = 1'b0; #100;
        spi_xfer(8'h03, r0);
        spi_xfer(8'h00, r0); spi_xfer(8'h00, r0); spi_xfer(8'h00, r0); spi_xfer(8'h7C, r0);
        #100; ipc_cs_n = 1'b1; #200;
        sdram[32'h1F] = 32'h0123_4567; sdram[32'h22] = 32'h89AB_CDEF;
        ipc_cs_n = 1'b0; #100;
        spi_xfer(8'h05, r0); spi_xfer(8'h00, r0);
        for (i = 0; i < 16; i = i + 1) begin spi_xfer(8'h00, r0); stream = {stream[119:0], r0}; end
        #100; ipc_cs_n = 1'b1; #200;
        if (stream !== 128'h01234567_DEADBEEF_CAFE4A16_89ABCDEF) begin
            $display("  [FAIL] CMD_READ_WORD over 4 words: %h", stream); errors = errors + 1;
        end else $display("  [PASS] IPC CMD_READ_WORD goes on with the next word");

        // 3b. The last word of 128 MB (0x07FF_FFFC) must not wrap into the lower half
        ipc_cs_n = 1'b0; #100;
        spi_xfer(8'h03, r0);
        spi_xfer(8'h07, r0); spi_xfer(8'hFF, r0); spi_xfer(8'hFF, r0); spi_xfer(8'hFC, r0);
        #100; ipc_cs_n = 1'b1; #200;
        ipc_cs_n = 1'b0; #100;
        spi_xfer(8'h04, r0);
        spi_xfer(8'h12, r0); spi_xfer(8'h34, r0); spi_xfer(8'h56, r0); spi_xfer(8'h78, r0);
        #100; ipc_cs_n = 1'b1; #200;
        if (last_dma !== 25'h1FF_FFFF) begin
            $display("  [FAIL] IPC write to 0x07FFFFFC went to word %h", last_dma); errors = errors + 1;
        end else $display("  [PASS] IPC reaches the last word of 128 MB");

        // 4. CMD_SET_OVERLAY (clear overlay=0, unmap bootrom=1, apply=1 -> 0x82) + CMD_TTY_WRITE ("JES68K")
        ipc_cs_n = 1'b0; #100;
        spi_xfer(8'h06, r0);
        spi_xfer(8'h82, r0);
        #100; ipc_cs_n = 1'b1; #200;

        ipc_cs_n = 1'b0; #100;
        spi_xfer(8'h07, r0);
        spi_xfer("J", r0); spi_xfer("E", r0); spi_xfer("S", r0); spi_xfer("6", r0); spi_xfer("8", r0); spi_xfer("K", r0);
        #100; ipc_cs_n = 1'b1; #200;

        if (ov_latched !== 1'b0 || unmap_latched !== 1'b1 || tty_n !== 6 || tty_cap[0] !== "J" || tty_cap[5] !== "K") begin
            $display("  [FAIL] Overlay/TTY check failed: ov=%b unmap=%b tty_n=%0d", ov_latched, unmap_latched, tty_n);
            errors = errors + 1;
        end else
            $display("  [PASS] IPC CMD_SET_OVERLAY + CMD_TTY_WRITE ('JES68K' HDMI Boot Menu) verified");

        // 5. CMD_HID_INPUT (0x08): BT 5.2 + USB Gamepad P1/P2 + Mouse Hardware Bridge!
        ipc_cs_n = 1'b0; #100;
        spi_xfer(8'h08, r0);
        spi_xfer(8'h0A, r0); spi_xfer(8'h55, r0); // pad1 = 0xA55
        spi_xfer(8'h03, r0); spi_xfer(8'hC9, r0); // pad2 = 0x3C9
        spi_xfer(8'h05, r0);                     // mouse_btn = L+M (5)
        spi_xfer(8'hF2, r0);                     // mouse_dx = -14
        spi_xfer(8'h16, r0);                     // mouse_dy = +22
        #100; ipc_cs_n = 1'b1; #200;

        if (ipc_pad1_state !== 12'hA55 || ipc_pad2_state !== 12'h3C9 ||
            ipc_mouse_btn !== 3'd5 || ipc_mouse_dx !== 8'hF2 || ipc_mouse_dy !== 8'h16) begin
            $display("  [FAIL] CMD_HID_INPUT mismatch: p1=%h p2=%h btn=%d dx=%h dy=%h",
                     ipc_pad1_state, ipc_pad2_state, ipc_mouse_btn, ipc_mouse_dx, ipc_mouse_dy);
            errors = errors + 1;
        end else
            $display("  [PASS] IPC CMD_HID_INPUT (BT 5.2 Gamepad P1/P2 + Mouse Bridge) verified");

        // 6. CMD_HID_EVENT (0x09): any number of 32-bit keyboard/mouse events; a torn one is dropped
        ipc_cs_n = 1'b0; #100;
        spi_xfer(8'h09, r0);
        spi_xfer(8'h10, r0); spi_xfer(8'h1E, r0); spi_xfer(8'h00, r0); spi_xfer(8'h01, r0); // key A down
        spi_xfer(8'h20, r0); spi_xfer(8'h00, r0); spi_xfer(8'hFF, r0); spi_xfer(8'hFB, r0); // mouse x -5
        spi_xfer(8'h10, r0); spi_xfer(8'h1E, r0);                                           // torn
        #100; ipc_cs_n = 1'b1; #200;
        ipc_cs_n = 1'b0; #100;
        spi_xfer(8'h09, r0);
        spi_xfer(8'h10, r0); spi_xfer(8'h1E, r0); spi_xfer(8'h00, r0); spi_xfer(8'h00, r0); // key A up
        #100; ipc_cs_n = 1'b1; #200;
        if (evt_n !== 3 || evt_cap[0] !== 32'h101E_0001 || evt_cap[1] !== 32'h2000_FFFB || evt_cap[2] !== 32'h101E_0000) begin
            $display("  [FAIL] CMD_HID_EVENT: %0d events, %h %h %h", evt_n, evt_cap[0], evt_cap[1], evt_cap[2]);
            errors = errors + 1;
        end else $display("  [PASS] IPC CMD_HID_EVENT queues whole events in order and drops a torn one");

        // 7. CMD_DISK_AREA (0x0A): both numbers change together, a torn command changes nothing
        if (disk_start !== 32'd0 || disk_secs !== 32'd62914560) begin
            $display("  [FAIL] before CMD_DISK_AREA: %0d, %0d", disk_start, disk_secs); errors = errors + 1;
        end
        ipc_cs_n = 1'b0; #100;
        spi_xfer(8'h0A, r0);
        spi_xfer(8'h00, r0); spi_xfer(8'h02, r0); spi_xfer(8'h08, r0); spi_xfer(8'h01, r0);
        spi_xfer(8'h00, r0); spi_xfer(8'h10, r0); spi_xfer(8'h00, r0);
        if (disk_start !== 32'd0 || disk_secs !== 32'd62914560) begin $display("  [FAIL] half a CMD_DISK_AREA counts already"); errors = errors + 1; end
        spi_xfer(8'h03, r0);
        #100; ipc_cs_n = 1'b1; #200;
        ipc_cs_n = 1'b0; #100;
        spi_xfer(8'h0A, r0); spi_xfer(8'hFF, r0); spi_xfer(8'hFF, r0); spi_xfer(8'hFF, r0); spi_xfer(8'hFF, r0); spi_xfer(8'hFF, r0); // torn
        #100; ipc_cs_n = 1'b1; #200;
        if (disk_start !== 32'h0002_0801 || disk_secs !== 32'h0010_0003) begin
            $display("  [FAIL] CMD_DISK_AREA: %h, %h", disk_start, disk_secs); errors = errors + 1;
        end else $display("  [PASS] IPC CMD_DISK_AREA sets start and size of the disk in one step");

        // 8. CMD_SET_CLOCK (0x0B): one strobe, one clock long, with all 64 bits; a torn command sets nothing
        ipc_cs_n = 1'b0; #100;
        spi_xfer(8'h0B, r0);
        spi_xfer(8'h18, r0); spi_xfer(8'hF5, r0); spi_xfer(8'hDC, r0); spi_xfer(8'h6B, r0); spi_xfer(8'h01, r0); spi_xfer(8'h23, r0); spi_xfer(8'h45, r0);
        #100; ipc_cs_n = 1'b1; #200;
        if (clock_n !== 0) begin $display("  [FAIL] a torn CMD_SET_CLOCK sets the clock"); errors = errors + 1; end
        ipc_cs_n = 1'b0; #100;
        spi_xfer(8'h0B, r0);
        spi_xfer(8'h18, r0); spi_xfer(8'hF5, r0); spi_xfer(8'hDC, r0); spi_xfer(8'h6B, r0); spi_xfer(8'h89, r0); spi_xfer(8'hAB, r0); spi_xfer(8'hCD, r0); spi_xfer(8'hEF, r0);
        #100; ipc_cs_n = 1'b1; #200;
        if (clock_n !== 1 || clock_got !== 64'h18F5_DC6B_89AB_CDEF || disk_start !== 32'h0002_0801 || disk_secs !== 32'h0010_0003) begin
            $display("  [FAIL] CMD_SET_CLOCK: %0d times, %h (disk %h, %h)", clock_n, clock_got, disk_start, disk_secs); errors = errors + 1;
        end else $display("  [PASS] IPC CMD_SET_CLOCK hands over the time once, and only when it is complete");

        if (errors == 0) begin
            $display("ALL JES-68K RP2350B <-> ECP5 IPC SDRAM LOADER TESTS PASSED!");
            $finish;
        end else
            $fatal(1);
    end
endmodule
