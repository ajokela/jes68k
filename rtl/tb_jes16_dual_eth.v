// ============================================================================
// JES-16 (jes68k) — Dual-NIC NetBSD/virt68k (vioif0 + vioif1) Cross-Port Test
// Verifies:
//   1. Single shared Clause-22 MDIO bus polls BOTH LAN8720A PHYs simultaneously:
//        * U_ETH  (PHYAD=0): 100BASE-TX Full Duplex
//        * U_ETH1 (PHYAD=1): 100BASE-TX Full Duplex (independent link status)
//   2. Cross-port RJ45 patch cable (J_ETH0 TX -> J_ETH1 RX, J_ETH1 TX -> J_ETH0 RX)
//      proves full-duplex simultaneous dual-NIC operation (NetBSD router/bridge!):
//        * vioif0 (MAC 02:4A:45:53:16:01) transmits 64B frame -> vioif1 receives!
//        * vioif1 (MAC 02:4A:45:53:16:02) replies 64B frame  -> vioif0 receives!
// ============================================================================
`timescale 1ns/1ps

module tb_jes16_dual_eth;
    reg clk = 1'b0;
    reg rst_n = 1'b0;
    always #10 clk = ~clk;

    // Shared MDIO bus with TWO independent LAN8720A PHY slaves (PHYAD=0 & PHYAD=1)
    wire eth_rst_n, eth_mdc, mdio_o, mdio_oe;
    reg  phy0_mdio = 1'b1, phy1_mdio = 1'b1;
    wire mdio_i = mdio_oe ? mdio_o : (phy0_mdio & phy1_mdio);

    // Cross-port RMII patch cable: MAC0 TX -> MAC1 RX, MAC1 TX -> MAC0 RX!
    wire       m0_txen, m1_txen;
    wire [1:0] m0_txd,  m1_txd;

    wire l0, s0, fd0, l1, s1, fd1;
    reg        m0_we = 0, m0_start = 0, m0_cons = 0;
    reg [10:0] m0_wa = 0, m0_len = 0, m0_ra = 0;
    reg [7:0]  m0_wd = 0;
    wire       m0_busy, m0_rdy;
    wire [10:0] m0_rlen;
    wire [7:0]  m0_rd;

    reg        m1_we = 0, m1_start = 0, m1_cons = 0;
    reg [10:0] m1_wa = 0, m1_len = 0, m1_ra = 0;
    reg [7:0]  m1_wd = 0;
    wire       m1_busy, m1_rdy;
    wire [10:0] m1_rlen;
    wire [7:0]  m1_rd;

    jes16_eth_rmii_mac #(
        .PHY_RST_CYCLES(20), .MDIO_POLL_CYCLES(40),
        .PHY_ADDR(5'd0), .PHY1_ADDR(5'd1),
        .MDIO_ENABLE(1'b1), .DUAL_PHY_POLL(1'b1)
    ) mac0 (
        .clk_50m(clk), .rst_n(rst_n),
        .eth_rst_n(eth_rst_n), .eth_txen(m0_txen), .eth_txd(m0_txd),
        .eth_rxd(m1_txd), .eth_crs_dv(m1_txen), .eth_rxer(1'b0),
        .eth_mdc(eth_mdc), .eth_mdio_i(mdio_i), .eth_mdio_o(mdio_o), .eth_mdio_oe(mdio_oe),
        .link_up(l0), .speed_100(s0), .full_duplex(fd0),
        .link_up_phy1(l1), .speed_100_phy1(s1), .full_duplex_phy1(fd1),
        .ext_speed_100(1'b1),
        .tx_ram_we(m0_we), .tx_ram_waddr(m0_wa), .tx_ram_wdata(m0_wd),
        .tx_start(m0_start), .tx_len(m0_len), .tx_busy(m0_busy),
        .rx_frame_ready(m0_rdy), .rx_frame_len(m0_rlen),
        .rx_ram_raddr(m0_ra), .rx_ram_rdata(m0_rd), .rx_consume(m0_cons),
        .mdio_req(1'b0), .mdio_write(1'b0), .mdio_reg_addr(5'd0), .mdio_wdata(16'h0),
        .mdio_done(), .mdio_rdata(),
        .tx_ok_cnt(), .rx_ok_cnt(), .rx_crc_err_cnt(), .rx_drop_cnt()
    );

    jes16_eth_rmii_mac #(
        .MDIO_ENABLE(1'b0), .DUAL_PHY_POLL(1'b0)
    ) mac1 (
        .clk_50m(clk), .rst_n(rst_n),
        .eth_rst_n(), .eth_txen(m1_txen), .eth_txd(m1_txd),
        .eth_rxd(m0_txd), .eth_crs_dv(m0_txen), .eth_rxer(1'b0),
        .eth_mdc(), .eth_mdio_i(1'b1), .eth_mdio_o(), .eth_mdio_oe(),
        .link_up(), .speed_100(), .full_duplex(),
        .link_up_phy1(), .speed_100_phy1(), .full_duplex_phy1(),
        .ext_speed_100(s1),
        .tx_ram_we(m1_we), .tx_ram_waddr(m1_wa), .tx_ram_wdata(m1_wd),
        .tx_start(m1_start), .tx_len(m1_len), .tx_busy(m1_busy),
        .rx_frame_ready(m1_rdy), .rx_frame_len(m1_rlen),
        .rx_ram_raddr(m1_ra), .rx_ram_rdata(m1_rd), .rx_consume(m1_cons),
        .mdio_req(1'b0), .mdio_write(1'b0), .mdio_reg_addr(5'd0), .mdio_wdata(16'h0),
        .mdio_done(), .mdio_rdata(),
        .tx_ok_cnt(), .rx_ok_cnt(), .rx_crc_err_cnt(), .rx_drop_cnt()
    );

    // Dual-PHY MDIO slave emulator: responds ONLY when PHYAD matches (0 vs 1)!
    reg [5:0]  scnt = 0;
    reg [13:0] shdr = 0;
    reg [15:0] sresp = 16'hFFFF;
    reg        sact = 0;
    reg [4:0]  sphy = 0;
    reg [15:0] phy0_bmsr = 16'h782D, phy0_scsr = 16'h1058; // PHY0: Up, 100M FD
    reg [15:0] phy1_bmsr = 16'h782D, phy1_scsr = 16'h1058; // PHY1: Up, 100M FD

    always @(posedge eth_mdc or negedge eth_rst_n) begin
        if (!eth_rst_n) begin
            scnt <= 0; sact <= 0; phy0_mdio <= 1; phy1_mdio <= 1;
        end else if (!sact) begin
            if (mdio_oe && mdio_o == 1'b0) begin
                sact <= 1; scnt <= 1; shdr <= 14'd0;
            end
        end else begin
            if (scnt < 6'd14) begin
                shdr <= {shdr[12:0], mdio_o};
                scnt <= scnt + 6'd1;
                if (scnt == 6'd13) begin
                    sphy <= shdr[8:4];
                    if (shdr[8:4] == 5'd0)
                        sresp <= ({shdr[3:0], mdio_o} == 5'd1) ? phy0_bmsr : phy0_scsr;
                    else if (shdr[8:4] == 5'd1)
                        sresp <= ({shdr[3:0], mdio_o} == 5'd1) ? phy1_bmsr : phy1_scsr;
                    else
                        sresp <= 16'hFFFF;
                end
            end else if (scnt == 6'd14) begin
                if (sphy == 5'd0) phy0_mdio <= 1'b0;
                if (sphy == 5'd1) phy1_mdio <= 1'b0;
                scnt <= scnt + 6'd1;
            end else if (scnt >= 6'd15 && scnt <= 6'd30) begin
                if (sphy == 5'd0) phy0_mdio <= sresp[30 - scnt];
                if (sphy == 5'd1) phy1_mdio <= sresp[30 - scnt];
                scnt <= scnt + 6'd1;
            end else begin
                phy0_mdio <= 1'b1; phy1_mdio <= 1'b1;
                sact <= 0; scnt <= 0;
            end
        end
    end

    integer i, t, errors = 0;

    initial begin
        rst_n = 0;
        repeat (5) @(posedge clk);
        rst_n = 1;

        // 1. Wait for shared MDIO bus to discover BOTH PHY0 (PHYAD=0) & PHY1 (PHYAD=1)
        t = 0;
        while ((!l0 || !l1 || !s0 || !s1) && t < 10000) begin @(posedge clk); t = t + 1; end
        if (!l0 || !l1 || !s0 || !s1 || !fd0 || !fd1) begin
            $display("  [FAIL] Shared dual-PHY MDIO poll failed (l0=%0d l1=%0d s0=%0d s1=%0d)", l0, l1, s0, s1);
            errors = errors + 1;
        end else
            $display("  [PASS] Shared MDIO bus independently polled U_ETH (PHYAD=0) & U_ETH1 (PHYAD=1)");

        // 2. Simultaneous full-duplex cross-port transfer (MAC0 -> MAC1 AND MAC1 -> MAC0!)
        for (i = 0; i < 64; i = i + 1) begin
            @(posedge clk);
            m0_we <= 1; m0_wa <= i[10:0]; m0_wd <= 8'h10 + i[7:0];
            m1_we <= 1; m1_wa <= i[10:0]; m1_wd <= 8'hA0 ^ i[7:0];
        end
        @(posedge clk);
        m0_we <= 0; m1_we <= 0;
        m0_len <= 11'd64; m0_start <= 1;
        m1_len <= 11'd64; m1_start <= 1;
        @(posedge clk);
        m0_start <= 0; m1_start <= 0;

        t = 0;
        while ((!m0_rdy || !m1_rdy) && t < 2000) begin @(posedge clk); t = t + 1; end
        if (!m0_rdy || !m1_rdy || m0_rlen !== 11'd64 || m1_rlen !== 11'd64) begin
            $display("  [FAIL] Cross-port full-duplex transfer failed (rdy=%0d/%0d len=%0d/%0d)", m0_rdy, m1_rdy, m0_rlen, m1_rlen);
            errors = errors + 1;
        end else begin
            for (i = 0; i < 64; i = i + 1) begin
                m1_ra <= i[10:0]; m0_ra <= i[10:0];
                @(posedge clk); #1;
                if (m1_rd !== (8'h10 + i[7:0])) errors = errors + 1;
                if (m0_rd !== (8'hA0 ^ i[7:0])) errors = errors + 1;
            end
            if (errors == 0)
                $display("  [PASS] Dual-NIC J_ETH0 <-> J_ETH1 simultaneous 100M full-duplex cross-port verified");
        end

        // 3. Verify independent link drop on PHY1 does NOT affect PHY0!
        phy1_bmsr = 16'h7809; // PHY1 Link Down while PHY0 stays UP
        t = 0;
        while (l1 && t < 10000) begin @(posedge clk); t = t + 1; end
        if (l0 !== 1'b1 || l1 !== 1'b0) begin
            $display("  [FAIL] Independent PHY1 link-down affected PHY0 (l0=%0d l1=%0d)", l0, l1);
            errors = errors + 1;
        end else
            $display("  [PASS] Independent dual-PHY link tracking verified (PHY0=UP, PHY1=DOWN)");

        if (errors == 0) begin
            $display("ALL JES-16 DUAL-NIC (VIOIF0 + VIOIF1 + SHARED MDIO) TESTS PASSED!");
            $finish;
        end else
            $fatal(1);
    end
endmodule
