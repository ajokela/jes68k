// ============================================================================
// JES-16 (jes68k) — Physical MC68030RC <-> Lattice ECP5-85F Bus Bridge
// 100% Parity with Upstream NetBSD/virt68k 11.1_STABLE (GENERIC) & JES-16 WASM:
//   - Big-Endian MC68030 dynamic bus sizing (SIZ[1:0], A[1:0] -> 4-byte lanes)
//   - Contention-free SN74LVCH16T245DGG direction/OE timing (VCCA=3.3V, VCCB=5V)
//   - Exact NetBSD/virt68k MMIO map:
//       0x0000_0000..0x03FF_FFFF : 64 MB 32-bit SDRAM window (+ reset vector overlay)
//       0xFF00_0000..0xFF00_5FFF : 6x Goldfish PICs (IPL 1..6 -> /IPL[2:0] & /AVEC)
//         * 0xFF00_4000 holds 4 KB Stage-1 Boot ROM on power-on until CTRL_UNMAP_BOOTROM (4)
//           unmaps it to expose gfpic4 (IPL 5) for NetBSD!
//       0xFF00_6000..0xFF00_7FFF : 2x Goldfish RTCs (64-bit ns + hardclock alarm IRQ -> IPL 6)
//       0xFF00_8000              : Goldfish TTY v1 console TX/RX + DMA -> PIC #0 bit 31 (IPL 1)
//       0xFF00_9000              : JES-16 / virtctrl0 (ID, overlay/bootrom ctrl, CMD reset/halt)
//       0xFF01_0000..0xFF01_FFFF : 128 VirtIO-MMIO v2 Slots (step 0x200):
//         * Slot 0 (0xFF01_0000) : virtio-blk ld0 microSD    -> PIC #1 bit 0 (IPL 2)
//         * Slot 1 (0xFF01_0200) : virtio-net vioif0 100M #0 -> PIC #1 bit 1 (IPL 2)
//         * Slot 2 (0xFF01_0400) : virtio-net vioif1 100M #1 -> PIC #1 bit 2 (IPL 2)
//         * Slots 3..127         : Empty (cleanly read 0 with DSACK, no /BERR)
//   - Clean CPU isolation mode for Sega Genesis / TI-68k FPGA cores
// ============================================================================
`timescale 1ns/1ps

module jes16_m68030_virt68k_bridge (
    input  wire        clk_50m,
    input  wire        rst_n,
    input  wire        cpu_isolate,       // 1 = Genesis/TI mode (tri-state 68030 bus, assert /HALT & /BR)

    // Translated MC68030RC bus signals (3.3V FPGA side of U_LS1..U_LS6)
    input  wire [31:0] fpga_a,
    input  wire [31:0] fpga_d_in,         // From U_LS1/U_LS2 Port A during CPU Write (R/W=0)
    output reg  [31:0] fpga_d_out,        // To   U_LS1/U_LS2 Port A during CPU Read  (R/W=1)
    output reg         fpga_d_oe,         // 1 = FPGA drives Port A pads (CPU Read)
    input  wire        fpga_rw,           // 1 = Read, 0 = Write
    input  wire        fpga_as_n,         // Active-low Address Strobe
    input  wire        fpga_ds_n,         // Active-low Data Strobe
    input  wire [1:0]  fpga_siz,          // 00=Long(4), 01=Byte(1), 10=Word(2), 11=3-Byte
    input  wire [2:0]  fpga_fc,           // Function Codes (111 = CPU Space / IACK)

    // Transceiver control to U_LS1/U_LS2 (SN74LVCH16T245: DIR=1 A->B Read, DIR=0 B->A Write)
    output wire        fpga_data_dir,
    output wire        fpga_data_oe_n,

    // MC68030 Termination & Arbitration (through U_LS6 & open-drain Q1/Q2)
    output reg         fpga_dsack0_n,
    output reg         fpga_dsack1_n,
    output reg         fpga_berr_n,
    output wire [2:0]  fpga_ipl_n,
    output wire        fpga_br_n,
    output wire        fpga_cpu_halt_n,
    output wire        fpga_avec_n,

    // Simple 32-bit SDRAM backend port (64 MB = 16M x 32-bit words)
    output reg         mem_req,
    output reg         mem_we,
    output reg  [23:0] mem_word_addr,
    output reg  [3:0]  mem_be,            // Big-endian byte enables: bit3=D[31:24], bit0=D[7:0]
    output reg  [31:0] mem_wdata,
    input  wire [31:0] mem_rdata,
    input  wire        mem_ack,

    // External IRQ sources (bit0=TTY->PIC0[31], bit1=ld0->PIC1[0], bit2=vioif0->PIC1[1], bit3=vioif1->PIC1[2])
    input  wire [7:0]  ext_irq_in,

    // Console TTY TX/RX streams (HDMI 80x30 VT100 + Cisco RJ45 RS-232 + RP2350B USB-CDC/HID)
    output reg         tty_tx_valid,
    output reg  [7:0]  tty_tx_data,
    input  wire        tty_rx_valid,
    input  wire [7:0]  tty_rx_data,
    output wire        tty_irq,

    // Optional external VirtIO-MMIO Slot 0 (0xFF01_0000..0xFF01_01FF, virtio-blk microSD)
    input  wire        vio0_ext_en,
    output wire        vio0_cs,
    output wire        vio0_we,
    output wire [8:0]  vio0_addr,
    output wire [3:0]  vio0_be,
    output wire [31:0] vio0_wdata,
    input  wire [31:0] vio0_rdata,

    // Optional external VirtIO-MMIO Slot 1 (0xFF01_0200..0xFF01_03FF, vioif0 Ethernet #0)
    input  wire        vio1_ext_en,
    output wire        vio1_cs,
    output wire        vio1_we,
    output wire [8:0]  vio1_addr,
    output wire [3:0]  vio1_be,
    output wire [31:0] vio1_wdata,
    input  wire [31:0] vio1_rdata,

    // Optional external VirtIO-MMIO Slot 2 (0xFF01_0400..0xFF01_05FF, vioif1 Ethernet #1)
    input  wire        vio2_ext_en,
    output wire        vio2_cs,
    output wire        vio2_we,
    output wire [8:0]  vio2_addr,
    output wire [3:0]  vio2_be,
    output wire [31:0] vio2_wdata,
    input  wire [31:0] vio2_rdata
);

    // ------------------------------------------------------------------------
    // Big-Endian MC68030 Byte-Lane Decoder (Motorola MC68030UM Table 7-4)
    // ------------------------------------------------------------------------
    reg [3:0] byte_lanes;
    always @(*) begin
        case ({fpga_siz, fpga_a[1:0]})
            4'b01_00: byte_lanes = 4'b1000;
            4'b01_01: byte_lanes = 4'b0100;
            4'b01_10: byte_lanes = 4'b0010;
            4'b01_11: byte_lanes = 4'b0001;
            4'b10_00: byte_lanes = 4'b1100;
            4'b10_01: byte_lanes = 4'b0110;
            4'b10_10: byte_lanes = 4'b0011;
            4'b10_11: byte_lanes = 4'b0001;
            4'b11_00: byte_lanes = 4'b1110;
            4'b11_01: byte_lanes = 4'b0111;
            4'b11_10: byte_lanes = 4'b0011;
            4'b11_11: byte_lanes = 4'b0001;
            4'b00_00: byte_lanes = 4'b1111;
            4'b00_01: byte_lanes = 4'b0111;
            4'b00_10: byte_lanes = 4'b0011;
            4'b00_11: byte_lanes = 4'b0001;
            default:  byte_lanes = 4'b1111;
        endcase
    end

    // Power-on reset vector overlay & Boot ROM mapping control
    reg        rom_overlay;
    reg        bootrom_mapped;
    reg        sys_halt_latched;

    // Address region decode (100% NetBSD/virt68k 11.1_STABLE + Physical MC68881/MC68882 FPU)
    wire is_cpu_space  = (fpga_fc == 3'b111);
    wire is_iack       = is_cpu_space && (fpga_a[19:16] == 4'b1111);        // CPU Space Type 0xF: Autovector IACK
    wire is_fpu_cycle  = is_cpu_space && (fpga_a[19:16] == 4'b0010) && (fpga_a[15:13] == 3'b001); // CpID 1: Physical FPU
    wire is_vec_low    = (!is_cpu_space) && (fpga_a[31:3]  == 29'd0);       // 0x0000_0000..0x0000_0007
    wire is_sdram      = (!is_cpu_space) && (fpga_a[31:26] == 6'b000000);   // 0x0000_0000..0x03FF_FFFF (64 MB)
    wire is_bootrom    = (!is_cpu_space) && bootrom_mapped && (fpga_a[31:12] == 20'hFF004);
    wire is_gf_pic     = (!is_cpu_space) && (fpga_a[31:16] == 16'hFF00) && (fpga_a[15:12] <= 4'd5) && !is_bootrom;
    wire [2:0] pic_sel = fpga_a[14:12];                                     // 0..5 (IPL 1..6)
    wire is_gf_rtc     = (!is_cpu_space) && ((fpga_a[31:12] == 20'hFF006) || (fpga_a[31:12] == 20'hFF007));
    wire       rtc_sel = fpga_a[12];                                        // 0 = gfrtc0 (timer), 1 = gfrtc1 (TODR)
    wire is_gf_tty     = (!is_cpu_space) && (fpga_a[31:12] == 20'hFF008);   // 0xFF00_8000 Goldfish TTY v1
    wire is_sys_ctrl   = (!is_cpu_space) && (fpga_a[31:12] == 20'hFF009);   // 0xFF00_9000 JES-16 / virtctrl0
    wire is_vio_region = (!is_cpu_space) && (fpga_a[31:16] == 16'hFF01);    // 0xFF01_0000..0xFF01_FFFF (128 slots)
    wire is_vio0       = is_vio_region && (fpga_a[15:9] == 7'd0);           // Slot 0: ld0
    wire is_vio1       = is_vio_region && (fpga_a[15:9] == 7'd1);           // Slot 1: vioif0
    wire is_vio2       = is_vio_region && (fpga_a[15:9] == 7'd2);           // Slot 2: vioif1

    wire [31:0] bootrom_rdata;
    jes16_bootrom u_bootrom (
        .word_addr(is_bootrom ? fpga_a[11:2] : {9'd0, fpga_a[2]}),
        .rdata(bootrom_rdata)
    );

    // ------------------------------------------------------------------------
    // 2x Goldfish RTCs (0xFF00_6000 Hardclock Alarm Timer & 0xFF00_7000 TODR)
    // ------------------------------------------------------------------------
    reg [63:0] rtc_ns_counter;
    reg [63:0] rtc0_offset,     rtc1_offset;
    reg [31:0] rtc0_hi_latch,   rtc1_hi_latch;
    reg [31:0] rtc0_wr_hi,      rtc1_wr_hi;
    reg [63:0] rtc0_alarm_ns,   rtc1_alarm_ns;
    reg [31:0] rtc0_alarm_hi,   rtc1_alarm_hi;
    reg        rtc0_alarm_arm,  rtc1_alarm_arm;
    reg        rtc0_irq_en,     rtc1_irq_en;
    reg        rtc0_irq_pend,   rtc1_irq_pend;

    wire [63:0] rtc0_now = rtc_ns_counter + rtc0_offset;
    wire [63:0] rtc1_now = rtc_ns_counter + rtc1_offset;
    wire        rtc0_irq = rtc0_irq_en && rtc0_irq_pend;
    wire        rtc1_irq = rtc1_irq_en && rtc1_irq_pend;

    // ------------------------------------------------------------------------
    // 6x Goldfish PICs (0xFF00_0000..0xFF00_5FFF -> MC68030 IPL 1..6)
    // Exact sys/dev/goldfish/gfpic.c registers:
    //   0x00 STATUS (pending count), 0x04 PENDING (bitmask),
    //   0x08 DISABLE_ALL, 0x0C DISABLE, 0x10 ENABLE
    // ------------------------------------------------------------------------
    reg [31:0] pic_en0, pic_en1, pic_en2, pic_en3, pic_en4, pic_en5;

    wire [31:0] pic_raw0 = {ext_irq_in[0], 31'd0};                       // PIC #0 (IPL 1): bit 31 = gftty0 (IRQ 39)
    wire [31:0] pic_raw1 = {29'd0, ext_irq_in[3], ext_irq_in[2], ext_irq_in[1]}; // PIC #1 (IPL 2): ld0, vioif0, vioif1
    wire [31:0] pic_raw2 = 32'd0;
    wire [31:0] pic_raw3 = 32'd0;
    wire [31:0] pic_raw4 = 32'd0;
    wire [31:0] pic_raw5 = {30'd0, rtc1_irq, rtc0_irq};                  // PIC #5 (IPL 6): gfrtc0/1 (IRQ 168/169)

    wire [31:0] pic_pend0 = pic_raw0 & pic_en0;
    wire [31:0] pic_pend1 = pic_raw1 & pic_en1;
    wire [31:0] pic_pend2 = pic_raw2 & pic_en2;
    wire [31:0] pic_pend3 = pic_raw3 & pic_en3;
    wire [31:0] pic_pend4 = pic_raw4 & pic_en4;
    wire [31:0] pic_pend5 = pic_raw5 & pic_en5;

    wire [31:0] pic_sel_pend =
        (pic_sel == 3'd0) ? pic_pend0 :
        (pic_sel == 3'd1) ? pic_pend1 :
        (pic_sel == 3'd2) ? pic_pend2 :
        (pic_sel == 3'd3) ? pic_pend3 :
        (pic_sel == 3'd4) ? pic_pend4 :
                            pic_pend5;

    // Count active pending IRQs on selected PIC for GFPIC_STATUS (0x00)
    wire [31:0] pic_sel_cnt =
        (pic_sel == 3'd0) ? {31'd0, pic_pend0[31]} :
        (pic_sel == 3'd1) ? {30'd0, ({1'b0, pic_pend1[0]} + {1'b0, pic_pend1[1]} + {1'b0, pic_pend1[2]})} :
        (pic_sel == 3'd5) ? {30'd0, ({1'b0, pic_pend5[0]} + {1'b0, pic_pend5[1]})} :
                            32'd0;

    // Priority-encode highest active IPL (6 down to 1) onto MC68030 active-low /IPL[2:0]
    reg [2:0] highest_ipl_n;
    always @(*) begin
        if (cpu_isolate)          highest_ipl_n = 3'b111;
        else if (|pic_pend5)      highest_ipl_n = 3'b001; // IPL 6 (gfrtc0/1)
        else if (|pic_pend4)      highest_ipl_n = 3'b010; // IPL 5 (gfpic4)
        else if (|pic_pend3)      highest_ipl_n = 3'b011; // IPL 4 (gfpic3)
        else if (|pic_pend2)      highest_ipl_n = 3'b100; // IPL 3 (gfpic2)
        else if (|pic_pend1)      highest_ipl_n = 3'b101; // IPL 2 (ld0, vioif0, vioif1)
        else if (|pic_pend0)      highest_ipl_n = 3'b110; // IPL 1 (gftty0)
        else                      highest_ipl_n = 3'b111; // No interrupt
    end

    assign fpga_ipl_n      = highest_ipl_n;
    assign fpga_br_n       = cpu_isolate ? 1'b0 : 1'b1;
    assign fpga_cpu_halt_n = (cpu_isolate || sys_halt_latched) ? 1'b0 : 1'b1;
    assign fpga_avec_n     = (!cpu_isolate && !fpga_as_n && is_iack) ? 1'b0 : 1'b1;

    // ------------------------------------------------------------------------
    // Full-Duplex Goldfish TTY v1 (DMA + 64-byte RX FIFO)
    // ------------------------------------------------------------------------
    reg        tty_irq_en;
    reg [31:0] tty_data_ptr;
    reg [31:0] tty_data_ptr_hi;
    reg [31:0] tty_data_len;
    reg [31:0] tty_dma_ptr;
    reg [31:0] tty_dma_rem;

    reg [7:0]  tty_rx_fifo [0:63];
    reg [5:0]  tty_rx_wptr;
    reg [5:0]  tty_rx_rptr;
    reg [6:0]  tty_rx_cnt;
    wire       tty_rx_push = tty_rx_valid && (tty_rx_cnt < 7'd64);
    reg        tty_rx_pop;
    wire [7:0] tty_rx_head = tty_rx_fifo[tty_rx_rptr];
    assign     tty_irq     = tty_irq_en && (tty_rx_cnt != 7'd0);

    always @(posedge clk_50m) begin
        if (tty_rx_push)
            tty_rx_fifo[tty_rx_wptr] <= tty_rx_data;
    end

    always @(posedge clk_50m or negedge rst_n) begin
        if (!rst_n) begin
            tty_rx_wptr <= 6'd0;
            tty_rx_rptr <= 6'd0;
            tty_rx_cnt  <= 7'd0;
        end else begin
            if (tty_rx_push)
                tty_rx_wptr <= tty_rx_wptr + 6'd1;
            if (tty_rx_pop)
                tty_rx_rptr <= tty_rx_rptr + 6'd1;
            case ({tty_rx_push, tty_rx_pop})
                2'b10: tty_rx_cnt <= tty_rx_cnt + 7'd1;
                2'b01: tty_rx_cnt <= tty_rx_cnt - 7'd1;
                default: ;
            endcase
        end
    end

    // Bus cycle FSM
    localparam [2:0]
        ST_IDLE        = 3'd0,
        ST_MEM         = 3'd1,
        ST_ACK         = 3'd2,
        ST_TTY_WR_REQ  = 3'd3,
        ST_TTY_WR_WAIT = 3'd4,
        ST_TTY_RD_REQ  = 3'd5,
        ST_TTY_RD_WAIT = 3'd6,
        ST_WR_SETTLE   = 3'd7;
    reg [2:0] state;

    assign fpga_data_dir  = fpga_rw;
    // Tri-state U_LS1/U_LS2 completely on CPU-space IACK & physical MC68881/MC68882 FPU cycles (zero 5V bus contention!)
    assign fpga_data_oe_n = cpu_isolate || fpga_as_n || is_iack || is_fpu_cycle || (fpga_rw && state == ST_IDLE && fpga_ds_n);

    wire bus_strobe_ok = (!cpu_isolate) && (state == ST_WR_SETTLE) && !fpga_as_n && !fpga_ds_n && !is_iack && !is_fpu_cycle;
    assign vio0_cs    = bus_strobe_ok && is_vio0 && vio0_ext_en;
    assign vio0_we    = !fpga_rw;
    assign vio0_addr  = fpga_a[8:0];
    assign vio0_be    = byte_lanes;
    assign vio0_wdata = fpga_d_in;

    assign vio1_cs    = bus_strobe_ok && is_vio1 && vio1_ext_en;
    assign vio1_we    = !fpga_rw;
    assign vio1_addr  = fpga_a[8:0];
    assign vio1_be    = byte_lanes;
    assign vio1_wdata = fpga_d_in;

    assign vio2_cs    = bus_strobe_ok && is_vio2 && vio2_ext_en;
    assign vio2_we    = !fpga_rw;
    assign vio2_addr  = fpga_a[8:0];
    assign vio2_be    = byte_lanes;
    assign vio2_wdata = fpga_d_in;

    always @(posedge clk_50m or negedge rst_n) begin
        if (!rst_n) begin
            state            <= ST_IDLE;
            fpga_d_out       <= 32'h0;
            fpga_d_oe        <= 1'b0;
            fpga_dsack0_n    <= 1'b1;
            fpga_dsack1_n    <= 1'b1;
            fpga_berr_n      <= 1'b1;
            mem_req          <= 1'b0;
            mem_we           <= 1'b0;
            mem_word_addr    <= 24'h0;
            mem_be           <= 4'h0;
            mem_wdata        <= 32'h0;
            pic_en0          <= 32'h0;
            pic_en1          <= 32'h0;
            pic_en2          <= 32'h0;
            pic_en3          <= 32'h0;
            pic_en4          <= 32'h0;
            pic_en5          <= 32'h0;
            rtc_ns_counter   <= 64'h0;
            rtc0_offset      <= 64'h0;
            rtc1_offset      <= 64'h0;
            rtc0_hi_latch    <= 32'h0;
            rtc1_hi_latch    <= 32'h0;
            rtc0_wr_hi       <= 32'h0;
            rtc1_wr_hi       <= 32'h0;
            rtc0_alarm_ns    <= 64'h0;
            rtc1_alarm_ns    <= 64'h0;
            rtc0_alarm_hi    <= 32'h0;
            rtc1_alarm_hi    <= 32'h0;
            rtc0_alarm_arm   <= 1'b0;
            rtc1_alarm_arm   <= 1'b0;
            rtc0_irq_en      <= 1'b0;
            rtc1_irq_en      <= 1'b0;
            rtc0_irq_pend    <= 1'b0;
            rtc1_irq_pend    <= 1'b0;
            tty_tx_valid     <= 1'b0;
            tty_tx_data      <= 8'h00;
            tty_rx_pop       <= 1'b0;
            tty_irq_en       <= 1'b0;
            tty_data_ptr     <= 32'h0;
            tty_data_ptr_hi  <= 32'h0;
            tty_data_len     <= 32'h0;
            tty_dma_ptr      <= 32'h0;
            tty_dma_rem      <= 32'h0;
            rom_overlay      <= 1'b1;
            bootrom_mapped   <= 1'b1;
            sys_halt_latched <= 1'b0;
        end else begin
            // 50 MHz = 20 ns per clock tick for Goldfish RTCs + hardware alarm match
            rtc_ns_counter <= rtc_ns_counter + 64'd20;
            if (rtc0_alarm_arm && (rtc0_now >= rtc0_alarm_ns)) begin
                rtc0_alarm_arm <= 1'b0;
                rtc0_irq_pend  <= 1'b1;
            end
            if (rtc1_alarm_arm && (rtc1_now >= rtc1_alarm_ns)) begin
                rtc1_alarm_arm <= 1'b0;
                rtc1_irq_pend  <= 1'b1;
            end

            tty_tx_valid <= 1'b0;
            tty_rx_pop   <= 1'b0;

            if (cpu_isolate) begin
                state         <= ST_IDLE;
                fpga_d_oe     <= 1'b0;
                fpga_dsack0_n <= 1'b1;
                fpga_dsack1_n <= 1'b1;
                fpga_berr_n   <= 1'b1;
                mem_req       <= 1'b0;
            end else begin
                case (state)
                    ST_IDLE: begin
                        fpga_d_oe     <= 1'b0;
                        fpga_dsack0_n <= 1'b1;
                        fpga_dsack1_n <= 1'b1;
                        fpga_berr_n   <= 1'b1;
                        mem_req       <= 1'b0;

                        if (!fpga_as_n && !fpga_ds_n && !is_iack && !is_fpu_cycle) begin
                            if (is_cpu_space) begin
                                // Non-FPU, non-IACK CPU space cycle (e.g., CpID 2..7) -> clean /BERR!
                                fpga_berr_n <= 1'b0;
                                state       <= ST_ACK;
                            end else if (!fpga_rw) begin
                                state <= ST_WR_SETTLE;
                            end else if (is_bootrom || (is_vec_low && rom_overlay)) begin
                                fpga_d_out    <= bootrom_rdata;
                                fpga_d_oe     <= 1'b1;
                                fpga_dsack0_n <= 1'b0;
                                fpga_dsack1_n <= 1'b0;
                                state         <= ST_ACK;
                            end else if (is_sdram) begin
                                mem_req       <= 1'b1;
                                mem_we        <= 1'b0;
                                mem_word_addr <= fpga_a[25:2];
                                mem_be        <= byte_lanes;
                                state         <= ST_MEM;
                            end else if (is_sys_ctrl) begin
                                case (fpga_a[7:0])
                                    8'h00: fpga_d_out <= {24'h4A16_01, 4'd0, bootrom_mapped, rom_overlay, sys_halt_latched, 1'b1};
                                    8'h04: fpga_d_out <= 32'h0000_003F;
                                    default: fpga_d_out <= 32'h0;
                                endcase
                                fpga_d_oe     <= 1'b1;
                                fpga_dsack0_n <= 1'b0;
                                fpga_dsack1_n <= 1'b0;
                                state         <= ST_ACK;
                            end else if (is_gf_pic || is_gf_rtc || is_gf_tty || is_vio_region) begin
                                state <= ST_WR_SETTLE;
                            end else begin
                                fpga_berr_n <= 1'b0;
                                state       <= ST_ACK;
                            end
                        end
                    end

                    ST_WR_SETTLE: begin
                        if (fpga_as_n || fpga_ds_n) begin
                            state <= ST_IDLE;
                        end else if (is_sdram) begin
                            mem_req       <= 1'b1;
                            mem_we        <= !fpga_rw;
                            mem_word_addr <= fpga_a[25:2];
                            mem_be        <= byte_lanes;
                            mem_wdata     <= fpga_d_in;
                            state         <= ST_MEM;
                        end else if (is_sys_ctrl) begin
                            if (!fpga_rw) begin
                                if (fpga_a[7:0] == 8'h00) begin
                                    case (fpga_d_in[2:0])
                                        3'd1: rom_overlay      <= 1'b0; // CTRL_CLEAR_OVERLAY
                                        3'd2: begin                     // CTRL_RESET (re-arm Boot ROM)
                                            rom_overlay    <= 1'b1;
                                            bootrom_mapped <= 1'b1;
                                        end
                                        3'd3: sys_halt_latched <= 1'b1; // CTRL_HALT
                                        3'd4: bootrom_mapped   <= 1'b0; // CTRL_UNMAP_BOOTROM (expose gfpic4!)
                                        default: ;
                                    endcase
                                end else if (fpga_a[7:0] == 8'h04) begin
                                    // QEMU/NetBSD virtctrl CMD register: 1=RESET, 2=HALT, 3=PANIC
                                    if (fpga_d_in == 32'd2 || fpga_d_in == 32'd3)
                                        sys_halt_latched <= 1'b1;
                                    else if (fpga_d_in == 32'd1) begin
                                        rom_overlay    <= 1'b1;
                                        bootrom_mapped <= 1'b1;
                                    end
                                end
                            end
                            fpga_dsack0_n <= 1'b0;
                            fpga_dsack1_n <= 1'b0;
                            state         <= ST_ACK;
                        end else if (is_gf_pic) begin
                            if (fpga_rw) begin
                                case (fpga_a[7:0])
                                    8'h00: fpga_d_out <= pic_sel_cnt;  // GFPIC_STATUS (pending count)
                                    8'h04: fpga_d_out <= pic_sel_pend; // GFPIC_PENDING (bitmask)
                                    default: fpga_d_out <= 32'h0;
                                endcase
                                fpga_d_oe <= 1'b1;
                            end else begin
                                case (pic_sel)
                                    3'd0: begin
                                        if (fpga_a[7:0] == 8'h08)      pic_en0 <= 32'h0;
                                        else if (fpga_a[7:0] == 8'h0C) pic_en0 <= pic_en0 & ~fpga_d_in;
                                        else if (fpga_a[7:0] == 8'h10) pic_en0 <= pic_en0 |  fpga_d_in;
                                    end
                                    3'd1: begin
                                        if (fpga_a[7:0] == 8'h08)      pic_en1 <= 32'h0;
                                        else if (fpga_a[7:0] == 8'h0C) pic_en1 <= pic_en1 & ~fpga_d_in;
                                        else if (fpga_a[7:0] == 8'h10) pic_en1 <= pic_en1 |  fpga_d_in;
                                    end
                                    3'd2: begin
                                        if (fpga_a[7:0] == 8'h08)      pic_en2 <= 32'h0;
                                        else if (fpga_a[7:0] == 8'h0C) pic_en2 <= pic_en2 & ~fpga_d_in;
                                        else if (fpga_a[7:0] == 8'h10) pic_en2 <= pic_en2 |  fpga_d_in;
                                    end
                                    3'd3: begin
                                        if (fpga_a[7:0] == 8'h08)      pic_en3 <= 32'h0;
                                        else if (fpga_a[7:0] == 8'h0C) pic_en3 <= pic_en3 & ~fpga_d_in;
                                        else if (fpga_a[7:0] == 8'h10) pic_en3 <= pic_en3 |  fpga_d_in;
                                    end
                                    3'd4: begin
                                        if (fpga_a[7:0] == 8'h08)      pic_en4 <= 32'h0;
                                        else if (fpga_a[7:0] == 8'h0C) pic_en4 <= pic_en4 & ~fpga_d_in;
                                        else if (fpga_a[7:0] == 8'h10) pic_en4 <= pic_en4 |  fpga_d_in;
                                    end
                                    3'd5: begin
                                        if (fpga_a[7:0] == 8'h08)      pic_en5 <= 32'h0;
                                        else if (fpga_a[7:0] == 8'h0C) pic_en5 <= pic_en5 & ~fpga_d_in;
                                        else if (fpga_a[7:0] == 8'h10) pic_en5 <= pic_en5 |  fpga_d_in;
                                    end
                                    default: ;
                                endcase
                            end
                            fpga_dsack0_n <= 1'b0;
                            fpga_dsack1_n <= 1'b0;
                            state         <= ST_ACK;
                        end else if (is_gf_rtc) begin
                            if (fpga_rw) begin
                                if (!rtc_sel) begin
                                    case (fpga_a[7:0])
                                        8'h00: begin rtc0_hi_latch <= rtc0_now[63:32]; fpga_d_out <= rtc0_now[31:0]; end
                                        8'h04: fpga_d_out <= rtc0_hi_latch;
                                        8'h08: fpga_d_out <= rtc0_alarm_ns[31:0];
                                        8'h0C: fpga_d_out <= rtc0_alarm_ns[63:32];
                                        8'h10: fpga_d_out <= {31'd0, rtc0_irq_en};
                                        8'h18: fpga_d_out <= {31'd0, rtc0_alarm_arm};
                                        default: fpga_d_out <= 32'h0;
                                    endcase
                                end else begin
                                    case (fpga_a[7:0])
                                        8'h00: begin rtc1_hi_latch <= rtc1_now[63:32]; fpga_d_out <= rtc1_now[31:0]; end
                                        8'h04: fpga_d_out <= rtc1_hi_latch;
                                        8'h08: fpga_d_out <= rtc1_alarm_ns[31:0];
                                        8'h0C: fpga_d_out <= rtc1_alarm_ns[63:32];
                                        8'h10: fpga_d_out <= {31'd0, rtc1_irq_en};
                                        8'h18: fpga_d_out <= {31'd0, rtc1_alarm_arm};
                                        default: fpga_d_out <= 32'h0;
                                    endcase
                                end
                                fpga_d_oe <= 1'b1;
                            end else begin
                                if (!rtc_sel) begin
                                    case (fpga_a[7:0])
                                        8'h00: rtc0_offset    <= {rtc0_wr_hi, fpga_d_in} - rtc_ns_counter;
                                        8'h04: rtc0_wr_hi     <= fpga_d_in;
                                        8'h08: begin
                                            rtc0_alarm_ns  <= {rtc0_alarm_hi, fpga_d_in};
                                            rtc0_alarm_arm <= 1'b1;
                                        end
                                        8'h0C: rtc0_alarm_hi  <= fpga_d_in;
                                        8'h10: rtc0_irq_en    <= fpga_d_in[0];
                                        8'h14: rtc0_alarm_arm <= 1'b0;
                                        8'h1C: rtc0_irq_pend  <= 1'b0;
                                        default: ;
                                    endcase
                                end else begin
                                    case (fpga_a[7:0])
                                        8'h00: rtc1_offset    <= {rtc1_wr_hi, fpga_d_in} - rtc_ns_counter;
                                        8'h04: rtc1_wr_hi     <= fpga_d_in;
                                        8'h08: begin
                                            rtc1_alarm_ns  <= {rtc1_alarm_hi, fpga_d_in};
                                            rtc1_alarm_arm <= 1'b1;
                                        end
                                        8'h0C: rtc1_alarm_hi  <= fpga_d_in;
                                        8'h10: rtc1_irq_en    <= fpga_d_in[0];
                                        8'h14: rtc1_alarm_arm <= 1'b0;
                                        8'h1C: rtc1_irq_pend  <= 1'b0;
                                        default: ;
                                    endcase
                                end
                            end
                            fpga_dsack0_n <= 1'b0;
                            fpga_dsack1_n <= 1'b0;
                            state         <= ST_ACK;
                        end else if (is_gf_tty) begin
                            if (fpga_rw) begin
                                case (fpga_a[7:0])
                                    8'h04: fpga_d_out <= {25'd0, tty_rx_cnt}; // BYTES_READY
                                    8'h10: fpga_d_out <= tty_data_ptr;
                                    8'h14: fpga_d_out <= tty_data_len;
                                    8'h18: fpga_d_out <= tty_data_ptr_hi;
                                    8'h20: fpga_d_out <= 32'd1;               // VERSION=1 (Phys DMA)
                                    default: fpga_d_out <= 32'h0;
                                endcase
                                fpga_d_oe     <= 1'b1;
                                fpga_dsack0_n <= 1'b0;
                                fpga_dsack1_n <= 1'b0;
                                state         <= ST_ACK;
                            end else begin
                                case (fpga_a[7:0])
                                    8'h00: begin // PUT_CHAR
                                        tty_tx_data   <= fpga_d_in[7:0];
                                        tty_tx_valid  <= 1'b1;
                                        fpga_dsack0_n <= 1'b0;
                                        fpga_dsack1_n <= 1'b0;
                                        state         <= ST_ACK;
                                    end
                                    8'h08: begin // CMD
                                        case (fpga_d_in[2:0])
                                            3'd0: begin // INT_DISABLE
                                                tty_irq_en    <= 1'b0;
                                                fpga_dsack0_n <= 1'b0;
                                                fpga_dsack1_n <= 1'b0;
                                                state         <= ST_ACK;
                                            end
                                            3'd1: begin // INT_ENABLE
                                                tty_irq_en    <= 1'b1;
                                                fpga_dsack0_n <= 1'b0;
                                                fpga_dsack1_n <= 1'b0;
                                                state         <= ST_ACK;
                                            end
                                            3'd2: begin // CMD_WRITE_BUFFER
                                                if (tty_data_len != 32'd0) begin
                                                    tty_dma_ptr <= tty_data_ptr;
                                                    tty_dma_rem <= tty_data_len;
                                                    state       <= ST_TTY_WR_REQ;
                                                end else begin
                                                    fpga_dsack0_n <= 1'b0;
                                                    fpga_dsack1_n <= 1'b0;
                                                    state         <= ST_ACK;
                                                end
                                            end
                                            3'd3: begin // CMD_READ_BUFFER
                                                if (tty_data_len != 32'd0 && tty_rx_cnt != 7'd0) begin
                                                    tty_dma_ptr <= tty_data_ptr;
                                                    tty_dma_rem <= (tty_data_len < {25'd0, tty_rx_cnt}) ? tty_data_len : {25'd0, tty_rx_cnt};
                                                    state       <= ST_TTY_RD_REQ;
                                                end else begin
                                                    fpga_dsack0_n <= 1'b0;
                                                    fpga_dsack1_n <= 1'b0;
                                                    state         <= ST_ACK;
                                                end
                                            end
                                            default: begin
                                                fpga_dsack0_n <= 1'b0;
                                                fpga_dsack1_n <= 1'b0;
                                                state         <= ST_ACK;
                                            end
                                        endcase
                                    end
                                    8'h10: begin
                                        tty_data_ptr  <= fpga_d_in;
                                        fpga_dsack0_n <= 1'b0;
                                        fpga_dsack1_n <= 1'b0;
                                        state         <= ST_ACK;
                                    end
                                    8'h14: begin
                                        tty_data_len  <= fpga_d_in;
                                        fpga_dsack0_n <= 1'b0;
                                        fpga_dsack1_n <= 1'b0;
                                        state         <= ST_ACK;
                                    end
                                    8'h18: begin
                                        tty_data_ptr_hi <= fpga_d_in;
                                        fpga_dsack0_n   <= 1'b0;
                                        fpga_dsack1_n   <= 1'b0;
                                        state           <= ST_ACK;
                                    end
                                    default: begin
                                        fpga_dsack0_n <= 1'b0;
                                        fpga_dsack1_n <= 1'b0;
                                        state         <= ST_ACK;
                                    end
                                endcase
                            end
                        end else if (is_vio_region) begin
                            if (fpga_rw) begin
                                if (is_vio0 && vio0_ext_en) begin
                                    fpga_d_out <= vio0_rdata;
                                end else if (is_vio1 && vio1_ext_en) begin
                                    fpga_d_out <= vio1_rdata;
                                end else if (is_vio2 && vio2_ext_en) begin
                                    fpga_d_out <= vio2_rdata;
                                end else if (is_vio0 || is_vio1 || is_vio2) begin
                                    case (fpga_a[7:0])
                                        8'h00: fpga_d_out <= 32'h74726976; // "virt"
                                        8'h04: fpga_d_out <= 32'h00000002; // VirtIO-MMIO v2
                                        8'h08: fpga_d_out <= is_vio0 ? 32'h2 : 32'h1;
                                        8'h0C: fpga_d_out <= 32'h4A455316; // Vendor "JES16"
                                        default: fpga_d_out <= 32'h0;
                                    endcase
                                end else begin
                                    fpga_d_out <= 32'h0; // Empty VirtIO slots 3..127: DEVICE_ID == 0
                                end
                                fpga_d_oe <= 1'b1;
                            end
                            fpga_dsack0_n <= 1'b0;
                            fpga_dsack1_n <= 1'b0;
                            state         <= ST_ACK;
                        end else begin
                            fpga_berr_n <= 1'b0;
                            state       <= ST_ACK;
                        end
                    end

                    ST_MEM: begin
                        if (mem_ack) begin
                            mem_req <= 1'b0;
                            if (fpga_rw) begin
                                fpga_d_out <= mem_rdata;
                                fpga_d_oe  <= 1'b1;
                            end
                            fpga_dsack0_n <= 1'b0;
                            fpga_dsack1_n <= 1'b0;
                            state         <= ST_ACK;
                        end
                    end

                    ST_TTY_WR_REQ: begin
                        mem_req       <= 1'b1;
                        mem_we        <= 1'b0;
                        mem_word_addr <= tty_dma_ptr[25:2];
                        mem_be        <= 4'b1111;
                        state         <= ST_TTY_WR_WAIT;
                    end

                    ST_TTY_WR_WAIT: begin
                        if (mem_ack) begin
                            mem_req      <= 1'b0;
                            tty_tx_valid <= 1'b1;
                            case (tty_dma_ptr[1:0])
                                2'b00: tty_tx_data <= mem_rdata[31:24];
                                2'b01: tty_tx_data <= mem_rdata[23:16];
                                2'b10: tty_tx_data <= mem_rdata[15:8];
                                2'b11: tty_tx_data <= mem_rdata[7:0];
                            endcase
                            if (tty_dma_rem == 32'd1) begin
                                fpga_dsack0_n <= 1'b0;
                                fpga_dsack1_n <= 1'b0;
                                state         <= ST_ACK;
                            end else begin
                                tty_dma_ptr <= tty_dma_ptr + 32'd1;
                                tty_dma_rem <= tty_dma_rem - 32'd1;
                                state       <= ST_TTY_WR_REQ;
                            end
                        end
                    end

                    ST_TTY_RD_REQ: begin
                        mem_req       <= 1'b1;
                        mem_we        <= 1'b1;
                        mem_word_addr <= tty_dma_ptr[25:2];
                        mem_be        <= (4'b1000 >> tty_dma_ptr[1:0]);
                        mem_wdata     <= {4{tty_rx_head}};
                        tty_rx_pop    <= 1'b1;
                        state         <= ST_TTY_RD_WAIT;
                    end

                    ST_TTY_RD_WAIT: begin
                        if (mem_ack) begin
                            mem_req <= 1'b0;
                            if (tty_dma_rem == 32'd1) begin
                                fpga_dsack0_n <= 1'b0;
                                fpga_dsack1_n <= 1'b0;
                                state         <= ST_ACK;
                            end else begin
                                tty_dma_ptr <= tty_dma_ptr + 32'd1;
                                tty_dma_rem <= tty_dma_rem - 32'd1;
                                state       <= ST_TTY_RD_REQ;
                            end
                        end
                    end

                    ST_ACK: begin
                        if (fpga_as_n) begin
                            fpga_d_oe     <= 1'b0;
                            fpga_dsack0_n <= 1'b1;
                            fpga_dsack1_n <= 1'b1;
                            fpga_berr_n   <= 1'b1;
                            state         <= ST_IDLE;
                        end
                    end

                    default: state <= ST_IDLE;
                endcase
            end
        end
    end

endmodule
