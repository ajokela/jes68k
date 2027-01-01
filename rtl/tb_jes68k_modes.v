// ============================================================================
// Icarus Verilog Unit Testbench for JES-68K Mac II, Genesis Crossover & TI-68k Modes
// ============================================================================
`timescale 1ns/1ps

module tb_jes68k_modes;
    reg         clk_50m = 0;
    reg         rst_n   = 0;
    reg  [1:0]  sys_mode = 2'b01;

    reg         bus_req   = 0;
    reg         bus_we    = 0;
    reg  [31:0] bus_addr  = 0;
    reg  [31:0] bus_wdata = 0;
    wire [31:0] bus_rdata;
    wire        bus_ack;

    reg  [7:0]  ti_key_row_state = 8'hFF;
    wire [15:0] ti_lcd_dma_base;
    wire [9:0]  ti_key_col_mask;
    wire        ti_pwm_audio_out;
    wire        ti_autoint1_irq;

    wire        mac_rom_overlay;
    wire        crossover_unlocked;
    wire [7:0]  ym2612_addr_latch;
    wire [7:0]  ym2612_data_latch;
    wire        ym2612_write_strobe;
    wire [15:0] vdp_scroll_a_x;

    always #10 clk_50m = ~clk_50m;

    jes68k_mac_ti_genesis_modes #(.TI_TICK_DIV(15)) dut (
        .clk_50m            (clk_50m),
        .rst_n              (rst_n),
        .sys_mode           (sys_mode),
        .bus_req            (bus_req),
        .bus_we             (bus_we),
        .bus_addr           (bus_addr),
        .bus_wdata          (bus_wdata),
        .bus_rdata          (bus_rdata),
        .bus_ack            (bus_ack),
        .ti_key_row_state   (ti_key_row_state),
        .ti_lcd_dma_base    (ti_lcd_dma_base),
        .ti_key_col_mask    (ti_key_col_mask),
        .ti_pwm_audio_out   (ti_pwm_audio_out),
        .ti_autoint1_irq    (ti_autoint1_irq),
        .mac_rom_overlay    (mac_rom_overlay),
        .crossover_unlocked (crossover_unlocked),
        .ym2612_addr_latch  (ym2612_addr_latch),
        .ym2612_data_latch  (ym2612_data_latch),
        .ym2612_write_strobe(ym2612_write_strobe),
        .vdp_scroll_a_x     (vdp_scroll_a_x)
    );

    task automatic do_wr(input [31:0] a, input [31:0] d);
        begin
            @(negedge clk_50m);
            bus_addr = a; bus_wdata = d; bus_we = 1; bus_req = 1;
            @(posedge clk_50m); #1;
            if (!bus_ack) $fatal(1);
            @(negedge clk_50m);
            bus_req = 0; bus_we = 0;
        end
    endtask

    task automatic do_rd(input [31:0] a, output reg [31:0] d);
        begin
            @(negedge clk_50m);
            bus_addr = a; bus_we = 0; bus_req = 1;
            @(posedge clk_50m); #1;
            if (!bus_ack) $fatal(1);
            d = bus_rdata;
            @(negedge clk_50m);
            bus_req = 0;
        end
    endtask

    reg [31:0] rv;
    integer irq_seen;

    initial begin
        #35 rst_n = 1;
        @(posedge clk_50m); #1;

        // 1. Classic Mac II Reset Overlay -> VIA1 clears overlay -> SCSI & ROM probe
        if (!mac_rom_overlay) $fatal(1);
        do_rd(32'h4080_0000, rv);
        if (rv !== 32'h9779_D2C4) $fatal(1);
        do_wr(32'h5000_0000, 32'h0000_0055);
        if (mac_rom_overlay) $fatal(1);
        do_wr(32'h5001_0000, 32'h0000_00A5);
        do_rd(32'h5001_0000, rv);
        if (rv !== 32'hA5) $fatal(1);
        $display("  [PASS] Classic Mac II/SE/30 ROM overlay clear, VIA1 & NCR5380 SCSI verified");

        // 2. JES-68K Native Apple x Sega Crossover Magic Knock ($500F41FC = 0x4A455368)
        if (crossover_unlocked) $fatal(1);
        do_wr(32'h500F_4200, 32'h0000_0028); // Locked before knock!
        if (ym2612_addr_latch !== 8'h00) $fatal(1);
        do_wr(32'h500F_41FC, 32'h4A45_5368); // Magic knock!
        if (!crossover_unlocked) $fatal(1);
        do_wr(32'h500F_4200, 32'h0000_0028); // YM2612 Key-On register
        do_wr(32'h500F_4204, 32'h0000_00F0); // All 4 ops on Ch 0
        do_wr(32'h500F_4208, 32'h0000_0120); // VDP scroll plane A X
        if (ym2612_addr_latch !== 8'h28 || ym2612_data_latch !== 8'hF0 || vdp_scroll_a_x !== 16'h0120) $fatal(1);
        $display("  [PASS] JES-68K Apple x Sega Crossover unlock ($500F41FC) + YM2612/VDP hooks verified");

        // 3. TI-89 / TI-92 Plus ($600000-$60001F): LCD grayscale DMA swap, keypad, PWM audio, Auto-Int 1
        sys_mode = 2'b11;
        if (ti_lcd_dma_base !== 16'h0980) $fatal(1); // Default $004C00
        do_wr(32'h0060_0010, 32'h0000_0B00);         // Grayscale plane swap ($005800)
        if (ti_lcd_dma_base !== 16'h0B00) $fatal(1);
        ti_key_row_state = 8'b1111_1011;             // Key pressed in row 2
        do_wr(32'h0060_0018, 32'h0000_03FE);         // Select column 0
        do_rd(32'h0060_001B, rv);
        if (rv[7:0] !== 8'b1111_1011 || ti_key_col_mask !== 10'h3FE) $fatal(1);
        do_wr(32'h0060_000E, 32'h0000_0001);         // 1-bit link-port PWM audio toggle
        if (!ti_pwm_audio_out) $fatal(1);

        // Verify Auto-Int 1 grayscale tick fires periodically
        irq_seen = 0;
        repeat (20) begin
            @(posedge clk_50m); #1;
            if (ti_autoint1_irq) irq_seen = irq_seen + 1;
        end
        if (irq_seen == 0) $fatal(1);
        $display("  [PASS] TI-89/TI-92+ $600000 I/O (LCD grayscale DMA, keypad, 1-bit PWM, Auto-Int 1) verified");

        $display("ALL JES-68K MULTI-MODE (MAC / GENESIS CROSSOVER / TI-68K) RTL UNIT TESTS PASSED!");
        $finish;
    end
endmodule
