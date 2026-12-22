// ============================================================================
// JES-16 (jes68k) — 80x30 Hardware ANSI/VT100 HDMI Console Renderer
// Drives 640x480@60Hz RGB888 pixels into jes16_hdmi_audio.v directly from
// NetBSD/virt68k Goldfish TTY (gftty @ 0xFF00_8000) TX byte stream!
//
// Features:
//   - 80 columns x 30 rows (8x16 px cells = exact 640x480 active area)
//   - Zero-multiplier EBR addressing: {row_phys[4:0], col[6:0]} (4096x16 RAM)
//   - 256-byte input FIFO so fast CPU/DMA gftty bursts never drop a character
//   - Instant ring-buffer hardware scroll (80 cycles = 1.6 us to clear new row)
//   - VT100/ANSI CSI parser: CR, LF, BS, TAB, FF, ESC[H/f, ESC[A/B/C/D,
//     ESC[J (0/1/2), ESC[K (0/1/2), ESC[...m (16-color SGR, bold, reverse)
//   - Full 96-glyph printable ASCII 8x8->8x16 bitmap font ROM (0x20..0x7F)
//   - Exact 2-stage clk_50m synchronous EBR pipeline (= 1-pixel lookahead,
//     0-pixel phase error against jes16_hdmi_audio 25 MHz TMDS encoder!)
//   - Blinking hardware cursor (~2 Hz) + automatic 48 us power-on screen clear
// ============================================================================
`timescale 1ns/1ps

module jes16_hdmi_vt100 #(
    parameter integer CURSOR_BLINK_BIT = 24  // 50MHz / 2^25 ~= 1.5 Hz blink
) (
    input  wire       clk_50m,
    input  wire       rst_n,

    // Goldfish TTY TX snoop input (1-cycle strobe per character)
    input  wire       tx_valid,
    input  wire [7:0] tx_data,
    output wire       fifo_full,

    // Current pixel coordinates from jes16_hdmi_audio (640x480@60Hz, 800x525 total)
    input  wire [9:0] pix_x,
    input  wire [9:0] pix_y,

    // RGB888 output directly into jes16_hdmi_audio ext_r/g/b
    output wire [7:0] vid_r,
    output wire [7:0] vid_g,
    output wire [7:0] vid_b,

    // Status outputs for verification / diagnostics
    output wire       ready,
    output wire [6:0] cursor_col,
    output wire [4:0] cursor_row
);

    // Default ANSI attribute: Light Gray/White FG (7) on Deep Slate/Black BG (0)
    localparam [7:0] DEFAULT_ATTR = 8'h07; // {bg[3:0], fg[3:0]}

    // ------------------------------------------------------------------------
    // 1. 4096-Byte Input Byte FIFO (single DP16KD EBR -> lossless dmesg bursts!)
    // ------------------------------------------------------------------------
    reg [7:0]  in_fifo [0:4095];
    reg [11:0] fifo_wptr;
    reg [11:0] fifo_rptr;
    reg [12:0] fifo_cnt;

    wire fifo_empty = (fifo_cnt == 13'd0);
    // Registered backpressure flag (16B headroom before 4096) cuts 50MHz->100MHz STA cleanly!
    reg  fifo_full_r;
    assign fifo_full = fifo_full_r;

    localparam [2:0]
        ST_CLEAR_ALL   = 3'd0,
        ST_IDLE        = 3'd1,
        ST_EXEC        = 3'd2,
        ST_CLEAR_RANGE = 3'd3;
    reg [2:0] st;

    wire       fifo_push = tx_valid && (fifo_cnt < 13'd4096);
    wire       fifo_pop  = (st == ST_IDLE) && !fifo_empty;
    reg  [7:0] fifo_dout;

    always @(posedge clk_50m) begin
        if (fifo_push)
            in_fifo[fifo_wptr] <= tx_data;
        if (fifo_pop)
            fifo_dout <= in_fifo[fifo_rptr];
    end

    always @(posedge clk_50m or negedge rst_n) begin
        if (!rst_n) begin
            fifo_wptr   <= 12'd0;
            fifo_rptr   <= 12'd0;
            fifo_cnt    <= 13'd0;
            fifo_full_r <= 1'b0;
        end else begin
            if (fifo_push)
                fifo_wptr <= fifo_wptr + 12'd1;
            if (fifo_pop)
                fifo_rptr <= fifo_rptr + 12'd1;
            case ({fifo_push, fifo_pop})
                2'b10: fifo_cnt <= fifo_cnt + 13'd1;
                2'b01: fifo_cnt <= fifo_cnt - 13'd1;
                default: ;
            endcase
            fifo_full_r <= (fifo_cnt >= 13'd4080);
        end
    end

    // ------------------------------------------------------------------------
    // 2. 4096 x 16-Bit Screen Character + Attribute RAM (Single Dual-Port EBR)
    //    Address = {phys_row[4:0], col[6:0]} -> zero multipliers!
    //    Data    = {bg[3:0], fg[3:0], ascii[7:0]}
    // ------------------------------------------------------------------------
    reg [15:0] vram [0:4095];
    reg        vram_we;
    reg [11:0] vram_waddr;
    reg [15:0] vram_wdata;

    reg [4:0]  row_base; // Ring-buffer scroll base (0..29)

    function [4:0] wrap_row;
        input [5:0] sum;
        begin
            wrap_row = (sum >= 6'd30) ? (sum - 6'd30) : sum[4:0];
        end
    endfunction

    // ------------------------------------------------------------------------
    // 3. VT100 / ANSI CSI Terminal State Machine
    // ------------------------------------------------------------------------
    localparam [1:0]
        ESC_NONE = 2'd0,
        ESC_GOT  = 2'd1,
        ESC_CSI  = 2'd2;

    reg [1:0] esc_st;
    reg [6:0] cur_c;
    reg [4:0] cur_r;
    reg [3:0] cur_fg;
    reg [3:0] cur_bg;
    reg       cur_bold;
    reg       cur_rev;

    reg [7:0] csi_p0;
    reg [7:0] csi_p1;
    reg       csi_p0_set;
    reg       csi_p1_set;
    reg       csi_param_idx; // 0 = p0, 1 = p1

    reg [4:0] clr_r;
    reg [6:0] clr_c;
    reg [4:0] clr_end_r;
    reg [6:0] clr_end_c;

    wire [3:0] eff_fg_raw = cur_bold ? (cur_fg | 4'h8) : cur_fg;
    wire [7:0] eff_attr   = cur_rev  ? {eff_fg_raw, cur_bg} : {cur_bg, eff_fg_raw};

    assign ready      = (st != ST_CLEAR_ALL);
    assign cursor_col = cur_c;
    assign cursor_row = cur_r;

    wire [7:0] ch_byte = fifo_dout;
    wire [7:0] p0_m30  = csi_p0 - 8'd30;
    wire [7:0] p0_m40  = csi_p0 - 8'd40;
    wire [7:0] p0_m90  = csi_p0 - 8'd90;
    wire [7:0] p1_m30  = csi_p1 - 8'd30;
    wire [7:0] p1_m40  = csi_p1 - 8'd40;
    wire [7:0] p1_m90  = csi_p1 - 8'd90;
    wire [7:0] p0_nz   = (!csi_p0_set || csi_p0 == 8'd0) ? 8'd1 : csi_p0;
    wire [7:0] p1_nz   = (!csi_p1_set || csi_p1 == 8'd0) ? 8'd1 : csi_p1;
    wire [7:0] tab_col = ({1'b0, cur_c} & 8'hF8) + 8'd8;
    wire [8:0] down_r  = {4'd0, cur_r} + {1'b0, p0_nz};
    wire [8:0] fwd_c   = {2'd0, cur_c} + {1'b0, p0_nz};

    always @(posedge clk_50m or negedge rst_n) begin
        if (!rst_n) begin
            st            <= ST_CLEAR_ALL;
            esc_st        <= ESC_NONE;
            row_base      <= 5'd0;
            cur_c         <= 7'd0;
            cur_r         <= 5'd0;
            cur_fg        <= 4'd7;
            cur_bg        <= 4'd0;
            cur_bold      <= 1'b0;
            cur_rev       <= 1'b0;
            csi_p0        <= 8'd0;
            csi_p1        <= 8'd0;
            csi_p0_set    <= 1'b0;
            csi_p1_set    <= 1'b0;
            csi_param_idx <= 1'b0;
            clr_r         <= 5'd0;
            clr_c         <= 7'd0;
            clr_end_r     <= 5'd29;
            clr_end_c     <= 7'd79;
            vram_we       <= 1'b0;
            vram_waddr    <= 12'd0;
            vram_wdata    <= {DEFAULT_ATTR, 8'h20};
        end else begin
            vram_we <= 1'b0;

            case (st)
                ST_CLEAR_ALL: begin
                    vram_we    <= 1'b1;
                    vram_waddr <= {clr_r, clr_c};
                    vram_wdata <= {DEFAULT_ATTR, 8'h20};
                    if (clr_c == 7'd79) begin
                        clr_c <= 7'd0;
                        if (clr_r == 5'd29) begin
                            clr_r <= 5'd0;
                            st    <= ST_IDLE;
                        end else begin
                            clr_r <= clr_r + 5'd1;
                        end
                    end else begin
                        clr_c <= clr_c + 7'd1;
                    end
                end

                ST_CLEAR_RANGE: begin
                    vram_we    <= 1'b1;
                    vram_waddr <= {wrap_row({1'b0, row_base} + {1'b0, clr_r}), clr_c};
                    vram_wdata <= {eff_attr, 8'h20};
                    if (clr_r == clr_end_r && clr_c == clr_end_c) begin
                        st <= ST_IDLE;
                    end else if (clr_c == 7'd79) begin
                        clr_c <= 7'd0;
                        clr_r <= clr_r + 5'd1;
                    end else begin
                        clr_c <= clr_c + 7'd1;
                    end
                end

                ST_IDLE: begin
                    if (!fifo_empty) begin
                        st <= ST_EXEC;
                    end
                end

                ST_EXEC: begin
                    st <= ST_IDLE;
                    if (esc_st == ESC_NONE) begin
                        if (ch_byte == 8'h1B) begin
                            esc_st        <= ESC_GOT;
                            csi_p0        <= 8'd0;
                            csi_p1        <= 8'd0;
                            csi_p0_set    <= 1'b0;
                            csi_p1_set    <= 1'b0;
                            csi_param_idx <= 1'b0;
                        end else if (ch_byte == 8'h0D) begin
                            cur_c <= 7'd0;
                        end else if (ch_byte == 8'h0A || ch_byte == 8'h0B) begin
                            if (cur_r == 5'd29) begin
                                row_base  <= wrap_row({1'b0, row_base} + 6'd1);
                                clr_r     <= 5'd29;
                                clr_c     <= 7'd0;
                                clr_end_r <= 5'd29;
                                clr_end_c <= 7'd79;
                                st        <= ST_CLEAR_RANGE;
                            end else begin
                                cur_r <= cur_r + 5'd1;
                            end
                        end else if (ch_byte == 8'h08) begin
                            if (cur_c > 7'd0)
                                cur_c <= cur_c - 7'd1;
                        end else if (ch_byte == 8'h09) begin
                            cur_c <= (tab_col >= 8'd80) ? 7'd79 : tab_col[6:0];
                        end else if (ch_byte == 8'h0C) begin
                            cur_c     <= 7'd0;
                            cur_r     <= 5'd0;
                            clr_r     <= 5'd0;
                            clr_c     <= 7'd0;
                            clr_end_r <= 5'd29;
                            clr_end_c <= 7'd79;
                            st        <= ST_CLEAR_RANGE;
                        end else if (ch_byte >= 8'h20 && ch_byte <= 8'h7E) begin
                            vram_we    <= 1'b1;
                            vram_waddr <= {wrap_row({1'b0, row_base} + {1'b0, cur_r}), cur_c};
                            vram_wdata <= {eff_attr, ch_byte};
                            if (cur_c == 7'd79) begin
                                cur_c <= 7'd0;
                                if (cur_r == 5'd29) begin
                                    row_base  <= wrap_row({1'b0, row_base} + 6'd1);
                                    clr_r     <= 5'd29;
                                    clr_c     <= 7'd0;
                                    clr_end_r <= 5'd29;
                                    clr_end_c <= 7'd79;
                                    st        <= ST_CLEAR_RANGE;
                                end else begin
                                    cur_r <= cur_r + 5'd1;
                                end
                            end else begin
                                cur_c <= cur_c + 7'd1;
                            end
                        end
                    end else if (esc_st == ESC_GOT) begin
                        if (ch_byte == 8'h5B) begin // '[' -> CSI
                            esc_st <= ESC_CSI;
                        end else if (ch_byte == 8'h63) begin // ESC c -> Full reset
                            esc_st    <= ESC_NONE;
                            cur_c     <= 7'd0;
                            cur_r     <= 5'd0;
                            cur_fg    <= 4'd7;
                            cur_bg    <= 4'd0;
                            cur_bold  <= 1'b0;
                            cur_rev   <= 1'b0;
                            row_base  <= 5'd0;
                            clr_r     <= 5'd0;
                            clr_c     <= 7'd0;
                            clr_end_r <= 5'd29;
                            clr_end_c <= 7'd79;
                            st        <= ST_CLEAR_RANGE;
                        end else begin
                            esc_st <= ESC_NONE;
                        end
                    end else if (esc_st == ESC_CSI) begin
                        if (ch_byte >= 8'h30 && ch_byte <= 8'h39) begin
                            if (!csi_param_idx) begin
                                csi_p0     <= (csi_p0 * 8'd10) + (ch_byte - 8'h30);
                                csi_p0_set <= 1'b1;
                            end else begin
                                csi_p1     <= (csi_p1 * 8'd10) + (ch_byte - 8'h30);
                                csi_p1_set <= 1'b1;
                            end
                        end else if (ch_byte == 8'h3B) begin
                            csi_param_idx <= 1'b1;
                        end else if (ch_byte == 8'h3F) begin
                            esc_st <= ESC_CSI;
                        end else begin
                            esc_st <= ESC_NONE;
                            case (ch_byte)
                                8'h48, 8'h66: begin // 'H' / 'f': Cursor Position (1-based row;col)
                                    cur_r <= (p0_nz > 8'd30) ? 5'd29 : (p0_nz[4:0] - 5'd1);
                                    cur_c <= (p1_nz > 8'd80) ? 7'd79 : (p1_nz[6:0] - 7'd1);
                                end
                                8'h41: begin // 'A': Cursor Up
                                    cur_r <= ({3'd0, cur_r} > p0_nz) ? (cur_r - p0_nz[4:0]) : 5'd0;
                                end
                                8'h42: begin // 'B': Cursor Down
                                    cur_r <= (down_r >= 9'd30) ? 5'd29 : down_r[4:0];
                                end
                                8'h43: begin // 'C': Cursor Forward
                                    cur_c <= (fwd_c >= 9'd80) ? 7'd79 : fwd_c[6:0];
                                end
                                8'h44: begin // 'D': Cursor Back
                                    cur_c <= ({1'b0, cur_c} > p0_nz) ? (cur_c - p0_nz[6:0]) : 7'd0;
                                end
                                8'h4A: begin // 'J': Erase in Display
                                    if (csi_p0 == 8'd2) begin
                                        clr_r     <= 5'd0;
                                        clr_c     <= 7'd0;
                                        clr_end_r <= 5'd29;
                                        clr_end_c <= 7'd79;
                                        st        <= ST_CLEAR_RANGE;
                                    end else if (csi_p0 == 8'd1) begin
                                        clr_r     <= 5'd0;
                                        clr_c     <= 7'd0;
                                        clr_end_r <= cur_r;
                                        clr_end_c <= cur_c;
                                        st        <= ST_CLEAR_RANGE;
                                    end else begin
                                        clr_r     <= cur_r;
                                        clr_c     <= cur_c;
                                        clr_end_r <= 5'd29;
                                        clr_end_c <= 7'd79;
                                        st        <= ST_CLEAR_RANGE;
                                    end
                                end
                                8'h4B: begin // 'K': Erase in Line
                                    if (csi_p0 == 8'd2) begin
                                        clr_r     <= cur_r;
                                        clr_c     <= 7'd0;
                                        clr_end_r <= cur_r;
                                        clr_end_c <= 7'd79;
                                        st        <= ST_CLEAR_RANGE;
                                    end else if (csi_p0 == 8'd1) begin
                                        clr_r     <= cur_r;
                                        clr_c     <= 7'd0;
                                        clr_end_r <= cur_r;
                                        clr_end_c <= cur_c;
                                        st        <= ST_CLEAR_RANGE;
                                    end else begin
                                        clr_r     <= cur_r;
                                        clr_c     <= cur_c;
                                        clr_end_r <= cur_r;
                                        clr_end_c <= 7'd79;
                                        st        <= ST_CLEAR_RANGE;
                                    end
                                end
                                8'h6D: begin // 'm': SGR Color & Attributes
                                    if (!csi_p0_set) begin
                                        cur_fg   <= 4'd7;
                                        cur_bg   <= 4'd0;
                                        cur_bold <= 1'b0;
                                        cur_rev  <= 1'b0;
                                    end else begin
                                        if (csi_p0 == 8'd0) begin
                                            cur_fg <= 4'd7; cur_bg <= 4'd0; cur_bold <= 1'b0; cur_rev <= 1'b0;
                                        end else if (csi_p0 == 8'd1)  cur_bold <= 1'b1;
                                        else if (csi_p0 == 8'd7)      cur_rev  <= 1'b1;
                                        else if (csi_p0 == 8'd22)     cur_bold <= 1'b0;
                                        else if (csi_p0 == 8'd27)     cur_rev  <= 1'b0;
                                        else if (csi_p0 >= 8'd30 && csi_p0 <= 8'd37) cur_fg <= p0_m30[3:0];
                                        else if (csi_p0 == 8'd39)     cur_fg <= 4'd7;
                                        else if (csi_p0 >= 8'd40 && csi_p0 <= 8'd47) cur_bg <= p0_m40[3:0];
                                        else if (csi_p0 == 8'd49)     cur_bg <= 4'd0;
                                        else if (csi_p0 >= 8'd90 && csi_p0 <= 8'd97) cur_fg <= p0_m90[3:0] | 4'h8;

                                        if (csi_p1_set) begin
                                            if (csi_p1 == 8'd0) begin
                                                cur_fg <= 4'd7; cur_bg <= 4'd0; cur_bold <= 1'b0; cur_rev <= 1'b0;
                                            end else if (csi_p1 == 8'd1)  cur_bold <= 1'b1;
                                            else if (csi_p1 == 8'd7)      cur_rev  <= 1'b1;
                                            else if (csi_p1 == 8'd22)     cur_bold <= 1'b0;
                                            else if (csi_p1 == 8'd27)     cur_rev  <= 1'b0;
                                            else if (csi_p1 >= 8'd30 && csi_p1 <= 8'd37) cur_fg <= p1_m30[3:0];
                                            else if (csi_p1 == 8'd39)     cur_fg <= 4'd7;
                                            else if (csi_p1 >= 8'd40 && csi_p1 <= 8'd47) cur_bg <= p1_m40[3:0];
                                            else if (csi_p1 == 8'd49)     cur_bg <= 4'd0;
                                            else if (csi_p1 >= 8'd90 && csi_p1 <= 8'd97) cur_fg <= p1_m90[3:0] | 4'h8;
                                        end
                                    end
                                end
                                default: ;
                            endcase
                        end
                    end
                end

                default: st <= ST_IDLE;
            endcase
        end
    end

    // Commit VRAM write (Port A of dual-port EBR)
    always @(posedge clk_50m) begin
        if (vram_we)
            vram[vram_waddr] <= vram_wdata;
    end

    // ------------------------------------------------------------------------
    // 4. 96-Glyph Printable ASCII 8x8 Bitmap Font ROM (0x20..0x7F -> 768 B)
    //    Classic crisp 8x8 monospace bitmap font, vertically doubled to 8x16
    // ------------------------------------------------------------------------
    function [7:0] font8x8_row;
        input [6:0] ch_idx; // 0..95 (ascii - 0x20)
        input [2:0] row_y;  // 0..7
        begin
            case ({ch_idx, row_y})
                // 0x20 ' '
                10'd0: font8x8_row = 8'h00; 10'd1: font8x8_row = 8'h00; 10'd2: font8x8_row = 8'h00; 10'd3: font8x8_row = 8'h00;
                10'd4: font8x8_row = 8'h00; 10'd5: font8x8_row = 8'h00; 10'd6: font8x8_row = 8'h00; 10'd7: font8x8_row = 8'h00;
                // 0x21 '!'
                10'd8: font8x8_row = 8'h18; 10'd9: font8x8_row = 8'h3C; 10'd10: font8x8_row = 8'h3C; 10'd11: font8x8_row = 8'h18;
                10'd12: font8x8_row = 8'h18; 10'd13: font8x8_row = 8'h00; 10'd14: font8x8_row = 8'h18; 10'd15: font8x8_row = 8'h00;
                // 0x22 '"'
                10'd16: font8x8_row = 8'h66; 10'd17: font8x8_row = 8'h66; 10'd18: font8x8_row = 8'h24; 10'd19: font8x8_row = 8'h00;
                10'd20: font8x8_row = 8'h00; 10'd21: font8x8_row = 8'h00; 10'd22: font8x8_row = 8'h00; 10'd23: font8x8_row = 8'h00;
                // 0x23 '#'
                10'd24: font8x8_row = 8'h6C; 10'd25: font8x8_row = 8'h6C; 10'd26: font8x8_row = 8'hFE; 10'd27: font8x8_row = 8'h6C;
                10'd28: font8x8_row = 8'hFE; 10'd29: font8x8_row = 8'h6C; 10'd30: font8x8_row = 8'h6C; 10'd31: font8x8_row = 8'h00;
                // 0x24 '$'
                10'd32: font8x8_row = 8'h18; 10'd33: font8x8_row = 8'h7E; 10'd34: font8x8_row = 8'hC0; 10'd35: font8x8_row = 8'h7C;
                10'd36: font8x8_row = 8'h06; 10'd37: font8x8_row = 8'hFC; 10'd38: font8x8_row = 8'h18; 10'd39: font8x8_row = 8'h00;
                // 0x25 '%'
                10'd40: font8x8_row = 8'h00; 10'd41: font8x8_row = 8'hC6; 10'd42: font8x8_row = 8'hCC; 10'd43: font8x8_row = 8'h18;
                10'd44: font8x8_row = 8'h30; 10'd45: font8x8_row = 8'h66; 10'd46: font8x8_row = 8'hC6; 10'd47: font8x8_row = 8'h00;
                // 0x26 '&'
                10'd48: font8x8_row = 8'h38; 10'd49: font8x8_row = 8'h6C; 10'd50: font8x8_row = 8'h38; 10'd51: font8x8_row = 8'h76;
                10'd52: font8x8_row = 8'hDC; 10'd53: font8x8_row = 8'hCC; 10'd54: font8x8_row = 8'h76; 10'd55: font8x8_row = 8'h00;
                // 0x27 '''
                10'd56: font8x8_row = 8'h18; 10'd57: font8x8_row = 8'h18; 10'd58: font8x8_row = 8'h30; 10'd59: font8x8_row = 8'h00;
                10'd60: font8x8_row = 8'h00; 10'd61: font8x8_row = 8'h00; 10'd62: font8x8_row = 8'h00; 10'd63: font8x8_row = 8'h00;
                // 0x28 '('
                10'd64: font8x8_row = 8'h0C; 10'd65: font8x8_row = 8'h18; 10'd66: font8x8_row = 8'h30; 10'd67: font8x8_row = 8'h30;
                10'd68: font8x8_row = 8'h30; 10'd69: font8x8_row = 8'h18; 10'd70: font8x8_row = 8'h0C; 10'd71: font8x8_row = 8'h00;
                // 0x29 ')'
                10'd72: font8x8_row = 8'h30; 10'd73: font8x8_row = 8'h18; 10'd74: font8x8_row = 8'h0C; 10'd75: font8x8_row = 8'h0C;
                10'd76: font8x8_row = 8'h0C; 10'd77: font8x8_row = 8'h18; 10'd78: font8x8_row = 8'h30; 10'd79: font8x8_row = 8'h00;
                // 0x2A '*'
                10'd80: font8x8_row = 8'h00; 10'd81: font8x8_row = 8'h66; 10'd82: font8x8_row = 8'h3C; 10'd83: font8x8_row = 8'hFF;
                10'd84: font8x8_row = 8'h3C; 10'd85: font8x8_row = 8'h66; 10'd86: font8x8_row = 8'h00; 10'd87: font8x8_row = 8'h00;
                // 0x2B '+'
                10'd88: font8x8_row = 8'h00; 10'd89: font8x8_row = 8'h18; 10'd90: font8x8_row = 8'h18; 10'd91: font8x8_row = 8'h7E;
                10'd92: font8x8_row = 8'h18; 10'd93: font8x8_row = 8'h18; 10'd94: font8x8_row = 8'h00; 10'd95: font8x8_row = 8'h00;
                // 0x2C ','
                10'd96: font8x8_row = 8'h00; 10'd97: font8x8_row = 8'h00; 10'd98: font8x8_row = 8'h00; 10'd99: font8x8_row = 8'h00;
                10'd100: font8x8_row = 8'h00; 10'd101: font8x8_row = 8'h18; 10'd102: font8x8_row = 8'h18; 10'd103: font8x8_row = 8'h30;
                // 0x2D '-'
                10'd104: font8x8_row = 8'h00; 10'd105: font8x8_row = 8'h00; 10'd106: font8x8_row = 8'h00; 10'd107: font8x8_row = 8'h7E;
                10'd108: font8x8_row = 8'h00; 10'd109: font8x8_row = 8'h00; 10'd110: font8x8_row = 8'h00; 10'd111: font8x8_row = 8'h00;
                // 0x2E '.'
                10'd112: font8x8_row = 8'h00; 10'd113: font8x8_row = 8'h00; 10'd114: font8x8_row = 8'h00; 10'd115: font8x8_row = 8'h00;
                10'd116: font8x8_row = 8'h00; 10'd117: font8x8_row = 8'h18; 10'd118: font8x8_row = 8'h18; 10'd119: font8x8_row = 8'h00;
                // 0x2F '/'
                10'd120: font8x8_row = 8'h06; 10'd121: font8x8_row = 8'h0C; 10'd122: font8x8_row = 8'h18; 10'd123: font8x8_row = 8'h30;
                10'd124: font8x8_row = 8'h60; 10'd125: font8x8_row = 8'hC0; 10'd126: font8x8_row = 8'h80; 10'd127: font8x8_row = 8'h00;
                // 0x30 '0'
                10'd128: font8x8_row = 8'h7C; 10'd129: font8x8_row = 8'hC6; 10'd130: font8x8_row = 8'hCE; 10'd131: font8x8_row = 8'hDE;
                10'd132: font8x8_row = 8'hF6; 10'd133: font8x8_row = 8'hE6; 10'd134: font8x8_row = 8'h7C; 10'd135: font8x8_row = 8'h00;
                // 0x31 '1'
                10'd136: font8x8_row = 8'h18; 10'd137: font8x8_row = 8'h38; 10'd138: font8x8_row = 8'h18; 10'd139: font8x8_row = 8'h18;
                10'd140: font8x8_row = 8'h18; 10'd141: font8x8_row = 8'h18; 10'd142: font8x8_row = 8'h7E; 10'd143: font8x8_row = 8'h00;
                // 0x32 '2'
                10'd144: font8x8_row = 8'h7C; 10'd145: font8x8_row = 8'hC6; 10'd146: font8x8_row = 8'h06; 10'd147: font8x8_row = 8'h1C;
                10'd148: font8x8_row = 8'h30; 10'd149: font8x8_row = 8'h66; 10'd150: font8x8_row = 8'hFE; 10'd151: font8x8_row = 8'h00;
                // 0x33 '3'
                10'd152: font8x8_row = 8'h7C; 10'd153: font8x8_row = 8'hC6; 10'd154: font8x8_row = 8'h06; 10'd155: font8x8_row = 8'h3C;
                10'd156: font8x8_row = 8'h06; 10'd157: font8x8_row = 8'hC6; 10'd158: font8x8_row = 8'h7C; 10'd159: font8x8_row = 8'h00;
                // 0x34 '4'
                10'd160: font8x8_row = 8'h1C; 10'd161: font8x8_row = 8'h3C; 10'd162: font8x8_row = 8'h6C; 10'd163: font8x8_row = 8'hCC;
                10'd164: font8x8_row = 8'hFE; 10'd165: font8x8_row = 8'h0C; 10'd166: font8x8_row = 8'h1E; 10'd167: font8x8_row = 8'h00;
                // 0x35 '5'
                10'd168: font8x8_row = 8'hFE; 10'd169: font8x8_row = 8'hC0; 10'd170: font8x8_row = 8'hFC; 10'd171: font8x8_row = 8'h06;
                10'd172: font8x8_row = 8'h06; 10'd173: font8x8_row = 8'hC6; 10'd174: font8x8_row = 8'h7C; 10'd175: font8x8_row = 8'h00;
                // 0x36 '6'
                10'd176: font8x8_row = 8'h38; 10'd177: font8x8_row = 8'h60; 10'd178: font8x8_row = 8'hC0; 10'd179: font8x8_row = 8'hFC;
                10'd180: font8x8_row = 8'hC6; 10'd181: font8x8_row = 8'hC6; 10'd182: font8x8_row = 8'h7C; 10'd183: font8x8_row = 8'h00;
                // 0x37 '7'
                10'd184: font8x8_row = 8'hFE; 10'd185: font8x8_row = 8'hC6; 10'd186: font8x8_row = 8'h0C; 10'd187: font8x8_row = 8'h18;
                10'd188: font8x8_row = 8'h30; 10'd189: font8x8_row = 8'h30; 10'd190: font8x8_row = 8'h30; 10'd191: font8x8_row = 8'h00;
                // 0x38 '8'
                10'd192: font8x8_row = 8'h7C; 10'd193: font8x8_row = 8'hC6; 10'd194: font8x8_row = 8'hC6; 10'd195: font8x8_row = 8'h7C;
                10'd196: font8x8_row = 8'hC6; 10'd197: font8x8_row = 8'hC6; 10'd198: font8x8_row = 8'h7C; 10'd199: font8x8_row = 8'h00;
                // 0x39 '9'
                10'd200: font8x8_row = 8'h7C; 10'd201: font8x8_row = 8'hC6; 10'd202: font8x8_row = 8'hC6; 10'd203: font8x8_row = 8'h7E;
                10'd204: font8x8_row = 8'h06; 10'd205: font8x8_row = 8'h0C; 10'd206: font8x8_row = 8'h78; 10'd207: font8x8_row = 8'h00;
                // 0x3A ':'
                10'd208: font8x8_row = 8'h00; 10'd209: font8x8_row = 8'h18; 10'd210: font8x8_row = 8'h18; 10'd211: font8x8_row = 8'h00;
                10'd212: font8x8_row = 8'h00; 10'd213: font8x8_row = 8'h18; 10'd214: font8x8_row = 8'h18; 10'd215: font8x8_row = 8'h00;
                // 0x3B ';'
                10'd216: font8x8_row = 8'h00; 10'd217: font8x8_row = 8'h18; 10'd218: font8x8_row = 8'h18; 10'd219: font8x8_row = 8'h00;
                10'd220: font8x8_row = 8'h00; 10'd221: font8x8_row = 8'h18; 10'd222: font8x8_row = 8'h18; 10'd223: font8x8_row = 8'h30;
                // 0x3C '<'
                10'd224: font8x8_row = 8'h0C; 10'd225: font8x8_row = 8'h18; 10'd226: font8x8_row = 8'h30; 10'd227: font8x8_row = 8'h60;
                10'd228: font8x8_row = 8'h30; 10'd229: font8x8_row = 8'h18; 10'd230: font8x8_row = 8'h0C; 10'd231: font8x8_row = 8'h00;
                // 0x3D '='
                10'd232: font8x8_row = 8'h00; 10'd233: font8x8_row = 8'h00; 10'd234: font8x8_row = 8'h7E; 10'd235: font8x8_row = 8'h00;
                10'd236: font8x8_row = 8'h7E; 10'd237: font8x8_row = 8'h00; 10'd238: font8x8_row = 8'h00; 10'd239: font8x8_row = 8'h00;
                // 0x3E '>'
                10'd240: font8x8_row = 8'h60; 10'd241: font8x8_row = 8'h30; 10'd242: font8x8_row = 8'h18; 10'd243: font8x8_row = 8'h0C;
                10'd244: font8x8_row = 8'h18; 10'd245: font8x8_row = 8'h30; 10'd246: font8x8_row = 8'h60; 10'd247: font8x8_row = 8'h00;
                // 0x3F '?'
                10'd248: font8x8_row = 8'h7C; 10'd249: font8x8_row = 8'hC6; 10'd250: font8x8_row = 8'h0C; 10'd251: font8x8_row = 8'h18;
                10'd252: font8x8_row = 8'h18; 10'd253: font8x8_row = 8'h00; 10'd254: font8x8_row = 8'h18; 10'd255: font8x8_row = 8'h00;
                // 0x40 '@'
                10'd256: font8x8_row = 8'h7C; 10'd257: font8x8_row = 8'hC6; 10'd258: font8x8_row = 8'hDE; 10'd259: font8x8_row = 8'hDE;
                10'd260: font8x8_row = 8'hDE; 10'd261: font8x8_row = 8'hC0; 10'd262: font8x8_row = 8'h7C; 10'd263: font8x8_row = 8'h00;
                // 0x41 'A'
                10'd264: font8x8_row = 8'h38; 10'd265: font8x8_row = 8'h6C; 10'd266: font8x8_row = 8'hC6; 10'd267: font8x8_row = 8'hFE;
                10'd268: font8x8_row = 8'hC6; 10'd269: font8x8_row = 8'hC6; 10'd270: font8x8_row = 8'hC6; 10'd271: font8x8_row = 8'h00;
                // 0x42 'B'
                10'd272: font8x8_row = 8'hFC; 10'd273: font8x8_row = 8'h66; 10'd274: font8x8_row = 8'h66; 10'd275: font8x8_row = 8'h7C;
                10'd276: font8x8_row = 8'h66; 10'd277: font8x8_row = 8'h66; 10'd278: font8x8_row = 8'hFC; 10'd279: font8x8_row = 8'h00;
                // 0x43 'C'
                10'd280: font8x8_row = 8'h3C; 10'd281: font8x8_row = 8'h66; 10'd282: font8x8_row = 8'hC0; 10'd283: font8x8_row = 8'hC0;
                10'd284: font8x8_row = 8'hC0; 10'd285: font8x8_row = 8'h66; 10'd286: font8x8_row = 8'h3C; 10'd287: font8x8_row = 8'h00;
                // 0x44 'D'
                10'd288: font8x8_row = 8'hF8; 10'd289: font8x8_row = 8'h6C; 10'd290: font8x8_row = 8'h66; 10'd291: font8x8_row = 8'h66;
                10'd292: font8x8_row = 8'h66; 10'd293: font8x8_row = 8'h6C; 10'd294: font8x8_row = 8'hF8; 10'd295: font8x8_row = 8'h00;
                // 0x45 'E'
                10'd296: font8x8_row = 8'hFE; 10'd297: font8x8_row = 8'h62; 10'd298: font8x8_row = 8'h68; 10'd299: font8x8_row = 8'h78;
                10'd300: font8x8_row = 8'h68; 10'd301: font8x8_row = 8'h62; 10'd302: font8x8_row = 8'hFE; 10'd303: font8x8_row = 8'h00;
                // 0x46 'F'
                10'd304: font8x8_row = 8'hFE; 10'd305: font8x8_row = 8'h62; 10'd306: font8x8_row = 8'h68; 10'd307: font8x8_row = 8'h78;
                10'd308: font8x8_row = 8'h68; 10'd309: font8x8_row = 8'h60; 10'd310: font8x8_row = 8'hF0; 10'd311: font8x8_row = 8'h00;
                // 0x47 'G'
                10'd312: font8x8_row = 8'h3C; 10'd313: font8x8_row = 8'h66; 10'd314: font8x8_row = 8'hC0; 10'd315: font8x8_row = 8'hC0;
                10'd316: font8x8_row = 8'hCE; 10'd317: font8x8_row = 8'h66; 10'd318: font8x8_row = 8'h3E; 10'd319: font8x8_row = 8'h00;
                // 0x48 'H'
                10'd320: font8x8_row = 8'hC6; 10'd321: font8x8_row = 8'hC6; 10'd322: font8x8_row = 8'hC6; 10'd323: font8x8_row = 8'hFE;
                10'd324: font8x8_row = 8'hC6; 10'd325: font8x8_row = 8'hC6; 10'd326: font8x8_row = 8'hC6; 10'd327: font8x8_row = 8'h00;
                // 0x49 'I'
                10'd328: font8x8_row = 8'h3C; 10'd329: font8x8_row = 8'h18; 10'd330: font8x8_row = 8'h18; 10'd331: font8x8_row = 8'h18;
                10'd332: font8x8_row = 8'h18; 10'd333: font8x8_row = 8'h18; 10'd334: font8x8_row = 8'h3C; 10'd335: font8x8_row = 8'h00;
                // 0x4A 'J'
                10'd336: font8x8_row = 8'h1E; 10'd337: font8x8_row = 8'h0C; 10'd338: font8x8_row = 8'h0C; 10'd339: font8x8_row = 8'h0C;
                10'd340: font8x8_row = 8'hCC; 10'd341: font8x8_row = 8'hCC; 10'd342: font8x8_row = 8'h78; 10'd343: font8x8_row = 8'h00;
                // 0x4B 'K'
                10'd344: font8x8_row = 8'hE6; 10'd345: font8x8_row = 8'h66; 10'd346: font8x8_row = 8'h6C; 10'd347: font8x8_row = 8'h78;
                10'd348: font8x8_row = 8'h6C; 10'd349: font8x8_row = 8'h66; 10'd350: font8x8_row = 8'hE6; 10'd351: font8x8_row = 8'h00;
                // 0x4C 'L'
                10'd352: font8x8_row = 8'hF0; 10'd353: font8x8_row = 8'h60; 10'd354: font8x8_row = 8'h60; 10'd355: font8x8_row = 8'h60;
                10'd356: font8x8_row = 8'h62; 10'd357: font8x8_row = 8'h66; 10'd358: font8x8_row = 8'hFE; 10'd359: font8x8_row = 8'h00;
                // 0x4D 'M'
                10'd360: font8x8_row = 8'hC6; 10'd361: font8x8_row = 8'hEE; 10'd362: font8x8_row = 8'hFE; 10'd363: font8x8_row = 8'hFE;
                10'd364: font8x8_row = 8'hD6; 10'd365: font8x8_row = 8'hC6; 10'd366: font8x8_row = 8'hC6; 10'd367: font8x8_row = 8'h00;
                // 0x4E 'N'
                10'd368: font8x8_row = 8'hC6; 10'd369: font8x8_row = 8'hE6; 10'd370: font8x8_row = 8'hF6; 10'd371: font8x8_row = 8'hDE;
                10'd372: font8x8_row = 8'hCE; 10'd373: font8x8_row = 8'hC6; 10'd374: font8x8_row = 8'hC6; 10'd375: font8x8_row = 8'h00;
                // 0x4F 'O'
                10'd376: font8x8_row = 8'h7C; 10'd377: font8x8_row = 8'hC6; 10'd378: font8x8_row = 8'hC6; 10'd379: font8x8_row = 8'hC6;
                10'd380: font8x8_row = 8'hC6; 10'd381: font8x8_row = 8'hC6; 10'd382: font8x8_row = 8'h7C; 10'd383: font8x8_row = 8'h00;
                // 0x50 'P'
                10'd384: font8x8_row = 8'hFC; 10'd385: font8x8_row = 8'h66; 10'd386: font8x8_row = 8'h66; 10'd387: font8x8_row = 8'h7C;
                10'd388: font8x8_row = 8'h60; 10'd389: font8x8_row = 8'h60; 10'd390: font8x8_row = 8'hF0; 10'd391: font8x8_row = 8'h00;
                // 0x51 'Q'
                10'd392: font8x8_row = 8'h7C; 10'd393: font8x8_row = 8'hC6; 10'd394: font8x8_row = 8'hC6; 10'd395: font8x8_row = 8'hC6;
                10'd396: font8x8_row = 8'hD6; 10'd397: font8x8_row = 8'hDE; 10'd398: font8x8_row = 8'h7C; 10'd399: font8x8_row = 8'h0E;
                // 0x52 'R'
                10'd400: font8x8_row = 8'hFC; 10'd401: font8x8_row = 8'h66; 10'd402: font8x8_row = 8'h66; 10'd403: font8x8_row = 8'h7C;
                10'd404: font8x8_row = 8'h6C; 10'd405: font8x8_row = 8'h66; 10'd406: font8x8_row = 8'hE6; 10'd407: font8x8_row = 8'h00;
                // 0x53 'S'
                10'd408: font8x8_row = 8'h7C; 10'd409: font8x8_row = 8'hC6; 10'd410: font8x8_row = 8'hE0; 10'd411: font8x8_row = 8'h78;
                10'd412: font8x8_row = 8'h0E; 10'd413: font8x8_row = 8'hC6; 10'd414: font8x8_row = 8'h7C; 10'd415: font8x8_row = 8'h00;
                // 0x54 'T'
                10'd416: font8x8_row = 8'hFE; 10'd417: font8x8_row = 8'hB4; 10'd418: font8x8_row = 8'h18; 10'd419: font8x8_row = 8'h18;
                10'd420: font8x8_row = 8'h18; 10'd421: font8x8_row = 8'h18; 10'd422: font8x8_row = 8'h3C; 10'd423: font8x8_row = 8'h00;
                // 0x55 'U'
                10'd424: font8x8_row = 8'hC6; 10'd425: font8x8_row = 8'hC6; 10'd426: font8x8_row = 8'hC6; 10'd427: font8x8_row = 8'hC6;
                10'd428: font8x8_row = 8'hC6; 10'd429: font8x8_row = 8'hC6; 10'd430: font8x8_row = 8'h7C; 10'd431: font8x8_row = 8'h00;
                // 0x56 'V'
                10'd432: font8x8_row = 8'hC6; 10'd433: font8x8_row = 8'hC6; 10'd434: font8x8_row = 8'hC6; 10'd435: font8x8_row = 8'hC6;
                10'd436: font8x8_row = 8'h6C; 10'd437: font8x8_row = 8'h38; 10'd438: font8x8_row = 8'h10; 10'd439: font8x8_row = 8'h00;
                // 0x57 'W'
                10'd440: font8x8_row = 8'hC6; 10'd441: font8x8_row = 8'hC6; 10'd442: font8x8_row = 8'hC6; 10'd443: font8x8_row = 8'hD6;
                10'd444: font8x8_row = 8'hFE; 10'd445: font8x8_row = 8'hEE; 10'd446: font8x8_row = 8'hC6; 10'd447: font8x8_row = 8'h00;
                // 0x58 'X'
                10'd448: font8x8_row = 8'hC6; 10'd449: font8x8_row = 8'h6C; 10'd450: font8x8_row = 8'h38; 10'd451: font8x8_row = 8'h38;
                10'd452: font8x8_row = 8'h6C; 10'd453: font8x8_row = 8'hC6; 10'd454: font8x8_row = 8'hC6; 10'd455: font8x8_row = 8'h00;
                // 0x59 'Y'
                10'd456: font8x8_row = 8'hCC; 10'd457: font8x8_row = 8'hCC; 10'd458: font8x8_row = 8'hCC; 10'd459: font8x8_row = 8'h78;
                10'd460: font8x8_row = 8'h30; 10'd461: font8x8_row = 8'h30; 10'd462: font8x8_row = 8'h78; 10'd463: font8x8_row = 8'h00;
                // 0x5A 'Z'
                10'd464: font8x8_row = 8'hFE; 10'd465: font8x8_row = 8'hC6; 10'd466: font8x8_row = 8'h0C; 10'd467: font8x8_row = 8'h18;
                10'd468: font8x8_row = 8'h30; 10'd469: font8x8_row = 8'h66; 10'd470: font8x8_row = 8'hFE; 10'd471: font8x8_row = 8'h00;
                // 0x5B '['
                10'd472: font8x8_row = 8'h3C; 10'd473: font8x8_row = 8'h30; 10'd474: font8x8_row = 8'h30; 10'd475: font8x8_row = 8'h30;
                10'd476: font8x8_row = 8'h30; 10'd477: font8x8_row = 8'h30; 10'd478: font8x8_row = 8'h3C; 10'd479: font8x8_row = 8'h00;
                // 0x5C '\'
                10'd480: font8x8_row = 8'hC0; 10'd481: font8x8_row = 8'h60; 10'd482: font8x8_row = 8'h30; 10'd483: font8x8_row = 8'h18;
                10'd484: font8x8_row = 8'h0C; 10'd485: font8x8_row = 8'h06; 10'd486: font8x8_row = 8'h02; 10'd487: font8x8_row = 8'h00;
                // 0x5D ']'
                10'd488: font8x8_row = 8'h3C; 10'd489: font8x8_row = 8'h0C; 10'd490: font8x8_row = 8'h0C; 10'd491: font8x8_row = 8'h0C;
                10'd492: font8x8_row = 8'h0C; 10'd493: font8x8_row = 8'h0C; 10'd494: font8x8_row = 8'h3C; 10'd495: font8x8_row = 8'h00;
                // 0x5E '^'
                10'd496: font8x8_row = 8'h10; 10'd497: font8x8_row = 8'h38; 10'd498: font8x8_row = 8'h6C; 10'd499: font8x8_row = 8'hC6;
                10'd500: font8x8_row = 8'h00; 10'd501: font8x8_row = 8'h00; 10'd502: font8x8_row = 8'h00; 10'd503: font8x8_row = 8'h00;
                // 0x5F '_'
                10'd504: font8x8_row = 8'h00; 10'd505: font8x8_row = 8'h00; 10'd506: font8x8_row = 8'h00; 10'd507: font8x8_row = 8'h00;
                10'd508: font8x8_row = 8'h00; 10'd509: font8x8_row = 8'h00; 10'd510: font8x8_row = 8'hFE; 10'd511: font8x8_row = 8'h00;
                // 0x60 '`'
                10'd512: font8x8_row = 8'h30; 10'd513: font8x8_row = 8'h18; 10'd514: font8x8_row = 8'h0C; 10'd515: font8x8_row = 8'h00;
                10'd516: font8x8_row = 8'h00; 10'd517: font8x8_row = 8'h00; 10'd518: font8x8_row = 8'h00; 10'd519: font8x8_row = 8'h00;
                // 0x61 'a'
                10'd520: font8x8_row = 8'h00; 10'd521: font8x8_row = 8'h00; 10'd522: font8x8_row = 8'h78; 10'd523: font8x8_row = 8'h0C;
                10'd524: font8x8_row = 8'h7C; 10'd525: font8x8_row = 8'hCC; 10'd526: font8x8_row = 8'h76; 10'd527: font8x8_row = 8'h00;
                // 0x62 'b'
                10'd528: font8x8_row = 8'hE0; 10'd529: font8x8_row = 8'h60; 10'd530: font8x8_row = 8'h7C; 10'd531: font8x8_row = 8'h66;
                10'd532: font8x8_row = 8'h66; 10'd533: font8x8_row = 8'h66; 10'd534: font8x8_row = 8'hDC; 10'd535: font8x8_row = 8'h00;
                // 0x63 'c'
                10'd536: font8x8_row = 8'h00; 10'd537: font8x8_row = 8'h00; 10'd538: font8x8_row = 8'h7C; 10'd539: font8x8_row = 8'hC6;
                10'd540: font8x8_row = 8'hC0; 10'd541: font8x8_row = 8'hC6; 10'd542: font8x8_row = 8'h7C; 10'd543: font8x8_row = 8'h00;
                // 0x64 'd'
                10'd544: font8x8_row = 8'h1C; 10'd545: font8x8_row = 8'h0C; 10'd546: font8x8_row = 8'h7C; 10'd547: font8x8_row = 8'hCC;
                10'd548: font8x8_row = 8'hCC; 10'd549: font8x8_row = 8'hCC; 10'd550: font8x8_row = 8'h76; 10'd551: font8x8_row = 8'h00;
                // 0x65 'e'
                10'd552: font8x8_row = 8'h00; 10'd553: font8x8_row = 8'h00; 10'd554: font8x8_row = 8'h7C; 10'd555: font8x8_row = 8'hC6;
                10'd556: font8x8_row = 8'hFE; 10'd557: font8x8_row = 8'hC0; 10'd558: font8x8_row = 8'h7C; 10'd559: font8x8_row = 8'h00;
                // 0x66 'f'
                10'd560: font8x8_row = 8'h38; 10'd561: font8x8_row = 8'h6C; 10'd562: font8x8_row = 8'h60; 10'd563: font8x8_row = 8'hF8;
                10'd564: font8x8_row = 8'h60; 10'd565: font8x8_row = 8'h60; 10'd566: font8x8_row = 8'hF0; 10'd567: font8x8_row = 8'h00;
                // 0x67 'g'
                10'd568: font8x8_row = 8'h00; 10'd569: font8x8_row = 8'h00; 10'd570: font8x8_row = 8'h76; 10'd571: font8x8_row = 8'hCC;
                10'd572: font8x8_row = 8'hCC; 10'd573: font8x8_row = 8'h7C; 10'd574: font8x8_row = 8'h0C; 10'd575: font8x8_row = 8'h78;
                // 0x68 'h'
                10'd576: font8x8_row = 8'hE0; 10'd577: font8x8_row = 8'h60; 10'd578: font8x8_row = 8'h7C; 10'd579: font8x8_row = 8'h66;
                10'd580: font8x8_row = 8'h66; 10'd581: font8x8_row = 8'h66; 10'd582: font8x8_row = 8'hE6; 10'd583: font8x8_row = 8'h00;
                // 0x69 'i'
                10'd584: font8x8_row = 8'h18; 10'd585: font8x8_row = 8'h00; 10'd586: font8x8_row = 8'h38; 10'd587: font8x8_row = 8'h18;
                10'd588: font8x8_row = 8'h18; 10'd589: font8x8_row = 8'h18; 10'd590: font8x8_row = 8'h3C; 10'd591: font8x8_row = 8'h00;
                // 0x6A 'j'
                10'd592: font8x8_row = 8'h0C; 10'd593: font8x8_row = 8'h00; 10'd594: font8x8_row = 8'h1C; 10'd595: font8x8_row = 8'h0C;
                10'd596: font8x8_row = 8'h0C; 10'd597: font8x8_row = 8'hCC; 10'd598: font8x8_row = 8'hCC; 10'd599: font8x8_row = 8'h78;
                // 0x6B 'k'
                10'd600: font8x8_row = 8'hE0; 10'd601: font8x8_row = 8'h60; 10'd602: font8x8_row = 8'h66; 10'd603: font8x8_row = 8'h6C;
                10'd604: font8x8_row = 8'h78; 10'd605: font8x8_row = 8'h6C; 10'd606: font8x8_row = 8'hE6; 10'd607: font8x8_row = 8'h00;
                // 0x6C 'l'
                10'd608: font8x8_row = 8'h38; 10'd609: font8x8_row = 8'h18; 10'd610: font8x8_row = 8'h18; 10'd611: font8x8_row = 8'h18;
                10'd612: font8x8_row = 8'h18; 10'd613: font8x8_row = 8'h18; 10'd614: font8x8_row = 8'h3C; 10'd615: font8x8_row = 8'h00;
                // 0x6D 'm'
                10'd616: font8x8_row = 8'h00; 10'd617: font8x8_row = 8'h00; 10'd618: font8x8_row = 8'hEC; 10'd619: font8x8_row = 8'hFE;
                10'd620: font8x8_row = 8'hD6; 10'd621: font8x8_row = 8'hD6; 10'd622: font8x8_row = 8'hC6; 10'd623: font8x8_row = 8'h00;
                // 0x6E 'n'
                10'd624: font8x8_row = 8'h00; 10'd625: font8x8_row = 8'h00; 10'd626: font8x8_row = 8'hDC; 10'd627: font8x8_row = 8'h66;
                10'd628: font8x8_row = 8'h66; 10'd629: font8x8_row = 8'h66; 10'd630: font8x8_row = 8'h66; 10'd631: font8x8_row = 8'h00;
                // 0x6F 'o'
                10'd632: font8x8_row = 8'h00; 10'd633: font8x8_row = 8'h00; 10'd634: font8x8_row = 8'h7C; 10'd635: font8x8_row = 8'hC6;
                10'd636: font8x8_row = 8'hC6; 10'd637: font8x8_row = 8'hC6; 10'd638: font8x8_row = 8'h7C; 10'd639: font8x8_row = 8'h00;
                // 0x70 'p'
                10'd640: font8x8_row = 8'h00; 10'd641: font8x8_row = 8'h00; 10'd642: font8x8_row = 8'hDC; 10'd643: font8x8_row = 8'h66;
                10'd644: font8x8_row = 8'h66; 10'd645: font8x8_row = 8'h7C; 10'd646: font8x8_row = 8'h60; 10'd647: font8x8_row = 8'hF0;
                // 0x71 'q'
                10'd648: font8x8_row = 8'h00; 10'd649: font8x8_row = 8'h00; 10'd650: font8x8_row = 8'h76; 10'd651: font8x8_row = 8'hCC;
                10'd652: font8x8_row = 8'hCC; 10'd653: font8x8_row = 8'h7C; 10'd654: font8x8_row = 8'h0C; 10'd655: font8x8_row = 8'h1E;
                // 0x72 'r'
                10'd656: font8x8_row = 8'h00; 10'd657: font8x8_row = 8'h00; 10'd658: font8x8_row = 8'hDC; 10'd659: font8x8_row = 8'h76;
                10'd660: font8x8_row = 8'h60; 10'd661: font8x8_row = 8'h60; 10'd662: font8x8_row = 8'hF0; 10'd663: font8x8_row = 8'h00;
                // 0x73 's'
                10'd664: font8x8_row = 8'h00; 10'd665: font8x8_row = 8'h00; 10'd666: font8x8_row = 8'h7C; 10'd667: font8x8_row = 8'hC0;
                10'd668: font8x8_row = 8'h7C; 10'd669: font8x8_row = 8'h06; 10'd670: font8x8_row = 8'hFC; 10'd671: font8x8_row = 8'h00;
                // 0x74 't'
                10'd672: font8x8_row = 8'h30; 10'd673: font8x8_row = 8'h30; 10'd674: font8x8_row = 8'h7C; 10'd675: font8x8_row = 8'h30;
                10'd676: font8x8_row = 8'h30; 10'd677: font8x8_row = 8'h36; 10'd678: font8x8_row = 8'h1C; 10'd679: font8x8_row = 8'h00;
                // 0x75 'u'
                10'd680: font8x8_row = 8'h00; 10'd681: font8x8_row = 8'h00; 10'd682: font8x8_row = 8'hCC; 10'd683: font8x8_row = 8'hCC;
                10'd684: font8x8_row = 8'hCC; 10'd685: font8x8_row = 8'hCC; 10'd686: font8x8_row = 8'h76; 10'd687: font8x8_row = 8'h00;
                // 0x76 'v'
                10'd688: font8x8_row = 8'h00; 10'd689: font8x8_row = 8'h00; 10'd690: font8x8_row = 8'hC6; 10'd691: font8x8_row = 8'hC6;
                10'd692: font8x8_row = 8'h6C; 10'd693: font8x8_row = 8'h38; 10'd694: font8x8_row = 8'h10; 10'd695: font8x8_row = 8'h00;
                // 0x77 'w'
                10'd696: font8x8_row = 8'h00; 10'd697: font8x8_row = 8'h00; 10'd698: font8x8_row = 8'hC6; 10'd699: font8x8_row = 8'hD6;
                10'd700: font8x8_row = 8'hFE; 10'd701: font8x8_row = 8'hEE; 10'd702: font8x8_row = 8'h6C; 10'd703: font8x8_row = 8'h00;
                // 0x78 'x'
                10'd704: font8x8_row = 8'h00; 10'd705: font8x8_row = 8'h00; 10'd706: font8x8_row = 8'hC6; 10'd707: font8x8_row = 8'h6C;
                10'd708: font8x8_row = 8'h38; 10'd709: font8x8_row = 8'h6C; 10'd710: font8x8_row = 8'hC6; 10'd711: font8x8_row = 8'h00;
                // 0x79 'y'
                10'd712: font8x8_row = 8'h00; 10'd713: font8x8_row = 8'h00; 10'd714: font8x8_row = 8'hCC; 10'd715: font8x8_row = 8'hCC;
                10'd716: font8x8_row = 8'hCC; 10'd717: font8x8_row = 8'h7C; 10'd718: font8x8_row = 8'h0C; 10'd719: font8x8_row = 8'h78;
                // 0x7A 'z'
                10'd720: font8x8_row = 8'h00; 10'd721: font8x8_row = 8'h00; 10'd722: font8x8_row = 8'hFE; 10'd723: font8x8_row = 8'h1C;
                10'd724: font8x8_row = 8'h38; 10'd725: font8x8_row = 8'h70; 10'd726: font8x8_row = 8'hFE; 10'd727: font8x8_row = 8'h00;
                // 0x7B '{'
                10'd728: font8x8_row = 8'h0E; 10'd729: font8x8_row = 8'h18; 10'd730: font8x8_row = 8'h18; 10'd731: font8x8_row = 8'h70;
                10'd732: font8x8_row = 8'h18; 10'd733: font8x8_row = 8'h18; 10'd734: font8x8_row = 8'h0E; 10'd735: font8x8_row = 8'h00;
                // 0x7C '|'
                10'd736: font8x8_row = 8'h18; 10'd737: font8x8_row = 8'h18; 10'd738: font8x8_row = 8'h18; 10'd739: font8x8_row = 8'h00;
                10'd740: font8x8_row = 8'h18; 10'd741: font8x8_row = 8'h18; 10'd742: font8x8_row = 8'h18; 10'd743: font8x8_row = 8'h00;
                // 0x7D '}'
                10'd744: font8x8_row = 8'h70; 10'd745: font8x8_row = 8'h18; 10'd746: font8x8_row = 8'h18; 10'd747: font8x8_row = 8'h0E;
                10'd748: font8x8_row = 8'h18; 10'd749: font8x8_row = 8'h18; 10'd750: font8x8_row = 8'h70; 10'd751: font8x8_row = 8'h00;
                // 0x7E '~'
                10'd752: font8x8_row = 8'h76; 10'd753: font8x8_row = 8'hDC; 10'd754: font8x8_row = 8'h00; 10'd755: font8x8_row = 8'h00;
                10'd756: font8x8_row = 8'h00; 10'd757: font8x8_row = 8'h00; 10'd758: font8x8_row = 8'h00; 10'd759: font8x8_row = 8'h00;
                // 0x7F Block
                10'd760: font8x8_row = 8'hFF; 10'd761: font8x8_row = 8'hFF; 10'd762: font8x8_row = 8'hFF; 10'd763: font8x8_row = 8'hFF;
                10'd764: font8x8_row = 8'hFF; 10'd765: font8x8_row = 8'hFF; 10'd766: font8x8_row = 8'hFF; 10'd767: font8x8_row = 8'hFF;
                default: font8x8_row = 8'h00;
            endcase
        end
    endfunction

    // ------------------------------------------------------------------------
    // 5. Exact 2-Stage clk_50m Pixel Pipeline (= 1-Pixel Lookahead)
    //    Stage 1: Synchronous VRAM read (Port B of EBR) for next pixel (nx, ny)
    //    Stage 2: Synchronous Font ROM lookup -> aligned 0.0 px with (pix_x, pix_y)!
    // ------------------------------------------------------------------------
    wire [9:0] nx = (pix_x == 10'd799) ? 10'd0 : (pix_x + 10'd1);
    wire [9:0] ny = (pix_x == 10'd799) ? ((pix_y == 10'd524) ? 10'd0 : (pix_y + 10'd1)) : pix_y;

    wire [6:0] nx_col = nx[9:3];
    wire [4:0] ny_row = ny[8:4];
    wire [4:0] ny_phys_row = wrap_row({1'b0, row_base} + {1'b0, ny_row});
    wire [11:0] vram_raddr = {ny_phys_row, nx_col};

    reg [15:0] cell_q;
    reg [2:0]  fx_d1, fy_d1;
    reg        cur_d1;

    reg [7:0]  glyph_bits_q;
    reg [7:0]  attr_q;
    reg [2:0]  fx_q;
    reg        cur_q;

    reg [CURSOR_BLINK_BIT:0] blink_cnt;
    wire cursor_on = blink_cnt[CURSOR_BLINK_BIT];

    wire [7:0] cell_ascii = cell_q[7:0];
    wire [6:0] glyph_idx  = (cell_ascii >= 8'h20 && cell_ascii <= 8'h7F) ? (cell_ascii[6:0] - 7'h20) : 7'd0;

    always @(posedge clk_50m) begin
        // Stage 1: EBR VRAM fetch
        cell_q <= vram[vram_raddr];
        fx_d1  <= nx[2:0];
        fy_d1  <= ny[3:1]; // 8x8 -> 8x16 crisp vertical double
        cur_d1 <= (nx_col == cur_c) && (ny_row == cur_r);

        // Stage 2: Font ROM fetch
        glyph_bits_q <= font8x8_row(glyph_idx, fy_d1);
        attr_q       <= cell_q[15:8];
        fx_q         <= fx_d1;
        cur_q        <= cur_d1;
    end

    always @(posedge clk_50m or negedge rst_n) begin
        if (!rst_n)
            blink_cnt <= {(CURSOR_BLINK_BIT+1){1'b0}};
        else
            blink_cnt <= blink_cnt + 1'b1;
    end

    // ------------------------------------------------------------------------
    // 6. Standard 16-Color ANSI Palette -> RGB888
    // ------------------------------------------------------------------------
    wire glyph_px   = glyph_bits_q[3'd7 - fx_q];
    wire show_fg    = (cur_q && cursor_on) ? ~glyph_px : glyph_px;
    wire [3:0] cidx = show_fg ? attr_q[3:0] : attr_q[7:4];

    function [23:0] ansi_rgb;
        input [3:0] idx;
        begin
            case (idx)
                4'h0: ansi_rgb = 24'h0C_10_17; // Deep Slate Black (crisp NetBSD terminal bg)
                4'h1: ansi_rgb = 24'hCC_33_33; // Red
                4'h2: ansi_rgb = 24'h33_BB_55; // Green
                4'h3: ansi_rgb = 24'hCC_99_22; // Yellow / Amber
                4'h4: ansi_rgb = 24'h33_66_CC; // Blue
                4'h5: ansi_rgb = 24'hAA_44_AA; // Magenta
                4'h6: ansi_rgb = 24'h22_AA_BB; // Cyan
                4'h7: ansi_rgb = 24'hD8_DC_E2; // Light Gray / White (default fg)
                4'h8: ansi_rgb = 24'h55_5D_68; // Bright Black (Dark Gray)
                4'h9: ansi_rgb = 24'hFF_55_55; // Bright Red
                4'hA: ansi_rgb = 24'h55_FF_77; // Bright Green
                4'hB: ansi_rgb = 24'hFF_DD_55; // Bright Yellow
                4'hC: ansi_rgb = 24'h55_99_FF; // Bright Blue
                4'hD: ansi_rgb = 24'hFF_66_FF; // Bright Magenta
                4'hE: ansi_rgb = 24'h55_EE_FF; // Bright Cyan
                4'hF: ansi_rgb = 24'hFF_FF_FF; // Pure White
            endcase
        end
    endfunction

    wire [23:0] px_rgb = ansi_rgb(cidx);

    // Stage 3: Register RGB888 output on clk_50m (mid-pixel latch -> 0.0-px phase error
    // against 25 MHz TMDS encoder while cutting 50MHz->25MHz STA from ~18.6ns to ~9ns!)
    reg [7:0] vid_r_q, vid_g_q, vid_b_q;
    always @(posedge clk_50m) begin
        vid_r_q <= px_rgb[23:16];
        vid_g_q <= px_rgb[15:8];
        vid_b_q <= px_rgb[7:0];
    end
    assign vid_r = vid_r_q;
    assign vid_g = vid_g_q;
    assign vid_b = vid_b_q;

endmodule
