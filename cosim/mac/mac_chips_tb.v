// The Mac's VIA with the two chips that hang on its port B, the clock and the desktop bus, connected as in
// rtl/mac/jes68k_mac_core.v. For cosim/mac/test_chips.cpp.
`timescale 1ns/1ps
module mac_chips_tb (
    input  wire        clk, rst_n,
    input  wire        tick_e, tick_60, tick_1,       // one clock each: 783.36 kHz, 60.15 Hz, every second
    input  wire        cs, we,
    input  wire [3:0]  addr,
    input  wire [7:0]  wdata,
    output wire [7:0]  rdata,
    output wire        irq,
    output wire        mem_req, mem_we,               // the settings memory
    output wire [7:0]  mem_addr, mem_wdata,
    input  wire [7:0]  mem_rdata,
    input  wire        mem_ack,
    input  wire        set,
    input  wire [31:0] set_seconds,
    output wire [31:0] seconds,
    input  wire        key_valid,
    input  wire [7:0]  key,
    input  wire        move_valid,
    input  wire [15:0] move_x, move_y,
    input  wire        button_valid, button
);
    wire [7:0] orb, sr, adb_sr;
    wire       orb_written, rtc_data, adb_line, adb_sr_we, adb_done;
    jes68k_mac_via u_via (.clk(clk), .rst_n(rst_n), .tick_e(tick_e), .ca1(tick_60), .ca2(tick_1), .cs(cs), .we(we), .addr(addr), .wdata(wdata), .rdata(rdata), .irq(irq),
        .pa_in(8'h7F), .pb_in({4'hF, adb_line, 2'b11, rtc_data}), .orb(orb), .orb_written(orb_written), .sr(sr), .sr_we(adb_sr_we), .sr_in(adb_sr), .sr_done(adb_done));
    jes68k_mac_rtc u_rtc (.clk(clk), .rst_n(rst_n), .hold(1'b0), .second(tick_1), .set(set), .set_seconds(set_seconds), .seconds(seconds),
        .stb(orb_written), .enable_n(orb[2]), .sclk(orb[1]), .sdata(orb[0]), .sdata_out(rtc_data),
        .mem_req(mem_req), .mem_we(mem_we), .mem_addr(mem_addr), .mem_wdata(mem_wdata), .mem_rdata(mem_rdata), .mem_ack(mem_ack));
    jes68k_mac_adb u_adb (.clk(clk), .rst_n(rst_n), .tick_e(tick_e), .poll(tick_60), .stb(orb_written), .st_in(orb[5:4]), .line(adb_line), .sr(sr), .sr_we(adb_sr_we), .sr_out(adb_sr), .sr_done(adb_done),
        .key_valid(key_valid), .key(key), .move_valid(move_valid), .move_x(move_x), .move_y(move_y), .button_valid(button_valid), .button(button));
endmodule
