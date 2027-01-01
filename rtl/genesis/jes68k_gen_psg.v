// ============================================================================
// JES-68K — Sega Genesis square wave chip (SN76489, the one inside the 315-5313)
//
//   - three square waves, 3,579,545 Hz / 32 / period (0 counts as 1)
//   - noise: a register of 16 bits, white (taps 0 and 3) or one pulse in 16,
//     moved on by three fixed speeds or by the third square wave
//   - volume in steps of 2 dB, 15 = off
//
// As on the chip, a voice switches between nothing and its volume, so out is
// never negative: 0..8191 for each voice. jes68k_gen_sound.v removes the mean.
//
// cosim/genesis/test_sound.cpp compares it with the documents and the emulator.
// ============================================================================
`timescale 1ns/1ps

module jes68k_gen_psg (
    input  wire               clk,          // 50 MHz
    input  wire               rst_n,
    input  wire               wr,           // one clock
    input  wire [7:0]         wdata,
    output reg  signed [15:0] out
);
    // 3,579,545 Hz / 16 out of 50 MHz
    localparam [63:0] RATE64 = (64'd3579545 << 32) / 64'd800000000;
    localparam [31:0] RATE   = RATE64[31:0];

    reg [31:0] frac;
    reg        tick;
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin frac <= 32'd0; tick <= 1'b0; end
        else        {tick, frac} <= {1'b0, frac} + {1'b0, RATE};
    end

    // ------------------------------------------------------------------------
    // Registers: a byte with bit 7 chooses one, a byte without goes on with it
    // ------------------------------------------------------------------------
    reg [9:0]  period [0:2];
    reg [3:0]  vol [0:3];
    reg [2:0]  noise;                       // {white, speed}
    reg [2:0]  latch;                       // {voice, volume}
    reg        restart;                     // a write to the noise register starts it again
    wire [2:0] at    = wdata[7] ? wdata[6:4] : latch;
    integer i, k, n;

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            for (i = 0; i < 3; i = i + 1) period[i] <= 10'd0;
            for (i = 0; i < 4; i = i + 1) vol[i] <= 4'd15;
            noise <= 3'd0; latch <= 3'd0; restart <= 1'b0;
        end else begin
            restart <= wr && (at == 3'b110);
            if (wr) begin
                latch <= at;
                if (at[0])             vol[at[2:1]] <= wdata[3:0];
                else if (at == 3'b110) noise <= wdata[2:0];
                else if (wdata[7])     period[at[2:1]][3:0] <= wdata[3:0];
                else                   period[at[2:1]][9:4] <= wdata[5:0];
            end
        end
    end

    // ------------------------------------------------------------------------
    // Counters
    // ------------------------------------------------------------------------
    reg [9:0]  cnt [0:2];
    reg [6:0]  n_cnt;
    reg [3:0]  bits;                        // what the voices put out: noise, 3, 2, 1
    reg        n_half;
    reg [15:0] sr;
    wire       n_end = (n_cnt <= 7'd1);
    wire       step3 = (cnt[2] <= 10'd1) && !bits[2];           // the third square goes up
    wire       n_go  = (noise[1:0] == 2'd3) ? step3 : (n_end && !n_half);

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            for (k = 0; k < 3; k = k + 1) cnt[k] <= 10'd0;
            n_cnt <= 7'd0; n_half <= 1'b0; bits <= 4'd0; sr <= 16'h8000;
        end else begin
            if (tick) begin
                for (k = 0; k < 3; k = k + 1) begin
                    if (cnt[k] <= 10'd1) begin cnt[k] <= period[k]; bits[k] <= !bits[k]; end
                    else                 cnt[k] <= cnt[k] - 10'd1;
                end
                if (n_end) begin n_cnt <= 7'd16 << noise[1:0]; n_half <= !n_half; end
                else       n_cnt <= n_cnt - 7'd1;
                if (n_go) sr <= {noise[2] ? sr[0] ^ sr[3] : sr[0], sr[15:1]};
            end
            if (restart) sr <= 16'h8000;
            bits[3] <= sr[0];
        end
    end

    // ------------------------------------------------------------------------
    // Volume and sum, one voice per clock
    // ------------------------------------------------------------------------
    reg [12:0] level [0:15];
    /* verilator lint_off WIDTHTRUNC */     // $rtoi gives 32 bits, the values fit
    initial for (n = 0; n < 16; n = n + 1) level[n] = (n == 15) ? 0 : $rtoi(8191.0 * $pow(10.0, -n / 10.0) + 0.5);
    /* verilator lint_on WIDTHTRUNC */

    reg [1:0]  voice;
    reg [14:0] sum;
    wire [14:0] more = {2'b00, bits[voice] ? level[vol[voice]] : 13'd0};
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin voice <= 2'd0; sum <= 15'd0; out <= 16'sd0; end
        else begin
            voice <= voice + 2'd1;
            sum   <= (voice == 2'd0) ? more : sum + more;
            if (voice == 2'd0) out <= {1'b0, sum};
        end
    end
endmodule
