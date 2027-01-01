// ============================================================================
// JES-68K: the Mac's NCR 5380 and the hard disk behind it, SCSI ID 0
//
//   - the registers that the Mac's ROM and its disk drivers use: arbitration, selection, bytes with REQ and ACK, and the
//     Mac's stream ("pseudo-DMA"), where every access moves the next byte
//   - the disk answers like the one in our emulator (emulator/src/jes68k_mac.c). It is an area of the microSD card
//     (jes68k_sd_spi.v), and its sectors go through that module's buffer, one at a time
//
// A card needs its time. While the disk works, there is no REQ and no DRQ, and data_wait tells the address decoder to let an
// access to the stream wait. The card module ends every request, also without a card, so nobody waits forever.
// What the emulator has no use for: errors of the card and sectors behind the end reach the Mac as CHECK CONDITION.
// ============================================================================
`timescale 1ns/1ps

module jes68k_mac_scsi (
    input  wire        clk,
    input  wire        rst_n,

    input  wire        cs,                          // one clock: an access to a register
    input  wire        cs_data,                     // one clock: an access to the stream, only without data_wait
    input  wire        we,
    input  wire [2:0]  addr,
    input  wire [7:0]  wdata,
    output reg  [7:0]  rdata,
    output wire [7:0]  data_q,
    output wire        data_wait,

    input  wire [31:0] disk_secs,                   // 0: there is no disk
    output reg         disk_req,                    // one clock; disk_write and disk_lba stay until disk_done
    output reg         disk_write,
    output reg  [31:0] disk_lba,
    input  wire        disk_done,
    input  wire        disk_err,
    output reg         buf_we,
    output reg  [8:0]  buf_waddr,
    output reg  [7:0]  buf_wdata,
    output wire [8:0]  buf_raddr,
    input  wire [7:0]  buf_rdata                    // belongs to the address of the clock before
);
    localparam [2:0] DATA_OUT = 3'd0, DATA_IN = 3'd1, COMMAND = 3'd2, STATUS = 3'd3, MSG_IN = 3'd7;     // message, command, input
    localparam [1:0] S_IDLE = 2'd0, S_RUN = 2'd1, S_DISK = 2'd2;
    localparam [8*28-1:0] NAME  = "QUANTUM FIREBALL JES-68K1.00";
    localparam [8*22-1:0] APPLE = "APPLE COMPUTER, INC   ";                                             // Apple's own tools look for this on page 30h

    reg [1:0]  state;
    reg [7:0]  out_data, icr, mr2;
    reg [7:0]  tcr;
    reg        busy;                                // the disk is on the bus
    reg [2:0]  phase;
    reg        act;                                 // a byte has been acknowledged
    reg        fetch;                               // the next byte is on its way out of the buffer
    reg        gone;                                // the bus was reset and the disk called again while the card still works
    reg        cut;                                 // the card failed in the middle of the data: what the stream still asks for must not eat the status
    reg [7:0]  cdb [0:9];
    reg [3:0]  cdb_pos;
    reg [9:0]  pos, len;                            // in the sector or in the answer
    reg [15:0] left;                                // sectors, this one included
    reg        check;
    reg [3:0]  key, told_key;
    reg [7:0]  asc, told_asc;

    wire [7:0]  op   = cdb[0];
    wire        wide = op[7:5] != 3'd0;
    wire [31:0] lba  = wide ? {cdb[2], cdb[3], cdb[4], cdb[5]} : {11'd0, cdb[1][4:0], cdb[2], cdb[3]};
    wire [15:0] secs = wide ? {cdb[7], cdb[8]} : {7'd0, cdb[4] == 8'd0, cdb[4]};
    wire [3:0]  cdb_last = out_data[7:5] == 3'd1 || out_data[7:5] == 3'd2 ? 4'd9 : out_data[7:5] == 3'd5 ? 4'd11 : 4'd5;
    reg  [3:0]  last;

    function [9:0] room(input [7:0] asked, input [9:0] usual, input [9:0] most);
        room = asked == 8'd0 ? usual : {2'd0, asked} > most ? most : {2'd0, asked};
    endfunction

    // ------------------------------------------------------------------------
    // What the disk says
    // ------------------------------------------------------------------------
    wire [31:0] last_sector = disk_secs - 32'd1;
    reg  [7:0]  answer;
    always @(*) begin
        answer = 8'd0;
        case (op)
            8'h03: case (pos) 10'd0: answer = 8'h70; 10'd2: answer = {4'd0, told_key}; 10'd7: answer = 8'd10; 10'd12: answer = told_asc; default: ; endcase
            8'h12: if (pos >= 10'd8 && pos < 10'd36) answer = NAME[8 * (10'd35 - pos) +: 8];
                   else case (pos) 10'd2, 10'd3: answer = 8'd1; 10'd4: answer = 8'd31; default: ; endcase
            8'h25: case (pos) 10'd0: answer = last_sector[31:24]; 10'd1: answer = last_sector[23:16]; 10'd2: answer = last_sector[15:8]; 10'd3: answer = last_sector[7:0]; 10'd6: answer = 8'd2; default: ; endcase
            8'h1A: case (pos)
                10'd0: answer = len[7:0] - 8'd1;
                10'd3: answer = 8'd8;
                10'd9: answer = 8'd2;
                default: if (cdb[2][5:0] == 6'h30) begin
                    if (pos == 10'd12) answer = 8'h30;
                    if (pos == 10'd13) answer = 8'd22;
                    if (pos >= 10'd14 && pos < 10'd36) answer = APPLE[8 * (10'd35 - pos) +: 8];
                end
            endcase
            default: answer = buf_rdata;            // a sector
        endcase
    end
    assign buf_raddr = pos[8:0];

    // ------------------------------------------------------------------------
    // The registers
    // ------------------------------------------------------------------------
    wire in_data = phase == DATA_IN || phase == DATA_OUT;
    wire match   = tcr[2:0] == phase;
    wire takes   = phase == COMMAND || phase == DATA_OUT, gives = !takes;
    assign data_wait = state != S_IDLE || act || fetch;
    assign data_q    = !busy ? 8'd0 : phase == DATA_IN ? answer : phase == STATUS ? {6'd0, check, 1'b0} : 8'd0;
    always @(*) case (addr)
        3'd0: rdata = busy ? data_q : out_data;
        3'd1: rdata = icr;
        3'd2: rdata = mr2;
        3'd3: rdata = tcr;
        3'd4: rdata = {icr[7], busy || icr[3] || mr2[0], busy && !icr[4] && !data_wait, busy ? phase : 3'd0, icr[2], 1'b0};
        3'd5: rdata = {1'b0, busy && match && in_data && mr2[1] && !data_wait, 2'b00, busy && match, 2'b00, icr[4]};
        3'd6: rdata = data_q;
        3'd7: rdata = 8'd0;
    endcase

    wire       put_out = cs && we && addr == 3'd0, put_icr = cs && we && addr == 3'd1, put_mr2 = cs && we && addr == 3'd2;
    wire [7:0] out_n = put_out ? wdata : out_data, icr_n = put_icr ? wdata : icr, mr2_n = put_mr2 ? wdata : mr2;
    wire       called = out_n[6:0] == 7'd1 && disk_secs != 32'd0;                       // the disk's own ID; bit 7 is the Mac's
    wire       sel_rises = put_icr && wdata[2] && !icr[2];
    wire       selected  = (put_out || put_icr || put_mr2) && !icr_n[7] && called && (sel_rises || (!busy && icr_n[2] && icr_n[0] && !mr2_n[0]));
    wire       ack_rises = put_icr && wdata[4] && !icr[4];

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            state <= S_IDLE; out_data <= 8'd0; icr <= 8'd0; mr2 <= 8'd0; tcr <= 8'd0; busy <= 1'b0; phase <= DATA_OUT; act <= 1'b0; fetch <= 1'b0; gone <= 1'b0; cut <= 1'b0;
            cdb_pos <= 4'd0; last <= 4'd0; pos <= 10'd0; len <= 10'd0; left <= 16'd0; check <= 1'b0; key <= 4'd0; told_key <= 4'd0; asc <= 8'd0; told_asc <= 8'd0;
            disk_req <= 1'b0; disk_write <= 1'b0; disk_lba <= 32'd0; buf_we <= 1'b0; buf_waddr <= 9'd0; buf_wdata <= 8'd0;
        end else begin
            disk_req <= 1'b0; buf_we <= 1'b0; act <= 1'b0; fetch <= 1'b0;

            case (state)
                S_IDLE: if (act && busy) case (phase)
                    COMMAND: begin
                        if (cdb_pos < 4'd10) cdb[cdb_pos] <= out_data;
                        if (cdb_pos == 4'd0) last <= cdb_last;
                        cdb_pos <= cdb_pos + 4'd1;
                        if (cdb_pos != 4'd0 && cdb_pos == last) begin cdb_pos <= 4'd0; state <= S_RUN; end
                    end
                    DATA_IN: begin
                        pos <= pos + 10'd1; fetch <= 1'b1;
                        if (pos + 10'd1 == len) begin
                            pos <= 10'd0;
                            if (left <= 16'd1) phase <= STATUS;
                            else begin left <= left - 16'd1; disk_lba <= disk_lba + 32'd1; disk_req <= 1'b1; state <= S_DISK; end
                        end
                    end
                    DATA_OUT: begin
                        buf_we <= 1'b1; buf_waddr <= pos[8:0]; buf_wdata <= out_data; pos <= pos + 10'd1;
                        if (pos == 10'd511) begin pos <= 10'd0; disk_req <= 1'b1; state <= S_DISK; end
                    end
                    STATUS:  phase <= MSG_IN;
                    default: busy <= 1'b0;
                endcase

                S_RUN: begin
                    state <= S_IDLE; phase <= STATUS; check <= 1'b0; cut <= 1'b0; pos <= 10'd0; left <= 16'd0;
                    case (op)
                        8'h00, 8'h01, 8'h1B, 8'h1E, 8'h2F: ;                            // ready, rewind, start, lock, verify
                        8'h03: begin phase <= DATA_IN; len <= room(cdb[4], 10'd18, 10'd64); told_key <= key; told_asc <= asc; key <= 4'd0; asc <= 8'd0; end
                        8'h12: begin phase <= DATA_IN; len <= room(cdb[4], 10'd36, 10'd96); end
                        8'h1A: begin phase <= DATA_IN; len <= room(cdb[4], 10'd36, 10'd128); end
                        8'h25: begin phase <= DATA_IN; len <= 10'd8; end
                        8'h08, 8'h28, 8'h0A, 8'h2A: if (secs != 16'd0) begin
                            if ({1'b0, lba} + {17'd0, secs} > {1'b0, disk_secs}) begin check <= 1'b1; key <= 4'd5; asc <= 8'h21; end
                            else begin
                                len <= 10'd512; left <= secs; disk_lba <= lba; disk_write <= op[1];
                                if (op[1]) phase <= DATA_OUT;
                                else begin phase <= COMMAND; disk_req <= 1'b1; state <= S_DISK; end
                            end
                        end
                        default: begin check <= 1'b1; key <= 4'd5; asc <= 8'h20; end
                    endcase
                end

                S_DISK: if (disk_done) begin
                    state <= S_IDLE; gone <= 1'b0;
                    if (gone) ;
                    else if (disk_err) begin phase <= STATUS; check <= 1'b1; cut <= 1'b1; key <= 4'd3; asc <= disk_write ? 8'h0C : 8'h11; end
                    else if (!disk_write) phase <= DATA_IN;
                    else if (left == 16'd1) phase <= STATUS;
                    else begin left <= left - 16'd1; disk_lba <= disk_lba + 32'd1; end
                end
                default: state <= S_IDLE;
            endcase

            // The Mac's side
            if (cs && we) case (addr)
                3'd0: out_data <= wdata;
                3'd1: begin icr <= {wdata[7], icr[6:5], wdata[4:0]}; act <= ack_rises; end
                3'd2: begin mr2 <= wdata; icr[6:5] <= {wdata[0], 1'b0}; end             // arbitration: nobody else is there, so it is won at once
                3'd3: tcr <= wdata;
                default: ;
            endcase
            if (cs && !we && addr == 3'd6) act <= gives;
            if (cs_data) begin if (we) out_data <= wdata; act <= we ? takes : gives && !(cut && phase == STATUS); end
            if (selected) begin busy <= 1'b1; phase <= COMMAND; cdb_pos <= 4'd0; gone <= state == S_DISK && !disk_done; end
            if (put_icr && wdata[7]) busy <= 1'b0;                                      // the card still ends what it has begun
        end
    end
endmodule
