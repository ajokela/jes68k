// The SCSI chip with its DMA behind the PCC, as in rtl/mvme/jes68k_mvme_core.v, for cosim/mvme/test_scsi.cpp, which is the
// memory and the disk
`timescale 1ns/1ps
module mvme_scsi_tb (
    input  wire        clk, rst_n,
    input  wire        pcc_cs, wd_cs, we,
    input  wire [3:0]  addr, be,
    input  wire [31:0] wdata,
    output wire [31:0] pcc_rdata,
    input  wire        wd_addr,
    output wire [7:0]  wd_rdata,
    output wire        mem_req, mem_we,
    output wire [24:0] mem_word_addr,
    output wire [3:0]  mem_be,
    output wire [31:0] mem_wdata,
    input  wire [31:0] mem_rdata,
    input  wire        mem_ack,
    output wire        disk_req, disk_write,
    output wire [31:0] disk_lba,
    input  wire        disk_done, disk_err, disk_ready,
    input  wire [31:0] disk_secs,
    output wire        buf_we,
    output wire [8:0]  buf_waddr, buf_raddr,
    output wire [7:0]  buf_wdata,
    input  wire [7:0]  buf_rdata,
    output wire        busy
);
    wire        sbic_int, dma_start, dma_done;
    wire [31:0] dma_table, dma_addr, dma_count;
    wire [7:0]  dma_csr;
    jes68k_mvme_pcc u_pcc (
        .clk(clk), .rst_n(rst_n), .tick_160k(1'b0),
        .cs(pcc_cs), .we(we), .addr(addr), .be(be), .wdata(wdata), .rdata(pcc_rdata),
        .scc_irq(1'b0), .lance_irq(1'b0), .sbic_int(sbic_int),
        .dma_start(dma_start), .dma_done(dma_done), .dma_table(dma_table), .dma_addr(dma_addr), .dma_count(dma_count), .dma_csr(dma_csr),
        .ipl(), .iack_level(3'd0), .iack_valid(), .iack_vector());
    jes68k_wd33c93 #(.THINKS(13'd200)) u_wd (
        .clk(clk), .rst_n(rst_n), .cs(wd_cs), .we(we), .addr(wd_addr), .wdata(wdata[7:0]), .rdata(wd_rdata),
        .int_pin(sbic_int),
        .dma_start(dma_start), .dma_table(dma_table), .dma_addr(dma_addr), .dma_count(dma_count), .dma_csr(dma_csr), .dma_done(dma_done),
        .mem_req(mem_req), .mem_we(mem_we), .mem_word_addr(mem_word_addr), .mem_be(mem_be), .mem_wdata(mem_wdata), .mem_rdata(mem_rdata), .mem_ack(mem_ack),
        .disk_req(disk_req), .disk_write(disk_write), .disk_lba(disk_lba), .disk_done(disk_done), .disk_err(disk_err), .disk_ready(disk_ready), .disk_secs(disk_secs),
        .buf_we(buf_we), .buf_waddr(buf_waddr), .buf_wdata(buf_wdata), .buf_raddr(buf_raddr), .buf_rdata(buf_rdata),
        .busy(busy));
endmodule
