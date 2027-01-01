// ============================================================================
// JES-68K — Sega Genesis picture chip (VDP, 315-5313) for the FPGA
//
// The real MC68030 runs the game; this is one of the chips around it.
//   - 64 KB picture memory, 64 colors, 40 scroll values, 24 registers
//   - scroll planes A and B, window, up to 80 sprites, shadow and highlight
//   - transfers from cartridge or work RAM, fill and copy (DMA)
//   - interrupts at the end of the picture (6) and after chosen lines (4)
//
// A line of the game (3200 clocks) lasts as long as two HDMI lines. Line N is
// drawn into one of two line buffers while line N-1 is shown from the other.
//
// CPU port: hold cpu_cs until cpu_ready (one clock), then drop it for at least
// one clock. The write that starts a transfer from memory is only answered when
// the transfer is over: that stops the CPU, as the real chip does.
//
// cosim/genesis/test_vdp.cpp compares it with emulator/src/jes68k_genesis.c.
// ============================================================================
`timescale 1ns/1ps

module jes68k_gen_vdp (
    input  wire        clk,
    input  wire        rst_n,

    // CPU port, 16 bits wide: address bits 4..1 of 0xC00000..0xC0000F
    input  wire        cpu_cs,
    input  wire        cpu_we,
    input  wire [3:0]  cpu_addr,
    input  wire [1:0]  cpu_be,        // [1] = D15..D8 (even address)
    input  wire [15:0] cpu_wdata,
    output reg  [15:0] cpu_rdata,
    output reg         cpu_ready,

    // Transfers from cartridge or work RAM; dma_ack for one clock with the data
    output reg         dma_req,
    output wire [22:0] dma_addr,      // address bits 23..1
    input  wire [15:0] dma_rdata,
    input  wire        dma_ack,

    // Picture timing (jes68k_gen_video)
    input  wire        line_start,    // one clock at the start of each line
    input  wire [8:0]  line_no,       // 0..261
    input  wire        hblank_start,  // one clock at the end of the visible part
    input  wire        hblank,
    input  wire [7:0]  hcnt,

    // Interrupts to the MC68030, level 0, 4 or 6
    output wire [2:0]  ipl,
    input  wire        iack,          // one clock: the CPU has taken iack_level
    input  wire [2:0]  iack_level,

    // Line buffers to the screen: {shade[1:0], blue[2:0], green[2:0], red[2:0]},
    // shade 0 = half, 1 = normal, 2 = half + 128; one clock after px_x
    input  wire [8:0]  px_x,
    input  wire        px_buf,
    output reg  [10:0] px_out,
    output reg  [1:0]  buf_h40,       // per buffer: 1 = 320 pixels, 0 = 256
    output wire [10:0] backdrop,
    output wire        render_busy
);
    integer i;

    // ------------------------------------------------------------------------
    // Registers and memories
    // ------------------------------------------------------------------------
    reg [7:0] rg [0:23];
    reg [8:0] cram [0:63];             // {blue, green, red}, 3 bits each
    reg [9:0] vsram [0:39];

    wire       disp_en = rg[1][6];
    wire       h40     = rg[12][0];
    wire       sh_mode = rg[12][3];

    // Picture memory: four byte lanes, lane 3 = lowest address. Port A for the
    // CPU and DMA, port B for drawing.
    reg  [13:0] va_ad;
    reg  [3:0]  va_we;
    reg  [31:0] va_wd;
    wire [31:0] va_rd;
    reg  [13:0] vb_ad;
    wire [31:0] vb_rd;
    genvar g;
    generate for (g = 0; g < 4; g = g + 1) begin : lane
        jes68k_gen_dpram8 #(.AW(14)) u_vram (.clk(clk),
            .a_ad(va_ad), .a_we(va_we[g]), .a_wd(va_wd[g*8 +: 8]), .a_rd(va_rd[g*8 +: 8]),
            .b_ad(vb_ad), .b_rd(vb_rd[g*8 +: 8]));
    end endgenerate

    // ------------------------------------------------------------------------
    // CPU port, command words and DMA
    // ------------------------------------------------------------------------
    localparam [3:0] C_IDLE = 4'd0, C_VRD1 = 4'd1, C_VRD2 = 4'd2, C_DONE = 4'd3,
                     D_MEM = 4'd4, D_STEP = 4'd5, D_FILL = 4'd6, D_COPY1 = 4'd7, D_COPY2 = 4'd8, D_COPY3 = 4'd9, D_END = 4'd10;
    reg [3:0]  cst;
    reg        cmd_pending;
    reg [15:0] cmd_latch;
    reg [15:0] cmd_addr;
    reg [5:0]  cmd_code;
    reg        fill_pending;
    reg        cpu_waits;              // answer the CPU when the transfer is over
    reg [16:0] dma_len;                // 1..65536
    reg [15:0] dma_src;                // low 16 bits of the source, in words (bytes when copying)
    reg [7:0]  fill_byte;
    reg        ovf, coll;              // sprite overflow and collision, until read
    reg        ovf_set, coll_set;      // from the drawing part
    reg        vint, hint;
    reg [7:0]  hint_cnt;

    wire [15:0] wd       = (cpu_be == 2'b10) ? {cpu_wdata[15:8], cpu_wdata[15:8]} :
                           (cpu_be == 2'b01) ? {cpu_wdata[7:0],  cpu_wdata[7:0]}  : cpu_wdata;
    wire        at_data  = (cpu_addr[3:1] == 3'd0);
    wire        at_ctrl  = (cpu_addr[3:1] == 3'd1);
    wire        at_hv    = (cpu_addr[3:2] == 2'd1);
    wire        vblank   = (line_no >= 9'd224) || !disp_en;
    wire        dma_busy = (cst >= D_MEM);
    wire [15:0] next_ad  = cmd_addr + {8'd0, rg[15]};
    wire [16:0] reg_len  = ({rg[20], rg[19]} == 16'd0) ? 17'h10000 : {1'b0, rg[20], rg[19]};
    wire [7:0]  vcount   = (line_no > 9'h0EA) ? line_no[7:0] - 8'd6 : line_no[7:0];   // 0..EA, E5..FF
    wire [5:0]  code2    = {wd[7:4], cmd_latch[15:14]};
    wire [15:0] addr2    = {wd[1:0], cmd_latch[13:0]};

    assign dma_addr = {rg[23][6:0], dma_src};
    assign ipl      = (vint && rg[1][5]) ? 3'd6 : (hint && rg[0][4]) ? 3'd4 : 3'd0;

    // One word into picture, color or scroll memory
    task put_word(input [3:0] code, input [15:0] ad, input [15:0] w);
        case (code)
            4'd1: begin                                     // an odd address swaps the bytes
                va_ad <= ad[15:2];
                va_we <= ad[1] ? 4'b0011 : 4'b1100;
                va_wd <= ad[0] ? {2{w[7:0], w[15:8]}} : {2{w}};
            end
            4'd3: cram[ad[6:1]] <= {w[11:9], w[7:5], w[3:1]};
            4'd5: if (ad[6:1] < 6'd40) vsram[ad[6:1]] <= w[9:0];
            default: ;
        endcase
    endtask
    task put_byte(input [15:0] ad, input [7:0] b); begin
        va_ad <= ad[15:2];
        va_we <= 4'b1000 >> ad[1:0];
        va_wd <= {4{b}};
    end endtask

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            for (i = 0; i < 24; i = i + 1) rg[i] <= (i == 15) ? 8'd2 : 8'd0;
            cst <= C_IDLE; cmd_pending <= 1'b0; cmd_latch <= 16'd0; cmd_addr <= 16'd0; cmd_code <= 6'd0;
            fill_pending <= 1'b0; cpu_waits <= 1'b0; dma_len <= 17'd0; dma_src <= 16'd0; fill_byte <= 8'd0;
            ovf <= 1'b0; coll <= 1'b0; vint <= 1'b0; hint <= 1'b0; hint_cnt <= 8'd0;
            va_ad <= 14'd0; va_we <= 4'd0; va_wd <= 32'd0;
            cpu_rdata <= 16'd0; cpu_ready <= 1'b0; dma_req <= 1'b0;
        end else begin
            va_we     <= 4'd0;
            cpu_ready <= 1'b0;

            case (cst)
                C_IDLE: if (cpu_cs && !cpu_ready) begin
                    cst       <= C_DONE;
                    if (at_ctrl && !cpu_we) begin
                        cmd_pending <= 1'b0;
                        cpu_rdata   <= {6'b001101, 2'b10, vint, ovf, coll, 1'b0, vblank, hblank, 2'b00};
                        ovf <= 1'b0; coll <= 1'b0;
                    end else if (at_ctrl) begin
                        if (!cmd_pending && wd[15:14] == 2'b10) begin
                            if (wd[12:8] < 5'd24) rg[wd[12:8]] <= wd[7:0];
                            cmd_code <= 6'd0;
                        end else if (!cmd_pending) begin
                            cmd_latch   <= wd;
                            cmd_pending <= 1'b1;
                            cmd_addr    <= {cmd_addr[15:14], wd[13:0]};
                            cmd_code    <= {cmd_code[5:2], wd[15:14]};
                        end else begin
                            cmd_pending <= 1'b0;
                            cmd_addr    <= addr2;
                            cmd_code    <= code2;
                            if (code2[5] && rg[1][4]) begin
                                dma_len <= reg_len;
                                dma_src <= {rg[22], rg[21]};
                                if (!rg[23][7]) begin                 // from cartridge or work RAM
                                    cst <= D_MEM; dma_req <= 1'b1; cpu_waits <= 1'b1;
                                end else if (!rg[23][6])
                                    fill_pending <= 1'b1;             // starts with the next data word
                                else begin
                                    cst <= D_COPY1; cpu_ready <= 1'b1; cpu_waits <= 1'b0;
                                end
                            end
                        end
                    end else if (at_data && cpu_we) begin
                        cmd_pending <= 1'b0;
                        if (fill_pending) begin
                            fill_pending <= 1'b0;
                            put_byte(cmd_addr, wd[7:0]);
                            fill_byte <= wd[15:8];
                            dma_len   <= reg_len;
                            cst <= D_FILL; cpu_ready <= 1'b1; cpu_waits <= 1'b0;
                        end else begin
                            put_word(cmd_code[3:0], cmd_addr, wd);
                            cmd_addr <= next_ad;
                        end
                    end else if (at_data) begin
                        cmd_pending <= 1'b0;
                        va_ad       <= cmd_addr[15:2];
                        cst         <= C_VRD1;
                    end else
                        cpu_rdata <= at_hv ? {vcount, hcnt} : 16'hFFFF;
                end
                C_VRD1: cst <= C_VRD2;
                C_VRD2: begin
                    case (cmd_code[3:0])
                        4'd0: cpu_rdata <= cmd_addr[1] ? va_rd[15:0] : va_rd[31:16];
                        4'd8: cpu_rdata <= {4'd0, cram[cmd_addr[6:1]][8:6], 1'b0, cram[cmd_addr[6:1]][5:3], 1'b0, cram[cmd_addr[6:1]][2:0], 1'b0};
                        4'd4: cpu_rdata <= (cmd_addr[6:1] < 6'd40) ? {6'd0, vsram[cmd_addr[6:1]]} : 16'd0;
                        default: cpu_rdata <= 16'd0;
                    endcase
                    cmd_addr <= next_ad;
                    cst      <= C_DONE;
                end
                C_DONE: begin cpu_ready <= 1'b1; cst <= C_IDLE; end

                D_MEM: if (dma_ack) begin
                    put_word(cmd_code[3:0], cmd_addr, dma_rdata);
                    cmd_addr <= next_ad;
                    dma_src  <= dma_src + 16'd1;                       // stays inside its 128 KB
                    dma_len  <= dma_len - 17'd1;
                    dma_req  <= 1'b0;
                    cst      <= (dma_len == 17'd1) ? D_END : D_STEP;
                end
                D_STEP: begin dma_req <= 1'b1; cst <= D_MEM; end

                D_FILL: begin
                    put_byte({cmd_addr[15:1], ~cmd_addr[0]}, fill_byte);
                    cmd_addr <= next_ad;
                    dma_len  <= dma_len - 17'd1;
                    if (dma_len == 17'd1) cst <= D_END;
                end

                D_COPY1: begin va_ad <= dma_src[15:2]; cst <= D_COPY2; end
                D_COPY2: cst <= D_COPY3;
                D_COPY3: begin
                    put_byte({cmd_addr[15:1], ~cmd_addr[0]}, va_rd[{~dma_src[1], dma_src[0], 3'd0} +: 8]);
                    cmd_addr <= next_ad;
                    dma_src  <= dma_src + 16'd1;
                    dma_len  <= dma_len - 17'd1;
                    cst      <= (dma_len == 17'd1) ? D_END : D_COPY1;
                end

                D_END: begin
                    rg[19] <= 8'd0; rg[20] <= 8'd0;
                    if (!(rg[23][7] && !rg[23][6])) begin rg[21] <= dma_src[7:0]; rg[22] <= dma_src[15:8]; end
                    cpu_ready <= cpu_waits;
                    cpu_waits <= 1'b0;
                    cst       <= C_IDLE;
                end
                default: cst <= C_IDLE;
            endcase

            // While a fill or a copy runs, the CPU may still read the status
            if (dma_busy && !cpu_waits && cpu_cs && !cpu_ready && at_ctrl && !cpu_we && cst != D_END) begin
                cmd_pending <= 1'b0;
                cpu_rdata   <= {6'b001101, 2'b10, vint, ovf, coll, 1'b0, vblank, hblank, 2'b10};
                ovf <= 1'b0; coll <= 1'b0;
                cpu_ready   <= 1'b1;
            end

            if (ovf_set)  ovf  <= 1'b1;
            if (coll_set) coll <= 1'b1;

            // Interrupts
            if (iack && iack_level == 3'd6)      vint <= 1'b0;
            else if (iack && iack_level == 3'd4) hint <= 1'b0;
            if (line_start && line_no == 9'd224) vint <= 1'b1;
            if (line_start && line_no == 9'd0)   hint_cnt <= rg[10];
            if (hblank_start && line_no < 9'd224) begin
                if (hint_cnt == 8'd0) begin hint <= 1'b1; hint_cnt <= rg[10]; end
                else hint_cnt <= hint_cnt - 8'd1;
            end
        end
    end

    // ------------------------------------------------------------------------
    // Drawing one line
    // ------------------------------------------------------------------------
    localparam [4:0]
        R_IDLE = 5'd0,  R_HS1 = 5'd1,  R_HS2 = 5'd2,  R_PLANE = 5'd3, R_T0 = 5'd4,  R_T1 = 5'd5,  R_T2 = 5'd6,
        R_T3   = 5'd7,  R_T4  = 5'd8,  R_T5  = 5'd9,  R_PX    = 5'd10,
        R_S0   = 5'd11, R_S1  = 5'd12, R_S2  = 5'd13, R_S3    = 5'd14, R_S4 = 5'd15, R_S5 = 5'd16, R_S6 = 5'd17, R_S7 = 5'd18, R_SPX = 5'd19, R_SNEXT = 5'd20,
        R_OUT  = 5'd21, R_OUT2 = 5'd22, R_T6 = 5'd23;
    reg [4:0]  rst;
    assign render_busy = (rst != R_IDLE);

    // Registers as they were at the start of the line
    reg        q_h40, q_sh, q_on, q_colv;
    reg [7:0]  q_line;
    reg [5:0]  q_bg;
    reg [2:0]  q_nta, q_ntb;
    reg [4:0]  q_ntw;
    reg [6:0]  q_sat;
    reg [1:0]  q_pw, q_ph;
    reg [7:0]  q_wx, q_wy;
    reg        q_buf;
    reg [9:0]  hs_a, hs_b;

    wire [8:0] width = q_h40 ? 9'd320 : 9'd256;

    // Line memory: {shade[1:0], sprite, priority[1:0], palette and color[5:0]}
    reg  [10:0] lb [0:511];
    reg  [8:0]  x;
    wire [10:0] lb_q = lb[x];

    reg  [1:0]  pass;                  // 0 = plane B, 1 and 2 = plane A and window
    reg  [8:0]  x_end;
    reg         win;
    wire        plane_b = (pass == 2'd0);

    // Where plane A gives way to the window on this line
    wire [7:0]  wy_split = {q_wy[4:0], 3'd0};
    wire        win_line = q_wy[7] ? (q_line >= wy_split) : (q_line < wy_split);
    wire [8:0]  wx_split = ({q_wx[4:0], 4'd0} > width) ? width : {q_wx[4:0], 4'd0};
    wire        win_right = q_wx[7];

    // Position inside the plane
    wire [1:0]  pw_code  = win ? (q_h40 ? 2'd1 : 2'd0) : q_pw;     // 0 = 32, 1 = 64, 2 = 32, 3 = 128 cells
    wire [1:0]  ph_code  = win ? 2'd0 : q_ph;
    wire [9:0]  pw_mask  = (pw_code == 2'd3) ? 10'h3FF : (pw_code == 2'd1) ? 10'h1FF : 10'h0FF;
    wire [9:0]  ph_mask  = (ph_code == 2'd3) ? 10'h3FF : (ph_code == 2'd1) ? 10'h1FF : 10'h0FF;
    wire [5:0]  vs_idx   = {q_colv ? x[8:4] : 5'd0, plane_b};
    reg  [9:0]  vs_q;
    reg  [9:0]  wx_q, wy_q;
    wire [6:0]  cell_x   = wx_q[9:3];
    wire [6:0]  cell_y   = wy_q[9:3];
    wire [13:0] cell_no  = (pw_code == 2'd3) ? {cell_y, cell_x} : (pw_code == 2'd1) ? {1'b0, cell_y, cell_x[5:0]} : {2'b00, cell_y, cell_x[4:0]};
    wire [15:0] nt_base  = win ? {q_ntw, 11'd0} : plane_b ? {q_ntb, 13'd0} : {q_nta, 13'd0};
    wire [15:0] nt_addr  = nt_base + {1'b0, cell_no, 1'b0};
    wire [15:0] entry    = nt_addr[1] ? vb_rd[15:0] : vb_rd[31:16];

    reg         t_pri, t_hf;
    reg  [1:0]  t_pal;
    reg  [31:0] pat;
    wire [2:0]  p_ty     = entry[12] ? ~wy_q[2:0] : wy_q[2:0];
    wire [2:0]  p_tx     = t_hf ? ~wx_q[2:0] : wx_q[2:0];
    wire [3:0]  p_ci     = pat[{~p_tx, 2'b00} +: 4];
    wire [1:0]  t_level  = t_pri ? 2'd2 : 2'd1;
    wire [10:0] under    = plane_b ? 11'd0 : lb_q;
    wire        p_wins   = (p_ci != 4'd0) && (t_level >= under[7:6]);
    wire [1:0]  p_shade  = (q_sh && t_pri) ? 2'd1 : under[10:9];
    wire        p_last   = (x + 9'd1 == x_end);

    // Sprites
    reg  [6:0]  s_idx, s_seen;
    reg  [4:0]  s_count;
    reg  [8:0]  s_pixels;
    reg         s_nonzero;             // a sprite with x != 0 came before: x = 0 now masks the rest
    reg  [1:0]  s_w, s_h;
    reg  [6:0]  s_link;
    reg  [4:0]  s_row;
    reg         s_hf;
    reg  [10:0] s_tile;
    reg  [1:0]  s_col;
    reg  [9:0]  s_x;                   // position + 128
    reg  [2:0]  s_px;
    wire [6:0]  s_max    = q_h40 ? 7'd80 : 7'd64;
    wire [15:0] s_addr   = {q_sat, 9'd0} + {6'd0, s_idx, 3'd0};
    wire [9:0]  s_line   = {2'b00, q_line} + 10'd128 - vb_rd[25:16];
    wire [5:0]  s_height = {({1'b0, vb_rd[9:8]} + 3'd1), 3'd0};
    wire        s_hit    = ({2'b00, q_line} + 10'd128 >= vb_rd[25:16]) && (s_line < {4'd0, s_height});
    wire [1:0]  s_cell   = s_hf ? (s_w - s_col) : s_col;
    wire [10:0] s_step   = (s_h == 2'd0) ? {9'd0, s_cell} : (s_h == 2'd1) ? {8'd0, s_cell, 1'b0} :
                           (s_h == 2'd2) ? {8'd0, s_cell, 1'b0} + {9'd0, s_cell} : {7'd0, s_cell, 2'b00};
    wire [10:0] s_name   = s_tile + s_step + {9'd0, s_row[4:3]};
    wire [9:0]  s_scr    = s_x - 10'd128;
    wire        s_vis    = (s_x >= 10'd128) && (s_scr < {1'b0, width});
    wire [2:0]  s_tx     = s_hf ? ~s_px : s_px;
    wire [3:0]  s_ci     = pat[{~s_tx, 2'b00} +: 4];
    wire        s_dot    = s_vis && (s_ci != 4'd0);
    wire        s_wins   = (t_level >= lb_q[7:6]);
    wire        s_light  = q_sh && (t_pal == 2'd3) && (s_ci == 4'd14);
    wire        s_dark   = q_sh && (t_pal == 2'd3) && (s_ci == 4'd15);
    reg  [10:0] s_new;
    always @* begin
        s_new    = lb_q;
        s_new[8] = 1'b1;
        if (s_wins && s_light) begin
            if (lb_q[10:9] < 2'd2) s_new[10:9] = lb_q[10:9] + 2'd1;
        end else if (s_wins && s_dark) begin
            if (lb_q[10:9] != 2'd0) s_new[10:9] = lb_q[10:9] - 2'd1;
        end else if (s_wins) begin
            s_new[7:0] = {t_level, t_pal, s_ci};
            if (q_sh && (t_pri || s_ci == 4'd14)) s_new[10:9] = 2'd1;
        end
    end

    // Finished line -> line buffer for the screen
    reg  [10:0] obuf [0:1023];
    reg         o_we;
    reg  [8:0]  o_x;
    reg  [5:0]  o_ci;
    reg  [1:0]  o_sh;
    always @(posedge clk) begin
        if (o_we) obuf[{q_buf, o_x}] <= {o_sh, cram[o_ci]};
        px_out <= obuf[{px_buf, px_x}];
    end
    assign backdrop = {(sh_mode && disp_en) ? 2'd0 : 2'd1, cram[rg[7][5:0]]};

    wire lb_we_p = (rst == R_PX);
    wire lb_we_s = (rst == R_SPX) && s_dot && !lb_q[8];
    wire lb_we_o = (rst == R_OUT);                                  // leaves the line empty when the display is off
    always @(posedge clk)
        if (lb_we_p)      lb[x] <= {p_shade, 1'b0, p_wins ? {t_level, t_pal, p_ci} : under[7:0]};
        else if (lb_we_s) lb[x] <= s_new;
        else if (lb_we_o) lb[x] <= 11'd0;

    // x counts pixels on the screen; a sprite may begin left of it
    wire [8:0] hs_line = (rg[11][1:0] == 2'd0) ? 9'd0 : (rg[11][1:0] == 2'd2) ? {1'b0, line_no[7:3], 3'd0} : line_no;

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            rst <= R_IDLE; q_h40 <= 1'b0; q_sh <= 1'b0; q_on <= 1'b0; q_colv <= 1'b0; q_line <= 8'd0; q_bg <= 6'd0;
            q_nta <= 3'd0; q_ntb <= 3'd0; q_ntw <= 5'd0; q_sat <= 7'd0; q_pw <= 2'd0; q_ph <= 2'd0; q_wx <= 8'd0; q_wy <= 8'd0;
            q_buf <= 1'b0; hs_a <= 10'd0; hs_b <= 10'd0; vb_ad <= 14'd0; x <= 9'd0; pass <= 2'd0; x_end <= 9'd0; win <= 1'b0;
            vs_q <= 10'd0; wx_q <= 10'd0; wy_q <= 10'd0; t_pri <= 1'b0; t_hf <= 1'b0; t_pal <= 2'd0; pat <= 32'd0;
            s_idx <= 7'd0; s_seen <= 7'd0; s_count <= 5'd0; s_pixels <= 9'd0; s_nonzero <= 1'b0; s_w <= 2'd0; s_h <= 2'd0;
            s_link <= 7'd0; s_row <= 5'd0; s_hf <= 1'b0; s_tile <= 11'd0; s_col <= 2'd0; s_x <= 10'd0; s_px <= 3'd0;
            o_we <= 1'b0; o_x <= 9'd0; o_ci <= 6'd0; o_sh <= 2'd1; buf_h40 <= 2'b11; ovf_set <= 1'b0; coll_set <= 1'b0;
        end else begin
            ovf_set <= 1'b0; coll_set <= 1'b0; o_we <= 1'b0;
            case (rst)
                R_IDLE: if (line_start && line_no < 9'd224) begin
                    q_h40 <= h40; q_sh <= sh_mode; q_on <= disp_en; q_colv <= rg[11][2]; q_line <= line_no[7:0]; q_bg <= rg[7][5:0];
                    q_nta <= rg[2][5:3]; q_ntb <= rg[4][2:0]; q_ntw <= {rg[3][5:2], rg[3][1] && !h40}; q_sat <= {rg[5][6:1], rg[5][0] && !h40};
                    q_pw <= rg[16][1:0]; q_ph <= rg[16][5:4]; q_wx <= rg[17]; q_wy <= rg[18];
                    q_buf <= line_no[0]; buf_h40[line_no[0]] <= h40;
                    vb_ad <= {rg[13][5:0], 8'd0} + {5'd0, hs_line};
                    x     <= 9'd0;
                    pass  <= 2'd0;
                    rst   <= disp_en ? R_HS1 : R_OUT;
                end
                R_HS1: rst <= R_HS2;
                R_HS2: begin hs_a <= vb_rd[25:16]; hs_b <= vb_rd[9:0]; rst <= R_PLANE; end

                // The next piece of plane B, plane A or window
                R_PLANE: begin
                    rst <= R_T0;
                    case (pass)
                        2'd0: begin x <= 9'd0; x_end <= width; win <= 1'b0; end
                        2'd1: begin
                            x <= 9'd0;
                            win   <= win_line || !win_right;
                            x_end <= win_line ? width : wx_split;
                            if (!win_line && wx_split == 9'd0) rst <= R_PLANE;     // nothing left of the split
                            pass  <= (!win_line && wx_split == 9'd0) ? 2'd2 : 2'd1;
                        end
                        2'd2: begin
                            x <= win_line ? width : wx_split;
                            win   <= win_right;
                            x_end <= width;
                            if (win_line || wx_split == width) begin rst <= R_S0; end
                        end
                        default: rst <= R_S0;
                    endcase
                    if (pass == 2'd2 || pass == 2'd3) begin
                        s_idx <= 7'd0; s_seen <= 7'd0; s_count <= 5'd0; s_pixels <= 9'd0; s_nonzero <= 1'b0;
                    end
                end
                R_T0: begin vs_q <= vsram[vs_idx]; rst <= R_T1; end
                R_T1: begin
                    wx_q <= win ? {1'b0, x} : (({1'b0, x} - (plane_b ? hs_b : hs_a)) & pw_mask);
                    wy_q <= win ? {2'b00, q_line} : (({2'b00, q_line} + vs_q) & ph_mask);
                    rst  <= R_T2;
                end
                R_T2: begin vb_ad <= nt_addr[15:2]; rst <= R_T3; end
                R_T3: rst <= R_T4;
                R_T4: begin
                    t_pri <= entry[15]; t_pal <= entry[14:13]; t_hf <= entry[11];
                    vb_ad <= {entry[10:0], p_ty};
                    rst   <= R_T5;
                end
                R_T5: rst <= R_T6;
                R_T6: begin pat <= vb_rd; rst <= R_PX; end
                R_PX: begin
                    x    <= x + 9'd1;
                    wx_q <= wx_q + 10'd1;
                    if (p_last) begin pass <= pass + 2'd1; rst <= R_PLANE; end
                    else if (wx_q[2:0] == 3'd7 || (q_colv && !win && x[3:0] == 4'd15)) rst <= R_T0;
                end

                // Sprites, in the order of their links
                R_S0: begin
                    vb_ad <= s_addr[15:2];
                    rst   <= R_S1;
                end
                R_S1: rst <= R_S2;
                R_S2: begin
                    s_seen <= s_seen + 7'd1;
                    s_w <= vb_rd[11:10]; s_h <= vb_rd[9:8]; s_link <= vb_rd[6:0]; s_row <= s_line[4:0];
                    vb_ad <= {s_addr[15:3], 1'b1};
                    if (!s_hit) rst <= R_SNEXT;
                    else begin
                        s_count <= s_count + 5'd1;
                        if (s_count >= (q_h40 ? 5'd20 : 5'd16) || s_pixels >= width) begin
                            ovf_set <= 1'b1; x <= 9'd0; rst <= R_OUT;
                        end else begin
                            s_pixels <= s_pixels + {3'd0, ({1'b0, vb_rd[11:10]} + 3'd1), 3'd0};
                            rst <= R_S3;
                        end
                    end
                end
                R_S3: rst <= R_S4;
                R_S4: begin
                    t_pri <= vb_rd[31]; t_pal <= vb_rd[30:29]; s_hf <= vb_rd[27]; s_tile <= vb_rd[26:16];
                    if (vb_rd[28]) s_row <= {s_h, 3'd7} - s_row;
                    s_x   <= {1'b0, vb_rd[8:0]};
                    s_col <= 2'd0;
                    if (vb_rd[8:0] == 9'd0 && s_nonzero) begin x <= 9'd0; rst <= R_OUT; end
                    else begin
                        if (vb_rd[8:0] != 9'd0) s_nonzero <= 1'b1;
                        rst <= R_S5;
                    end
                end
                R_S5: begin vb_ad <= {s_name, s_row[2:0]}; rst <= R_S6; end
                R_S6: begin x <= s_scr[8:0]; s_px <= 3'd0; rst <= R_S7; end
                R_S7: begin pat <= vb_rd; rst <= R_SPX; end
                R_SPX: begin
                    if (s_dot && lb_q[8]) coll_set <= 1'b1;
                    x <= x + 9'd1; s_x <= s_x + 10'd1; s_px <= s_px + 3'd1;
                    if (s_px == 3'd7) begin
                        s_col <= s_col + 2'd1;
                        rst   <= (s_col == s_w) ? R_SNEXT : R_S5;
                    end
                end
                R_SNEXT: begin
                    s_idx <= s_link;
                    x     <= 9'd0;
                    rst   <= (s_link == 7'd0 || s_link >= s_max || s_seen >= s_max) ? R_OUT : R_S0;
                end

                // Colors: into the line buffer for the screen
                R_OUT: begin
                    o_we <= 1'b1; o_x <= x;
                    o_ci <= (q_on && lb_q[5:0] != 6'd0) ? lb_q[5:0] : q_bg;
                    o_sh <= (q_on && q_sh) ? lb_q[10:9] : 2'd1;
                    x    <= x + 9'd1;
                    if (x + 9'd1 == width) rst <= R_OUT2;
                end
                R_OUT2: rst <= R_IDLE;
                default: rst <= R_IDLE;
            endcase
        end
    end
endmodule

// Byte-wide memory with a read/write port and a read port (block RAM)
module jes68k_gen_dpram8 #(parameter AW = 14) (
    input  wire          clk,
    input  wire [AW-1:0] a_ad,
    input  wire          a_we,
    input  wire [7:0]    a_wd,
    output reg  [7:0]    a_rd,
    input  wire [AW-1:0] b_ad,
    output reg  [7:0]    b_rd
);
    reg [7:0] mem [0:(1<<AW)-1];
    always @(posedge clk) begin
        if (a_we) mem[a_ad] <= a_wd;
        a_rd <= mem[a_ad];
    end
    always @(posedge clk) b_rd <= mem[b_ad];
endmodule
