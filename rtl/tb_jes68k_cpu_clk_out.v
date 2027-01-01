// The CPU clock must never pause: FPGA empty, loading, PLL not locked, running, lock lost, and loaded again.
`timescale 1ns/1ps
module tb_jes68k_cpu_clk_out;
    // Board: 50 MHz oscillator Y4, U_KEEPCLK divides by two, R_KEEPCLK (330 ohm) drives the line weakly
    reg  osc = 1'b0;  always #10 osc = ~osc;
    reg  div = 1'b0;  always @(posedge osc) div <= #3 ~div;
    wire line;
    buf (pull1, pull0) r_keepclk (line, div);

    // FPGA: its pin is on the same line. An empty FPGA (configured = 0) has no lock. The PLL output stands still until shortly before lock.
    reg  configured = 1'b0, locked = 1'b0, pll_runs = 1'b0, clk = 1'b0;
    always #20 clk = pll_runs ? ~clk : clk;
    wire on;
    jes68k_cpu_clk_out dut (.clk_25m(clk), .pll_locked(locked & configured), .pin(line), .on(on));

    // Longest time without an edge on the line, and who drives it
    real last = 0.0, gap = 0.0, worst = 0.0;
    integer edges = 0, errors = 0;
    always @(line) begin
        gap = $realtime - last; last = $realtime; edges = edges + 1;
        if (edges > 2 && gap > worst) worst = gap;
        if (line === 1'bx || line === 1'bz) begin errors = errors + 1; $display("  FAIL: line is %b at %0t", line, $time); end
    end
    // %v gives the strength on the line: St0/St1 while the FPGA pin drives, Pu0/Pu1 while only the 330 ohm do
    reg [8*3:1] level;
    task expect_driver(input want, input [8*40:1] what); begin
        $sformat(level, "%v", line);
        if ((level[8*3:8*2+1] == "S") !== want) begin errors = errors + 1; $display("  FAIL: %0s: the line is at %0s", what, level); end
        if (on !== want) begin errors = errors + 1; $display("  FAIL: %0s: output on = %b", what, on); end
    end endtask

    initial begin
        #5000   expect_driver(1'b0, "FPGA empty");
        configured = 1'b1;                       // loaded, PLL not running yet
        #15000  expect_driver(1'b0, "PLL stands still");
        pll_runs = 1'b1;
        #3007   locked = 1'b1;                   // any phase against the board's own clock
        #5000   expect_driver(1'b0, "just locked");
        #10000  expect_driver(1'b1, "running");
        locked = 1'b0; pll_runs = 1'b0;          // lock lost
        #15000  expect_driver(1'b0, "lock lost");
        pll_runs = 1'b1; #2013 locked = 1'b1;
        #15000  expect_driver(1'b1, "locked again");
        locked = 1'b0; #3 locked = 1'b1;         // lost for 3 ns only: the reset counter must see `on` low at a clock edge of 50 MHz
        #1000   expect_driver(1'b0, "after 3 ns without lock");
        #15000  expect_driver(1'b1, "locked for the third time");
        configured = 1'b0; pll_runs = 1'b0;      // FPGA is loaded again
        #15000  expect_driver(1'b0, "loading again");
        if ($realtime - last > worst) worst = $realtime - last;
        if (worst > 41.0) begin errors = errors + 1; $display("  FAIL: the clock paused for %0.1f ns", worst); end
        if (errors == 0) $display("  [PASS] CPU clock never pauses: longest gap between two edges %0.1f ns over %0d edges (FPGA empty, loading, PLL unlocked, running, lock lost)", worst, edges);
        else begin $display("  [FAIL] CPU clock output: %0d error(s)", errors); $fatal(1); end
        $finish;
    end
endmodule

// The Makefile sets SYNTHESIS here, so that the very lines that go into the FPGA are tested. This stands in for Lattice's output cell:
// D0 after the rising edge, D1 after the falling edge.
module ODDRX1F (input wire D0, D1, SCLK, RST, output reg Q);
    initial Q = 1'b0;
    always @(posedge SCLK or posedge RST) Q <= RST ? 1'b0 : D0;
    always @(negedge SCLK) if (!RST) Q <= D1;
endmodule
