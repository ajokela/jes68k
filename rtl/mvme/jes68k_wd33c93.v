// ============================================================================
// JES-68K: the MVME147's SCSI side, for OpenBSD/mvme68k
//
//   - the registers and commands of a WD33C93 that an initiator without disconnection
//     uses: reset, select with and without attention, transfer info (by the CPU or by
//     DMA), and "select and transfer" for the end of a command
//   - one disk behind it, SCSI ID 0: an area of the microSD card (jes68k_sd_spi.v). It
//     answers like the disk of our emulator (emulator/src/jes68k_mvme147.c)
//   - the DMA channel of the PCC (registers in jes68k_mvme_pcc.v), with or without a table
//     in memory. The table lies on a long word, the data anywhere.
//
// Sectors go straight between the card and memory: nothing is held but the current one.
// Every interrupt comes a few microseconds after its cause, as with a real bus. The disk
// thinks about a command for 100 us: OpenBSD's driver goes through a command without
// interrupts as long as the answers keep coming. If that takes it to the end, it goes on to
// wait for an answer, and only gives up after 2.6 s - for every command while it starts.
// ============================================================================
`timescale 1ns/1ps

module jes68k_wd33c93 #(
    parameter [12:0] DELAY = 13'd200,               // clocks from the end of a step to its interrupt
    parameter [12:0] THINKS = 13'd5000              // and from a command's last byte to what the disk says to it: 100 us
) (
    input  wire        clk,
    input  wire        rst_n,

    input  wire        cs,
    input  wire        we,
    input  wire        addr,                        // 0: status and register number, 1: the register
    input  wire [7:0]  wdata,
    output reg  [7:0]  rdata,
    output reg         int_pin,

    input  wire        dma_start,
    input  wire [31:0] dma_table,
    input  wire [31:0] dma_addr,
    input  wire [31:0] dma_count,
    input  wire [7:0]  dma_csr,
    output reg         dma_done,

    output reg         mem_req,                     // stays with its address until mem_ack
    output reg         mem_we,
    output reg  [24:0] mem_word_addr,
    output reg  [3:0]  mem_be,
    output reg  [31:0] mem_wdata,
    input  wire [31:0] mem_rdata,
    input  wire        mem_ack,

    output reg         disk_req,
    output reg         disk_write,
    output reg  [31:0] disk_lba,
    input  wire        disk_done,
    input  wire        disk_err,
    input  wire        disk_ready,
    input  wire [31:0] disk_secs,
    output reg         buf_we,
    output reg  [8:0]  buf_waddr,
    output reg  [7:0]  buf_wdata,
    output wire [8:0]  buf_raddr,
    input  wire [7:0]  buf_rdata,

    output wire        busy
);
    localparam [4:0] R_CONTROL = 5'd1, R_CDB1 = 5'd3, R_TLUN = 5'd15, R_PHASE = 5'd16, R_COUNT_HI = 5'd18, R_COUNT_MID = 5'd19, R_COUNT_LO = 5'd20,
                     R_TARGET = 5'd21, R_STATUS = 5'd23, R_COMMAND = 5'd24, R_DATA = 5'd25;
    localparam [2:0] DATA_OUT = 3'd0, DATA_IN = 3'd1, COMMAND = 3'd2, STATUS = 3'd3, BUS_FREE = 3'd4, MSG_OUT = 3'd6, MSG_IN = 3'd7;
    // What the status register says: how a step ended, and in the lowest three bits the phase that the disk asks for now
    localparam [7:0] ST_RESET = 8'h00, ST_DONE = 8'h16, ST_MOVED = 8'h18, ST_MSG_PAUSED = 8'h20, ST_GONE = 8'h41, ST_NOBODY = 8'h42, ST_PHASE = 8'h88;

    reg [7:0]  regs [0:31];
    reg [4:0]  number;
    reg [2:0]  phase;
    reg        ready, by_cpu, single, armed;        // ready: a byte can be read or written
    reg [23:0] count;                               // registers 18 to 20

    reg        soon, soon_dma;                      // an interrupt that is on its way
    reg [7:0]  soon_status;
    reg [12:0] wait_n;

    // The command, and what the disk has to say
    reg [7:0]  cdb [0:15];
    reg [3:0]  cdb_n;
    reg [2:0]  msg_n;
    reg        msg_sync;                            // the message asks for synchronous transfers
    reg [2:0]  msg_lun;
    reg [7:0]  status, sense_key, sense_asc, old_key, old_asc;
    reg [25:0] pos, len;
    reg        from_card, have;                     // have: the buffer holds the sector that pos is in
    reg [31:0] lba;

    wire [7:0] op   = cdb[0];
    wire [2:0] lun  = msg_lun != 3'd0 ? msg_lun : cdb[1][7:5];
    wire       last_byte = pos + 26'd1 >= len;
    wire       sector_end = from_card && pos[8:0] == 9'd511;

    // ---- What the disk answers, byte by byte ----
    wire [7:0]  room    = cdb[4];
    wire [7:0]  mode_room = room == 8'd0 ? 8'd32 : room;
    wire [5:0]  page    = cdb[2][5:0];
    wire [23:0] secs24  = |disk_secs[31:24] ? 24'hFFFFFF : disk_secs[23:0];
    wire [21:0] cyls    = |disk_secs[31:10] ? disk_secs[31:10] : 22'd1;     // of 16 heads with 64 sectors
    wire [31:0] last    = disk_secs - 32'd1;
    wire        page4   = (page == 6'h04 || page == 6'h3F) && mode_room >= 8'd36;
    wire        page3   = page == 6'h03 && mode_room >= 8'd36;
    wire        page8   = page == 6'h08 && mode_room >= 8'd24;
    wire [7:0]  mode_all = page4 || page3 ? 8'd36 : page8 ? 8'd24 : 8'd12;
    wire [7:0]  mode_len = mode_all > mode_room ? mode_room : mode_all;

    localparam [8*28-1:0] NAME   = "JES68K  MVME147-SD      0100";
    localparam [8*16-1:0] SERIAL = "JES68K-MVME14700";
    wire [5:0] i = pos[5:0];
    reg  [7:0] answer;
    always @(*) begin
        answer = 8'h00;
        if (pos[25:6] == 20'd0) case (op)
            8'h03: case (i) 6'd0: answer = 8'h70; 6'd2: answer = old_key; 6'd7: answer = 8'd10; 6'd12: answer = old_asc; default: ; endcase
            8'h12:
                if (cdb[1][0]) begin
                    if (lun != 3'd0) answer = i == 6'd0 ? 8'h7F : 8'h00;
                    else if (cdb[2] == 8'h00) case (i) 6'd3: answer = 8'd2; 6'd5: answer = 8'h80; default: ; endcase
                    else case (i)
                        6'd1: answer = 8'h80; 6'd3: answer = 8'd16;
                        default: if (i >= 6'd4 && i < 6'd20) answer = SERIAL[8 * (6'd19 - i) +: 8];
                    endcase
                end else case (i)
                    6'd0: answer = lun == 3'd0 ? 8'h00 : 8'h7F;
                    6'd2, 6'd3: answer = 8'h02;                             // SCSI-2
                    6'd4: answer = 8'd31;
                    default: if (i >= 6'd8 && i < 6'd36 && len >= 26'd36) answer = NAME[8 * (6'd35 - i) +: 8];
                endcase
            8'h25: case (i) 6'd0: answer = last[31:24]; 6'd1: answer = last[23:16]; 6'd2: answer = last[15:8]; 6'd3: answer = last[7:0]; 6'd6: answer = 8'h02; default: ; endcase
            8'h1A: case (i)
                6'd0: answer = mode_len - 8'd1;
                6'd3: answer = 8'd8;
                6'd5: if (mode_room >= 8'd12) answer = secs24[23:16];
                6'd6: if (mode_room >= 8'd12) answer = secs24[15:8];
                6'd7: if (mode_room >= 8'd12) answer = secs24[7:0];
                6'd10: if (mode_room >= 8'd12) answer = 8'h02;              // sectors of 512 bytes
                6'd12: answer = page4 ? 8'h04 : page3 ? 8'h03 : page8 ? 8'h08 : 8'h00;
                6'd13: answer = page4 || page3 ? 8'd22 : page8 ? 8'd10 : 8'h00;
                6'd14: if (page4) answer = {2'b00, cyls[21:16]};
                6'd15: if (page4) answer = cyls[15:8];
                6'd16: if (page4) answer = cyls[7:0];
                6'd17: if (page4) answer = 8'd16;
                6'd23: if (page3) answer = 8'd64;
                6'd24: if (page3) answer = 8'h02;
                default: ;
            endcase
            default: ;
        endcase
    end
    wire [7:0] in_byte = from_card ? buf_rdata : answer;
    assign buf_raddr = pos[8:0];

    // ---- Registers ----
    always @(*) begin
        if (!addr) rdata = {int_pin, 6'd0, ready};
        else case (number)
            R_COUNT_HI:  rdata = count[23:16];
            R_COUNT_MID: rdata = count[15:8];
            R_COUNT_LO:  rdata = count[7:0];
            R_DATA:      rdata = by_cpu && phase == DATA_IN ? in_byte : by_cpu && phase == MSG_IN ? 8'h07 : regs[R_DATA];
            default:     rdata = regs[number];
        endcase
    end

    localparam [3:0] S_IDLE = 4'd0, S_COMMAND = 4'd1, S_FETCH = 4'd2, S_NEXT = 4'd3, S_DISK = 4'd4, S_TABLE = 4'd5, S_LENGTH = 4'd6, S_SEGMENT = 4'd7,
                     S_IN = 4'd8, S_IN_BYTE = 4'd9, S_IN_WRITE = 4'd10, S_OUT_READ = 4'd11, S_OUT_BYTE = 4'd12, S_OUT_NEXT = 4'd13, S_END = 4'd14;
    reg [3:0]  state, back;                         // back: where to go on after a sector
    reg        fin, stop;
    reg        moved_dma;                           // the transfer under way is one by DMA
    reg [31:0] at, table_at, word;
    reg [23:0] seg_len;
    reg        more;
    reg [5:0]  seg_n;
    reg [3:0]  lanes;
    assign busy = state != S_IDLE || soon;

    wire        in_ram   = at[31:25] == 7'd0;       // the board's 32 MB
    wire        seg_over = seg_len == 24'd0 || count == 24'd0 || pos >= len;
    wire        seg_last = seg_len == 24'd1 || count == 24'd1 || last_byte;

    task interrupt(input [7:0] what, input with_dma);
        begin soon <= 1'b1; soon_status <= what; soon_dma <= with_dma; wait_n <= DELAY; end
    endtask
    task refuse(input [7:0] key, input [7:0] asc);
        begin status <= 8'h02; sense_key <= key; sense_asc <= asc; end
    endtask
    task one_byte_on;                               // the data move on by one byte
        begin
            pos <= pos + 26'd1;
            if (count != 24'd0) count <= count - 24'd1;
            if (sector_end) begin have <= 1'b0; if (phase == DATA_IN) lba <= lba + 32'd1; end
        end
    endtask

    // The command's block address and number of sectors
    wire        short_cdb = op == 8'h08 || op == 8'h0A;
    wire [31:0] c_lba  = short_cdb ? {11'd0, cdb[1][4:0], cdb[2], cdb[3]} : {cdb[2], cdb[3], cdb[4], cdb[5]};
    wire [15:0] c_secs = short_cdb ? {7'd0, cdb[4] == 8'd0, cdb[4]} : {cdb[7], cdb[8]};
    wire        c_moves = op == 8'h08 || op == 8'h0A || op == 8'h28 || op == 8'h2A;
    wire        c_outside = {1'b0, c_lba} + {17'd0, c_secs} > {1'b0, disk_secs};
    wire        c_medium = c_moves || op == 8'h00 || op == 8'h25;

    wire wr_reg = cs && we && addr, rd_reg = cs && !we && addr;
    wire cpu_byte = (wr_reg || rd_reg) && number == R_DATA && by_cpu && ready;
    integer k;

    always @(posedge clk or negedge rst_n)
        if (!rst_n) begin
            for (k = 0; k < 32; k = k + 1) regs[k] <= 8'd0;
            for (k = 0; k < 16; k = k + 1) cdb[k] <= 8'd0;
            number <= 5'd0; phase <= BUS_FREE; ready <= 1'b0; by_cpu <= 1'b0; single <= 1'b0; armed <= 1'b0; count <= 24'd0;
            soon <= 1'b0; soon_dma <= 1'b0; soon_status <= 8'd0; wait_n <= 13'd0; int_pin <= 1'b0; dma_done <= 1'b0;
            cdb_n <= 4'd0; msg_n <= 3'd0; msg_sync <= 1'b0; msg_lun <= 3'd0; status <= 8'd0; sense_key <= 8'd0; sense_asc <= 8'd0; old_key <= 8'd0; old_asc <= 8'd0;
            pos <= 26'd0; len <= 26'd0; from_card <= 1'b0; have <= 1'b0; lba <= 32'd0;
            state <= S_IDLE; back <= S_IDLE; fin <= 1'b0; stop <= 1'b0; moved_dma <= 1'b0; at <= 32'd0; table_at <= 32'd0; word <= 32'd0; seg_len <= 24'd0; more <= 1'b0; seg_n <= 6'd0; lanes <= 4'd0;
            mem_req <= 1'b0; mem_we <= 1'b0; mem_word_addr <= 25'd0; mem_be <= 4'd0; mem_wdata <= 32'd0;
            disk_req <= 1'b0; disk_write <= 1'b0; disk_lba <= 32'd0; buf_we <= 1'b0; buf_waddr <= 9'd0; buf_wdata <= 8'd0;
        end else begin
            dma_done <= 1'b0; disk_req <= 1'b0; buf_we <= 1'b0;

            // ---- The CPU reads or writes ----
            if (cs && we && !addr) number <= wdata[4:0];
            if ((wr_reg || rd_reg) && number < R_STATUS) number <= number + 5'd1;
            if (rd_reg && number == R_STATUS) int_pin <= 1'b0;
            if (wr_reg && !cpu_byte) begin
                regs[number] <= wdata;
                case (number)
                    R_COUNT_HI:  count[23:16] <= wdata;
                    R_COUNT_MID: count[15:8]  <= wdata;
                    R_COUNT_LO:  count[7:0]   <= wdata;
                    default: ;
                endcase
            end

            // ---- What is under way ----
            if (soon && state == S_IDLE) begin
                wait_n <= wait_n - 13'd1;
                if (wait_n == 13'd0) begin
                    soon <= 1'b0; int_pin <= 1'b1; dma_done <= soon_dma; regs[R_STATUS] <= soon_status;
                end
            end

            case (state)
                S_IDLE: begin
                    stop <= 1'b0;
                    if (dma_start && armed) begin
                        armed <= 1'b0; moved_dma <= 1'b1; seg_n <= 6'd0; lanes <= 4'd0;
                        table_at <= dma_table; at <= dma_addr; seg_len <= dma_count[23:0]; more <= 1'b0;
                        state <= dma_csr[2] != (phase == DATA_OUT) ? S_END : dma_csr[1] ? S_TABLE : S_SEGMENT;
                    end
                end

                S_COMMAND: begin                                            // all bytes of the command are here
                    status <= 8'h00; pos <= 26'd0; len <= 26'd0; from_card <= 1'b0; have <= 1'b0; phase <= STATUS; lba <= c_lba;
                    if (lun != 3'd0 && op != 8'h12 && op != 8'h03) refuse(8'h05, 8'h25);            // there is only unit 0
                    else if (c_medium && !disk_ready) refuse(8'h02, 8'h3A);                         // no card
                    else if (c_moves && c_outside) refuse(8'h05, 8'h21);
                    else case (op)
                        8'h00, 8'h01, 8'h15, 8'h1B, 8'h1E, 8'h2F, 8'h35: ;                          // nothing to do
                        8'h03: begin
                            old_key <= sense_key; old_asc <= sense_asc; sense_key <= 8'd0; sense_asc <= 8'd0; phase <= DATA_IN;
                            len <= room == 8'd0 ? 26'd18 : room > 8'd64 ? 26'd64 : {18'd0, room};
                        end
                        8'h12:
                            if (cdb[1][0] && lun == 3'd0 && cdb[2] != 8'h00 && cdb[2] != 8'h80) refuse(8'h05, 8'h24);
                            else begin
                                phase <= DATA_IN;
                                if (cdb[1][0] && lun != 3'd0) len <= room == 8'd0 ? 26'd36 : {18'd0, room};
                                else if (cdb[1][0] && cdb[2] == 8'h00) len <= room != 8'd0 && room < 8'd6 ? {18'd0, room} : 26'd6;
                                else if (cdb[1][0]) len <= room != 8'd0 && room < 8'd20 ? {18'd0, room} : 26'd20;
                                else len <= room != 8'd0 && room < 8'd36 ? {18'd0, room} : 26'd36;
                            end
                        8'h25: begin phase <= DATA_IN; len <= 26'd8; end
                        8'h1A: begin phase <= DATA_IN; len <= {18'd0, mode_len}; end
                        8'h08, 8'h28, 8'h0A, 8'h2A: if (c_secs != 16'd0) begin
                            phase <= op[1] ? DATA_OUT : DATA_IN; from_card <= 1'b1; len <= {1'b0, c_secs, 9'd0};
                        end
                        default: refuse(8'h05, 8'h20);
                    endcase
                    state <= S_NEXT; back <= S_COMMAND;
                end

                // ---- Bytes by the CPU ----
                S_FETCH:                                                    // the next byte for it
                    if (from_card && !have) begin back <= S_FETCH; state <= S_DISK; disk_req <= 1'b1; disk_write <= 1'b0; disk_lba <= lba; end
                    else begin ready <= 1'b1; state <= S_IDLE; end          // pos has been stable for a clock: the buffer has answered
                S_NEXT: begin                                               // after a step
                    state <= S_IDLE;
                    if (back == S_COMMAND) begin interrupt(ST_MOVED | {5'd0, phase}, 1'b0); wait_n <= THINKS; end
                    else if (pos >= len) begin
                        by_cpu <= 1'b0; phase <= STATUS;
                        interrupt((count == 24'd0 || phase == DATA_OUT ? ST_MOVED : ST_PHASE) | {5'd0, STATUS}, 1'b0);
                    end else if (fin) begin by_cpu <= 1'b0; interrupt(ST_MOVED | {5'd0, phase}, 1'b0); end
                    else if (phase == DATA_IN) state <= S_FETCH;
                    else ready <= 1'b1;
                end

                S_DISK: if (disk_done) begin                                // a sector is on its way
                    if (disk_err) begin
                        refuse(8'h03, disk_write ? 8'h0C : 8'h11);
                        phase <= STATUS; by_cpu <= 1'b0; have <= 1'b0; state <= S_IDLE;
                        interrupt(ST_PHASE | {5'd0, STATUS}, moved_dma);
                    end else begin
                        if (disk_write) lba <= lba + 32'd1; else have <= 1'b1;
                        state <= back;
                    end
                end

                // ---- DMA ----
                S_TABLE:
                    if (table_at[31:25] != 7'd0) state <= S_END;
                    else if (!mem_req) begin mem_req <= 1'b1; mem_we <= 1'b0; mem_be <= 4'hF; mem_word_addr <= table_at[26:2]; end
                    else if (mem_ack) begin mem_req <= 1'b0; at <= mem_rdata; state <= S_LENGTH; end
                S_LENGTH:
                    if (!mem_req) begin mem_req <= 1'b1; mem_we <= 1'b0; mem_be <= 4'hF; mem_word_addr <= table_at[26:2] + 25'd1; end
                    else if (mem_ack) begin mem_req <= 1'b0; more <= mem_rdata[31]; seg_len <= mem_rdata[23:0]; table_at <= table_at + 32'd8; state <= S_SEGMENT; end
                S_SEGMENT:
                    if (!seg_over) state <= phase == DATA_IN ? S_IN : S_OUT_READ;
                    else if (more && pos < len && count != 24'd0 && seg_n != 6'd63) begin seg_n <= seg_n + 6'd1; state <= S_TABLE; end
                    else state <= S_END;

                S_IN:                                                       // one clock for the buffer to answer
                    if (from_card && !have) begin back <= S_IN; state <= S_DISK; disk_req <= 1'b1; disk_write <= 1'b0; disk_lba <= lba; end
                    else state <= S_IN_BYTE;
                S_IN_BYTE: begin
                    case (at[1:0]) 2'd0: word[31:24] <= in_byte; 2'd1: word[23:16] <= in_byte; 2'd2: word[15:8] <= in_byte; 2'd3: word[7:0] <= in_byte; endcase
                    lanes[2'd3 - at[1:0]] <= 1'b1;
                    seg_len <= seg_len - 24'd1;
                    one_byte_on;
                    if (at[1:0] == 2'd3 || seg_last) state <= S_IN_WRITE;
                    else begin at <= at + 32'd1; state <= S_IN; end
                end
                S_IN_WRITE:
                    if (!mem_req) begin
                        mem_req <= in_ram; mem_we <= 1'b1; mem_be <= lanes; mem_wdata <= word; mem_word_addr <= at[26:2];
                        if (!in_ram) begin lanes <= 4'd0; at <= at + 32'd1; state <= S_SEGMENT; end
                    end else if (mem_ack) begin mem_req <= 1'b0; lanes <= 4'd0; at <= at + 32'd1; state <= S_SEGMENT; end

                S_OUT_READ:
                    if (!in_ram) begin word <= 32'd0; state <= S_OUT_BYTE; end
                    else if (!mem_req) begin mem_req <= 1'b1; mem_we <= 1'b0; mem_be <= 4'hF; mem_word_addr <= at[26:2]; end
                    else if (mem_ack) begin mem_req <= 1'b0; word <= mem_rdata; state <= S_OUT_BYTE; end
                S_OUT_BYTE: begin
                    buf_we <= 1'b1; buf_waddr <= pos[8:0];
                    case (at[1:0]) 2'd0: buf_wdata <= word[31:24]; 2'd1: buf_wdata <= word[23:16]; 2'd2: buf_wdata <= word[15:8]; 2'd3: buf_wdata <= word[7:0]; endcase
                    seg_len <= seg_len - 24'd1; at <= at + 32'd1;
                    one_byte_on;
                    fin <= sector_end;
                    state <= S_OUT_NEXT;
                end
                S_OUT_NEXT:
                    if (fin) begin fin <= 1'b0; back <= S_OUT_NEXT; state <= S_DISK; disk_req <= 1'b1; disk_write <= 1'b1; disk_lba <= lba; end
                    else state <= seg_over ? S_SEGMENT : at[1:0] == 2'd0 ? S_OUT_READ : S_OUT_BYTE;

                S_END: begin
                    state <= S_IDLE;
                    if (pos >= len) phase <= STATUS;
                    interrupt((count == 24'd0 ? ST_MOVED : ST_PHASE) | {5'd0, pos >= len ? STATUS : phase}, 1'b1);
                end
                default: state <= S_IDLE;
            endcase

            // ---- A byte by the CPU ----
            if (cpu_byte) begin
                ready <= 1'b0;
                if (phase == DATA_IN && rd_reg) begin
                    one_byte_on; fin <= single || count <= 24'd1; back <= S_NEXT; state <= S_NEXT;
                end else if (phase == DATA_OUT && wr_reg) begin
                    buf_we <= 1'b1; buf_waddr <= pos[8:0]; buf_wdata <= wdata;
                    one_byte_on; fin <= single || count <= 24'd1; back <= S_NEXT; state <= S_NEXT;
                    if (sector_end) begin state <= S_DISK; disk_req <= 1'b1; disk_write <= 1'b1; disk_lba <= lba; end
                end else if (phase == MSG_IN && rd_reg) begin
                    if (count != 24'd0) count <= count - 24'd1;
                    by_cpu <= 1'b0; interrupt(ST_MSG_PAUSED, 1'b0);
                end else if (phase == MSG_OUT && wr_reg) begin
                    if (count != 24'd0) count <= count - 24'd1;
                    if (msg_n == 3'd0 && wdata[7]) msg_lun <= wdata[2:0];
                    if (msg_n == 3'd1) msg_sync <= wdata == 8'h01;
                    if (msg_n != 3'd7) msg_n <= msg_n + 3'd1;
                    if (single || count <= 24'd1) begin
                        by_cpu <= 1'b0;
                        phase <= msg_n >= 3'd3 && msg_sync ? MSG_IN : COMMAND;
                        interrupt(ST_PHASE | {5'd0, msg_n >= 3'd3 && msg_sync ? MSG_IN : COMMAND}, 1'b0);
                    end else ready <= 1'b1;
                end else if (phase == COMMAND && wr_reg) begin
                    if (count != 24'd0) count <= count - 24'd1;
                    cdb[cdb_n] <= wdata;
                    if (cdb_n != 4'd15) cdb_n <= cdb_n + 4'd1;
                    if (single || count <= 24'd1) begin by_cpu <= 1'b0; state <= S_COMMAND; end else ready <= 1'b1;
                end else ready <= 1'b1;
            end

            // ---- Commands to the chip ----
            if (wr_reg && number == R_COMMAND) case (wdata[6:0])
                7'h00: begin                                                // reset
                    phase <= BUS_FREE; by_cpu <= 1'b0; ready <= 1'b0; armed <= 1'b0; int_pin <= 1'b0; stop <= 1'b1;
                    regs[R_CDB1] <= 8'h0D;                                  // its microcode's revision
                    interrupt(ST_RESET | {7'd0, regs[0][3]}, 1'b0);
                end
                7'h01: begin by_cpu <= 1'b0; ready <= 1'b0; armed <= 1'b0; stop <= 1'b1; end
                7'h03: if (phase == MSG_IN) begin phase <= COMMAND; interrupt(ST_PHASE | {5'd0, COMMAND}, 1'b0); end
                7'h04: begin phase <= BUS_FREE; by_cpu <= 1'b0; ready <= 1'b0; armed <= 1'b0; stop <= 1'b1; interrupt(ST_GONE, 1'b0); end
                7'h06, 7'h07: begin                                         // select
                    by_cpu <= 1'b0; ready <= 1'b0; armed <= 1'b0; msg_n <= 3'd0; msg_sync <= 1'b0; cdb_n <= 4'd0; msg_lun <= 3'd0;
                    if (regs[R_TARGET][2:0] != 3'd0) begin phase <= BUS_FREE; interrupt(ST_NOBODY, 1'b0); end
                    else begin phase <= wdata[0] ? COMMAND : MSG_OUT; interrupt(ST_PHASE | {5'd0, wdata[0] ? COMMAND : MSG_OUT}, 1'b0); end
                end
                7'h08, 7'h09: begin                                         // the disk's status, "command complete", and gone
                    by_cpu <= 1'b0; ready <= 1'b0; armed <= 1'b0; phase <= BUS_FREE;
                    regs[R_PHASE] <= 8'h60; regs[R_TLUN] <= status;
                    interrupt(ST_DONE, 1'b0);
                end
                7'h20: begin                                                // transfer
                    ready <= 1'b0; single <= wdata[7]; moved_dma <= 1'b0;
                    if (wdata[7]) count <= 24'd1;
                    if (regs[R_CONTROL][7] && !wdata[7]) begin armed <= 1'b1; by_cpu <= 1'b0; end
                    else begin
                        armed <= 1'b0;
                        if (phase == DATA_IN && pos >= len) begin by_cpu <= 1'b0; phase <= STATUS; interrupt(ST_PHASE | {5'd0, STATUS}, 1'b0); end
                        else begin by_cpu <= 1'b1; if (phase == DATA_IN) state <= S_FETCH; else ready <= 1'b1; end
                    end
                end
                default: ;
            endcase
            // Stopped in the middle: what has been asked of memory or of the card has to be waited for
            if (stop && state != S_IDLE && (state == S_DISK ? disk_done : !mem_req || mem_ack) && !disk_req) begin
                state <= S_IDLE; mem_req <= 1'b0; have <= 1'b0;
            end
        end
endmodule
