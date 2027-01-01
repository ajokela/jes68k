// ============================================================================
// JES-16 (jes68k) — Integrated NetBSD/virt68k MC68030 + Ethernet Top SoC
// Connects:
//   1. jes16_m68030_virt68k_bridge  (MC68030RC bus, Goldfish PIC/RTC/TTY)
//   2. Fair 2-Port SDRAM Arbiter    (MC68030 CPU <-> vioif VirtIO DMA)
//   3. jes16_virtio_net_mmio        (VirtIO-MMIO v2 vioif(4) @ 0xFF01_0200)
//   4. jes16_eth_rmii_mac           (IEEE 802.3 10/100 RMII + CRC-32 + MDIO)
//
// Goldfish PIC IRQ bit 2 is wired directly to vioif(4) VirtIO-MMIO IRQ.
// ============================================================================
`timescale 1ns/1ps

module jes16_virt68k_eth_soc #(
    parameter integer PHY_RST_CYCLES   = 5000,
    parameter integer MDIO_POLL_CYCLES = 250000,
    parameter         MMIO_LE_SWAP     = 1'b1,
    parameter [47:0]  MAC_ADDR         = 48'h02_4A_45_53_16_01
) (
    input  wire        clk_50m,
    input  wire        rst_n,
    input  wire        cpu_isolate,

    // MC68030RC translated bus (3.3V side of U_LS1..U_LS6)
    input  wire [31:0] fpga_a,
    input  wire [31:0] fpga_d_in,
    output wire [31:0] fpga_d_out,
    output wire        fpga_d_oe,
    input  wire        fpga_rw,
    input  wire        fpga_as_n,
    input  wire        fpga_ds_n,
    input  wire [1:0]  fpga_siz,
    input  wire [2:0]  fpga_fc,
    output wire        fpga_data_dir,
    output wire        fpga_data_oe_n,
    output wire        fpga_dsack0_n,
    output wire        fpga_dsack1_n,
    output wire        fpga_berr_n,
    output wire [2:0]  fpga_ipl_n,
    output wire        fpga_br_n,
    output wire        fpga_cpu_halt_n,
    output wire        fpga_avec_n,

    // Shared 128 MB 32-bit Big-Endian SDRAM backend port
    output wire        sdram_req,
    output wire        sdram_we,
    output wire [24:0] sdram_word_addr,
    output wire [3:0]  sdram_be,
    output wire [31:0] sdram_wdata,
    input  wire [31:0] sdram_rdata,
    input  wire        sdram_ack,

    // External IRQs (bit 2 overridden internally by vioif Ethernet IRQ)
    input  wire [7:0]  ext_irq_other,
    output wire        tty_tx_valid,
    output wire [7:0]  tty_tx_data,

    // Physical LAN8720A RMII + MDIO pins (ECP5 Bank 1)
    output wire        eth_rst_n,
    output wire        eth_txen,
    output wire [1:0]  eth_txd,
    input  wire [1:0]  eth_rxd,
    input  wire        eth_crs_dv,
    input  wire        eth_rxer,
    output wire        eth_mdc,
    input  wire        eth_mdio_i,
    output wire        eth_mdio_o,
    output wire        eth_mdio_oe,

    // Status & diagnostics (for LED_ETH / testbench inspection)
    output wire        eth_link_up,
    output wire        eth_speed_100,
    output wire        eth_full_duplex,
    output wire [15:0] eth_tx_ok_cnt,
    output wire [15:0] eth_rx_ok_cnt,
    output wire [15:0] eth_rx_crc_err_cnt
);

    // ------------------------------------------------------------------------
    // Internal interconnects
    // ------------------------------------------------------------------------
    wire        cpu_mem_req, cpu_mem_we, cpu_mem_ack;
    wire [24:0] cpu_mem_addr;
    wire [3:0]  cpu_mem_be;
    wire [31:0] cpu_mem_wdata, cpu_mem_rdata;

    wire        dma_mem_req, dma_mem_we, dma_mem_ack;
    wire [24:0] dma_mem_addr;
    wire [3:0]  dma_mem_be;
    wire [31:0] dma_mem_wdata, dma_mem_rdata;

    wire        vio1_cs, vio1_we;
    wire [8:0]  vio1_addr;
    wire [3:0]  vio1_be;
    wire [31:0] vio1_wdata, vio1_rdata;
    wire        vio1_irq;

    wire        mac_tx_ram_we, mac_tx_start, mac_tx_busy;
    wire [10:0] mac_tx_ram_waddr, mac_tx_len;
    wire [7:0]  mac_tx_ram_wdata;

    wire        mac_rx_frame_ready, mac_rx_consume;
    wire [10:0] mac_rx_frame_len, mac_rx_ram_raddr;
    wire [7:0]  mac_rx_ram_rdata;

    // ------------------------------------------------------------------------
    // Fair Non-Preemptive 2-Port SDRAM Arbiter (CPU vs VirtIO Ethernet DMA)
    // ------------------------------------------------------------------------
    localparam [1:0] ARB_IDLE = 2'd0, ARB_CPU = 2'd1, ARB_DMA = 2'd2;
    reg [1:0] arb_state;
    reg       arb_last_dma; // Round-robin tie breaker

    always @(posedge clk_50m or negedge rst_n) begin
        if (!rst_n) begin
            arb_state    <= ARB_IDLE;
            arb_last_dma <= 1'b0;
        end else begin
            case (arb_state)
                ARB_IDLE: begin
                    if (cpu_mem_req && dma_mem_req) begin
                        if (arb_last_dma) begin
                            arb_state    <= ARB_CPU;
                            arb_last_dma <= 1'b0;
                        end else begin
                            arb_state    <= ARB_DMA;
                            arb_last_dma <= 1'b1;
                        end
                    end else if (cpu_mem_req) begin
                        arb_state    <= ARB_CPU;
                        arb_last_dma <= 1'b0;
                    end else if (dma_mem_req) begin
                        arb_state    <= ARB_DMA;
                        arb_last_dma <= 1'b1;
                    end
                end

                ARB_CPU: begin
                    if (sdram_ack || !cpu_mem_req)
                        arb_state <= ARB_IDLE;
                end

                ARB_DMA: begin
                    if (sdram_ack || !dma_mem_req)
                        arb_state <= ARB_IDLE;
                end

                default: arb_state <= ARB_IDLE;
            endcase
        end
    end

    assign sdram_req       = (arb_state == ARB_CPU) ? cpu_mem_req  :
                             (arb_state == ARB_DMA) ? dma_mem_req  : 1'b0;
    assign sdram_we        = (arb_state == ARB_CPU) ? cpu_mem_we   : dma_mem_we;
    assign sdram_word_addr = (arb_state == ARB_CPU) ? cpu_mem_addr : dma_mem_addr;
    assign sdram_be        = (arb_state == ARB_CPU) ? cpu_mem_be   : dma_mem_be;
    assign sdram_wdata     = (arb_state == ARB_CPU) ? cpu_mem_wdata: dma_mem_wdata;

    assign cpu_mem_rdata   = sdram_rdata;
    assign dma_mem_rdata   = sdram_rdata;
    assign cpu_mem_ack     = (arb_state == ARB_CPU) && sdram_ack;
    assign dma_mem_ack     = (arb_state == ARB_DMA) && sdram_ack;

    // Combine external IRQs with live vioif(4) IRQ on Goldfish PIC bit 2
    wire [7:0] pic_irq_bus = {ext_irq_other[7:3], vio1_irq, ext_irq_other[1:0]};

    // ------------------------------------------------------------------------
    // 1. Physical MC68030RC <-> ECP5 Virt68k Bridge
    // ------------------------------------------------------------------------
    jes16_m68030_virt68k_bridge u_bridge (
        .clk_50m(clk_50m),
        .clk_periph_tick(1'b1),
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
        .fpga_rmc_n(1'b1),
        .fpga_data_dir(fpga_data_dir),
        .fpga_data_oe_n(fpga_data_oe_n),
        .fpga_dsack0_n(fpga_dsack0_n),
        .fpga_dsack1_n(fpga_dsack1_n),
        .fpga_berr_n(fpga_berr_n),
        .fpga_ciin_n(),
        .fpga_ipl_n(fpga_ipl_n),
        .fpga_br_n(fpga_br_n),
        .fpga_cpu_halt_n(fpga_cpu_halt_n),
        .fpga_avec_n(fpga_avec_n),
        .cpu_sw_rst_n(),
        .fpga_cpu_rst_in_n(1'b1),
        .ipc_overlay_set(1'b0),
        .ipc_overlay_val(1'b1),
        .ipc_bootrom_unmap(1'b0), .ipc_clock_set(1'b0), .ipc_clock_ns(64'd0),
        .mem_req(cpu_mem_req),
        .mem_we(cpu_mem_we),
        .mem_word_addr(cpu_mem_addr),
        .mem_be(cpu_mem_be),
        .mem_wdata(cpu_mem_wdata),
        .mem_rdata(cpu_mem_rdata),
        .mem_ack(cpu_mem_ack),
        .ext_irq_in(pic_irq_bus),
        .tty_tx_valid(tty_tx_valid),
        .tty_tx_data(tty_tx_data),
        .tty_tx_busy(1'b0),
        .tty_rx_valid(1'b0),
        .tty_rx_data(8'h00),
        .tty_irq(),
        .vio0_ext_en(1'b0),
        .vio0_cs(),
        .vio0_we(),
        .vio0_addr(),
        .vio0_be(),
        .vio0_wdata(),
        .vio0_rdata(32'h0),
        .vio1_ext_en(1'b1),
        .vio1_cs(vio1_cs),
        .vio1_we(vio1_we),
        .vio1_addr(vio1_addr),
        .vio1_be(vio1_be),
        .vio1_wdata(vio1_wdata),
        .vio1_rdata(vio1_rdata),
        .vio2_ext_en(1'b0),
        .vio2_cs(),
        .vio2_we(),
        .vio2_addr(),
        .vio2_be(),
        .vio2_wdata(),
        .vio2_rdata(32'h0),
        .jdev_cs(), .jdev_we(), .jdev_addr(), .jdev_be(), .jdev_wdata(), .jdev_rdata(32'h0), .jdev_rst()
    );

    // ------------------------------------------------------------------------
    // 2. NetBSD/virt68k vioif(4) VirtIO-MMIO v2 Split-Virtqueue DMA Engine
    // ------------------------------------------------------------------------
    jes16_virtio_net_mmio #(
        .MMIO_LE_SWAP(MMIO_LE_SWAP),
        .MAC_ADDR(MAC_ADDR)
    ) u_vioif (
        .clk_50m(clk_50m),
        .rst_n(rst_n),
        .reg_cs(vio1_cs),
        .reg_we(vio1_we),
        .reg_addr(vio1_addr),
        .reg_be(vio1_be),
        .reg_wdata(vio1_wdata),
        .reg_rdata(vio1_rdata),
        .irq_out(vio1_irq),
        .dma_req(dma_mem_req),
        .dma_we(dma_mem_we),
        .dma_word_addr(dma_mem_addr),
        .dma_be(dma_mem_be),
        .dma_wdata(dma_mem_wdata),
        .dma_rdata(dma_mem_rdata),
        .dma_ack(dma_mem_ack),
        .eth_link_up(eth_link_up),
        .mac_tx_ram_we(mac_tx_ram_we),
        .mac_tx_ram_waddr(mac_tx_ram_waddr),
        .mac_tx_ram_wdata(mac_tx_ram_wdata),
        .mac_tx_start(mac_tx_start),
        .mac_tx_len(mac_tx_len),
        .mac_tx_busy(mac_tx_busy),
        .mac_rx_frame_ready(mac_rx_frame_ready),
        .mac_rx_frame_len(mac_rx_frame_len),
        .mac_rx_ram_raddr(mac_rx_ram_raddr),
        .mac_rx_ram_rdata(mac_rx_ram_rdata),
        .mac_rx_consume(mac_rx_consume)
    );

    // ------------------------------------------------------------------------
    // 3. IEEE 802.3 10/100 RMII MAC + CRC-32 + LAN8720A Clause-22 MDIO
    // ------------------------------------------------------------------------
    jes16_eth_rmii_mac #(
        .PHY_RST_CYCLES(PHY_RST_CYCLES),
        .MDIO_POLL_CYCLES(MDIO_POLL_CYCLES)
    ) u_eth_mac (
        .clk_50m(clk_50m),
        .rst_n(rst_n),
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
        .link_up(eth_link_up),
        .speed_100(eth_speed_100),
        .full_duplex(eth_full_duplex),
        .link_up_phy1(),
        .speed_100_phy1(),
        .full_duplex_phy1(),
        .ext_speed_100(1'b1),
        .tx_ram_we(mac_tx_ram_we),
        .tx_ram_waddr(mac_tx_ram_waddr),
        .tx_ram_wdata(mac_tx_ram_wdata),
        .tx_start(mac_tx_start),
        .tx_len(mac_tx_len),
        .tx_busy(mac_tx_busy),
        .rx_frame_ready(mac_rx_frame_ready),
        .rx_frame_len(mac_rx_frame_len),
        .rx_ram_raddr(mac_rx_ram_raddr),
        .rx_ram_rdata(mac_rx_ram_rdata),
        .rx_consume(mac_rx_consume),
        .mdio_req(1'b0),
        .mdio_write(1'b0),
        .mdio_reg_addr(5'd0),
        .mdio_wdata(16'h0),
        .mdio_done(),
        .mdio_rdata(),
        .tx_ok_cnt(eth_tx_ok_cnt),
        .rx_ok_cnt(eth_rx_ok_cnt),
        .rx_crc_err_cnt(eth_rx_crc_err_cnt),
        .rx_drop_cnt()
    );

endmodule
