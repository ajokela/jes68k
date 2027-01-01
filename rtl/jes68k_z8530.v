// ============================================================================
// JES-68K: Zilog Z8530, the serial chip of the MVME147 (later also of the Sun and the Mac)
//
// Two channels with the registers that system software uses. Channel A has a line to
// the outside: one byte at a time, at whatever speed the other side takes it. Channel B
// takes everything and never receives. "Empty again" is reported when the line has taken the
// byte, not when it was written: a driver that finds no room leaves and relies on the next
// interrupt. Modem lines are always up; there is no
// external/status interrupt, no SDLC and no baud rate: those registers only store.
//
// addr[1] = 1: channel A. addr[0] = 1: data, 0: control. One access per clock with cs;
// rdata belongs to the address in the same clock, and reading has its effect at its end.
// ============================================================================
`timescale 1ns/1ps

module jes68k_z8530 (
    input  wire        clk,
    input  wire        rst_n,

    input  wire        cs,
    input  wire        we,
    input  wire [1:0]  addr,
    input  wire [7:0]  wdata,
    output reg  [7:0]  rdata,
    output wire        irq,

    input  wire        a_rx_valid,           // a byte has arrived
    input  wire [7:0]  a_rx_data,
    output wire        a_rx_room,            // the chip can take another one
    output reg         a_tx_valid,           // one clock: a byte leaves
    output reg  [7:0]  a_tx_data,
    input  wire        a_tx_ready
);
    reg [3:0] ptr_a, ptr_b;                  // which register the next control access is for
    reg [7:0] wr1_a, wr1_b, wr2_a, wr12_a, wr12_b, wr13_a, wr13_b, wr15_a, wr15_b;
    reg       mie, tx_ip_a, tx_ip_b;
    reg       tx_out;                        // channel A's byte is still on its way out

    // What has been received; the chip itself holds three bytes, here there is more room
    reg [7:0] fifo [0:15];
    reg [3:0] head, tail;
    wire      rx_any  = head != tail;
    wire      rx_full = (tail + 4'd1) == head;
    assign    a_rx_room = !rx_full;

    wire       is_a = addr[1];
    wire [3:0] ptr  = is_a ? ptr_a : ptr_b;
    wire       ctl  = cs && !addr[0], data = cs && addr[0];
    wire       wr_data  = we && (data || (ctl && ptr == 4'd8));
    wire       rd_data  = !we && (data || (ctl && ptr == 4'd8));
    wire       wr_reg   = we && ctl && ptr != 4'd0;

    wire rx_on_a = |wr1_a[4:3];
    assign irq = mie && ((rx_any && rx_on_a) || (tx_ip_a && wr1_a[1]) || (tx_ip_b && wr1_b[1]));

    always @(*) begin
        rdata = 8'h00;
        if (addr[0] || ptr == 4'd8) rdata = (is_a && rx_any) ? fifo[head] : 8'h00;
        else case (ptr)
            4'd0:  rdata = {5'b00101, !is_a || (a_tx_ready && !tx_out), 1'b0, is_a && rx_any};    // CTS, DCD, room to send, received
            4'd1:  rdata = 8'h01;                                                    // all sent
            4'd2:  rdata = wr2_a;
            4'd3:  rdata = is_a ? {2'b00, rx_any && rx_on_a, tx_ip_a && wr1_a[1], 2'b00, tx_ip_b && wr1_b[1], 1'b0} : 8'h00;
            4'd12: rdata = is_a ? wr12_a : wr12_b;
            4'd13: rdata = is_a ? wr13_a : wr13_b;
            4'd15: rdata = is_a ? wr15_a : wr15_b;
            default: rdata = 8'h00;
        endcase
    end

    always @(posedge clk or negedge rst_n)
        if (!rst_n) begin
            ptr_a <= 4'd0; ptr_b <= 4'd0; mie <= 1'b0; tx_ip_a <= 1'b0; tx_ip_b <= 1'b0; tx_out <= 1'b0;
            wr1_a <= 8'd0; wr1_b <= 8'd0; wr2_a <= 8'd0; wr15_a <= 8'd0; wr15_b <= 8'd0;
            wr12_a <= 8'd14; wr12_b <= 8'd14; wr13_a <= 8'd0; wr13_b <= 8'd0;
            head <= 4'd0; tail <= 4'd0; a_tx_valid <= 1'b0; a_tx_data <= 8'd0;
        end else begin
            a_tx_valid <= 1'b0;
            if (a_rx_valid && !rx_full) begin fifo[tail] <= a_rx_data; tail <= tail + 4'd1; end
            if (rd_data && is_a && rx_any) head <= head + 4'd1;

            if (tx_out && !a_tx_valid && a_tx_ready) begin         // it has left
                tx_out <= 1'b0;
                if (wr1_a[1]) tx_ip_a <= 1'b1;
            end

            if (ctl) begin                                         // every access to a register brings back register 0
                if (is_a) ptr_a <= 4'd0; else ptr_b <= 4'd0;
            end
            if (ctl && we && ptr == 4'd0) case (wdata[5:3])
                3'd0: if (is_a) ptr_a <= {1'b0, wdata[2:0]}; else ptr_b <= {1'b0, wdata[2:0]};
                3'd1: if (is_a) ptr_a <= {1'b1, wdata[2:0]}; else ptr_b <= {1'b1, wdata[2:0]};
                3'd5: if (is_a) tx_ip_a <= 1'b0; else tx_ip_b <= 1'b0;
                default: ;
            endcase
            if (wr_data) begin
                if (is_a) begin
                    a_tx_valid <= 1'b1; a_tx_data <= wdata; tx_out <= 1'b1; tx_ip_a <= 1'b0;
                end else tx_ip_b <= wr1_b[1];
            end
            if (wr_reg) case (ptr)
                4'd1:  if (is_a) wr1_a <= wdata; else wr1_b <= wdata;
                4'd2:  if (is_a) wr2_a <= wdata;
                4'd9:  begin
                    mie <= wdata[3];
                    if (wdata[7]) begin wr1_a <= 8'd0; tx_ip_a <= 1'b0; head <= tail; end      // what has been received is gone
                    if (wdata[6]) begin wr1_b <= 8'd0; tx_ip_b <= 1'b0; end
                    if (wdata[7:6] == 2'b11) begin                 // the whole chip
                        mie <= 1'b0; wr2_a <= 8'd0; wr15_a <= 8'd0; wr15_b <= 8'd0;
                        wr12_a <= 8'd14; wr12_b <= 8'd14; wr13_a <= 8'd0; wr13_b <= 8'd0;
                        ptr_a <= 4'd0; ptr_b <= 4'd0;
                    end
                end
                4'd12: if (is_a) wr12_a <= wdata; else wr12_b <= wdata;
                4'd13: if (is_a) wr13_a <= wdata; else wr13_b <= wdata;
                4'd15: if (is_a) wr15_a <= wdata & 8'hFA; else wr15_b <= wdata & 8'hFA;
                default: ;
            endcase
        end
endmodule
