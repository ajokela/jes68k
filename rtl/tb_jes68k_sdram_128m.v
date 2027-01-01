// ============================================================================
// JES-68K — 128 MB SDRAM test: 2x Alliance AS4C32M16SB-7TCN (32M x 16 each)
//
// The chip model keeps the full bank/row/column of every word it was given and
// checks the -7 grade's own limits (datasheet Rev 1.4, June 2024):
//   tRCD 21, tRP 21, tRC 63, tRFC 63, tRAS 42, tWR 14 ns, CL = 2, tAC2 = 6 ns.
//   1. every one of the 25 word-address bits reaches a different cell
//   2. single writes honour the byte enables
//   3. a burst read returns 32 consecutive words, the last one with ack
//   4. a single access right after a burst is still correct
//   5. refresh keeps its average rate while bursts run back to back
// ============================================================================
`timescale 1ns/1ps

module tb_jes68k_sdram_128m;
    reg clk = 1'b0, rst_n = 1'b0;
    always #10 clk = ~clk;                       // 50 MHz
    wire sdram_clk = ~clk;                       // the board's inverted clock

    integer errors = 0;
    task fail; input [639:0] msg; begin
        $display("  [FAIL] %0s (t=%0t)", msg, $time); errors = errors + 1;
    end endtask

    reg         req = 0, we = 0, burst = 0;
    reg  [24:0] addr = 0;
    reg  [3:0]  be = 4'hF;
    reg  [31:0] wdata = 0;
    wire [31:0] rdata;
    wire        ack, rvalid, init_done;
    wire        cke, cs_n, ras_n, cas_n, we_n, dq_oe;
    wire [1:0]  ba;
    wire [12:0] a;
    wire [3:0]  dqm;
    wire [31:0] dq_o;
    reg  [31:0] dq_i = 32'hZZZZ_ZZZZ;
    wire [15:0] refresh_cnt;

    jes68k_sdram_ctrl dut (
        .clk(clk), .rst_n(rst_n), .init_done(init_done),
        .req(req), .we(we), .burst(burst), .word_addr(addr), .be(be), .wdata(wdata),
        .rdata(rdata), .ack(ack), .rvalid(rvalid),
        .sdram_cke(cke), .sdram_cs_n(cs_n), .sdram_ras_n(ras_n), .sdram_cas_n(cas_n),
        .sdram_we_n(we_n), .sdram_ba(ba), .sdram_a(a), .sdram_dqm(dqm),
        .sdram_dq_i(dq_i), .sdram_dq_o(dq_o), .sdram_dq_oe(dq_oe), .refresh_cnt(refresh_cnt)
    );

    // ------------------------------------------------------------------ chips
    reg [24:0] cell_addr [0:511];
    reg [31:0] cell_data [0:511];
    integer    cells = 0;
    integer    i, hit;

    reg [12:0] row_of [0:3];
    reg        open   [0:3];
    realtime   t_act  [0:3], t_pre [0:3], t_ref;
    reg [31:0] p1 = 0, p2 = 0;
    reg        v1 = 0, v2 = 0;
    wire [3:0] cmd = {cs_n, ras_n, cas_n, we_n};
    wire [24:0] cell_now = {ba, row_of[ba], a[9:0]};

    initial begin
        for (i = 0; i < 4; i = i + 1) begin open[i] = 0; t_act[i] = -1000; t_pre[i] = -1000; row_of[i] = 0; end
        t_ref = -1000;
    end

    // Auto-precharge: after a read it starts one clock later, after a write tWR later; never before tRAS
    function realtime pre_time; input realtime act, start; begin
        pre_time = (act + 42.0 > start) ? act + 42.0 : start;
    end endfunction

    always @(posedge sdram_clk) begin
        if (v2) dq_i <= #6.0 p2; else dq_i <= #2.5 32'hZZZZ_ZZZZ;
        p2 <= p1; v2 <= v1; v1 <= 0;
        if (cke) case (cmd)
            4'b0011: begin
                if (open[ba])                       fail("ACTIVATE of a bank that is still open");
                if ($realtime - t_pre[ba] < 21.0)   fail("tRP violated");
                if ($realtime - t_act[ba] < 63.0)   fail("tRC violated");
                if ($realtime - t_ref < 63.0)       fail("tRFC violated before ACTIVATE");
                open[ba] <= 1; row_of[ba] <= a; t_act[ba] <= $realtime;
            end
            4'b0101, 4'b0100: begin
                if (!open[ba])                      fail("READ or WRITE to a closed bank");
                if ($realtime - t_act[ba] < 21.0)   fail("tRCD violated");
                if (a[12:11] != 2'b00)              fail("A11/A12 set during a column command");
                hit = -1;
                for (i = 0; i < cells; i = i + 1) if (cell_addr[i] == cell_now) hit = i;
                if (cmd == 4'b0100) begin
                    if (hit < 0) begin hit = cells; cells = cells + 1; cell_addr[hit] = cell_now; cell_data[hit] = 32'hxxxxxxxx; end
                    if (!dqm[3]) cell_data[hit][31:24] = dq_o[31:24];
                    if (!dqm[2]) cell_data[hit][23:16] = dq_o[23:16];
                    if (!dqm[1]) cell_data[hit][15:8]  = dq_o[15:8];
                    if (!dqm[0]) cell_data[hit][7:0]   = dq_o[7:0];
                    if (!dq_oe)                     fail("WRITE without data on the bus");
                end else begin
                    p1 <= (hit < 0) ? 32'hDEAD_BEEF : cell_data[hit]; v1 <= 1;
                end
                if (a[10]) begin
                    open[ba]  <= 0;
                    t_pre[ba] <= pre_time(t_act[ba], $realtime + ((cmd == 4'b0100) ? 14.0 : 20.0));
                end
            end
            4'b0010: for (i = 0; i < 4; i = i + 1) if (a[10] || i == ba) begin open[i] <= 0; t_pre[i] <= $realtime; end
            4'b0001: begin
                for (i = 0; i < 4; i = i + 1) begin
                    if (open[i])                    fail("REFRESH with an open bank");
                    if ($realtime - t_pre[i] < 21.0) fail("tRP violated before REFRESH");
                end
                if ($realtime - t_ref < 63.0)       fail("tRFC violated between two refreshes");
                t_ref <= $realtime;
            end
            default: ;
        endcase
    end

    // Power-up as in note 11 of the datasheet: CKE low and only NOPs until the clock has been steady for 200 us, DQM high all along
    realtime t_clock = -1, t_cke = -1;
    always @(posedge sdram_clk) begin
        if (rst_n && t_clock < 0) t_clock = $realtime;
        if (rst_n && cke && t_cke < 0) begin
            t_cke = $realtime;
            if (t_cke - t_clock < 200_000.0)        fail("CKE high before the clock was steady for 200 us");
        end
        if (rst_n && !cke && t_cke >= 0)            fail("CKE went low again");
        if (rst_n && !init_done && dqm != 4'hF)     fail("DQM low during power-up");
        if (rst_n && cmd != 4'b0111 && (t_cke < 0 || $realtime - t_cke < 20.0)) fail("a command before CKE was high for a clock");
    end

    // ------------------------------------------------------------- bus master
    task wr; input [24:0] ad; input [3:0] b; input [31:0] d; begin
        @(posedge clk); req <= 1; we <= 1; burst <= 0; addr <= ad; be <= b; wdata <= d;
        @(posedge clk); #1; while (!ack) begin @(posedge clk); #1; end
        req <= 0; we <= 0; @(posedge clk); #1;
    end endtask
    task rd; input [24:0] ad; output [31:0] d; begin
        @(posedge clk); req <= 1; we <= 0; burst <= 0; addr <= ad; be <= 4'hF;
        @(posedge clk); #1; while (!ack) begin @(posedge clk); #1; end
        d = rdata; req <= 0; @(posedge clk); #1;
    end endtask
    integer got, clocks;
    task rd_burst; input [24:0] ad; input [31:0] first; begin
        got = 0; clocks = 0;
        @(posedge clk); req <= 1; we <= 0; burst <= 1; addr <= ad; be <= 4'hF;
        @(posedge clk); #1;
        begin : wait_burst
            forever begin
                if (rvalid) begin
                    if (rdata !== first + got) fail("burst word is wrong");
                    got = got + 1;
                end
                if (ack) disable wait_burst;
                clocks = clocks + 1;
                if (clocks > 1000) begin fail("burst never ended"); disable wait_burst; end
                @(posedge clk); #1;
            end
        end
        req <= 0; burst <= 0; @(posedge clk); #1;
        if (got != 32) begin fail("a burst must return 32 words"); $display("         got %0d", got); end
    end endtask

    reg [31:0] v;
    integer n, r0;
    realtime t0;
    initial begin
        #100 rst_n = 1;
        wait (init_done);
        $display("  1. all 25 word-address bits (128 MB)");
        wr(25'd0, 4'hF, 32'hA000_0000);
        for (n = 0; n < 25; n = n + 1) wr(25'd1 << n, 4'hF, 32'hA000_0001 + n);
        rd(25'd0, v); if (v !== 32'hA000_0000) begin fail("word 0 was overwritten by another address"); $display("         read %h", v); end
        for (n = 0; n < 25; n = n + 1) begin
            rd(25'd1 << n, v);
            if (v !== 32'hA000_0001 + n) begin fail("address bit does not reach its own cell"); $display("         bit %0d read %h", n, v); end
        end
        $display("  2. byte enables at the top of memory");
        wr(25'h1FF_FFFF, 4'hF, 32'h1122_3344);
        wr(25'h1FF_FFFF, 4'b0100, 32'hAABB_CCDD);
        rd(25'h1FF_FFFF, v); if (v !== 32'h11BB_3344) fail("byte enables");
        $display("  3. burst of 32 words");
        for (n = 0; n < 64; n = n + 1) wr(25'h100_0400 + n, 4'hF, 32'h5000_0000 + n);
        rd_burst(25'h100_0400, 32'h5000_0000);
        rd_burst(25'h100_0420, 32'h5000_0020);
        if (clocks > 40) begin fail("a burst takes more than 40 clocks"); $display("         %0d", clocks); end
        $display("  4. single access after a burst");
        rd(25'h100_0401, v); if (v !== 32'h5000_0001) fail("single read after a burst");
        $display("  5. refresh rate under back-to-back bursts");
        r0 = refresh_cnt; t0 = $realtime;
        for (n = 0; n < 400; n = n + 1) rd_burst(25'h100_0400, 32'h5000_0000);
        if ((refresh_cnt - r0 + 1) * 7812.5 < ($realtime - t0)) begin
            fail("fewer than 8192 refreshes in 64 ms"); $display("         %0d in %0t", refresh_cnt - r0, $realtime - t0);
        end
        if (errors == 0) $display("PASS: 128 MB SDRAM, 25 address bits, byte enables, 32-word bursts, refresh");
        else             $display("FAIL: %0d errors", errors);
        $finish;
    end
    initial begin #5000000 $display("FAIL: timeout"); $finish; end
endmodule
