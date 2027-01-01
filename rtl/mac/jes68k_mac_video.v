// ============================================================================
// JES-68K: the Macintosh IIci's video and second interrupt chip (RBV) with its color table
//
// The picture is the beginning of the first memory bank: 640x480 with 1, 2, 4 or 8 bits
// per pixel, always the highest bits first. It comes in bursts of 32 words and waits in a
// buffer of 512; below half of that, the screen goes ahead of the CPU. With fewer than
// 8 bits the pixels use the last entries of the color table.
//
// Registers (one byte each, every 32 bytes again):
//   00 RW buffer B            10 RW bits 0..2 depth, 5..3 the monitor (6: 640x480), 6: picture off
//   02 R  slots, 0 = wants    12 RW slot interrupts allowed: bit 7 = 1 sets, 0 clears the others
//   03 RW interrupts, 1 clears; bit 7: one of them is allowed
//   13 RW interrupts allowed, like 12
// Color table: 0 W entry, 4 W red, green, blue in turn, then the next entry
//
// The gap between two pictures (1.4 ms) is slot 6, and the beginning of each one is one interrupt.
// Register 02 shows the gap itself, also while that interrupt waits: System 7's driver looks there,
// with all interrupts masked, for the end of one gap and the beginning of the next.
//
// The reference is emulator/src/jes68k_mac.c (rbv_read, rbv_write, jes68k_mac_render_fb).
// ============================================================================
`timescale 1ns/1ps

module jes68k_mac_video (
    input  wire        clk,              // 50 MHz
    input  wire        rst_n,
    input  wire        hold,

    input  wire        cs_reg,
    input  wire        cs_color,
    input  wire        we,
    input  wire [4:0]  addr,
    input  wire [7:0]  wdata,
    output reg  [7:0]  reg_q,
    output wire [7:0]  color_q,
    input  wire [6:0]  requests,         // one clock each: 0 SCSI data, 3 SCSI, 4 sound
    output wire        irq,

    output reg         vid_req,
    output reg         vid_urgent,
    output reg  [24:0] vid_word_addr,
    input  wire        vid_rvalid,
    input  wire        vid_ack,
    input  wire [31:0] vid_rdata,

    input  wire [9:0]  pix_x,            // 25 MHz, phase-locked to clk
    input  wire [9:0]  pix_y,
    output reg  [7:0]  r,
    output reg  [7:0]  g,
    output reg  [7:0]  b
);
    // ---- Registers ----
    reg  [7:0] buf_b;
    reg  [6:0] mon_p, ifr, ier, sier;
    reg        gap, gap_d;
    wire       wr      = cs_reg && we;
    wire       gap_on  = gap && !gap_d;
    assign     irq     = |(ifr & ier);

    always @(*)
        case (addr)
            5'h00:   reg_q = buf_b;
            5'h02:   reg_q = {1'b0, !gap, 6'h3F};
            5'h03:   reg_q = {irq, ifr};
            5'h10:   reg_q = {1'b0, mon_p};
            5'h12:   reg_q = {1'b0, sier};
            5'h13:   reg_q = {1'b1, ier};
            default: reg_q = 8'd0;
        endcase

    always @(posedge clk or negedge rst_n)
        if (!rst_n) begin
            buf_b <= 8'd0; mon_p <= 7'h33; ifr <= 7'd0; ier <= 7'd0; sier <= 7'd0; gap <= 1'b0; gap_d <= 1'b0;
        end else if (hold) begin
            buf_b <= 8'd0; mon_p <= 7'h33; ifr <= 7'd0; ier <= 7'd0; sier <= 7'd0; gap <= 1'b0; gap_d <= 1'b0;
        end else begin
            gap <= pix_y >= 10'd480; gap_d <= gap;
            ifr <= (ifr & ~(wr && addr == 5'h03 ? wdata[6:0] : 7'd0)) | requests | {5'd0, gap_on && sier[6], 1'b0};
            if (wr)
                case (addr)
                    5'h00:   buf_b <= wdata;
                    5'h10:   mon_p <= {wdata[6], 3'b110, wdata[2:0]};
                    5'h12:   sier  <= wdata[7] ? sier | wdata[6:0] : sier & ~wdata[6:0];
                    5'h13:   ier   <= wdata[7] ? ier | wdata[6:0] : ier & ~wdata[6:0];
                    default: ;
                endcase
        end

    // ---- The color table: written when all three bytes of an entry are there. While the boot menu is on the screen it
    //      fills with the grays the ROM expects after a reset ----
    reg  [23:0] colors [0:255];
    reg  [23:0] color;
    reg  [7:0]  entry, red, green, fill, index;
    reg  [1:0]  part;
    wire        put     = cs_color && we && addr[3:0] == 4'd4;
    assign      color_q = addr[3:0] == 4'd0 ? entry : 8'd0;
    always @(posedge clk) begin
        if (hold) colors[fill] <= fill == 8'd254 ? 24'hFFFFFF : {3{~fill}};
        else if (put && part == 2'd2) colors[entry] <= {red, green, wdata};
        color <= colors[index];
    end
    always @(posedge clk or negedge rst_n)
        if (!rst_n) begin entry <= 8'd0; red <= 8'd0; green <= 8'd0; fill <= 8'd0; part <= 2'd0; end
        else if (hold) begin fill <= fill + 8'd1; entry <= 8'd0; part <= 2'd0; end
        else if (cs_color && we && addr[3:0] == 4'd0) begin entry <= wdata; part <= 2'd0; end
        else if (put)
            case (part)
                2'd0:    begin red   <= wdata; part <= 2'd1; end
                2'd1:    begin green <= wdata; part <= 2'd2; end
                default: begin entry <= entry + 8'd1; part <= 2'd0; end
            endcase

    // ---- The picture ----
    reg  [31:0] words [0:511];
    reg  [31:0] next, cur;
    reg  [9:0]  wptr, rptr;
    reg  [16:0] to_fetch;
    reg  [5:0]  left;                    // pixels that are still in cur
    reg  [1:0]  depth;
    reg  [9:0]  pix_x_d;
    reg         show, start, ready;
    wire [9:0]  level     = wptr - rptr;
    wire        push      = vid_rvalid && vid_req;
    wire        mid       = pix_x != pix_x_d;                     // the middle of a pixel: the encoder takes it at its end
    wire        in_window = pix_x < 10'd640 && pix_y < 10'd480;
    wire        out       = mid && in_window && show;
    wire        take      = ready && !start && (left == 6'd0 || (out && left == 6'd1));

    always @(*)
        case (depth)
            2'd0:    index = {7'h7F, cur[31]};
            2'd1:    index = {6'h3F, cur[31:30]};
            2'd2:    index = {4'hF, cur[31:28]};
            default: index = cur[31:24];
        endcase

    always @(posedge clk) begin
        if (push) words[wptr[8:0]] <= vid_rdata;
        next <= words[rptr[8:0]];
    end

    always @(posedge clk or negedge rst_n)
        if (!rst_n) begin
            wptr <= 10'd0; rptr <= 10'd0; to_fetch <= 17'd0; left <= 6'd0; depth <= 2'd3; pix_x_d <= 10'd0; show <= 1'b0; start <= 1'b0; ready <= 1'b0; cur <= 32'd0;
            vid_req <= 1'b0; vid_urgent <= 1'b0; vid_word_addr <= 25'd0; {r, g, b} <= 24'd0;
        end else begin
            pix_x_d    <= pix_x;
            vid_urgent <= (pix_y < 10'd480 || pix_y == 10'd524) && level < 10'd256;
            ready      <= level != 10'd0 && !take;

            if (mid) {r, g, b} <= out && left != 6'd0 ? color : 24'd0;
            if (take) begin
                cur <= next; rptr <= rptr + 10'd1;
                left <= depth == 2'd0 ? 6'd32 : depth == 2'd1 ? 6'd16 : depth == 2'd2 ? 6'd8 : 6'd4;
            end else if (out && left != 6'd0) begin
                cur  <= depth == 2'd0 ? {cur[30:0], 1'd0} : depth == 2'd1 ? {cur[29:0], 2'd0} : depth == 2'd2 ? {cur[27:0], 4'd0} : {cur[23:0], 8'd0};
                left <= left - 6'd1;
            end

            if (push) wptr <= wptr + 10'd1;
            if (vid_req) begin
                if (vid_ack) begin vid_req <= 1'b0; vid_word_addr <= vid_word_addr + 25'd32; to_fetch <= to_fetch - 17'd32; end
            end else if (start) begin
                // The first line below the picture: the next one begins with what the registers say now
                start <= 1'b0; show <= !mon_p[6]; depth <= mon_p[2] ? 2'd3 : mon_p[1:0]; left <= 6'd0; wptr <= 10'd0; rptr <= 10'd0; ready <= 1'b0; vid_word_addr <= 25'd0;
                to_fetch <= mon_p[2] || mon_p[1:0] == 2'd3 ? 17'd76800 : mon_p[1:0] == 2'd2 ? 17'd38400 : mon_p[1:0] == 2'd1 ? 17'd19200 : 17'd9600;
            end else if (show && to_fetch != 17'd0 && level <= 10'd480) vid_req <= 1'b1;

            if (mid && pix_x == 10'd0 && pix_y == 10'd480) start <= 1'b1;
            if (hold) begin show <= 1'b0; start <= 1'b0; to_fetch <= 17'd0; end
        end
endmodule
