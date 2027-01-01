// ============================================================================
// JES-68K: the chips of a Macintosh IIci around the real MC68030 and MC68882
//
//   00000000  8 MB of memory (cached); its beginning is the picture
//   04000000  8 MB of memory (cached)
//   40000000  the ROM, 512 KB, again and again up to 4FFFFFFF (cached)
//   50000000  the chips, one byte each, every 256 KB again up to 50FFFFFF:
//             00000 VIA   04000 serial   06000, 12000 disk data   10000 disk (SCSI)   14000 sound
//             16000 floppy   24000 color table   26000 video and interrupts
//
// Everywhere else reads give all ones and nothing ends with a bus error: that is how the ROM looks for
// memory and cards. Only real memory may be cached, or it would find some where there is none.
// After a reset the ROM is at address 0 as well, for reading, until the CPU uses the VIA.
//
// ROM and settings lie in SDRAM from 06000000 and 06080000, where the boot menu loads them. The reference
// for everything here is emulator/src/jes68k_mac.c. hold = 1: the boot menu is on the screen and
// everything is reset except the time.
// ============================================================================
`timescale 1ns/1ps

module jes68k_mac_core #(
    parameter [25:0] SECOND    = 26'd50000000,      // clocks of clk_sys
    parameter        BANK_BITS = 23                 // the size of each memory bank
) (
    input  wire        clk_sys,                     // 50 MHz
    input  wire        clk_bus,                     // 100 MHz, same PLL
    input  wire        rst_n,
    input  wire        rst_bus_n,
    input  wire        hold,
    input  wire        clock_set,
    input  wire [31:0] clock_seconds,               // since 1904, local time
    input  wire        evt_valid,                   // keyboard and mouse, from the RP2350B
    input  wire [31:0] evt_data,
    output wire signed [15:0] pcm_left, pcm_right,  // what can be heard now

    // MC68030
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

    // SDRAM: the CPU (and the clock chip's settings), the picture
    output reg         cpu_req,
    output reg         cpu_we,
    output reg  [24:0] cpu_word_addr,
    output reg  [3:0]  cpu_be,
    output reg  [31:0] cpu_wdata,
    input  wire        cpu_ack,
    output wire        vid_req,
    output wire        vid_urgent,
    output wire [24:0] vid_word_addr,
    input  wire        vid_rvalid,
    input  wire        vid_ack,
    input  wire [31:0] sdram_rdata,

    // The hard disk: jes68k_sd_spi.v
    input  wire [31:0] disk_secs,
    output wire        disk_req,
    output wire        disk_write,
    output wire [31:0] disk_lba,
    input  wire        disk_done,
    input  wire        disk_err,
    output wire        buf_we,
    output wire [8:0]  buf_waddr,
    output wire [7:0]  buf_wdata,
    output wire [8:0]  buf_raddr,
    input  wire [7:0]  buf_rdata,

    input  wire [9:0]  pix_x,
    input  wire [9:0]  pix_y,
    output wire [7:0]  vid_r,
    output wire [7:0]  vid_g,
    output wire [7:0]  vid_b
);
    wire        core_rst_n = rst_n && !hold;
    wire        c_req, c_we, c_a31, iack_req;
    reg         c_done, iack_done;
    wire [6:0]  c_a30_24;
    wire [23:0] c_addr;
    wire [3:0]  c_be;
    wire [31:0] c_wdata;
    reg  [31:0] c_rdata;
    reg         overlay;

    // What may be cached, from the CPU's pins without a clock
    wire now_a   = cpu_a[31:BANK_BITS] == 0;
    wire now_b   = cpu_a[31:26] == 6'b000001 && cpu_a[25:BANK_BITS] == 0;
    wire now_rom = cpu_a[31:28] == 4'h4;

    jes68k_m68030_port u_bus (
        .clk(clk_bus), .rst_n(rst_bus_n), .hold(hold), .cache_ok((now_a && !overlay) || now_b || now_rom),
        .cpu_a(cpu_a), .cpu_d_out(cpu_d_out), .cpu_d_in(cpu_d_in), .fpga_d_oe(fpga_d_oe), .cpu_rw(cpu_rw), .cpu_as_n(cpu_as_n), .cpu_ds_n(cpu_ds_n),
        .cpu_siz(cpu_siz), .cpu_fc(cpu_fc), .cpu_rmc_n(cpu_rmc_n), .cpu_data_dir(cpu_data_dir), .cpu_data_oe_n(cpu_data_oe_n),
        .cpu_dsack0_n(cpu_dsack0_n), .cpu_dsack1_n(cpu_dsack1_n), .cpu_berr_n(cpu_berr_n), .cpu_ciin_n(cpu_ciin_n), .cpu_avec_n(cpu_avec_n),
        .c_req(c_req), .c_we(c_we), .c_rmw(), .c_addr(c_addr), .c_a31(c_a31), .c_a30_24(c_a30_24), .c_fc(), .c_be(c_be), .c_be16(), .c_wdata(c_wdata),
        .c_done(c_done), .c_rdata(c_rdata), .c_port16(1'b0), .c_berr(1'b0),
        .iack_req(iack_req), .iack_level(), .iack_done(iack_done)
    );
    always @(posedge clk_sys or negedge core_rst_n)
        if (!core_rst_n) iack_done <= 1'b0;
        else             iack_done <= iack_req;

    // ---- The Mac's clocks ----
    reg  [25:0] e_phase, second_cnt;
    reg  [13:0] e_cnt;
    wire        tick_e = e_phase >= 26'd50000000 - 26'd783360;
    wire        tick_second = second_cnt == SECOND - 26'd1;
    wire        tick_60 = tick_e && e_cnt == 14'd13023;            // 60.15 Hz
    always @(posedge clk_sys or negedge rst_n)
        if (!rst_n) begin e_phase <= 26'd0; e_cnt <= 14'd0; second_cnt <= 26'd0; end
        else begin
            e_phase    <= tick_e ? e_phase - (26'd50000000 - 26'd783360) : e_phase + 26'd783360;
            if (tick_e) e_cnt <= tick_60 ? 14'd0 : e_cnt + 14'd1;
            second_cnt <= clock_set || tick_second ? 26'd0 : second_cnt + 26'd1;
        end

    // ---- Address decoding ----
    localparam [1:0] S_IDLE = 2'd0, S_MEM = 2'd1, S_BYTE = 2'd2, S_WAIT = 2'd3;
    reg  [1:0]  st;
    reg  [3:0]  todo;                               // the bytes of an access to the chips, one after the other
    reg  [1:0]  settle;
    wire [31:0] a      = {c_a31, c_a30_24, c_addr};
    wire        go     = st == S_IDLE && c_req && !c_done;
    wire        at_a   = a[31:BANK_BITS] == 0;
    wire        at_b   = a[31:26] == 6'b000001 && a[25:BANK_BITS] == 0;
    wire        at_rom = !c_we && (a[31:28] == 4'h4 || (overlay && a[31:20] == 12'd0));
    wire        at_io  = a[31:24] == 8'h50;
    wire [7:0]  rom_hi = 8'hC0, set_hi = 8'hC1;

    wire [1:0]  lane   = todo[3] ? 2'd0 : todo[2] ? 2'd1 : todo[1] ? 2'd2 : 2'd3;
    wire [17:0] io     = {a[17:2], lane};
    wire [7:0]  byte_in = lane == 2'd0 ? c_wdata[31:24] : lane == 2'd1 ? c_wdata[23:16] : lane == 2'd2 ? c_wdata[15:8] : c_wdata[7:0];
    wire        at_via   = io[17:13] == 5'h00;
    wire        at_scc   = io[17:13] == 5'h02;
    wire        at_scsi  = io[17:13] == 5'h08;
    wire        at_asc   = io[17:13] == 5'h0A;
    wire        at_iwm   = io[17:13] == 5'h0B;
    wire        at_color = io[17:13] == 5'h12;
    wire        at_video = io[17:13] == 5'h13;
    wire        at_data  = io[17:13] == 5'h03 || io[17:13] == 5'h09;
    wire        scsi_wait;
    wire        cs       = st == S_BYTE && !(at_data && scsi_wait);     // one clock for each byte: reading can change a chip

    // ---- The chips ----
    wire [7:0]  via_q, orb, sr, adb_sr, video_q, color_q;
    wire        sound_wants, via_irq, video_irq, orb_written, rtc_data, adb_line, adb_sr_we, adb_done;
    jes68k_mac_via u_via (
        .clk(clk_sys), .rst_n(core_rst_n), .tick_e(tick_e), .ca1(tick_60), .ca2(tick_second), .cs(cs && at_via), .we(c_we), .addr(io[12:9]), .wdata(byte_in), .rdata(via_q), .irq(via_irq),
        .pa_in(8'h7F), .pb_in({4'hF, adb_line, 2'b11, rtc_data}), .orb(orb), .orb_written(orb_written), .sr(sr), .sr_we(adb_sr_we), .sr_in(adb_sr), .sr_done(adb_done));

    wire        set_req, set_we;
    wire [7:0]  set_addr, set_wdata;
    reg         set_runs;                           // the clock chip has the CPU's way to the memory: the CPU waits for it anyway
    wire [7:0]  set_rdata = set_addr[1:0] == 2'd0 ? sdram_rdata[31:24] : set_addr[1:0] == 2'd1 ? sdram_rdata[23:16] : set_addr[1:0] == 2'd2 ? sdram_rdata[15:8] : sdram_rdata[7:0];
    jes68k_mac_rtc u_rtc (
        .clk(clk_sys), .rst_n(rst_n), .hold(hold), .second(tick_second), .set(clock_set), .set_seconds(clock_seconds), .seconds(),
        .stb(orb_written), .enable_n(orb[2]), .sclk(orb[1]), .sdata(orb[0]), .sdata_out(rtc_data),
        .mem_req(set_req), .mem_we(set_we), .mem_addr(set_addr), .mem_wdata(set_wdata), .mem_rdata(set_rdata), .mem_ack(set_runs && cpu_ack));

    wire        key_valid, move_valid, button_valid, button;
    wire [7:0]  key;
    wire [15:0] move_x, move_y;
    jes68k_mac_keys u_keys (
        .clk(clk_sys), .rst_n(core_rst_n), .evt_valid(evt_valid), .evt_data(evt_data),
        .key_valid(key_valid), .key(key), .move_valid(move_valid), .move_x(move_x), .move_y(move_y), .button_valid(button_valid), .button(button));
    jes68k_mac_adb u_adb (
        .clk(clk_sys), .rst_n(core_rst_n), .tick_e(tick_e), .poll(tick_60), .stb(orb_written), .st_in(orb[5:4]), .line(adb_line), .sr(sr), .sr_we(adb_sr_we), .sr_out(adb_sr), .sr_done(adb_done),
        .key_valid(key_valid), .key(key), .move_valid(move_valid), .move_x(move_x), .move_y(move_y), .button_valid(button_valid), .button(button));

    jes68k_mac_video u_video (
        .clk(clk_sys), .rst_n(rst_n), .hold(hold), .cs_reg(cs && at_video), .cs_color(cs && at_color), .we(c_we), .addr(io[4:0]), .wdata(byte_in), .reg_q(video_q), .color_q(color_q),
        .requests({2'd0, sound_wants, 4'd0}), .irq(video_irq),
        .vid_req(vid_req), .vid_urgent(vid_urgent), .vid_word_addr(vid_word_addr), .vid_rvalid(vid_rvalid), .vid_ack(vid_ack), .vid_rdata(sdram_rdata),
        .pix_x(pix_x), .pix_y(pix_y), .r(vid_r), .g(vid_g), .b(vid_b));

    // The serial chip with nothing connected: the software has to find it, and its transmitter always ready
    reg  [3:0] scc_ptr [0:1];
    wire [7:0] scc_q = io[2] ? 8'h00 : scc_ptr[io[1]] == 4'd0 ? 8'h7C : scc_ptr[io[1]] == 4'd1 ? 8'h01 : 8'h00;
    // The floppy chip without a drive
    reg        iwm_motor, iwm_q6, iwm_q7;
    reg  [4:0] iwm_mode;
    wire       motor_now = io[12:10] == 3'd4 ? io[9] : iwm_motor, q6_now = io[12:10] == 3'd6 ? io[9] : iwm_q6, q7_now = io[12:10] == 3'd7 ? io[9] : iwm_q7;
    wire [7:0] iwm_q = !q7_now && q6_now ? {2'b10, motor_now, iwm_mode} : 8'hFF;
    always @(posedge clk_sys or negedge core_rst_n)
        if (!core_rst_n) begin scc_ptr[0] <= 4'd0; scc_ptr[1] <= 4'd0; iwm_motor <= 1'b0; iwm_q6 <= 1'b0; iwm_q7 <= 1'b0; iwm_mode <= 5'd0; end
        else if (cs) begin
            if (at_scc && !io[2]) scc_ptr[io[1]] <= c_we && scc_ptr[io[1]] == 4'd0 ? byte_in[3:0] : 4'd0;
            if (at_iwm) begin
                iwm_motor <= motor_now; iwm_q6 <= q6_now; iwm_q7 <= q7_now;
                if (c_we && q7_now && q6_now && !motor_now) iwm_mode <= byte_in[4:0];
            end
        end

    wire [7:0] scsi_q, stream_q;
    jes68k_mac_scsi u_scsi (
        .clk(clk_sys), .rst_n(core_rst_n), .cs(cs && at_scsi), .cs_data(cs && at_data), .we(c_we), .addr(io[6:4]), .wdata(byte_in), .rdata(scsi_q), .data_q(stream_q), .data_wait(scsi_wait),
        .disk_secs(disk_secs), .disk_req(disk_req), .disk_write(disk_write), .disk_lba(disk_lba), .disk_done(disk_done), .disk_err(disk_err),
        .buf_we(buf_we), .buf_waddr(buf_waddr), .buf_wdata(buf_wdata), .buf_raddr(buf_raddr), .buf_rdata(buf_rdata));

    // 22254.545 samples a second: 153 for every 343750 clocks
    reg  [18:0] sound_phase;
    wire        tick_sound = sound_phase >= 19'd343750 - 19'd153;
    always @(posedge clk_sys or negedge rst_n)
        if (!rst_n) sound_phase <= 19'd0;
        else        sound_phase <= tick_sound ? sound_phase - (19'd343750 - 19'd153) : sound_phase + 19'd153;
    wire [7:0] asc_q;
    jes68k_mac_asc u_asc (
        .clk(clk_sys), .rst_n(core_rst_n), .cs(cs && at_asc), .we(c_we), .addr(io[11:0]), .wdata(byte_in), .rdata(asc_q),
        .tick(tick_sound), .wants(sound_wants), .out_l(pcm_left), .out_r(pcm_right));

    wire [7:0] chip_q = at_via ? via_q : at_scc ? scc_q : at_scsi ? scsi_q : at_data ? stream_q : at_asc ? asc_q : at_iwm ? iwm_q : at_color ? color_q : at_video ? video_q : 8'hFF;

    always @(posedge clk_sys or negedge core_rst_n)
        if (!core_rst_n) begin
            st <= S_IDLE; overlay <= 1'b1; c_done <= 1'b0; c_rdata <= 32'd0; ipl_n <= 3'b111; todo <= 4'd0; settle <= 2'd0; set_runs <= 1'b0;
            cpu_req <= 1'b0; cpu_we <= 1'b0; cpu_word_addr <= 25'd0; cpu_be <= 4'd0; cpu_wdata <= 32'd0;
        end else begin
            ipl_n <= video_irq ? 3'b101 : via_irq ? 3'b110 : 3'b111;
            case (st)
                S_IDLE:
                    if (c_done) c_done <= c_req;
                    else if (go) begin
                        c_rdata <= 32'hFFFF_FFFF;
                        if (at_rom || at_a || at_b) begin
                            st <= S_MEM; cpu_req <= 1'b1; cpu_we <= c_we; cpu_be <= c_be; cpu_wdata <= c_wdata;
                            cpu_word_addr <= at_rom ? {rom_hi, a[18:2]} : {3'b000, at_b, a[22:2]};
                        end
                        else if (at_io) begin st <= S_WAIT; todo <= c_be; settle <= 2'd0; end    // the sound chip wants the address one clock before
                        else c_done <= 1'b1;
                    end
                S_MEM: if (cpu_ack) begin cpu_req <= 1'b0; c_rdata <= sdram_rdata; c_done <= 1'b1; st <= S_IDLE; end
                S_BYTE: if (cs) begin
                    case (lane)
                        2'd0:    c_rdata[31:24] <= chip_q;
                        2'd1:    c_rdata[23:16] <= chip_q;
                        2'd2:    c_rdata[15:8]  <= chip_q;
                        default: c_rdata[7:0]   <= chip_q;
                    endcase
                    if (at_via) overlay <= 1'b0;
                    todo <= todo & ~(4'b1000 >> lane); settle <= 2'd2; st <= S_WAIT;
                end
                default:
                    if (settle != 2'd0) settle <= settle - 2'd1;
                    else if (set_runs) begin if (cpu_ack) begin cpu_req <= 1'b0; set_runs <= 1'b0; end end
                    else if (set_req) begin
                        set_runs <= 1'b1; cpu_req <= 1'b1; cpu_we <= set_we; cpu_be <= 4'b1000 >> set_addr[1:0]; cpu_wdata <= {4{set_wdata}};
                        cpu_word_addr <= {set_hi, 11'd0, set_addr[7:2]};
                    end
                    else if (todo != 4'd0) st <= S_BYTE;
                    else begin c_done <= 1'b1; st <= S_IDLE; end
            endcase
        end
endmodule
