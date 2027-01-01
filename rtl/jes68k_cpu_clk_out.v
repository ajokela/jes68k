// JES-68K CPU/FPU clock output pin (FPGA_CPU_CLK, ball E12)
//
// The board has a 25 MHz clock of its own (Y4 -> U_KEEPCLK -> R_KEEPCLK, 330 ohm) on the same line. It keeps the MC68030
// and the MC68882 clocked whenever the FPGA does not drive the line: while it is empty, being loaded, or waiting for its PLL.
// Motorola warns that a powered part of this family can be damaged when its clock stops.
//
// So this pin must stay high-impedance until the PLL has been locked for 256 clocks, and must let go again if the lock is
// lost. At a change-over one clock pulse can be cut short. That is why the reset counter of jes68k_ecp5_top.v waits for `on`:
// whenever the pin takes over, the CPU is in reset and stays there for another 1.3 ms, however short the loss of lock was.
`timescale 1ns/1ps
module jes68k_cpu_clk_out (
    input  wire clk_25m,      // PLL output, may stand still or run wild until pll_locked = 1
    input  wire pll_locked,
    output wire pin,          // to ball E12
    output wire on            // 1 while this pin drives the line
);
    reg [7:0] cnt = 8'd0;
    reg       oe  = 1'b0;
    always @(posedge clk_25m or negedge pll_locked) begin
        if (!pll_locked) begin
            cnt <= 8'd0;
            oe  <= 1'b0;
        end else if (cnt != 8'hFF) begin
            cnt <= cnt + 8'd1;
        end else begin
            oe  <= 1'b1;
        end
    end

    wire q;
`ifdef SYNTHESIS
    ODDRX1F u_oddr (.D0(1'b1), .D1(1'b0), .SCLK(clk_25m), .RST(1'b0), .Q(q));
`else
    assign q = clk_25m;
`endif
    assign pin = oe ? q : 1'bz;
    assign on  = oe;
endmodule
