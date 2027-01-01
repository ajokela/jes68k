// ============================================================================
// JES-16 (jes68k) — RP2350B <-> ECP5 SPI/QSPI IPC SDRAM Loader & Menu Bridge
// Closes Red-Team RTL-H1 & enables the MicroSD On-Screen Boot Menu!
//
// Connects RP2350B GPIO0..5 (IPC_CLK, IPC_CS_N, IPC_D0=MOSI, IPC_D1=MISO)
// directly to:
//   1. Dedicated 5th SDRAM Arbiter Port (128 MB streaming kernel/ROM/bootinfo load!)
//   2. MC68030 /RESET + microSD bus handoff (cpu_hold_req=1 holds MC68030 in
//      reset AND tri-states ECP5 SD_* pins so RP2350B can freely read FAT32!)
//   3. Direct ANSI/VT100 HDMI + UART console injection (IPC_CMD_TTY_WRITE lets
//      RP2350B render the interactive Boot Menu directly on HDMI while 68030 sleeps!)
//   4. Boot ROM / Reset Vector Overlay control (jump straight into preloaded OS!)
//
// SPI Mode 0 Protocol (2-FF synchronized to clk_50m; rock-solid up to ~8 MHz SPI):
//   0x01 STATUS       : Tx 1B status {4'hA, sd_ready, sdram_init_done, pll_locked, cpu_hold}
//   0x02 CPU_HOLD     : Rx 1B flags {bit0=cpu_hold_req (also releases SD bus to RP2350B)}
//   0x03 SET_ADDR     : Rx 4B big-endian 27-bit SDRAM byte address
//   0x04 WRITE_STREAM : Rx N*4B big-endian 32-bit words -> auto-inc SDRAM DMA writes!
//   0x05 READ_WORD    : Rx 1B dummy + Tx N*4B big-endian 32-bit SDRAM words (auto-inc +4)
//   0x06 SET_OVERLAY  : Rx 1B {bit0=overlay_en, bit1=bootrom_unmap, bit7=apply_now}
//   0x07 TTY_WRITE    : Rx N bytes -> pushed directly into HDMI VT100 + UART TX!
//   0x08 HID_INPUT    : Rx 7B {pad1_hi, pad1_lo, pad2_hi, pad2_lo, mouse_btn, mouse_dx, mouse_dy}
//                       Seamless BT 5.2 (Classic+BLE) + USB Gamepad/Mouse hardware bridge!
//   0x09 HID_EVENT    : Rx N*4B {type[3:0], code[11:0], value[15:0]} -> keyboard/mouse queue at 0xFF00_A028
//   0x0A DISK_AREA    : Rx 8B big-endian first sector, number of sectors: what the system sees of the SD card
//   0x0B SET_CLOCK    : Rx 8B big-endian nanoseconds since 1970, for the system's clock
// ============================================================================
`timescale 1ns/1ps

module jes16_ipc_sdram_loader (
    input  wire        clk_50m,
    input  wire        rst_n,

    // Physical Bank 8 IPC SPI Pins from RP2350B (GPIO0..3)
    input  wire        ipc_clk,
    input  wire        ipc_cs_n,
    input  wire        ipc_mosi,     // ipc_d0
    output reg         ipc_miso,     // ipc_d1
    output wire        ipc_miso_oe,  // High while CS_N == 0

    // Live SoC status inputs
    input  wire        sd_ready,
    input  wire        sdram_init_done,
    input  wire        pll_locked,

    // Control outputs to SoC top / MC68030 Bridge
    output reg         cpu_hold_req,       // 1 = Hold MC68030 /RESET + /HALT & release microSD to RP2350B
    output reg         ipc_clock_set,      // 1-cycle strobe: the time is in ipc_clock_ns now
    output wire [63:0] ipc_clock_ns,
    output reg         ipc_overlay_set,    // 1-cycle strobe to update bridge overlay/bootrom
    output reg         ipc_overlay_val,    // Desired rom_overlay (0=boot preloaded SDRAM, 1=Boot ROM)
    output reg         ipc_bootrom_unmap,  // Desired bootrom_mapped=0 (expose gfpic4 for NetBSD/Linux)

    // Direct HDMI VT100 + UART TX console injection (active during Boot Menu!)
    output reg         ipc_tty_valid,
    output reg  [7:0]  ipc_tty_data,

    // Unified Bluetooth 5.2 (Classic+BLE) + USB HID Gamepad & Mouse Hardware State
    output reg  [11:0] ipc_pad1_state,     // 12-bit Genesis 6-btn / Amiga Joystick P1
    output reg  [11:0] ipc_pad2_state,     // 12-bit Genesis 6-btn / Amiga Joystick P2
    output reg  [2:0]  ipc_mouse_btn,      // Left / Right / Middle buttons
    output reg  [7:0]  ipc_mouse_dx,       // Signed relative X delta
    output reg  [7:0]  ipc_mouse_dy,       // Signed relative Y delta
    output reg         ipc_mouse_valid,    // 1-cycle strobe on new mouse packet

    // Keyboard and mouse events for jes16_video_input, one 1-cycle strobe each
    output reg         evt_valid,
    output reg  [31:0] evt_data,

    // The part of the SD card that the system sees as its disk: first sector, number of sectors
    output reg  [31:0] disk_start,
    output reg  [31:0] disk_secs,

    // Dedicated 5th SDRAM Arbiter Port (32-bit Big-Endian)
    output reg         dma_req,
    output reg         dma_we,
    output reg  [24:0] dma_word_addr,
    output reg  [3:0]  dma_be,
    output reg  [31:0] dma_wdata,
    input  wire [31:0] dma_rdata,
    input  wire        dma_ack
);

    localparam [7:0]
        CMD_STATUS       = 8'h01,
        CMD_CPU_HOLD     = 8'h02,
        CMD_SET_ADDR     = 8'h03,
        CMD_WRITE_STREAM = 8'h04,
        CMD_READ_WORD    = 8'h05,
        CMD_SET_OVERLAY  = 8'h06,
        CMD_TTY_WRITE    = 8'h07,
        CMD_HID_INPUT    = 8'h08,
        CMD_HID_EVENT    = 8'h09,
        CMD_DISK_AREA    = 8'h0A,
        CMD_SET_CLOCK    = 8'h0B;

    // 2-FF synchronizers + edge detectors for async RP2350B SPI pins
    reg [2:0] sck_s;
    reg [2:0] cs_s;
    reg [1:0] mosi_s;

    always @(posedge clk_50m or negedge rst_n) begin
        if (!rst_n) begin
            sck_s  <= 3'b000;
            cs_s   <= 3'b111;
            mosi_s <= 2'b00;
        end else begin
            sck_s  <= {sck_s[1:0], ipc_clk};
            cs_s   <= {cs_s[1:0], ipc_cs_n};
            mosi_s <= {mosi_s[0], ipc_mosi};
        end
    end

    wire cs_active = !cs_s[1];
    wire cs_fall   = (cs_s[2:1] == 2'b10);
    wire sck_rise  = (sck_s[2:1] == 2'b01);
    wire sck_fall  = (sck_s[2:1] == 2'b10);
    wire mosi_bit  = mosi_s[1];

    assign ipc_miso_oe = cs_active;

    reg [2:0]  bit_cnt;
    reg [7:0]  rx_shift;
    reg [7:0]  tx_shift;
    reg [7:0]  cur_cmd;
    reg        have_cmd;
    reg [2:0]  arg_idx;
    reg [31:0] word_acc;
    reg [31:0] area_start;     // first half of CMD_DISK_AREA and CMD_SET_CLOCK
    assign     ipc_clock_ns = {area_start, word_acc};
    reg [26:0] cur_addr;
    reg [31:0] rd_buf;

    wire [7:0] status_byte = {4'hA, sd_ready, sdram_init_done, pll_locked, cpu_hold_req};
    wire [7:0] rx_byte_now = {rx_shift[6:0], mosi_bit};

    always @(posedge clk_50m or negedge rst_n) begin
        if (!rst_n) begin
            bit_cnt           <= 3'd0;
            rx_shift          <= 8'h00;
            tx_shift          <= 8'hFF;
            ipc_miso          <= 1'b1;
            cur_cmd           <= 8'h00;
            have_cmd          <= 1'b0;
            arg_idx           <= 3'd0;
            word_acc          <= 32'h0;
            area_start        <= 32'h0;
            cur_addr          <= 27'h0;
            rd_buf            <= 32'h0;
            cpu_hold_req      <= 1'b0;
            ipc_clock_set     <= 1'b0;
            ipc_overlay_set   <= 1'b0;
            ipc_overlay_val   <= 1'b1;
            ipc_bootrom_unmap <= 1'b0;
            ipc_tty_valid     <= 1'b0;
            ipc_tty_data      <= 8'h00;
            ipc_pad1_state    <= 12'h000;
            ipc_pad2_state    <= 12'h000;
            ipc_mouse_btn     <= 3'b000;
            ipc_mouse_dx      <= 8'h00;
            ipc_mouse_dy      <= 8'h00;
            ipc_mouse_valid   <= 1'b0;
            evt_valid         <= 1'b0;
            evt_data          <= 32'h0;
            disk_start        <= 32'd0;
            disk_secs         <= 32'd62914560;         // 32 GB
            dma_req           <= 1'b0;
            dma_we            <= 1'b0;
            dma_word_addr     <= 25'h0;
            dma_be            <= 4'hF;
            dma_wdata         <= 32'h0;
        end else begin
            ipc_clock_set   <= 1'b0;
            ipc_overlay_set <= 1'b0;
            ipc_tty_valid   <= 1'b0;
            ipc_mouse_valid <= 1'b0;
            evt_valid       <= 1'b0;

            // Complete any in-flight SDRAM DMA transaction
            if (dma_req && dma_ack) begin
                dma_req <= 1'b0;
                if (!dma_we)
                    rd_buf <= dma_rdata;
            end

            if (!cs_active) begin
                bit_cnt  <= 3'd0;
                have_cmd <= 1'b0;
                arg_idx  <= 3'd0;
                // Pre-drive MSB (bit 7) onto MISO while CS_N is inactive/falling, and pre-shift
                // tx_shift to bits [6:0] so the first SCK falling edge shifts out bit 6 cleanly!
                tx_shift <= {status_byte[6:0], 1'b1};
                ipc_miso <= status_byte[7];
            end else begin
                if (cs_fall) begin
                    bit_cnt  <= 3'd0;
                    have_cmd <= 1'b0;
                    arg_idx  <= 3'd0;
                    tx_shift <= {status_byte[6:0], 1'b1};
                    ipc_miso <= status_byte[7];
                end else if (sck_rise) begin
                    rx_shift <= rx_byte_now;
                    if (bit_cnt == 3'd7) begin
                        bit_cnt <= 3'd0;
                        if (!have_cmd) begin
                            have_cmd <= 1'b1;
                            cur_cmd  <= rx_byte_now;
                            arg_idx  <= 3'd0;
                            if (rx_byte_now == CMD_STATUS) begin
                                tx_shift <= status_byte;
                            end else if (rx_byte_now == CMD_READ_WORD) begin
                                // Launch SDRAM read immediately; result ready during dummy byte!
                                dma_req       <= 1'b1;
                                dma_we        <= 1'b0;
                                dma_word_addr <= cur_addr[26:2];
                                dma_be        <= 4'b1111;
                                tx_shift      <= 8'hFF;
                            end else begin
                                tx_shift <= 8'h00;
                            end
                        end else begin
                            case (cur_cmd)
                                CMD_STATUS: begin
                                    tx_shift <= status_byte;
                                end

                                CMD_CPU_HOLD: begin
                                    if (arg_idx == 3'd0) begin
                                        cpu_hold_req <= rx_byte_now[0];
                                        arg_idx      <= 3'd1;
                                    end
                                end

                                CMD_SET_ADDR: begin
                                    word_acc <= {word_acc[23:0], rx_byte_now};
                                    if (arg_idx == 3'd3) begin
                                        cur_addr <= {word_acc[18:0], rx_byte_now};
                                        arg_idx  <= 3'd0;
                                    end else begin
                                        arg_idx  <= arg_idx + 3'd1;
                                    end
                                end

                                CMD_WRITE_STREAM: begin
                                    word_acc <= {word_acc[23:0], rx_byte_now};
                                    if (arg_idx == 3'd3) begin
                                        // Commit complete 32-bit Big-Endian word to SDRAM & auto-increment +4!
                                        dma_req       <= 1'b1;
                                        dma_we        <= 1'b1;
                                        dma_word_addr <= cur_addr[26:2];
                                        dma_be        <= 4'b1111;
                                        dma_wdata     <= {word_acc[23:0], rx_byte_now};
                                        cur_addr      <= cur_addr + 27'd4;
                                        arg_idx       <= 3'd0;
                                    end else begin
                                        arg_idx <= arg_idx + 3'd1;
                                    end
                                end

                                CMD_READ_WORD: begin
                                    // arg_idx 0 = dummy byte complete -> shift out rd_buf[31:24..7:0]
                                    case (arg_idx)
                                        3'd0: begin tx_shift <= rd_buf[31:24]; arg_idx <= 3'd1; end
                                        3'd1: begin tx_shift <= rd_buf[23:16]; arg_idx <= 3'd2; end
                                        3'd2: begin tx_shift <= rd_buf[15:8];  arg_idx <= 3'd3; end
                                        3'd3: begin
                                            // The next word is fetched while this byte goes out, in case the RP2350B goes on
                                            tx_shift      <= rd_buf[7:0];
                                            cur_addr      <= cur_addr + 27'd4;
                                            dma_req       <= 1'b1;
                                            dma_we        <= 1'b0;
                                            dma_word_addr <= cur_addr[26:2] + 25'd1;
                                            dma_be        <= 4'b1111;
                                            arg_idx       <= 3'd0;
                                        end
                                        default: tx_shift <= 8'hFF;
                                    endcase
                                end

                                CMD_SET_OVERLAY: begin
                                    if (arg_idx == 3'd0) begin
                                        ipc_overlay_val   <= rx_byte_now[0];
                                        ipc_bootrom_unmap <= rx_byte_now[1];
                                        ipc_overlay_set   <= 1'b1;
                                        arg_idx           <= 3'd1;
                                    end
                                end

                                CMD_TTY_WRITE: begin
                                    ipc_tty_data  <= rx_byte_now;
                                    ipc_tty_valid <= 1'b1;
                                end

                                CMD_HID_INPUT: begin
                                    case (arg_idx)
                                        3'd0: begin word_acc[31:24] <= rx_byte_now; arg_idx <= 3'd1; end
                                        3'd1: begin ipc_pad1_state  <= {word_acc[27:24], rx_byte_now}; arg_idx <= 3'd2; end
                                        3'd2: begin word_acc[23:16] <= rx_byte_now; arg_idx <= 3'd3; end
                                        3'd3: begin ipc_pad2_state  <= {word_acc[19:16], rx_byte_now}; arg_idx <= 3'd4; end
                                        3'd4: begin ipc_mouse_btn   <= rx_byte_now[2:0]; arg_idx <= 3'd5; end
                                        3'd5: begin ipc_mouse_dx    <= rx_byte_now; arg_idx <= 3'd6; end
                                        3'd6: begin
                                            ipc_mouse_dy    <= rx_byte_now;
                                            ipc_mouse_valid <= 1'b1;
                                            arg_idx         <= 3'd0;
                                        end
                                        default: arg_idx <= 3'd0;
                                    endcase
                                end

                                CMD_HID_EVENT: begin
                                    word_acc <= {word_acc[23:0], rx_byte_now};
                                    if (arg_idx == 3'd3) begin
                                        evt_data  <= {word_acc[23:0], rx_byte_now};
                                        evt_valid <= 1'b1;
                                        arg_idx   <= 3'd0;
                                    end else begin
                                        arg_idx   <= arg_idx + 3'd1;
                                    end
                                end

                                CMD_DISK_AREA: begin
                                    word_acc <= {word_acc[23:0], rx_byte_now};
                                    arg_idx  <= arg_idx + 3'd1;
                                    if (arg_idx == 3'd3) area_start <= {word_acc[23:0], rx_byte_now};
                                    if (arg_idx == 3'd7) begin
                                        disk_start <= area_start;
                                        disk_secs  <= {word_acc[23:0], rx_byte_now};
                                    end
                                end

                                CMD_SET_CLOCK: begin
                                    word_acc <= {word_acc[23:0], rx_byte_now};
                                    arg_idx  <= arg_idx + 3'd1;
                                    if (arg_idx == 3'd3) area_start <= {word_acc[23:0], rx_byte_now};
                                    if (arg_idx == 3'd7) ipc_clock_set <= 1'b1;
                                end

                                default: ;
                            endcase
                        end
                    end else begin
                        bit_cnt <= bit_cnt + 3'd1;
                    end
                end else if (sck_fall) begin
                    // Drive next MISO bit cleanly on falling edge of SCK (SPI Mode 0)
                    if (bit_cnt == 3'd0) begin
                        ipc_miso <= tx_shift[7];
                        tx_shift <= {tx_shift[6:0], 1'b1};
                    end else begin
                        ipc_miso <= tx_shift[7];
                        tx_shift <= {tx_shift[6:0], 1'b1};
                    end
                end
            end
        end
    end

endmodule
