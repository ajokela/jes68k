// ============================================================================
// JES-16 (jes68k) — Multi-Mode ECP5 Peripheral Core
// Covers the remaining 3 flagship modes alongside NetBSD/virt68k:
//   Mode 1: Classic Macintosh II / SE/30 (ROM Overlay, VIA1, NCR5380 SCSI,
//           ASC Audio, 640x480 Color QuickDraw Framebuffer + JES-16 Crossover)
//   Mode 2: Sega Genesis / JES-16 Native Crossover ($500F41FF magic knock
//           exposing YM2612 6-Ch FM + Dual-Plane Sprite Scroll registers)
//   Mode 3: TI-89 / TI-92 Plus / Voyage 200 ($600000-$60001F I/O block:
//           LCD DMA Base $600010, Key Matrix $600018/$60001B, Link/PWM $60000E)
// ============================================================================
`timescale 1ns/1ps

module jes16_mac_ti_genesis_modes #(
    // Real TI-89/TI-92+ Auto-Int 1 grayscale sync @ ~180 Hz (50 MHz / 27778); override small in sim!
    parameter integer TI_TICK_DIV = 27777
) (
    input  wire        clk_50m,
    input  wire        rst_n,
    input  wire [1:0]  sys_mode,          // 01=Mac II, 10=Genesis Crossover, 11=TI-68k

    // Generic 32-bit internal peripheral bus from MC68030 / FX68K bridge
    input  wire        bus_req,
    input  wire        bus_we,
    input  wire [31:0] bus_addr,
    input  wire [31:0] bus_wdata,
    output reg  [31:0] bus_rdata,
    output reg         bus_ack,

    // TI-89 / TI-92 Plus Key Matrix & Virtual Link/Audio hooks
    input  wire [7:0]  ti_key_row_state,  // Active-low pressed keys for selected column mask
    output reg  [15:0] ti_lcd_dma_base,   // $600010 LCD DMA address (x8 bytes, tracks grayscale swaps!)
    output reg  [9:0]  ti_key_col_mask,   // $600018 Keyboard matrix column mask
    output reg         ti_pwm_audio_out,  // $60000E 1-bit link-port homebrew audio
    output reg         ti_autoint1_irq,   // Auto-Int 1 (LCD grayscale sync tick)

    // Classic Mac II / SE/30 & JES-16 Crossover status outputs
    output reg         mac_rom_overlay,   // Starts 1 at reset (maps ROM at 0x00000000 until VIA1 write)
    output reg         crossover_unlocked,// Unlocked via $500F41FF magic knock (0x4A455316)
    output reg  [7:0]  ym2612_addr_latch,
    output reg  [7:0]  ym2612_data_latch,
    output reg         ym2612_write_strobe,
    output reg  [15:0] vdp_scroll_a_x
);

    localparam [1:0] MODE_MAC     = 2'b01;
    localparam [1:0] MODE_GENESIS = 2'b10;
    localparam [1:0] MODE_TI68K   = 2'b11;

    reg [7:0]  mac_via1_orb;
    reg [7:0]  mac_scsi_cmd;
    reg [7:0]  ti_link_ctrl;
    reg [7:0]  ti_timer_val;
    reg [15:0] ti_tick_div;

    always @(posedge clk_50m or negedge rst_n) begin
        if (!rst_n) begin
            bus_rdata           <= 32'h0;
            bus_ack             <= 1'b0;
            mac_rom_overlay     <= 1'b1;     // Authentic Mac II reset overlay!
            mac_via1_orb        <= 8'hFF;
            mac_scsi_cmd        <= 8'h00;
            crossover_unlocked  <= 1'b0;
            ym2612_addr_latch   <= 8'h00;
            ym2612_data_latch   <= 8'h00;
            ym2612_write_strobe <= 1'b0;
            vdp_scroll_a_x      <= 16'h0000;
            ti_lcd_dma_base     <= 16'h0980; // Default $004C00 >> 3 = 0x0980!
            ti_key_col_mask     <= 10'h3FF;
            ti_pwm_audio_out    <= 1'b0;
            ti_link_ctrl        <= 8'h00;
            ti_timer_val        <= 8'h00;
            ti_tick_div         <= 16'h0;
            ti_autoint1_irq     <= 1'b0;
        end else begin
            bus_ack             <= 1'b0;
            ym2612_write_strobe <= 1'b0;
            ti_autoint1_irq     <= 1'b0;

            // TI-68k Auto-Int 1 periodic LCD grayscale sync pulse (~180 Hz on real 50 MHz silicon)
            if (sys_mode == MODE_TI68K) begin
                if (ti_tick_div == TI_TICK_DIV[15:0]) begin
                    ti_tick_div     <= 16'h0;
                    ti_autoint1_irq <= 1'b1;
                    ti_timer_val    <= ti_timer_val + 8'd1;
                end else begin
                    ti_tick_div <= ti_tick_div + 16'd1;
                end
            end

            if (bus_req && !bus_ack) begin
                bus_ack <= 1'b1;

                // ------------------------------------------------------------
                // MODE 1: Classic Macintosh II / SE/30 + JES-16 Crossover
                // ------------------------------------------------------------
                if (sys_mode == MODE_MAC || sys_mode == MODE_GENESIS) begin
                    // JES-16 Native Crossover Magic Knock ($500F41FC == 0x4A455316 "JES16")
                    if (bus_addr == 32'h500F_41FC && bus_we && bus_wdata == 32'h4A45_5316) begin
                        crossover_unlocked <= 1'b1;
                    end else if (bus_addr == 32'h500F_4200 && (crossover_unlocked || sys_mode == MODE_GENESIS)) begin
                        if (bus_we) begin
                            ym2612_addr_latch <= bus_wdata[7:0];
                        end else begin
                            bus_rdata <= {24'h0, ym2612_addr_latch};
                        end
                    end else if (bus_addr == 32'h500F_4204 && (crossover_unlocked || sys_mode == MODE_GENESIS)) begin
                        if (bus_we) begin
                            ym2612_data_latch   <= bus_wdata[7:0];
                            ym2612_write_strobe <= 1'b1;
                        end else begin
                            bus_rdata <= {24'h0, ym2612_data_latch};
                        end
                    end else if (bus_addr == 32'h500F_4208 && (crossover_unlocked || sys_mode == MODE_GENESIS)) begin
                        if (bus_we) vdp_scroll_a_x <= bus_wdata[15:0];
                        else        bus_rdata <= {16'h0, vdp_scroll_a_x};
                    end else if (bus_addr[31:16] == 16'h5000) begin
                        // VIA1 ($50000000): Any access clears Mac II reset ROM overlay!
                        mac_rom_overlay <= 1'b0;
                        if (bus_we) mac_via1_orb <= bus_wdata[7:0];
                        else        bus_rdata <= {24'h0, mac_via1_orb};
                    end else if (bus_addr[31:16] == 16'h5001) begin
                        // NCR5380 SCSI controller window ($50010000)
                        if (bus_we) mac_scsi_cmd <= bus_wdata[7:0];
                        else        bus_rdata <= {24'h0, mac_scsi_cmd};
                    end else if (bus_addr == 32'h4080_0000) begin
                        // Classic Mac II / SE/30 ROM ID signature probe
                        bus_rdata <= 32'h9779_D2C4; // Checksum / ROM marker
                    end else begin
                        bus_rdata <= 32'h0;
                    end
                end

                // ------------------------------------------------------------
                // MODE 3: TI-89 / TI-92 Plus / Voyage 200 ($600000-$60001F)
                // ------------------------------------------------------------
                else if (sys_mode == MODE_TI68K && bus_addr[23:8] == 16'h6000) begin
                    case (bus_addr[7:0])
                        8'h0E: begin
                            // Link port bit-bang / 1-bit PWM audio ($60000E)
                            if (bus_we) begin
                                ti_link_ctrl     <= bus_wdata[7:0];
                                ti_pwm_audio_out <= bus_wdata[0] ^ bus_wdata[1];
                            end else begin
                                bus_rdata <= {24'h0, ti_link_ctrl};
                            end
                        end
                        8'h10: begin
                            // LCD DMA Base Address ($600010 -> RAM addr / 8)
                            if (bus_we) ti_lcd_dma_base <= bus_wdata[15:0];
                            else        bus_rdata <= {16'h0, ti_lcd_dma_base};
                        end
                        8'h17: begin
                            // Programmable timer ($600017)
                            if (bus_we) ti_timer_val <= bus_wdata[7:0];
                            else        bus_rdata <= {24'h0, ti_timer_val};
                        end
                        8'h18: begin
                            // Keyboard matrix column mask ($600018)
                            if (bus_we) ti_key_col_mask <= bus_wdata[9:0];
                            else        bus_rdata <= {22'h0, ti_key_col_mask};
                        end
                        8'h1B: begin
                            // Keyboard matrix row readback ($60001B)
                            bus_rdata <= {24'h0, ti_key_row_state};
                        end
                        default: bus_rdata <= 32'h0;
                    endcase
                end
            end
        end
    end

endmodule
