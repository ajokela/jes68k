// ============================================================================
// JES-68K: the Macintosh's clock chip with 256 bytes of settings memory
//
// Three lines on the VIA's port B: enable (low), clock, data. A command of 8 bits, or of
// 16 for the long addresses, then a byte to or from the chip, always the highest bit first.
//
//   z00x0001 .. z00x1101   seconds since 1904, lowest byte first. The chip ignores x, and the ROM
//                          believes the time only if both ways give the same.
//   z010xx01, z1xxxx01     settings 10h..17h and 00h..0Fh
//   z0111aaa 0aaaaa00      settings 00h..FFh
//   00110101               bit 7 of the byte protects everything else against writing
//
// The settings lie in the SDRAM: the boot menu loads and saves them there. The CPU waits in its
// access to the VIA until the chip has its byte (mem_req). The seconds go on while the menu is on
// the screen; the controller sets them from the board's battery-backed clock.
// The reference is emulator/src/jes68k_mac.c (mac_rtc_clock_via_portb).
// ============================================================================
`timescale 1ns/1ps

module jes68k_mac_rtc (
    input  wire        clk,
    input  wire        rst_n,
    input  wire        hold,             // the Mac is reset, the time is not
    input  wire        second,           // one clock every second
    input  wire        set,
    input  wire [31:0] set_seconds,
    output reg  [31:0] seconds,

    input  wire        stb,              // port B has just been written
    input  wire        enable_n,
    input  wire        sclk,
    input  wire        sdata,
    output reg         sdata_out,

    output reg         mem_req,
    output reg         mem_we,
    output reg  [7:0]  mem_addr,
    output reg  [7:0]  mem_wdata,
    input  wire [7:0]  mem_rdata,
    input  wire        mem_ack
);
    localparam [1:0] CMD = 2'd0, ADDR = 2'd1, TAKE = 2'd2, GIVE = 2'd3;
    reg  [1:0] st;
    reg  [2:0] bits;
    reg  [7:0] cmd, out;
    reg  [6:0] in;
    reg        was_high, protect;
    wire [7:0] got     = {in, sdata};
    wire       rises   = stb && !enable_n && sclk && !was_high;

    // Where a command of 8 bits goes. cmd - 1 is in 20h..3Ch: 10h..17h, in 40h..7Ch: 00h..0Fh
    wire [7:0] c       = st == CMD ? got : cmd;
    wire [6:0] below   = c[6:0] - 7'd1;
    wire       is_time = {c[6:5], c[3:0]} == {2'b00, c[3:2], 2'b01};
    wire       is_mid  = c[6:0] != 7'd0 && below[6:5] == 2'b01 && below <= 7'h3C;
    wire       is_low  = c[6:0] != 7'd0 && below[6] && below <= 7'h7C;
    wire [7:0] short_a = is_low ? {4'h0, below[5:2]} : {5'b00010, below[4:2]};
    wire       is_long = c[6:3] == 4'b0111;

    always @(posedge clk or negedge rst_n)
        if (!rst_n) seconds <= 32'd0;
        else if (set) seconds <= set_seconds;
        else if (rises && bits == 3'd7 && st == TAKE && !is_long && cmd != 8'h35 && !protect && is_time)
            case (cmd[3:2])
                2'd0: seconds[7:0]   <= got;
                2'd1: seconds[15:8]  <= got;
                2'd2: seconds[23:16] <= got;
                2'd3: seconds[31:24] <= got;
            endcase
        else if (second) seconds <= seconds + 32'd1;

    always @(posedge clk or negedge rst_n)
        if (!rst_n) begin
            st <= CMD; bits <= 3'd0; cmd <= 8'd0; out <= 8'd0; in <= 7'd0; was_high <= 1'b0; protect <= 1'b0; sdata_out <= 1'b1;
            mem_req <= 1'b0; mem_we <= 1'b0; mem_addr <= 8'd0; mem_wdata <= 8'd0;
        end else if (hold) begin
            st <= CMD; bits <= 3'd0; was_high <= 1'b0; protect <= 1'b0; sdata_out <= 1'b1; mem_req <= 1'b0;
        end else begin
            if (mem_req && mem_ack) begin mem_req <= 1'b0; if (!mem_we) out <= mem_rdata; end
            if (stb) was_high <= sclk;
            if (stb && enable_n) begin st <= CMD; bits <= 3'd0; end
            if (rises) begin
                bits <= bits + 3'd1;
                if (st == GIVE) begin
                    sdata_out <= out[7]; out <= {out[6:0], 1'b0};
                    if (bits == 3'd7) st <= CMD;
                end else begin
                    in <= got[6:0];
                    if (bits == 3'd7)
                        case (st)
                            CMD: begin
                                cmd <= got; st <= is_long ? ADDR : got[7] ? GIVE : TAKE;
                                out <= !is_time ? 8'd0 : got[3:2] == 2'd0 ? seconds[7:0] : got[3:2] == 2'd1 ? seconds[15:8] : got[3:2] == 2'd2 ? seconds[23:16] : seconds[31:24];
                                mem_addr <= short_a; mem_we <= 1'b0; mem_req <= !is_long && got[7] && !is_time && (is_mid || is_low);
                            end
                            ADDR: begin mem_addr <= {cmd[2:0], got[6:2]}; mem_we <= 1'b0; mem_req <= cmd[7]; st <= cmd[7] ? GIVE : TAKE; end
                            default: begin
                                st <= CMD; mem_wdata <= got; mem_we <= 1'b1;
                                if (is_long) mem_req <= !protect;
                                else if (cmd == 8'h35) protect <= got[7];
                                else mem_req <= !protect && !is_time && (is_mid || is_low);
                            end
                        endcase
                end
            end
        end
endmodule
