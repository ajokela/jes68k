// ============================================================================
// JES-68K — the sound of the Sega Genesis: YM2612 and PSG, mixed for the converter
//
// The FM chip gives 53267 samples a second, the PSG changes 223722 times a second,
// rtl/jes68k_hdmi_audio.v takes 48828 (one pcm_req every 1024 clocks; the values
// for the next request must be ready by then).
//
// Each output sample is a weighted sum of the last 16 samples of the FM chip and
// the last 68 of the PSG: a low-pass at 20 kHz that lies exactly at the time of
// the request, so nothing jumps and no false tones appear. One table serves both:
// 16 FM samples in 1008 steps, 63 steps from one FM sample to the next and 15 from
// one PSG sample to the next (their rates are 5 to 21). Between two steps the
// result is interpolated.
//
// Then: PSG added to both sides, the soft low-pass of the console's output (the
// same as in emulator/src/jes68k_genesis.c), the mean removed, volume, limits.
//
// cosim/genesis/test_sound.cpp compares it with the emulator.
// ============================================================================
`timescale 1ns/1ps

module jes68k_gen_sound (
    input  wire               clk,          // 50 MHz
    input  wire               rst_n,
    input  wire               ym_reset,     // level, resets the YM2612 only

    input  wire               ym_wr,        // one clock
    input  wire [1:0]         ym_addr,
    input  wire               psg_wr,       // one clock
    input  wire [7:0]         wdata,
    output wire [7:0]         ym_status,

    input  wire               pcm_req,      // one clock per stereo sample
    output reg  signed [15:0] pcm_left,
    output reg  signed [15:0] pcm_right
);
    // Loudness: a PSG voice is 0.17 of an FM voice, as in the emulator (0.068 / 0.40)
    localparam signed [17:0] PSG_VOL = 18'sd21229;
    // Volume of everything, 32768 = 1: an FM voice at full level reaches 8192 of 32767
    localparam signed [17:0] VOLUME  = 18'sd65536;

    wire signed [15:0] ym_l, ym_r, psg_out;
    jes68k_gen_ym2612 u_ym (.clk(clk), .rst_n(rst_n), .chip_reset(ym_reset), .wr(ym_wr), .addr(ym_addr), .wdata(wdata),
        .status(ym_status), .out_l(ym_l), .out_r(ym_r), .out_valid());
    jes68k_gen_psg u_psg (.clk(clk), .rst_n(rst_n), .wr(psg_wr), .wdata(wdata), .out(psg_out));

    // ------------------------------------------------------------------------
    // The last samples of both chips. The dividers run in step with those inside
    // the chips (same numbers, same reset), so each sample is stored once, and
    // their fractions say how old the newest one is.
    // ------------------------------------------------------------------------
    localparam [63:0] FM64  = (64'd7670454 << 32) / 64'd7200000000;
    localparam [63:0] PSG64 = (64'd3579545 << 32) / 64'd800000000;
    localparam [31:0] FM_RATE = FM64[31:0], PSG_RATE = PSG64[31:0];

    reg  [31:0] fm_frac, ps_frac;
    wire [32:0] fm_sum = {1'b0, fm_frac} + {1'b0, FM_RATE};
    wire [32:0] ps_sum = {1'b0, ps_frac} + {1'b0, PSG_RATE};
    reg  [4:0]  fm_in;                      // place of the newest sample
    reg  [6:0]  ps_in;
    reg  [4:0]  fresh;                      // samples since the reset; before 18 the memories hold old sound
    wire        filled = (fresh == 5'd18);
    reg  [31:0] fm_mem [0:31];
    reg  [14:0] ps_mem [0:127];
    integer i;
    initial begin
        for (i = 0; i < 32; i = i + 1)  fm_mem[i] = 32'd0;
        for (i = 0; i < 128; i = i + 1) ps_mem[i] = 15'd0;
    end

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin fm_frac <= 32'd0; ps_frac <= 32'd0; fm_in <= 5'd0; ps_in <= 7'd0; fresh <= 5'd0; end
        else begin
            fm_frac <= fm_sum[31:0];
            ps_frac <= ps_sum[31:0];
            if (fm_sum[32]) fm_in <= fm_in + 5'd1;
            if (fm_sum[32] && !filled) fresh <= fresh + 5'd1;
            if (ps_sum[32]) ps_in <= ps_in + 7'd1;
        end
    end

    // ------------------------------------------------------------------------
    // Weights: sin(x)/x with a Blackman window, 131072 = 1
    // ------------------------------------------------------------------------
    localparam real PI = 3.14159265358979323846;
    localparam real FC = 20000.0 / 53267.0;
    reg signed [17:0] weight [0:1023];
    integer n;
    /* verilator lint_off WIDTHTRUNC */     // $rtoi gives 32 bits, the values fit
    initial for (n = 0; n < 1024; n = n + 1)
        weight[n] = (n > 1008) ? 0 : $rtoi($floor(0.5 + 131072.0
            * $sin(2.0 * PI * FC * (n - 503.999999) / 63.0) / (PI * (n - 503.999999) / 63.0)
            * (0.42 + 0.5 * $cos(PI * (n - 503.999999) / 504.0) + 0.08 * $cos(PI * (n - 503.999999) / 252.0))));
    /* verilator lint_on WIDTHTRUNC */

    // ------------------------------------------------------------------------
    // Six sums per output sample: left, right, PSG, each at two steps of the table
    // ------------------------------------------------------------------------
    reg        busy;
    reg [2:0]  pass;                        // {what, step}
    reg [6:0]  left;                        // samples still to come in this sum, less one
    reg [9:0]  w_ad;
    reg [6:0]  s_ad;
    reg [4:0]  fm_at;
    reg [6:0]  ps_at;
    reg [21:0] fm_pos;                      // {step, fraction}
    reg [19:0] ps_pos;

    wire [2:0] pass_n = pass + 3'd1;
    wire [9:0] w_from = (pass_n[2] ? {6'd0, ps_pos[19:16]} : {4'd0, fm_pos[21:16]}) + {9'd0, pass_n[0]};

    // stage 1: out of the memories; stage 2: weight and sample; stage 3: product; stage 4: sum
    reg signed [17:0] w_q;
    reg [31:0]        fm_q;
    reg [14:0]        ps_q;
    reg [2:0]         p1, p2, p3, p4;
    reg               v1, v2, v3, first1, first2, first3, last1, last2, last3, last4;
    reg signed [17:0] w_r;
    reg signed [15:0] s_r;
    wire signed [15:0] s_q = p1[2] ? {1'b0, ps_q} : p1[1] ? fm_q[15:0] : fm_q[31:16];
    reg signed [33:0] prod;
    reg signed [39:0] sum;
    wire signed [39:0] sum_n = (first3 ? 40'sd0 : sum) + {{6{prod[33]}}, prod};

    always @(posedge clk) begin
        if (fm_sum[32]) fm_mem[fm_in + 5'd1] <= {ym_l, ym_r};
        if (ps_sum[32]) ps_mem[ps_in + 7'd1] <= psg_out[14:0];
        w_q  <= weight[w_ad];
        fm_q <= fm_mem[s_ad[4:0]];
        ps_q <= ps_mem[s_ad];
        w_r  <= w_q;
        s_r  <= filled ? s_q : 16'sd0;
        prod <= w_r * s_r;
    end

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            busy <= 1'b0; pass <= 3'd0; left <= 7'd0; w_ad <= 10'd0; s_ad <= 7'd0; fm_at <= 5'd0; ps_at <= 7'd0; fm_pos <= 22'd0; ps_pos <= 20'd0;
            p1 <= 3'd0; p2 <= 3'd0; p3 <= 3'd0; p4 <= 3'd0; v1 <= 1'b0; v2 <= 1'b0; v3 <= 1'b0;
            first1 <= 1'b0; first2 <= 1'b0; first3 <= 1'b0; last1 <= 1'b0; last2 <= 1'b0; last3 <= 1'b0; last4 <= 1'b0; sum <= 40'sd0;
        end else begin
            if (pcm_req) begin
                fm_at  <= fm_in;
                ps_at  <= ps_in;
                fm_pos <= {fm_frac[31:16], 6'd0} - {6'd0, fm_frac[31:16]};       // times 63
                ps_pos <= {ps_frac[31:16], 4'd0} - {4'd0, ps_frac[31:16]};       // times 15
                pass   <= 3'd7;
                left   <= 7'd0;
                busy   <= 1'b1;
            end else if (busy) begin
                left <= left - 7'd1;
                w_ad <= w_ad + (pass[2] ? 10'd15 : 10'd63);
                s_ad <= s_ad - 7'd1;
                if (left == 7'd0) begin
                    pass <= pass_n;
                    w_ad <= w_from;
                    s_ad <= pass_n[2] ? ps_at : {2'd0, fm_at};
                    left <= pass_n[2] ? 7'd67 : 7'd15;
                    if (pass == 3'd5) busy <= 1'b0;
                end
            end
            // w_ad and s_ad belong to pass; 7 is the clock before the first sum
            v1 <= busy && pass != 3'd7; p1 <= pass; first1 <= (left == (pass[2] ? 7'd67 : 7'd15)); last1 <= (left == 7'd0);
            v2 <= v1; p2 <= p1; first2 <= first1; last2 <= last1;
            v3 <= v2; p3 <= p2; first3 <= first2; last3 <= last2;
            if (v3) sum <= sum_n;
            last4 <= v3 && last3; p4 <= p3;
        end
    end

    // ------------------------------------------------------------------------
    // From the sums to the output, one step per clock
    // ------------------------------------------------------------------------
    reg signed [17:0] y0, left_y, right_y, psg_y, ma, mb;
    reg signed [35:0] mp;
    reg [4:0]         st;                   // 0 = nothing to do
    reg [1:0]         what;
    reg signed [19:0] x;
    reg signed [27:0] low_l, low_r, err, part1, part2;           // 8 bits after the point
    reg signed [37:0] mean_l, mean_r;                            // 18 bits after the point
    reg signed [28:0] v;
    reg               side;

    wire signed [17:0] sum_y  = p4[2] ? sum[35:18] : sum[33:16];
    wire signed [17:0] y_now  = y0 + mp[33:16];
    wire signed [27:0] low    = side ? low_r : low_l;
    wire signed [37:0] mean   = side ? mean_r : mean_l;
    wire signed [20:0] v_y    = v[28:8];
    wire signed [19:0] out_y  = mp[35:16] + {19'd0, mp[15]};
    wire signed [15:0] out_c  = (out_y > 20'sd32767) ? 16'sh7FFF : (out_y < -20'sd32768) ? 16'sh8000 : out_y[15:0];

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            y0 <= 18'sd0; left_y <= 18'sd0; right_y <= 18'sd0; psg_y <= 18'sd0; ma <= 18'sd0; mb <= 18'sd0; mp <= 36'sd0; st <= 5'd0; what <= 2'd0; x <= 20'sd0;
            low_l <= 28'sd0; low_r <= 28'sd0; err <= 28'sd0; part1 <= 28'sd0; part2 <= 28'sd0; mean_l <= 38'sd0; mean_r <= 38'sd0; v <= 29'sd0; side <= 1'b0;
            pcm_left <= 16'sd0; pcm_right <= 16'sd0;
        end else begin
            mp <= ma * mb;
            if (st != 5'd0) st <= st + 5'd1;
            if (last4) begin
                if (!p4[0]) y0 <= sum_y;
                else begin                                       // between the two steps of the table
                    ma <= sum_y - y0;
                    mb <= {2'd0, p4[2] ? ps_pos[15:0] : fm_pos[15:0]};
                    what <= p4[2:1]; st <= 5'd1;
                end
            end
            case (st)
                5'd2: begin
                    if (what == 2'd0) left_y  <= y_now;
                    if (what == 2'd1) right_y <= y_now;
                    if (what != 2'd2) st <= 5'd0;
                    ma <= y_now; mb <= PSG_VOL;
                end
                5'd4: psg_y <= mp[34:17];
                5'd5: begin x <= {{2{left_y[17]}}, left_y} + {{2{psg_y[17]}}, psg_y}; side <= 1'b0; end
                // low-pass: 0.582 of the way to the new value; first the left side, then the right
                5'd6, 5'd13: err <= {x, 8'd0} - low;
                5'd7, 5'd14: begin part1 <= (err >>> 1) + (err >>> 4); part2 <= (err >>> 6) + (err >>> 8); end
                5'd8, 5'd15: if (side) low_r <= low_r + part1 + part2; else low_l <= low_l + part1 + part2;
                // without the mean: high-pass at 7.6 Hz
                5'd9, 5'd16: v <= {low[27], low} - {mean[37], mean[37:10]};
                5'd10, 5'd17: begin
                    if (side) mean_r <= mean_r + {{9{v[28]}}, v}; else mean_l <= mean_l + {{9{v[28]}}, v};
                    ma <= (v_y > 21'sd131071) ? 18'sh1FFFF : (v_y < -21'sd131072) ? 18'sh20000 : v_y[17:0];
                    mb <= VOLUME;
                end
                5'd12: begin pcm_left <= out_c; x <= {{2{right_y[17]}}, right_y} + {{2{psg_y[17]}}, psg_y}; side <= 1'b1; end
                5'd19: begin pcm_right <= out_c; st <= 5'd0; end
                default: ;
            endcase
        end
    end
endmodule
