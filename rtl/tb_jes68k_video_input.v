// ============================================================================
// JES-68K — graphics screen + keyboard/mouse events, with the real SDRAM
// controller and arbiter and every other memory user running flat out.
//   1. registers, and no memory traffic while the screen is in text mode
//   2. every pixel the HDMI encoder samples comes from the right word
//   3. the same with CPU, SD card and both network ports asking non-stop, and
//      the CPU still gets its share
//   4. a new base address takes effect between two frames, never inside one
//   5. a starved screen reports it and is right again in the next frame
//   6. events: order, count, overflow mark, flush, empty reads
//   7. a CPU reset brings the text screen back and empties the event queue
// The picture is 640 pixels wide as on the real screen, but only 24 lines high,
// so that a frame takes 30 line times instead of 525.
// ============================================================================
`timescale 1ns/1ps

module tb_jes68k_video_input;
    localparam integer V_ACTIVE = 24, V_TOTAL = 30;
    reg clk = 1'b0, rst_n = 1'b0, clk_pix = 1'b0;
    always #10 clk = ~clk;                                   // 50 MHz
    always @(posedge clk) clk_pix = ~clk_pix;                // 25 MHz, edges together as from the PLL
    integer errors = 0;
    task fail; input [639:0] m; begin
        errors = errors + 1; if (errors < 15) $display("  [FAIL] %0s (t=%0t)", m, $time);
    end endtask

    reg [9:0] px = 0, py = 0;                                // as in jes68k_hdmi_audio
    always @(posedge clk_pix) if (!rst_n) begin px <= 0; py <= 0; end
        else if (px == 799) begin px <= 0; py <= (py == V_TOTAL - 1) ? 10'd0 : py + 10'd1; end
        else px <= px + 10'd1;

    // ---------------------------------------------------- device under test
    reg         cs = 0, wr = 0, dev_rst = 0, ev = 0;
    reg  [8:0]  ra = 0;
    reg  [31:0] wd = 0, evd = 0;
    wire [31:0] rd;
    wire        fb_active, vid_req, vid_urgent, vid_ack;
    wire [7:0]  r, g, b;
    wire [24:0] vid_addr;
    wire        s_req, s_we, s_burst, s_ack, s_rvalid, s_init;
    wire [24:0] s_addr;
    wire [3:0]  s_be;
    wire [31:0] s_wdata, s_rdata;
    reg         hold_memory = 0;

    jes68k_video_input #(.V_ACTIVE(V_ACTIVE), .V_TOTAL(V_TOTAL)) dut (
        .clk_50m(clk), .rst_n(rst_n), .dev_rst(dev_rst),
        .reg_cs(cs), .reg_we(wr), .reg_addr(ra), .reg_be(4'hF), .reg_wdata(wd), .reg_rdata(rd),
        .evt_valid(ev), .evt_data(evd),
        .pix_x(px), .pix_y(py), .fb_active(fb_active), .fb_r(r), .fb_g(g), .fb_b(b),
        .vid_req(vid_req), .vid_urgent(vid_urgent), .vid_word_addr(vid_addr),
        .vid_rvalid(s_rvalid), .vid_ack(vid_ack), .vid_rdata(s_rdata));

    // ------------------------------------- the other four memory users
    reg  [3:0]  busy = 4'b0000;                              // cpu, net0, net1, blk
    wire [3:0]  m_ack;
    reg  [3:0]  m_req = 4'b0000;
    integer     served [0:3];
    integer     k;
    always @(posedge clk) for (k = 0; k < 4; k = k + 1) begin
        if (m_req[k] && m_ack[k]) begin m_req[k] <= 1'b0; served[k] = served[k] + 1; end
        else if (busy[k])         m_req[k] <= 1'b1;
        else if (!m_req[k])       m_req[k] <= 1'b0;
    end

    jes68k_sdram_arbiter u_arb (
        .clk(clk), .rst_n(rst_n), .cpu_rmc_n(1'b1),
        .ipc_req(1'b0), .ipc_we(1'b0), .ipc_addr(25'd0), .ipc_be(4'hF), .ipc_wdata(32'd0), .ipc_ack(),
        .cpu_req(m_req[0]),  .cpu_we(1'b1),  .cpu_addr(25'h1F0_0000),  .cpu_be(4'hF),  .cpu_wdata(32'h1), .cpu_ack(m_ack[0]),
        .net0_req(m_req[1]), .net0_we(1'b0), .net0_addr(25'h1F1_0000), .net0_be(4'hF), .net0_wdata(32'h2), .net0_ack(m_ack[1]),
        .net1_req(m_req[2]), .net1_we(1'b1), .net1_addr(25'h1F2_0000), .net1_be(4'hF), .net1_wdata(32'h3), .net1_ack(m_ack[2]),
        .blk_req(m_req[3]),  .blk_we(1'b0),  .blk_addr(25'h1F3_0000),  .blk_be(4'hF),  .blk_wdata(32'h4), .blk_ack(m_ack[3]),
        .vid_req(vid_req && !hold_memory), .vid_urgent(vid_urgent), .vid_addr(vid_addr), .vid_ack(vid_ack),
        .sdram_req(s_req), .sdram_we(s_we), .sdram_burst(s_burst), .sdram_word_addr(s_addr),
        .sdram_be(s_be), .sdram_wdata(s_wdata), .sdram_ack(s_ack));

    wire        cs_n, ras_n, cas_n, we_n;
    wire [1:0]  ba;
    wire [12:0] a;
    reg  [31:0] dq = 0;
    jes68k_sdram_ctrl #(.INIT_WAIT_CYCLES(12)) u_ram (
        .clk(clk), .rst_n(rst_n), .init_done(s_init), .req(s_req), .we(s_we), .burst(s_burst), .word_addr(s_addr),
        .be(s_be), .wdata(s_wdata), .rdata(s_rdata), .ack(s_ack), .rvalid(s_rvalid),
        .sdram_cke(), .sdram_cs_n(cs_n), .sdram_ras_n(ras_n), .sdram_cas_n(cas_n), .sdram_we_n(we_n), .sdram_ba(ba),
        .sdram_a(a), .sdram_dqm(), .sdram_dq_i(dq), .sdram_dq_o(), .sdram_dq_oe(), .refresh_cnt());

    // The memory answers every address with a value made from it (chip timing: tb_jes68k_sdram_128m)
    function [23:0] colour; input [24:0] w; begin colour = (w * 24'h01_0F35) ^ {w[7:0], w[24:9]}; end endfunction
    reg [12:0] row [0:3];
    reg [31:0] c1 = 0, c2 = 0;
    always @(negedge clk) begin
        dq <= c2; c2 <= c1;
        if ({cs_n, ras_n, cas_n, we_n} == 4'b0011) row[ba] <= a;
        c1 <= {8'hA5, colour({ba, row[ba], a[9:0]})};
    end

    // ------------------------ what the TMDS encoder samples, pixel by pixel
    reg  [24:0] base_now = 0;
    reg         check = 0;
    integer     seen = 0, wrong = 0;
    wire [24:0] want_word = base_now + py * 640 + px;
    always @(posedge clk_pix) if (check && px < 640 && py < V_ACTIVE) begin
        seen = seen + 1;
        if (!fb_active || {r, g, b} !== colour(want_word)) begin
            wrong = wrong + 1;
            if (wrong < 4) $display("         pixel %0d,%0d is %h instead of %h (active %b)", px, py, {r, g, b}, colour(want_word), fb_active);
        end
    end

    task put; input [8:0] ad; input [31:0] v; begin
        @(posedge clk); #1; cs = 1; wr = 1; ra = ad; wd = v; @(posedge clk); #1; cs = 0; wr = 0;
    end endtask
    task get; input [8:0] ad; output [31:0] v; begin
        @(posedge clk); #1; cs = 1; wr = 0; ra = ad; #15 v = rd; @(posedge clk); #1; cs = 0;
    end endtask
    task key; input [31:0] v; begin @(posedge clk); #1; ev = 1; evd = v; @(posedge clk); #1; ev = 0; end endtask
    task frame; begin wait (py == 0); wait (py == V_ACTIVE); repeat (4) @(posedge clk_pix); end endtask
    task frames_ok; input integer n; input [639:0] what; begin
        check = 1; seen = 0; wrong = 0; repeat (n) frame; check = 0;
        if (seen != n * 640 * V_ACTIVE) fail("frame count");
        if (wrong != 0) begin fail(what); $display("         %0d of %0d pixels wrong", wrong, seen); end
    end endtask

    reg [31:0] v, w;
    integer i;
    initial begin
        for (i = 0; i < 4; i = i + 1) served[i] = 0;
        #100 rst_n = 1; wait (s_init);
        // 1
        get(9'h000, v); if (v !== "JFB1") fail("video ID");
        get(9'h00C, v); if (v !== {16'd640, 16'd24}) fail("geometry");
        get(9'h020, v); if (v !== "JIN1") fail("input ID");
        frame;
        if (fb_active || vid_req || served[0] != 0) fail("the screen must stay in text mode until it is switched on");
        // 2
        put(9'h008, 32'h0500_0000); put(9'h004, 32'd1);
        get(9'h008, v); if (v !== 32'h0500_0000) fail("base reads back");
        base_now = 25'h140_0000; frame; frames_ok(2, "picture on a quiet bus");
        if (errors == 0) $display("  [PASS] text mode is silent; 640-pixel lines come from the right words");
        // 3
        busy = 4'b1111; repeat (2) frame; for (i = 0; i < 4; i = i + 1) served[i] = 0;
        frames_ok(4, "picture while CPU, disk and network ask for memory non-stop");
        get(9'h010, v); if (v[1]) fail("underflow reported under load");
        if (served[0] < 4 * V_TOTAL * 14) fail("the CPU is starved");
        $display("  full load: per line time the CPU got %0.1f accesses, each other user %0.1f", served[0] / (4.0 * V_TOTAL), served[3] / (4.0 * V_TOTAL));
        busy = 4'b0001; for (i = 0; i < 4; i = i + 1) served[i] = 0; frames_ok(4, "picture with the CPU alone");
        $display("  CPU alone: %0.1f accesses per line time", served[0] / (4.0 * V_TOTAL));
        if (errors == 0) $display("  [PASS] no pixel is lost with every memory user running flat out");
        // 4
        wait (py == 5); put(9'h008, 32'h0123_4580);
        check = 1; wrong = 0; wait (py == V_ACTIVE); check = 0; if (wrong != 0) fail("the base changed inside a frame");
        base_now = 25'h048_D160; frame; frames_ok(1, "picture from the new base");
        if (errors == 0) $display("  [PASS] a new base address takes effect between frames");
        // 5
        // the buffer holds 1.6 lines (51 us); cut the memory off between two bursts for twice as long
        busy = 0; wait (py == 2); @(posedge clk); #1; while (vid_req) begin @(posedge clk); #1; end
        hold_memory = 1; #100000 hold_memory = 0; frame;
        get(9'h010, v); if (!v[1]) fail("a starved screen must say so");
        put(9'h010, 32'd2); get(9'h010, v); if (v[1]) fail("the underflow mark must clear");
        frames_ok(1, "picture after a starved frame");
        w = v; frame; get(9'h010, v); if (v[31:16] == w[31:16]) fail("the frame counter stands still");
        wait (py == V_ACTIVE + 1); get(9'h010, v); if (!v[0]) fail("vertical blank bit");
        wait (py == 3);            get(9'h010, v); if (v[0])  fail("vertical blank bit while drawing");
        if (errors == 0) $display("  [PASS] underflow is reported once and heals in the next frame");
        // 6
        get(9'h024, v); if (v !== 0) fail("event count must start at 0");
        get(9'h028, v); if (v !== 32'hFFFF_FFFF) fail("an empty queue reads as FFFFFFFF");
        key(32'h101E_0001); key(32'h101E_0000); key(32'h2000_FFFB);
        repeat (3) @(posedge clk);
        get(9'h024, v); if (v !== 3) fail("three events");
        get(9'h028, v); get(9'h028, w); if (v !== 32'h101E_0001 || w !== v) fail("reading must not remove an event");
        put(9'h028, 0); repeat (3) @(posedge clk); get(9'h028, v); if (v !== 32'h101E_0000) fail("second event");
        put(9'h028, 0); repeat (3) @(posedge clk); get(9'h028, v); if (v !== 32'h2000_FFFB) fail("third event");
        put(9'h028, 0); repeat (3) @(posedge clk); get(9'h024, v); if (v !== 0) fail("queue empty again");
        put(9'h028, 0); get(9'h024, v); if (v !== 0) fail("removing from an empty queue");
        for (i = 0; i < 600; i = i + 1) key(32'h1000_0000 + i);
        get(9'h024, v); if (v !== {1'b1, 31'd511}) begin fail("overflow must be marked"); $display("         %h", v); end
        get(9'h028, v); if (v !== 32'h1000_0000) fail("the oldest event must survive an overflow");
        put(9'h024, 1); repeat (3) @(posedge clk); get(9'h024, v); if (v !== 0) fail("flush");
        // A busy program and a moving mouse: 200 reports of three events each, then the button is released
        for (i = 0; i < 200; i = i + 1) begin key(32'h2000_0001); key(32'h2001_0001); key(32'h0000_0000); end
        get(9'h024, v); if (v !== 384) begin fail("movement may fill three quarters of the queue"); $display("         %0d", v[30:0]); end
        key(32'h2000_0007); key(32'h1110_0000); key(32'h0000_0000);
        get(9'h024, v); if (v !== 386) fail("a button must still fit, with its end mark and without the movement");
        for (i = 0; i < 384; i = i + 1) begin put(9'h028, 0); repeat (3) @(posedge clk); end
        get(9'h028, v); if (v !== 32'h1110_0000) fail("the button event itself");
        put(9'h028, 0); repeat (3) @(posedge clk); get(9'h028, v); if (v !== 0) fail("its end mark");
        put(9'h024, 1); repeat (3) @(posedge clk);
        if (errors == 0) $display("  [PASS] event queue: order, peek, remove, overflow mark, flush, keys before movement");
        // 7
        key(5); @(posedge clk); dev_rst = 1; repeat (4) @(posedge clk); dev_rst = 0; frame;
        get(9'h024, v); if (v !== 0) fail("a reset must empty the event queue");
        get(9'h004, v); if (v !== 0 || fb_active || vid_req) fail("a reset must bring the text screen back");
        if (errors == 0) begin $display("  [PASS] CPU reset returns to the text screen"); $display("ALL VIDEO AND INPUT TESTS PASSED"); end
        else begin $display("FAILED with %0d errors", errors); $fatal(1); end
        $finish;
    end
    initial begin #60000000 $display("FAIL: timeout"); $fatal(1); end
endmodule
