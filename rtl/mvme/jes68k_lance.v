// ============================================================================
// JES-68K: the MVME147's network chip (Am7990 LANCE), for OpenBSD/mvme68k
//
//   - the four registers, the initialisation block, and the rings of descriptors and
//     buffers in memory (24-bit addresses)
//   - sends when the driver asks for it (TDMD), a frame in as many pieces as it likes;
//     receives into one buffer per frame
//   - takes frames for its own address, for everybody, for the groups in the filter, or
//     all of them ("promiscuous")
//   - the frames themselves go through the board's Ethernet interface (jes68k_eth_rmii_mac.v)
//
// A frame for which the ring has no buffer waits in the Ethernet interface, which drops
// what comes after it. Not there: the loopback tests, and chains of receive buffers.
// ============================================================================
`timescale 1ns/1ps

module jes68k_lance (
    input  wire        clk,
    input  wire        rst_n,

    input  wire        cs,
    input  wire        we,
    input  wire        addr,                        // 0: the register, 1: its number
    input  wire [15:0] wdata,
    output wire [15:0] rdata,
    output wire        irq,
    output wire        busy,

    output reg         mem_req,                     // stays with its address until mem_ack
    output reg         mem_we,
    output reg  [24:0] mem_word_addr,
    output reg  [3:0]  mem_be,
    output reg  [31:0] mem_wdata,
    input  wire [31:0] mem_rdata,
    input  wire        mem_ack,

    output reg         tx_we,
    output reg  [10:0] tx_waddr,
    output reg  [7:0]  tx_wdata,
    output reg         tx_start,
    output reg  [10:0] tx_len,
    input  wire        tx_busy,

    input  wire        rx_ready,
    input  wire [10:0] rx_len,                      // without the checksum
    output wire [10:0] rx_raddr,
    input  wire [7:0]  rx_rdata,
    output reg         rx_consume
);
    localparam INIT = 0, STRT = 1, STOP = 2, TDMD = 3, INEA = 6, IDON = 8, TINT = 9, RINT = 10;
    localparam [10:0] LONGEST = 11'd1518, SHORTEST = 11'd60;

    reg         stopped, tx_on, rx_on, inea, idon, tint, rint;
    reg  [1:0]  number;
    reg  [15:0] csr1, csr2, csr3;
    wire        intr = idon || tint || rint;
    wire [15:0] csr0 = {5'd0, rint, tint, idon, intr, inea, rx_on, tx_on, 1'b0, stopped, 2'b00};
    assign rdata = addr ? {14'd0, number} : number == 2'd0 ? csr0 : number == 2'd1 ? csr1 : number == 2'd2 ? csr2 : csr3;
    assign irq   = intr && inea;

    // From the initialisation block
    reg         ready, promiscuous;
    reg  [47:0] mac;                                // the first byte on the line in [7:0]
    reg  [63:0] groups;
    reg  [23:0] rx_ring, tx_ring;
    reg  [2:0]  rx_log, tx_log;
    reg  [6:0]  rx_i, tx_i;
    function [6:0] next(input [6:0] i, input [2:0] log);
        next = (i + 7'd1) & ((7'd1 << log) - 7'd1);
    endfunction
    function [31:0] crc8(input [31:0] c, input [7:0] b);
        integer k;
        begin
            crc8 = c;
            for (k = 0; k < 8; k = k + 1) crc8 = {1'b0, crc8[31:1]} ^ (crc8[0] ^ b[k] ? 32'hEDB88320 : 32'd0);
        end
    endfunction

    localparam [3:0] S_IDLE = 4'd0, S_INIT = 4'd1, S_TX_D0 = 4'd2, S_TX_D1 = 4'd3, S_TX_READ = 4'd4, S_TX_BYTE = 4'd5, S_TX_CLEAR = 4'd6, S_TX_GIVE = 4'd7,
                     S_RX_TO = 4'd8, S_RX_D0 = 4'd9, S_RX_D1 = 4'd10, S_RX_BYTE = 4'd11, S_RX_WRITE = 4'd12, S_RX_LEN = 4'd13, S_RX_GIVE = 4'd14, S_RX_LOOK = 4'd15;
    reg  [3:0]  state;
    reg         want_init, want_tx;
    reg  [3:0]  init_n;
    reg  [10:0] poll;                               // the ring is full: look again after a while
    reg  [23:0] at;
    reg  [11:0] left;
    reg         first, last;
    reg  [6:0]  own_flags;                          // the descriptor's flags without OWN
    reg  [10:0] pos, sent;
    reg  [31:0] word;
    reg  [3:0]  lanes;
    reg         for_me, for_all;
    reg  [31:0] crc;
    reg         more;                               // a frame has just been handed over: tx_busy follows
    assign busy = state != S_IDLE || want_init || (want_tx && tx_on && ready);

    wire [23:0] init_at = {csr2[7:0], csr1} + {19'd0, init_n, 1'b0};
    wire [15:0] init_w  = init_at[1] ? mem_rdata[15:0] : mem_rdata[31:16];
    wire [23:0] tx_d = tx_ring + {14'd0, tx_i, 3'b000};
    wire [23:0] rx_d = rx_ring + {14'd0, rx_i, 3'b000};
    wire [11:0] size = 12'd0 - mem_rdata[27:16];    // the third half-word is the negative size
    wire [11:0] full = {1'b0, rx_len < SHORTEST ? SHORTEST : rx_len} + 12'd4;       // as on the line, with the checksum's place
    reg  [11:0] count;
    assign rx_raddr = state == S_RX_BYTE || state == S_RX_TO ? pos + 11'd1 : pos;
    wire [5:0]  group = crc[31:26];

    task read(input [23:0] a);
        begin mem_req <= 1'b1; mem_we <= 1'b0; mem_be <= 4'hF; mem_word_addr <= {3'd0, a[23:2]}; end
    endtask
    task write(input [23:0] a, input [3:0] be, input [31:0] d);
        begin mem_req <= 1'b1; mem_we <= 1'b1; mem_be <= be; mem_word_addr <= {3'd0, a[23:2]}; mem_wdata <= d; end
    endtask

    always @(posedge clk or negedge rst_n)
        if (!rst_n) begin
            stopped <= 1'b1; tx_on <= 1'b0; rx_on <= 1'b0; inea <= 1'b0; idon <= 1'b0; tint <= 1'b0; rint <= 1'b0;
            number <= 2'd0; csr1 <= 16'd0; csr2 <= 16'd0; csr3 <= 16'd0;
            ready <= 1'b0; promiscuous <= 1'b0; mac <= 48'd0; groups <= 64'd0; rx_ring <= 24'd0; tx_ring <= 24'd0; rx_log <= 3'd0; tx_log <= 3'd0; rx_i <= 7'd0; tx_i <= 7'd0;
            state <= S_IDLE; want_init <= 1'b0; want_tx <= 1'b0; init_n <= 4'd0; poll <= 11'd0;
            at <= 24'd0; left <= 12'd0; first <= 1'b0; last <= 1'b0; own_flags <= 7'd0; pos <= 11'd0; sent <= 11'd0; word <= 32'd0; lanes <= 4'd0;
            for_me <= 1'b0; for_all <= 1'b0; crc <= 32'd0; more <= 1'b0; count <= 12'd0;
            mem_req <= 1'b0; mem_we <= 1'b0; mem_word_addr <= 25'd0; mem_be <= 4'd0; mem_wdata <= 32'd0;
            tx_we <= 1'b0; tx_waddr <= 11'd0; tx_wdata <= 8'd0; tx_start <= 1'b0; tx_len <= 11'd0; rx_consume <= 1'b0;
        end else begin
            tx_we <= 1'b0; tx_start <= 1'b0; rx_consume <= 1'b0; more <= 1'b0;
            if (poll != 11'd0) poll <= poll - 11'd1;
            if (mem_ack) mem_req <= 1'b0;

            case (state)
                S_IDLE: if (!mem_req) begin
                    if (want_init) begin init_n <= 4'd0; state <= S_INIT; end
                    else if (want_tx && tx_on && ready && !tx_busy && !tx_start && !more) begin read(tx_d); state <= S_TX_D0; end
                    else if (rx_ready && !rx_consume) begin
                        if (!rx_on) rx_consume <= 1'b1;                     // nobody listens
                        else if (ready && poll == 11'd0) begin pos <= 11'd0; state <= S_RX_LOOK; end
                    end
                end

                // ---- The initialisation block, 12 half-words ----
                S_INIT:
                    if (mem_ack) begin
                        case (init_n)
                            4'd0:  promiscuous <= init_w[15];
                            4'd1:  mac[15:0]  <= init_w;
                            4'd2:  mac[31:16] <= init_w;
                            4'd3:  mac[47:32] <= init_w;
                            4'd4:  groups[15:0]  <= init_w;
                            4'd5:  groups[31:16] <= init_w;
                            4'd6:  groups[47:32] <= init_w;
                            4'd7:  groups[63:48] <= init_w;
                            4'd8:  rx_ring[15:0] <= init_w;
                            4'd9:  begin rx_ring[23:16] <= init_w[7:0]; rx_log <= init_w[15:13]; end
                            4'd10: tx_ring[15:0] <= init_w;
                            default: begin tx_ring[23:16] <= init_w[7:0]; tx_log <= init_w[15:13]; end
                        endcase
                        init_n <= init_n + 4'd1;
                        if (init_n == 4'd11) begin
                            rx_i <= 7'd0; tx_i <= 7'd0; sent <= 11'd0; poll <= 11'd0; ready <= 1'b1; idon <= 1'b1; want_init <= 1'b0; state <= S_IDLE;
                        end
                    end else if (!mem_req) read(init_at);

                // ---- Sending: one descriptor at a time ----
                S_TX_D0: if (mem_ack) begin
                    at <= {mem_rdata[7:0], mem_rdata[31:16]}; own_flags <= mem_rdata[14:8]; first <= mem_rdata[9]; last <= mem_rdata[8];
                    if (!mem_rdata[15]) begin want_tx <= 1'b0; state <= S_IDLE; end         // not ours: all done
                    else state <= S_TX_D1;
                end
                S_TX_D1:
                    if (mem_ack) begin
                        left <= size; if (first) sent <= 11'd0;
                        state <= size == 12'd0 ? S_TX_CLEAR : S_TX_READ;
                    end else if (!mem_req) read(tx_d + 24'd4);
                S_TX_READ:
                    if (mem_ack) begin word <= mem_rdata; state <= S_TX_BYTE; end
                    else if (!mem_req) read(at);
                S_TX_BYTE: begin
                    if (sent != LONGEST) begin
                        tx_we <= 1'b1; tx_waddr <= sent; sent <= sent + 11'd1;
                        case (at[1:0]) 2'd0: tx_wdata <= word[31:24]; 2'd1: tx_wdata <= word[23:16]; 2'd2: tx_wdata <= word[15:8]; default: tx_wdata <= word[7:0]; endcase
                    end
                    at <= at + 24'd1; left <= left - 12'd1;
                    if (left == 12'd1) state <= S_TX_CLEAR; else if (at[1:0] == 2'd3) state <= S_TX_READ;
                end
                S_TX_CLEAR:
                    if (mem_ack) state <= S_TX_GIVE;
                    else if (!mem_req) write(tx_d + 24'd4, 4'b0011, 32'd0);                 // no errors
                S_TX_GIVE:
                    if (mem_ack) begin
                        tx_i <= next(tx_i, tx_log); state <= S_IDLE;
                        if (last) begin
                            tint <= 1'b1; sent <= 11'd0;
                            if (sent >= 11'd14) begin tx_start <= 1'b1; tx_len <= sent; more <= 1'b1; end
                        end
                    end else if (!mem_req) write(tx_d, 4'b0010, {16'd0, 1'b0, own_flags, 8'd0});

                // ---- Receiving: whom is it for, is there a buffer, copy, hand over ----
                S_RX_LOOK: begin for_me <= 1'b1; for_all <= 1'b1; crc <= 32'hFFFFFFFF; state <= S_RX_TO; end
                S_RX_TO: begin
                    for_me  <= for_me && rx_rdata == mac[{pos[2:0], 3'b000} +: 8];
                    for_all <= for_all && rx_rdata == 8'hFF;
                    if (pos == 11'd0) last <= rx_rdata[0];                                  // an address of a group
                    crc <= crc8(crc, rx_rdata);
                    pos <= pos + 11'd1;
                    if (pos == 11'd5) state <= S_RX_D0;
                end
                S_RX_D0:
                    if (mem_ack) begin
                        at <= {mem_rdata[7:0], mem_rdata[31:16]};
                        if (mem_rdata[15]) state <= S_RX_D1; else begin poll <= 11'd2047; state <= S_IDLE; end
                    end else if (!mem_req) begin
                        if (for_me || for_all || promiscuous || (last && groups[group])) read(rx_d);
                        else begin rx_consume <= 1'b1; state <= S_IDLE; end
                    end
                S_RX_D1:
                    if (mem_ack) begin
                        count <= full > size ? size : full; left <= full > size ? size : full; pos <= 11'd0; lanes <= 4'd0;
                        state <= size == 12'd0 ? S_RX_LEN : S_RX_WRITE;
                    end else if (!mem_req) read(rx_d + 24'd4);
                S_RX_BYTE: begin
                    case (at[1:0])
                        2'd0: word[31:24] <= pos < rx_len ? rx_rdata : 8'd0;
                        2'd1: word[23:16] <= pos < rx_len ? rx_rdata : 8'd0;
                        2'd2: word[15:8]  <= pos < rx_len ? rx_rdata : 8'd0;
                        default: word[7:0] <= pos < rx_len ? rx_rdata : 8'd0;
                    endcase
                    lanes[2'd3 - at[1:0]] <= 1'b1;
                    pos <= pos + 11'd1; left <= left - 12'd1;
                    if (at[1:0] == 2'd3 || left == 12'd1) state <= S_RX_WRITE; else at <= at + 24'd1;
                end
                S_RX_WRITE:                                                                 // also entered with nothing to write, for the buffer to answer
                    if (lanes == 4'd0) state <= left == 12'd0 ? S_RX_LEN : S_RX_BYTE;
                    else if (mem_ack) begin lanes <= 4'd0; at <= at + 24'd1; end
                    else if (!mem_req) write(at, lanes, word);
                S_RX_LEN:
                    if (mem_ack) state <= S_RX_GIVE;
                    else if (!mem_req) write(rx_d + 24'd4, 4'b0011, {20'd0, count});
                S_RX_GIVE:
                    if (mem_ack) begin rx_i <= next(rx_i, rx_log); rint <= 1'b1; rx_consume <= 1'b1; state <= S_IDLE; end
                    else if (!mem_req) write(rx_d, 4'b0010, 32'h0000_0300);                 // first and last piece
                default: state <= S_IDLE;
            endcase

            // ---- The CPU writes ----
            if (cs && we) begin
                if (addr) number <= wdata[1:0];
                else if (number != 2'd0) begin
                    if (stopped) case (number) 2'd1: csr1 <= wdata; 2'd2: csr2 <= wdata; default: csr3 <= wdata; endcase
                end else if (wdata[STOP]) begin
                    stopped <= 1'b1; tx_on <= 1'b0; rx_on <= 1'b0; inea <= 1'b0; idon <= 1'b0; tint <= 1'b0; rint <= 1'b0;
                    want_init <= 1'b0; want_tx <= 1'b0; tx_start <= 1'b0; state <= S_IDLE;  // a memory access under way ends by itself
                end else begin
                    if (wdata[IDON]) idon <= 1'b0;
                    if (wdata[TINT]) tint <= 1'b0;
                    if (wdata[RINT]) rint <= 1'b0;
                    inea <= wdata[INEA];
                    if (wdata[INIT]) begin want_init <= 1'b1; stopped <= 1'b0; end
                    if (wdata[STRT]) begin stopped <= 1'b0; tx_on <= 1'b1; rx_on <= 1'b1; end
                    if (wdata[TDMD]) want_tx <= 1'b1;
                end
            end
        end
endmodule
