// ============================================================================
// JES-68K, TI calculators: the display
//
// The display keeps its own copy of what is written to the 4 KB window of RAM
// that the calculator has chosen. About 85 times a second it shows that copy.
// Software makes gray by changing the picture each time; here the last three
// pictures are added up, which gives four shades without flicker.
//
// On the screen: 160x100 dots three times as large, or 240x128 twice as large, in
// a frame with the calculator's name (as emulator/src/jes68k_ti68k.c draws it).
// ============================================================================
`timescale 1ns/1ps

module jes68k_ti_lcd (
    input  wire        clk,              // 50 MHz
    input  wire        rst_n,
    input  wire        small_one,        // TI-89 and TI-89 Titanium
    input  wire [2:0]  name,

    input  wire [3:0]  we,               // the CPU's writes to the window
    input  wire [9:0]  ad,
    input  wire [31:0] wd,
    input  wire        take,             // show what is there now
    input  wire        on,

    input  wire [9:0]  pix_x,            // 0..799, two clocks each
    input  wire [9:0]  pix_y,
    output wire [7:0]  vid_r,
    output wire [7:0]  vid_g,
    output wire [7:0]  vid_b
);
    // ------------------------------------------------------------------------
    // The copy, and the last three pictures
    // ------------------------------------------------------------------------
    reg         busy, blank, clearing;
    reg  [9:0]  c_ad, h_ad;
    reg         h_we;
    reg  [1:0]  slot;
    wire [31:0] copy;
    genvar g;
    generate for (g = 0; g < 4; g = g + 1) begin : lane
        jes68k_tdpram8 #(.AW(10)) u_mem (.clk(clk),
            .a_ad(clearing ? c_ad : ad), .a_we(clearing || we[g]), .a_wd(clearing ? 8'd0 : wd[g*8 +: 8]), .a_rd(),
            .b_ad(c_ad), .b_we(1'b0), .b_wd(8'd0), .b_rd(copy[g*8 +: 8]));
    end endgenerate

    always @(posedge clk or negedge rst_n)
        if (!rst_n) begin
            busy <= 1'b1; blank <= 1'b1; clearing <= 1'b1; c_ad <= 10'd0; h_ad <= 10'd0; h_we <= 1'b0; slot <= 2'd0;
        end else begin
            h_we <= busy; h_ad <= c_ad;                          // one clock behind the reading
            if (busy) begin
                c_ad <= c_ad + 10'd1;
                if (c_ad == 10'h3FF) begin
                    busy <= 1'b0; clearing <= 1'b0;
                    if (!clearing) slot <= (slot == 2'd2) ? 2'd0 : slot + 2'd1;
                end
            end else if (take && !h_we) begin
                busy <= 1'b1; blank <= !on;
            end
        end
    reg  [1:0]  h_slot;
    reg         h_all;
    always @(posedge clk) begin h_slot <= slot; h_all <= clearing; end

    // ------------------------------------------------------------------------
    // Where the beam is
    // ------------------------------------------------------------------------
    wire [9:0]  top    = small_one ? 10'd86 : 10'd108;
    wire [9:0]  height = small_one ? 10'd300 : 10'd256;
    reg  [1:0]  part;
    reg  [11:0] row_ad;                                          // 30 bytes a row
    reg  [9:0]  y_q;
    always @(posedge clk) begin
        y_q <= pix_y;
        if (pix_y != y_q) begin
            if (pix_y == top) begin part <= 2'd0; row_ad <= 12'd0; end
            else if (part == (small_one ? 2'd2 : 2'd1)) begin part <= 2'd0; row_ad <= row_ad + 12'd30; end
            else part <= part + 2'd1;
        end
    end
    wire [9:0]  sx     = pix_x - 10'd80;
    wire [9:0]  sy     = pix_y - top;
    wire        in_lcd = (sx < 10'd480) && (sy < height);
    wire [17:0] third  = {8'd0, sx} * 18'd171;                   // / 512 = a third, exact up to 511
    wire [7:0]  col    = small_one ? third[16:9] : sx[8:1];
    wire [11:0] b_ad   = row_ad + {7'd0, col[7:3]};

    reg  [2:0]  x_q;
    reg  [1:0]  b_q;
    wire [2:0]  bits;
    generate for (g = 0; g < 3; g = g + 1) begin : past
        (* no_rw_check *) reg [31:0] mem [0:1023];
        reg  [31:0] q;
        always @(posedge clk) if (h_we && (h_all || h_slot == g)) mem[h_ad] <= (h_all || blank) ? 32'd0 : copy;
        always @(posedge clk) q <= mem[b_ad[11:2]];
        assign bits[g] = q[5'd31 - {b_q, x_q}];
    end endgenerate
    wire [1:0]  shade = {1'b0, bits[0]} + {1'b0, bits[1]} + {1'b0, bits[2]};

    // ------------------------------------------------------------------------
    // Frame and names
    // ------------------------------------------------------------------------
    wire [9:0]  fx = pix_x - 10'd60;
    wire [9:0]  fy = pix_y - (top - 10'd28);
    wire [9:0]  tx = pix_x - 10'd72;                             // text starts 8 pixels left of the display, 19 lines above it
    wire [9:0]  ty = pix_y - (top - 10'd19);
    wire [7:0]  glyph;
    jes68k_ti_label_rom u_label (.clk(clk), .ad({name, ty[2:0], tx[8:3]}), .q(glyph));
    reg         in_q, frame_q, line_q, text_q, cpu_q, shown_q;
    reg  [2:0]  t_q;
    always @(posedge clk) begin
        x_q <= col[2:0]; b_q <= b_ad[1:0]; in_q <= in_lcd; t_q <= tx[2:0];
        frame_q <= (fx < 10'd520) && (fy < height + 10'd50); line_q <= (fy < 10'd2);
        text_q  <= (tx < 10'd496) && (ty < 10'd8);           cpu_q  <= (tx >= 10'd376);
        shown_q <= (pix_x < 10'd640) && (pix_y < 10'd480);
    end
    wire dot = text_q && glyph[3'd7 - t_q];

    reg  [23:0] c;
    always @*
        if (!shown_q)                    c = 24'h000000;
        else if (in_q) case (shade)
            2'd0: c = 24'hC4D1B6;  2'd1: c = 24'h94A488;  2'd2: c = 24'h586850;  default: c = 24'h1A2418;
        endcase
        else if (frame_q && dot)         c = cpu_q ? 24'h3B95D9 : 24'hCCD5D8;
        else if (frame_q)                c = line_q ? 24'h3B95D9 : 24'h18191B;
        else                             c = 24'h222428;
    assign {vid_r, vid_g, vid_b} = c;
endmodule
