// ============================================================================
// JES-68K: sectors of 512 bytes on the microSD card (SPI mode)
//
//   - 80 clocks, CMD0, CMD8, CMD55/ACMD41, CMD58, then CMD17 and CMD24
//   - a buffer for one sector. While no sector is on its way, it belongs to whoever uses this module: a read fills it,
//     a write sends what is in it
//   - the disk is one area of the card, and nothing outside of it can be reached: the boot menu's files are in front
//     of it, another system's disk behind it
//
// One clock of op_req with op_write and op_lba, which have to stay until op_done; it may come before the card is ready.
// For every op_req there is one op_done, together with op_err, also when somebody pulls the card out.
// Used by jes68k_virtio_blk_sd.v (Linux, NetBSD, Win311) and by the SCSI disk of the older machines.
// ============================================================================
`timescale 1ns/1ps

module jes68k_sd_spi #(
    parameter [7:0]  SD_CLK_DIV_INIT = 8'd62,       // ~400 kHz @ 50 MHz (override small in sim)
    parameter [7:0]  SD_CLK_DIV_FAST = 8'd1,        // 12.5 MHz @ 50 MHz
    parameter integer SD_RD_TIMEOUT  = 200000,      // ~128 ms @ 12.5 MHz SPI (SD spec >= 100 ms!)
    parameter integer SD_WR_TIMEOUT  = 500000,      // ~320 ms @ 12.5 MHz SPI (SD write busy spec >= 250 ms!)
    parameter integer SD_CD_DEBOUNCE = 4096         // ~82 us card-detect debounce (override small in sim)
) (
    input  wire        clk_50m,
    input  wire        rst_n,

    // The disk is this area of the card: first sector, number of sectors. Change it only while in reset
    input  wire [31:0] area_start,
    input  wire [31:0] area_secs,

    input  wire        op_req,
    input  wire        op_write,
    input  wire [31:0] op_lba,       // counted from the start of the area
    output reg         op_done,
    output reg         op_err,

    // The sector buffer; buf_rdata belongs to the address of the clock before
    input  wire        buf_we,
    input  wire [8:0]  buf_waddr,
    input  wire [7:0]  buf_wdata,
    input  wire [8:0]  buf_raddr,
    output wire [7:0]  buf_rdata,

    output reg         sd_clk,
    output reg         sd_mosi,
    input  wire        sd_miso,
    output reg         sd_cs_n,
    input  wire        sd_cd_n,

    output reg         sd_ready,
    output reg  [15:0] sectors_read_cnt,
    output reg  [15:0] sectors_written_cnt
);

    reg [7:0]  sec_ram [0:511];
    reg        sec_we;
    reg [8:0]  sec_waddr;
    reg [7:0]  sec_wdata;
    reg [8:0]  sec_raddr;
    reg [7:0]  sec_rdata;

    always @(posedge clk_50m) begin
        if (sec_we)
            sec_ram[sec_waddr] <= sec_wdata;
        sec_rdata <= sec_ram[sec_raddr];
    end

    // ------------------------------------------------------------------------
    // Low-Level SPI Byte Shifter for microSD (Mode 0: CPOL=0, CPHA=0)
    // ------------------------------------------------------------------------
    reg        spi_go;
    reg [7:0]  spi_tx_byte;
    reg [7:0]  spi_rx_byte;
    reg        spi_busy;
    reg        spi_done;
    reg [7:0]  spi_clk_div;
    reg [7:0]  spi_div_cnt;
    reg [3:0]  spi_bit_cnt;
    reg [7:0]  spi_shift_tx;
    reg [7:0]  spi_shift_rx;

    always @(posedge clk_50m or negedge rst_n) begin
        if (!rst_n) begin
            sd_clk       <= 1'b0;
            sd_mosi      <= 1'b1;
            spi_busy     <= 1'b0;
            spi_done     <= 1'b0;
            spi_div_cnt  <= 8'd0;
            spi_bit_cnt  <= 4'd0;
            spi_shift_tx <= 8'hFF;
            spi_shift_rx <= 8'hFF;
            spi_rx_byte  <= 8'hFF;
        end else begin
            spi_done <= 1'b0;
            if (!spi_busy) begin
                sd_clk <= 1'b0;
                if (spi_go) begin
                    spi_busy     <= 1'b1;
                    spi_shift_tx <= spi_tx_byte;
                    spi_shift_rx <= 8'h00;
                    spi_bit_cnt  <= 4'd0;
                    spi_div_cnt  <= 8'd0;
                    sd_mosi      <= spi_tx_byte[7];
                end
            end else begin
                if (spi_div_cnt >= spi_clk_div) begin
                    spi_div_cnt <= 8'd0;
                    if (!sd_clk) begin
                        sd_clk       <= 1'b1;
                        spi_shift_rx <= {spi_shift_rx[6:0], sd_miso};
                    end else begin
                        sd_clk <= 1'b0;
                        if (spi_bit_cnt == 4'd7) begin
                            spi_busy    <= 1'b0;
                            spi_done    <= 1'b1;
                            spi_rx_byte <= spi_shift_rx;
                            sd_mosi     <= 1'b1;
                        end else begin
                            spi_bit_cnt  <= spi_bit_cnt + 4'd1;
                            spi_shift_tx <= {spi_shift_tx[6:0], 1'b1};
                            sd_mosi      <= spi_shift_tx[6];
                        end
                    end
                end else begin
                    spi_div_cnt <= spi_div_cnt + 8'd1;
                end
            end
        end
    end

    // ------------------------------------------------------------------------
    // microSD SPI Block Engine (Init: CMD0/CMD8/ACMD41/CMD58 + CMD17 + CMD24)
    // Hardened for real silicon (RTL-C5): 2-FF/debounced sd_cd_n, N_RC & N_WR
    // 0xFF gaps, strict CMD0 R1==0x01, CMD58 SDSC/SDHC CCS detection, 128ms
    // read timeout & 320ms write-busy timeout!
    // ------------------------------------------------------------------------
    reg [1:0]  cd_sync;
    reg        sd_cd_debounced;
    reg [12:0] cd_db_cnt;
    always @(posedge clk_50m or negedge rst_n) begin
        if (!rst_n) begin
            cd_sync         <= 2'b11;
            sd_cd_debounced <= 1'b1;
            cd_db_cnt       <= 13'd0;
        end else begin
            cd_sync <= {cd_sync[0], sd_cd_n};
            if (cd_sync[1] == sd_cd_debounced) begin
                cd_db_cnt <= 13'd0;
            end else if (cd_db_cnt >= SD_CD_DEBOUNCE[12:0]) begin
                sd_cd_debounced <= cd_sync[1];
                cd_db_cnt       <= 13'd0;
            end else begin
                cd_db_cnt <= cd_db_cnt + 13'd1;
            end
        end
    end

    localparam [4:0]
        SD_RESET       = 5'd0,
        SD_INIT_DUMMY  = 5'd1,
        SD_SEND_CMD    = 5'd2,
        SD_WAIT_R1     = 5'd3,
        SD_WAIT_R7     = 5'd4,
        SD_IDLE        = 5'd5,
        SD_RD_TOKEN    = 5'd6,
        SD_RD_DATA     = 5'd7,
        SD_RD_CRC      = 5'd8,
        SD_WR_GAP      = 5'd9,
        SD_WR_TOKEN    = 5'd10,
        SD_WR_PREP     = 5'd11,
        SD_WR_DATA     = 5'd12,
        SD_WR_CRC      = 5'd13,
        SD_WR_RESP     = 5'd14,
        SD_WR_BUSY     = 5'd15,
        SD_FINISH_CS   = 5'd16,
        SD_CMD_GAP     = 5'd17,
        SD_WAIT_R3     = 5'd18;

    // Sub-step of init sequence
    localparam [2:0]
        INIT_CMD0   = 3'd0,
        INIT_CMD8   = 3'd1,
        INIT_CMD55  = 3'd2,
        INIT_ACMD41 = 3'd3,
        INIT_CMD58  = 3'd4,
        INIT_DONE   = 3'd5;

    reg [4:0]  sd_state;
    reg [2:0]  sd_init_step;
    reg [47:0] sd_cmd_buf;
    reg [3:0]  sd_cmd_idx;
    reg [18:0] sd_byte_cnt; // Up to 524,287 bytes (> 320 ms @ 12.5 MHz!)
    reg [7:0]  sd_r1;
    reg        sd_is_sdhc;  // Latched from CMD58 OCR[30] CCS bit
    reg        sd_wr_ram_wait;
    reg        want;           // somebody is waiting for a sector, not begun yet
    reg        running;        // and here it has begun

    wire        in_area    = op_lba < area_secs;     // the boot menu's files are in front of it, another system's disk behind it
    wire [31:0] card_lba   = area_start + op_lba;
    wire [31:0] sd_cmd_arg = sd_is_sdhc ? card_lba : {card_lba[22:0], 9'd0};

    reg        sd_sec_we;
    reg [8:0]  sd_sec_waddr;
    reg [7:0]  sd_sec_wdata;
    reg [8:0]  sd_sec_raddr;

    always @(*) begin
        if (sd_state != SD_IDLE) begin
            sec_we    = sd_sec_we;
            sec_waddr = sd_sec_waddr;
            sec_wdata = sd_sec_wdata;
            sec_raddr = sd_sec_raddr;
        end else begin
            sec_we    = buf_we;
            sec_waddr = buf_waddr;
            sec_wdata = buf_wdata;
            sec_raddr = buf_raddr;
        end
    end
    assign buf_rdata = sec_rdata;

    always @(posedge clk_50m or negedge rst_n) begin
        if (!rst_n) begin
            sd_state            <= SD_RESET;
            sd_init_step        <= INIT_CMD0;
            sd_cs_n             <= 1'b1;
            sd_ready            <= 1'b0;
            spi_go              <= 1'b0;
            spi_tx_byte         <= 8'hFF;
            spi_clk_div         <= SD_CLK_DIV_INIT;
            sd_cmd_buf          <= 48'h0;
            sd_cmd_idx          <= 4'd0;
            sd_byte_cnt         <= 19'd0;
            sd_r1               <= 8'hFF;
            sd_is_sdhc          <= 1'b1;
            sd_wr_ram_wait      <= 1'b0;
            op_done             <= 1'b0;
            op_err              <= 1'b0;
            want                <= 1'b0;
            running             <= 1'b0;
            sd_sec_we           <= 1'b0;
            sd_sec_waddr        <= 9'd0;
            sd_sec_wdata        <= 8'h00;
            sd_sec_raddr        <= 9'd0;
            sectors_read_cnt    <= 16'd0;
            sectors_written_cnt <= 16'd0;
        end else begin
            spi_go     <= 1'b0;
            op_done    <= 1'b0;
            sd_sec_we  <= 1'b0;
            if (op_req) want <= 1'b1;

            if (sd_cd_debounced) begin
                // Card removed -> cleanly drop ready and re-init when reinserted
                sd_ready     <= 1'b0;
                sd_cs_n      <= 1'b1;
                sd_state     <= SD_RESET;
                sd_init_step <= INIT_CMD0;
                if (op_req || want || running) begin        // also when it is pulled out in the middle of a sector
                    op_done <= 1'b1;
                    op_err  <= 1'b1;
                    want    <= 1'b0;
                    running <= 1'b0;
                end
            end else begin
                case (sd_state)
                    SD_RESET: begin
                        sd_cs_n      <= 1'b1;
                        sd_ready     <= 1'b0;
                        sd_is_sdhc   <= 1'b1;
                        spi_clk_div  <= SD_CLK_DIV_INIT;
                        sd_init_step <= INIT_CMD0;
                        sd_byte_cnt  <= 19'd0;
                        sd_state     <= SD_INIT_DUMMY;
                    end

                    SD_INIT_DUMMY: begin
                        // 10 bytes (80 clocks) with CS_N = 1 to enter SPI mode
                        if (!spi_busy && !spi_go) begin
                            if (sd_byte_cnt == 19'd10) begin
                                sd_cs_n    <= 1'b0;
                                sd_cmd_buf <= 48'h40_00000000_95; // CMD0
                                sd_cmd_idx <= 4'd0;
                                sd_state   <= SD_SEND_CMD;
                            end else begin
                                spi_tx_byte <= 8'hFF;
                                spi_go      <= 1'b1;
                                sd_byte_cnt <= sd_byte_cnt + 19'd1;
                            end
                        end
                    end

                    SD_CMD_GAP: begin
                        // Mandatory >= 1 byte (8 clocks) N_RC dummy 0xFF between SPI commands!
                        if (spi_done) begin
                            sd_cmd_idx <= 4'd0;
                            sd_state   <= SD_SEND_CMD;
                        end else if (!spi_busy && !spi_go) begin
                            spi_tx_byte <= 8'hFF;
                            spi_go      <= 1'b1;
                        end
                    end

                    SD_SEND_CMD: begin
                        if (!spi_busy && !spi_go) begin
                            if (sd_cmd_idx == 4'd6) begin
                                sd_byte_cnt <= 19'd0;
                                sd_state    <= SD_WAIT_R1;
                            end else begin
                                case (sd_cmd_idx)
                                    4'd0: spi_tx_byte <= sd_cmd_buf[47:40];
                                    4'd1: spi_tx_byte <= sd_cmd_buf[39:32];
                                    4'd2: spi_tx_byte <= sd_cmd_buf[31:24];
                                    4'd3: spi_tx_byte <= sd_cmd_buf[23:16];
                                    4'd4: spi_tx_byte <= sd_cmd_buf[15:8];
                                    default: spi_tx_byte <= sd_cmd_buf[7:0];
                                endcase
                                spi_go     <= 1'b1;
                                sd_cmd_idx <= sd_cmd_idx + 4'd1;
                            end
                        end
                    end

                    SD_WAIT_R1: begin
                        if (spi_done) begin
                            if (spi_rx_byte[7] == 1'b0) begin
                                sd_r1 <= spi_rx_byte;
                                if (sd_init_step != INIT_DONE) begin
                                    case (sd_init_step)
                                        INIT_CMD0: begin
                                            if (spi_rx_byte == 8'h01) begin
                                                sd_init_step <= INIT_CMD8;
                                                sd_cmd_buf   <= 48'h48_000001AA_87; // CMD8
                                                sd_state     <= SD_CMD_GAP;
                                            end else begin
                                                sd_state <= SD_RESET;
                                            end
                                        end
                                        INIT_CMD8: begin
                                            sd_byte_cnt <= 19'd0;
                                            if (spi_rx_byte[2]) begin
                                                // Illegal CMD8 -> SD v1.x card: skip R7, jump to CMD55/ACMD41
                                                sd_is_sdhc   <= 1'b0;
                                                sd_init_step <= INIT_CMD55;
                                                sd_cmd_buf   <= 48'h77_00000000_65;
                                                sd_state     <= SD_CMD_GAP;
                                            end else begin
                                                sd_state <= SD_WAIT_R7;
                                            end
                                        end
                                        INIT_CMD55: begin
                                            sd_init_step <= INIT_ACMD41;
                                            sd_cmd_buf   <= 48'h69_40000000_77; // ACMD41 (HCS=1)
                                            sd_state     <= SD_CMD_GAP;
                                        end
                                        INIT_ACMD41: begin
                                            if (spi_rx_byte == 8'h00) begin
                                                // Query OCR via CMD58 to check CCS bit (SDSC vs SDHC/SDXC)
                                                sd_init_step <= INIT_CMD58;
                                                sd_cmd_buf   <= 48'h7A_00000000_FD; // CMD58 READ_OCR
                                                sd_state     <= SD_CMD_GAP;
                                            end else begin
                                                sd_init_step <= INIT_CMD55;
                                                sd_cmd_buf   <= 48'h77_00000000_65; // CMD55
                                                sd_state     <= SD_CMD_GAP;
                                            end
                                        end
                                        INIT_CMD58: begin
                                            sd_byte_cnt <= 19'd0;
                                            sd_state    <= SD_WAIT_R3;
                                        end
                                        default: sd_state <= SD_IDLE;
                                    endcase
                                end else begin
                                    // Operational CMD17 (Read) or CMD24 (Write)
                                    if (spi_rx_byte != 8'h00) begin
                                        op_err <= 1'b1;
                                        sd_state  <= SD_FINISH_CS;
                                    end else if (!op_write) begin
                                        sd_byte_cnt <= 19'd0;
                                        sd_state    <= SD_RD_TOKEN;
                                    end else begin
                                        sd_byte_cnt <= 19'd0;
                                        sd_state    <= SD_WR_GAP; // Mandatory N_WR >= 1 byte 0xFF before 0xFE!
                                    end
                                end
                            end else if (sd_byte_cnt >= 19'd64) begin
                                // Timeout waiting for R1
                                if (sd_init_step != INIT_DONE) begin
                                    sd_state <= SD_RESET;
                                end else begin
                                    op_err <= 1'b1;
                                    sd_state  <= SD_FINISH_CS;
                                end
                            end else begin
                                spi_tx_byte <= 8'hFF;
                                spi_go      <= 1'b1;
                                sd_byte_cnt <= sd_byte_cnt + 19'd1;
                            end
                        end else if (!spi_busy && !spi_go) begin
                            spi_tx_byte <= 8'hFF;
                            spi_go      <= 1'b1;
                            sd_byte_cnt <= sd_byte_cnt + 19'd1;
                        end
                    end

                    SD_WAIT_R7: begin
                        // Drain 4 trailing R7 bytes after CMD8
                        if (spi_done) begin
                            if (sd_byte_cnt == 19'd4) begin
                                sd_init_step <= INIT_CMD55;
                                sd_cmd_buf   <= 48'h77_00000000_65; // CMD55
                                sd_state     <= SD_CMD_GAP;
                            end
                        end else if (!spi_busy && !spi_go) begin
                            spi_tx_byte <= 8'hFF;
                            spi_go      <= 1'b1;
                            sd_byte_cnt <= sd_byte_cnt + 19'd1;
                        end
                    end

                    SD_WAIT_R3: begin
                        // Drain 4 trailing OCR bytes after CMD58; byte 1 bit 6 = OCR[30] CCS (1=SDHC/SDXC)
                        if (spi_done) begin
                            if (sd_byte_cnt == 19'd1)
                                sd_is_sdhc <= spi_rx_byte[6];
                            if (sd_byte_cnt == 19'd4) begin
                                sd_init_step <= INIT_DONE;
                                sd_ready     <= 1'b1;
                                spi_clk_div  <= SD_CLK_DIV_FAST;
                                sd_cs_n      <= 1'b1;
                                sd_state     <= SD_IDLE;
                            end
                        end else if (!spi_busy && !spi_go) begin
                            spi_tx_byte <= 8'hFF;
                            spi_go      <= 1'b1;
                            sd_byte_cnt <= sd_byte_cnt + 19'd1;
                        end
                    end

                    SD_IDLE: begin
                        sd_cs_n   <= 1'b1;
                        op_err    <= 1'b0;
                        if (op_req || want) want <= 1'b0;
                        if ((op_req || want) && !in_area) begin
                            op_done <= 1'b1;
                            op_err  <= 1'b1;
                        end else if (op_req || want) begin
                            running    <= 1'b1;
                            sd_cs_n    <= 1'b0;
                            sd_cmd_idx <= 4'd0;
                            if (!op_write)
                                sd_cmd_buf <= {8'h51, sd_cmd_arg, 8'hFF}; // CMD17 Read Single Block
                            else
                                sd_cmd_buf <= {8'h58, sd_cmd_arg, 8'hFF}; // CMD24 Write Single Block
                            sd_state <= SD_SEND_CMD;
                        end
                    end

                    // --- CMD17 Read 512 Bytes into sec_ram ---
                    SD_RD_TOKEN: begin
                        if (spi_done) begin
                            if (spi_rx_byte == 8'hFE) begin
                                sd_byte_cnt <= 19'd0;
                                sd_state    <= SD_RD_DATA;
                            end else if (sd_byte_cnt >= SD_RD_TIMEOUT[18:0]) begin
                                op_err <= 1'b1;
                                sd_state  <= SD_FINISH_CS;
                            end
                        end else if (!spi_busy && !spi_go) begin
                            spi_tx_byte <= 8'hFF;
                            spi_go      <= 1'b1;
                            sd_byte_cnt <= sd_byte_cnt + 19'd1;
                        end
                    end

                    SD_RD_DATA: begin
                        if (spi_done) begin
                            sd_sec_we    <= 1'b1;
                            sd_sec_waddr <= sd_byte_cnt[8:0];
                            sd_sec_wdata <= spi_rx_byte;
                            if (sd_byte_cnt == 19'd511) begin
                                sd_byte_cnt <= 19'd0;
                                sd_state    <= SD_RD_CRC;
                            end else begin
                                sd_byte_cnt <= sd_byte_cnt + 19'd1;
                            end
                        end else if (!spi_busy && !spi_go) begin
                            spi_tx_byte <= 8'hFF;
                            spi_go      <= 1'b1;
                        end
                    end

                    SD_RD_CRC: begin
                        if (spi_done) begin
                            if (sd_byte_cnt == 19'd2) begin
                                sectors_read_cnt <= sectors_read_cnt + 16'd1;
                                sd_state         <= SD_FINISH_CS;
                            end
                        end else if (!spi_busy && !spi_go) begin
                            spi_tx_byte <= 8'hFF;
                            spi_go      <= 1'b1;
                            sd_byte_cnt <= sd_byte_cnt + 19'd1;
                        end
                    end

                    // --- CMD24 Write 512 Bytes from sec_ram ---
                    SD_WR_GAP: begin
                        // Mandatory >= 1 dummy 0xFF byte (N_WR) between CMD24 R1 and 0xFE Data Token!
                        if (spi_done) begin
                            sd_state <= SD_WR_TOKEN;
                        end else if (!spi_busy && !spi_go) begin
                            spi_tx_byte <= 8'hFF;
                            spi_go      <= 1'b1;
                        end
                    end

                    SD_WR_TOKEN: begin
                        if (spi_done) begin
                            sd_byte_cnt    <= 19'd0;
                            sd_sec_raddr   <= 9'd0;
                            sd_wr_ram_wait <= 1'b1;
                            sd_state       <= SD_WR_PREP;
                        end else if (!spi_busy && !spi_go) begin
                            spi_tx_byte <= 8'hFE; // Data Start Token
                            spi_go      <= 1'b1;
                        end
                    end

                    SD_WR_PREP: begin
                        // 1-cycle synchronous read latency for sec_ram
                        if (sd_wr_ram_wait) begin
                            sd_wr_ram_wait <= 1'b0;
                        end else begin
                            spi_tx_byte <= sec_rdata;
                            spi_go      <= 1'b1;
                            sd_state    <= SD_WR_DATA;
                        end
                    end

                    SD_WR_DATA: begin
                        if (spi_done) begin
                            if (sd_byte_cnt == 19'd511) begin
                                sd_byte_cnt <= 19'd0;
                                sd_state    <= SD_WR_CRC;
                            end else begin
                                sd_byte_cnt    <= sd_byte_cnt + 19'd1;
                                sd_sec_raddr   <= sd_byte_cnt[8:0] + 9'd1;
                                sd_wr_ram_wait <= 1'b1;
                                sd_state       <= SD_WR_PREP;
                            end
                        end
                    end

                    SD_WR_CRC: begin
                        if (spi_done) begin
                            if (sd_byte_cnt == 19'd2) begin
                                sd_state <= SD_WR_RESP;
                            end
                        end else if (!spi_busy && !spi_go) begin
                            spi_tx_byte <= 8'hFF;
                            spi_go      <= 1'b1;
                            sd_byte_cnt <= sd_byte_cnt + 19'd1;
                        end
                    end

                    SD_WR_RESP: begin
                        if (spi_done) begin
                            if ((spi_rx_byte & 8'h1F) != 8'h05)
                                op_err <= 1'b1;
                            sd_byte_cnt <= 19'd0;
                            sd_state    <= SD_WR_BUSY;
                        end else if (!spi_busy && !spi_go) begin
                            spi_tx_byte <= 8'hFF;
                            spi_go      <= 1'b1;
                        end
                    end

                    SD_WR_BUSY: begin
                        if (spi_done) begin
                            if (spi_rx_byte == 8'hFF) begin
                                if (!op_err)
                                    sectors_written_cnt <= sectors_written_cnt + 16'd1;
                                sd_state <= SD_FINISH_CS;
                            end else if (sd_byte_cnt >= SD_WR_TIMEOUT[18:0]) begin
                                op_err <= 1'b1;
                                sd_state  <= SD_FINISH_CS;
                            end
                        end else if (!spi_busy && !spi_go) begin
                            spi_tx_byte <= 8'hFF;
                            spi_go      <= 1'b1;
                            sd_byte_cnt <= sd_byte_cnt + 19'd1;
                        end
                    end

                    SD_FINISH_CS: begin
                        // Release CS_N and send 1 trailing 0xFF byte per SD spec
                        sd_cs_n <= 1'b1;
                        if (spi_done) begin
                            op_done  <= 1'b1;
                            running  <= 1'b0;
                            sd_state <= SD_IDLE;
                        end else if (!spi_busy && !spi_go) begin
                            spi_tx_byte <= 8'hFF;
                            spi_go      <= 1'b1;
                        end
                    end

                    default: sd_state <= SD_RESET;
                endcase
            end
        end
    end

endmodule
