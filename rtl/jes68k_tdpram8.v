// JES-68K: block RAM of bytes with two ports; each reads what was there before a write
`timescale 1ns/1ps

module jes68k_tdpram8 #(parameter AW = 14) (
    input  wire          clk,
    input  wire [AW-1:0] a_ad,
    input  wire          a_we,
    input  wire [7:0]    a_wd,
    output reg  [7:0]    a_rd,
    input  wire [AW-1:0] b_ad,
    input  wire          b_we,
    input  wire [7:0]    b_wd,
    output reg  [7:0]    b_rd
);
    (* no_rw_check *) reg [7:0] mem [0:(1<<AW)-1];
    always @(posedge clk) begin
        if (a_we) mem[a_ad] <= a_wd;
        a_rd <= mem[a_ad];
    end
    always @(posedge clk) begin
        if (b_we) mem[b_ad] <= b_wd;
        b_rd <= mem[b_ad];
    end
endmodule
