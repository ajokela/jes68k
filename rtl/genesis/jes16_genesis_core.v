// ============================================================================
// JES-68K — the chips of a Sega Genesis around the real MC68030
//
//   68030 bus -> jes16_gen_bus -> cartridge and battery RAM (SDRAM), 64 KB work
//   RAM (block RAM), picture chip, Z80 with its 8 KB, YM2612, SN76489, joypads
//
// The 68030 is faster than the console's 68000, so each word that it moves takes
// four clocks of 7.67 MHz, as there. It may catch up by a few words after an
// instruction without bus accesses.
//
// The game lies in SDRAM as firmware/rp2350_sysctrl/include/jes16_genesis_boot.h
// says. hold = 1: the boot menu is on the screen and everything here is reset.
// ============================================================================
`timescale 1ns/1ps

module jes16_genesis_core (
    input  wire        clk_sys,          // 50 MHz
    input  wire        clk_bus,          // 100 MHz, same PLL
    input  wire        rst_n,
    input  wire        rst_bus_n,
    input  wire        hold,

    input  wire [31:0] cpu_a,
    input  wire [31:0] cpu_d_out,
    output wire [31:0] cpu_d_in,
    output wire        fpga_d_oe,
    input  wire        cpu_rw,
    input  wire        cpu_as_n,
    input  wire        cpu_ds_n,
    input  wire [1:0]  cpu_siz,
    input  wire [2:0]  cpu_fc,
    input  wire        cpu_rmc_n,
    output wire        cpu_data_dir,
    output wire        cpu_data_oe_n,
    output wire        cpu_dsack0_n,
    output wire        cpu_dsack1_n,
    output wire        cpu_berr_n,
    output wire        cpu_ciin_n,
    output wire        cpu_avec_n,
    output reg  [2:0]  ipl_n,

    // SDRAM: the CPU's own port, transfers to the picture chip, the Z80
    output reg         cpu_req,
    output reg         cpu_we,
    output reg  [24:0] cpu_word_addr,
    output reg  [3:0]  cpu_be,
    output reg  [31:0] cpu_wdata,
    input  wire        cpu_ack,
    output reg         dma_req,
    output reg  [24:0] dma_word_addr,
    input  wire        dma_ack,
    output reg         z80_req,
    output reg  [24:0] z80_word_addr,
    input  wire        z80_ack,
    input  wire [31:0] sdram_rdata,

    input  wire [11:0] pad1,             // JES16_PAD_* bits, 1 = pressed
    input  wire [11:0] pad2,

    input  wire [9:0]  pix_x,
    input  wire [9:0]  pix_y,
    output wire [7:0]  vid_r,
    output wire [7:0]  vid_g,
    output wire [7:0]  vid_b,
    input  wire        pcm_req,
    output wire [15:0] pcm_left,
    output wire [15:0] pcm_right,
    output wire        z80_runs
);
    // While the menu holds the CPU, all chips here stay in reset
    reg core_rst_n;
    always @(posedge clk_sys or negedge rst_n)
        if (!rst_n) core_rst_n <= 1'b0;
        else        core_rst_n <= !hold;

    // ------------------------------------------------------------------------
    // The game's parameters, read from SDRAM before the CPU gets its first answer
    // ------------------------------------------------------------------------
    localparam [24:0] PARAM_WORD = 25'h0204000;                  // 0x00810000 / 4
    reg         ready, game_ok;
    reg  [2:0]  p_no;
    reg  [23:0] rom_size, bram_first, bram_last;
    reg         bram_there, is_pal, is_japan;

    // ------------------------------------------------------------------------
    // CPU bus
    // ------------------------------------------------------------------------
    wire        c_req, c_we, c_rmw;
    wire [23:0] c_addr;
    wire [3:0]  c_be;
    wire [1:0]  c_be16;
    wire [31:0] c_wdata;
    reg         c_done, c_port16;
    reg  [31:0] c_rdata;
    wire        iack_req;
    wire [2:0]  iack_level;
    reg         iack_done, iack;

    jes16_gen_bus u_bus (
        .clk(clk_bus), .rst_n(rst_bus_n), .hold(hold),
        .cpu_a(cpu_a), .cpu_d_out(cpu_d_out), .cpu_d_in(cpu_d_in), .fpga_d_oe(fpga_d_oe), .cpu_rw(cpu_rw), .cpu_as_n(cpu_as_n), .cpu_ds_n(cpu_ds_n),
        .cpu_siz(cpu_siz), .cpu_fc(cpu_fc), .cpu_rmc_n(cpu_rmc_n), .cpu_data_dir(cpu_data_dir), .cpu_data_oe_n(cpu_data_oe_n),
        .cpu_dsack0_n(cpu_dsack0_n), .cpu_dsack1_n(cpu_dsack1_n), .cpu_berr_n(cpu_berr_n), .cpu_ciin_n(cpu_ciin_n), .cpu_avec_n(cpu_avec_n),
        .c_req(c_req), .c_we(c_we), .c_rmw(c_rmw), .c_addr(c_addr), .c_be(c_be), .c_be16(c_be16), .c_wdata(c_wdata),
        .c_done(c_done), .c_rdata(c_rdata), .c_port16(c_port16),
        .iack_req(iack_req), .iack_level(iack_level), .iack_done(iack_done)
    );

    always @(posedge clk_sys or negedge core_rst_n)
        if (!core_rst_n) begin iack <= 1'b0; iack_done <= 1'b0; end
        else begin iack <= iack_req && !iack_done; iack_done <= iack_req; end

    // Cartridge address -> SDRAM, with the bank registers of large cartridges
    reg  [3:0]  bank [0:7];
    reg         bram_on, bram_lock;
    function [22:0] banked(input [21:0] a); banked = {bank[a[21:19]], a[18:0]}; endfunction

    wire [22:0] c_rom    = banked(c_addr[21:0]);
    wire        at_cart  = (c_addr[23:22] == 2'b00);
    wire        at_bram  = (c_addr[23:16] == 8'h20) && (bram_on || (bram_there && rom_size <= 24'h200000));
    wire        at_wram  = (c_addr[23:21] == 3'b111);
    wire        at_vdp   = ((c_addr & 24'hE700E0) == 24'hC00000);
    wire        at_z80   = (c_addr[23:16] == 8'hA0);
    wire        at_io    = (c_addr[23:5] == 19'h50800);          // A10000..A1001F
    wire        at_busrq = (c_addr[23:8] == 16'hA111);
    wire        at_zrst  = (c_addr[23:8] == 16'hA112);
    wire        at_bank  = (c_addr[23:4] == 20'hA130F);
    wire [15:0] c_w16    = c_wdata[31:16];
    wire [7:0]  c_odd    = c_w16[7:0];

    // ------------------------------------------------------------------------
    // Work RAM: one port for the CPU, one for transfers and the Z80
    // ------------------------------------------------------------------------
    wire [31:0] wa_rd, wb_rd;
    reg  [3:0]  wa_we;
    reg  [13:0] wb_ad;
    reg  [3:0]  wb_we;
    reg  [7:0]  wb_wd;
    genvar g;
    generate for (g = 0; g < 4; g = g + 1) begin : wram
        jes16_gen_tdpram8 #(.AW(14)) u_wram (.clk(clk_sys),
            .a_ad(c_addr[15:2]), .a_we(wa_we[g]), .a_wd(c_wdata[g*8 +: 8]), .a_rd(wa_rd[g*8 +: 8]),
            .b_ad(wb_ad), .b_we(wb_we[g]), .b_wd(wb_wd), .b_rd(wb_rd[g*8 +: 8]));
    end endgenerate

    // ------------------------------------------------------------------------
    // Picture
    // ------------------------------------------------------------------------
    reg         vdp_cs;
    wire [15:0] vdp_rdata;
    wire        vdp_ready;
    wire        v_dma_req;
    wire [22:0] v_dma_addr;
    reg  [15:0] v_dma_rdata;
    reg         v_dma_ack;
    wire        line_start, hblank_start, hblank;
    wire [8:0]  line_no;
    wire [7:0]  hcnt;
    wire [2:0]  ipl;
    wire [8:0]  px_x;
    wire        px_buf;
    wire [10:0] px_out, backdrop;
    wire [1:0]  buf_h40;

    jes16_gen_vdp u_vdp (
        .clk(clk_sys), .rst_n(core_rst_n),
        .cpu_cs(vdp_cs), .cpu_we(c_we), .cpu_addr(c_addr[4:1]), .cpu_be(c_be16), .cpu_wdata(c_w16), .cpu_rdata(vdp_rdata), .cpu_ready(vdp_ready),
        .dma_req(v_dma_req), .dma_addr(v_dma_addr), .dma_rdata(v_dma_rdata), .dma_ack(v_dma_ack),
        .line_start(line_start), .line_no(line_no), .hblank_start(hblank_start), .hblank(hblank), .hcnt(hcnt),
        .ipl(ipl), .iack(iack), .iack_level(iack_level),
        .px_x(px_x), .px_buf(px_buf), .px_out(px_out), .buf_h40(buf_h40), .backdrop(backdrop), .render_busy()
    );
    jes16_gen_video u_video (
        .clk(clk_sys), .rst_n(rst_n), .pix_x(pix_x), .pix_y(pix_y), .h40(buf_h40[line_no[0]]),
        .line_start(line_start), .line_no(line_no), .hblank_start(hblank_start), .hblank(hblank), .hcnt(hcnt),
        .px_x(px_x), .px_buf(px_buf), .px_out(px_out), .buf_h40(buf_h40), .backdrop(backdrop), .vid_r(vid_r), .vid_g(vid_g), .vid_b(vid_b)
    );
    always @(posedge clk_sys or negedge core_rst_n)
        if (!core_rst_n) ipl_n <= 3'b111;
        else             ipl_n <= ~ipl;

    // ------------------------------------------------------------------------
    // Z80
    // ------------------------------------------------------------------------
    reg         z_busreq, z_run;         // A11100, A11200
    wire        z_busack;
    wire        z_free = z_busreq && (z_busack || !z_run);       // the CPU may use its bus
    wire        z_req, z_we, z_io;
    wire [15:0] z_addr;
    wire [7:0]  z_wdata;
    reg  [7:0]  z_rdata;
    reg         z_ack;
    reg  [8:0]  z_bank;
    reg  [31:0] z_frac;                  // 3579545 Hz out of 50 MHz
    reg  [1:0]  z_skip;                  // the 68000's bus costs it three clocks
    reg         z_tick, z_cen;
    assign z80_runs = z_run && !z_busreq;

    jes16_gen_z80 u_z80 (
        .clk(clk_sys), .rst_n(core_rst_n), .z_reset(!z_run), .cen(z_cen), .busreq(z_busreq), .busack(z_busack),
        .irq(line_no == 9'd224), .nmi(1'b0),
        .req(z_req), .we(z_we), .addr(z_addr), .wdata(z_wdata), .rdata(z_rdata), .ack(z_ack), .io(z_io),
        .instr_done(), .instr_cycles(), .halted()
    );

    reg         za_we, zb_we;
    wire [7:0]  za_rd, zb_rd;
    wire [15:0] c_za = {c_addr[15:1], !c_be16[1]};               // a word access uses its upper byte
    wire [7:0]  c_zd = c_be16[1] ? c_w16[15:8] : c_w16[7:0];
    jes16_gen_tdpram8 #(.AW(13)) u_zram (.clk(clk_sys),
        .a_ad(z_addr[12:0]), .a_we(za_we), .a_wd(z_wdata), .a_rd(za_rd),
        .b_ad(c_za[12:0]), .b_we(zb_we), .b_wd(c_zd), .b_rd(zb_rd));

    // ------------------------------------------------------------------------
    // Sound: both processors write to both chips
    // ------------------------------------------------------------------------
    reg         ym_wr, psg_wr;
    reg  [1:0]  ym_addr;
    reg  [7:0]  snd_data;
    wire [7:0]  ym_status;
    jes16_gen_sound u_sound (
        .clk(clk_sys), .rst_n(core_rst_n), .ym_reset(!z_run),
        .ym_wr(ym_wr), .ym_addr(ym_addr), .psg_wr(psg_wr), .wdata(snd_data), .ym_status(ym_status),
        .pcm_req(pcm_req), .pcm_left(pcm_left), .pcm_right(pcm_right)
    );

    // ------------------------------------------------------------------------
    // Joypads: three or six buttons; the third pulse on TH within 1.5 ms shows the rest
    // ------------------------------------------------------------------------
    reg  [7:0]  io_data [0:2];
    reg  [7:0]  io_ctrl [0:2];
    reg  [1:0]  th_q;
    reg  [2:0]  th_cnt [0:1];
    reg  [16:0] th_tmo [0:1];
    wire [1:0]  th = {io_ctrl[1][6] ? io_data[1][6] : 1'b1, io_ctrl[0][6] ? io_data[0][6] : 1'b1};

    // Pad bits: 0 up, 1 down, 2 left, 3 right, 4 B, 5 C, 6 A, 7 Start, 8 Z, 9 Y, 10 X, 11 Mode
    function [5:0] pad_lines(input [11:0] b, input t, input [2:0] n);
        if (t)               pad_lines = (n == 3'd3) ? ~{b[5], b[4], b[11:8]} : ~{b[5:0]};
        else if (n == 3'd3)  pad_lines = {~b[7], ~b[6], 4'b0000};
        else if (n >= 3'd4)  pad_lines = {~b[7], ~b[6], 4'b1111};
        else                 pad_lines = {~b[7], ~b[6], 2'b00, ~b[1:0]};
    endfunction
    wire [7:0] line0 = {1'b1, th[0], pad_lines(pad1, th[0], th_cnt[0])};
    wire [7:0] line1 = {1'b1, th[1], pad_lines(pad2, th[1], th_cnt[1])};
    wire [7:0] port0 = (io_data[0] & {1'b1, io_ctrl[0][6:0]}) | (line0 & ~{1'b1, io_ctrl[0][6:0]});
    wire [7:0] port1 = (io_data[1] & {1'b1, io_ctrl[1][6:0]}) | (line1 & ~{1'b1, io_ctrl[1][6:0]});
    wire [7:0] port2 = (io_data[2] & {1'b1, io_ctrl[2][6:0]}) | (8'h7F & ~{1'b1, io_ctrl[2][6:0]});

    integer k;
    always @(posedge clk_sys or negedge core_rst_n)
        if (!core_rst_n) begin
            th_q <= 2'b11;
            for (k = 0; k < 2; k = k + 1) begin th_cnt[k] <= 3'd0; th_tmo[k] <= 17'd0; end
        end else begin
            th_q <= th;
            for (k = 0; k < 2; k = k + 1)
                if (th_q[k] && !th[k]) begin
                    th_tmo[k] <= 17'd77000;
                    if (th_cnt[k] < 3'd4) th_cnt[k] <= th_cnt[k] + 3'd1;
                end else if (th_tmo[k] != 17'd0) th_tmo[k] <= th_tmo[k] - 17'd1;
                else th_cnt[k] <= 3'd0;
        end

    // ------------------------------------------------------------------------
    // CPU accesses
    // ------------------------------------------------------------------------
    localparam [3:0] S_PARAM = 4'd0, S_IDLE = 4'd1, S_RAM1 = 4'd2, S_RAM2 = 4'd3, S_SDRAM = 4'd4, S_VDP = 4'd5, S_ZRAM1 = 4'd6, S_ZRAM2 = 4'd7,
                     S_PACE = 4'd8, S_DONE = 4'd9;
    localparam signed [17:0] WORD_TIME = 18'sd6675;               // 4 clocks of 7670454 Hz in 1/256 of 20 ns
    localparam signed [17:0] CREDIT    = -18'sd13350;             // two words
    reg [3:0]  st;
    reg signed [17:0] debt;
    reg        c_cart;                                            // the address is inside the cartridge
    wire       long_word = !c_port16 && (c_be[3:2] != 2'b00) && (c_be[1:0] != 2'b00);
    reg  [7:0] io_rd;
    always @* case (c_addr[4:1])
        4'd0: io_rd = {!is_japan, is_pal, 1'b1, 5'd0};
        4'd1: io_rd = port0;
        4'd2: io_rd = port1;
        4'd3: io_rd = port2;
        4'd4: io_rd = io_ctrl[0];
        4'd5: io_rd = io_ctrl[1];
        4'd6: io_rd = io_ctrl[2];
        default: io_rd = 8'h00;
    endcase

    integer i;
    reg        c_ym_wr, c_psg_wr;                                 // from the CPU, one clock
    always @(posedge clk_sys or negedge core_rst_n) begin
        if (!core_rst_n) begin
            st <= S_PARAM; ready <= 1'b0; game_ok <= 1'b0; p_no <= 3'd0; rom_size <= 24'h400000; bram_first <= 24'd0; bram_last <= 24'd0;
            bram_there <= 1'b0; is_pal <= 1'b0; is_japan <= 1'b0; c_done <= 1'b0; c_port16 <= 1'b0; c_rdata <= 32'd0; c_cart <= 1'b0;
            for (i = 0; i < 8; i = i + 1) bank[i] <= i[3:0];
            for (i = 0; i < 3; i = i + 1) begin io_data[i] <= 8'd0; io_ctrl[i] <= 8'd0; end
            bram_on <= 1'b0; bram_lock <= 1'b0; z_busreq <= 1'b0; z_run <= 1'b0; debt <= 18'sd0;
            wa_we <= 4'd0; zb_we <= 1'b0; vdp_cs <= 1'b0; c_ym_wr <= 1'b0; c_psg_wr <= 1'b0;
            cpu_req <= 1'b0; cpu_we <= 1'b0; cpu_word_addr <= 25'd0; cpu_be <= 4'd0; cpu_wdata <= 32'd0;
        end else begin
            wa_we <= 4'd0; zb_we <= 1'b0; c_ym_wr <= 1'b0; c_psg_wr <= 1'b0;
            if (debt > CREDIT) debt <= debt - 18'sd256;
            case (st)
                S_PARAM: if (cpu_ack) begin
                    cpu_req <= 1'b0;
                    p_no    <= p_no + 3'd1;
                    case (p_no)
                        3'd0: game_ok <= (sdram_rdata == 32'h4A47454E);
                        3'd2: if (game_ok) rom_size <= sdram_rdata[23:0];
                        3'd3: bram_first <= sdram_rdata[23:0];
                        3'd4: bram_last  <= sdram_rdata[23:0];
                        3'd5: if (game_ok) {is_japan, is_pal, bram_there} <= sdram_rdata[2:0];
                        default: ;
                    endcase
                    if (p_no == 3'd5) begin ready <= 1'b1; st <= S_IDLE; end
                end else if (!cpu_req) begin
                    cpu_req <= 1'b1; cpu_we <= 1'b0; cpu_be <= 4'hF; cpu_word_addr <= PARAM_WORD + {22'd0, p_no};
                end

                S_IDLE: if (c_req && !c_done) begin
                    c_port16 <= 1'b1;
                    c_rdata  <= 32'hFFFF_FFFF;                     // nobody there
                    st       <= S_PACE;
                    cpu_we   <= 1'b0; cpu_be <= c_be; cpu_wdata <= c_wdata;
                    if (at_cart) begin
                        c_port16 <= 1'b0;
                        c_cart   <= at_bram || ({1'b0, c_rom} < rom_size);
                        cpu_word_addr <= at_bram ? {2'b00, 9'h080, c_addr[15:2]} : {4'd0, c_rom[22:2]};
                        cpu_we   <= c_we;
                        if (!c_we || (at_bram && !bram_lock && !c_rmw)) begin cpu_req <= 1'b1; st <= S_SDRAM; end
                    end else if (at_wram) begin
                        c_port16 <= 1'b0;
                        if (c_we && !c_rmw) wa_we <= c_be;         // TAS reads but never writes on this console
                        st <= S_RAM1;
                    end else if (at_vdp && !c_addr[4]) begin
                        vdp_cs <= 1'b1; st <= S_VDP;
                    end else if (at_vdp) begin
                        c_psg_wr <= c_we && !c_addr[3] && c_be16[0];
                    end else if (at_z80) begin
                        zb_we   <= c_we && !c_za[15] && !c_za[14];
                        c_ym_wr <= c_we && (c_za[15:13] == 3'b010);
                        if (c_we && c_za[15:8] == 8'h7F) c_psg_wr <= c_za[4] && !c_za[3] && c_za[0];
                        st <= S_ZRAM1;
                    end else if (at_io) begin
                        c_rdata <= {4{io_rd}};
                        if (c_we && c_be16[0]) case (c_addr[4:1])
                            4'd1: io_data[0] <= c_odd;
                            4'd2: io_data[1] <= c_odd;
                            4'd3: io_data[2] <= c_odd;
                            4'd4: io_ctrl[0] <= c_odd;
                            4'd5: io_ctrl[1] <= c_odd;
                            4'd6: io_ctrl[2] <= c_odd;
                            default: ;
                        endcase
                    end else if (at_busrq) begin
                        c_rdata <= {2{7'd0, !z_free, 8'd0}};
                        if (c_we && c_be16[1]) z_busreq <= c_w16[8];
                    end else if (at_zrst) begin
                        c_rdata <= {2{7'd0, z_run, 8'd0}};
                        if (c_we && c_be16[1]) z_run <= c_w16[8];
                    end else if (at_bank && c_we && c_be16[0]) begin
                        if (c_addr[3:1] == 3'd0) {bram_lock, bram_on} <= c_odd[1:0];
                        else bank[c_addr[3:1]] <= c_odd[3:0];
                    end
                end

                S_RAM1: st <= S_RAM2;
                S_RAM2: begin c_rdata <= wa_rd; st <= S_PACE; end
                S_SDRAM: if (cpu_ack) begin
                    cpu_req <= 1'b0; cpu_we <= 1'b0;
                    c_rdata <= c_cart ? sdram_rdata : 32'd0;
                    st      <= S_PACE;
                end
                S_VDP: if (vdp_ready) begin vdp_cs <= 1'b0; c_rdata <= {2{vdp_rdata}}; st <= S_PACE; end
                S_ZRAM1: st <= S_ZRAM2;
                S_ZRAM2: begin
                    c_rdata <= !c_za[15] && !c_za[14] ? {4{zb_rd}} : (c_za[15:13] == 3'b010) ? {4{ym_status}} : 32'hFFFF_FFFF;
                    st <= S_PACE;
                end
                S_PACE: if (debt <= 18'sd0) begin
                    debt   <= debt + (long_word ? 18'sd2 * WORD_TIME : WORD_TIME) - 18'sd256;
                    c_done <= 1'b1;
                    st     <= S_DONE;
                end
                S_DONE: if (!c_req) begin c_done <= 1'b0; st <= S_IDLE; end
                default: st <= S_IDLE;
            endcase
        end
    end

    // ------------------------------------------------------------------------
    // Transfers to the picture chip: from the cartridge two words at a time
    // ------------------------------------------------------------------------
    wire [23:0] vd_a   = {v_dma_addr, 1'b0};
    wire [22:0] vd_rom = banked(vd_a[21:0]);
    reg  [2:0]  dst;
    reg         d_held;                  // d_word holds the cartridge word d_tag
    reg  [20:0] d_tag;
    reg  [31:0] d_word;

    // Second port of the work RAM: transfers go first, the CPU is waiting for them
    reg         zw_req, zw_ack;          // the Z80's turn
    wire [15:0] zw_ad  = {z_bank[0], z_addr[14:0]};
    reg         d_ram_req;
    reg  [1:0]  wb_st;
    reg         d_ram_ack, wb_for_z;
    always @(posedge clk_sys or negedge core_rst_n)
        if (!core_rst_n) begin
            wb_ad <= 14'd0; wb_we <= 4'd0; wb_wd <= 8'd0; wb_st <= 2'd0; d_ram_ack <= 1'b0; zw_ack <= 1'b0; wb_for_z <= 1'b0;
        end else begin
            wb_we <= 4'd0; d_ram_ack <= 1'b0; zw_ack <= 1'b0;
            case (wb_st)
                2'd0: if (d_ram_req && !d_ram_ack) begin wb_ad <= vd_a[15:2]; wb_for_z <= 1'b0; wb_st <= 2'd1; end
                      else if (zw_req && !zw_ack) begin
                          wb_ad <= zw_ad[15:2]; wb_wd <= z_wdata; wb_we <= z_we ? 4'b1000 >> zw_ad[1:0] : 4'd0; wb_for_z <= 1'b1; wb_st <= 2'd1;
                      end
                2'd1: wb_st <= 2'd2;
                default: begin d_ram_ack <= !wb_for_z; zw_ack <= wb_for_z; wb_st <= 2'd0; end    // wb_rd stands still
            endcase
        end

    always @(posedge clk_sys or negedge core_rst_n)
        if (!core_rst_n) begin
            dst <= 3'd0; d_held <= 1'b0; d_tag <= 21'd0; d_word <= 32'd0; dma_req <= 1'b0; dma_word_addr <= 25'd0; d_ram_req <= 1'b0; v_dma_rdata <= 16'd0; v_dma_ack <= 1'b0;
        end else begin
            v_dma_ack <= 1'b0;
            if (vdp_cs == 1'b0) d_held <= 1'b0;                    // the CPU may change banks between transfers
            case (dst)
                3'd0: if (v_dma_req && !v_dma_ack) begin
                    if (vd_a[23:21] == 3'b111) begin d_ram_req <= 1'b1; dst <= 3'd1; end
                    else if (vd_a[23:22] != 2'b00 || {1'b0, vd_rom} >= rom_size) begin v_dma_rdata <= 16'd0; v_dma_ack <= 1'b1; end
                    else if (d_held && d_tag == vd_rom[22:2]) begin v_dma_rdata <= vd_rom[1] ? d_word[15:0] : d_word[31:16]; v_dma_ack <= 1'b1; end
                    else begin dma_req <= 1'b1; dma_word_addr <= {4'd0, vd_rom[22:2]}; d_tag <= vd_rom[22:2]; dst <= 3'd2; end
                end
                3'd1: if (d_ram_ack) begin d_ram_req <= 1'b0; v_dma_rdata <= vd_a[1] ? wb_rd[15:0] : wb_rd[31:16]; v_dma_ack <= 1'b1; dst <= 3'd0; end
                3'd2: if (dma_ack) begin
                    dma_req <= 1'b0; d_word <= sdram_rdata; d_held <= 1'b1;
                    v_dma_rdata <= vd_rom[1] ? sdram_rdata[15:0] : sdram_rdata[31:16]; v_dma_ack <= 1'b1; dst <= 3'd0;
                end
                default: dst <= 3'd0;
            endcase
        end

    // ------------------------------------------------------------------------
    // The Z80's accesses
    // ------------------------------------------------------------------------
    localparam [2:0] Z_IDLE = 3'd0, Z_RAM = 3'd1, Z_RAM2 = 3'd2, Z_CART = 3'd3, Z_WORK = 3'd4, Z_ACK = 3'd5;
    reg  [2:0]  zst;
    wire [23:0] z_68k  = {z_bank, z_addr[14:0]};
    wire [22:0] z_rom  = banked(z_68k[21:0]);
    wire        z_ym   = (z_addr[15:13] == 3'b010);
    wire        z_vdp  = (z_addr[15:8] == 8'h7F);
    wire [32:0] z_sum  = {1'b0, z_frac} + 33'd307480574;           // 3579545 / 50000000 * 2^32
    always @(posedge clk_sys or negedge core_rst_n)
        if (!core_rst_n) begin
            zst <= Z_IDLE; z_ack <= 1'b0; z_rdata <= 8'hFF; z_bank <= 9'd0; za_we <= 1'b0; z80_req <= 1'b0; z80_word_addr <= 25'd0; zw_req <= 1'b0;
            z_frac <= 32'd0; z_tick <= 1'b0; z_cen <= 1'b0; z_skip <= 2'd0; ym_wr <= 1'b0; psg_wr <= 1'b0; ym_addr <= 2'd0; snd_data <= 8'd0;
        end else begin
            {z_tick, z_frac} <= z_sum;
            z_cen <= z_tick && (z_skip == 2'd0);
            if (z_tick && z_skip != 2'd0) z_skip <= z_skip - 2'd1;
            z_ack <= 1'b0; za_we <= 1'b0; ym_wr <= 1'b0; psg_wr <= 1'b0;
            if (!z_run) z_bank <= 9'd0;

            // The CPU's writes to the sound chips go first; the Z80 waits one clock
            if (c_ym_wr || c_psg_wr) begin
                ym_wr <= c_ym_wr; psg_wr <= c_psg_wr; ym_addr <= c_za[1:0]; snd_data <= at_vdp ? c_odd : c_zd;
            end
            case (zst)
                Z_IDLE: if (z_req && !z_ack) begin
                    z_rdata <= 8'hFF;
                    if (z_io) zst <= Z_ACK;
                    else if (!z_addr[15] && !z_addr[14]) begin za_we <= z_we; zst <= Z_RAM; end
                    else if (z_ym || z_vdp) begin
                        if (!(c_ym_wr || c_psg_wr)) begin
                            ym_wr  <= z_we && z_ym; psg_wr <= z_we && z_vdp && z_addr[4] && !z_addr[3] && z_addr[0];
                            ym_addr <= z_addr[1:0]; snd_data <= z_wdata;
                            z_rdata <= z_ym ? ym_status : (z_addr[4:0] == 5'h08) ? line_no[7:0] : (z_addr[4:0] == 5'h09) ? hcnt : 8'hFF;
                            zst <= Z_ACK;
                        end
                    end else if (z_addr[15]) begin
                        z_skip <= 2'd3;
                        if (z_68k[23:21] == 3'b111) begin zw_req <= 1'b1; zst <= Z_WORK; end
                        else if (z_68k[23:22] == 2'b00 && !z_we && {1'b0, z_rom} < rom_size) begin z80_req <= 1'b1; z80_word_addr <= {4'd0, z_rom[22:2]}; zst <= Z_CART; end
                        else zst <= Z_ACK;
                    end else begin
                        if (z_we && z_addr[15:8] == 8'h60) z_bank <= {z_wdata[0], z_bank[8:1]};
                        zst <= Z_ACK;
                    end
                end
                Z_RAM:  zst <= Z_RAM2;
                Z_RAM2: begin z_rdata <= za_rd; zst <= Z_ACK; end
                Z_CART: if (z80_ack) begin z80_req <= 1'b0; z_rdata <= sdram_rdata[{~z_rom[1:0], 3'd0} +: 8]; zst <= Z_ACK; end
                Z_WORK: if (zw_ack) begin zw_req <= 1'b0; z_rdata <= wb_rd[{~zw_ad[1:0], 3'd0} +: 8]; zst <= Z_ACK; end
                Z_ACK:  begin z_ack <= 1'b1; zst <= Z_IDLE; end
                default: zst <= Z_IDLE;
            endcase
        end
endmodule

// Byte-wide memory with two read/write ports (block RAM)
module jes16_gen_tdpram8 #(parameter AW = 14) (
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
