// ============================================================================
// JES-16 (jes68k) — Unit Testbench for 128 MB 32-Bit SDRAM Controller
//                   + NetBSD/virt68k ld(4) VirtIO-MMIO Block / microSD Engine
// ============================================================================
`timescale 1ns/1ps

module tb_jes16_sdram_blk;
    reg clk = 1'b0;
    reg rst_n = 1'b0;
    always #10 clk = ~clk; // 50 MHz

    integer errors = 0;
    task fail;
        input [799:0] msg;
        begin
            $display("  [FAIL] %0s", msg);
            errors = errors + 1;
        end
    endtask

    // ========================================================================
    // PART 1: 128 MB 32-bit SDRAM Controller + Behavioral AS4C32M16SB-7TCN Model
    // ========================================================================
    wire        sdram_init_done;
    reg         s_req  = 1'b0;
    reg         s_we   = 1'b0;
    reg  [24:0] s_addr = 25'h0;
    reg  [3:0]  s_be   = 4'hF;
    reg  [31:0] s_wdata = 32'h0;
    wire [31:0] s_rdata;
    wire        s_ack;

    wire        sdram_cke, sdram_cs_n, sdram_ras_n, sdram_cas_n, sdram_we_n;
    wire [1:0]  sdram_ba;
    wire [12:0] sdram_a;
    wire [3:0]  sdram_dqm;
    reg  [31:0] sdram_dq_i = 32'h0;
    wire [31:0] sdram_dq_o;
    wire        sdram_dq_oe;
    wire [15:0] refresh_cnt;

    jes16_sdram_ctrl #(
        .INIT_WAIT_CYCLES(12),
        .REFRESH_CYCLES(120),
        .TRP_CYCLES(2),
        .TRCD_CYCLES(2),
        .TRFC_CYCLES(4),
        .CAS_LATENCY(2)
    ) dut_sdram (
        .clk(clk), .rst_n(rst_n), .init_done(sdram_init_done),
        .req(s_req), .we(s_we), .burst(1'b0), .word_addr(s_addr), .be(s_be),
        .wdata(s_wdata), .rdata(s_rdata), .ack(s_ack), .rvalid(),
        .sdram_cke(sdram_cke), .sdram_cs_n(sdram_cs_n), .sdram_ras_n(sdram_ras_n),
        .sdram_cas_n(sdram_cas_n), .sdram_we_n(sdram_we_n), .sdram_ba(sdram_ba),
        .sdram_a(sdram_a), .sdram_dqm(sdram_dqm),
        .sdram_dq_i(sdram_dq_i), .sdram_dq_o(sdram_dq_o), .sdram_dq_oe(sdram_dq_oe),
        .refresh_cnt(refresh_cnt)
    );

    // Behavioral 2x AS4C32M16SB-7TCN clocked on REAL 180-deg board clock (sdram_clk = ~clk)
    // with realistic tAC = 5.4 ns DQ output delay (Red-Team RTL-C1 real-silicon verification!)
    wire sdram_clk = ~clk;
    reg [12:0] open_row [0:3];
    reg        bank_open [0:3];
    reg [31:0] dram_mem [0:4095]; // Keyed by {bank[1:0], row[3:0], col[5:0]}
    reg [31:0] cas_pipe1 = 32'h0;
    reg [31:0] cas_pipe2 = 32'h0;
    reg        cas_valid1 = 1'b0;
    reg        cas_valid2 = 1'b0;
    reg        mrs_seen = 1'b0;
    reg [12:0] mrs_latched = 13'd0;

    wire [3:0] sdram_cmd = {sdram_cs_n, sdram_ras_n, sdram_cas_n, sdram_we_n};
    wire [11:0] dram_idx = {sdram_ba, open_row[sdram_ba][3:0], sdram_a[5:0]};

    integer di;
    always @(posedge sdram_clk) begin
        // True JEDEC CAS=2 (AS4C32M16SB / IS42S16320F / W9825G6KH) pipeline on inverted sdram_clk:
        //   T=10ns (sdram_clk #0): CMD_READ sampled -> cas_pipe1 / cas_valid1
        //   T=30ns (sdram_clk #1): shift -> cas_pipe2 / cas_valid2 (DQ still Hi-Z at T=40ns!)
        //   T=50ns (sdram_clk #2): drive DQ valid at T=50ns + 5.4ns tAC2 = 55.4ns
        //   T=60ns (clk #3):       controller samples DQ (+4.6ns setup / +13.0ns hold)
        //   T=70ns (sdram_clk #3): release DQ to Hi-Z after 3.0ns tOH = 73.0ns
        if (cas_valid2)
            sdram_dq_i <= #5.4 cas_pipe2;
        else
            sdram_dq_i <= #3.0 32'hZZZZ_ZZZZ;

        cas_pipe2  <= cas_pipe1;
        cas_valid2 <= cas_valid1;
        cas_pipe1  <= 32'h0;
        cas_valid1 <= 1'b0;

        if (sdram_cke) begin
            case (sdram_cmd)
                4'b0000: begin // MRS
                    mrs_seen    <= 1'b1;
                    mrs_latched <= sdram_a;
                end
                4'b0010: begin // PRECHARGE
                    if (sdram_a[10]) begin
                        bank_open[0] <= 1'b0; bank_open[1] <= 1'b0;
                        bank_open[2] <= 1'b0; bank_open[3] <= 1'b0;
                    end else begin
                        bank_open[sdram_ba] <= 1'b0;
                    end
                end
                4'b0011: begin // ACTIVATE
                    open_row[sdram_ba]  <= sdram_a;
                    bank_open[sdram_ba] <= 1'b1;
                end
                4'b0100: begin // WRITE
                    if (!bank_open[sdram_ba]) fail("SDRAM WRITE to closed bank!");
                    if (!sdram_dqm[3]) dram_mem[dram_idx][31:24] <= sdram_dq_o[31:24];
                    if (!sdram_dqm[2]) dram_mem[dram_idx][23:16] <= sdram_dq_o[23:16];
                    if (!sdram_dqm[1]) dram_mem[dram_idx][15:8]  <= sdram_dq_o[15:8];
                    if (!sdram_dqm[0]) dram_mem[dram_idx][7:0]   <= sdram_dq_o[7:0];
                    if (sdram_a[10]) bank_open[sdram_ba] <= 1'b0; // Auto-Precharge
                end
                4'b0101: begin // READ
                    if (!bank_open[sdram_ba]) fail("SDRAM READ from closed bank!");
                    cas_pipe1  <= dram_mem[dram_idx];
                    cas_valid1 <= 1'b1;
                    if (sdram_a[10]) bank_open[sdram_ba] <= 1'b0; // Auto-Precharge
                end
                default: ;
            endcase
        end
    end

    task sdram_wr;
        input [24:0] addr;
        input [3:0]  be;
        input [31:0] data;
        begin
            @(posedge clk);
            s_req <= 1'b1; s_we <= 1'b1; s_addr <= addr; s_be <= be; s_wdata <= data;
            @(posedge clk); #1;
            while (!s_ack) begin @(posedge clk); #1; end
            s_req <= 1'b0;
            @(posedge clk); #1;
        end
    endtask

    task sdram_rd;
        input  [24:0] addr;
        output [31:0] data;
        begin
            @(posedge clk);
            s_req <= 1'b1; s_we <= 1'b0; s_addr <= addr; s_be <= 4'hF;
            @(posedge clk); #1;
            while (!s_ack) begin @(posedge clk); #1; end
            data = s_rdata;
            s_req <= 1'b0;
            @(posedge clk); #1;
        end
    endtask

    // ========================================================================
    // PART 2: NetBSD/virt68k ld(4) VirtIO-MMIO Block + Virtual microSD Card
    // ========================================================================
    reg         b_cs    = 1'b0;
    reg         b_we    = 1'b0;
    reg  [8:0]  b_addr  = 9'h0;
    reg  [31:0] b_wdata = 32'h0;
    wire [31:0] b_rdata;
    wire        b_irq;

    wire        bdma_req, bdma_we;
    wire [24:0] bdma_addr;
    wire [3:0]  bdma_be;
    wire [31:0] bdma_wdata;
    reg  [31:0] bdma_rdata = 32'h0;
    reg         bdma_ack   = 1'b0;

    wire        sd_clk, sd_mosi, sd_cs_n;
    reg         sd_miso = 1'b1;
    reg         sd_cd_n = 1'b0; // Card inserted
    wire        sd_ready;
    wire [15:0] sec_rd_cnt, sec_wr_cnt;
    reg  [31:0] area_start = 32'd0;
    reg  [31:0] area_secs  = 32'd62914560;

    jes16_virtio_blk_sd #(
        .MMIO_LE_SWAP(1'b1),
        .SD_CLK_DIV_INIT(8'd1),
        .SD_CLK_DIV_FAST(8'd1),
        .SD_CD_DEBOUNCE(4)
    ) dut_blk (
        .clk_50m(clk), .rst_n(rst_n), .area_start(area_start), .area_secs(area_secs),
        .reg_cs(b_cs), .reg_we(b_we), .reg_addr(b_addr), .reg_be(4'hF),
        .reg_wdata(b_wdata), .reg_rdata(b_rdata), .irq_out(b_irq),
        .dma_req(bdma_req), .dma_we(bdma_we), .dma_word_addr(bdma_addr),
        .dma_be(bdma_be), .dma_wdata(bdma_wdata), .dma_rdata(bdma_rdata), .dma_ack(bdma_ack),
        .sd_clk(sd_clk), .sd_mosi(sd_mosi), .sd_miso(sd_miso), .sd_cs_n(sd_cs_n), .sd_cd_n(sd_cd_n),
        .sd_ready(sd_ready), .sectors_read_cnt(sec_rd_cnt), .sectors_written_cnt(sec_wr_cnt)
    );

    // 16 KB Big-Endian SDRAM model for VirtIO-blk DMA
    reg [31:0] blk_ram [0:4095];
    always @(posedge clk) begin
        bdma_ack <= 1'b0;
        if (bdma_req && !bdma_ack) begin
            if (bdma_addr[24:12] !== 13'h1400) fail("disk DMA left the buffers above 64 MB");
            if (bdma_we) begin
                if (bdma_be[3]) blk_ram[bdma_addr[11:0]][31:24] <= bdma_wdata[31:24];
                if (bdma_be[2]) blk_ram[bdma_addr[11:0]][23:16] <= bdma_wdata[23:16];
                if (bdma_be[1]) blk_ram[bdma_addr[11:0]][15:8]  <= bdma_wdata[15:8];
                if (bdma_be[0]) blk_ram[bdma_addr[11:0]][7:0]   <= bdma_wdata[7:0];
            end else begin
                bdma_rdata <= blk_ram[bdma_addr[11:0]];
            end
            bdma_ack <= 1'b1;
        end
    end

    // Behavioral SDHC SPI microSD Card Model (4 sectors x 512 bytes = 2 KB)
    reg [7:0]  sd_storage [0:2047];
    reg [7:0]  card_rx_sh = 8'hFF;
    reg [7:0]  card_tx_sh = 8'hFF;
    reg [2:0]  card_bit   = 3'd0;
    reg [2:0]  card_cmd_i = 3'd0;
    reg [47:0] card_cmd   = 48'h0;
    reg [3:0]  card_st    = 4'd0;
    reg [9:0]  card_bcnt  = 10'd0;
    reg [31:0] card_lba   = 32'd0;
    reg [7:0]  card_resp_q [0:7];
    reg [2:0]  card_resp_n = 3'd0;
    reg [2:0]  card_resp_i = 3'd0;
    reg [4:0]  card_lat_cnt = 5'd0; // Realistic multi-byte flash read latency & write busy wait!

    localparam [3:0]
        CS_CMD     = 4'd0,
        CS_RESP    = 4'd1,
        CS_RD_TOK  = 4'd2,
        CS_RD_DATA = 4'd3,
        CS_RD_CRC  = 4'd4,
        CS_WR_TOK  = 4'd5,
        CS_WR_DATA = 4'd6,
        CS_WR_CRC  = 4'd7,
        CS_WR_ACK  = 4'd8;

    // Sector of every CMD17 and CMD24 that reaches the card
    reg  [31:0] last_rd = 32'hFFFF_FFFF, last_wr = 32'hFFFF_FFFF;
    always @(posedge sd_clk) if (!sd_cs_n && card_st == CS_CMD && card_bit == 3'd7 && card_cmd_i == 3'd5) begin
        if (card_cmd[39:32] == 8'h51) last_rd <= card_cmd[31:0];
        if (card_cmd[39:32] == 8'h58) last_wr <= card_cmd[31:0];
    end

    reg [7:0] rx_b;
    always @(posedge sd_clk or posedge sd_cs_n) begin
        if (sd_cs_n) begin
            card_bit   <= 3'd0;
            card_cmd_i <= 3'd0;
            card_st    <= CS_CMD;
            card_tx_sh <= 8'hFF;
            sd_miso    <= 1'b1;
        end else begin
            card_rx_sh <= {card_rx_sh[6:0], sd_mosi};
            if (card_bit == 3'd7) begin
                rx_b = {card_rx_sh[6:0], sd_mosi};
                card_bit <= 3'd0;
                case (card_st)
                    CS_CMD: begin
                        if (card_cmd_i == 3'd0 && rx_b[7:6] != 2'b01) begin
                            card_tx_sh <= 8'hFF;
                        end else begin
                            card_cmd <= {card_cmd[39:0], rx_b};
                            if (card_cmd_i == 3'd5) begin
                                card_cmd_i <= 3'd0;
                                card_lba   <= {card_cmd[31:0]};
                                case (card_cmd[39:32])
                                    8'h40: begin // CMD0
                                        card_resp_q[0] <= 8'h01; card_resp_n <= 3'd1; card_resp_i <= 3'd0;
                                        card_tx_sh <= 8'h01; card_st <= CS_RESP;
                                    end
                                    8'h48: begin // CMD8 -> R1 + 4 bytes R7
                                        card_resp_q[0] <= 8'h01; card_resp_q[1] <= 8'h00;
                                        card_resp_q[2] <= 8'h00; card_resp_q[3] <= 8'h01;
                                        card_resp_q[4] <= 8'hAA; card_resp_n <= 3'd5; card_resp_i <= 3'd0;
                                        card_tx_sh <= 8'h01; card_st <= CS_RESP;
                                    end
                                    8'h77: begin // CMD55
                                        card_resp_q[0] <= 8'h01; card_resp_n <= 3'd1; card_resp_i <= 3'd0;
                                        card_tx_sh <= 8'h01; card_st <= CS_RESP;
                                    end
                                    8'h69: begin // ACMD41 -> Ready!
                                        card_resp_q[0] <= 8'h00; card_resp_n <= 3'd1; card_resp_i <= 3'd0;
                                        card_tx_sh <= 8'h00; card_st <= CS_RESP;
                                    end
                                    8'h7A: begin // CMD58 READ_OCR -> R1=0x00 + OCR=0xC0FF8000 (CCS=1 SDHC!)
                                        card_resp_q[0] <= 8'h00; card_resp_q[1] <= 8'hC0;
                                        card_resp_q[2] <= 8'hFF; card_resp_q[3] <= 8'h80;
                                        card_resp_q[4] <= 8'h00; card_resp_n <= 3'd5; card_resp_i <= 3'd0;
                                        card_tx_sh <= 8'h00; card_st <= CS_RESP;
                                    end
                                    8'h51: begin // CMD17 Read Single Block (+ realistic 10-byte flash access delay!)
                                        card_tx_sh <= 8'h00; card_lat_cnt <= 5'd10; card_st <= CS_RD_TOK;
                                    end
                                    8'h58: begin // CMD24 Write Single Block
                                        card_tx_sh <= 8'h00; card_st <= CS_WR_TOK;
                                    end
                                    default: card_tx_sh <= 8'h04;
                                endcase
                            end else begin
                                card_cmd_i <= card_cmd_i + 3'd1;
                                card_tx_sh <= 8'hFF;
                            end
                        end
                    end

                    CS_RESP: begin
                        if (card_resp_i + 3'd1 >= card_resp_n) begin
                            card_tx_sh <= 8'hFF;
                            card_st    <= CS_CMD;
                        end else begin
                            card_resp_i <= card_resp_i + 3'd1;
                            card_tx_sh  <= card_resp_q[card_resp_i + 3'd1];
                        end
                    end

                    CS_RD_TOK: begin
                        if (card_lat_cnt > 5'd0) begin
                            card_lat_cnt <= card_lat_cnt - 5'd1;
                            card_tx_sh   <= 8'hFF; // Realistic SD card read latency wait bytes
                        end else begin
                            card_tx_sh <= 8'hFE; // Data Start Token
                            card_bcnt  <= 10'd0;
                            card_st    <= CS_RD_DATA;
                        end
                    end

                    CS_RD_DATA: begin
                        card_tx_sh <= sd_storage[{card_lba[1:0], card_bcnt[8:0]}];
                        if (card_bcnt == 10'd511) begin
                            card_bcnt <= 10'd0;
                            card_st   <= CS_RD_CRC;
                        end else begin
                            card_bcnt <= card_bcnt + 10'd1;
                        end
                    end

                    CS_RD_CRC: begin
                        card_tx_sh <= 8'hFF;
                        if (card_bcnt == 10'd1)
                            card_st <= CS_CMD;
                        else
                            card_bcnt <= card_bcnt + 10'd1;
                    end

                    CS_WR_TOK: begin
                        card_tx_sh <= 8'hFF;
                        if (rx_b == 8'hFE) begin
                            card_bcnt <= 10'd0;
                            card_st   <= CS_WR_DATA;
                        end
                    end

                    CS_WR_DATA: begin
                        sd_storage[{card_lba[1:0], card_bcnt[8:0]}] <= rx_b;
                        card_tx_sh <= 8'hFF;
                        if (card_bcnt == 10'd511) begin
                            card_bcnt <= 10'd0;
                            card_st   <= CS_WR_CRC;
                        end else begin
                            card_bcnt <= card_bcnt + 10'd1;
                        end
                    end

                    CS_WR_CRC: begin
                        if (card_bcnt == 10'd1) begin
                            card_tx_sh   <= 8'h05; // Data Accepted Token
                            card_lat_cnt <= 5'd10; // Realistic 10-byte flash programming busy (0x00)
                            card_st      <= CS_WR_ACK;
                        end else begin
                            card_bcnt  <= card_bcnt + 10'd1;
                            card_tx_sh <= 8'hFF;
                        end
                    end

                    CS_WR_ACK: begin
                        if (card_lat_cnt > 5'd0) begin
                            card_lat_cnt <= card_lat_cnt - 5'd1;
                            card_tx_sh   <= 8'h00; // Busy programming flash
                        end else begin
                            card_tx_sh <= 8'hFF; // Programming complete!
                            card_st    <= CS_CMD;
                        end
                    end
                endcase
            end else begin
                card_bit <= card_bit + 3'd1;
            end
        end
    end

    // Drive MISO on falling edge of sd_clk (SPI Mode 0)
    always @(negedge sd_clk or posedge sd_cs_n) begin
        if (sd_cs_n)
            sd_miso <= 1'b1;
        else
            sd_miso <= card_tx_sh[7 - card_bit];
    end

    // Helper functions for VirtIO-blk test
    function [31:0] bswap32;
        input [31:0] v;
        begin bswap32 = {v[7:0], v[15:8], v[23:16], v[31:24]}; end
    endfunction

    task blk_wr_le32;
        input [8:0]  off;
        input [31:0] val;
        begin
            @(posedge clk);
            b_cs <= 1'b1; b_we <= 1'b1; b_addr <= off; b_wdata <= bswap32(val);
            @(posedge clk);
            b_cs <= 1'b0; b_we <= 1'b0;
            @(posedge clk); #1;
        end
    endtask

    task blk_rd_le32;
        input  [8:0]  off;
        output [31:0] val;
        begin
            @(posedge clk);
            b_cs <= 1'b1; b_we <= 1'b0; b_addr <= off;
            #1;
            val = bswap32(b_rdata);
            @(posedge clk);
            b_cs <= 1'b0;
            @(posedge clk); #1;
        end
    endtask

    task ram_put_b;
        input [31:0] a;
        input [7:0]  v;
        begin
            case (a[1:0])
                2'd0: blk_ram[a[13:2]][31:24] = v;
                2'd1: blk_ram[a[13:2]][23:16] = v;
                2'd2: blk_ram[a[13:2]][15:8]  = v;
                2'd3: blk_ram[a[13:2]][7:0]   = v;
            endcase
        end
    endtask

    function [7:0] ram_get_b;
        input [31:0] a;
        begin
            case (a[1:0])
                2'd0: ram_get_b = blk_ram[a[13:2]][31:24];
                2'd1: ram_get_b = blk_ram[a[13:2]][23:16];
                2'd2: ram_get_b = blk_ram[a[13:2]][15:8];
                2'd3: ram_get_b = blk_ram[a[13:2]][7:0];
            endcase
        end
    endfunction

    task ram_put_le16; input [31:0] a; input [15:0] v; begin ram_put_b(a, v[7:0]); ram_put_b(a+1, v[15:8]); end endtask
    task ram_put_le32; input [31:0] a; input [31:0] v; begin ram_put_b(a, v[7:0]); ram_put_b(a+1, v[15:8]); ram_put_b(a+2, v[23:16]); ram_put_b(a+3, v[31:24]); end endtask
    function [15:0] ram_get_le16; input [31:0] a; begin ram_get_le16 = {ram_get_b(a+1), ram_get_b(a)}; end endfunction

    task put_desc;
        input [31:0] base; input [15:0] idx; input [31:0] addr; input [31:0] len; input [15:0] flg; input [15:0] nxt;
        reg [31:0] p;
        begin
            p = base + ({16'd0, idx} << 4);
            ram_put_le32(p+0, addr); ram_put_le32(p+4, 32'd0); ram_put_le32(p+8, len);
            ram_put_le16(p+12, flg); ram_put_le16(p+14, nxt);
        end
    endtask

    reg [31:0] rv;
    integer i, t;

    localparam [31:0] Q_DESC  = 32'h0500_0100;
    localparam [31:0] Q_AVAIL = 32'h0500_0200;
    localparam [31:0] Q_USED  = 32'h0500_0300;
    localparam [31:0] REQ_HDR = 32'h0500_0400;
    localparam [31:0] DATA_WR = 32'h0500_1000;
    localparam [31:0] DATA_RD = 32'h0500_1800;
    localparam [31:0] REQ_ST  = 32'h0500_0480;

    // One request with one buffer; n = requests so far
    task area_request;
        input [31:0] kind; input [31:0] lba; input [31:0] buffer; input [31:0] len; input [15:0] n;
        begin
            ram_put_b(REQ_ST, 8'hFF);
            ram_put_le32(REQ_HDR + 0, kind); ram_put_le32(REQ_HDR + 8, lba); ram_put_le32(REQ_HDR + 12, 32'd0);
            put_desc(Q_DESC, 16'd0, REQ_HDR, 32'd16, 16'h0001, 16'd1);
            put_desc(Q_DESC, 16'd1, buffer,  len,    kind == 32'd0 ? 16'h0003 : 16'h0001, 16'd2);
            put_desc(Q_DESC, 16'd2, REQ_ST,  32'd1,  16'h0002, 16'd0);
            ram_put_le16(Q_AVAIL + 32'd4 + {15'd0, n[2:0] , 1'b0}, 16'd0);
            ram_put_le16(Q_AVAIL + 2, n + 16'd1);
            blk_wr_le32(9'h050, 32'd0);
            t = 0;
            while (ram_get_le16(Q_USED + 2) != n + 16'd1 && t < 60000) begin @(posedge clk); t = t + 1; end
            if (t >= 60000) fail("the disk does not answer");
            repeat (2) @(posedge clk); #1;
            blk_wr_le32(9'h064, 32'd1);
        end
    endtask

    initial begin
        for (di = 0; di < 4096; di = di + 1) begin
            dram_mem[di] = 32'h0;
            blk_ram[di]  = 32'h0;
        end
        for (di = 0; di < 4; di = di + 1) begin
            open_row[di]  = 13'd0;
            bank_open[di] = 1'b0;
        end
        for (di = 0; di < 2048; di = di + 1)
            sd_storage[di] = 8'h00;

        rst_n = 1'b0;
        repeat (5) @(posedge clk);
        rst_n = 1'b1;

        // --------------------------------------------------------------------
        // TEST 1: 128 MB 32-Bit SDRAM Init, Multi-Bank RW, Byte Mask & Refresh
        // --------------------------------------------------------------------
        t = 0;
        while (!sdram_init_done && t < 200) begin @(posedge clk); t = t + 1; end
        if (!sdram_init_done || !mrs_seen || mrs_latched !== 13'b000_1_00_010_0_000)
            fail("SDRAM JEDEC init / MRS failed");

        // Write & read across all 4 banks + verify Big-Endian byte masks (DQM[3:0])
        sdram_wr(25'h000_0205, 4'b1111, 32'h1122_3344); // Bank 0
        sdram_wr(25'h080_0407, 4'b1111, 32'h5566_7788); // Bank 1
        sdram_wr(25'h100_0609, 4'b1111, 32'h99AA_BBCC); // Bank 2
        sdram_wr(25'h180_080B, 4'b1111, 32'hDEAD_BEEF); // Bank 3
        // Partial byte/word updates using Big-Endian DQM masks
        sdram_wr(25'h000_0205, 4'b1000, 32'hAA00_0000); // Byte 0 only
        sdram_wr(25'h000_0205, 4'b0011, 32'h0000_CAFE); // Lower word only
        sdram_rd(25'h000_0205, rv); if (rv !== 32'hAA22_CAFE) fail("SDRAM Bank 0 DQM masked read mismatch");
        sdram_rd(25'h080_0407, rv); if (rv !== 32'h5566_7788) fail("SDRAM Bank 1 read mismatch");
        sdram_rd(25'h100_0609, rv); if (rv !== 32'h99AA_BBCC) fail("SDRAM Bank 2 read mismatch");
        sdram_rd(25'h180_080B, rv); if (rv !== 32'hDEAD_BEEF) fail("SDRAM Bank 3 read mismatch");

        // Verify periodic Auto-Refresh fires cleanly
        repeat (140) @(posedge clk);
        if (refresh_cnt == 16'd0) fail("SDRAM periodic auto-refresh did not trigger");
        $display("  [PASS] 128 MB 32-bit SDRAM JEDEC init, 4-bank R/W, Big-Endian DQM & auto-refresh");

        // --------------------------------------------------------------------
        // TEST 2: microSD SPI Card Init (CMD0 -> CMD8 -> ACMD41) + VirtIO Probe
        // --------------------------------------------------------------------
        t = 0;
        while (!sd_ready && t < 5000) begin @(posedge clk); t = t + 1; end
        if (!sd_ready) fail("microSD SPI init FSM (CMD0->CMD8->ACMD41) timed out");

        blk_rd_le32(9'h000, rv); if (rv !== 32'h7472_6976) fail("virtio-blk magic mismatch");
        blk_rd_le32(9'h008, rv); if (rv !== 32'h0000_0002) fail("virtio-blk DeviceID != 2");
        blk_rd_le32(9'h114, rv); if (rv !== 32'd512)       fail("virtio-blk blk_size != 512");

        // Initialize VirtIO-MMIO Queue 0
        blk_wr_le32(9'h070, 32'h00);
        blk_wr_le32(9'h070, 32'h0B);
        blk_wr_le32(9'h030, 32'd0);
        blk_wr_le32(9'h038, 32'd8);
        blk_wr_le32(9'h080, Q_DESC);
        blk_wr_le32(9'h090, Q_AVAIL);
        blk_wr_le32(9'h0A0, Q_USED);
        blk_wr_le32(9'h044, 32'd1);
        blk_wr_le32(9'h070, 32'h0F); // DRIVER_OK
        $display("  [PASS] microSD SDHC SPI init (CMD0/CMD8/ACMD41) & VirtIO-MMIO ld(4) probe");

        // --------------------------------------------------------------------
        // TEST 3: Multi-Sector (2x 512B = 1024B) WRITE (CMD24) -> READ (CMD17)
        // --------------------------------------------------------------------
        for (i = 0; i < 1024; i = i + 1) begin
            ram_put_b(DATA_WR + i, (i[7:0] ^ (i[9:2] + 8'h3C)));
            ram_put_b(DATA_RD + i, 8'hEE);
        end
        ram_put_b(REQ_ST, 8'hFF);

        // Request 0: VIRTIO_BLK_T_OUT (Write 2 sectors starting at LBA = 1)
        ram_put_le32(REQ_HDR + 0,  32'd1); // T_OUT
        ram_put_le32(REQ_HDR + 4,  32'd0);
        ram_put_le32(REQ_HDR + 8,  32'd1); // LBA = 1 (writes LBA 1 & LBA 2)
        ram_put_le32(REQ_HDR + 12, 32'd0);
        put_desc(Q_DESC, 16'd0, REQ_HDR, 32'd16,   16'h0001, 16'd1); // NEXT
        put_desc(Q_DESC, 16'd1, DATA_WR, 32'd1024, 16'h0001, 16'd2); // NEXT
        put_desc(Q_DESC, 16'd2, REQ_ST,  32'd1,    16'h0002, 16'd0); // WRITE
        ram_put_le16(Q_AVAIL + 4, 16'd0);
        ram_put_le16(Q_AVAIL + 2, 16'd1);
        blk_wr_le32(9'h050, 32'd0); // Kick Q0

        t = 0;
        while (ram_get_le16(Q_USED + 2) != 16'd1 && t < 60000) begin @(posedge clk); t = t + 1; end
        repeat (2) @(posedge clk); #1;
        if (ram_get_le16(Q_USED + 2) !== 16'd1 || ram_get_b(REQ_ST) !== 8'h00 || !b_irq || sec_wr_cnt !== 16'd2) begin
            $display("  [DBG] WR used_idx=%0d req_st=0x%02x irq=%0d wr_cnt=%0d bdma_st=%0d sd_st=%0d card_st=%0d",
                     ram_get_le16(Q_USED + 2), ram_get_b(REQ_ST), b_irq, sec_wr_cnt,
                     dut_blk.bdma_state, dut_blk.u_sd.sd_state, card_st);
            fail("virtio-blk 2-sector CMD24 microSD write failed");
        end
        blk_wr_le32(9'h064, 32'd1); // ACK IRQ

        // Request 1: VIRTIO_BLK_T_IN (Read 2 sectors back from LBA = 1 -> DATA_RD)
        ram_put_b(REQ_ST, 8'hFF);
        ram_put_le32(REQ_HDR + 0, 32'd0); // T_IN
        ram_put_le32(REQ_HDR + 8, 32'd1); // LBA = 1
        put_desc(Q_DESC, 16'd3, REQ_HDR, 32'd16,   16'h0001, 16'd4); // NEXT
        put_desc(Q_DESC, 16'd4, DATA_RD, 32'd1024, 16'h0003, 16'd5); // NEXT|WRITE
        put_desc(Q_DESC, 16'd5, REQ_ST,  32'd1,    16'h0002, 16'd0); // WRITE
        ram_put_le16(Q_AVAIL + 6, 16'd3);
        ram_put_le16(Q_AVAIL + 2, 16'd2);
        blk_wr_le32(9'h050, 32'd0); // Kick Q0

        t = 0;
        while (ram_get_le16(Q_USED + 2) != 16'd2 && t < 60000) begin @(posedge clk); t = t + 1; end
        repeat (2) @(posedge clk); #1;
        if (ram_get_le16(Q_USED + 2) !== 16'd2 || ram_get_b(REQ_ST) !== 8'h00 || !b_irq || sec_rd_cnt !== 16'd2) begin
            $display("  [DBG] RD used_idx=%0d req_st=0x%02x irq=%0d rd_cnt=%0d bdma_st=%0d sd_st=%0d card_st=%0d",
                     ram_get_le16(Q_USED + 2), ram_get_b(REQ_ST), b_irq, sec_rd_cnt,
                     dut_blk.bdma_state, dut_blk.u_sd.sd_state, card_st);
            fail("virtio-blk 2-sector CMD17 microSD read failed");
        end

        for (i = 0; i < 1024; i = i + 1)
            if (ram_get_b(DATA_RD + i) !== (i[7:0] ^ (i[9:2] + 8'h3C)))
                fail("virtio-blk 1024B readback byte mismatch");
        if (errors == 0)
            $display("  [PASS] NetBSD ld(4) 2-sector (1024B) CMD24 write -> CMD17 read byte-exact verified");

        // --------------------------------------------------------------------
        // TEST 4: Mid-Sector Scatter-Gather (256B + 256B split across 2 descs!)
        //         + VIRTIO_BLK_T_GET_ID ("JES68K-SD0")
        // --------------------------------------------------------------------
        blk_wr_le32(9'h064, 32'd1); // ACK previous IRQ
        for (i = 0; i < 512; i = i + 1) begin
            ram_put_b(DATA_WR + i, (i[7:0] + 8'h55) ^ 8'hA3);
            ram_put_b(DATA_RD + i, 8'hCC);
        end
        ram_put_b(REQ_ST, 8'hFF);
        ram_put_le32(REQ_HDR + 0, 32'd1); // T_OUT
        ram_put_le32(REQ_HDR + 8, 32'd3); // LBA = 3
        put_desc(Q_DESC, 16'd0, REQ_HDR,       32'd16,  16'h0001, 16'd1);
        put_desc(Q_DESC, 16'd1, DATA_WR,       32'd256, 16'h0001, 16'd2); // First half of sector
        put_desc(Q_DESC, 16'd2, DATA_WR + 256, 32'd256, 16'h0001, 16'd3); // Second half of sector!
        put_desc(Q_DESC, 16'd3, REQ_ST,        32'd1,   16'h0002, 16'd0);
        ram_put_le16(Q_AVAIL + 8, 16'd0);
        ram_put_le16(Q_AVAIL + 2, 16'd3);
        blk_wr_le32(9'h050, 32'd0);
        t = 0;
        while (ram_get_le16(Q_USED + 2) != 16'd3 && t < 60000) begin @(posedge clk); t = t + 1; end
        if (ram_get_le16(Q_USED + 2) !== 16'd3 || ram_get_b(REQ_ST) !== 8'h00)
            fail("Mid-sector 256B+256B scatter-gather WRITE failed");
        blk_wr_le32(9'h064, 32'd1);

        // Read LBA 3 back across TWO 256B descriptors!
        ram_put_b(REQ_ST, 8'hFF);
        ram_put_le32(REQ_HDR + 0, 32'd0); // T_IN
        ram_put_le32(REQ_HDR + 8, 32'd3); // LBA = 3
        put_desc(Q_DESC, 16'd0, REQ_HDR,       32'd16,  16'h0001, 16'd1);
        put_desc(Q_DESC, 16'd1, DATA_RD,       32'd256, 16'h0003, 16'd2);
        put_desc(Q_DESC, 16'd2, DATA_RD + 256, 32'd256, 16'h0003, 16'd3);
        put_desc(Q_DESC, 16'd3, REQ_ST,        32'd1,   16'h0002, 16'd0);
        ram_put_le16(Q_AVAIL + 10, 16'd0);
        ram_put_le16(Q_AVAIL + 2,  16'd4);
        blk_wr_le32(9'h050, 32'd0);
        t = 0;
        while (ram_get_le16(Q_USED + 2) != 16'd4 && t < 60000) begin @(posedge clk); t = t + 1; end
        if (ram_get_le16(Q_USED + 2) !== 16'd4 || ram_get_b(REQ_ST) !== 8'h00)
            fail("Mid-sector 256B+256B scatter-gather READ failed");
        for (i = 0; i < 512; i = i + 1)
            if (ram_get_b(DATA_RD + i) !== ((i[7:0] + 8'h55) ^ 8'hA3))
                fail("Mid-sector 256B+256B scatter-gather payload mismatch");
        blk_wr_le32(9'h064, 32'd1);

        // VIRTIO_BLK_T_GET_ID (type = 8) -> returns "JES68K-SD0"
        ram_put_b(REQ_ST, 8'hFF);
        ram_put_le32(REQ_HDR + 0, 32'd8); // T_GET_ID
        put_desc(Q_DESC, 16'd0, REQ_HDR, 32'd16, 16'h0001, 16'd1);
        put_desc(Q_DESC, 16'd1, DATA_RD, 32'd20, 16'h0003, 16'd2);
        put_desc(Q_DESC, 16'd2, REQ_ST,  32'd1,  16'h0002, 16'd0);
        ram_put_le16(Q_AVAIL + 12, 16'd0);
        ram_put_le16(Q_AVAIL + 2,  16'd5);
        blk_wr_le32(9'h050, 32'd0);
        t = 0;
        while (ram_get_le16(Q_USED + 2) != 16'd5 && t < 20000) begin @(posedge clk); t = t + 1; end
        if (ram_get_b(REQ_ST) !== 8'h00 || ram_get_b(DATA_RD + 0) !== "J" || ram_get_b(DATA_RD + 5) !== "K" ||
            ram_get_b(DATA_RD + 9) !== "0" || ram_get_b(DATA_RD + 10) !== 8'h00)
            fail("VIRTIO_BLK_T_GET_ID failed");
        else if (errors == 0)
            $display("  [PASS] Mid-sector 256B+256B scatter-gather + CMD58 OCR + flash latency + GET_ID verified");

        // --------------------------------------------------------------------
        // TEST 5: The system sees only its own area of the card, not the boot menu's files in front of it
        // --------------------------------------------------------------------
        blk_wr_le32(9'h064, 32'd1);
        area_start = 32'd131072; area_secs = 32'd4;
        blk_rd_le32(9'h100, rv); if (rv !== 32'd4) fail("the disk's size is not that of its area");
        blk_rd_le32(9'h104, rv); if (rv !== 32'd0) fail("the upper half of the disk's size is not 0");
        for (i = 0; i < 1024; i = i + 1) ram_put_b(DATA_WR + i, i[7:0] ^ 8'h77);
        area_request(32'd1, 32'd1, DATA_WR, 32'd512, 16'd5);        // write sector 1
        if (ram_get_b(REQ_ST) !== 8'h00 || last_wr !== 32'd131073) begin $display("  [DBG] sector %0d", last_wr); fail("a write went to the wrong place on the card"); end
        area_request(32'd0, 32'd3, DATA_RD, 32'd512, 16'd6);        // read the last one
        if (ram_get_b(REQ_ST) !== 8'h00 || last_rd !== 32'd131075) begin $display("  [DBG] sector %0d", last_rd); fail("a read went to the wrong place on the card"); end
        last_rd = 32'hFFFF_FFFF; last_wr = 32'hFFFF_FFFF;
        area_request(32'd0, 32'd4, DATA_RD, 32'd512, 16'd7);        // behind its end
        if (ram_get_b(REQ_ST) !== 8'h01 || last_rd !== 32'hFFFF_FFFF) fail("a read behind the area's end was not refused");
        area_request(32'd1, 32'hFFFE_0000, DATA_WR, 32'd512, 16'd8); // start + this = sector 0, the card's partition table
        if (ram_get_b(REQ_ST) !== 8'h01 || last_wr !== 32'hFFFF_FFFF) fail("a write that wraps around to the partition table was not refused");
        area_request(32'd1, 32'd3, DATA_WR, 32'd1024, 16'd9);       // begins inside, ends outside
        if (ram_get_b(REQ_ST) !== 8'h01 || last_wr !== 32'd131075) fail("a write over the area's end was not refused at its second sector");
        area_request(32'd0, 32'd1, DATA_RD, 32'd512, 16'd10);       // goes on working after that
        if (ram_get_b(REQ_ST) !== 8'h00 || last_rd !== 32'd131073) fail("the disk does not work any more after a refused request");
        if (errors == 0) $display("  [PASS] The disk is an area of the card: its size, its place, and nothing outside of it");

        // --------------------------------------------------------------------
        // TEST 6: The driver resets the disk while a sector is on its way. What it asks for next must be what it gets
        // --------------------------------------------------------------------
        area_start = 32'd0; area_secs = 32'd62914560;
        for (i = 0; i < 2048; i = i + 1) sd_storage[i] = i[7:0] ^ {i[10:9], 6'h15};
        ram_put_le32(REQ_HDR + 0, 32'd0); ram_put_le32(REQ_HDR + 8, 32'd1);
        put_desc(Q_DESC, 16'd1, DATA_RD, 32'd512, 16'h0003, 16'd2);
        ram_put_le16(Q_AVAIL + 32'd4 + 32'd6, 16'd0); ram_put_le16(Q_AVAIL + 2, 16'd12);
        blk_wr_le32(9'h050, 32'd0);
        t = 0;
        while (card_st != CS_RD_DATA && t < 60000) begin @(posedge clk); t = t + 1; end
        if (t >= 60000) fail("the read before the reset does not begin");
        repeat (300) @(posedge clk); #1;
        blk_wr_le32(9'h070, 32'h00);
        ram_put_le16(Q_USED + 2, 16'd0); ram_put_le16(Q_AVAIL + 2, 16'd0);
        for (i = 0; i < 512; i = i + 1) ram_put_b(DATA_RD + i, 8'hEE);
        blk_wr_le32(9'h070, 32'h0B); blk_wr_le32(9'h030, 32'd0); blk_wr_le32(9'h038, 32'd8);
        blk_wr_le32(9'h080, Q_DESC); blk_wr_le32(9'h090, Q_AVAIL); blk_wr_le32(9'h0A0, Q_USED);
        blk_wr_le32(9'h044, 32'd1); blk_wr_le32(9'h070, 32'h0F);
        area_request(32'd0, 32'd2, DATA_RD, 32'd512, 16'd0);
        rv = 32'd0;
        for (i = 0; i < 512; i = i + 1) if (ram_get_b(DATA_RD + i) !== (i[7:0] ^ 8'h95)) rv = rv + 1;
        if (ram_get_b(REQ_ST) !== 8'h00 || rv != 0) begin $display("  [DBG] %0d bytes, status %02x", rv, ram_get_b(REQ_ST)); fail("after a reset in the middle of a sector, the next request gets the wrong one"); end
        if (errors == 0) $display("  [PASS] A reset in the middle of a sector does not mix up the requests");

        if (errors == 0) begin
            $display("ALL JES-16 128MB SDRAM & VIRTIO-BLK MICROSD TESTS PASSED!");
            $finish;
        end else begin
            $display("FAILED with %0d error(s)", errors);
            $fatal(1);
        end
    end
endmodule
