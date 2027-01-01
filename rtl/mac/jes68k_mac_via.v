// ============================================================================
// JES-68K: the Macintosh IIci's VIA (a 6522)
//
// Two timers, the shift register of the desktop bus, the 60 Hz and the one-second
// interrupt, and the ports with the clock chip and the desktop bus on port B.
// The timers run on the Mac's own 783.36 kHz (tick_e). Loading takes one tick, then
// N .. 0, and the next one sets the flag: N + 2 in all.
//
// The reference is emulator/src/jes68k_mac.c (via1_read, via1_write, via1_count).
// One access is one clock with cs; the answer is there in the same clock.
// ============================================================================
`timescale 1ns/1ps

module jes68k_mac_via (
    input  wire        clk,
    input  wire        rst_n,
    input  wire        tick_e,           // each of these for one clock
    input  wire        ca1,              // 60.15 Hz
    input  wire        ca2,              // every second

    input  wire        cs,
    input  wire        we,
    input  wire [3:0]  addr,
    input  wire [7:0]  wdata,
    output reg  [7:0]  rdata,
    output wire        irq,

    input  wire [7:0]  pa_in,
    input  wire [7:0]  pb_in,
    output reg  [7:0]  orb,
    output reg         orb_written,      // the clock after a write to port B
    output reg  [7:0]  sr,
    input  wire        sr_we,            // the desktop bus puts a byte here ...
    input  wire [7:0]  sr_in,
    input  wire        sr_done           // ... and says when it is through
);
    reg  [7:0]  ora, ddrb, ddra, acr, pcr;
    reg  [6:0]  ifr, ier;                // 6 timer 1, 5 timer 2, 2 shift register, 1 60 Hz, 0 one second
    reg  [15:0] t1c, t1l, t2c;
    reg         t1_on, t1_load, t2_on, t2_load;

    assign irq = |(ifr & ier);
    wire   wr  = cs && we, rd = cs && !we;
    wire   t1_end = tick_e && !t1_load && t1c == 16'd0;
    wire   t2_end = tick_e && !t2_load && t2c == 16'd0;

    always @(*)
        case (addr)
            4'h0:       rdata = (orb & ddrb) | (pb_in & ~ddrb);
            4'h1, 4'hF: rdata = (ora & ddra) | (pa_in & ~ddra);
            4'h2:       rdata = ddrb;
            4'h3:       rdata = ddra;
            4'h4:       rdata = t1c[7:0];
            4'h5:       rdata = t1c[15:8];
            4'h6:       rdata = t1l[7:0];
            4'h7:       rdata = t1l[15:8];
            4'h8:       rdata = t2c[7:0];
            4'h9:       rdata = t2c[15:8];
            4'hA:       rdata = sr;
            4'hB:       rdata = acr;
            4'hC:       rdata = pcr;
            4'hD:       rdata = {irq, ifr};
            default:    rdata = {1'b1, ier};
        endcase

    // What clears a flag in the same clock as it is set again loses: no interrupt may get lost. Only starting a timer
    // takes its old flag away for good.
    wire [6:0] set_flags = {t1_end && (t1_on || acr[6]), t2_end && t2_on, 2'b00, sr_done, ca1, ca2};
    wire [6:0] clr_flags = (wr && addr == 4'hD ? wdata[6:0] : 7'd0) | {rd && addr == 4'h4, rd && addr == 4'h8, 2'b00, cs && addr == 4'hA, 2'b00};
    wire       start1 = wr && addr == 4'h5, start2 = wr && addr == 4'h9;
    reg  [7:0] t2l;

    always @(posedge clk or negedge rst_n)
        if (!rst_n) begin
            orb <= 8'd0; ora <= 8'd0; ddrb <= 8'h37; ddra <= 8'd0; acr <= 8'd0; pcr <= 8'd0; sr <= 8'd0; ifr <= 7'd0; ier <= 7'd0; orb_written <= 1'b0;
            t1c <= 16'd0; t1l <= 16'd0; t2c <= 16'd0; t2l <= 8'd0; t1_on <= 1'b0; t1_load <= 1'b0; t2_on <= 1'b0; t2_load <= 1'b0;
        end else begin
            orb_written <= wr && addr == 4'h0;
            ifr <= ((ifr & ~clr_flags) | set_flags) & ~{start1, start2, 5'd0};

            if (tick_e) begin
                if (t1_load) begin t1_load <= 1'b0; t1c <= t1l; end
                else begin
                    t1c <= t1c - 16'd1;
                    if (t1_end) begin if (acr[6]) t1_load <= 1'b1; else t1_on <= 1'b0; end
                end
                if (t2_load) t2_load <= 1'b0;
                else begin t2c <= t2c - 16'd1; if (t2_end) t2_on <= 1'b0; end
            end

            if (wr)
                case (addr)
                    4'h0:       orb  <= wdata;
                    4'h1, 4'hF: ora  <= wdata;
                    4'h2:       ddrb <= wdata;
                    4'h3:       ddra <= wdata;
                    4'h4, 4'h6: t1l[7:0] <= wdata;
                    4'h5:       begin t1l[15:8] <= wdata; t1c <= {wdata, t1l[7:0]}; t1_load <= 1'b1; t1_on <= 1'b1; end
                    4'h7:       t1l[15:8] <= wdata;
                    4'h8:       t2l <= wdata;
                    4'h9:       begin t2c <= {wdata, t2l}; t2_load <= 1'b1; t2_on <= 1'b1; end
                    4'hA:       sr   <= wdata;
                    4'hB:       acr  <= wdata;
                    4'hC:       pcr  <= wdata;
                    4'hE:       ier  <= wdata[7] ? ier | wdata[6:0] : ier & ~wdata[6:0];
                    default:    ;
                endcase
            if (sr_we) sr <= sr_in;
        end
endmodule
