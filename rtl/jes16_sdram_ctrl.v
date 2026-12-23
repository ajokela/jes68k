// ============================================================================
// JES-16 (jes68k) — 64 MB 32-Bit SDRAM Controller (2x Winbond W9825G6KH-6)
// Geometry: 16M x 32-bit = 4 Banks x 8192 Rows (A[12:0]) x 512 Cols (A[8:0])
// Big-Endian Byte Lanes:
//   be[3] -> D[31:24] -> DQM3 (U_SDRAM1 upper byte, addr+0)
//   be[2] -> D[23:16] -> DQM2 (U_SDRAM1 lower byte, addr+1)
//   be[1] -> D[15:8]  -> DQM1 (U_SDRAM0 upper byte, addr+2)
//   be[0] -> D[7:0]   -> DQM0 (U_SDRAM0 lower byte, addr+3)
//
// Features:
//   - JEDEC 200 us power-on init -> Precharge All -> 2x Auto-Refresh -> MRS
//   - Mode Register: BL=1, Sequential, CAS Latency = 2, Single-location write
//   - Automatic 7.8 us periodic refresh (8192 rows / 64 ms)
//   - Auto-precharge (A10=1) single-word read/write for deterministic timing
// ============================================================================
`timescale 1ns/1ps

module jes16_sdram_ctrl #(
    parameter integer INIT_WAIT_CYCLES = 10000, // 200 us @ 50 MHz (override small in sim)
    parameter integer REFRESH_CYCLES   = 385,   // 7.70 us @ 50 MHz (< 7.8125 us w/ margin)
    parameter integer TRP_CYCLES       = 2,     // Precharge command period
    parameter integer TRCD_CYCLES      = 2,     // Active to Read/Write delay
    parameter integer TRFC_CYCLES      = 4,     // Auto-refresh cycle time
    parameter integer CAS_LATENCY      = 2      // CAS = 2 cycles
) (
    input  wire        clk,
    input  wire        rst_n,
    output reg         init_done,

    // 32-bit Big-Endian Request Port (from 3-Port SoC Arbiter)
    input  wire        req,
    input  wire        we,
    input  wire [23:0] word_addr,    // [23:22]=Bank, [21:9]=Row, [8:0]=Col
    input  wire [3:0]  be,           // Active-high Big-Endian byte enables
    input  wire [31:0] wdata,
    output reg  [31:0] rdata,
    output reg         ack,

    // Physical SDRAM Pins (ECP5 Banks 2 & 3 -> U_SDRAM0 + U_SDRAM1)
    output reg         sdram_cke,
    output reg         sdram_cs_n,
    output reg         sdram_ras_n,
    output reg         sdram_cas_n,
    output reg         sdram_we_n,
    output reg  [1:0]  sdram_ba,
    output reg  [12:0] sdram_a,
    output reg  [3:0]  sdram_dqm,
    input  wire [31:0] sdram_dq_i,
    output reg  [31:0] sdram_dq_o,
    output reg         sdram_dq_oe,

    // Diagnostic counter
    output reg  [15:0] refresh_cnt
);

    // JEDEC SDRAM Commands: {CS_N, RAS_N, CAS_N, WE_N}
    localparam [3:0]
        CMD_NOP   = 4'b0111,
        CMD_ACT   = 4'b0011,
        CMD_READ  = 4'b0101,
        CMD_WRITE = 4'b0100,
        CMD_PRE   = 4'b0010,
        CMD_REF   = 4'b0001,
        CMD_MRS   = 4'b0000;

    // Mode Register: A[9]=1 (single-location write), A[6:4]=010 (CAS=2), A[2:0]=000 (BL=1)
    localparam [12:0] MRS_VALUE = 13'b000_1_00_010_0_000;

    localparam [3:0]
        ST_INIT_WAIT = 4'd0,
        ST_INIT_PALL = 4'd1,
        ST_INIT_REF1 = 4'd2,
        ST_INIT_REF2 = 4'd3,
        ST_INIT_MRS  = 4'd4,
        ST_IDLE      = 4'd5,
        ST_REFRESH   = 4'd6,
        ST_ACTIVATE  = 4'd7,
        ST_READ_CMD  = 4'd8,
        ST_READ_WAIT = 4'd9,
        ST_WRITE_CMD = 4'd10,
        ST_WRITE_REC = 4'd11,
        ST_ACK       = 4'd12;

    reg [3:0]  state;
    reg [15:0] timer;
    reg [11:0] ref_timer;
    reg        ref_pending;

    // Latched request fields
    reg        lat_we;
    reg [1:0]  lat_bank;
    reg [12:0] lat_row;
    reg [8:0]  lat_col;
    reg [3:0]  lat_be;
    reg [31:0] lat_wdata;

    task issue_cmd;
        input [3:0] cmd;
        begin
            {sdram_cs_n, sdram_ras_n, sdram_cas_n, sdram_we_n} <= cmd;
        end
    endtask

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            state       <= ST_INIT_WAIT;
            timer       <= 16'd0;
            ref_timer   <= 12'd0;
            ref_pending <= 1'b0;
            init_done   <= 1'b0;
            rdata       <= 32'h0;
            ack         <= 1'b0;
            sdram_cke   <= 1'b1;
            sdram_cs_n  <= 1'b0;
            sdram_ras_n <= 1'b1;
            sdram_cas_n <= 1'b1;
            sdram_we_n  <= 1'b1;
            sdram_ba    <= 2'b00;
            sdram_a     <= 13'd0;
            sdram_dqm   <= 4'b1111;
            sdram_dq_o  <= 32'h0;
            sdram_dq_oe <= 1'b0;
            lat_we      <= 1'b0;
            lat_bank    <= 2'b00;
            lat_row     <= 13'd0;
            lat_col     <= 9'd0;
            lat_be      <= 4'h0;
            lat_wdata   <= 32'h0;
            refresh_cnt <= 16'd0;
        end else begin
            // Default NOP every cycle
            issue_cmd(CMD_NOP);
            ack         <= 1'b0;
            sdram_dq_oe <= 1'b0;

            // Periodic 7.8 us refresh request generator (active once initialized)
            if (init_done) begin
                if (ref_timer >= REFRESH_CYCLES[11:0]) begin
                    ref_timer   <= 12'd0;
                    ref_pending <= 1'b1;
                end else begin
                    ref_timer <= ref_timer + 12'd1;
                end
            end

            case (state)
                ST_INIT_WAIT: begin
                    sdram_cke <= 1'b1;
                    sdram_dqm <= 4'b1111;
                    if (timer >= INIT_WAIT_CYCLES[15:0]) begin
                        // Precharge All Banks (A10 = 1)
                        issue_cmd(CMD_PRE);
                        sdram_a <= 13'b0_0100_0000_0000;
                        timer   <= TRP_CYCLES[15:0];
                        state   <= ST_INIT_PALL;
                    end else begin
                        timer <= timer + 16'd1;
                    end
                end

                ST_INIT_PALL: begin
                    if (timer == 16'd0) begin
                        issue_cmd(CMD_REF);
                        timer <= TRFC_CYCLES[15:0];
                        state <= ST_INIT_REF1;
                    end else begin
                        timer <= timer - 16'd1;
                    end
                end

                ST_INIT_REF1: begin
                    if (timer == 16'd0) begin
                        issue_cmd(CMD_REF);
                        timer <= TRFC_CYCLES[15:0];
                        state <= ST_INIT_REF2;
                    end else begin
                        timer <= timer - 16'd1;
                    end
                end

                ST_INIT_REF2: begin
                    if (timer == 16'd0) begin
                        issue_cmd(CMD_MRS);
                        sdram_ba <= 2'b00;
                        sdram_a  <= MRS_VALUE;
                        timer    <= 16'd2; // tMRD = 2 cycles
                        state    <= ST_INIT_MRS;
                    end else begin
                        timer <= timer - 16'd1;
                    end
                end

                ST_INIT_MRS: begin
                    if (timer == 16'd0) begin
                        init_done <= 1'b1;
                        sdram_dqm <= 4'b0000;
                        state     <= ST_IDLE;
                    end else begin
                        timer <= timer - 16'd1;
                    end
                end

                ST_IDLE: begin
                    sdram_dqm <= 4'b0000;
                    if (ref_pending) begin
                        issue_cmd(CMD_REF);
                        ref_pending <= 1'b0;
                        refresh_cnt <= refresh_cnt + 16'd1;
                        timer       <= TRFC_CYCLES[15:0];
                        state       <= ST_REFRESH;
                    end else if (req) begin
                        // Latch request and issue ACTIVE command
                        lat_we    <= we;
                        lat_bank  <= word_addr[23:22];
                        lat_row   <= word_addr[21:9];
                        lat_col   <= word_addr[8:0];
                        lat_be    <= be;
                        lat_wdata <= wdata;
                        issue_cmd(CMD_ACT);
                        sdram_ba  <= word_addr[23:22];
                        sdram_a   <= word_addr[21:9];
                        timer     <= (TRCD_CYCLES > 0) ? (TRCD_CYCLES[15:0] - 16'd1) : 16'd0;
                        state     <= ST_ACTIVATE;
                    end
                end

                ST_REFRESH: begin
                    if (timer == 16'd0)
                        state <= ST_IDLE;
                    else
                        timer <= timer - 16'd1;
                end

                ST_ACTIVATE: begin
                    if (timer == 16'd0) begin
                        state <= lat_we ? ST_WRITE_CMD : ST_READ_CMD;
                    end else begin
                        timer <= timer - 16'd1;
                    end
                end

                ST_READ_CMD: begin
                    // READ with Auto-Precharge (A10 = 1), all 4 bytes unmasked.
                    // With sdram_clk = ~clk (180 deg phase shift via ODDRX1F) and JEDEC CL=2:
                    //   T=0ns  (posedge clk #0): launch CMD_READ, timer <= CAS_LATENCY (2)
                    //   T=10ns (posedge sdram_clk #0): SDRAM latches CMD_READ
                    //   T=20ns (posedge clk #1): timer 2 -> 1
                    //   T=30ns (posedge sdram_clk #1): 1st SDRAM clk after READ (DQ still Hi-Z)
                    //   T=40ns (posedge clk #2): timer 1 -> 0
                    //   T=50ns (posedge sdram_clk #2): 2nd SDRAM clk after READ -> DQ valid by T=55.4ns (tAC2=5.4ns),
                    //                                  held through T=73.0ns (T=70ns + tOH=3.0ns)
                    //   T=60ns (posedge clk #3): timer==0 -> FPGA samples DQ dead-center (+4.6ns setup / +13.0ns hold)!
                    issue_cmd(CMD_READ);
                    sdram_ba  <= lat_bank;
                    sdram_a   <= {4'b0010, lat_col};
                    sdram_dqm <= 4'b0000;
                    timer     <= CAS_LATENCY[15:0];
                    state     <= ST_READ_WAIT;
                end

                ST_READ_WAIT: begin
                    if (timer == 16'd0) begin
                        rdata <= sdram_dq_i;
                        ack   <= 1'b1;
                        state <= ST_ACK;
                    end else begin
                        timer <= timer - 16'd1;
                    end
                end

                ST_WRITE_CMD: begin
                    // WRITE with Auto-Precharge (A10 = 1) + active-high DQM = ~be
                    issue_cmd(CMD_WRITE);
                    sdram_ba    <= lat_bank;
                    sdram_a     <= {4'b0010, lat_col};
                    sdram_dqm   <= ~lat_be;
                    sdram_dq_o  <= lat_wdata;
                    sdram_dq_oe <= 1'b1;
                    timer       <= (TRP_CYCLES[15:0] + 16'd1); // tWR + tRP recovery
                    state       <= ST_WRITE_REC;
                end

                ST_WRITE_REC: begin
                    sdram_dqm <= 4'b0000;
                    if (timer == 16'd0) begin
                        ack   <= 1'b1;
                        state <= ST_ACK;
                    end else begin
                        timer <= timer - 16'd1;
                    end
                end

                ST_ACK: begin
                    // 1-cycle turnaround so arbiter drops req cleanly before next cycle
                    state <= ST_IDLE;
                end

                default: state <= ST_IDLE;
            endcase
        end
    end

endmodule
