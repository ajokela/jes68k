// ============================================================================
// JES-68K — the chips of a TI-89, TI-89 Titanium, TI-92 Plus or Voyage 200
// around the real MC68030
//
//   68030 bus -> jes68k_m68030_port -> flash memory and RAM (both in SDRAM),
//   ports with timers, keys, clock and sound, display (jes68k_ti_lcd)
//
// The calculator's software was written for the MC68000 and runs in the 68030's
// user mode. A small helper program (boot/ti68k_monitor) sits in block RAM at
// $80000000, seen in supervisor mode only, and carries out what the 68030 does
// not allow there. Every other access reaches the calculator, which decodes 24
// address bits. The MC68882 stays silent: on a calculator its instructions trap.
//
// Each word that the 68030 moves takes four clocks of 12 MHz, as on the
// calculator; it may catch up by two words. The helper program is not slowed.
//
// The reference for everything here is emulator/src/jes68k_ti68k.c. The layout of
// the SDRAM is in firmware/rp2350_sysctrl/include/jes68k_ti_boot.h. hold = 1: the
// boot menu is on the screen and everything here is reset.
// ============================================================================
`timescale 1ns/1ps

module jes68k_ti_core (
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

    output reg         cpu_req,          // SDRAM
    output reg         cpu_we,
    output reg  [24:0] cpu_word_addr,
    output reg  [3:0]  cpu_be,
    output reg  [31:0] cpu_wdata,
    input  wire        cpu_ack,
    input  wire [31:0] sdram_rdata,

    input  wire        key_valid,        // {type, code, value} from the RP2350B
    input  wire [31:0] key_event,

    input  wire [9:0]  pix_x,
    input  wire [9:0]  pix_y,
    output wire [7:0]  vid_r,
    output wire [7:0]  vid_g,
    output wire [7:0]  vid_b,
    input  wire        pcm_req,
    output reg  [15:0] pcm_left,
    output reg  [15:0] pcm_right,
    output wire        cpu_sleeps
);
    localparam [24:0] RAM_WORD   = 25'h0100000;                  // 0x00400000 / 4
    localparam [24:0] PARAM_WORD = 25'h0204000;                  // 0x00810000 / 4
    localparam [1:0]  M_92P = 2'd0, M_89 = 2'd1, M_89T = 2'd2;   // 3 = Voyage 200

    // While the menu holds the CPU, all chips here stay in reset. A change of the flash memory that is under way is
    // finished and noted first (4 ms at most), so the firmware never finds half of one.
    reg  core_rst_n, stopping;
    wire f_busy;
    always @(posedge clk_sys or negedge rst_n)
        if (!rst_n) begin
            core_rst_n <= 1'b0; stopping <= 1'b0;
        end else begin
            core_rst_n <= !(hold || stopping) || (core_rst_n && f_busy);
            stopping   <= (hold || stopping) && core_rst_n;
        end

    // ------------------------------------------------------------------------
    // CPU bus
    // ------------------------------------------------------------------------
    wire        c_req, c_we, c_a31;
    wire [23:0] c_addr;
    wire [2:0]  c_fc;
    wire [3:0]  c_be;
    wire [1:0]  c_be16;
    wire [31:0] c_wdata;
    reg         c_done, c_port16;
    reg  [31:0] c_rdata;
    wire        iack_req;
    reg         iack_done;

    jes68k_m68030_port #(.NO_FPU(1)) u_bus (
        .clk(clk_bus), .rst_n(rst_bus_n), .hold(hold), .cache_ok(1'b0),
        .cpu_a(cpu_a), .cpu_d_out(cpu_d_out), .cpu_d_in(cpu_d_in), .fpga_d_oe(fpga_d_oe), .cpu_rw(cpu_rw), .cpu_as_n(cpu_as_n), .cpu_ds_n(cpu_ds_n),
        .cpu_siz(cpu_siz), .cpu_fc(cpu_fc), .cpu_rmc_n(cpu_rmc_n), .cpu_data_dir(cpu_data_dir), .cpu_data_oe_n(cpu_data_oe_n),
        .cpu_dsack0_n(cpu_dsack0_n), .cpu_dsack1_n(cpu_dsack1_n), .cpu_berr_n(cpu_berr_n), .cpu_ciin_n(cpu_ciin_n), .cpu_avec_n(cpu_avec_n),
        .c_req(c_req), .c_we(c_we), .c_rmw(), .c_addr(c_addr), .c_a31(c_a31), .c_fc(c_fc), .c_be(c_be), .c_be16(c_be16), .c_wdata(c_wdata),
        .c_done(c_done), .c_rdata(c_rdata), .c_port16(c_port16), .c_berr(1'b0), .c_a30_24(),
        .iack_req(iack_req), .iack_level(), .iack_done(iack_done)
    );
    // The request stays until the helper program reports its level as delivered, so the acknowledge cycle changes nothing
    always @(posedge clk_sys or negedge core_rst_n)
        if (!core_rst_n) iack_done <= 1'b0;
        else             iack_done <= iack_req;

    // ------------------------------------------------------------------------
    // Address decoding
    // ------------------------------------------------------------------------
    reg  [1:0]  model;
    wire        big_flash = model[1];                            // 4 MB
    wire [23:0] f_base    = (model == M_92P) ? 24'h400000 : (model == M_89T) ? 24'h800000 : 24'h200000;
    wire [23:0] f_off     = c_addr - f_base;
    wire        at_mon    = c_fc[2] && (c_a31 || c_fc[1:0] == 2'b10);
    wire        at_flash  = !at_mon && (f_off[23:22] == 2'b00) && (big_flash || !f_off[21]);
    wire        at_low    = !at_mon && !at_flash && (c_addr < 24'h600000);
    wire        at_ram    = at_low && ((model == M_89T) ? (c_addr[20:18] == 3'd0) : (c_addr[22:21] == 2'b00));
    wire        at_lock   = !at_mon && (c_addr[23:18] == 6'b000111);
    wire        at_io     = !at_mon && !at_flash && (c_addr[23:20] == 4'h6);
    wire        at_io2    = !at_mon && !at_flash && (c_addr[23:16] == 8'h70);
    wire        at_io3    = !at_mon && !at_flash && (c_addr[23:16] == 8'h71) && (model == M_89T);
    wire [7:0]  w_hi      = c_wdata[31:24];
    wire [7:0]  w_lo      = c_wdata[23:16];

    reg  [3:0]  st;
    localparam [3:0] S_PARAM = 4'd0, S_CLEAR = 4'd1, S_IDLE = 4'd2, S_BRAM = 4'd3, S_BRAM2 = 4'd4, S_SDRAM = 4'd5, S_PROG = 4'd6, S_PROG2 = 4'd7,
                     S_ERASE = 4'd8, S_NOTE = 4'd9, S_SLEEP = 4'd10, S_PACE = 4'd11, S_DONE = 4'd12, S_NOBODY = 4'd13;
    assign f_busy = (st == S_PROG) || (st == S_PROG2) || (st == S_ERASE) || (st == S_NOTE);
    wire        go   = (st == S_IDLE) && c_req && !c_done;       // one clock for every access
    wire        go_w = go && c_we;
    reg         ready;

    // ------------------------------------------------------------------------
    // Time: 16384 ticks a second, exactly 390625/128 clocks each
    // ------------------------------------------------------------------------
    reg  [18:0] tick_phase;
    reg         tick;
    always @(posedge clk_sys or negedge core_rst_n)
        if (!core_rst_n) begin tick_phase <= 19'd0; tick <= 1'b0; end
        else if (ready) begin
            tick       <= (tick_phase >= 19'd390497);
            tick_phase <= (tick_phase >= 19'd390497) ? tick_phase - 19'd390497 : tick_phase + 19'd128;
        end

    // ------------------------------------------------------------------------
    // Ports: what was written can be read back (block RAM), the bits that do something are registers as well
    // ------------------------------------------------------------------------
    reg  [7:0]  init_cnt;                                        // fills the block RAM after a reset
    reg         init_done;
    reg  [15:0] init_v;
    always @* case (init_cnt)                                    // as the calculator's start-up code leaves them
        8'h06: init_v = 16'h8D00;  8'h0A: init_v = 16'h001B;  8'h0B: init_v = 16'h00CC;  8'h0C: init_v = 16'h0380;  8'h0E: init_v = 16'h2190;
        8'h49: init_v = 16'h0018;  8'h4E: init_v = 16'h0002;  8'h4F: init_v = 16'h0007;  8'hAF: init_v = 16'h0083;
        default: init_v = 16'h0000;
    endcase
    always @(posedge clk_sys or negedge core_rst_n)
        if (!core_rst_n) begin init_cnt <= 8'd0; init_done <= 1'b0; end
        else if (!init_done) begin init_cnt <= init_cnt + 8'd1; init_done <= (init_cnt == 8'hFF); end

    wire [7:0]  p_ad  = at_io3 ? {1'b1, c_addr[7:1]} : at_io2 ? {3'b010, c_addr[5:1]} : {4'b0000, c_addr[4:1]};
    wire        at_time = at_io3 && (c_addr[7:3] == 5'h08 || c_addr[7:1] == 7'h24);  // $710045 to $710049 only show the time
    wire        at_5f = at_io3 && (c_addr[7:1] == 7'h2F);
    wire [7:0]  p_lo  = at_5f ? {6'b100000, w_lo[1:0]} : w_lo;
    wire        p_we  = go_w && (at_io || at_io2 || at_io3);
    wire        p_we_hi = p_we && c_be16[1] && !(at_time && c_addr[7:0] >= 8'h45);
    wire        p_we_lo = p_we && c_be16[0] && !(at_time && c_addr[7:1] >= 7'h22);
    wire [7:0]  p_rd_hi, p_rd_lo;
    jes68k_tdpram8 #(.AW(8)) u_port_hi (.clk(clk_sys), .a_ad(init_done ? p_ad : init_cnt), .a_we(!init_done || p_we_hi),
        .a_wd(init_done ? w_hi : init_v[15:8]), .a_rd(p_rd_hi), .b_ad(8'd0), .b_we(1'b0), .b_wd(8'd0), .b_rd());
    jes68k_tdpram8 #(.AW(8)) u_port_lo (.clk(clk_sys), .a_ad(init_done ? p_ad : init_cnt), .a_we(!init_done || p_we_lo),
        .a_wd(init_done ? p_lo : init_v[7:0]), .a_rd(p_rd_lo), .b_ad(8'd0), .b_we(1'b0), .b_wd(8'd0), .b_rd());

    wire        io_hi = go_w && at_io && c_be16[1];              // even addresses
    wire        io_lo = go_w && at_io && c_be16[0];
    wire [3:0]  io_no = c_addr[4:1];

    reg         protect;                                         // $600001: vectors cannot be written
    reg  [1:0]  link;                                            // $60000E: red and white line
    reg  [7:0]  ctl;                                             // $600015
    reg  [7:0]  t_start, t_val;                                  // $600017
    reg  [9:0]  columns;                                         // $600018, 0 = this column is read
    reg  [3:0]  lcd_off;                                         // $60001C: all set = no picture
    reg  [1:0]  window;                                          // $700017
    reg         lcd_en;                                          // $70001D
    reg  [1:0]  int_ctl;                                         // $70001F
    always @(posedge clk_sys or negedge core_rst_n)
        if (!core_rst_n) begin
            protect <= 1'b0; link <= 2'd0; ctl <= 8'h1B; t_start <= 8'hCC; columns <= 10'h380; lcd_off <= 4'h8; window <= 2'd0; lcd_en <= 1'b1; int_ctl <= 2'b11;
        end else begin
            if (io_lo && io_no == 4'h0) protect       <= w_lo[2];
            if (io_hi && io_no == 4'h7) link          <= w_hi[1:0];
            if (io_lo && io_no == 4'hA) ctl           <= w_lo;
            if (io_lo && io_no == 4'hB) t_start       <= w_lo;
            if (io_hi && io_no == 4'hC) columns[9:8]  <= w_hi[1:0];
            if (io_lo && io_no == 4'hC) columns[7:0]  <= w_lo;
            if (io_hi && io_no == 4'hE) lcd_off       <= w_hi[5:2];
            if (go_w && at_io2 && c_be16[0]) case (c_addr[5:1])
                5'h0B: window  <= w_lo[1:0];
                5'h0E: lcd_en  <= w_lo[1];
                5'h0F: int_ctl <= w_lo[2:1];
                default: ;
            endcase
        end

    // ------------------------------------------------------------------------
    // Timers and the Titanium's clock
    // ------------------------------------------------------------------------
    reg  [13:0] t_cnt;                                           // ticks
    reg  [7:0]  t_lcd;                                           // ticks modulo 192
    reg         fs;                                              // $70001D bit 7 changes with every picture
    reg         lcd_take;
    wire [13:0] t_next = t_cnt + 14'd1;
    reg         t_step;
    always @* case (ctl[5:4])
        2'd0: t_step = 1'b1;
        2'd1: t_step = (t_next[3:0] == 4'd0);
        2'd2: t_step = (t_next[6:0] == 7'd0);
        default: t_step = (t_next[12:0] == 13'd0);
    endcase
    wire        runs   = tick && ctl[1];
    wire        ints   = runs && !ctl[7];
    wire        t_go   = runs && ctl[3] && t_step;
    wire        tick_1 = ints && (t_next[5:0] == 6'd0);
    wire        tick_3 = ints && ctl[2] && (t_next == 14'd0);
    wire        tick_5 = ints && t_go && (t_val == 8'hFF || (t_val == 8'h00 && t_start == 8'h00));

    reg  [35:0] clk_new;                                         // $710040 to $710044
    reg         clk_run;
    reg  [13:0] clk_ticks;
    reg  [31:0] clk_sec;
    wire        io3_hi = go_w && at_io3 && c_be16[1];
    wire        io3_lo = go_w && at_io3 && c_be16[0];
    always @(posedge clk_sys or negedge core_rst_n)
        if (!core_rst_n) begin
            t_cnt <= 14'd0; t_lcd <= 8'd0; t_val <= 8'hCC; fs <= 1'b0; lcd_take <= 1'b0;
            clk_new <= 36'd0; clk_run <= 1'b1; clk_ticks <= 14'd0; clk_sec <= 32'd0;
        end else begin
            lcd_take <= 1'b0;
            if (tick) begin
                t_cnt <= t_next;
                t_lcd <= (t_lcd == 8'd191) ? 8'd0 : t_lcd + 8'd1;
                if (clk_run) begin clk_ticks <= clk_ticks + 14'd1; if (clk_ticks == 14'h3FFF) clk_sec <= clk_sec + 32'd1; end
            end
            if (t_go) t_val <= (t_val == 8'd0) ? t_start : t_val + 8'd1;
            if (runs && t_lcd == 8'd191) begin fs <= !fs; lcd_take <= 1'b1; end
            if (io_lo && io_no == 4'hB) t_val <= w_lo;
            if (io3_hi) case (c_addr[7:1])
                7'h20: clk_new[35:28] <= w_hi;
                7'h21: clk_new[19:12] <= w_hi;
                7'h22: clk_new[3:0]   <= w_hi[3:0];
                default: ;
            endcase
            if (io3_lo) case (c_addr[7:1])
                7'h20: clk_new[27:20] <= w_lo;
                7'h21: clk_new[11:4]  <= w_lo;
                7'h2F: begin
                    clk_run <= w_lo[0];
                    if (w_lo[1:0] == 2'b01) begin clk_sec <= clk_new[35:4]; clk_ticks <= {clk_new[3:0], 10'd0}; end
                end
                default: ;
            endcase
        end

    // ------------------------------------------------------------------------
    // Keys: ten columns of eight, and the ON key with a line of its own
    // ------------------------------------------------------------------------
    reg  [7:0]  keys [0:9];
    reg         on_key, key_new, rows_q;
    reg  [7:0]  rows;
    integer c, k;
    always @* begin
        rows = 8'd0;
        for (c = 0; c < 10; c = c + 1) if (!columns[c]) rows = rows | keys[c];
    end
    wire        key_ev  = key_valid && (key_event[31:28] == 4'hA);
    wire        ev_on   = key_ev && (key_event[27:16] == 12'd10);
    wire        key_int = key_new && !rows_q && (rows != 8'd0);  // only the first key interrupts
    wire        on_int  = ev_on && key_event[0] && !on_key;
    always @(posedge clk_sys or negedge core_rst_n)
        if (!core_rst_n) begin
            for (k = 0; k < 10; k = k + 1) keys[k] <= 8'd0;
            on_key <= 1'b0; key_new <= 1'b0; rows_q <= 1'b0;
        end else begin
            key_new <= 1'b0;
            if (key_ev && key_event[27:16] < 12'd10) begin
                keys[key_event[19:16]] <= key_event[7:0];
                rows_q <= (rows != 8'd0); key_new <= 1'b1;
            end
            if (ev_on) on_key <= key_event[0];
        end

    // ------------------------------------------------------------------------
    // Interrupts and sleep
    // ------------------------------------------------------------------------
    reg  [7:1]  pending;
    reg  [4:0]  wake;                                            // $600005: levels 1 to 5 that may wake the processor
    wire        quiet   = (int_ctl == 2'b10);                    // $70001F switches levels 1, 2, 3 and 5 off
    wire        vec_hit = go_w && at_ram && protect && (c_addr[23:5] < 19'd9);
    wire        told    = go_w && at_mon && c_addr[13] && (c_addr[3:2] == 2'd2) && c_be[3];
    wire [7:0]  set = {vec_hit, on_int, tick_5 && !quiet, 1'b0, tick_3 && !quiet, key_int && !quiet, tick_1 && !quiet, 1'b0};
    wire [7:0]  clr = (told ? 8'd1 << w_hi[2:0] : 8'd0) | {1'b0, io_hi && io_no == 4'hD, 3'd0, io_lo && io_no == 4'hD, 2'd0};
    always @(posedge clk_sys or negedge core_rst_n)
        if (!core_rst_n) begin pending <= 7'd0; ipl_n <= 3'b111; wake <= 5'd0; end
        else begin
            pending <= (pending & ~clr[7:1]) | set[7:1];
            ipl_n   <= pending[7] ? 3'd0 : pending[6] ? 3'd1 : pending[5] ? 3'd2 : pending[4] ? 3'd3 : pending[3] ? 3'd4 : pending[2] ? 3'd5 : pending[1] ? 3'd6 : 3'd7;
            if (io_lo && io_no == 4'h2) wake <= w_lo[4:0];
        end
    wire        awake = pending[7] || pending[6] || ((pending[5:1] & wake) != 5'd0);
    assign cpu_sleeps = (st == S_SLEEP);

    // ------------------------------------------------------------------------
    // The helper program's memory, the display
    // ------------------------------------------------------------------------
    wire [31:0] mon_rd;
    jes68k_ti_monitor_ram u_mon (.clk(clk_sys), .ad(c_addr[12:2]), .we((go_w && at_mon && !c_addr[13]) ? c_be : 4'd0), .wd(c_wdata), .rd(mon_rd));

    wire [15:0] w_off = c_addr[17:2] - {2'b00, 4'd4 + {2'b00, window}, 10'h300};         // from $4C00 on, in steps of 4 KB
    wire        lcd_on = lcd_en && ctl[0] && (lcd_off != 4'hF);
    reg  [31:0] ssp, pc;
    reg         own;
    jes68k_ti_lcd u_lcd (
        .clk(clk_sys), .rst_n(core_rst_n), .small_one(model == M_89 || model == M_89T), .name(own ? 3'd4 : {1'b0, model}),
        .we((go_w && at_ram && !vec_hit && w_off[15:10] == 6'd0) ? c_be : 4'd0), .ad(w_off[9:0]), .wd(c_wdata),
        .take(lcd_take), .on(lcd_on), .pix_x(pix_x), .pix_y(pix_y), .vid_r(vid_r), .vid_g(vid_g), .vid_b(vid_b)
    );

    // ------------------------------------------------------------------------
    // CPU accesses
    // ------------------------------------------------------------------------
    localparam signed [16:0] WORD_TIME = 17'sd4267;              // 4 clocks of 12 MHz in 1/256 of 20 ns
    localparam signed [16:0] CREDIT    = -17'sd8534;             // two words
    localparam [1:0]  F_READ = 2'd0, F_STATUS = 2'd1, F_TYPE = 2'd2;
    reg signed [16:0] debt;
    reg  [3:0]  p_no;
    reg  [15:0] fill;
    reg  [1:0]  f_mode;
    reg         f_prog, f_erase, f_locked;                       // the second write of a command is due; protection
    reg  [63:0] changed;
    reg  [31:0] change_no;
    wire        long_word = !c_port16 && (c_be[3:2] != 2'b00) && (c_be[1:0] != 2'b00);
    wire [7:0]  f_cmd  = c_be16[0] ? w_lo : w_hi;
    wire        f_boot = (f_off[21:16] == 6'd0);                 // the first 64 KB can never be changed
    wire [15:0] f_new  = (f_off[1] ? sdram_rdata[15:0] : sdram_rdata[31:16]) & {w_hi | {8{!c_be16[1]}}, w_lo | {8{!c_be16[0]}}};
    wire [31:0] f_word = f_off[1] ? {sdram_rdata[31:16], f_new} : {f_new, sdram_rdata[15:0]};

    // Ports whose value is not simply what was written
    reg  [7:0]  r_hi, r_lo;
    always @* begin
        r_hi = p_rd_hi; r_lo = p_rd_lo;
        if (at_io) case (io_no)
            4'h0: r_hi = p_rd_hi | 8'h04;                        // the battery is always good
            4'h3, 4'h4, 4'h5, 4'h8, 4'h9, 4'hF: {r_hi, r_lo} = 16'h1414;
            4'h6: r_lo = 8'h40;                                  // nothing connected, ready to send
            4'h7: r_hi = {p_rd_hi[7:4], p_rd_hi[1:0], p_rd_hi[1:0]};
            4'hB: r_lo = t_val;
            4'hD: begin r_hi = {6'd0, !on_key, 1'b0}; r_lo = ~rows; end
            default: ;
        endcase
        if (at_io2 && c_addr[5:1] == 5'h0E) r_lo = {fs, p_rd_lo[6:0]};
        if (at_io3) case (c_addr[7:1])
            7'h22: r_lo = {4'd0, clk_ticks[13:10]};
            7'h23: {r_hi, r_lo} = clk_sec[31:16];
            7'h24: {r_hi, r_lo} = clk_sec[15:0];
            default: ;
        endcase
    end

    always @(posedge clk_sys or negedge core_rst_n) begin
        if (!core_rst_n) begin
            st <= S_PARAM; ready <= 1'b0; p_no <= 4'd0; fill <= 16'd0; model <= M_89T; ssp <= 32'd0; pc <= 32'd0; own <= 1'b0; changed <= 64'd0; change_no <= 32'd0;
            f_mode <= F_READ; f_prog <= 1'b0; f_erase <= 1'b0; f_locked <= 1'b0; debt <= 17'sd0;
            c_done <= 1'b0; c_port16 <= 1'b0; c_rdata <= 32'd0;
            cpu_req <= 1'b0; cpu_we <= 1'b0; cpu_word_addr <= 25'd0; cpu_be <= 4'd0; cpu_wdata <= 32'd0;
        end else begin
            if (debt > CREDIT) debt <= debt - 17'sd256;
            case (st)
                // What the firmware has left in memory, then an empty RAM
                S_PARAM: if (cpu_ack) begin
                    cpu_req <= 1'b0;
                    p_no    <= p_no + 4'd1;
                    case (p_no)
                        4'd0: if (sdram_rdata != 32'h4A544943) st <= S_NOBODY;
                        4'd2: model <= sdram_rdata[1:0];
                        4'd3: ssp <= sdram_rdata;
                        4'd4: pc  <= sdram_rdata;
                        4'd5: own <= sdram_rdata[0];
                        4'd8: changed[31:0]  <= sdram_rdata;
                        4'd9: changed[63:32] <= sdram_rdata;
                        4'd10: begin change_no <= sdram_rdata; st <= S_CLEAR; end
                        default: ;
                    endcase
                end else if (!cpu_req) begin
                    cpu_req <= 1'b1; cpu_we <= 1'b0; cpu_be <= 4'hF; cpu_word_addr <= PARAM_WORD + {21'd0, p_no};
                end
                S_CLEAR: if (cpu_ack) begin
                    cpu_req <= 1'b0; fill <= fill + 16'd1;
                    if (fill == 16'hFFFF) begin cpu_we <= 1'b0; ready <= 1'b1; st <= S_IDLE; end
                end else if (!cpu_req) begin
                    cpu_req <= 1'b1; cpu_we <= 1'b1; cpu_wdata <= 32'd0; cpu_word_addr <= RAM_WORD + {9'd0, fill};
                end
                S_NOBODY: ;                                      // no calculator there: the CPU waits for the menu

                S_IDLE: if (go) begin
                    c_port16 <= 1'b0;
                    c_rdata  <= 32'h1414_1414;                   // nobody there
                    st       <= S_PACE;
                    cpu_we   <= 1'b0; cpu_be <= c_be; cpu_wdata <= c_wdata;
                    if (at_lock) f_locked <= !c_we;
                    if (at_mon) st <= S_BRAM;
                    else if (at_flash && !c_we) begin
                        cpu_word_addr <= {5'd0, f_off[21:2]};
                        case (f_mode)
                            F_READ:   begin cpu_req <= 1'b1; st <= S_SDRAM; end
                            F_STATUS: c_rdata <= 32'h0080_0080;  // always ready: the CPU waits while a block is erased
                            default:  c_rdata <= (f_off[15:2] == 14'd0) ? 32'h00B0_00B5 : 32'hFFFF_FFFF;
                        endcase
                    end else if (at_flash) begin
                        c_port16      <= 1'b1;                   // commands are words
                        cpu_word_addr <= {5'd0, f_off[21:2]};
                        if (!f_locked) begin
                            f_prog <= 1'b0; f_erase <= 1'b0;
                            if (f_prog) begin
                                f_mode <= F_STATUS;
                                if (!f_boot) begin cpu_req <= 1'b1; st <= S_PROG; end
                            end else if (f_erase) begin
                                f_mode <= F_STATUS;
                                if (f_cmd == 8'hD0 && !f_boot) begin
                                    fill <= 16'd0; cpu_word_addr <= {5'd0, f_off[21:16], 14'd0};
                                    cpu_req <= 1'b1; cpu_we <= 1'b1; cpu_be <= 4'hF; cpu_wdata <= 32'hFFFF_FFFF; st <= S_ERASE;
                                end
                            end else case (f_cmd)
                                8'h10, 8'h40: f_prog  <= 1'b1;
                                8'h20:        f_erase <= 1'b1;
                                8'h70:        f_mode  <= F_STATUS;
                                8'h90:        f_mode  <= F_TYPE;
                                8'hFF:        f_mode  <= F_READ;
                                default: ;
                            endcase
                        end
                    end else if (at_ram) begin
                        cpu_word_addr <= RAM_WORD + {9'd0, c_addr[17:2]};
                        if (!vec_hit) begin cpu_we <= c_we; cpu_req <= 1'b1; st <= S_SDRAM; end
                    end else if (at_io || at_io2 || at_io3) begin
                        c_port16 <= 1'b1;
                        st <= (io_lo && io_no == 4'h2) ? S_SLEEP : c_we ? S_PACE : S_BRAM;
                    end
                end

                S_BRAM: st <= S_BRAM2;
                S_BRAM2: begin
                    c_rdata <= !at_mon ? {2{r_hi, r_lo}} : !c_addr[13] ? mon_rd : c_addr[2] ? pc : ssp;
                    st      <= S_PACE;
                end
                S_SDRAM: if (cpu_ack) begin
                    cpu_req <= 1'b0; cpu_we <= 1'b0; c_rdata <= sdram_rdata; st <= S_PACE;
                end
                S_SLEEP: if (awake) st <= S_PACE;

                // Programming can only clear bits
                S_PROG: if (cpu_ack) begin
                    cpu_req <= 1'b0; cpu_be <= 4'hF; cpu_wdata <= f_word;
                    st      <= (f_word == sdram_rdata) ? S_PACE : S_PROG2;
                end
                S_PROG2: if (cpu_ack) begin
                    cpu_req <= 1'b0; cpu_we <= 1'b0; p_no <= 4'd0; st <= S_NOTE;
                    changed[f_off[21:16]] <= 1'b1; change_no <= change_no + 32'd1;
                end else begin cpu_req <= 1'b1; cpu_we <= 1'b1; end
                S_ERASE: if (cpu_ack) begin
                    cpu_req <= 1'b0; fill <= fill + 16'd1; cpu_word_addr[13:0] <= cpu_word_addr[13:0] + 14'd1;
                    if (fill[13:0] == 14'h3FFF) begin
                        cpu_we <= 1'b0; p_no <= 4'd0; st <= S_NOTE;
                        changed[f_off[21:16]] <= 1'b1; change_no <= change_no + 32'd1;
                    end
                end else cpu_req <= 1'b1;
                S_NOTE: if (cpu_ack) begin                       // so that the firmware can save it
                    cpu_req <= 1'b0; p_no <= p_no + 4'd1;
                    if (p_no == 4'd3) begin cpu_we <= 1'b0; st <= S_PACE; end
                end else if (!cpu_req) begin
                    cpu_req <= 1'b1; cpu_we <= 1'b1; cpu_be <= 4'hF;
                    cpu_word_addr <= PARAM_WORD + ((p_no == 4'd0) ? 25'd16 + {19'd0, f_off[21:16]} : 25'd7 + {21'd0, p_no});
                    cpu_wdata <= (p_no == 4'd1) ? changed[31:0] : (p_no == 4'd2) ? changed[63:32] : change_no;
                end

                S_PACE: if (at_mon || debt <= 17'sd0) begin
                    if (!at_mon) debt <= debt + (long_word ? 17'sd2 * WORD_TIME : WORD_TIME) - 17'sd256;
                    c_done <= 1'b1;
                    st     <= S_DONE;
                end
                S_DONE: if (!c_req) begin c_done <= 1'b0; st <= S_IDLE; end
                default: st <= S_IDLE;
            endcase
        end
    end

    // ------------------------------------------------------------------------
    // Sound: the level of the link port's lines, averaged over each sample, without its constant part
    // ------------------------------------------------------------------------
    reg  [10:0] hi_l, hi_r;
    reg  [10:0] was_l, was_r;
    reg signed [23:0] y_l, y_r;                                  // 8 bits after the point
    wire signed [23:0] d_l = $signed({2'd0, hi_l, 11'd0}) - $signed({2'd0, was_l, 11'd0});
    wire signed [23:0] d_r = $signed({2'd0, hi_r, 11'd0}) - $signed({2'd0, was_r, 11'd0});
    always @(posedge clk_sys or negedge core_rst_n)
        if (!core_rst_n) begin
            hi_l <= 11'd0; hi_r <= 11'd0; was_l <= 11'd0; was_r <= 11'd0; y_l <= 24'sd0; y_r <= 24'sd0; pcm_left <= 16'd0; pcm_right <= 16'd0;
        end else if (pcm_req) begin                              // every 1024 clocks
            hi_l <= {10'd0, link[1]}; hi_r <= {10'd0, link[0]}; was_l <= hi_l; was_r <= hi_r;
            y_l  <= y_l - (y_l >>> 8) + d_l;
            y_r  <= y_r - (y_r >>> 8) + d_r;
            pcm_left <= y_l[23:8]; pcm_right <= y_r[23:8];
        end else begin
            if (link[1] && hi_l != 11'h7FF) hi_l <= hi_l + 11'd1;
            if (link[0] && hi_r != 11'h7FF) hi_r <= hi_r + 11'd1;
        end
endmodule
