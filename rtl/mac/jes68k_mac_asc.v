// ============================================================================
// JES-68K — the Apple Sound Chip of the Macintosh IIci
//
// Two memories of 1024 bytes, one per side, and two ways to play them, 22254.5
// samples a second ("tick"):
//
//   mode 1  The memories are buffers (FIFO) that the CPU keeps filling. Register
//           804 says for the left and the right one "less than half full" and
//           "full". "wants" asks for more, once when a buffer falls below half
//           and once when it is empty. If the right one is empty, both sides play
//           the left one.
//   mode 2  Four voices, each repeating its own 512 bytes: voices 0 and 1 in the
//           left memory, 2 and 3 in the right one. Every sample adds a voice's
//           step to its place; bits 23..15 of the place choose the byte. The
//           Mac's startup chime is played this way.
//
// Samples are bytes around 128, the volume is bits 7..5 of register 806.
//
// "addr" has to be there one clock before "cs": the memories need it.
// cosim/mac/test_asc.cpp compares the chip with the emulator.
// ============================================================================
`timescale 1ns/1ps

module jes68k_mac_asc (
    input  wire               clk, rst_n,
    input  wire               cs, we,       // one clock
    input  wire [11:0]        addr,
    input  wire [7:0]         wdata,
    output wire [7:0]         rdata,
    input  wire               tick,         // one clock, for each sample
    output reg                wants,        // one clock
    output reg  signed [15:0] out_l, out_r  // until the next sample
);
    reg  [1:0]  mode;
    reg  [2:0]  volume;
    wire        fifo   = mode == 2'd1;
    wire        write  = cs && we;
    wire        at_a   = addr[11:10] == 2'b00, at_b = addr[11:10] == 2'b01, at_reg = addr[11:6] == 6'b100000;

    // ---- The registers, as they were written ----
    reg  [7:0]  regs [0:63];
    reg  [63:0] written;                    // since the reset
    always @(posedge clk) if (write && at_reg) regs[addr[5:0]] <= wdata;

    // ---- The two memories: written and read by the CPU, read by the player ----
    reg  [9:0]  a_head, a_tail, b_head, b_tail;
    reg  [10:0] a_cnt, b_cnt;
    wire        a_full = a_cnt[10], b_full = b_cnt[10];
    wire        a_push = write && at_a && fifo && !a_full, b_push = write && at_b && fifo && !b_full;
    reg  [7:0]  a_mem [0:1023], b_mem [0:1023];
    reg  [7:0]  a_cpu, b_cpu, a_play, b_play;
    wire [9:0]  a_at, b_at;
    integer i;
    initial for (i = 0; i < 1024; i = i + 1) begin a_mem[i] = 8'h80; b_mem[i] = 8'h80; end
    always @(posedge clk) begin
        if (write && at_a && !(fifo && a_full)) a_mem[fifo ? a_tail : addr[9:0]] <= wdata;
        if (write && at_b && !(fifo && b_full)) b_mem[fifo ? b_tail : addr[9:0]] <= wdata;
        a_cpu  <= a_mem[addr[9:0]];
        b_cpu  <= b_mem[addr[9:0]];
    end
    always @(posedge clk) begin a_play <= a_mem[a_at]; b_play <= b_mem[b_at]; end

    wire [7:0]  status = {4'd0, b_full, b_cnt < 11'd512, a_full, a_cnt < 11'd512};
    assign rdata = at_a ? a_cpu : at_b ? b_cpu :
                   !at_reg || !written[addr[5:0]] && addr[5:0] != 6'h04 || addr[5:0] == 6'h00 ? 8'd0 :
                   addr[5:0] == 6'h01 ? {6'd0, mode} : addr[5:0] == 6'h04 ? status : regs[addr[5:0]];

    // ---- The player ----
    // A sample waits until the CPU's last byte has arrived in the memory. Then a buffer's sample takes one clock, because
    // the next byte is always there already, and the four voices take three clocks each.
    reg         due;
    reg  [1:0]  busy;
    reg         run;
    reg  [1:0]  voice, part;
    reg  [23:0] place [0:3];
    reg  [31:0] step  [0:3];
    wire        start  = due && !run && !cs && busy == 2'd0;
    wire        sounds = step[voice] != 32'd0;
    wire [7:0]  byte_v = voice[1] ? b_play : a_play;
    assign a_at = fifo ? a_head : {voice[0], place[voice][23:15]};
    assign b_at = fifo ? b_head : {voice[0], place[voice][23:15]};

    wire        a_pop = start && fifo && a_cnt != 11'd0, b_pop = start && fifo && b_cnt != 11'd0;
    wire signed [9:0] a_now = a_pop ? {~a_play[7], a_play[6:0], 2'b00} : 10'sd0;
    wire signed [9:0] b_now = b_pop ? {~b_play[7], b_play[6:0], 2'b00} : a_now;

    // To the output: 10 bits, times 33/4, times the volume
    reg                sum_ready;
    reg  signed [9:0]  sum_l, sum_r;
    wire signed [8:0]  factor  = {1'b0, volume, 5'd0} + {6'd0, volume};
    wire signed [18:0] scaled_l = sum_l * factor, scaled_r = sum_r * factor;

    always @(posedge clk or negedge rst_n)
        if (!rst_n) begin
            mode <= 2'd0; volume <= 3'd7; written <= 64'd0;
            a_head <= 10'd0; a_tail <= 10'd0; a_cnt <= 11'd0; b_head <= 10'd0; b_tail <= 10'd0; b_cnt <= 11'd0;
            due <= 1'b0; busy <= 2'd0; run <= 1'b0; voice <= 2'd0; part <= 2'd0; wants <= 1'b0;
            sum_ready <= 1'b0; sum_l <= 10'sd0; sum_r <= 10'sd0; out_l <= 16'sd0; out_r <= 16'sd0;
            place[0] <= 24'd0; place[1] <= 24'd0; place[2] <= 24'd0; place[3] <= 24'd0;
            step[0] <= 32'd0; step[1] <= 32'd0; step[2] <= 32'd0; step[3] <= 32'd0;
        end else begin
            busy      <= cs ? 2'd2 : busy != 2'd0 ? busy - 2'd1 : 2'd0;
            due       <= tick || due && !start;
            sum_ready <= 1'b0;
            wants     <= a_pop && (a_cnt == 11'd512 || a_cnt == 11'd1) || b_pop && (b_cnt == 11'd512 || b_cnt == 11'd1);

            if (a_pop) begin a_head <= a_head + 10'd1; a_cnt <= a_cnt - 11'd1; end
            if (b_pop) begin b_head <= b_head + 10'd1; b_cnt <= b_cnt - 11'd1; end
            if (start) begin
                sum_l <= a_now; sum_r <= b_now;
                if (mode == 2'd2) begin run <= 1'b1; voice <= 2'd0; part <= 2'd0; end
                else sum_ready <= 1'b1;
            end
            if (run) begin
                part <= part == 2'd2 ? 2'd0 : part + 2'd1;
                if (part == 2'd0) place[voice] <= place[voice] + step[voice][23:0];
                if (part == 2'd2) begin
                    if (sounds) begin sum_l <= sum_l + {{2{~byte_v[7]}}, ~byte_v[7], byte_v[6:0]}; sum_r <= sum_r + {{2{~byte_v[7]}}, ~byte_v[7], byte_v[6:0]}; end
                    voice <= voice + 2'd1;
                    if (voice == 2'd3) begin run <= 1'b0; sum_ready <= 1'b1; end
                end
            end
            if (sum_ready) begin out_l <= scaled_l[17:2]; out_r <= scaled_r[17:2]; end

            if (write && at_reg) begin
                written[addr[5:0]] <= 1'b1;
                if (addr[5:0] == 6'h01) mode <= wdata[1:0];
                if (addr[5:0] == 6'h06) volume <= wdata[7:5];
                if (addr[5:4] == 2'd1 || addr[5:4] == 2'd2)
                    case (addr[2:0])
                        3'd0: ;
                        3'd1: place[addr[4:3] ^ 2'd2][23:16] <= wdata;
                        3'd2: place[addr[4:3] ^ 2'd2][15:8]  <= wdata;
                        3'd3: place[addr[4:3] ^ 2'd2][7:0]   <= wdata;
                        3'd4: step[addr[4:3] ^ 2'd2][31:24]  <= wdata;
                        3'd5: step[addr[4:3] ^ 2'd2][23:16]  <= wdata;
                        3'd6: step[addr[4:3] ^ 2'd2][15:8]   <= wdata;
                        3'd7: step[addr[4:3] ^ 2'd2][7:0]    <= wdata;
                    endcase
            end
            if (a_push) begin a_tail <= a_tail + 10'd1; a_cnt <= a_cnt + 11'd1; end
            if (b_push) begin b_tail <= b_tail + 10'd1; b_cnt <= b_cnt + 11'd1; end
            if (write && at_reg && addr[5:0] == 6'h03 && wdata[7]) begin
                a_head <= 10'd0; a_tail <= 10'd0; a_cnt <= 11'd0; b_head <= 10'd0; b_tail <= 10'd0; b_cnt <= 11'd0;
            end
        end
endmodule
