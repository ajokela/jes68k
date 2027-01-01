// ============================================================================
// JES-68K: the Macintosh's desktop bus with a keyboard (address 2) and a mouse (address 3)
//
// The ROM drives the bus through the VIA: two lines of port B give the state (0 command, 1 and 2 the
// bytes in turn, 3 idle), the bytes go through the shift register. `line` is the bus's interrupt
// line on port B: low says "no more bytes", and while the bus is idle "somebody wants to talk".
//
// While the bus is idle, the device that was asked last is asked again sixty times a second. Only that
// one may answer: Mac OS takes the packet for its packet. If another one has something to say, an empty
// packet with the line low makes Mac OS ask around.
//
// Keys are Apple's key numbers, bit 7 set when released. The reference is emulator/src/jes68k_mac.c
// (adb_exec_command, adb_update_state, jes68k_mac_vbl_tick).
// ============================================================================
`timescale 1ns/1ps

module jes68k_mac_adb (
    input  wire        clk,
    input  wire        rst_n,
    input  wire        tick_e,           // 783.36 kHz
    input  wire        poll,             // 60 times a second

    input  wire        stb,              // port B has just been written
    input  wire [1:0]  st_in,
    output wire        line,
    input  wire [7:0]  sr,
    output reg         sr_we,
    output reg  [7:0]  sr_out,
    output reg         sr_done,

    input  wire        key_valid,
    input  wire [7:0]  key,
    input  wire        move_valid,
    input  wire [15:0] move_x,           // to the right
    input  wire [15:0] move_y,           // down
    input  wire        button_valid,
    input  wire        button
);
    localparam [5:0] BYTE_TIME = 6'd63;                  // 80 us for a byte on the bus

    reg  [7:0]  keys [0:63];
    reg  [5:0]  key_in, key_out;
    reg  [6:0]  key_cnt;
    reg  [15:0] dx, dy;
    reg         pressed, dirty;
    reg  [3:0]  kbd_addr, mouse_addr, polled;

    reg  [1:0]  st;
    reg  [7:0]  cmd, b0, b1;
    reg  [3:0]  len, pos;
    reg         listening, quiet;
    reg  [5:0]  left;

    wire mouse_has = dirty || dx != 16'd0 || dy != 16'd0;
    wire kbd_has   = key_cnt != 7'd0;
    assign line    = quiet && !(st == 2'd3 && (mouse_has || kbd_has));

    // At most 63 to one side and 64 to the other fit into a packet; the rest comes with the next one
    wire [6:0]  sx = !dx[15] && dx > 16'd63 ? 7'd63 : dx[15] && dx < 16'hFFC0 ? 7'h40 : dx[6:0];
    wire [6:0]  sy = !dy[15] && dy > 16'd63 ? 7'd63 : dy[15] && dy < 16'hFFC0 ? 7'h40 : dy[6:0];
    wire [15:0] rx = dx - {{9{sx[6]}}, sx}, ry = dy - {{9{sy[6]}}, sy};
    wire [5:0]  key_next = key_out + 6'd1;
    wire [7:0]  k0 = keys[key_out], k1 = keys[key_next];

    wire        changed = stb && st_in != st;
    wire        ask     = changed && st_in == 2'd0;                          // the command is in the shift register
    wire        again   = poll && !changed && st == 2'd3 && left == 6'd0 && ((polled == mouse_addr && mouse_has) || (polled == kbd_addr && kbd_has));
    wire [7:0]  c       = ask ? sr : {polled, 4'hC};
    wire        run     = ask || again;
    wire        talk    = run && c[3:2] == 2'd3, to_kbd = c[7:4] == kbd_addr, to_mouse = !to_kbd && c[7:4] == mouse_addr;
    wire        flush   = run && c[3:0] == 4'h1, reset = run && c[3:0] == 4'h0;
    wire        give_keys = talk && to_kbd && c[1:0] == 2'd0 && kbd_has, give_move = talk && to_mouse && c[1:0] == 2'd0 && mouse_has;
    wire        put     = key_valid && key_cnt != 7'd64;
    wire [1:0]  taken   = !give_keys ? 2'd0 : key_cnt == 7'd1 ? 2'd1 : 2'd2;
    wire [3:0]  next_len = len == 4'd8 ? 4'd8 : len + 4'd1;
    wire [7:0]  new_b1  = len == 4'd1 ? sr : b1;

    always @(posedge clk) if (put) keys[key_in] <= key;

    always @(posedge clk or negedge rst_n)
        if (!rst_n) begin
            key_in <= 6'd0; key_out <= 6'd0; key_cnt <= 7'd0; dx <= 16'd0; dy <= 16'd0; pressed <= 1'b0; dirty <= 1'b0;
            kbd_addr <= 4'd2; mouse_addr <= 4'd3; polled <= 4'd3; st <= 2'd3; cmd <= 8'd0; b0 <= 8'd0; b1 <= 8'd0; len <= 4'd0; pos <= 4'd0;
            listening <= 1'b0; quiet <= 1'b1; left <= 6'd0; sr_we <= 1'b0; sr_out <= 8'd0; sr_done <= 1'b0;
        end else begin
            sr_we <= 1'b0; sr_done <= 1'b0;

            // What comes in, and what a packet takes away
            if (reset || (flush && to_kbd)) begin key_out <= key_in; key_cnt <= 7'd0; if (put) begin key_in <= key_in + 6'd1; key_cnt <= 7'd1; end end
            else begin key_in <= key_in + {5'd0, put}; key_out <= key_out + {4'd0, taken}; key_cnt <= key_cnt + {6'd0, put} - {5'd0, taken}; end
            dx <= (flush && c[7:4] == mouse_addr ? 16'd0 : give_move ? rx : dx) + (move_valid ? move_x : 16'd0);
            dy <= (flush && c[7:4] == mouse_addr ? 16'd0 : give_move ? ry : dy) + (move_valid ? move_y : 16'd0);
            if (flush && c[7:4] == mouse_addr) dirty <= 1'b0; else if (give_move) dirty <= 1'b0;
            if (move_valid && (move_x != 16'd0 || move_y != 16'd0)) dirty <= 1'b1;
            if (button_valid && button != pressed) begin pressed <= button; dirty <= 1'b1; end

            if (run) begin
                cmd <= c; len <= 4'd0; pos <= 4'd0; listening <= c[3:2] == 2'd2;
                if (reset) begin kbd_addr <= 4'd2; mouse_addr <= 4'd3; end
                if (talk) begin
                    polled <= c[7:4];
                    if (to_kbd)
                        case (c[1:0])
                            2'd0: if (kbd_has) begin b0 <= k0; b1 <= key_cnt == 7'd1 ? 8'hFF : k1; len <= 4'd2; end
                            2'd2: begin b0 <= 8'hFF; b1 <= 8'hFF; len <= 4'd2; end
                            2'd3: begin b0 <= {4'h6, kbd_addr}; b1 <= 8'd2; len <= 4'd2; end
                            default: ;
                        endcase
                    else if (to_mouse)
                        case (c[1:0])
                            2'd0: if (mouse_has) begin b0 <= {!pressed, sy}; b1 <= {1'b1, sx}; len <= 4'd2; end
                            2'd3: begin b0 <= {4'h6, mouse_addr}; b1 <= 8'd1; len <= 4'd2; end
                            default: ;
                        endcase
                end
            end

            if (left != 6'd0 && tick_e) begin left <= left - 6'd1; if (left == 6'd1) sr_done <= 1'b1; end

            if (changed) begin
                st <= st_in;
                case (st_in)
                    2'd0: begin quiet <= 1'b1; left <= BYTE_TIME; end
                    2'd3:
                        // The Mac has asked and goes idle without fetching the answer: it waits for it as for one that comes by itself
                        if (!listening && len != 4'd0 && pos == 4'd0) begin sr_we <= 1'b1; sr_out <= 8'hFF; quiet <= 1'b0; left <= BYTE_TIME; end
                        else begin pos <= 4'd0; len <= 4'd0; listening <= 1'b0; quiet <= !(mouse_has || kbd_has); left <= 6'd0; end
                    default: begin
                        left <= BYTE_TIME;
                        if (listening) begin
                            quiet <= 1'b1; len <= next_len;
                            if (len == 4'd0) b0 <= sr;
                            if (len == 4'd1) b1 <= sr;
                            if (cmd[1:0] == 2'd3 && len != 4'd0 && new_b1 == 8'hFE) begin         // a new address
                                if (cmd[7:4] == kbd_addr) kbd_addr <= b0[3:0]; else if (cmd[7:4] == mouse_addr) mouse_addr <= b0[3:0];
                            end
                        end else begin
                            sr_we <= 1'b1;
                            if (pos < len) begin sr_out <= pos == 4'd0 ? b0 : b1; pos <= pos + 4'd1; quiet <= 1'b1; end
                            else begin sr_out <= 8'hFF; quiet <= 1'b0; end
                        end
                    end
                endcase
            end else if (poll && st == 2'd3 && left == 6'd0 && (mouse_has || kbd_has)) begin
                if (!again) begin len <= 4'd0; pos <= 4'd0; end
                sr_we <= 1'b1; sr_out <= 8'hFF; quiet <= 1'b0; sr_done <= 1'b1;
            end
        end
endmodule
