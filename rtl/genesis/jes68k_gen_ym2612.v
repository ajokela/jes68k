// ============================================================================
// JES-68K — Sega Genesis FM sound chip (Yamaha YM2612) for the FPGA
//
//   - 6 channels with 4 operators each, 8 algorithms, feedback, detune, multiple
//   - envelopes with key scaling and the eight SSG shapes
//   - LFO for tremolo and vibrato, channel 3 with four frequencies, CSM
//   - DAC on channel 6, timers A and B, busy flag
//
// One operator unit does the work of all 24, one after the other, in the order of
// the chip: S1 of all channels, then S3, S2, S4. That order decides which results
// an operator sees: S3 gets those of S1 and S2 from the sample before, S4 that of
// S2. A sample takes 456 of its 938 clocks.
//
// Every channel leaves the chip with 9 bits, as on the real one. out_l and out_r
// are the sums of six channels times 16.
//
// Differences: a key that goes off and on within one sample starts its note again
// (the real chip can miss that), the DAC starts in its middle, the test registers
// 21 and 2C do nothing, and the rough steps of the real converter near zero are
// not copied.
//
// cosim/genesis/test_sound.cpp compares it with the documents and the emulator.
// ============================================================================
`timescale 1ns/1ps

module jes68k_gen_ym2612 (
    input  wire               clk,          // 50 MHz
    input  wire               rst_n,
    input  wire               chip_reset,   // level

    input  wire               wr,           // one clock
    input  wire [1:0]         addr,         // 0, 2: register number, 1, 3: value
    input  wire [7:0]         wdata,
    output wire [7:0]         status,       // busy, timer B, timer A

    output reg  signed [15:0] out_l,
    output reg  signed [15:0] out_r,
    output reg                out_valid     // one clock per sample, 53267 Hz
);
    // 7,670,454 Hz / 144 out of 50 MHz
    localparam [63:0] RATE64 = (64'd7670454 << 32) / 64'd7200000000;
    localparam [31:0] RATE   = RATE64[31:0];
    // 32 cycles of 6 clocks at 7,670,454 Hz
    localparam [10:0] BUSY   = 11'd1251;

    localparam [1:0] E_ATTACK = 2'd0, E_DECAY = 2'd1, E_SUSTAIN = 2'd2, E_RELEASE = 2'd3;

    reg [31:0] frac;
    reg        go;                          // a new sample
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin frac <= 32'd0; go <= 1'b0; end
        else        {go, frac} <= {1'b0, frac} + {1'b0, RATE};
    end

    // ------------------------------------------------------------------------
    // Writes. A reset clears the memories in 32 clocks; writes wait that long.
    // ------------------------------------------------------------------------
    reg  [5:0]  clr;
    wire        clearing = !clr[5];
    reg  [8:0]  sel;                        // part and number of the register
    reg  [16:0] q_mem [0:15];
    reg  [3:0]  q_in, q_out;
    reg         w_en;
    reg  [8:0]  w_reg;
    reg  [7:0]  w_d;
    reg  [10:0] busy;

    always @(posedge clk) if (wr && addr[0]) q_mem[q_in] <= {sel, wdata};
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            clr <= 6'd0; sel <= 9'd0; q_in <= 4'd0; q_out <= 4'd0; w_en <= 1'b0; w_reg <= 9'd0; w_d <= 8'd0; busy <= 11'd0;
        end else if (chip_reset) begin
            clr <= 6'd0; sel <= 9'd0; q_in <= 4'd0; q_out <= 4'd0; w_en <= 1'b0; busy <= 11'd0;
        end else begin
            if (clearing) clr <= clr + 6'd1;
            if (wr && !addr[0]) sel <= {addr[1], wdata};
            if (wr && addr[0]) begin q_in <= q_in + 4'd1; busy <= BUSY; end
            else if (busy != 11'd0) busy <= busy - 11'd1;
            w_en <= !clearing && (q_in != q_out);
            if (!clearing && (q_in != q_out)) begin {w_reg, w_d} <= q_mem[q_out]; q_out <= q_out + 4'd1; end
        end
    end

    wire [7:0] w_no   = w_reg[7:0];
    wire       w_some = w_en && (w_no[1:0] != 2'd3);
    wire       w_op   = w_some && (w_no >= 8'h30) && (w_no < 8'hA0);
    wire       w_glob = w_en && !w_reg[8] && (w_no[7:4] == 4'h2);
    wire [4:0] op_wa  = clearing ? clr[4:0] : {w_no[3:2], w_reg[8], w_no[1:0]};
    wire [2:0] ch_wa  = op_wa[2:0];
    wire [7:0] wd     = clearing ? 8'd0 : w_d;

    // ------------------------------------------------------------------------
    // Memories: operators at {group, channel}, group 0..3 = S1, S3, S2, S4;
    // channels 1..6 at 0, 1, 2, 4, 5, 6
    // ------------------------------------------------------------------------
    reg [6:0]  m_mul [0:31], m_tl [0:31];
    reg [7:0]  m_ar [0:31], m_d1 [0:31], m_sl [0:31];
    reg [4:0]  m_d2 [0:31];
    reg [3:0]  m_ssg [0:31];
    reg [13:0] m_freq [0:7], m_f3 [0:3];    // {block, F-number}
    reg [5:0]  m_alg [0:7];                 // {feedback, algorithm}
    reg [7:0]  m_pan [0:7];                 // {left, right, tremolo, -, vibrato}
    reg [5:0]  a4, ac;                      // upper part of a frequency, waits for the lower

    always @(posedge clk) begin
        if (clearing || (w_op && w_no[7:4] == 4'h3)) m_mul[op_wa] <= wd[6:0];
        if (clearing || (w_op && w_no[7:4] == 4'h4)) m_tl[op_wa]  <= wd[6:0];
        if (clearing || (w_op && w_no[7:4] == 4'h5)) m_ar[op_wa]  <= wd;
        if (clearing || (w_op && w_no[7:4] == 4'h6)) m_d1[op_wa]  <= wd;
        if (clearing || (w_op && w_no[7:4] == 4'h7)) m_d2[op_wa]  <= wd[4:0];
        if (clearing || (w_op && w_no[7:4] == 4'h8)) m_sl[op_wa]  <= wd;
        if (clearing || (w_op && w_no[7:4] == 4'h9)) m_ssg[op_wa] <= wd[3:0];
        if (clearing || (w_some && w_no[7:2] == 6'b101000)) m_freq[ch_wa] <= clearing ? 14'd0 : {a4, w_d};
        if (clearing || (w_some && w_no[7:2] == 6'b101100)) m_alg[ch_wa]  <= wd[5:0];
        if (clearing || (w_some && w_no[7:2] == 6'b101101)) m_pan[ch_wa]  <= clearing ? 8'hC0 : w_d;
        // A8, A9, AA: S3, S1, S2 of channel 3
        if (clearing || (w_some && !w_reg[8] && w_no[7:2] == 6'b101010))
            m_f3[clearing ? clr[1:0] : {w_no[1], !w_no[0] && !w_no[1]}] <= clearing ? 14'd0 : {ac, w_d};
    end

    // ------------------------------------------------------------------------
    // Global registers, timers, LFO and the counter of the envelopes
    // ------------------------------------------------------------------------
    reg [3:0]  lfo;
    reg [9:0]  ta, ta_cnt;
    reg [7:0]  tb, tb_cnt;
    reg [3:0]  tb_pre;
    reg [7:0]  mode;
    reg        flag_a, flag_b;
    reg        csm;                         // timer A strikes channel 3 in this sample
    reg [7:0]  dac;
    reg        dac_on;
    reg [31:0] keys;                        // {channel, operator}
    reg [31:0] again;                       // the key was off since the last sample
    reg [6:0]  lfo_div, lfo_n;
    reg [1:0]  eg_div;
    reg        eg_tick;
    reg [11:0] eg_n;                        // 1..4095

    reg        run, done;
    reg [4:0]  step;
    reg [1:0]  grp;
    reg [2:0]  ch;
    wire [4:0] key_no = {ch, grp[0], grp[1]};

    assign status = {busy != 11'd0, 5'd0, flag_b, flag_a};

    reg [6:0] lfo_len;                      // samples per step of the LFO
    always @(*) begin
        case (lfo[2:0])
            3'd0: lfo_len = 7'd108;
            3'd1: lfo_len = 7'd77;
            3'd2: lfo_len = 7'd71;
            3'd3: lfo_len = 7'd67;
            3'd4: lfo_len = 7'd62;
            3'd5: lfo_len = 7'd44;
            3'd6: lfo_len = 7'd8;
            default: lfo_len = 7'd5;
        endcase
    end

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            lfo <= 4'd0; ta <= 10'd0; ta_cnt <= 10'd0; tb <= 8'd0; tb_cnt <= 8'd0; tb_pre <= 4'd0; mode <= 8'd0;
            flag_a <= 1'b0; flag_b <= 1'b0; csm <= 1'b0; dac <= 8'h80; dac_on <= 1'b0; keys <= 32'd0; again <= 32'd0;
            lfo_div <= 7'd0; lfo_n <= 7'd0; eg_div <= 2'd0; eg_tick <= 1'b0; eg_n <= 12'd0; a4 <= 6'd0; ac <= 6'd0;
        end else if (chip_reset || clearing) begin
            lfo <= 4'd0; ta <= 10'd0; ta_cnt <= 10'd0; tb <= 8'd0; tb_cnt <= 8'd0; tb_pre <= 4'd0; mode <= 8'd0;
            flag_a <= 1'b0; flag_b <= 1'b0; csm <= 1'b0; dac <= 8'h80; dac_on <= 1'b0; keys <= 32'd0; again <= 32'd0;
            lfo_div <= 7'd0; lfo_n <= 7'd0; eg_div <= 2'd0; eg_tick <= 1'b0; eg_n <= 12'd0; a4 <= 6'd0; ac <= 6'd0;
        end else begin
            if (go) begin
                csm <= 1'b0;
                if (mode[0]) begin
                    ta_cnt <= ta_cnt + 10'd1;
                    if (ta_cnt == 10'h3FF) begin
                        ta_cnt <= ta;
                        if (mode[2]) flag_a <= 1'b1;
                        csm <= (mode[7:6] == 2'b10);
                    end
                end
                tb_pre <= tb_pre + 4'd1;
                if (mode[1] && tb_pre == 4'd15) begin
                    tb_cnt <= tb_cnt + 8'd1;
                    if (tb_cnt == 8'hFF) begin
                        tb_cnt <= tb;
                        if (mode[3]) flag_b <= 1'b1;
                    end
                end
                if (!lfo[3]) begin lfo_div <= 7'd0; lfo_n <= 7'd0; end
                else if (lfo_div + 7'd1 >= lfo_len) begin lfo_div <= 7'd0; lfo_n <= lfo_n + 7'd1; end
                else lfo_div <= lfo_div + 7'd1;
                eg_tick <= (eg_div == 2'd2);
                eg_div  <= (eg_div == 2'd2) ? 2'd0 : eg_div + 2'd1;
                if (eg_div == 2'd2) eg_n <= (eg_n == 12'hFFF) ? 12'd1 : eg_n + 12'd1;
            end
            if (run && step == 5'd0) again[key_no] <= 1'b0;
            if (w_glob) case (w_no[3:0])
                4'h2: lfo     <= w_d[3:0];
                4'h4: ta[9:2] <= w_d;
                4'h5: ta[1:0] <= w_d[1:0];
                4'h6: tb      <= w_d;
                4'h7: begin
                    mode <= w_d;
                    if (w_d[0] && !mode[0]) ta_cnt <= ta;
                    if (w_d[1] && !mode[1]) tb_cnt <= tb;
                    if (w_d[4]) flag_a <= 1'b0;
                    if (w_d[5]) flag_b <= 1'b0;
                end
                4'h8: if (w_d[1:0] != 2'd3) begin
                    keys[{w_d[2:0], 2'b00} +: 4] <= w_d[7:4];
                    if (!w_d[4]) again[{w_d[2:0], 2'd0}] <= 1'b1;
                    if (!w_d[5]) again[{w_d[2:0], 2'd1}] <= 1'b1;
                    if (!w_d[6]) again[{w_d[2:0], 2'd2}] <= 1'b1;
                    if (!w_d[7]) again[{w_d[2:0], 2'd3}] <= 1'b1;
                end
                4'hA: dac    <= w_d;
                4'hB: dac_on <= w_d[7];
                default: ;
            endcase
            if (w_some && w_no[7:2] == 6'b101001) a4 <= w_d[5:0];
            if (w_some && w_no[7:2] == 6'b101011) ac <= w_d[5:0];
        end
    end

    // ------------------------------------------------------------------------
    // Tables, calculated from their formulas
    // ------------------------------------------------------------------------
    localparam real PI = 3.14159265358979323846;
    reg [11:0] sin_rom [0:255];             // -log2(sin) of a quarter wave, 8 bits after the point
    reg [10:0] exp_rom [0:255];             // 2^-x, 10 bits after the point
    integer i;
    /* verilator lint_off WIDTHTRUNC */     // $rtoi gives 32 bits, the values fit
    initial for (i = 0; i < 256; i = i + 1) begin
        sin_rom[i] = $rtoi(-256.0 * $ln($sin((2.0 * i + 1.0) * PI / 1024.0)) / $ln(2.0) + 0.5);
        exp_rom[i] = $rtoi(2048.0 * $pow(2.0, -(i + 1.0) / 256.0) + 0.5);
    end
    /* verilator lint_on WIDTHTRUNC */

    // Detune: one curve, entered at three places
    function [4:0] detune(input [1:0] dt, input [4:0] kc);
        reg [5:0] at;
        begin
            at = {1'b0, (kc > 5'd28) ? 5'd28 : kc} + ((dt == 2'd3) ? 6'd12 : (dt == 2'd2) ? 6'd8 : 6'd0);
            if (dt == 2'd0)       detune = 5'd0;
            else if (at < 6'd4)   detune = 5'd0;
            else if (at < 6'd12)  detune = 5'd1;
            else if (at < 6'd17)  detune = 5'd2;
            else if (at < 6'd20)  detune = 5'd3;
            else if (at < 6'd23)  detune = 5'd4;
            else if (at < 6'd25)  detune = 5'd5;
            else if (at < 6'd27)  detune = 5'd6;
            else case (at)
                6'd27: detune = 5'd7;
                6'd28, 6'd29: detune = 5'd8;
                6'd30: detune = 5'd9;
                6'd31: detune = 5'd10;
                6'd32: detune = 5'd11;
                6'd33: detune = 5'd12;
                6'd34: detune = 5'd13;
                6'd35: detune = 5'd14;
                6'd36: detune = 5'd16;
                6'd37: detune = 5'd17;
                6'd38: detune = 5'd19;
                6'd39: detune = 5'd20;
                default: detune = 5'd22;
            endcase
        end
    endfunction

    // Vibrato: depth in quarters of the upper 7 bits of the F-number, for a quarter wave of 8 steps
    function [2:0] bend(input [2:0] pms, input [2:0] at);
        reg [23:0] row;
        begin
            case (pms)
                3'd0:    row = {3'd0, 3'd0, 3'd0, 3'd0, 3'd0, 3'd0, 3'd0, 3'd0};
                3'd1:    row = {3'd1, 3'd1, 3'd1, 3'd1, 3'd0, 3'd0, 3'd0, 3'd0};
                3'd2:    row = {3'd2, 3'd2, 3'd1, 3'd1, 3'd1, 3'd0, 3'd0, 3'd0};
                3'd3:    row = {3'd3, 3'd3, 3'd2, 3'd2, 3'd1, 3'd1, 3'd0, 3'd0};
                3'd4:    row = {3'd4, 3'd3, 3'd2, 3'd2, 3'd2, 3'd1, 3'd0, 3'd0};
                default: row = {3'd6, 3'd5, 3'd4, 3'd4, 3'd3, 3'd2, 3'd0, 3'd0};
            endcase
            bend = row[{2'd0, at} * 5'd3 +: 3];
        end
    endfunction

    // ------------------------------------------------------------------------
    // The operator unit
    // ------------------------------------------------------------------------
    // Results that other operators need: {sample before, this sample}
    reg signed [13:0] h1a [0:7], h1b [0:7], h2a [0:7], h2b [0:7], h3 [0:7];
    reg signed [8:0]  m_acc [0:7];
    reg [33:0]        m_state [0:31];       // {phase, attenuation, envelope, inverted, key}

    // the operator at work
    reg [13:0] freq;
    reg [6:0]  mul, tl;
    reg [7:0]  ar, d1, sl;
    reg [4:0]  d2;
    reg [3:0]  ssg;
    reg [5:0]  fbalg;
    reg [7:0]  pan;
    reg        key, key_was, strike, press, let_go;
    reg [19:0] ph;
    reg [9:0]  att;
    reg [1:0]  env;
    reg        inv;
    reg signed [13:0] o1a, o1b, o2a, o2b, o3;
    reg signed [8:0]  acc;

    reg [4:0]  kc, ksr, dtv;
    reg [2:0]  dep;
    reg [7:0]  pmb;
    reg signed [14:0] msum;
    reg [9:0]  mod;
    reg [11:0] f12;
    reg        at_once;                     // attack rate 62 and 63
    reg [16:0] base, ph_step;
    reg [19:0] ph_inc;
    reg [5:0]  rate;
    reg [2:0]  eg_at;
    reg        eg_hit, eg_move;
    reg [1:0]  eg_k;
    reg [9:0]  pha;
    reg        sgn1, sgn2;
    reg [11:0] sin_q;
    reg [10:0] exp_q;
    reg [9:0]  level;
    reg [12:0] tot;
    reg [4:0]  tot_sh;
    reg signed [13:0] res;
    reg signed [9:0]  sum9;
    reg signed [8:0]  chan;
    reg signed [11:0] mix_l, mix_r;

    wire [2:0] alg    = fbalg[2:0];
    wire [2:0] fb     = fbalg[5:3];
    wire       own3   = (ch == 3'd2) && (mode[7:6] != 2'd0) && (grp != 2'd3);
    wire [4:0] op_ra  = {grp, ch};
    wire       ssg_on = ssg[3];
    wire       flip   = inv ^ ssg[2];
    wire       loop   = key && ssg_on && att[9] && !press;     // an SSG shape has reached its end
    wire       inv_n  = ssg[1] ? (ssg[0] | !inv) : inv;
    wire signed [14:0] mfb = msum >>> (4'd10 - {1'b0, fb});
    wire [9:0] sl_att = (sl[7:4] == 4'hF) ? 10'd992 : {1'b0, sl[7:4], 5'd0};
    wire [6:0] ar2    = {1'b0, ar[4:0], 1'b0} + {2'd0, ksr};
    reg  [4:0] r_sel;
    wire [6:0] r2     = {1'b0, r_sel, 1'b0} + {2'd0, ksr};
    wire [3:0] eg_shr = (rate[5:2] >= 4'd12) ? 4'd0 : 4'd11 - rate[5:2];
    wire [11:0] eg_v  = eg_n >> eg_shr;
    wire signed [10:0] natt = {1'b1, ~att};                    // -(att + 1)
    wire signed [10:0] a_dn = natt >>> (3'd4 - {1'b0, eg_k});
    wire [10:0] a_sum = {1'b0, att} + (ssg_on ? (11'd4 << eg_k) : (11'd1 << eg_k));
    wire [6:0] lfo_am = {lfo_n[5:0] ^ {6{!lfo_n[6]}}, 1'b0};    // 126..0..126
    wire [6:0] trem   = !d1[7] ? 7'd0 : (pan[5:4] == 2'd3) ? lfo_am : (pan[5:4] == 2'd2) ? {1'b0, lfo_am[6:1]} :
                        (pan[5:4] == 2'd1) ? {3'd0, lfo_am[6:3]} : 7'd0;
    wire [10:0] l_am  = {1'b0, level} + {4'd0, trem};
    wire [10:0] l_tl  = {1'b0, level} + {1'b0, tl, 3'd0};
    wire [7:0] pmv    = (pan[2:0] == 3'd7) ? pmb : (pan[2:0] == 3'd6) ? {1'b0, pmb[7:1]} : {2'd0, pmb[7:2]};
    wire [18:0] f_oct = {7'd0, f12} << freq[13:11];
    wire [20:0] ph_mul = ph_step * mul[3:0];
    wire       carrier = (grp == 2'd3) || (grp == 2'd2 && alg >= 3'd4) || (grp == 2'd1 && alg >= 3'd5) || (alg == 3'd7);
    wire [12:0] mant  = {exp_q, 2'b00} >> tot_sh;
    wire signed [8:0] clip = (sum9[9] != sum9[8]) ? {sum9[9], {8{!sum9[9]}}} : sum9[8:0];
    wire       last_op = (grp == 2'd3) && (ch == 3'd6);

    always @(*) begin
        case (env)
            E_ATTACK:  r_sel = ar[4:0];
            E_DECAY:   r_sel = d1[4:0];
            E_SUSTAIN: r_sel = d2;
            default:   r_sel = {sl[3:0], 1'b1};
        endcase
    end

    // The two results that bend the phase of this operator
    reg signed [13:0] ma, mb;
    always @(*) begin
        ma = 14'sd0; mb = 14'sd0;
        case (grp)
            2'd0: begin ma = o1a; mb = o1b; end                               // S1: its own last two
            2'd1: begin                                                       // S3
                if (alg == 3'd1 || alg == 3'd5) ma = o1b;
                if (alg <= 3'd2) mb = o2a;
            end
            2'd2: if (alg == 3'd0 || (alg >= 3'd3 && alg != 3'd7)) ma = o1a;  // S2
            default: begin                                                    // S4
                if (alg == 3'd2 || alg == 3'd5) ma = o1a;
                if (alg == 3'd3) ma = o2b;
                if (alg <= 3'd4) mb = o3;
            end
        endcase
    end

    always @(posedge clk) begin
        sin_q <= sin_rom[pha[8] ? ~pha[7:0] : pha[7:0]];
        exp_q <= exp_rom[tot[7:0]];
        if (clearing) begin
            m_state[clr[4:0]] <= {20'd0, 10'h3FF, E_RELEASE, 2'b00};
            h1a[clr[2:0]] <= 14'sd0; h1b[clr[2:0]] <= 14'sd0; h2a[clr[2:0]] <= 14'sd0; h2b[clr[2:0]] <= 14'sd0; h3[clr[2:0]] <= 14'sd0;
        end else if (run && step == 5'd17) begin
            m_state[op_ra] <= {ph, att, env, inv, key};
            if (grp == 2'd0) begin h1a[ch] <= res; h1b[ch] <= o1a; end
            if (grp == 2'd1) h3[ch] <= res;
            if (grp == 2'd2) begin h2a[ch] <= res; h2b[ch] <= o2a; end
        end
        if (run && step == 5'd17) m_acc[ch] <= clip;
    end

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            run <= 1'b0; done <= 1'b0; step <= 5'd0; grp <= 2'd0; ch <= 3'd0; out_l <= 16'sd0; out_r <= 16'sd0; out_valid <= 1'b0; mix_l <= 12'sd0; mix_r <= 12'sd0;
            freq <= 14'd0; mul <= 7'd0; tl <= 7'd0; ar <= 8'd0; d1 <= 8'd0; sl <= 8'd0; d2 <= 5'd0; ssg <= 4'd0; fbalg <= 6'd0; pan <= 8'd0;
            key <= 1'b0; key_was <= 1'b0; strike <= 1'b0; press <= 1'b0; let_go <= 1'b0; ph <= 20'd0; att <= 10'h3FF; env <= E_RELEASE; inv <= 1'b0;
            o1a <= 14'sd0; o1b <= 14'sd0; o2a <= 14'sd0; o2b <= 14'sd0; o3 <= 14'sd0; acc <= 9'sd0;
            kc <= 5'd0; ksr <= 5'd0; dtv <= 5'd0; dep <= 3'd0; pmb <= 8'd0; msum <= 15'sd0; mod <= 10'd0; f12 <= 12'd0; at_once <= 1'b0;
            base <= 17'd0; ph_step <= 17'd0; ph_inc <= 20'd0; rate <= 6'd0; eg_at <= 3'd0; eg_hit <= 1'b0; eg_move <= 1'b0; eg_k <= 2'd0;
            pha <= 10'd0; sgn1 <= 1'b0; sgn2 <= 1'b0; level <= 10'd0; tot <= 13'd0; tot_sh <= 5'd0; res <= 14'sd0; sum9 <= 10'sd0; chan <= 9'sd0;
        end else if (chip_reset || clearing) begin
            run <= 1'b0; done <= 1'b0; out_l <= 16'sd0; out_r <= 16'sd0; out_valid <= go;
        end else begin
            out_valid <= 1'b0; done <= 1'b0;
            if (go) begin run <= 1'b1; step <= 5'd0; grp <= 2'd0; ch <= 3'd0; mix_l <= 12'sd0; mix_r <= 12'sd0; end
            else if (run) begin
                step <= step + 5'd1;
                case (step)
                    // everything about this operator
                    5'd0: begin
                        freq <= own3 ? m_f3[grp] : m_freq[ch];
                        mul <= m_mul[op_ra]; tl <= m_tl[op_ra]; ar <= m_ar[op_ra]; d1 <= m_d1[op_ra]; d2 <= m_d2[op_ra]; sl <= m_sl[op_ra]; ssg <= m_ssg[op_ra];
                        fbalg <= m_alg[ch]; pan <= m_pan[ch];
                        {ph, att, env, inv, key_was} <= m_state[op_ra];
                        key    <= keys[key_no] || (csm && ch == 3'd2);
                        strike <= again[key_no];
                        o1a <= h1a[ch]; o1b <= h1b[ch]; o2a <= h2a[ch]; o2b <= h2b[ch]; o3 <= h3[ch];
                        acc <= (grp == 2'd0) ? 9'sd0 : m_acc[ch];
                    end
                    5'd1: begin
                        kc     <= {freq[13:11], freq[10], freq[10] ? |freq[9:7] : &freq[9:7]};
                        dep    <= bend(pan[2:0], lfo_n[4:2] ^ {3{lfo_n[5]}});
                        press  <= key && (!key_was || strike);
                        let_go <= !key && key_was;
                        msum   <= {ma[13], ma} + {mb[13], mb};
                    end
                    5'd2: begin
                        ksr <= kc >> (2'd3 - ar[7:6]);
                        dtv <= detune(mul[5:4], kc);
                        pmb <= (dep[2] ? {1'b0, freq[10:4]} : 8'd0) + (dep[1] ? {2'd0, freq[10:5]} : 8'd0) + (dep[0] ? {3'd0, freq[10:6]} : 8'd0);
                        mod <= (grp != 2'd0) ? msum[10:1] : (fb == 3'd0) ? 10'd0 : mfb[9:0];
                    end
                    5'd3: begin
                        f12     <= lfo_n[6] ? {freq[10:0], 1'b0} - {4'd0, pmv} : {freq[10:0], 1'b0} + {4'd0, pmv};
                        at_once <= (ar[4:0] != 5'd0) && (ar2 >= 7'd62);
                    end
                    // key on, key off, end of an SSG shape
                    5'd4: begin
                        base <= f_oct[18:2];
                        if (press) begin
                            env <= E_ATTACK; inv <= 1'b0; ph <= 20'd0;
                            if (at_once) att <= 10'd0;
                        end else if (let_go) begin
                            env <= E_RELEASE; inv <= 1'b0;
                            if (ssg_on && flip) att <= 10'h200 - att;
                        end else if (loop) begin
                            inv <= inv_n;
                            if (!ssg[0]) begin
                                env <= E_ATTACK;
                                if (!ssg[1]) ph <= 20'd0;
                                if (at_once) att <= 10'd0;
                            end else if (env != E_ATTACK && !(inv_n ^ ssg[2])) att <= 10'h3FF;
                        end
                    end
                    5'd5: begin
                        ph_step <= mul[6] ? base - {12'd0, dtv} : base + {12'd0, dtv};
                        if (env == E_ATTACK && att == 10'd0) env <= E_DECAY;
                        else if (env == E_DECAY && att >= sl_att) env <= E_SUSTAIN;
                        else if (env == E_RELEASE && ssg_on && att[9]) att <= 10'h3FF;
                    end
                    5'd6: begin
                        ph_inc <= (mul[3:0] == 4'd0) ? {4'd0, ph_step[16:1]} : ph_mul[19:0];
                        rate   <= (r_sel == 5'd0) ? 6'd0 : r2[6] ? 6'd63 : r2[5:0];
                    end
                    5'd7: begin
                        pha    <= ph[19:10] + mod;
                        ph     <= ph + ph_inc;
                        eg_at  <= eg_v[2:0];
                        eg_hit <= ((eg_v << eg_shr) == eg_n);
                    end
                    // how far the envelope moves: 1, 2, 4 or 8, or not at all
                    5'd8: begin
                        sgn1 <= pha[9];
                        if (rate[5:2] < 4'd12) begin
                            eg_move <= eg_tick && eg_hit && (rate[5:1] != 5'd0) && (eg_at[0] || (eg_at[1] && rate[1]) || (eg_at == 3'd4 && rate[0]));
                            eg_k    <= 2'd0;
                        end else begin
                            eg_move <= eg_tick;
                            eg_k    <= rate[3:2] + {1'b0, (rate[3:2] != 2'd3) && ((rate[1] && eg_at[0]) || (rate[0] && (&eg_at[1:0])) || ((&rate[1:0]) && eg_at[1]))};
                        end
                    end
                    5'd9: if (eg_move) begin
                        if (env == E_ATTACK) begin if (rate < 6'd62) att <= att + a_dn[9:0]; end
                        else if (!ssg_on || !att[9]) att <= a_sum[10] ? 10'h3FF : a_sum[9:0];
                    end
                    5'd10: level <= (ssg_on && key && flip) ? 10'h200 - att : att;
                    5'd11: level <= l_am[10] ? 10'h3FF : l_am[9:0];
                    5'd12: level <= l_tl[10] ? 10'h3FF : l_tl[9:0];
                    5'd13: tot   <= {1'b0, sin_q} + {1'b0, level, 2'b00};
                    5'd14: begin tot_sh <= tot[12:8]; sgn2 <= sgn1; end
                    5'd15: res   <= sgn2 ? -$signed({1'b0, mant}) : $signed({1'b0, mant});
                    5'd16: sum9  <= {acc[8], acc} + (carrier ? {res[13], res[13:5]} : 10'sd0);
                    5'd17: chan  <= (dac_on && ch == 3'd6) ? {~dac[7], dac[6:0], 1'b0} : clip;
                    default: begin
                        if (grp == 2'd3 && pan[7]) mix_l <= mix_l + {{3{chan[8]}}, chan};
                        if (grp == 2'd3 && pan[6]) mix_r <= mix_r + {{3{chan[8]}}, chan};
                        step <= 5'd0;
                        ch   <= (ch[1:0] == 2'd2) ? {!ch[2], 2'd0} : ch + 3'd1;
                        if (ch == 3'd6) grp <= grp + 2'd1;
                        if (last_op) begin run <= 1'b0; done <= 1'b1; end
                    end
                endcase
            end
            if (done) begin out_l <= {mix_l, 4'd0}; out_r <= {mix_r, 4'd0}; out_valid <= 1'b1; end
        end
    end
endmodule
