// ============================================================================
// JES-68K: the MVME147's Peripheral Channel Controller, for OpenBSD/mvme68k
//
// Two timers that count up with 160 kHz, the interrupt levels and vectors of every chip
// on that board, and the registers of the SCSI chip's DMA (the DMA itself is in
// jes68k_wd33c93.v). Registers 00 to 2F, one access per clock with cs: be[3] is the byte
// at the lowest address; rdata belongs to the address in the same clock.
//
// An interrupt register: bit 7 = pending, cleared by writing 1; bit 3 = enable; bits 2:0 = level.
// ============================================================================
`timescale 1ns/1ps

module jes68k_mvme_pcc (
    input  wire        clk,
    input  wire        rst_n,
    input  wire        tick_160k,

    input  wire        cs,
    input  wire        we,
    input  wire [3:0]  addr,                 // number of the long word
    input  wire [3:0]  be,
    input  wire [31:0] wdata,
    output reg  [31:0] rdata,

    input  wire        scc_irq,
    input  wire        lance_irq,
    input  wire        sbic_int,             // the SCSI chip's interrupt pin: its bit here follows it, nobody has to take it back

    output reg         dma_start,            // one clock: the DMA has been switched on
    input  wire        dma_done,             // one clock
    output reg  [31:0] dma_table,
    output reg  [31:0] dma_addr,
    output reg  [31:0] dma_count,
    output reg  [7:0]  dma_csr,

    output wire [2:0]  ipl,
    input  wire [2:0]  iack_level,
    output wire        iack_valid,           // 0: no chip asks for this level (any more)
    output wire [7:0]  iack_vector
);
    reg [31:0] dma_hold;
    reg [15:0] load1, load2, count1, count2;
    reg [3:0]  over1, over2;
    reg [1:0]  ctl1, ctl2;                   // bit 0 = count, bit 1 = go on after an overflow
    reg [7:0]  t1irq, t2irq, acfirq, dogirq, lpirq, lpctl, dmairq, busirq, dmasr, abortirq, tafcr;
    reg [7:0]  zsirq, genctl, leirq, gensr, sbicirq, slavebase, sw1irq, vecbase, sw2irq;

    always @(*) case (addr)
        4'h0: rdata = dma_table;
        4'h1: rdata = dma_addr;
        4'h2: rdata = dma_count;
        4'h3: rdata = dma_hold;
        4'h4: rdata = {load1, count1};
        4'h5: rdata = {load2, count2};
        4'h6: rdata = {t1irq, over1, 2'b00, ctl1, t2irq, over2, 2'b00, ctl2};
        4'h7: rdata = {acfirq, dogirq, lpirq, lpctl};
        4'h8: rdata = {dmairq, dma_csr, busirq, dmasr};
        4'h9: rdata = {abortirq, tafcr, zsirq, genctl};
        4'hA: rdata = {leirq, gensr, sbic_int, sbicirq[6:0], slavebase};
        4'hB: rdata = {sw1irq, vecbase, sw2irq, 8'h01};              // the chip's revision
        default: rdata = 32'd0;
    endcase

    // Pending goes away when a 1 is written to it
    function [7:0] irq_write(input [7:0] old, input [7:0] d);
        irq_write = {old[7] && !d[7], d[6:0]};
    endfunction
    function [31:0] merge(input [31:0] old, input [31:0] d, input [3:0] b);
        merge = {b[3] ? d[31:24] : old[31:24], b[2] ? d[23:16] : old[23:16], b[1] ? d[15:8] : old[15:8], b[0] ? d[7:0] : old[7:0]};
    endfunction

    wire wr = cs && we;
    wire wrap1 = tick_160k && ctl1 == 2'b11 && count1 == 16'hFFFF, wrap2 = tick_160k && ctl2 == 2'b11 && count2 == 16'hFFFF;

    always @(posedge clk or negedge rst_n)
        if (!rst_n) begin
            dma_table <= 32'd0; dma_addr <= 32'd0; dma_count <= 32'd0; dma_hold <= 32'd0; dma_csr <= 8'd0; dma_start <= 1'b0;
            load1 <= 16'd0; load2 <= 16'd0; count1 <= 16'd0; count2 <= 16'd0; over1 <= 4'd0; over2 <= 4'd0; ctl1 <= 2'd0; ctl2 <= 2'd0;
            t1irq <= 8'd0; t2irq <= 8'd0; acfirq <= 8'd0; dogirq <= 8'd0; lpirq <= 8'd0; lpctl <= 8'd0; dmairq <= 8'd0; busirq <= 8'd0;
            dmasr <= 8'd0; abortirq <= 8'd0; tafcr <= 8'd0; zsirq <= 8'd0; genctl <= 8'd0; leirq <= 8'd0; gensr <= 8'd0; sbicirq <= 8'd0;
            slavebase <= 8'd0; sw1irq <= 8'd0; sw2irq <= 8'd0; vecbase <= 8'h40;
        end else begin
            dma_start <= 1'b0;
            if (tick_160k && ctl1 == 2'b11) count1 <= wrap1 ? load1 : count1 + 16'd1;
            if (tick_160k && ctl2 == 2'b11) count2 <= wrap2 ? load2 : count2 + 16'd1;

            if (wr) case (addr)
                4'h0: dma_table <= merge(dma_table, wdata, be);
                4'h1: dma_addr  <= merge(dma_addr,  wdata, be);
                4'h2: dma_count <= merge(dma_count, wdata, be);
                4'h3: dma_hold  <= merge(dma_hold,  wdata, be);
                4'h4: load1 <= {be[3] ? wdata[31:24] : load1[15:8], be[2] ? wdata[23:16] : load1[7:0]};
                4'h5: load2 <= {be[3] ? wdata[31:24] : load2[15:8], be[2] ? wdata[23:16] : load2[7:0]};
                4'h6: begin
                    if (be[3]) t1irq <= irq_write(t1irq, wdata[31:24]);
                    if (be[2]) begin
                        ctl1 <= wdata[17:16];
                        if (wdata[18] || !wdata[16]) over1 <= 4'd0;
                        if (!wdata[16] || !ctl1[0]) count1 <= load1;                 // stopped, or just started
                    end
                    if (be[1]) t2irq <= irq_write(t2irq, wdata[15:8]);
                    if (be[0]) begin
                        ctl2 <= wdata[1:0];
                        if (wdata[2] || !wdata[0]) over2 <= 4'd0;
                        if (!wdata[0] || !ctl2[0]) count2 <= load2;
                    end
                end
                4'h7: begin
                    if (be[3]) acfirq <= irq_write(acfirq, wdata[31:24]);
                    if (be[2]) dogirq <= irq_write(dogirq, wdata[23:16]);
                    if (be[1]) lpirq  <= {3'b000, wdata[12:8]};
                    if (be[0]) lpctl  <= wdata[7:0];
                end
                4'h8: begin
                    if (be[3]) dmairq <= irq_write(dmairq, wdata[31:24]);
                    if (be[2]) begin dma_csr <= wdata[23:16]; dma_start <= wdata[16]; end
                    if (be[1]) busirq <= irq_write(busirq, wdata[15:8]);
                    if (be[0]) dmasr  <= wdata[7:0];
                end
                4'h9: begin
                    if (be[3]) abortirq <= irq_write(abortirq, wdata[31:24]);
                    if (be[2]) tafcr  <= wdata[23:16];
                    if (be[1]) zsirq  <= wdata[15:8];
                    if (be[0]) genctl <= wdata[7:0];
                end
                4'hA: begin
                    if (be[3]) leirq     <= wdata[31:24];
                    if (be[2]) gensr     <= wdata[23:16];
                    if (be[1]) sbicirq   <= {1'b0, wdata[14:8]};
                    if (be[0]) slavebase <= wdata[7:0];
                end
                4'hB: begin
                    if (be[3]) sw1irq  <= wdata[31:24];
                    if (be[2]) vecbase <= wdata[23:16];
                    if (be[1]) sw2irq  <= wdata[15:8];
                end
                default: ;
            endcase

            // What the chips report counts even if the CPU writes to the same register in this very clock
            if (wrap1) begin t1irq[7] <= 1'b1; if (over1 != 4'd15) over1 <= over1 + 4'd1; end
            if (wrap2) begin t2irq[7] <= 1'b1; if (over2 != 4'd15) over2 <= over2 + 4'd1; end
            if (dma_done) begin dmairq[7] <= 1'b1; dma_csr[7] <= 1'b1; end
        end

    // ---- Who wants an interrupt: the highest level wins, among equal ones the first in this list ----
    wire [8:0] on = genctl[4] ? { abortirq[7] && abortirq[3], t1irq[7] && t1irq[3], t2irq[7] && t2irq[3], scc_irq && zsirq[3], lance_irq && leirq[3],
                                  sbic_int && sbicirq[3], dmairq[7] && dmairq[3], sw1irq[7] && sw1irq[3], sw2irq[7] && sw2irq[3] } : 9'd0;
    wire [26:0] level = { 3'd7, t1irq[2:0], t2irq[2:0], zsirq[2:0], leirq[2:0], sbicirq[2:0], dmairq[2:0], sw1irq[2:0], sw2irq[2:0] };
    wire [35:0] vec   = { 4'h2, 4'h8, 4'h9, 4'h3, 4'h4, 4'h5, 4'h6, 4'hA, 4'hB };

    reg [2:0] top;
    reg [3:0] ack;
    reg       ack_any;
    integer i;
    always @(*) begin
        top = 3'd0; ack = 4'd0; ack_any = 1'b0;
        for (i = 0; i < 9; i = i + 1) begin
            if (on[i] && level[3 * i +: 3] >= top) top = level[3 * i +: 3];
            if (on[i] && level[3 * i +: 3] == iack_level && iack_level != 3'd0) begin ack = vec[4 * i +: 4]; ack_any = 1'b1; end
        end
    end
    assign ipl         = top;
    assign iack_valid  = ack_any;
    assign iack_vector = {vecbase[7:4], ack};
endmodule
