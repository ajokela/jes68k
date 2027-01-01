// ============================================================================
// JES-68K: the chips of a Motorola MVME147 around the real MC68030 and MC68882, for OpenBSD/mvme68k
//
//   00000000  32 MB of memory (cached)             FFFE1800  LANCE network chip      (words)
//   FF800000  4 KB of ROM (boot/mvme147_rom)       FFFE2000  VMEchip registers       (words, bytes)
//   FFFE0000  2 KB of NVRAM, its last 8 bytes      FFFE3000  Z8530: the console      (bytes)
//             are the clock                        FFFE3800  Z8530: two free lines   (bytes)
//   FFFE1000  PCC: timers, interrupts, DMA         FFFE4000  WD33C93 SCSI chip       (bytes)
//
// Everything else ends with a bus error: that is how the kernel finds out what is there.
// ROM and NVRAM lie in SDRAM behind the 32 MB, where the boot menu loads them. After a
// reset the ROM is also at address 0, until the CPU has jumped to its real place.
//
// The SD card (jes68k_sd_spi.v), the Ethernet interface and the text screen are outside.
// The reference for the chips is emulator/src/jes68k_mvme147.c. hold = 1: the boot menu
// is on the screen and everything here is reset.
// ============================================================================
`timescale 1ns/1ps

module jes68k_mvme_core #(
    parameter [25:0] SECOND    = 26'd50000000,      // clocks of clk_sys
    parameter [12:0] BYTE_TIME = 13'd4360           // the console a little slower than the 115200 bit/s behind it: nothing gets lost
) (
    input  wire        clk_sys,                     // 50 MHz
    input  wire        clk_bus,                     // 100 MHz, same PLL
    input  wire        rst_n,
    input  wire        rst_bus_n,
    input  wire        hold,
    output wire        cpu_rst_n,                   // 0: the software resets the whole board

    // MC68030
    input  wire [31:0] cpu_a,
    input  wire [31:0] cpu_d_out,
    output wire [31:0] cpu_d_in,
    output wire        fpga_d_oe,
    input  wire        cpu_rw,
    input  wire        cpu_as_n,
    input  wire        cpu_ds_n,
    input  wire [1:0]  cpu_siz,
    input  wire [2:0]  cpu_fc,
    input  wire        cpu_rmc_n,
    output wire        cpu_data_dir,
    output wire        cpu_data_oe_n,
    output wire        cpu_dsack0_n,
    output wire        cpu_dsack1_n,
    output wire        cpu_berr_n,
    output wire        cpu_ciin_n,
    output wire        cpu_avec_n,
    output reg  [2:0]  ipl_n,

    // SDRAM: the CPU, the SCSI chip, the network chip
    output reg         cpu_req,
    output reg         cpu_we,
    output reg  [24:0] cpu_word_addr,
    output reg  [3:0]  cpu_be,
    output reg  [31:0] cpu_wdata,
    input  wire        cpu_ack,
    output wire        scsi_req,
    output wire        scsi_we,
    output wire [24:0] scsi_word_addr,
    output wire [3:0]  scsi_be,
    output wire [31:0] scsi_wdata,
    input  wire        scsi_ack,
    output wire        net_req,
    output wire        net_we,
    output wire [24:0] net_word_addr,
    output wire [3:0]  net_be,
    output wire [31:0] net_wdata,
    input  wire        net_ack,
    input  wire [31:0] sdram_rdata,

    // The disk (jes68k_sd_spi.v)
    output wire        disk_req,
    output wire        disk_write,
    output wire [31:0] disk_lba,
    input  wire        disk_done,
    input  wire        disk_err,
    input  wire        disk_ready,
    input  wire [31:0] disk_secs,
    output wire        buf_we,
    output wire [8:0]  buf_waddr,
    output wire [7:0]  buf_wdata,
    output wire [8:0]  buf_raddr,
    input  wire [7:0]  buf_rdata,

    // The network (jes68k_eth_rmii_mac.v)
    output wire        tx_we,
    output wire [10:0] tx_waddr,
    output wire [7:0]  tx_wdata,
    output wire        tx_start,
    output wire [10:0] tx_len,
    input  wire        tx_busy,
    input  wire        rx_ready,
    input  wire [10:0] rx_len,
    output wire [10:0] rx_raddr,
    input  wire [7:0]  rx_rdata,
    output wire        rx_consume,

    // The console
    output wire        tty_tx_valid,
    output wire [7:0]  tty_tx_data,
    input  wire        tty_rx_valid,
    input  wire [7:0]  tty_rx_data
);
    wire       c_req;
    reg        c_done;
    // The 68030 needs /RESET for 520 of its clocks at least
    reg [11:0] restart;
    reg        system_reset;
    wire       core_rst_n = rst_n && !hold && restart == 12'd0;
    assign     cpu_rst_n  = restart == 12'd0;
    always @(posedge clk_sys or negedge rst_n)
        if (!rst_n)                 restart <= 12'd0;
        else if (hold)              restart <= 12'd0;
        else if (restart != 12'd0)  restart <= restart - 12'd1;
        else if (system_reset && !c_req && !c_done) restart <= 12'hFFF;      // when the access that asked for it is over

    wire        c_we, c_a31;
    wire [6:0]  c_a30_24;
    wire [23:0] c_addr;
    wire [2:0]  c_fc;
    wire [3:0]  c_be;
    wire [31:0] c_wdata;
    reg         c_berr;
    reg  [31:0] c_rdata;
    jes68k_m68030_port #(.VECTORS(1)) u_bus (
        .clk(clk_bus), .rst_n(rst_bus_n), .hold(hold || restart != 12'd0), .cache_ok(cpu_a[31:25] == 7'd0),
        .cpu_a(cpu_a), .cpu_d_out(cpu_d_out), .cpu_d_in(cpu_d_in), .fpga_d_oe(fpga_d_oe), .cpu_rw(cpu_rw), .cpu_as_n(cpu_as_n), .cpu_ds_n(cpu_ds_n),
        .cpu_siz(cpu_siz), .cpu_fc(cpu_fc), .cpu_rmc_n(cpu_rmc_n), .cpu_data_dir(cpu_data_dir), .cpu_data_oe_n(cpu_data_oe_n),
        .cpu_dsack0_n(cpu_dsack0_n), .cpu_dsack1_n(cpu_dsack1_n), .cpu_berr_n(cpu_berr_n), .cpu_ciin_n(cpu_ciin_n), .cpu_avec_n(cpu_avec_n),
        .c_req(c_req), .c_we(c_we), .c_rmw(), .c_addr(c_addr), .c_a31(c_a31), .c_a30_24(c_a30_24), .c_fc(c_fc), .c_be(c_be), .c_be16(), .c_wdata(c_wdata),
        .c_done(c_done), .c_rdata(c_rdata), .c_port16(1'b0), .c_berr(c_berr),
        .iack_req(), .iack_level(), .iack_done(1'b0)
    );

    // ---- Address decoding ----
    localparam [1:0] S_IDLE = 2'd0, S_MEM = 2'd1, S_DONE = 2'd2;
    reg  [1:0]  st;
    reg         overlay;                            // the ROM is at address 0 as well
    wire [31:0] a        = {c_a31, c_a30_24, c_addr};
    wire        go       = st == S_IDLE && c_req && !c_done;
    wire        is_byte  = c_be == 4'b1000 || c_be == 4'b0100 || c_be == 4'b0010 || c_be == 4'b0001;
    wire        is_word  = c_be == 4'b1100 || c_be == 4'b0011;
    wire        at_iack  = c_fc == 3'b111;
    wire        at_low   = !at_iack && a[31:25] == 7'd0;
    wire        at_rom   = !at_iack && !c_we && (a[31:12] == 20'hFF800 || (at_low && overlay));
    wire        at_ram   = at_low && !overlay;
    wire        at_nv    = !at_iack && a[31:11] == {20'hFFFE0, 1'b0};
    wire        at_clock = at_nv && a[10:3] == 8'hFF;
    wire        at_pcc   = !at_iack && a[31:6] == {24'hFFFE10, 2'b00} && a[5:4] != 2'b11;
    wire        at_lance = !at_iack && a[31:2] == {28'hFFFE180, 2'b00} && (is_word || (is_byte && !c_we));
    wire        at_vme   = !at_iack && a[31:6] == {24'hFFFE20, 2'b00} && a[5:4] != 2'b11 && (is_word || is_byte);
    wire        at_scc0  = !at_iack && a[31:2] == {28'hFFFE300, 2'b00} && is_byte;
    wire        at_scc1  = !at_iack && a[31:2] == {28'hFFFE380, 2'b00} && is_byte;
    wire        at_wd    = !at_iack && a[31:1] == {28'hFFFE400, 3'b000} && is_byte;
    wire [7:0]  byte_in  = c_be[3] ? c_wdata[31:24] : c_be[2] ? c_wdata[23:16] : c_be[1] ? c_wdata[15:8] : c_wdata[7:0];

    // ---- The chips ----
    wire [31:0] clock_q, pcc_q;
    wire [15:0] lance_q;
    wire [7:0]  scc0_q, scc1_q, wd_q, vector;
    wire        scc0_irq, scc1_irq, lance_irq, sbic_int, vector_ok;
    wire [2:0]  ipl;
    wire        dma_start, dma_done;
    wire [31:0] dma_table, dma_addr, dma_count;
    wire [7:0]  dma_csr;

    jes68k_mvme_clock #(.SECOND(SECOND)) u_clock (.clk(clk_sys), .rst_n(core_rst_n), .cs(go && at_clock), .we(c_we), .addr(a[2]), .be(c_be), .wdata(c_wdata), .rdata(clock_q));

    reg [8:0] ticks;                                // 160 kHz: 312 and 313 clocks in turn
    reg       longer;
    wire      tick_160k = ticks == 9'd0;
    always @(posedge clk_sys or negedge core_rst_n)
        if (!core_rst_n)    begin ticks <= 9'd311; longer <= 1'b1; end
        else if (tick_160k) begin ticks <= longer ? 9'd312 : 9'd311; longer <= !longer; end
        else                ticks <= ticks - 9'd1;

    // The SCSI interrupt reaches the PCC 41 us after the chip shows it in its status register. While OpenBSD starts, it polls
    // that register with interrupts allowed. If the interrupt came first, its handler would take the answer away, and the poll
    // would wait for it for 2.6 s. This way the poll wins. The PCC's bit follows the pin, so what has been read is over.
    reg  [10:0] sbic_age;
    wire        sbic_late = &sbic_age;
    always @(posedge clk_sys or negedge core_rst_n)
        if (!core_rst_n)     sbic_age <= 11'd0;
        else if (!sbic_int)  sbic_age <= 11'd0;
        else if (!sbic_late) sbic_age <= sbic_age + 11'd1;

    jes68k_mvme_pcc u_pcc (
        .clk(clk_sys), .rst_n(core_rst_n), .tick_160k(tick_160k), .cs(go && at_pcc), .we(c_we), .addr(a[5:2]), .be(c_be), .wdata(c_wdata), .rdata(pcc_q),
        .scc_irq(scc0_irq || scc1_irq), .lance_irq(lance_irq), .sbic_int(sbic_int && sbic_late),
        .dma_start(dma_start), .dma_done(dma_done), .dma_table(dma_table), .dma_addr(dma_addr), .dma_count(dma_count), .dma_csr(dma_csr),
        .ipl(ipl), .iack_level(a[3:1]), .iack_valid(vector_ok), .iack_vector(vector));

    reg [12:0] pace;
    always @(posedge clk_sys or negedge core_rst_n)
        if (!core_rst_n)        pace <= 13'd0;
        else if (tty_tx_valid)  pace <= BYTE_TIME;
        else if (pace != 13'd0) pace <= pace - 13'd1;

    // What comes in waits here until the serial chip has room for it: at 115200 bit/s the chip alone is full after 1.4 ms, and
    // the kernel needs longer than that to print one line with its interrupts off
    reg  [7:0] typed [0:1023];
    reg  [7:0] typed_q;
    reg  [9:0] typed_in, typed_out;
    reg  [1:0] typed_step;                   // read the memory, hand it over, wait for the chip's answer
    wire       scc0_room;
    always @(posedge clk_sys) begin
        if (tty_rx_valid) typed[typed_in] <= tty_rx_data;
        typed_q <= typed[typed_out];
    end
    always @(posedge clk_sys or negedge core_rst_n)
        if (!core_rst_n) begin typed_in <= 10'd0; typed_out <= 10'd0; typed_step <= 2'd0; end
        else begin
            if (tty_rx_valid && typed_in + 10'd1 != typed_out) typed_in <= typed_in + 10'd1;
            case (typed_step)
                2'd0: if (typed_in != typed_out && scc0_room) typed_step <= 2'd1;
                2'd1: typed_step <= 2'd2;
                2'd2: begin typed_step <= 2'd3; typed_out <= typed_out + 10'd1; end
                2'd3: typed_step <= 2'd0;
            endcase
        end

    jes68k_z8530 u_scc0 (
        .clk(clk_sys), .rst_n(core_rst_n), .cs(go && at_scc0), .we(c_we), .addr(a[1:0]), .wdata(byte_in), .rdata(scc0_q), .irq(scc0_irq),
        .a_rx_valid(typed_step == 2'd2), .a_rx_data(typed_q), .a_rx_room(scc0_room), .a_tx_valid(tty_tx_valid), .a_tx_data(tty_tx_data), .a_tx_ready(pace == 13'd0 && !tty_tx_valid));
    jes68k_z8530 u_scc1 (
        .clk(clk_sys), .rst_n(core_rst_n), .cs(go && at_scc1), .we(c_we), .addr(a[1:0]), .wdata(byte_in), .rdata(scc1_q), .irq(scc1_irq),
        .a_rx_valid(1'b0), .a_rx_data(8'd0), .a_rx_room(), .a_tx_valid(), .a_tx_data(), .a_tx_ready(1'b1));

    jes68k_lance u_lance (
        .clk(clk_sys), .rst_n(core_rst_n), .cs(go && at_lance), .we(c_we), .addr(a[1]), .wdata(a[1] ? c_wdata[15:0] : c_wdata[31:16]), .rdata(lance_q), .irq(lance_irq), .busy(),
        .mem_req(net_req), .mem_we(net_we), .mem_word_addr(net_word_addr), .mem_be(net_be), .mem_wdata(net_wdata), .mem_rdata(sdram_rdata), .mem_ack(net_ack),
        .tx_we(tx_we), .tx_waddr(tx_waddr), .tx_wdata(tx_wdata), .tx_start(tx_start), .tx_len(tx_len), .tx_busy(tx_busy),
        .rx_ready(rx_ready), .rx_len(rx_len), .rx_raddr(rx_raddr), .rx_rdata(rx_rdata), .rx_consume(rx_consume));

    jes68k_wd33c93 u_scsi (
        .clk(clk_sys), .rst_n(core_rst_n), .cs(go && at_wd), .we(c_we), .addr(a[0]), .wdata(byte_in), .rdata(wd_q), .int_pin(sbic_int),
        .dma_start(dma_start), .dma_table(dma_table), .dma_addr(dma_addr), .dma_count(dma_count), .dma_csr(dma_csr), .dma_done(dma_done),
        .mem_req(scsi_req), .mem_we(scsi_we), .mem_word_addr(scsi_word_addr), .mem_be(scsi_be), .mem_wdata(scsi_wdata), .mem_rdata(sdram_rdata), .mem_ack(scsi_ack),
        .disk_req(disk_req), .disk_write(disk_write), .disk_lba(disk_lba), .disk_done(disk_done), .disk_err(disk_err), .disk_ready(disk_ready), .disk_secs(disk_secs),
        .buf_we(buf_we), .buf_waddr(buf_waddr), .buf_wdata(buf_wdata), .buf_raddr(buf_raddr), .buf_rdata(buf_rdata), .busy());

    // VMEchip: there is no VME bus, so its registers only keep what is written. Bit 0 of the first one: system controller,
    // bit 1: resets the whole board
    reg  [31:0] vme [0:11];
    integer k;

    always @(posedge clk_sys or negedge core_rst_n)
        if (!core_rst_n) begin
            st <= S_IDLE; overlay <= 1'b1; c_done <= 1'b0; c_berr <= 1'b0; c_rdata <= 32'd0; system_reset <= 1'b0; ipl_n <= 3'b111;
            cpu_req <= 1'b0; cpu_we <= 1'b0; cpu_word_addr <= 25'd0; cpu_be <= 4'd0; cpu_wdata <= 32'd0;
            for (k = 0; k < 12; k = k + 1) vme[k] <= k == 0 ? 32'h0001_0000 : 32'd0;
        end else begin
            ipl_n <= ~ipl;
            case (st)
                S_IDLE: if (go) begin
                    c_berr <= 1'b0; c_done <= 1'b1; st <= S_DONE;
                    if (c_a31 && !at_iack) overlay <= 1'b0;
                    if (at_ram || at_rom || (at_nv && !at_clock)) begin
                        c_done <= 1'b0; st <= S_MEM;
                        cpu_req <= 1'b1; cpu_we <= c_we; cpu_be <= c_be; cpu_wdata <= c_wdata;
                        cpu_word_addr <= at_rom ? {15'h2000, a[11:2]} : at_nv ? {16'h4002, a[10:2]} : {2'b00, a[24:2]};
                    end
                    else if (at_iack)  begin c_rdata <= {24'd0, vector}; c_berr <= !vector_ok; end
                    else if (at_clock) c_rdata <= clock_q;
                    else if (at_pcc)   c_rdata <= pcc_q;
                    else if (at_lance) c_rdata <= {2{lance_q}};
                    else if (at_scc0)  c_rdata <= {4{scc0_q}};
                    else if (at_scc1)  c_rdata <= {4{scc1_q}};
                    else if (at_wd)    c_rdata <= {4{wd_q}};
                    else if (at_vme) begin
                        c_rdata <= vme[a[5:2]];
                        if (c_we) begin
                            if (c_be[3]) vme[a[5:2]][31:24] <= c_wdata[31:24];
                            if (c_be[2]) vme[a[5:2]][23:16] <= c_wdata[23:16];
                            if (c_be[1]) vme[a[5:2]][15:8]  <= c_wdata[15:8];
                            if (c_be[0]) vme[a[5:2]][7:0]   <= c_wdata[7:0];
                            if (a[5:2] == 4'd0 && c_be == 4'b1100 && c_wdata[17]) system_reset <= 1'b1;
                        end
                    end
                    else c_berr <= 1'b1;
                end
                S_MEM: if (cpu_ack) begin cpu_req <= 1'b0; c_rdata <= sdram_rdata; c_done <= 1'b1; st <= S_DONE; end
                S_DONE: if (!c_req) begin c_done <= 1'b0; st <= S_IDLE; end
                default: st <= S_IDLE;
            endcase
        end
endmodule
