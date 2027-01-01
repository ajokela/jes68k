// ============================================================================
// JES-68K — graphics screen and keyboard/mouse queue at 0xFF00_A000
//
// Screen: 640x480 at 60 Hz, one 32-bit big-endian word 0x00RRGGBB per pixel,
// read straight from SDRAM. There is nothing to copy or to flush: what the CPU
// writes is on the screen within a frame (the MC68030's data cache writes
// through). Pixels arrive in bursts of 32 words and wait in a 1024-pixel buffer.
// While the buffer is at least half full, the CPU and the other users of memory go first; below
// that the screen does. With the screen switched off HDMI shows the text console.
//
// Input: the RP2350B turns USB and Bluetooth keyboards and mice into events of
// one word each: {type[3:0], code[11:0], value[15:0]}, numbered as Linux does it
// (type 1 = key/button, 2 = relative movement, 0 = end of one report). Movement may
// fill only three quarters of the queue: a program that is busy for a while loses
// some movement, but never the release of a key or a button.
//
// Registers (32-bit access only, big-endian):
//   0x00 R   "JFB1"
//   0x04 RW  bit 0: 1 = graphics, 0 = text console
//   0x08 RW  physical address of the picture, a multiple of 128; used from the next frame on
//   0x0C R   {width[15:0], height[15:0]}
//   0x10 R   {frame counter[15:0], 14'd0, underflow, vertical blank}; write bit 1 = 1 to clear underflow
//   0x20 R   "JIN1"
//   0x24 R   {overflow, number of waiting events[30:0]}; any write empties the queue
//   0x28 R   oldest event, 0xFFFFFFFF if there is none; any write removes it
// ============================================================================
`timescale 1ns/1ps

module jes68k_video_input #(
    parameter integer H_ACTIVE = 640,
    parameter integer V_ACTIVE = 480,
    parameter integer V_TOTAL  = 525
) (
    input  wire        clk_50m,
    input  wire        rst_n,
    input  wire        dev_rst,          // CPU held or reset: text screen, empty queue

    input  wire        reg_cs,
    input  wire        reg_we,
    input  wire [8:0]  reg_addr,
    input  wire [3:0]  reg_be,
    input  wire [31:0] reg_wdata,
    output reg  [31:0] reg_rdata,

    input  wire        evt_valid,
    input  wire [31:0] evt_data,

    input  wire [9:0]  pix_x,            // from the 25 MHz side, phase-locked to clk_50m
    input  wire [9:0]  pix_y,
    output reg         fb_active,
    output reg  [7:0]  fb_r,
    output reg  [7:0]  fb_g,
    output reg  [7:0]  fb_b,

    output reg         vid_req,
    output reg         vid_urgent,
    output reg  [24:0] vid_word_addr,
    input  wire        vid_rvalid,       // qualified below: only our own burst counts
    input  wire        vid_ack,
    input  wire [31:0] vid_rdata
);
    localparam [31:0] FRAME_WORDS = H_ACTIVE * V_ACTIVE;

    wire reg_write = reg_cs && reg_we && (reg_be == 4'b1111);

    // ------------------------------------------------------------------ screen
    reg         enable, underflow, start_pending;
    reg  [26:7] base;
    reg  [15:0] frame_cnt;
    reg  [19:0] words_left;
    reg  [9:0]  pix_x_d;
    reg         vblank, near_active;

    reg  [23:0] buf_mem [0:1023];
    reg  [23:0] buf_q;
    reg  [10:0] wptr, rptr;
    wire [10:0] level = wptr - rptr;

    // pix_x has just changed: this edge lies in the middle of pixel (pix_x, pix_y), the encoder
    // samples at its end
    wire mid       = (pix_x != pix_x_d);
    wire in_window = (pix_x < H_ACTIVE[9:0]) && (pix_y < V_ACTIVE[9:0]);
    wire new_frame = mid && (pix_x == 10'd0) && (pix_y == V_ACTIVE[9:0]);
    wire push      = vid_rvalid && vid_req;

    always @(posedge clk_50m) begin
        if (push) buf_mem[wptr[9:0]] <= vid_rdata[23:0];
        buf_q <= buf_mem[rptr[9:0]];
    end

    always @(posedge clk_50m or negedge rst_n) begin
        if (!rst_n) begin
            enable        <= 1'b0;
            base          <= 20'd0;
            underflow     <= 1'b0;
            start_pending <= 1'b0;
            frame_cnt     <= 16'd0;
            words_left    <= 20'd0;
            pix_x_d       <= 10'd0;
            vblank        <= 1'b0;
            near_active   <= 1'b0;
            wptr          <= 11'd0;
            rptr          <= 11'd0;
            fb_active     <= 1'b0;
            {fb_r, fb_g, fb_b} <= 24'd0;
            vid_req       <= 1'b0;
            vid_urgent    <= 1'b0;
            vid_word_addr <= 25'd0;
        end else begin
            pix_x_d     <= pix_x;
            vblank      <= (pix_y >= V_ACTIVE[9:0]);
            near_active <= (pix_y < V_ACTIVE[9:0]) || (pix_y == V_TOTAL[9:0] - 10'd1);
            vid_urgent  <= near_active && (level < 11'd512);

            if (reg_write && reg_addr == 9'h004) enable <= reg_wdata[0];
            if (reg_write && reg_addr == 9'h008) base   <= reg_wdata[26:7];
            if (reg_write && reg_addr == 9'h010 && reg_wdata[1]) underflow <= 1'b0;

            // One pixel out
            if (mid) begin
                {fb_r, fb_g, fb_b} <= 24'd0;
                if (in_window && fb_active) begin
                    if (level != 11'd0) begin
                        {fb_r, fb_g, fb_b} <= buf_q;
                        rptr <= rptr + 11'd1;
                    end else begin
                        underflow <= 1'b1;
                    end
                end
            end

            // 32 pixels in
            if (push) wptr <= wptr + 11'd1;
            if (vid_req) begin
                if (vid_ack) begin
                    vid_req       <= 1'b0;
                    vid_word_addr <= vid_word_addr + 25'd32;
                    words_left    <= words_left - 20'd32;
                end
            end else if (start_pending) begin
                // The first line below the picture: start over with whatever base is set now
                start_pending <= 1'b0;
                fb_active     <= enable && !dev_rst;
                vid_word_addr <= {base, 5'd0};
                words_left    <= FRAME_WORDS[19:0];
                wptr          <= 11'd0;
                rptr          <= 11'd0;
            end else if (fb_active && words_left != 20'd0 && level <= 11'd992) begin
                vid_req <= 1'b1;
            end

            if (new_frame) begin
                start_pending <= 1'b1;
                frame_cnt     <= frame_cnt + 16'd1;
            end

            if (dev_rst) begin
                enable    <= 1'b0;
                fb_active <= 1'b0;
                underflow <= 1'b0;
            end
        end
    end

    // ------------------------------------------------------------------- input
    reg  [31:0] evt_mem [0:511];
    reg  [31:0] evt_q;
    reg  [8:0]  evt_w, evt_r;
    reg         evt_lost, report_open;    // report_open: something was kept since the last end mark
    wire [8:0]  evt_cnt  = evt_w - evt_r;
    wire        evt_full = (evt_cnt == 9'd511);
    wire        evt_keep = evt_valid && ((evt_data[31:28] == 4'd2) ? (evt_cnt < 9'd384) :
                                         (evt_data[31:28] == 4'd0) ? report_open : 1'b1);

    always @(posedge clk_50m) begin
        if (evt_keep && !evt_full) evt_mem[evt_w] <= evt_data;
        evt_q <= evt_mem[evt_r];
    end

    always @(posedge clk_50m or negedge rst_n) begin
        if (!rst_n) begin
            evt_w    <= 9'd0;
            evt_r    <= 9'd0;
            evt_lost <= 1'b0;
            report_open <= 1'b0;
        end else if (dev_rst || (reg_write && reg_addr == 9'h024)) begin
            evt_r    <= evt_w;
            evt_lost <= 1'b0;
            report_open <= 1'b0;
        end else begin
            if (evt_keep) begin
                report_open <= (evt_data[31:28] != 4'd0);
                if (evt_full) evt_lost <= 1'b1;
                else          evt_w    <= evt_w + 9'd1;
            end
            if (reg_write && reg_addr == 9'h028 && evt_cnt != 9'd0) evt_r <= evt_r + 9'd1;
        end
    end

    // --------------------------------------------------------------- registers
    always @(*) begin
        case (reg_addr)
            9'h000:  reg_rdata = "JFB1";
            9'h004:  reg_rdata = {31'd0, enable};
            9'h008:  reg_rdata = {5'd0, base, 7'd0};
            9'h00C:  reg_rdata = {H_ACTIVE[15:0], V_ACTIVE[15:0]};
            9'h010:  reg_rdata = {frame_cnt, 14'd0, underflow, vblank};
            9'h020:  reg_rdata = "JIN1";
            9'h024:  reg_rdata = {evt_lost, 22'd0, evt_cnt};
            9'h028:  reg_rdata = (evt_cnt == 9'd0) ? 32'hFFFF_FFFF : evt_q;
            default: reg_rdata = 32'd0;
        endcase
    end
endmodule
