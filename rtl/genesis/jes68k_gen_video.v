// ============================================================================
// JES-68K, Sega Genesis: picture timing and colors on the 640x480 screen
//
// One line of the game lasts two lines of the screen (64 us), so a picture has
// 262 lines at 59.5 Hz. Game line N appears on screen lines 16+2N and 17+2N; it
// is drawn during the two before.
// ============================================================================
`timescale 1ns/1ps

module jes68k_gen_video (
    input  wire        clk,             // 50 MHz
    input  wire        rst_n,
    input  wire [9:0]  pix_x,           // 0..799, counts at 25 MHz
    input  wire [9:0]  pix_y,           // 0..524
    input  wire        h40,

    output reg         line_start,
    output reg  [8:0]  line_no,
    output reg         hblank_start,
    output reg         hblank,
    output wire [7:0]  hcnt,

    output wire [8:0]  px_x,
    output wire        px_buf,
    input  wire [10:0] px_out,          // one clock after px_x
    input  wire [1:0]  buf_h40,
    input  wire [10:0] backdrop,
    output wire [7:0]  vid_r,
    output wire [7:0]  vid_g,
    output wire [7:0]  vid_b
);
    // Line 0 starts two screen lines before it is shown
    wire [9:0] y0   = (pix_y >= 10'd14) ? pix_y - 10'd14 : pix_y + 10'd511;
    reg  [9:0] x_q;
    reg  [16:0] h_phase;                // counter position in 1/256
    wire [7:0] h_pos = h_phase[15:8];
    // 420 (or 342) pixels a line, counted in twos; 1600 pixel clocks
    wire [16:0] h_step = h40 ? 17'd17 : 17'd14;     // per 50 MHz clock: 210*256/3200 = 16.8, 171*256/3200 = 13.7
    wire [7:0] h_max  = h40 ? 8'd209 : 8'd170;
    assign hcnt = h40 ? (h_pos <= 8'hB6 ? h_pos : h_pos + 8'h2D) : (h_pos <= 8'h93 ? h_pos : h_pos + 8'h55);
    always @(posedge clk or negedge rst_n)
        if (!rst_n) begin
            x_q <= 10'd0; line_start <= 1'b0; line_no <= 9'd0; hblank_start <= 1'b0; hblank <= 1'b0; h_phase <= 17'd0;
        end else begin
            x_q          <= pix_x;
            line_start   <= 1'b0;
            hblank_start <= 1'b0;
            if (h_pos < h_max) h_phase <= h_phase + h_step;
            if (pix_x == 10'd0 && x_q != 10'd0 && !y0[0] && y0 < 10'd524) begin
                line_start <= 1'b1; line_no <= y0[9:1]; h_phase <= 17'd0; hblank <= 1'b0;
            end
            if (pix_x == 10'd480 && x_q != 10'd480 && y0[0]) begin       // four fifths of the line are over
                hblank_start <= 1'b1; hblank <= 1'b1;
            end
        end

    // What the beam shows: two screen pixels for each of the game's
    wire [9:0] sy     = pix_y - 10'd16;
    wire       in_y   = (pix_y >= 10'd16) && (sy < 10'd448);
    assign     px_buf = sy[1];
    wire       wide   = buf_h40[px_buf];
    wire [9:0] sx     = wide ? pix_x : pix_x - 10'd64;
    wire       in_x   = wide ? (pix_x < 10'd640) : (pix_x >= 10'd64 && sx < 10'd512);
    assign     px_x   = sx[9:1];
    reg        in_q;
    always @(posedge clk) in_q <= in_x && in_y;

    wire [10:0] c = in_q ? px_out : backdrop;
    function [7:0] level(input [2:0] v, input [1:0] shade);
        reg [7:0] f;
        begin
            case (v)
                3'd0: f = 8'd0;   3'd1: f = 8'd36;  3'd2: f = 8'd73;  3'd3: f = 8'd109;
                3'd4: f = 8'd146; 3'd5: f = 8'd182; 3'd6: f = 8'd219; default: f = 8'd255;
            endcase
            level = (shade == 2'd0) ? {1'b0, f[7:1]} : (shade == 2'd2) ? {1'b1, f[7:1]} : f;
        end
    endfunction
    wire shown = (pix_x < 10'd640) && (pix_y < 10'd480);
    assign vid_r = shown ? level(c[2:0], c[10:9]) : 8'd0;
    assign vid_g = shown ? level(c[5:3], c[10:9]) : 8'd0;
    assign vid_b = shown ? level(c[8:6], c[10:9]) : 8'd0;
endmodule
