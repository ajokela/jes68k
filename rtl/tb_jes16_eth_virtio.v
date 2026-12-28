// ============================================================================
// JES-16 (jes68k) — End-to-End NetBSD/virt68k Ethernet Testbench
// Exercises the complete physical hardware chain:
//   MC68030 Bus -> jes16_m68030_virt68k_bridge -> SDRAM Arbiter
//     -> jes16_virtio_net_mmio (vioif VirtIO-MMIO v2 Split-Virtqueue DMA)
//     -> jes16_eth_rmii_mac (10/100 RMII + CRC-32 + Clause-22 MDIO)
//     -> Virtual LAN8720A PHY (MDIO slave + RMII wire loopback + fault inject)
//
// Tests:
//   1. LAN8720A hardware reset + Clause-22 MDIO link/speed auto-detection
//   2. NetBSD/virt68k VirtIO-MMIO v2 LE register probing, MAC & Link Config IRQ
//   3. 42-byte ARP short-frame auto-pad (60B+4B FCS) over 3-desc TX scatter-
//      gather -> RMII 1.2 toggling CRS_DV loopback -> 2-desc ETHER_ALIGN=2 RX
//   4. Full 128-byte IPv4/UDP Ethernet frame round-trip + Goldfish PIC IRQ
//   5. Hardware CRC-32 error rejection (1-bit wire flip drops corrupted frame)
//   6. Dynamic 10BASE-T MDIO auto-negotiation switch + 10M RMII frame loopback
//   7. Concurrent MC68030 CPU + vioif Ethernet DMA SDRAM arbitration check
// ============================================================================
`timescale 1ns/1ps

module tb_jes16_eth_virtio;
    reg         clk_50m     = 1'b0;
    reg         rst_n       = 1'b0;
    reg         cpu_isolate = 1'b0;

    // MC68030 Bus
    reg  [31:0] fpga_a      = 32'h0;
    reg  [31:0] fpga_d_in   = 32'h0;
    wire [31:0] fpga_d_out;
    wire        fpga_d_oe;
    reg         fpga_rw     = 1'b1;
    reg         fpga_as_n   = 1'b1;
    reg         fpga_ds_n   = 1'b1;
    reg  [1:0]  fpga_siz    = 2'b00;
    reg  [2:0]  fpga_fc     = 3'b101;
    wire        fpga_data_dir;
    wire        fpga_data_oe_n;
    wire        fpga_dsack0_n;
    wire        fpga_dsack1_n;
    wire        fpga_berr_n;
    wire [2:0]  fpga_ipl_n;
    wire        fpga_br_n;
    wire        fpga_cpu_halt_n;
    wire        fpga_avec_n;

    // Shared 32-bit Big-Endian SDRAM Model (64 KB = 16384 words)
    wire        sdram_req;
    wire        sdram_we;
    wire [24:0] sdram_word_addr;
    wire [3:0]  sdram_be;
    wire [31:0] sdram_wdata;
    reg  [31:0] sdram_rdata = 32'h0;
    reg         sdram_ack   = 1'b0;

    // RMII & MDIO physical wires
    wire        eth_rst_n;
    wire        eth_txen;
    wire [1:0]  eth_txd;
    reg         inject_crc_corrupt = 1'b0;
    reg         inject_rxer        = 1'b0;
    reg  [15:0] txen_dibit_seen    = 16'd0;
    reg         txen_d1            = 1'b0;

    // Loopback TX -> RX with optional 1-bit wire corruption & REAL IEEE 802.3u RMII 1.2 toggling CRS_DV EOF!
    reg  [2:0]  eof_toggle_cnt = 3'd0;
    always @(posedge clk_50m) begin
        if (!rst_n) eof_toggle_cnt <= 3'd0;
        else if (txen_d1 && !eth_txen) eof_toggle_cnt <= 3'd4; // 4 dibits of 25 MHz 0,1,0,1 CRS_DV toggle!
        else if (eof_toggle_cnt > 3'd0) eof_toggle_cnt <= eof_toggle_cnt - 3'd1;
    end
    wire        corrupt_now = inject_crc_corrupt && eth_txen && (txen_dibit_seen == 16'd60);
    wire [1:0]  eth_rxd     = eth_txen ? (eth_txd ^ (corrupt_now ? 2'b01 : 2'b00)) : 2'b00;
    wire        eth_crs_dv  = eth_txen ? 1'b1 : (eof_toggle_cnt > 3'd0 ? eof_toggle_cnt[0] : 1'b0);
    wire        eth_rxer    = inject_rxer;

    wire        eth_mdc;
    wire        eth_mdio_o;
    wire        eth_mdio_oe;
    reg         phy_mdio_out = 1'b1;
    wire        eth_mdio_i   = eth_mdio_oe ? eth_mdio_o : phy_mdio_out;

    wire        eth_link_up;
    wire        eth_speed_100;
    wire        eth_full_duplex;
    wire [15:0] eth_tx_ok_cnt;
    wire [15:0] eth_rx_ok_cnt;
    wire [15:0] eth_rx_crc_err_cnt;

    always #10 clk_50m = ~clk_50m; // 50.000 MHz

    jes16_virt68k_eth_soc #(
        .PHY_RST_CYCLES(30),       // Fast reset in simulation
        .MDIO_POLL_CYCLES(80),     // Fast MDIO polling in simulation
        .MMIO_LE_SWAP(1'b1),       // Strict OASIS VirtIO-MMIO v2 LE on BE MC68030
        .MAC_ADDR(48'h02_4A_45_53_16_01)
    ) dut (
        .clk_50m(clk_50m),
        .rst_n(rst_n),
        .cpu_isolate(cpu_isolate),
        .fpga_a(fpga_a),
        .fpga_d_in(fpga_d_in),
        .fpga_d_out(fpga_d_out),
        .fpga_d_oe(fpga_d_oe),
        .fpga_rw(fpga_rw),
        .fpga_as_n(fpga_as_n),
        .fpga_ds_n(fpga_ds_n),
        .fpga_siz(fpga_siz),
        .fpga_fc(fpga_fc),
        .fpga_data_dir(fpga_data_dir),
        .fpga_data_oe_n(fpga_data_oe_n),
        .fpga_dsack0_n(fpga_dsack0_n),
        .fpga_dsack1_n(fpga_dsack1_n),
        .fpga_berr_n(fpga_berr_n),
        .fpga_ipl_n(fpga_ipl_n),
        .fpga_br_n(fpga_br_n),
        .fpga_cpu_halt_n(fpga_cpu_halt_n),
        .fpga_avec_n(fpga_avec_n),
        .sdram_req(sdram_req),
        .sdram_we(sdram_we),
        .sdram_word_addr(sdram_word_addr),
        .sdram_be(sdram_be),
        .sdram_wdata(sdram_wdata),
        .sdram_rdata(sdram_rdata),
        .sdram_ack(sdram_ack),
        .ext_irq_other(8'h00),
        .tty_tx_valid(),
        .tty_tx_data(),
        .eth_rst_n(eth_rst_n),
        .eth_txen(eth_txen),
        .eth_txd(eth_txd),
        .eth_rxd(eth_rxd),
        .eth_crs_dv(eth_crs_dv),
        .eth_rxer(eth_rxer),
        .eth_mdc(eth_mdc),
        .eth_mdio_i(eth_mdio_i),
        .eth_mdio_o(eth_mdio_o),
        .eth_mdio_oe(eth_mdio_oe),
        .eth_link_up(eth_link_up),
        .eth_speed_100(eth_speed_100),
        .eth_full_duplex(eth_full_duplex),
        .eth_tx_ok_cnt(eth_tx_ok_cnt),
        .eth_rx_ok_cnt(eth_rx_ok_cnt),
        .eth_rx_crc_err_cnt(eth_rx_crc_err_cnt)
    );

    // Track TX dibits for deterministic CRC bit-flip injection
    always @(posedge clk_50m) begin
        txen_d1 <= eth_txen;
        if (!eth_txen)
            txen_dibit_seen <= 16'd0;
        else
            txen_dibit_seen <= txen_dibit_seen + 16'd1;
    end

    // ------------------------------------------------------------------------
    // Behavioral 64 KB Big-Endian 32-bit SDRAM Model (1-cycle ack)
    // ------------------------------------------------------------------------
    reg [31:0] sdram [0:16383];
    integer si;
    always @(posedge clk_50m) begin
        sdram_ack <= 1'b0;
        if (sdram_req && !sdram_ack) begin
            if (sdram_word_addr[24:14] !== 11'h600 && !(sdram_word_addr >= 25'h0000C00 && sdram_word_addr < 25'h0000C10))
                fail("network DMA left the buffers above 64 MB");
            if (sdram_we) begin
                if (sdram_be[3]) sdram[sdram_word_addr[13:0]][31:24] <= sdram_wdata[31:24];
                if (sdram_be[2]) sdram[sdram_word_addr[13:0]][23:16] <= sdram_wdata[23:16];
                if (sdram_be[1]) sdram[sdram_word_addr[13:0]][15:8]  <= sdram_wdata[15:8];
                if (sdram_be[0]) sdram[sdram_word_addr[13:0]][7:0]   <= sdram_wdata[7:0];
            end else begin
                sdram_rdata <= sdram[sdram_word_addr[13:0]];
            end
            sdram_ack <= 1'b1;
        end
    end

    // ------------------------------------------------------------------------
    // Behavioral Microchip LAN8720A Clause-22 MDIO Slave Model (PHYAD = 0)
    // ------------------------------------------------------------------------
    reg [15:0] phy_reg_bmsr = 16'h782D; // Link Up (bit 2=1), Auto-neg complete (bit 5=1)
    reg [15:0] phy_reg_scsr = 16'h1058; // Autodone (bit 12=1), 100BASE-TX Full Duplex ([4:2]=110)

    reg [5:0]  mdio_s_cnt   = 6'd0;
    reg [13:0] mdio_s_hdr   = 14'd0;
    reg [15:0] mdio_s_resp  = 16'hFFFF;
    reg        mdio_s_act   = 1'b0;

    always @(posedge eth_mdc or negedge eth_rst_n) begin
        if (!eth_rst_n) begin
            mdio_s_cnt   <= 6'd0;
            mdio_s_act   <= 1'b0;
            phy_mdio_out <= 1'b1;
        end else begin
            if (!mdio_s_act) begin
                if (eth_mdio_oe && eth_mdio_o == 1'b0) begin
                    // Start bit '0' of ST=01 detected after preamble 1s!
                    mdio_s_act <= 1'b1;
                    mdio_s_cnt <= 6'd1;
                    mdio_s_hdr <= {13'd0, 1'b0};
                end
            end else begin
                if (mdio_s_cnt < 6'd14) begin
                    mdio_s_hdr <= {mdio_s_hdr[12:0], eth_mdio_o};
                    mdio_s_cnt <= mdio_s_cnt + 6'd1;
                    if (mdio_s_cnt == 6'd13) begin
                        // Complete ST(2)+OP(2)+PHYAD(5)+REGAD(5) just captured!
                        // Next bit (cnt=14) is TA[0] (Z), cnt=15 is TA[1] ('0' driven by PHY)
                        case ({mdio_s_hdr[3:0], eth_mdio_o})
                            5'd1:    mdio_s_resp <= phy_reg_bmsr;
                            5'd31:   mdio_s_resp <= phy_reg_scsr;
                            default: mdio_s_resp <= 16'h0007; // LAN8720A OUI ID
                        endcase
                    end
                end else if (mdio_s_cnt == 6'd14) begin
                    // TA cycle 0: PHY drives '0' on falling edge for TA cycle 1
                    phy_mdio_out <= 1'b0;
                    mdio_s_cnt   <= mdio_s_cnt + 6'd1;
                end else if (mdio_s_cnt >= 6'd15 && mdio_s_cnt <= 6'd30) begin
                    // Present MSB-first 16-bit data for MAC to sample on next rising edge
                    phy_mdio_out <= mdio_s_resp[30 - mdio_s_cnt];
                    mdio_s_cnt   <= mdio_s_cnt + 6'd1;
                end else begin
                    phy_mdio_out <= 1'b1;
                    mdio_s_act   <= 1'b0;
                    mdio_s_cnt   <= 6'd0;
                end
            end
        end
    end

    // ------------------------------------------------------------------------
    // Helpers: Big-Endian MC68030 Bus Cycles + Little-Endian VirtIO Accessors
    // ------------------------------------------------------------------------
    function [31:0] bswap32;
        input [31:0] v;
        begin
            bswap32 = {v[7:0], v[15:8], v[23:16], v[31:24]};
        end
    endfunction

    task cpu_write32;
        input [31:0] addr;
        input [31:0] data;
        begin
            @(posedge clk_50m);
            fpga_a    <= addr;
            fpga_d_in <= data;
            fpga_rw   <= 1'b0;
            fpga_siz  <= 2'b00;
            fpga_fc   <= 3'b101;
            fpga_as_n <= 1'b0;
            fpga_ds_n <= 1'b0;
            @(posedge clk_50m); #1;
            while (fpga_dsack0_n && fpga_dsack1_n && fpga_berr_n) begin
                @(posedge clk_50m); #1;
            end
            @(posedge clk_50m);
            fpga_as_n <= 1'b1;
            fpga_ds_n <= 1'b1;
            @(posedge clk_50m); #1;
        end
    endtask

    task cpu_read32;
        input  [31:0] addr;
        output [31:0] data;
        begin
            @(posedge clk_50m);
            fpga_a    <= addr;
            fpga_rw   <= 1'b1;
            fpga_siz  <= 2'b00;
            fpga_fc   <= 3'b101;
            fpga_as_n <= 1'b0;
            fpga_ds_n <= 1'b0;
            @(posedge clk_50m); #1;
            while (fpga_dsack0_n && fpga_dsack1_n && fpga_berr_n) begin
                @(posedge clk_50m); #1;
            end
            data = fpga_d_out;
            @(posedge clk_50m);
            fpga_as_n <= 1'b1;
            fpga_ds_n <= 1'b1;
            @(posedge clk_50m); #1;
        end
    endtask

    // NetBSD virtio_mmio.c Little-Endian MMIO helpers (htole32 / le32toh)
    localparam [31:0] VIO_NET_BASE = 32'hFF01_0200;
    localparam [31:0] GFPIC_BASE   = 32'hFF00_0000;

    task vio_write_le32;
        input [8:0]  off;
        input [31:0] host_val;
        begin
            cpu_write32(VIO_NET_BASE + {23'd0, off}, bswap32(host_val));
        end
    endtask

    task vio_read_le32;
        input  [8:0]  off;
        output [31:0] host_val;
        reg    [31:0] raw;
        begin
            cpu_read32(VIO_NET_BASE + {23'd0, off}, raw);
            host_val = bswap32(raw);
        end
    endtask

    // Direct Big-Endian SDRAM byte/LE16/LE32 helpers (modeling NetBSD kernel memory writes)
    task sdram_put_byte;
        input [31:0] baddr;
        input [7:0]  val;
        begin
            case (baddr[1:0])
                2'd0: sdram[baddr[15:2]][31:24] = val;
                2'd1: sdram[baddr[15:2]][23:16] = val;
                2'd2: sdram[baddr[15:2]][15:8]  = val;
                2'd3: sdram[baddr[15:2]][7:0]   = val;
            endcase
        end
    endtask

    function [7:0] sdram_get_byte;
        input [31:0] baddr;
        begin
            case (baddr[1:0])
                2'd0: sdram_get_byte = sdram[baddr[15:2]][31:24];
                2'd1: sdram_get_byte = sdram[baddr[15:2]][23:16];
                2'd2: sdram_get_byte = sdram[baddr[15:2]][15:8];
                2'd3: sdram_get_byte = sdram[baddr[15:2]][7:0];
            endcase
        end
    endfunction

    task sdram_put_le16;
        input [31:0] baddr;
        input [15:0] val;
        begin
            sdram_put_byte(baddr,     val[7:0]);
            sdram_put_byte(baddr + 1, val[15:8]);
        end
    endtask

    function [15:0] sdram_get_le16;
        input [31:0] baddr;
        begin
            sdram_get_le16 = {sdram_get_byte(baddr + 1), sdram_get_byte(baddr)};
        end
    endfunction

    task sdram_put_le32;
        input [31:0] baddr;
        input [31:0] val;
        begin
            sdram_put_byte(baddr,     val[7:0]);
            sdram_put_byte(baddr + 1, val[15:8]);
            sdram_put_byte(baddr + 2, val[23:16]);
            sdram_put_byte(baddr + 3, val[31:24]);
        end
    endtask

    function [31:0] sdram_get_le32;
        input [31:0] baddr;
        begin
            sdram_get_le32 = {
                sdram_get_byte(baddr + 3),
                sdram_get_byte(baddr + 2),
                sdram_get_byte(baddr + 1),
                sdram_get_byte(baddr)
            };
        end
    endfunction

    // Write a 16-byte VirtIO Split-Virtqueue descriptor
    task put_vring_desc;
        input [31:0] desc_base;
        input [15:0] idx;
        input [31:0] buf_addr;
        input [31:0] buf_len;
        input [15:0] flags;
        input [15:0] next_idx;
        reg   [31:0] a;
        begin
            a = desc_base + ({16'd0, idx} << 4);
            sdram_put_le32(a + 0,  buf_addr);
            sdram_put_le32(a + 4,  32'd0);
            sdram_put_le32(a + 8,  buf_len);
            sdram_put_le16(a + 12, flags);
            sdram_put_le16(a + 14, next_idx);
        end
    endtask

    // Memory map for RXQ (Q0) and TXQ (Q1) inside 64 KB test SDRAM
    localparam [31:0] RX_DESC  = 32'h0600_0100;
    localparam [31:0] RX_AVAIL = 32'h0600_0200;
    localparam [31:0] RX_USED  = 32'h0600_0300;
    localparam [31:0] TX_DESC  = 32'h0600_0400;
    localparam [31:0] TX_AVAIL = 32'h0600_0500;
    localparam [31:0] TX_USED  = 32'h0600_0600;

    localparam [31:0] TX_HDR_BUF  = 32'h0600_1000;
    localparam [31:0] TX_ETH_HDR  = 32'h0600_1040;
    localparam [31:0] TX_PAYLOAD  = 32'h0600_1080;
    localparam [31:0] RX_HDR_BUF  = 32'h0600_2000;
    localparam [31:0] RX_DATA_BUF = 32'h0600_2042; // Deliberately 2-byte unaligned (NetBSD ETHER_ALIGN=2!)

    reg [7:0] expected_frame [0:255];
    reg [31:0] rv, rv2, cfg0, cfg1;
    integer i, timeout, errors;

    task fail;
        input [799:0] msg;
        begin
            $display("  [FAIL] %0s", msg);
            errors = errors + 1;
        end
    endtask

    initial begin
        errors = 0;
        for (si = 0; si < 16384; si = si + 1)
            sdram[si] = 32'h0000_0000;

        // Release global reset
        rst_n = 1'b0;
        repeat (5) @(posedge clk_50m);
        if (eth_rst_n !== 1'b0) fail("LAN8720A eth_rst_n must be held low during reset");
        rst_n = 1'b1;

        // --------------------------------------------------------------------
        // TEST 1: LAN8720A Hardware Reset + Clause-22 MDIO Link/Speed Polling
        // --------------------------------------------------------------------
        timeout = 0;
        while ((!eth_link_up || !eth_speed_100 || !eth_full_duplex) && timeout < 6000) begin
            @(posedge clk_50m);
            timeout = timeout + 1;
        end
        if (!eth_link_up || !eth_speed_100 || !eth_full_duplex || !eth_rst_n)
            fail("MDIO auto-poll failed to bring up 100M FD link");
        else
            $display("  [PASS] LAN8720A reset pulse + Clause-22 MDIO auto-detected 100BASE-TX FD link");

        // --------------------------------------------------------------------
        // TEST 2: NetBSD/virt68k VirtIO-MMIO v2 Probing, Config & Feature Setup
        // --------------------------------------------------------------------
        vio_read_le32(9'h000, rv);  if (rv !== 32'h7472_6976) fail("VirtIO MagicValue != 'virt'");
        vio_read_le32(9'h004, rv);  if (rv !== 32'h0000_0002) fail("VirtIO Version != 2");
        vio_read_le32(9'h008, rv);  if (rv !== 32'h0000_0001) fail("VirtIO DeviceID != 1 (NET)");
        vio_read_le32(9'h00C, rv);  if (rv !== 32'h4A45_5316) fail("VirtIO VendorID != JES16");

        // Verify DeviceFeatures (MAC | STATUS | VERSION_1)
        vio_write_le32(9'h014, 32'd0);
        vio_read_le32 (9'h010, rv);
        if (rv !== 32'h0001_0020) fail("VirtIO DeviceFeatures[0] mismatch");
        vio_write_le32(9'h014, 32'd1);
        vio_read_le32 (9'h010, rv);
        if (rv !== 32'h0000_0001) fail("VirtIO DeviceFeatures[1] missing VERSION_1");

        // Verify byte-addressed MAC (02:4A:45:53:16:01) & LE16 Link Status = 0x0001
        cpu_read32(VIO_NET_BASE + 32'h100, cfg0);
        cpu_read32(VIO_NET_BASE + 32'h104, cfg1);
        if (cfg0 !== 32'h024A_4553 || cfg1 !== 32'h1601_0100)
            fail("virtio_net_config MAC/Status mismatch");

        // Full NetBSD vioif(4) VirtIO 1.2 driver initialization sequence
        vio_write_le32(9'h070, 32'h00);       // Reset
        vio_write_le32(9'h070, 32'h03);       // ACKNOWLEDGE | DRIVER
        vio_write_le32(9'h024, 32'd0); vio_write_le32(9'h020, 32'h0001_0020);
        vio_write_le32(9'h024, 32'd1); vio_write_le32(9'h020, 32'h0000_0001);
        vio_write_le32(9'h070, 32'h0B);       // FEATURES_OK

        // Setup Queue 0 (RXQ, size=8)
        vio_write_le32(9'h030, 32'd0);
        vio_read_le32 (9'h034, rv); if (rv !== 32'd64) fail("QueueNumMax != 64");
        vio_write_le32(9'h038, 32'd8);
        vio_write_le32(9'h080, RX_DESC);
        vio_write_le32(9'h090, RX_AVAIL);
        vio_write_le32(9'h0A0, RX_USED);
        vio_write_le32(9'h044, 32'd1);        // QueueReady = 1

        // Setup Queue 1 (TXQ, size=8)
        vio_write_le32(9'h030, 32'd1);
        vio_write_le32(9'h038, 32'd8);
        vio_write_le32(9'h080, TX_DESC);
        vio_write_le32(9'h090, TX_AVAIL);
        vio_write_le32(9'h0A0, TX_USED);
        vio_write_le32(9'h044, 32'd1);        // QueueReady = 1

        // Enable Goldfish PIC #1 (0xFF00_1000, IPL 2) bit 1 (vioif0 Ethernet IRQ) and set DRIVER_OK
        cpu_write32(GFPIC_BASE + 32'h1010, 32'h0000_0002);
        vio_write_le32(9'h070, 32'h0F);       // DRIVER_OK
        $display("  [PASS] NetBSD/virt68k VirtIO-MMIO v2 probe, MAC=02:4A:45:53:16:01 & queue init");

        // --------------------------------------------------------------------
        // TEST 3: 42-Byte Short ARP Frame (Auto-Padded to 60B + 4B IEEE CRC-32)
        //         3-Descriptor TX Chain -> RMII Loopback -> 2-Desc ETHER_ALIGN=2 RX
        // --------------------------------------------------------------------
        // Build 42-byte ARP Request (14B Ethernet header + 28B ARP)
        // Dst: FF:FF:FF:FF:FF:FF, Src: 02:4A:45:53:16:01, Type: 0x0806
        for (i = 0; i < 6; i = i + 1) expected_frame[i] = 8'hFF;
        expected_frame[6]  = 8'h02; expected_frame[7]  = 8'h4A;
        expected_frame[8]  = 8'h45; expected_frame[9]  = 8'h53;
        expected_frame[10] = 8'h16; expected_frame[11] = 8'h01;
        expected_frame[12] = 8'h08; expected_frame[13] = 8'h06; // ARP
        for (i = 14; i < 42; i = i + 1) expected_frame[i] = 8'hA0 + i[7:0];
        for (i = 42; i < 60; i = i + 1) expected_frame[i] = 8'h00; // Expected MAC auto-pad!

        // Populate TX buffers in Big-Endian SDRAM
        for (i = 0; i < 12; i = i + 1) sdram_put_byte(TX_HDR_BUF + i, 8'h00);
        for (i = 0; i < 14; i = i + 1) sdram_put_byte(TX_ETH_HDR + i, expected_frame[i]);
        for (i = 0; i < 28; i = i + 1) sdram_put_byte(TX_PAYLOAD + i, expected_frame[14 + i]);

        // Pre-fill RX buffers with 0xCC sentinel to catch any missed byte writes
        for (i = 0; i < 12; i = i + 1) sdram_put_byte(RX_HDR_BUF + i, 8'hCC);
        for (i = 0; i < 64; i = i + 1) sdram_put_byte(RX_DATA_BUF + i, 8'hCC);

        // Post 2-descriptor RX chain (Desc 0 = 12B hdr, Desc 1 = 1520B unaligned ETHER_ALIGN=2 buf)
        put_vring_desc(RX_DESC, 16'd0, RX_HDR_BUF,  32'd12,   16'h0003, 16'd1); // NEXT|WRITE
        put_vring_desc(RX_DESC, 16'd1, RX_DATA_BUF, 32'd1520, 16'h0002, 16'd0); // WRITE
        sdram_put_le16(RX_AVAIL + 4, 16'd0);  // avail.ring[0] = head 0
        sdram_put_le16(RX_AVAIL + 2, 16'd1);  // avail.idx = 1

        // Post 3-descriptor TX scatter-gather chain
        put_vring_desc(TX_DESC, 16'd0, TX_HDR_BUF, 32'd12, 16'h0001, 16'd1); // NEXT
        put_vring_desc(TX_DESC, 16'd1, TX_ETH_HDR, 32'd14, 16'h0001, 16'd2); // NEXT
        put_vring_desc(TX_DESC, 16'd2, TX_PAYLOAD, 32'd28, 16'h0000, 16'd0); // END
        sdram_put_le16(TX_AVAIL + 4, 16'd0);  // avail.ring[0] = head 0
        sdram_put_le16(TX_AVAIL + 2, 16'd1);  // avail.idx = 1

        // Kick TXQ (Queue 1)!
        vio_write_le32(9'h050, 32'd1);

        // Wait until RX used.idx reaches 1 (TX DMA -> RMII TX -> Wire -> RMII RX -> RX DMA!)
        timeout = 0;
        while (sdram_get_le16(RX_USED + 2) != 16'd1 && timeout < 6000) begin
            @(posedge clk_50m);
            timeout = timeout + 1;
        end
        if (sdram_get_le16(RX_USED + 2) !== 16'd1)
            fail("Timeout waiting for 42B ARP TX->RMII->RX DMA completion");

        // Verify MC68030 IRQ via Goldfish PIC!
        if (fpga_ipl_n !== 3'b101)
            fail("MC68030 /IPL did not assert on vioif Used Buffer IRQ");
        vio_read_le32(9'h060, rv);
        if (rv[0] !== 1'b1)
            fail("InterruptStatus[0] not set after RX/TX completion");
        vio_write_le32(9'h064, 32'h0000_0003); // ACK interrupts
        @(posedge clk_50m); #1;
        if (fpga_ipl_n !== 3'b111)
            fail("MC68030 /IPL did not clear after InterruptACK");

        // Verify TX used entry and RX used entry (12B hdr + 60B auto-padded Ethernet frame = 72B)
        if (sdram_get_le16(TX_USED + 2) !== 16'd1 || sdram_get_le32(TX_USED + 8) !== 32'd0)
            fail("TX used ring entry mismatch");
        if (sdram_get_le32(RX_USED + 4) !== 32'd0 || sdram_get_le32(RX_USED + 8) !== 32'd72)
            fail("RX used ring len != 72 (12B hdr + 60B padded ARP)");

        // Byte-for-byte check of 12B zeroed virtio_net_hdr + 60B padded frame at ETHER_ALIGN=2
        for (i = 0; i < 12; i = i + 1)
            if (sdram_get_byte(RX_HDR_BUF + i) !== 8'h00)
                fail("RX virtio_net_hdr_v1 non-zero byte");
        for (i = 0; i < 60; i = i + 1)
            if (sdram_get_byte(RX_DATA_BUF + i) !== expected_frame[i])
                fail("RX ARP payload/pad byte mismatch at ETHER_ALIGN=2");
        if (errors == 0)
            $display("  [PASS] 42B ARP scatter-gather TX -> 60B+CRC RMII loopback -> ETHER_ALIGN=2 RX & PIC IRQ");

        // --------------------------------------------------------------------
        // TEST 4: 128-Byte IPv4/UDP Frame + Concurrent MC68030 CPU SDRAM Access
        // --------------------------------------------------------------------
        for (i = 0; i < 128; i = i + 1) begin
            expected_frame[i] = (i * 8'h1D) ^ 8'h5A;
            sdram_put_byte(TX_PAYLOAD + i, expected_frame[i]);
            sdram_put_byte(RX_DATA_BUF + i, 8'hEE);
        end
        put_vring_desc(RX_DESC, 16'd2, RX_HDR_BUF,  32'd12,   16'h0003, 16'd3);
        put_vring_desc(RX_DESC, 16'd3, RX_DATA_BUF, 32'd1520, 16'h0002, 16'd0);
        sdram_put_le16(RX_AVAIL + 6, 16'd2);
        sdram_put_le16(RX_AVAIL + 2, 16'd2);

        put_vring_desc(TX_DESC, 16'd3, TX_HDR_BUF, 32'd12,  16'h0001, 16'd4);
        put_vring_desc(TX_DESC, 16'd4, TX_PAYLOAD, 32'd128, 16'h0000, 16'd0);
        sdram_put_le16(TX_AVAIL + 6, 16'd3);
        sdram_put_le16(TX_AVAIL + 2, 16'd2);

        vio_write_le32(9'h050, 32'd1); // Kick TXQ

        // Hammer SDRAM from MC68030 concurrently while vioif DMA & RMII run!
        for (i = 0; i < 16; i = i + 1) begin
            cpu_write32(32'h0000_3000 + (i << 2), 32'hCAFE_0000 + i);
            cpu_read32 (32'h0000_3000 + (i << 2), rv2);
            if (rv2 !== (32'hCAFE_0000 + i))
                fail("Concurrent CPU SDRAM readback corrupted during Ethernet DMA");
        end

        timeout = 0;
        while (sdram_get_le16(RX_USED + 2) != 16'd2 && timeout < 8000) begin
            @(posedge clk_50m);
            timeout = timeout + 1;
        end
        if (sdram_get_le16(RX_USED + 2) !== 16'd2 || sdram_get_le32(RX_USED + 16) !== 32'd140)
            fail("128B frame RX used len != 140 (12B hdr + 128B frame)");
        for (i = 0; i < 128; i = i + 1)
            if (sdram_get_byte(RX_DATA_BUF + i) !== expected_frame[i])
                fail("128B IPv4/UDP frame payload mismatch");
        vio_write_le32(9'h064, 32'h0000_0003);
        if (errors == 0)
            $display("  [PASS] 128B IPv4/UDP frame round-trip + concurrent MC68030/DMA SDRAM arbitration");

        // --------------------------------------------------------------------
        // TEST 5: IEEE 802.3 CRC-32 Hardware Error Rejection (1-Bit Wire Flip)
        // --------------------------------------------------------------------
        put_vring_desc(RX_DESC, 16'd4, RX_HDR_BUF,  32'd12,   16'h0003, 16'd5);
        put_vring_desc(RX_DESC, 16'd5, RX_DATA_BUF, 32'd1520, 16'h0002, 16'd0);
        sdram_put_le16(RX_AVAIL + 8, 16'd4);
        sdram_put_le16(RX_AVAIL + 2, 16'd3);

        sdram_put_le16(TX_AVAIL + 8, 16'd3); // Reuse 128B TX chain
        sdram_put_le16(TX_AVAIL + 2, 16'd3);

        inject_crc_corrupt = 1'b1;
        vio_write_le32(9'h050, 32'd1);

        timeout = 0;
        while (eth_rx_crc_err_cnt == 16'd0 && timeout < 6000) begin
            @(posedge clk_50m);
            timeout = timeout + 1;
        end
        inject_crc_corrupt = 1'b0;
        repeat (50) @(posedge clk_50m);

        if (eth_rx_crc_err_cnt !== 16'd1)
            fail("Corrupted 1-bit wire flip was not caught by IEEE 802.3 CRC-32");
        if (sdram_get_le16(RX_USED + 2) !== 16'd2 || eth_rx_ok_cnt !== 16'd2)
            fail("Corrupted Ethernet frame leaked into RX used ring!");
        vio_write_le32(9'h064, 32'h0000_0003);
        $display("  [PASS] IEEE 802.3 CRC-32 rejected 1-bit wire error (rx_crc_err_cnt=1, 0 leaked)");

        // --------------------------------------------------------------------
        // TEST 6: Dynamic MDIO 10BASE-T Auto-Negotiation Switch + 10M Loopback
        // --------------------------------------------------------------------
        phy_reg_scsr = 16'h1054; // Autodone=1, 10BASE-T Full Duplex ([4:2]=101)
        timeout = 0;
        while (eth_speed_100 && timeout < 6000) begin
            @(posedge clk_50m);
            timeout = timeout + 1;
        end
        if (eth_speed_100 !== 1'b0)
            fail("MDIO poller did not switch MAC to 10BASE-T");

        // Send 64-byte frame at 10BASE-T (10 clk_50m cycles per dibit) into RX desc 4 already posted!
        for (i = 0; i < 64; i = i + 1) begin
            expected_frame[i] = 8'h30 + i[7:0];
            sdram_put_byte(TX_PAYLOAD + i, expected_frame[i]);
            sdram_put_byte(RX_DATA_BUF + i, 8'hAA);
        end
        put_vring_desc(TX_DESC, 16'd5, TX_HDR_BUF, 32'd12, 16'h0001, 16'd6);
        put_vring_desc(TX_DESC, 16'd6, TX_PAYLOAD, 32'd64, 16'h0000, 16'd0);
        sdram_put_le16(TX_AVAIL + 10, 16'd5);
        sdram_put_le16(TX_AVAIL + 2,  16'd4);
        vio_write_le32(9'h050, 32'd1);

        timeout = 0;
        while (sdram_get_le16(RX_USED + 2) != 16'd3 && timeout < 12000) begin
            @(posedge clk_50m);
            timeout = timeout + 1;
        end
        if (sdram_get_le16(RX_USED + 2) !== 16'd3 || sdram_get_le32(RX_USED + 24) !== 32'd76)
            fail("10BASE-T 64B frame RX used len != 76 (12B hdr + 64B frame)");
        for (i = 0; i < 64; i = i + 1)
            if (sdram_get_byte(RX_DATA_BUF + i) !== expected_frame[i])
                fail("10BASE-T 64B payload byte mismatch");
        if (errors == 0)
            $display("  [PASS] Dynamic MDIO 10BASE-T speed switch + 64B frame loopback verified");

        // --------------------------------------------------------------------
        // TEST 7: Link-Down Config-Change Notification IRQ (VirtIO ConfigGen)
        // --------------------------------------------------------------------
        vio_write_le32(9'h064, 32'h0000_0003);
        vio_read_le32 (9'h0FC, rv); // Capture ConfigGeneration before link drop
        phy_reg_bmsr = 16'h7809;    // Link Down (bit 2 = 0)
        timeout = 0;
        while (eth_link_up && timeout < 6000) begin
            @(posedge clk_50m);
            timeout = timeout + 1;
        end
        vio_read_le32(9'h0FC, rv2);
        vio_read_le32(9'h060, cfg0);
        cpu_read32(VIO_NET_BASE + 32'h104, cfg1);
        if (eth_link_up !== 1'b0 || rv2 !== (rv + 32'd1) || cfg0[1] !== 1'b1 || cfg1[15:0] !== 16'h0000)
            fail("Link-down ConfigGeneration / InterruptStatus[1] / VIRTIO_NET_S_LINK_UP failed");
        else
            $display("  [PASS] Link-down ConfigGeneration bump + VIRTIO_MMIO_INT_CONFIG IRQ verified");

        if (errors == 0) begin
            $display("ALL JES-16 NETBSD/VIRT68K ETHERNET (RMII + MDIO + VIOIF DMA) TESTS PASSED!");
            $finish;
        end else begin
            $display("FAILED with %0d error(s)", errors);
            $fatal(1);
        end
    end
endmodule
