// ============================================================================
// JES-68K — NetBSD/virt68k vioif(4) VirtIO-MMIO v2 Ethernet Engine
// Implements OASIS VirtIO 1.2 Modern MMIO Transport + Split Virtqueue DMA:
//   - Full VirtIO-MMIO v2 register map (0x000..0x107, 512-byte aperture)
//   - DeviceID = 1 (VIRTIO_ID_NET), Features = MAC | STATUS | VERSION_1
//   - Parameterizable MMIO register byte-order (MMIO_LE_SWAP=1 for OASIS LE
//     MMIO over Big-Endian MC68030 bus, matching NetBSD virtio_mmio le32toh)
//   - Split Virtqueue DMA engine for Queue 0 (RXQ) & Queue 1 (TXQ):
//       * Reads Little-Endian virtq_desc / virtq_avail from Big-Endian SDRAM
//       * Supports multi-descriptor scatter-gather chains (VRING_DESC_F_NEXT)
//       * Handles arbitrary byte-aligned buffers (e.g. NetBSD ETHER_ALIGN=2)
//       * Strips/inserts 12-byte virtio_net_hdr_v1 cleanly across chains
//       * Writes Little-Endian virtq_used entries & raises Used/Config IRQs
// ============================================================================
`timescale 1ns/1ps

module jes68k_virtio_net_mmio #(
    parameter        MMIO_LE_SWAP = 1'b1,              // 1 = strict OASIS LE MMIO on BE MC68030
    parameter [47:0] MAC_ADDR     = 48'h02_4A_45_53_68_01 // Locally administered: 02, "JES", 68h, 01
) (
    input  wire        clk_50m,
    input  wire        rst_n,

    // Register Bus from MC68030 Bridge (512-byte aperture: reg_addr = fpga_a[8:0])
    input  wire        reg_cs,
    input  wire        reg_we,
    input  wire [8:0]  reg_addr,
    input  wire [3:0]  reg_be,       // Big-endian byte enables (bit3=addr+0, bit0=addr+3)
    input  wire [31:0] reg_wdata,
    output reg  [31:0] reg_rdata,
    output wire        irq_out,      // Active-high IRQ to Goldfish PIC

    // 32-bit Big-Endian SDRAM Master DMA Port (128 MB = 32M x 32-bit words)
    output reg         dma_req,
    output reg         dma_we,
    output reg  [24:0] dma_word_addr,
    output reg  [3:0]  dma_be,       // Big-endian byte enables (bit3=byte0, bit0=byte3)
    output reg  [31:0] dma_wdata,
    input  wire [31:0] dma_rdata,
    input  wire        dma_ack,

    // Interface to jes68k_eth_rmii_mac
    input  wire        eth_link_up,
    output reg         mac_tx_ram_we,
    output reg  [10:0] mac_tx_ram_waddr,
    output reg  [7:0]  mac_tx_ram_wdata,
    output reg         mac_tx_start,
    output reg  [10:0] mac_tx_len,
    input  wire        mac_tx_busy,

    input  wire        mac_rx_frame_ready,
    input  wire [10:0] mac_rx_frame_len,
    output reg  [10:0] mac_rx_ram_raddr,
    input  wire [7:0]  mac_rx_ram_rdata,
    output reg         mac_rx_consume
);

    // ------------------------------------------------------------------------
    // Constants & Endianness Conversion Helpers
    // ------------------------------------------------------------------------
    localparam [31:0] VIRTIO_MAGIC     = 32'h7472_6976; // "virt"
    localparam [31:0] VIRTIO_VERSION   = 32'h0000_0002; // Modern VirtIO-MMIO v2
    localparam [31:0] VIRTIO_DEV_NET   = 32'h0000_0001; // Network card
    localparam [31:0] VIRTIO_VENDOR    = 32'h4A45_5368; // "JES", 68h
    localparam [31:0] FEAT_LO          = 32'h0001_0020; // VIRTIO_NET_F_MAC (5) | VIRTIO_NET_F_STATUS (16)
    localparam [31:0] FEAT_HI          = 32'h0000_0001; // VIRTIO_F_VERSION_1 (32)
    localparam [15:0] QUEUE_MAX_SIZE   = 16'd64;
    localparam [15:0] VNET_HDR_LEN     = 16'd12;        // Modern struct virtio_net_hdr_v1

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

    // Extract Little-Endian 16-bit halfword from Big-Endian 32-bit SDRAM word
    function [15:0] le16_from_be_word;
        input [31:0] w;
        input        lo_half; // 0 = bytes 0..1 (W[31:16]), 1 = bytes 2..3 (W[15:0])
        begin
            le16_from_be_word = lo_half ? {w[7:0], w[15:8]} : {w[23:16], w[31:24]};
        end
    endfunction

    // Extract raw byte from Big-Endian 32-bit SDRAM word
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
    // VirtIO-MMIO v2 Control & Per-Queue Configuration Registers (Q0=RX, Q1=TX)
    // ------------------------------------------------------------------------
    reg        dev_feat_sel;
    reg        drv_feat_sel;
    reg [31:0] drv_feat_lo;
    reg [31:0] drv_feat_hi;
    reg [31:0] queue_sel;
    reg [7:0]  dev_status;
    reg [1:0]  irq_status;     // bit0 = used buffer, bit1 = config change
    reg [7:0]  config_gen;
    reg        prev_link_up;

    // Per-queue state (index 0 = RXQ, index 1 = TXQ)
    reg [15:0] q_num        [0:1];
    reg        q_ready      [0:1];
    reg [31:0] q_desc_lo    [0:1];
    reg [31:0] q_avail_lo   [0:1];
    reg [31:0] q_used_lo    [0:1];
    reg [15:0] q_last_avail [0:1];
    reg [15:0] q_used_idx   [0:1];
    // RTL-C6: Race-free generation counters prevent lost QueueNotify kicks on empty-ring check!
    reg [1:0]  tx_kick_gen, tx_checked_gen, tx_poll_gen;
    reg [1:0]  rx_kick_gen, rx_empty_gen,   rx_poll_gen;

    wire       sel_valid   = (queue_sel[31:1] == 31'd0);
    wire       sel_q       = queue_sel[0];
    wire       driver_ok   = dev_status[2]; // VIRTIO_CONFIG_S_DRIVER_OK = 0x04
    wire [31:0] wval       = mmio_in32(reg_wdata);

    assign irq_out = (irq_status != 2'b00);

    // ------------------------------------------------------------------------
    // Combinational Register Read Mux
    //   0x000..0x0FF : 32-bit VirtIO-MMIO control registers (LE if MMIO_LE_SWAP)
    //   0x100..0x107 : Byte-addressed virtio_net_config (MAC[0..5] + LE16 status)
    // ------------------------------------------------------------------------
    reg [31:0] ctrl_rd;
    wire [15:0] net_status_le = {8'h00, 7'b0, eth_link_up}; // bit 0 = VIRTIO_NET_S_LINK_UP
    wire        q_ready_sel   = sel_q ? q_ready[1] : q_ready[0];

    always @(*) begin
        ctrl_rd = 32'h0000_0000;
        if (reg_addr[8] == 1'b0) begin
            case (reg_addr[7:2])
                6'h00: ctrl_rd = VIRTIO_MAGIC;                                // 0x000
                6'h01: ctrl_rd = VIRTIO_VERSION;                              // 0x004
                6'h02: ctrl_rd = VIRTIO_DEV_NET;                              // 0x008
                6'h03: ctrl_rd = VIRTIO_VENDOR;                               // 0x00C
                6'h04: ctrl_rd = dev_feat_sel ? FEAT_HI : FEAT_LO;            // 0x010
                6'h0D: ctrl_rd = sel_valid ? {16'h0, QUEUE_MAX_SIZE} : 32'h0; // 0x034 QueueNumMax
                6'h11: ctrl_rd = sel_valid ? {31'h0, q_ready_sel} : 32'h0;    // 0x044 QueueReady
                6'h18: ctrl_rd = {30'h0, irq_status};                         // 0x060 InterruptStatus
                6'h1C: ctrl_rd = {24'h0, dev_status};                         // 0x070 Status
                6'h3F: ctrl_rd = {24'h0, config_gen};                         // 0x0FC ConfigGeneration
                default: ctrl_rd = 32'h0000_0000;
            endcase
            reg_rdata = mmio_out32(ctrl_rd);
        end else begin
            // 0x100..0x107: virtio_net_config in Big-Endian MC68030 byte-address order!
            //   0x100..0x103: MAC[0], MAC[1], MAC[2], MAC[3]
            //   0x104..0x107: MAC[4], MAC[5], status_le[7:0], status_le[15:8]
            case (reg_addr[7:2])
                6'h00: reg_rdata = {MAC_ADDR[47:40], MAC_ADDR[39:32], MAC_ADDR[31:24], MAC_ADDR[23:16]};
                6'h01: reg_rdata = {MAC_ADDR[15:8],  MAC_ADDR[7:0],   net_status_le[7:0], net_status_le[15:8]};
                default: reg_rdata = 32'h0000_0000;
            endcase
        end
    end

    // ------------------------------------------------------------------------
    // Split-Virtqueue DMA Engine FSM (Services RXQ=0 and TXQ=1)
    // ------------------------------------------------------------------------
    localparam [4:0]
        DMA_IDLE         = 5'd0,
        // Fetch avail.idx
        DMA_AVAIL_IDX    = 5'd1,
        DMA_AVAIL_RING   = 5'd2,
        // Fetch 16-byte virtq_desc (word 0=addr_lo, word 2=len, word 3=flags/next)
        DMA_DESC_ADDR    = 5'd3,
        DMA_DESC_LEN     = 5'd4,
        DMA_DESC_FLAGS   = 5'd5,
        // TX byte stream: SDRAM -> 2KB TX Packet RAM (skipping 12B virtio_net_hdr_v1)
        DMA_TX_READ_BYTE = 5'd6,
        // RX byte stream: 12B virtio_net_hdr_v1 + 2KB RX Packet RAM -> SDRAM
        DMA_RX_PREP_BYTE = 5'd7,
        DMA_RX_WRITE_B   = 5'd8,
        // Write virtq_used.ring[slot] = {id, len} and increment virtq_used.idx
        DMA_USED_ID      = 5'd9,
        DMA_USED_LEN     = 5'd10,
        DMA_USED_IDX     = 5'd11;

    reg [4:0]  dma_state;
    reg        cur_q;            // 0 = RX, 1 = TX
    reg [15:0] cur_head_idx;     // Head descriptor index from avail.ring
    reg [15:0] cur_desc_idx;     // Current descriptor in chain
    reg [31:0] cur_buf_addr;     // Current byte address in SDRAM
    reg [31:0] cur_buf_rem;      // Remaining bytes in current descriptor
    reg [15:0] cur_desc_flags;   // bit0=NEXT, bit1=WRITE
    reg [15:0] cur_desc_next;
    reg [15:0] xfer_total;       // Total bytes transferred across chain (incl. 12B hdr)
    reg [15:0] tx_payload_len;   // Bytes written into MAC TX RAM
    reg [15:0] rx_target_total;  // 12 + mac_rx_frame_len
    reg        rx_ram_wait;      // 1-cycle EBR read latency helper
    reg [1:0]  pending_half;     // Tracks byte_addr[1] for LE16 reads

    // Helper: queue index mask (power of 2 ring size: q_num - 1)
    wire [15:0] cur_q_mask      = (q_num[cur_q] != 16'd0) ? (q_num[cur_q] - 16'd1) : 16'd0;
    wire [15:0] cur_avail_slot  = q_last_avail[cur_q] & cur_q_mask;
    wire [15:0] cur_used_slot   = q_used_idx[cur_q] & cur_q_mask;
    wire [31:0] cur_avail_idx_a = q_avail_lo[cur_q] + 32'd2;
    wire [31:0] cur_avail_ent_a = q_avail_lo[cur_q] + 32'd4 + {15'd0, cur_avail_slot, 1'b0};
    wire [31:0] cur_desc_base_a = q_desc_lo[cur_q]  + {12'd0, cur_desc_idx, 4'b0000};
    wire [31:0] cur_used_ent_a  = q_used_lo[cur_q]  + 32'd4 + {13'd0, cur_used_slot, 3'b000};
    wire [31:0] cur_used_idx_a  = q_used_lo[cur_q]  + 32'd2;
    wire [31:0] rx_avail_idx_a  = q_avail_lo[0] + 32'd2;
    wire [31:0] tx_avail_idx_a  = q_avail_lo[1] + 32'd2;
    wire [31:0] next_buf_addr   = cur_buf_addr + 32'd1;
    wire [31:0] next_desc_base  = q_desc_lo[cur_q] + {12'd0, cur_desc_next, 4'b0000};
    wire [31:0] cur_desc_len_a  = cur_desc_base_a + 32'd8;
    wire [31:0] cur_desc_flg_a  = cur_desc_base_a + 32'd12;
    wire [31:0] cur_used_len_a  = cur_used_ent_a + 32'd4;
    wire [15:0] next_used_idx   = q_used_idx[cur_q] + 16'd1;

    wire rx_can_run = driver_ok && q_ready[0] && (q_num[0] != 16'd0) && mac_rx_frame_ready && (rx_kick_gen != rx_empty_gen);
    wire tx_can_run = driver_ok && q_ready[1] && (q_num[1] != 16'd0) && (tx_kick_gen != tx_checked_gen) && !mac_tx_busy;

    // Soft reset when driver writes 0 to Status (0x070)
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
            config_gen       <= 8'h00;
            prev_link_up     <= 1'b0;
            q_num[0]         <= 16'd0; q_num[1]         <= 16'd0;
            q_ready[0]       <= 1'b0;  q_ready[1]       <= 1'b0;
            q_desc_lo[0]     <= 32'h0; q_desc_lo[1]     <= 32'h0;
            q_avail_lo[0]    <= 32'h0; q_avail_lo[1]    <= 32'h0;
            q_used_lo[0]     <= 32'h0; q_used_lo[1]     <= 32'h0;
            q_last_avail[0]  <= 16'd0; q_last_avail[1]  <= 16'd0;
            q_used_idx[0]    <= 16'd0; q_used_idx[1]    <= 16'd0;
            tx_kick_gen      <= 2'd0;  tx_checked_gen   <= 2'd0; tx_poll_gen <= 2'd0;
            rx_kick_gen      <= 2'd1;  rx_empty_gen     <= 2'd0; rx_poll_gen <= 2'd0;
            dma_state        <= DMA_IDLE;
            dma_req          <= 1'b0;
            dma_we           <= 1'b0;
            dma_word_addr    <= 25'd0;
            dma_be           <= 4'h0;
            dma_wdata        <= 32'h0;
            cur_q            <= 1'b0;
            cur_head_idx     <= 16'd0;
            cur_desc_idx     <= 16'd0;
            cur_buf_addr     <= 32'd0;
            cur_buf_rem      <= 32'd0;
            cur_desc_flags   <= 16'd0;
            cur_desc_next    <= 16'd0;
            xfer_total       <= 16'd0;
            tx_payload_len   <= 16'd0;
            rx_target_total  <= 16'd0;
            rx_ram_wait      <= 1'b0;
            pending_half     <= 2'd0;
            mac_tx_ram_we    <= 1'b0;
            mac_tx_ram_waddr <= 11'd0;
            mac_tx_ram_wdata <= 8'h00;
            mac_tx_start     <= 1'b0;
            mac_tx_len       <= 11'd0;
            mac_rx_ram_raddr <= 11'd0;
            mac_rx_consume   <= 1'b0;
        end else begin
            // Default 1-cycle strobes
            mac_tx_ram_we  <= 1'b0;
            mac_tx_start   <= 1'b0;
            mac_rx_consume <= 1'b0;

            // Detect PHY link status transitions -> bump ConfigGeneration & raise Config IRQ
            prev_link_up <= eth_link_up;
            if (eth_link_up != prev_link_up) begin
                config_gen <= config_gen + 8'd1;
                if (driver_ok)
                    irq_status[1] <= 1'b1;
            end

            // ----------------------------------------------------------------
            // MMIO Register Writes
            // ----------------------------------------------------------------
            if (do_soft_reset) begin
                dev_status      <= 8'h00;
                irq_status      <= 2'b00;
                q_num[0]        <= 16'd0; q_num[1]        <= 16'd0;
                q_ready[0]      <= 1'b0;  q_ready[1]      <= 1'b0;
                q_last_avail[0] <= 16'd0; q_last_avail[1] <= 16'd0;
                q_used_idx[0]   <= 16'd0; q_used_idx[1]   <= 16'd0;
                tx_kick_gen     <= 2'd0;  tx_checked_gen  <= 2'd0; tx_poll_gen <= 2'd0;
                rx_kick_gen     <= 2'd1;  rx_empty_gen    <= 2'd0; rx_poll_gen <= 2'd0;
                dma_state       <= DMA_IDLE;
                dma_req         <= 1'b0;
            end else begin
                if (reg_cs && reg_we && (reg_addr[8] == 1'b0)) begin
                    case (reg_addr[7:2])
                        6'h05: dev_feat_sel <= wval[0];                              // 0x014 DeviceFeaturesSel
                        6'h08: if (drv_feat_sel) drv_feat_hi <= wval;
                               else              drv_feat_lo <= wval;                // 0x020 DriverFeatures
                        6'h09: drv_feat_sel <= wval[0];                              // 0x024 DriverFeaturesSel
                        6'h0C: queue_sel    <= wval;                                 // 0x030 QueueSel
                        6'h0E: if (sel_valid) q_num[sel_q]      <= wval[15:0];       // 0x038 QueueNum
                        6'h11: if (sel_valid) begin
                                   q_ready[sel_q] <= wval[0];                        // 0x044 QueueReady
                                   if (sel_q == 1'b0) rx_kick_gen <= rx_kick_gen + 2'd1;
                               end
                        6'h14: begin                                                 // 0x050 QueueNotify
                                   if (wval[15:0] == 16'd0) rx_kick_gen <= rx_kick_gen + 2'd1;
                                   if (wval[15:0] == 16'd1) tx_kick_gen <= tx_kick_gen + 2'd1;
                               end
                        6'h19: irq_status   <= irq_status & ~wval[1:0];              // 0x064 InterruptACK
                        6'h1C: dev_status   <= wval[7:0];                            // 0x070 Status
                        6'h20: if (sel_valid) q_desc_lo[sel_q]  <= wval;             // 0x080 QueueDescLow
                        6'h24: if (sel_valid) q_avail_lo[sel_q] <= wval;             // 0x090 QueueDriverLow
                        6'h28: if (sel_valid) q_used_lo[sel_q]  <= wval;             // 0x0A0 QueueDeviceLow
                        default: ;
                    endcase
                end

                // ------------------------------------------------------------
                // Split-Virtqueue DMA State Machine
                // ------------------------------------------------------------
                case (dma_state)
                    DMA_IDLE: begin
                        dma_req <= 1'b0;
                        // Prioritize draining validated RX frame before starting next TX
                        if (rx_can_run) begin
                            cur_q           <= 1'b0;
                            rx_poll_gen     <= rx_kick_gen;
                            rx_target_total <= VNET_HDR_LEN + {5'd0, mac_rx_frame_len};
                            dma_req         <= 1'b1;
                            dma_we          <= 1'b0;
                            dma_word_addr   <= rx_avail_idx_a[26:2];
                            dma_be          <= 4'b1111;
                            pending_half    <= rx_avail_idx_a[1:0];
                            dma_state       <= DMA_AVAIL_IDX;
                        end else if (tx_can_run) begin
                            cur_q           <= 1'b1;
                            tx_poll_gen     <= tx_kick_gen;
                            dma_req         <= 1'b1;
                            dma_we          <= 1'b0;
                            dma_word_addr   <= tx_avail_idx_a[26:2];
                            dma_be          <= 4'b1111;
                            pending_half    <= tx_avail_idx_a[1:0];
                            dma_state       <= DMA_AVAIL_IDX;
                        end
                    end

                    DMA_AVAIL_IDX: begin
                        if (dma_ack) begin
                            dma_req <= 1'b0;
                            if (le16_from_be_word(dma_rdata, pending_half[1]) != q_last_avail[cur_q]) begin
                                // Driver has posted at least one available descriptor!
                                dma_req       <= 1'b1;
                                dma_we        <= 1'b0;
                                dma_word_addr <= cur_avail_ent_a[26:2];
                                dma_be        <= 4'b1111;
                                pending_half  <= cur_avail_ent_a[1:0];
                                dma_state     <= DMA_AVAIL_RING;
                            end else begin
                                // Ring empty -> record snapshot gen so concurrent QueueNotify is NEVER lost!
                                if (cur_q == 1'b1)
                                    tx_checked_gen <= tx_poll_gen;
                                else
                                    rx_empty_gen   <= rx_poll_gen;
                                dma_state <= DMA_IDLE;
                            end
                        end
                    end

                    DMA_AVAIL_RING: begin
                        if (dma_ack) begin
                            cur_head_idx   <= le16_from_be_word(dma_rdata, pending_half[1]);
                            cur_desc_idx   <= le16_from_be_word(dma_rdata, pending_half[1]);
                            xfer_total     <= 16'd0;
                            tx_payload_len <= 16'd0;
                            // Advance last_avail_idx now that we claimed this head
                            q_last_avail[cur_q] <= q_last_avail[cur_q] + 16'd1;
                            // Fetch word 0 (addr_lo) of head descriptor
                            dma_req       <= 1'b1;
                            dma_we        <= 1'b0;
                            dma_word_addr <= q_desc_lo[cur_q][26:2] + {7'd0, le16_from_be_word(dma_rdata, pending_half[1]), 2'b00};
                            dma_be        <= 4'b1111;
                            dma_state     <= DMA_DESC_ADDR;
                        end
                    end

                    DMA_DESC_ADDR: begin
                        if (dma_ack) begin
                            cur_buf_addr  <= bswap32(dma_rdata);
                            // Fetch word 2 (len) at +8
                            dma_req       <= 1'b1;
                            dma_we        <= 1'b0;
                            dma_word_addr <= cur_desc_len_a[26:2];
                            dma_be        <= 4'b1111;
                            dma_state     <= DMA_DESC_LEN;
                        end
                    end

                    DMA_DESC_LEN: begin
                        if (dma_ack) begin
                            cur_buf_rem   <= bswap32(dma_rdata);
                            // Fetch word 3 (flags[15:0] | next[15:0]) at +12
                            dma_req       <= 1'b1;
                            dma_we        <= 1'b0;
                            dma_word_addr <= cur_desc_flg_a[26:2];
                            dma_be        <= 4'b1111;
                            dma_state     <= DMA_DESC_FLAGS;
                        end
                    end

                    DMA_DESC_FLAGS: begin
                        if (dma_ack) begin
                            cur_desc_flags <= le16_from_be_word(dma_rdata, 1'b0);
                            cur_desc_next  <= le16_from_be_word(dma_rdata, 1'b1);
                            dma_req        <= 1'b0;

                            if (cur_buf_rem == 32'd0) begin
                                // Empty descriptor in chain -> follow NEXT or finish
                                if (dma_rdata[24]) begin // LE16 flags bit 0 (VRING_DESC_F_NEXT) is in W[24]
                                    cur_desc_idx  <= le16_from_be_word(dma_rdata, 1'b1);
                                    dma_req       <= 1'b1;
                                    dma_we        <= 1'b0;
                                    dma_word_addr <= q_desc_lo[cur_q][26:2] + {7'd0, le16_from_be_word(dma_rdata, 1'b1), 2'b00};
                                    dma_be        <= 4'b1111;
                                    dma_state     <= DMA_DESC_ADDR;
                                end else begin
                                    // Finish transfer -> write used ring
                                    dma_req       <= 1'b1;
                                    dma_we        <= 1'b1;
                                    dma_word_addr <= cur_used_ent_a[26:2];
                                    dma_be        <= 4'b1111;
                                    dma_wdata     <= bswap32({16'd0, cur_head_idx});
                                    dma_state     <= DMA_USED_ID;
                                end
                            end else if (cur_q == 1'b1) begin
                                // TX: start reading first byte of descriptor from SDRAM
                                dma_req       <= 1'b1;
                                dma_we        <= 1'b0;
                                dma_word_addr <= cur_buf_addr[26:2];
                                dma_be        <= 4'b1111;
                                dma_state     <= DMA_TX_READ_BYTE;
                            end else begin
                                // RX: prepare first byte (zero header or RX MAC EBR read)
                                mac_rx_ram_raddr <= (xfer_total >= VNET_HDR_LEN) ? (xfer_total[10:0] - 11'd12) : 11'd0;
                                rx_ram_wait      <= 1'b1;
                                dma_state        <= DMA_RX_PREP_BYTE;
                            end
                        end
                    end

                    DMA_TX_READ_BYTE: begin
                        if (dma_ack) begin
                            // Skip 12-byte virtio_net_hdr_v1, copy Ethernet payload to MAC TX RAM
                            if (xfer_total >= VNET_HDR_LEN && tx_payload_len < 16'd1518) begin
                                mac_tx_ram_we    <= 1'b1;
                                mac_tx_ram_waddr <= tx_payload_len[10:0];
                                mac_tx_ram_wdata <= byte_from_be_word(dma_rdata, cur_buf_addr[1:0]);
                                tx_payload_len   <= tx_payload_len + 16'd1;
                            end
                            xfer_total <= xfer_total + 16'd1;

                            if (cur_buf_rem > 32'd1) begin
                                cur_buf_addr  <= next_buf_addr;
                                cur_buf_rem   <= cur_buf_rem - 32'd1;
                                dma_req       <= 1'b1;
                                dma_we        <= 1'b0;
                                dma_word_addr <= next_buf_addr[26:2];
                                dma_be        <= 4'b1111;
                            end else if (cur_desc_flags[0]) begin
                                // Follow VRING_DESC_F_NEXT to next descriptor in scatter-gather chain!
                                cur_desc_idx  <= cur_desc_next;
                                dma_req       <= 1'b1;
                                dma_we        <= 1'b0;
                                dma_word_addr <= next_desc_base[26:2];
                                dma_be        <= 4'b1111;
                                dma_state     <= DMA_DESC_ADDR;
                            end else begin
                                // Complete TX chain copied! Trigger RMII TX MAC & post used entry!
                                mac_tx_start  <= 1'b1;
                                mac_tx_len    <= (xfer_total >= VNET_HDR_LEN && tx_payload_len < 16'd1518) ?
                                                 (tx_payload_len[10:0] + 11'd1) : tx_payload_len[10:0];
                                dma_req       <= 1'b1;
                                dma_we        <= 1'b1;
                                dma_word_addr <= cur_used_ent_a[26:2];
                                dma_be        <= 4'b1111;
                                dma_wdata     <= bswap32({16'd0, cur_head_idx});
                                dma_state     <= DMA_USED_ID;
                            end
                        end
                    end

                    DMA_RX_PREP_BYTE: begin
                        // 1-cycle synchronous read setup for MAC RX EBR
                        if (rx_ram_wait) begin
                            rx_ram_wait <= 1'b0;
                        end else begin
                            // Issue single-byte write into Big-Endian SDRAM at cur_buf_addr
                            dma_req       <= 1'b1;
                            dma_we        <= 1'b1;
                            dma_word_addr <= cur_buf_addr[26:2];
                            case (cur_buf_addr[1:0])
                                2'd0: begin
                                    dma_be    <= 4'b1000;
                                    dma_wdata <= {(xfer_total < VNET_HDR_LEN ? 8'h00 : mac_rx_ram_rdata), 24'h0};
                                end
                                2'd1: begin
                                    dma_be    <= 4'b0100;
                                    dma_wdata <= {8'h0, (xfer_total < VNET_HDR_LEN ? 8'h00 : mac_rx_ram_rdata), 16'h0};
                                end
                                2'd2: begin
                                    dma_be    <= 4'b0010;
                                    dma_wdata <= {16'h0, (xfer_total < VNET_HDR_LEN ? 8'h00 : mac_rx_ram_rdata), 8'h0};
                                end
                                2'd3: begin
                                    dma_be    <= 4'b0001;
                                    dma_wdata <= {24'h0, (xfer_total < VNET_HDR_LEN ? 8'h00 : mac_rx_ram_rdata)};
                                end
                            endcase
                            dma_state <= DMA_RX_WRITE_B;
                        end
                    end

                    DMA_RX_WRITE_B: begin
                        if (dma_ack) begin
                            dma_req <= 1'b0;
                            if (xfer_total + 16'd1 >= rx_target_total) begin
                                // Entire 12B hdr + RX Ethernet frame written to SDRAM!
                                xfer_total     <= xfer_total + 16'd1;
                                mac_rx_consume <= 1'b1;
                                dma_req        <= 1'b1;
                                dma_we         <= 1'b1;
                                dma_word_addr  <= cur_used_ent_a[26:2];
                                dma_be         <= 4'b1111;
                                dma_wdata      <= bswap32({16'd0, cur_head_idx});
                                dma_state      <= DMA_USED_ID;
                            end else if (cur_buf_rem > 32'd1) begin
                                xfer_total       <= xfer_total + 16'd1;
                                cur_buf_addr     <= cur_buf_addr + 32'd1;
                                cur_buf_rem      <= cur_buf_rem - 32'd1;
                                mac_rx_ram_raddr <= ((xfer_total + 16'd1) >= VNET_HDR_LEN) ?
                                                    (xfer_total[10:0] + 11'd1 - 11'd12) : 11'd0;
                                rx_ram_wait      <= 1'b1;
                                dma_state        <= DMA_RX_PREP_BYTE;
                            end else if (cur_desc_flags[0]) begin
                                // Follow VRING_DESC_F_NEXT to next RX descriptor in chain
                                xfer_total    <= xfer_total + 16'd1;
                                cur_desc_idx  <= cur_desc_next;
                                dma_req       <= 1'b1;
                                dma_we        <= 1'b0;
                                dma_word_addr <= next_desc_base[26:2];
                                dma_be        <= 4'b1111;
                                dma_state     <= DMA_DESC_ADDR;
                            end else begin
                                // RX descriptor chain ran out of space -> finish with bytes written
                                xfer_total     <= xfer_total + 16'd1;
                                mac_rx_consume <= 1'b1;
                                dma_req        <= 1'b1;
                                dma_we         <= 1'b1;
                                dma_word_addr  <= cur_used_ent_a[26:2];
                                dma_be         <= 4'b1111;
                                dma_wdata      <= bswap32({16'd0, cur_head_idx});
                                dma_state      <= DMA_USED_ID;
                            end
                        end
                    end

                    DMA_USED_ID: begin
                        if (dma_ack) begin
                            // Write used.ring[slot].len (0 for TX, total written bytes for RX)
                            dma_req       <= 1'b1;
                            dma_we        <= 1'b1;
                            dma_word_addr <= cur_used_len_a[26:2];
                            dma_be        <= 4'b1111;
                            dma_wdata     <= bswap32(cur_q ? 32'd0 : {16'd0, xfer_total});
                            dma_state     <= DMA_USED_LEN;
                        end
                    end

                    DMA_USED_LEN: begin
                        if (dma_ack) begin
                            // Increment used.idx (LE16 at used_base + 2)
                            q_used_idx[cur_q] <= next_used_idx;
                            dma_req           <= 1'b1;
                            dma_we            <= 1'b1;
                            dma_word_addr     <= cur_used_idx_a[26:2];
                            if (cur_used_idx_a[1] == 1'b0) begin
                                dma_be    <= 4'b1100;
                                dma_wdata <= {next_used_idx[7:0], next_used_idx[15:8], 16'h0000};
                            end else begin
                                dma_be    <= 4'b0011;
                                dma_wdata <= {16'h0000, next_used_idx[7:0], next_used_idx[15:8]};
                            end
                            dma_state <= DMA_USED_IDX;
                        end
                    end

                    DMA_USED_IDX: begin
                        if (dma_ack) begin
                            dma_req       <= 1'b0;
                            irq_status[0] <= 1'b1; // VIRTIO_MMIO_INT_VRING
                            dma_state     <= DMA_IDLE;
                        end
                    end

                    default: dma_state <= DMA_IDLE;
                endcase
            end
        end
    end

endmodule
