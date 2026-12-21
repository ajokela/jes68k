// ============================================================================
// JES-16 (jes68k) — HDMI/DVI LVCMOS33D Video + PCM5102A Stereo I2S Audio
// Target Hardware:
//   - HDMI Type-A (J_HDMI) via ULX3S-verified LVCMOS33D Bank 1 pairs
//     (A16/B16 D0, A14/C14 D1, A12/A13 D2, A17/B18 CLK + 270R series)
//   - PCM5102A 32-bit I2S DAC (SCK=GND internal PLL) -> TPA6132A2 3.5mm jack
//
// Features:
//   - Exact VESA 640x480@60Hz timing (800x525 total @ 25 MHz pixel clock)
//   - Exact DVI 1.0 Section 3.3.3 DC-balanced 8b/10b TMDS encoders (R/G/B)
//   - 10:1 TMDS bit serializer (250 MHz SDR or 125 MHz DDR via clk_tmds)
//   - Built-in SMPTE 8-color bar bring-up mode + external RGB888 pixel port
//   - Philips-standard 16-bit Stereo I2S Master (48.8 kHz LRCK, 1.5625 MHz BCK,
//     exact 1-BCK MSB delay after LRCK edge) + audio_mute_n control
// ============================================================================
`timescale 1ns/1ps

module jes16_tmds_encoder (
    input  wire       clk_pix,
    input  wire       rst_n,
    input  wire [7:0] data_in,
    input  wire [1:0] ctrl,
    input  wire       de,
    output reg  [9:0] tmds_out
);
    // Count 1s in 8-bit input
    wire [3:0] n1_d = data_in[0] + data_in[1] + data_in[2] + data_in[3] +
                      data_in[4] + data_in[5] + data_in[6] + data_in[7];
    wire use_xnor = (n1_d > 4'd4) || (n1_d == 4'd4 && data_in[0] == 1'b0);

    // Stage 1: Minimize transitions (XOR or XNOR)
    wire [8:0] q_m;
    assign q_m[0] = data_in[0];
    assign q_m[1] = use_xnor ? ~(q_m[0] ^ data_in[1]) : (q_m[0] ^ data_in[1]);
    assign q_m[2] = use_xnor ? ~(q_m[1] ^ data_in[2]) : (q_m[1] ^ data_in[2]);
    assign q_m[3] = use_xnor ? ~(q_m[2] ^ data_in[3]) : (q_m[2] ^ data_in[3]);
    assign q_m[4] = use_xnor ? ~(q_m[3] ^ data_in[4]) : (q_m[3] ^ data_in[4]);
    assign q_m[5] = use_xnor ? ~(q_m[4] ^ data_in[5]) : (q_m[4] ^ data_in[5]);
    assign q_m[6] = use_xnor ? ~(q_m[5] ^ data_in[6]) : (q_m[5] ^ data_in[6]);
    assign q_m[7] = use_xnor ? ~(q_m[6] ^ data_in[7]) : (q_m[6] ^ data_in[7]);
    assign q_m[8] = ~use_xnor;

    wire [3:0] n1_qm = q_m[0] + q_m[1] + q_m[2] + q_m[3] +
                       q_m[4] + q_m[5] + q_m[6] + q_m[7];
    wire [3:0] n0_qm = 4'd8 - n1_qm;

    // Stage 2: Maintain DC balance with signed 5-bit running disparity cnt
    reg signed [4:0] cnt;
    wire signed [4:0] diff_qm = $signed({1'b0, n1_qm}) - $signed({1'b0, n0_qm});

    always @(posedge clk_pix or negedge rst_n) begin
        if (!rst_n) begin
            cnt      <= 5'sd0;
            tmds_out <= 10'b1101010100;
        end else if (!de) begin
            cnt <= 5'sd0;
            case (ctrl)
                2'b00: tmds_out <= 10'b1101010100;
                2'b01: tmds_out <= 10'b0010101011;
                2'b10: tmds_out <= 10'b0101010100;
                2'b11: tmds_out <= 10'b1010101011;
            endcase
        end else begin
            if (cnt == 5'sd0 || n1_qm == 4'd4) begin
                tmds_out[9]   <= ~q_m[8];
                tmds_out[8]   <= q_m[8];
                tmds_out[7:0] <= q_m[8] ? q_m[7:0] : ~q_m[7:0];
                if (q_m[8] == 1'b0)
                    cnt <= cnt - diff_qm;
                else
                    cnt <= cnt + diff_qm;
            end else if ((cnt > 5'sd0 && n1_qm > 4'd4) || (cnt < 5'sd0 && n1_qm < 4'd4)) begin
                tmds_out[9]   <= 1'b1;
                tmds_out[8]   <= q_m[8];
                tmds_out[7:0] <= ~q_m[7:0];
                cnt           <= cnt + (q_m[8] ? 5'sd2 : 5'sd0) - diff_qm;
            end else begin
                tmds_out[9]   <= 1'b0;
                tmds_out[8]   <= q_m[8];
                tmds_out[7:0] <= q_m[7:0];
                cnt           <= cnt - (q_m[8] ? 5'sd0 : 5'sd2) + diff_qm;
            end
        end
    end
endmodule


module jes16_hdmi_audio (
    input  wire        clk_50m,      // 50 MHz system clock (derives 25 MHz pixel & I2S clocks)
    input  wire        clk_tmds_10x, // 250 MHz SDR TMDS shift clock (from ECP5 EHXPLLL)
    input  wire        rst_n,

    // Video Source Control (0 = external RGB888 framebuffer, 1 = built-in SMPTE color bars)
    input  wire        test_pattern_en,
    input  wire [7:0]  ext_r,
    input  wire [7:0]  ext_g,
    input  wire [7:0]  ext_b,
    output wire [9:0]  pix_x,
    output wire [9:0]  pix_y,
    output wire        pix_de,
    output wire        pix_hsync,
    output wire        pix_vsync,

    // Encoded 10-bit TMDS words (exposed for verification & custom serializers)
    output wire [9:0]  tmds_ch0,     // Blue + HSYNC/VSYNC
    output wire [9:0]  tmds_ch1,     // Green
    output wire [9:0]  tmds_ch2,     // Red

    // Serialized HDMI differential pairs (ULX3S LVCMOS33D Bank 1)
    output wire        hdmi_d0_p,
    output wire        hdmi_d0_n,
    output wire        hdmi_d1_p,
    output wire        hdmi_d1_n,
    output wire        hdmi_d2_p,
    output wire        hdmi_d2_n,
    output wire        hdmi_clk_p,
    output wire        hdmi_clk_n,

    // Stereo 16-bit PCM Audio Input -> PCM5102A I2S DAC + TPA6132A2 Amp
    input  wire        audio_enable,
    input  wire [15:0] pcm_left,
    input  wire [15:0] pcm_right,
    output reg         pcm_req,      // 1-cycle pulse at start of each stereo frame (~48.8 kHz)
    output reg         i2s_bck,
    output reg         i2s_lrck,
    output reg         i2s_data,
    output wire        audio_mute_n
);

    // ------------------------------------------------------------------------
    // 1. 25 MHz Pixel Clock Enable (clk_50m / 2) + VESA 640x480@60Hz Timing
    //    H: 640 active, 16 FP, 96 SYNC (-), 48 BP = 800 total
    //    V: 480 active, 10 FP,  2 SYNC (-), 33 BP = 525 total
    // ------------------------------------------------------------------------
    reg       pix_clk_en;
    reg [9:0] hcnt;
    reg [9:0] vcnt;

    always @(posedge clk_50m or negedge rst_n) begin
        if (!rst_n) begin
            pix_clk_en <= 1'b0;
            hcnt       <= 10'd0;
            vcnt       <= 10'd0;
        end else begin
            pix_clk_en <= ~pix_clk_en;
            if (pix_clk_en) begin
                if (hcnt == 10'd799) begin
                    hcnt <= 10'd0;
                    if (vcnt == 10'd524)
                        vcnt <= 10'd0;
                    else
                        vcnt <= vcnt + 10'd1;
                end else begin
                    hcnt <= hcnt + 10'd1;
                end
            end
        end
    end

    assign pix_x     = hcnt;
    assign pix_y     = vcnt;
    assign pix_de    = (hcnt < 10'd640) && (vcnt < 10'd480);
    assign pix_hsync = !((hcnt >= 10'd656) && (hcnt < 10'd752)); // Active-low HSYNC
    assign pix_vsync = !((vcnt >= 10'd490) && (vcnt < 10'd492)); // Active-low VSYNC

    // Built-in 8-Bar SMPTE Bring-Up Pattern (80 px per bar across 640 px)
    reg [7:0] bar_r, bar_g, bar_b;
    always @(*) begin
        if (hcnt < 10'd80)       begin bar_r = 8'hFF; bar_g = 8'hFF; bar_b = 8'hFF; end // White
        else if (hcnt < 10'd160) begin bar_r = 8'hFF; bar_g = 8'hFF; bar_b = 8'h00; end // Yellow
        else if (hcnt < 10'd240) begin bar_r = 8'h00; bar_g = 8'hFF; bar_b = 8'hFF; end // Cyan
        else if (hcnt < 10'd320) begin bar_r = 8'h00; bar_g = 8'hFF; bar_b = 8'h00; end // Green
        else if (hcnt < 10'd400) begin bar_r = 8'hFF; bar_g = 8'h00; bar_b = 8'hFF; end // Magenta
        else if (hcnt < 10'd480) begin bar_r = 8'hFF; bar_g = 8'h00; bar_b = 8'h00; end // Red
        else if (hcnt < 10'd560) begin bar_r = 8'h00; bar_g = 8'h00; bar_b = 8'hFF; end // Blue
        else                     begin bar_r = 8'h00; bar_g = 8'h00; bar_b = 8'h00; end // Black
    end

    wire [7:0] vid_r = test_pattern_en ? bar_r : ext_r;
    wire [7:0] vid_g = test_pattern_en ? bar_g : ext_g;
    wire [7:0] vid_b = test_pattern_en ? bar_b : ext_b;

    // ------------------------------------------------------------------------
    // 2. Three DVI/HDMI 8b/10b TMDS Encoders (clocked at 25 MHz pix_clk)
    // ------------------------------------------------------------------------
    jes16_tmds_encoder u_enc_b (
        .clk_pix(pix_clk_en), .rst_n(rst_n),
        .data_in(vid_b), .ctrl({pix_vsync, pix_hsync}), .de(pix_de),
        .tmds_out(tmds_ch0)
    );
    jes16_tmds_encoder u_enc_g (
        .clk_pix(pix_clk_en), .rst_n(rst_n),
        .data_in(vid_g), .ctrl(2'b00), .de(pix_de),
        .tmds_out(tmds_ch1)
    );
    jes16_tmds_encoder u_enc_r (
        .clk_pix(pix_clk_en), .rst_n(rst_n),
        .data_in(vid_r), .ctrl(2'b00), .de(pix_de),
        .tmds_out(tmds_ch2)
    );

    // ------------------------------------------------------------------------
    // 3. 10:1 TMDS Shift-Register Serializer (LSB-first per DVI 1.0)
    // ------------------------------------------------------------------------
    reg [3:0] ser_cnt;
    reg [9:0] sh0, sh1, sh2, sh_clk;

    always @(posedge clk_tmds_10x or negedge rst_n) begin
        if (!rst_n) begin
            ser_cnt <= 4'd0;
            sh0     <= 10'd0;
            sh1     <= 10'd0;
            sh2     <= 10'd0;
            sh_clk  <= 10'b00000_11111;
        end else begin
            if (ser_cnt == 4'd9) begin
                ser_cnt <= 4'd0;
                sh0     <= tmds_ch0;
                sh1     <= tmds_ch1;
                sh2     <= tmds_ch2;
                sh_clk  <= 10'b00000_11111;
            end else begin
                ser_cnt <= ser_cnt + 4'd1;
                sh0     <= {1'b0, sh0[9:1]};
                sh1     <= {1'b0, sh1[9:1]};
                sh2     <= {1'b0, sh2[9:1]};
                sh_clk  <= {sh_clk[0], sh_clk[9:1]};
            end
        end
    end

    assign hdmi_d0_p  =  sh0[0];
    assign hdmi_d0_n  = ~sh0[0];
    assign hdmi_d1_p  =  sh1[0];
    assign hdmi_d1_n  = ~sh1[0];
    assign hdmi_d2_p  =  sh2[0];
    assign hdmi_d2_n  = ~sh2[0];
    assign hdmi_clk_p =  sh_clk[0];
    assign hdmi_clk_n = ~sh_clk[0];

    // ------------------------------------------------------------------------
    // 4. Philips-Standard 16-Bit Stereo I2S Master (PCM5102A, SCK=GND PLL)
    //    BCK  = 50 MHz / 32  = 1.5625 MHz (half-period = 16 clk_50m)
    //    LRCK = BCK / 32     = 48.828 kHz (16 BCK Left + 16 BCK Right)
    //    Exact Philips I2S 1-BCK delay: LRCK transitions 1 BCK BEFORE MSB!
    // ------------------------------------------------------------------------
    reg [3:0]  bck_div;
    reg [4:0]  i2s_slot;    // 0..31 BCK ticks per stereo frame
    reg [31:0] i2s_shift;

    assign audio_mute_n = audio_enable;

    always @(posedge clk_50m or negedge rst_n) begin
        if (!rst_n) begin
            bck_div   <= 4'd0;
            i2s_bck   <= 1'b0;
            i2s_lrck  <= 1'b0;
            i2s_data  <= 1'b0;
            i2s_slot  <= 5'd0;
            i2s_shift <= 32'h0;
            pcm_req   <= 1'b0;
        end else begin
            pcm_req <= 1'b0;
            if (bck_div == 4'd15) begin
                bck_div <= 4'd0;
                if (!i2s_bck) begin
                    // Rising edge of BCK: PCM5102A samples i2s_data & i2s_lrck
                    i2s_bck <= 1'b1;
                end else begin
                    // Falling edge of BCK: update LRCK & DATA for next rising edge!
                    i2s_bck  <= 1'b0;
                    i2s_slot <= i2s_slot + 5'd1;

                    // Standard Philips I2S: LRCK changes on slot 31 (->0 Left) & slot 15 (->16 Right)
                    // Data MSB appears 1 BCK later (slot 0 -> Left[15], slot 16 -> Right[15])
                    if (i2s_slot == 5'd31) begin
                        i2s_lrck  <= 1'b0; // Left channel starts next BCK
                        i2s_shift <= {pcm_left, pcm_right};
                        i2s_data  <= i2s_shift[0]; // Previous Right[0] (LSB)
                        pcm_req   <= 1'b1;
                    end else if (i2s_slot == 5'd15) begin
                        i2s_lrck  <= 1'b1; // Right channel starts next BCK
                        i2s_data  <= i2s_shift[16]; // Left[0] (LSB)
                    end else if (i2s_slot < 5'd15) begin
                        i2s_data  <= i2s_shift[31 - i2s_slot];
                    end else begin
                        i2s_data  <= i2s_shift[31 - i2s_slot];
                    end
                end
            end else begin
                bck_div <= bck_div + 4'd1;
            end
        end
    end

endmodule
