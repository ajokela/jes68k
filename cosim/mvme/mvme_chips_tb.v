// The PCC and the two Z8530 wired up as in rtl/mvme/jes68k_mvme_core.v, for cosim/mvme/test_chips.cpp
`timescale 1ns/1ps
module mvme_chips_tb (
    input  wire        clk, rst_n, tick_160k,
    input  wire        pcc_cs, pcc_we,
    input  wire [3:0]  addr, be,
    input  wire [31:0] wdata,
    output wire [31:0] pcc_rdata,
    input  wire        scc0_cs, scc1_cs, scc_we,
    input  wire [1:0]  scc_addr,
    input  wire [7:0]  scc_wdata,
    output wire [7:0]  scc0_rdata, scc1_rdata,
    input  wire        rx_valid,
    input  wire [7:0]  rx_data,
    output wire        tx_valid,
    output wire [7:0]  tx_data,
    input  wire        tx_ready,
    output wire [2:0]  ipl,
    input  wire [2:0]  iack_level,
    output wire        iack_valid,
    output wire [7:0]  iack_vector
);
    wire irq0, irq1;
    jes68k_mvme_pcc u_pcc (
        .clk(clk), .rst_n(rst_n), .tick_160k(tick_160k),
        .cs(pcc_cs), .we(pcc_we), .addr(addr), .be(be), .wdata(wdata), .rdata(pcc_rdata),
        .scc_irq(irq0 || irq1), .lance_irq(1'b0), .sbic_int(1'b0),
        .dma_start(), .dma_done(1'b0), .dma_table(), .dma_addr(), .dma_count(), .dma_csr(),
        .ipl(ipl), .iack_level(iack_level), .iack_valid(iack_valid), .iack_vector(iack_vector));
    jes68k_z8530 u_scc0 (.clk(clk), .rst_n(rst_n), .cs(scc0_cs), .we(scc_we), .addr(scc_addr), .wdata(scc_wdata), .rdata(scc0_rdata), .irq(irq0),
        .a_rx_valid(rx_valid), .a_rx_data(rx_data), .a_rx_room(), .a_tx_valid(tx_valid), .a_tx_data(tx_data), .a_tx_ready(tx_ready));
    jes68k_z8530 u_scc1 (.clk(clk), .rst_n(rst_n), .cs(scc1_cs), .we(scc_we), .addr(scc_addr), .wdata(scc_wdata), .rdata(scc1_rdata), .irq(irq1),
        .a_rx_valid(1'b0), .a_rx_data(8'd0), .a_rx_room(), .a_tx_valid(), .a_tx_data(), .a_tx_ready(1'b1));
endmodule
