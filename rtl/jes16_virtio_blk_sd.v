// ============================================================================
// JES-16 (jes68k) — NetBSD/virt68k ld(4) VirtIO-MMIO v2 Block Device + microSD
// Implements OASIS VirtIO 1.2 Modern MMIO Block Transport (0xFF01_0000):
//   - DeviceID = 2 (VIRTIO_ID_BLOCK), Features = BLK_SIZE | VERSION_1
//   - virtio_blk_config (0x100..0x117): 64-bit sector capacity + 512B blk_size
//   - Split-Virtqueue DMA engine (Q0 = requestq) handling 3+ descriptor chains:
//       * Desc 0: 16-byte struct virtio_blk_req (type, reserved, LBA sector)
//       * Desc 1..N-1: 512-byte-multiple data buffers (READ=T_IN / WRITE=T_OUT)
//       * Final Desc: 1-byte status (0=OK, 1=IOERR, 2=UNSUPP)
//   - The microSD card itself (Hirose DM3AT, Bank 3) is in jes16_sd_spi.v
// ============================================================================
`timescale 1ns/1ps

module jes16_virtio_blk_sd #(
    parameter        MMIO_LE_SWAP    = 1'b1,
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

    // Register Bus from MC68030 Bridge (512-byte aperture @ 0xFF01_0000)
    input  wire        reg_cs,
    input  wire        reg_we,
    input  wire [8:0]  reg_addr,
    input  wire [3:0]  reg_be,
    input  wire [31:0] reg_wdata,
    output reg  [31:0] reg_rdata,
    output wire        irq_out,

    // 32-bit Big-Endian SDRAM Master DMA Port
    output reg         dma_req,
    output reg         dma_we,
    output reg  [24:0] dma_word_addr,
    output reg  [3:0]  dma_be,
    output reg  [31:0] dma_wdata,
    input  wire [31:0] dma_rdata,
    input  wire        dma_ack,

    // Physical Hirose DM3AT microSD Pins (ECP5 Bank 3, SPI mode over SD pins)
    output wire        sd_clk,      // SD_CLK
    output wire        sd_mosi,     // SD_CMD
    input  wire        sd_miso,     // SD_D0
    output wire        sd_cs_n,     // SD_D3
    input  wire        sd_cd_n,     // Active-low Card Detect

    // Status & diagnostics
    output wire        sd_ready,
    output wire [15:0] sectors_read_cnt,
    output wire [15:0] sectors_written_cnt
);

    // ------------------------------------------------------------------------
    // VirtIO-MMIO v2 Constants & Endian Helpers
    // ------------------------------------------------------------------------
    localparam [31:0] VIRTIO_MAGIC    = 32'h7472_6976; // "virt"
    localparam [31:0] VIRTIO_VERSION  = 32'h0000_0002;
    localparam [31:0] VIRTIO_DEV_BLK  = 32'h0000_0002; // Block device
    localparam [31:0] VIRTIO_VENDOR   = 32'h4A45_5316; // "JES16"
    localparam [31:0] FEAT_LO         = 32'h0000_0244; // VIRTIO_BLK_F_SEG_MAX | BLK_SIZE | FLUSH
    localparam [31:0] FEAT_HI         = 32'h0000_0001; // VIRTIO_F_VERSION_1 (bit 32)
    localparam [15:0] QUEUE_MAX_SIZE  = 16'd64;

    localparam [31:0] VBLK_T_IN       = 32'd0;
    localparam [31:0] VBLK_T_OUT      = 32'd1;
    localparam [31:0] VBLK_T_FLUSH    = 32'd4;
    localparam [31:0] VBLK_T_GET_ID   = 32'd8;
    localparam [7:0]  VBLK_S_OK       = 8'd0;
    localparam [7:0]  VBLK_S_IOERR    = 8'd1;
    localparam [7:0]  VBLK_S_UNSUPP   = 8'd2;

    function [31:0] bswap32;
        input [31:0] v;
        begin
            bswap32 = {v[7:0], v[15:8], v[23:16], v[31:24]};
        end
    endfunction

    function [31:0] mmio_in32;
        input [31:0] raw;
        begin
            mmio_in32 = MMIO_LE_SWAP ? bswap32(raw) : raw;
        end
    endfunction

    function [31:0] mmio_out32;
        input [31:0] host_val;
        begin
            mmio_out32 = MMIO_LE_SWAP ? bswap32(host_val) : host_val;
        end
    endfunction

    function [15:0] le16_from_be_word;
        input [31:0] w;
        input        lo_half;
        begin
            le16_from_be_word = lo_half ? {w[7:0], w[15:8]} : {w[23:16], w[31:24]};
        end
    endfunction

    function [7:0] byte_from_be_word;
        input [31:0] w;
        input [1:0]  boff;
        begin
            case (boff)
                2'd0: byte_from_be_word = w[31:24];
                2'd1: byte_from_be_word = w[23:16];
                2'd2: byte_from_be_word = w[15:8];
                2'd3: byte_from_be_word = w[7:0];
            endcase
        end
    endfunction

    // ------------------------------------------------------------------------
    // VirtIO-MMIO v2 Control & Single-Queue (Q0) Registers
    // ------------------------------------------------------------------------
    reg        dev_feat_sel;
    reg        drv_feat_sel;
    reg [31:0] drv_feat_lo;
    reg [31:0] drv_feat_hi;
    reg [31:0] queue_sel;
    reg [7:0]  dev_status;
    reg [1:0]  irq_status;

    reg [15:0] q_num;
    reg        q_ready;
    reg [31:0] q_desc_lo;
    reg [31:0] q_avail_lo;
    reg [31:0] q_used_lo;
    reg [15:0] q_last_avail;
    reg [15:0] q_used_idx;
    // RTL-C6: Race-free generation counter prevents lost QueueNotify kicks on empty-ring check!
    reg [1:0]  q_kick_gen, q_checked_gen, q_poll_gen;

    wire       sel_valid = (queue_sel == 32'd0);
    wire       driver_ok = dev_status[2];
    wire [31:0] wval     = mmio_in32(reg_wdata);

    assign irq_out = (irq_status != 2'b00);

    // Combinational MMIO Read Mux
    reg [31:0] ctrl_rd;
    always @(*) begin
        ctrl_rd = 32'h0000_0000;
        if (reg_addr[8] == 1'b0) begin
            case (reg_addr[7:2])
                6'h00: ctrl_rd = VIRTIO_MAGIC;
                6'h01: ctrl_rd = VIRTIO_VERSION;
                6'h02: ctrl_rd = VIRTIO_DEV_BLK;
                6'h03: ctrl_rd = VIRTIO_VENDOR;
                6'h04: ctrl_rd = dev_feat_sel ? FEAT_HI : FEAT_LO;
                6'h0D: ctrl_rd = sel_valid ? {16'h0, QUEUE_MAX_SIZE} : 32'h0;
                6'h11: ctrl_rd = sel_valid ? {31'h0, q_ready} : 32'h0;
                6'h18: ctrl_rd = {30'h0, irq_status};
                6'h1C: ctrl_rd = {24'h0, dev_status};
                default: ctrl_rd = 32'h0000_0000;
            endcase
            reg_rdata = mmio_out32(ctrl_rd);
        end else begin
            // 0x100..0x117: struct virtio_blk_config (LE fields in byte-address order)
            case (reg_addr[7:2])
                6'h00: reg_rdata = bswap32(area_secs);     // capacity_lo @ 0x100
                6'h01: reg_rdata = 32'd0;                  // capacity_hi @ 0x104
                6'h03: reg_rdata = bswap32(32'd32);               // seg_max     @ 0x10C
                6'h05: reg_rdata = bswap32(32'd512);              // blk_size    @ 0x114
                default: reg_rdata = 32'h0000_0000;
            endcase
        end
    end

    // ------------------------------------------------------------------------
    // The microSD card: jes16_sd_spi.v
    // ------------------------------------------------------------------------
    reg         sd_op_req, sd_op_write;
    reg  [31:0] sd_op_lba;
    wire        sd_op_done, sd_op_err;
    reg         dma_sec_we;
    reg  [8:0]  dma_sec_waddr, dma_sec_raddr;
    reg  [7:0]  dma_sec_wdata;
    wire [7:0]  sec_rdata;

    // A reset by the driver doesn't stop the sector that is on its way. Its end must not be taken for the next one's
    reg         sd_busy;
    always @(posedge clk_50m or negedge rst_n)
        if (!rst_n)          sd_busy <= 1'b0;
        else if (sd_op_req)  sd_busy <= 1'b1;
        else if (sd_op_done) sd_busy <= 1'b0;

    jes16_sd_spi #(
        .SD_CLK_DIV_INIT(SD_CLK_DIV_INIT), .SD_CLK_DIV_FAST(SD_CLK_DIV_FAST), .SD_RD_TIMEOUT(SD_RD_TIMEOUT), .SD_WR_TIMEOUT(SD_WR_TIMEOUT), .SD_CD_DEBOUNCE(SD_CD_DEBOUNCE)
    ) u_sd (
        .clk_50m(clk_50m), .rst_n(rst_n), .area_start(area_start), .area_secs(area_secs),
        .op_req(sd_op_req), .op_write(sd_op_write), .op_lba(sd_op_lba), .op_done(sd_op_done), .op_err(sd_op_err),
        .buf_we(dma_sec_we), .buf_waddr(dma_sec_waddr), .buf_wdata(dma_sec_wdata), .buf_raddr(dma_sec_raddr), .buf_rdata(sec_rdata),
        .sd_clk(sd_clk), .sd_mosi(sd_mosi), .sd_miso(sd_miso), .sd_cs_n(sd_cs_n), .sd_cd_n(sd_cd_n),
        .sd_ready(sd_ready), .sectors_read_cnt(sectors_read_cnt), .sectors_written_cnt(sectors_written_cnt)
    );

    // ------------------------------------------------------------------------
    // VirtIO-MMIO Split-Virtqueue Block DMA FSM
    // ------------------------------------------------------------------------
    localparam [4:0]
        BDMA_IDLE       = 5'd0,
        BDMA_AVAIL_IDX  = 5'd1,
        BDMA_AVAIL_RING = 5'd2,
        BDMA_DESC_ADDR  = 5'd3,
        BDMA_DESC_LEN   = 5'd4,
        BDMA_DESC_FLAGS = 5'd5,
        // Read 16-byte struct virtio_blk_req (type @ +0, sector_lo @ +8)
        BDMA_HDR_TYPE   = 5'd6,
        BDMA_HDR_SEC_LO = 5'd7,
        // Data phase (512B sector chunks across descriptor chain)
        BDMA_SD_READ    = 5'd8,
        BDMA_RD_PREP    = 5'd9,
        BDMA_RD_WRITE_B = 5'd10,
        BDMA_WR_READ_B  = 5'd11,
        BDMA_SD_WRITE   = 5'd12,
        // Write 1-byte status into final descriptor
        BDMA_STATUS_WR  = 5'd13,
        // Update used.ring & used.idx
        BDMA_USED_ID    = 5'd14,
        BDMA_USED_LEN   = 5'd15,
        BDMA_USED_IDX   = 5'd16,
        BDMA_GET_ID_WR  = 5'd17;

    // Track which part of a virtio_blk chain we are fetching a descriptor for
    localparam [1:0]
        PHASE_HDR    = 2'd0,
        PHASE_DATA   = 2'd1,
        PHASE_STATUS = 2'd2; // Walks NEXT until NEXT==0 so multi-desc errors ALWAYS hit final status desc!

    reg [4:0]  bdma_state;
    reg [1:0]  chain_phase;
    reg        sec_loaded;      // 1 = sec_ram holds current req_lba (supports mid-sector scatter-gather!)
    reg [9:0]  sec_off;         // 0..511 byte offset inside current 512B sector
    reg [7:0]  id_byte;
    always @(*) begin
        case (sec_off[4:0])
            5'd0:  id_byte = 8'h4A; // 'J'
            5'd1:  id_byte = 8'h45; // 'E'
            5'd2:  id_byte = 8'h53; // 'S'
            5'd3:  id_byte = 8'h36; // '6'
            5'd4:  id_byte = 8'h38; // '8'
            5'd5:  id_byte = 8'h4B; // 'K'
            5'd6:  id_byte = 8'h2D; // '-'
            5'd7:  id_byte = 8'h53; // 'S'
            5'd8:  id_byte = 8'h44; // 'D'
            5'd9:  id_byte = 8'h30; // '0'
            default: id_byte = 8'h00;
        endcase
    end
    reg [15:0] head_idx;
    reg [15:0] desc_idx;
    reg [31:0] buf_addr;
    reg [31:0] buf_rem;
    reg [15:0] desc_flags;
    reg [15:0] desc_next;
    reg [1:0]  pending_half;

    reg [31:0] req_type;
    reg [31:0] req_lba;
    reg [7:0]  req_status;
    reg [31:0] used_written_len;
    reg        sec_ram_wait;

    wire [15:0] q_mask        = (q_num != 16'd0) ? (q_num - 16'd1) : 16'd0;
    wire [15:0] avail_slot    = q_last_avail & q_mask;
    wire [15:0] used_slot     = q_used_idx & q_mask;
    wire [31:0] avail_idx_a   = q_avail_lo + 32'd2;
    wire [31:0] avail_ent_a   = q_avail_lo + 32'd4 + {15'd0, avail_slot, 1'b0};
    wire [31:0] desc_base_a   = q_desc_lo  + {12'd0, desc_idx, 4'b0000};
    wire [31:0] desc_len_a    = desc_base_a + 32'd8;
    wire [31:0] desc_flg_a    = desc_base_a + 32'd12;
    wire [31:0] next_desc_a   = q_desc_lo  + {12'd0, desc_next, 4'b0000};
    wire [31:0] used_ent_a    = q_used_lo  + 32'd4 + {13'd0, used_slot, 3'b000};
    wire [31:0] used_len_a    = used_ent_a + 32'd4;
    wire [31:0] used_idx_a    = q_used_lo  + 32'd2;
    wire [31:0] hdr_sec_lo_a  = buf_addr + 32'd8;
    wire [31:0] next_buf_a    = buf_addr + 32'd1;
    wire [15:0] next_used_idx = q_used_idx + 16'd1;

    wire do_soft_reset = reg_cs && reg_we && (reg_addr[8] == 1'b0) &&
                         (reg_addr[7:2] == 6'h1C) && (wval[7:0] == 8'h00);

    always @(posedge clk_50m or negedge rst_n) begin
        if (!rst_n) begin
            dev_feat_sel     <= 1'b0;
            drv_feat_sel     <= 1'b0;
            drv_feat_lo      <= 32'h0;
            drv_feat_hi      <= 32'h0;
            queue_sel        <= 32'h0;
            dev_status       <= 8'h00;
            irq_status       <= 2'b00;
            q_num            <= 16'd0;
            q_ready          <= 1'b0;
            q_desc_lo        <= 32'h0;
            q_avail_lo       <= 32'h0;
            q_used_lo        <= 32'h0;
            q_last_avail     <= 16'd0;
            q_used_idx       <= 16'd0;
            q_kick_gen       <= 2'd0;
            q_checked_gen    <= 2'd0;
            q_poll_gen       <= 2'd0;
            bdma_state       <= BDMA_IDLE;
            chain_phase      <= PHASE_HDR;
            sec_loaded       <= 1'b0;
            dma_req          <= 1'b0;
            dma_we           <= 1'b0;
            dma_word_addr    <= 25'd0;
            dma_be           <= 4'h0;
            dma_wdata        <= 32'h0;
            head_idx         <= 16'd0;
            desc_idx         <= 16'd0;
            buf_addr         <= 32'd0;
            buf_rem          <= 32'd0;
            desc_flags       <= 16'd0;
            desc_next        <= 16'd0;
            pending_half     <= 2'd0;
            req_type         <= 32'd0;
            req_lba          <= 32'd0;
            req_status       <= VBLK_S_OK;
            sec_off          <= 10'd0;
            used_written_len <= 32'd0;
            sec_ram_wait     <= 1'b0;
            sd_op_req        <= 1'b0;
            sd_op_write      <= 1'b0;
            sd_op_lba        <= 32'd0;
            dma_sec_we       <= 1'b0;
            dma_sec_waddr    <= 9'd0;
            dma_sec_wdata    <= 8'h00;
            dma_sec_raddr    <= 9'd0;
        end else begin
            sd_op_req  <= 1'b0;
            dma_sec_we <= 1'b0;

            if (do_soft_reset) begin
                dev_status     <= 8'h00;
                irq_status     <= 2'b00;
                q_num          <= 16'd0;
                q_ready        <= 1'b0;
                q_last_avail   <= 16'd0;
                q_used_idx     <= 16'd0;
                q_kick_gen     <= 2'd0;
                q_checked_gen  <= 2'd0;
                q_poll_gen     <= 2'd0;
                sec_loaded     <= 1'b0;
                bdma_state     <= BDMA_IDLE;
                dma_req        <= 1'b0;
            end else begin
                if (reg_cs && reg_we && (reg_addr[8] == 1'b0)) begin
                    case (reg_addr[7:2])
                        6'h05: dev_feat_sel <= wval[0];
                        6'h08: if (drv_feat_sel) drv_feat_hi <= wval;
                               else              drv_feat_lo <= wval;
                        6'h09: drv_feat_sel <= wval[0];
                        6'h0C: queue_sel    <= wval;
                        6'h0E: if (sel_valid) q_num      <= wval[15:0];
                        6'h11: if (sel_valid) q_ready    <= wval[0];
                        6'h14: if (wval[15:0] == 16'd0) q_kick_gen <= q_kick_gen + 2'd1;
                        6'h19: irq_status   <= irq_status & ~wval[1:0];
                        6'h1C: dev_status   <= wval[7:0];
                        6'h20: if (sel_valid) q_desc_lo  <= wval;
                        6'h24: if (sel_valid) q_avail_lo <= wval;
                        6'h28: if (sel_valid) q_used_lo  <= wval;
                        default: ;
                    endcase
                end

                case (bdma_state)
                    BDMA_IDLE: begin
                        dma_req <= 1'b0;
                        if (driver_ok && q_ready && (q_num != 16'd0) && (q_kick_gen != q_checked_gen) && sd_ready && !sd_busy && !sd_op_req) begin
                            q_poll_gen    <= q_kick_gen;
                            dma_req       <= 1'b1;
                            dma_we        <= 1'b0;
                            dma_word_addr <= avail_idx_a[26:2];
                            dma_be        <= 4'b1111;
                            pending_half  <= avail_idx_a[1:0];
                            bdma_state    <= BDMA_AVAIL_IDX;
                        end
                    end

                    BDMA_AVAIL_IDX: begin
                        if (dma_ack) begin
                            dma_req <= 1'b0;
                            if (le16_from_be_word(dma_rdata, pending_half[1]) != q_last_avail) begin
                                dma_req       <= 1'b1;
                                dma_we        <= 1'b0;
                                dma_word_addr <= avail_ent_a[26:2];
                                dma_be        <= 4'b1111;
                                pending_half  <= avail_ent_a[1:0];
                                bdma_state    <= BDMA_AVAIL_RING;
                            end else begin
                                q_checked_gen <= q_poll_gen;
                                bdma_state    <= BDMA_IDLE;
                            end
                        end
                    end

                    BDMA_AVAIL_RING: begin
                        if (dma_ack) begin
                            head_idx         <= le16_from_be_word(dma_rdata, pending_half[1]);
                            desc_idx         <= le16_from_be_word(dma_rdata, pending_half[1]);
                            q_last_avail     <= q_last_avail + 16'd1;
                            chain_phase      <= PHASE_HDR;
                            req_status       <= VBLK_S_OK;
                            sec_off          <= 10'd0;
                            sec_loaded       <= 1'b0;
                            used_written_len <= 32'd0;
                            dma_req          <= 1'b1;
                            dma_we           <= 1'b0;
                            dma_word_addr    <= q_desc_lo[26:2] + {7'd0, le16_from_be_word(dma_rdata, pending_half[1]), 2'b00};
                            dma_be           <= 4'b1111;
                            bdma_state       <= BDMA_DESC_ADDR;
                        end
                    end

                    BDMA_DESC_ADDR: begin
                        if (dma_ack) begin
                            buf_addr      <= bswap32(dma_rdata);
                            dma_req       <= 1'b1;
                            dma_we        <= 1'b0;
                            dma_word_addr <= desc_len_a[26:2];
                            dma_be        <= 4'b1111;
                            bdma_state    <= BDMA_DESC_LEN;
                        end
                    end

                    BDMA_DESC_LEN: begin
                        if (dma_ack) begin
                            buf_rem       <= bswap32(dma_rdata);
                            dma_req       <= 1'b1;
                            dma_we        <= 1'b0;
                            dma_word_addr <= desc_flg_a[26:2];
                            dma_be        <= 4'b1111;
                            bdma_state    <= BDMA_DESC_FLAGS;
                        end
                    end

                    BDMA_DESC_FLAGS: begin
                        if (dma_ack) begin
                            desc_flags <= le16_from_be_word(dma_rdata, 1'b0);
                            desc_next  <= le16_from_be_word(dma_rdata, 1'b1);
                            dma_req    <= 1'b0;

                            if (chain_phase == PHASE_HDR) begin
                                // Fetch request type (+0) from header descriptor
                                dma_req       <= 1'b1;
                                dma_we        <= 1'b0;
                                dma_word_addr <= buf_addr[26:2];
                                dma_be        <= 4'b1111;
                                bdma_state    <= BDMA_HDR_TYPE;
                            end else if (!dma_rdata[24]) begin
                                // Final descriptor (NEXT=0) is ALWAYS the 1-byte status byte!
                                dma_req       <= 1'b1;
                                dma_we        <= 1'b1;
                                dma_word_addr <= buf_addr[26:2];
                                case (buf_addr[1:0])
                                    2'd0: begin dma_be <= 4'b1000; dma_wdata <= {req_status, 24'h0}; end
                                    2'd1: begin dma_be <= 4'b0100; dma_wdata <= {8'h0, req_status, 16'h0}; end
                                    2'd2: begin dma_be <= 4'b0010; dma_wdata <= {16'h0, req_status, 8'h0}; end
                                    2'd3: begin dma_be <= 4'b0001; dma_wdata <= {24'h0, req_status}; end
                                endcase
                                used_written_len <= used_written_len + 32'd1;
                                bdma_state       <= BDMA_STATUS_WR;
                            end else if (chain_phase == PHASE_STATUS) begin
                                // Error/FLUSH skip-walk: keep following NEXT until final status descriptor!
                                desc_idx      <= le16_from_be_word(dma_rdata, 1'b1);
                                dma_req       <= 1'b1;
                                dma_we        <= 1'b0;
                                dma_word_addr <= q_desc_lo[26:2] + {7'd0, le16_from_be_word(dma_rdata, 1'b1), 2'b00};
                                dma_be        <= 4'b1111;
                                bdma_state    <= BDMA_DESC_ADDR;
                            end else begin
                                // Data descriptor (NEXT=1): preserve sec_off across scatter-gather chunks!
                                if (req_type == VBLK_T_IN) begin
                                    if (!sec_loaded) begin
                                        sd_op_req   <= 1'b1;
                                        sd_op_write <= 1'b0;
                                        sd_op_lba   <= req_lba;
                                        bdma_state  <= BDMA_SD_READ;
                                    end else begin
                                        // Continue mid-sector scatter-gather read from sec_ram[sec_off]!
                                        dma_sec_raddr <= sec_off[8:0];
                                        sec_ram_wait  <= 1'b1;
                                        bdma_state    <= BDMA_RD_PREP;
                                    end
                                end else if (req_type == VBLK_T_OUT) begin
                                    dma_req       <= 1'b1;
                                    dma_we        <= 1'b0;
                                    dma_word_addr <= buf_addr[26:2];
                                    dma_be        <= 4'b1111;
                                    bdma_state    <= BDMA_WR_READ_B;
                                end else if (req_type == VBLK_T_GET_ID) begin
                                    sec_off    <= 10'd0;
                                    bdma_state <= BDMA_GET_ID_WR;
                                end else begin
                                    // Flush or unsupported -> walk NEXT to final status descriptor
                                    if (req_type != VBLK_T_FLUSH)
                                        req_status <= VBLK_S_UNSUPP;
                                    desc_idx      <= le16_from_be_word(dma_rdata, 1'b1);
                                    chain_phase   <= PHASE_STATUS;
                                    dma_req       <= 1'b1;
                                    dma_we        <= 1'b0;
                                    dma_word_addr <= q_desc_lo[26:2] + {7'd0, le16_from_be_word(dma_rdata, 1'b1), 2'b00};
                                    dma_be        <= 4'b1111;
                                    bdma_state    <= BDMA_DESC_ADDR;
                                end
                            end
                        end
                    end

                    BDMA_HDR_TYPE: begin
                        if (dma_ack) begin
                            req_type      <= bswap32(dma_rdata);
                            dma_req       <= 1'b1;
                            dma_we        <= 1'b0;
                            dma_word_addr <= hdr_sec_lo_a[26:2];
                            dma_be        <= 4'b1111;
                            bdma_state    <= BDMA_HDR_SEC_LO;
                        end
                    end

                    BDMA_HDR_SEC_LO: begin
                        if (dma_ack) begin
                            req_lba <= bswap32(dma_rdata);
                            // Advance to next descriptor (data or status if FLUSH)
                            if (desc_flags[0]) begin
                                desc_idx      <= desc_next;
                                chain_phase   <= (req_type == VBLK_T_FLUSH) ? PHASE_STATUS : PHASE_DATA;
                                dma_req       <= 1'b1;
                                dma_we        <= 1'b0;
                                dma_word_addr <= next_desc_a[26:2];
                                dma_be        <= 4'b1111;
                                bdma_state    <= BDMA_DESC_ADDR;
                            end else begin
                                // Malformed single-descriptor request
                                dma_req       <= 1'b1;
                                dma_we        <= 1'b1;
                                dma_word_addr <= used_ent_a[26:2];
                                dma_be        <= 4'b1111;
                                dma_wdata     <= bswap32({16'd0, head_idx});
                                bdma_state    <= BDMA_USED_ID;
                            end
                        end
                    end

                    // --- VIRTIO_BLK_T_IN: microSD -> sec_ram -> SDRAM ---
                    BDMA_SD_READ: begin
                        if (sd_op_done) begin
                            if (sd_op_err) begin
                                req_status    <= VBLK_S_IOERR;
                                desc_idx      <= desc_next;
                                chain_phase   <= PHASE_STATUS;
                                dma_req       <= 1'b1;
                                dma_we        <= 1'b0;
                                dma_word_addr <= next_desc_a[26:2];
                                dma_be        <= 4'b1111;
                                bdma_state    <= BDMA_DESC_ADDR;
                            end else begin
                                sec_loaded    <= 1'b1;
                                sec_off       <= 10'd0;
                                dma_sec_raddr <= 9'd0;
                                sec_ram_wait  <= 1'b1;
                                bdma_state    <= BDMA_RD_PREP;
                            end
                        end
                    end

                    BDMA_RD_PREP: begin
                        if (sec_ram_wait) begin
                            sec_ram_wait <= 1'b0;
                        end else begin
                            dma_req       <= 1'b1;
                            dma_we        <= 1'b1;
                            dma_word_addr <= buf_addr[26:2];
                            case (buf_addr[1:0])
                                2'd0: begin dma_be <= 4'b1000; dma_wdata <= {sec_rdata, 24'h0}; end
                                2'd1: begin dma_be <= 4'b0100; dma_wdata <= {8'h0, sec_rdata, 16'h0}; end
                                2'd2: begin dma_be <= 4'b0010; dma_wdata <= {16'h0, sec_rdata, 8'h0}; end
                                2'd3: begin dma_be <= 4'b0001; dma_wdata <= {24'h0, sec_rdata}; end
                            endcase
                            bdma_state <= BDMA_RD_WRITE_B;
                        end
                    end

                    BDMA_RD_WRITE_B: begin
                        if (dma_ack) begin
                            dma_req          <= 1'b0;
                            used_written_len <= used_written_len + 32'd1;
                            if (buf_rem == 32'd1) begin
                                // Current data descriptor finished -> advance sector ONLY if we finished byte 511!
                                if (sec_off == 10'd511) begin
                                    req_lba    <= req_lba + 32'd1;
                                    sec_off    <= 10'd0;
                                    sec_loaded <= 1'b0;
                                end else begin
                                    sec_off    <= sec_off + 10'd1;
                                end
                                desc_idx      <= desc_next;
                                dma_req       <= 1'b1;
                                dma_we        <= 1'b0;
                                dma_word_addr <= next_desc_a[26:2];
                                dma_be        <= 4'b1111;
                                bdma_state    <= BDMA_DESC_ADDR;
                            end else if (sec_off == 10'd511) begin
                                // Multi-sector read inside same descriptor -> fetch next LBA!
                                buf_addr    <= next_buf_a;
                                buf_rem     <= buf_rem - 32'd1;
                                req_lba     <= req_lba + 32'd1;
                                sec_off     <= 10'd0;
                                sec_loaded  <= 1'b0;
                                sd_op_req   <= 1'b1;
                                sd_op_write <= 1'b0;
                                sd_op_lba   <= req_lba + 32'd1;
                                bdma_state  <= BDMA_SD_READ;
                            end else begin
                                buf_addr      <= next_buf_a;
                                buf_rem       <= buf_rem - 32'd1;
                                sec_off       <= sec_off + 10'd1;
                                dma_sec_raddr <= sec_off[8:0] + 9'd1;
                                sec_ram_wait  <= 1'b1;
                                bdma_state    <= BDMA_RD_PREP;
                            end
                        end
                    end

                    // --- VIRTIO_BLK_T_OUT: SDRAM -> sec_ram -> microSD (supports mid-sector scatter-gather!) ---
                    BDMA_WR_READ_B: begin
                        if (dma_ack) begin
                            dma_req       <= 1'b0;
                            dma_sec_we    <= 1'b1;
                            dma_sec_waddr <= sec_off[8:0];
                            dma_sec_wdata <= byte_from_be_word(dma_rdata, buf_addr[1:0]);
                            if (sec_off == 10'd511) begin
                                // Full 512B sector assembled -> commit block to microSD!
                                sd_op_req   <= 1'b1;
                                sd_op_write <= 1'b1;
                                sd_op_lba   <= req_lba;
                                bdma_state  <= BDMA_SD_WRITE;
                            end else if (buf_rem == 32'd1) begin
                                // Mid-sector scatter-gather chunk done -> keep sec_off & fetch next data descriptor!
                                sec_off       <= sec_off + 10'd1;
                                desc_idx      <= desc_next;
                                dma_req       <= 1'b1;
                                dma_we        <= 1'b0;
                                dma_word_addr <= next_desc_a[26:2];
                                dma_be        <= 4'b1111;
                                bdma_state    <= BDMA_DESC_ADDR;
                            end else begin
                                buf_addr      <= next_buf_a;
                                buf_rem       <= buf_rem - 32'd1;
                                sec_off       <= sec_off + 10'd1;
                                dma_req       <= 1'b1;
                                dma_we        <= 1'b0;
                                dma_word_addr <= next_buf_a[26:2];
                                dma_be        <= 4'b1111;
                            end
                        end
                    end

                    BDMA_SD_WRITE: begin
                        if (sd_op_done) begin
                            sec_off <= 10'd0;
                            if (sd_op_err) begin
                                req_status    <= VBLK_S_IOERR;
                                desc_idx      <= desc_next;
                                chain_phase   <= PHASE_STATUS;
                                dma_req       <= 1'b1;
                                dma_we        <= 1'b0;
                                dma_word_addr <= next_desc_a[26:2];
                                dma_be        <= 4'b1111;
                                bdma_state    <= BDMA_DESC_ADDR;
                            end else if (buf_rem > 32'd1) begin
                                // Multi-sector write inside same descriptor -> next 512B sector
                                buf_addr      <= next_buf_a;
                                buf_rem       <= buf_rem - 32'd1;
                                req_lba       <= req_lba + 32'd1;
                                dma_req       <= 1'b1;
                                dma_we        <= 1'b0;
                                dma_word_addr <= next_buf_a[26:2];
                                dma_be        <= 4'b1111;
                                bdma_state    <= BDMA_WR_READ_B;
                            end else begin
                                // Descriptor done -> advance to next descriptor (more data or status)
                                req_lba       <= req_lba + 32'd1;
                                desc_idx      <= desc_next;
                                dma_req       <= 1'b1;
                                dma_we        <= 1'b0;
                                dma_word_addr <= next_desc_a[26:2];
                                dma_be        <= 4'b1111;
                                bdma_state    <= BDMA_DESC_ADDR;
                            end
                        end
                    end

                    // --- VIRTIO_BLK_T_GET_ID: Write "JES68K-SD0" serial string ---
                    BDMA_GET_ID_WR: begin
                        if (!dma_req) begin
                            dma_req       <= 1'b1;
                            dma_we        <= 1'b1;
                            dma_word_addr <= buf_addr[26:2];
                            case (buf_addr[1:0])
                                2'd0: begin dma_be <= 4'b1000; dma_wdata <= {id_byte, 24'h0}; end
                                2'd1: begin dma_be <= 4'b0100; dma_wdata <= {8'h0, id_byte, 16'h0}; end
                                2'd2: begin dma_be <= 4'b0010; dma_wdata <= {16'h0, id_byte, 8'h0}; end
                                2'd3: begin dma_be <= 4'b0001; dma_wdata <= {24'h0, id_byte}; end
                            endcase
                        end else if (dma_ack) begin
                            dma_req          <= 1'b0;
                            used_written_len <= used_written_len + 32'd1;
                            if (buf_rem == 32'd1) begin
                                desc_idx      <= desc_next;
                                chain_phase   <= PHASE_STATUS;
                                dma_req       <= 1'b1;
                                dma_we        <= 1'b0;
                                dma_word_addr <= next_desc_a[26:2];
                                dma_be        <= 4'b1111;
                                bdma_state    <= BDMA_DESC_ADDR;
                            end else begin
                                buf_addr <= next_buf_a;
                                buf_rem  <= buf_rem - 32'd1;
                                sec_off  <= sec_off + 10'd1;
                            end
                        end
                    end

                    BDMA_STATUS_WR: begin
                        if (dma_ack) begin
                            dma_req       <= 1'b1;
                            dma_we        <= 1'b1;
                            dma_word_addr <= used_ent_a[26:2];
                            dma_be        <= 4'b1111;
                            dma_wdata     <= bswap32({16'd0, head_idx});
                            bdma_state    <= BDMA_USED_ID;
                        end
                    end

                    BDMA_USED_ID: begin
                        if (dma_ack) begin
                            dma_req       <= 1'b1;
                            dma_we        <= 1'b1;
                            dma_word_addr <= used_len_a[26:2];
                            dma_be        <= 4'b1111;
                            dma_wdata     <= bswap32(used_written_len);
                            bdma_state    <= BDMA_USED_LEN;
                        end
                    end

                    BDMA_USED_LEN: begin
                        if (dma_ack) begin
                            q_used_idx    <= next_used_idx;
                            dma_req       <= 1'b1;
                            dma_we        <= 1'b1;
                            dma_word_addr <= used_idx_a[26:2];
                            if (used_idx_a[1] == 1'b0) begin
                                dma_be    <= 4'b1100;
                                dma_wdata <= {next_used_idx[7:0], next_used_idx[15:8], 16'h0000};
                            end else begin
                                dma_be    <= 4'b0011;
                                dma_wdata <= {16'h0000, next_used_idx[7:0], next_used_idx[15:8]};
                            end
                            bdma_state <= BDMA_USED_IDX;
                        end
                    end

                    BDMA_USED_IDX: begin
                        if (dma_ack) begin
                            dma_req       <= 1'b0;
                            irq_status[0] <= 1'b1;
                            bdma_state    <= BDMA_IDLE;
                        end
                    end

                    default: bdma_state <= BDMA_IDLE;
                endcase
            end
        end
    end

endmodule
