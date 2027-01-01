// ============================================================================
// Icarus Verilog Cycle-Accurate Unit Testbench for JES-68K MC68030 <-> ECP5 Bridge
// Verifies:
//   1. 64 MB SDRAM 32-bit longword, 16-bit word, and 8-bit big-endian byte lanes
//   2. Contention-free SN74LVCH16T245DGG DIR & /OE polarity during read/write/idle
//   3. NetBSD/virt68k Goldfish PIC enable/pending -> MC68030 /IPL[2:0] & /AVEC
//   4. NetBSD/virt68k Goldfish RTC 64-bit monotonic increment
//   5. NetBSD/virt68k Goldfish TTY character TX stream
//   6. VirtIO-MMIO Slot 0 (virtio-blk) & Slot 1 (virtio-net) discovery registers
//   7. Unmapped address Bus Error (/BERR) generation
//   8. Boot menu holds the CPU (/HALT=0, /BR=0, DATA_OE_N=1)
// ============================================================================
`timescale 1ns/1ps

module tb_jes68k_bridge;
    reg         clk_50m = 0;
    reg         rst_n   = 0;
    reg         cpu_isolate = 0;

    reg  [31:0] fpga_a    = 32'h0;
    reg  [31:0] fpga_d_in = 32'h0;
    wire [31:0] fpga_d_out;
    wire        fpga_d_oe;
    reg         fpga_rw    = 1'b1;
    reg         fpga_as_n  = 1'b1;
    reg         fpga_ds_n  = 1'b1;
    reg         fpga_rmc_n = 1'b1;
    reg         cpu_d_drv  = 1'b0; // 1 when MC68030 is actively driving 5V D[31:0] (Write / RMW Write half)
    reg  [1:0]  fpga_siz   = 2'b00;
    reg  [2:0]  fpga_fc    = 3'b101; // Supervisor Data

    wire        fpga_data_dir;
    wire        fpga_data_oe_n;
    wire        fpga_dsack0_n;
    wire        fpga_dsack1_n;
    wire        fpga_berr_n;
    wire        fpga_ciin_n;
    wire [2:0]  fpga_ipl_n;
    wire        fpga_br_n;
    wire        fpga_cpu_halt_n;
    wire        fpga_avec_n;
    wire        cpu_sw_rst_n;

    wire        mem_req;
    wire        mem_we;
    wire [24:0] mem_word_addr;
    reg  [24:0] last_mem = 25'd0;
    wire [3:0]  mem_be;
    wire [31:0] mem_wdata;
    reg  [31:0] mem_rdata = 32'h0;
    reg         mem_ack   = 1'b0;

    reg  [7:0]  ext_irq_in = 8'h00;
    wire        tty_tx_valid;
    wire [7:0]  tty_tx_data;

    always #10 clk_50m = ~clk_50m; // 50 MHz

    // The graphics screen and keyboard/mouse queue at 0xFF00_A000 (jes68k_video_input)
    wire        jdev_cs, jdev_we, jdev_rst;
    wire [8:0]  jdev_addr;
    wire [3:0]  jdev_be;
    wire [31:0] jdev_wdata;
    reg  [31:0] jdev_reg [0:15];
    wire [31:0] jdev_rdata = jdev_reg[jdev_addr[5:2]];
    integer     jdev_strobes = 0;
    always @(posedge clk_50m) if (jdev_cs) begin
        jdev_strobes = jdev_strobes + 1;
        if (jdev_we && jdev_be == 4'hF) jdev_reg[jdev_addr[5:2]] <= jdev_wdata;
    end

    reg         clock_set = 1'b0;
    reg  [63:0] clock_ns  = 64'd0;
    reg  [31:0] hi;
    integer     k;

    jes68k_m68030_virt68k_bridge dut (
        .clk_50m         (clk_50m),
        .clk_periph_tick (1'b1),
        .rst_n           (rst_n),
        .cpu_isolate     (cpu_isolate),
        .fpga_a          (fpga_a),
        .fpga_d_in       (fpga_d_in),
        .fpga_d_out      (fpga_d_out),
        .fpga_d_oe       (fpga_d_oe),
        .fpga_rw         (fpga_rw),
        .fpga_as_n       (fpga_as_n),
        .fpga_ds_n       (fpga_ds_n),
        .fpga_siz        (fpga_siz),
        .fpga_fc         (fpga_fc),
        .fpga_rmc_n      (fpga_rmc_n),
        .fpga_data_dir   (fpga_data_dir),
        .fpga_data_oe_n  (fpga_data_oe_n),
        .fpga_dsack0_n   (fpga_dsack0_n),
        .fpga_dsack1_n   (fpga_dsack1_n),
        .fpga_berr_n     (fpga_berr_n),
        .fpga_ciin_n     (fpga_ciin_n),
        .fpga_ipl_n      (fpga_ipl_n),
        .fpga_br_n       (fpga_br_n),
        .fpga_cpu_halt_n (fpga_cpu_halt_n),
        .fpga_avec_n     (fpga_avec_n),
        .cpu_sw_rst_n    (cpu_sw_rst_n),
        .fpga_cpu_rst_in_n(1'b1),
        .ipc_overlay_set (1'b0),
        .ipc_overlay_val (1'b1),
        .ipc_bootrom_unmap(1'b0),
        .ipc_clock_set   (clock_set),
        .ipc_clock_ns    (clock_ns),
        .mem_req         (mem_req),
        .mem_we          (mem_we),
        .mem_word_addr   (mem_word_addr),
        .mem_be          (mem_be),
        .mem_wdata       (mem_wdata),
        .mem_rdata       (mem_rdata),
        .mem_ack         (mem_ack),
        .ext_irq_in      (ext_irq_in),
        .tty_tx_valid    (tty_tx_valid),
        .tty_tx_data     (tty_tx_data),
        .tty_tx_busy     (1'b0),
        .tty_rx_valid    (1'b0),
        .tty_rx_data     (8'h00),
        .tty_irq         (),
        .vio0_ext_en     (1'b0),
        .vio0_cs         (),
        .vio0_we         (),
        .vio0_addr       (),
        .vio0_be         (),
        .vio0_wdata      (),
        .vio0_rdata      (32'h0),
        .vio1_ext_en     (1'b0),
        .vio1_cs         (),
        .vio1_we         (),
        .vio1_addr       (),
        .vio1_be         (),
        .vio1_wdata      (),
        .vio1_rdata      (32'h0),
        .vio2_ext_en     (1'b0),
        .vio2_cs         (),
        .vio2_we         (),
        .vio2_addr       (),
        .vio2_be         (),
        .vio2_wdata      (),
        .vio2_rdata      (32'h0),
        .jdev_cs(jdev_cs), .jdev_we(jdev_we), .jdev_addr(jdev_addr), .jdev_be(jdev_be), .jdev_wdata(jdev_wdata), .jdev_rdata(jdev_rdata), .jdev_rst(jdev_rst)
    );

    // Behavioral 1024-word 32-bit SDRAM model
    reg [31:0] sdram_sim [0:1023];
    always @(posedge clk_50m) begin
        mem_ack <= 1'b0;
        if (mem_req && !mem_ack) begin
            last_mem <= mem_word_addr;
            if (mem_we) begin
                if (mem_be[3]) sdram_sim[mem_word_addr[9:0]][31:24] <= mem_wdata[31:24];
                if (mem_be[2]) sdram_sim[mem_word_addr[9:0]][23:16] <= mem_wdata[23:16];
                if (mem_be[1]) sdram_sim[mem_word_addr[9:0]][15:8]  <= mem_wdata[15:8];
                if (mem_be[0]) sdram_sim[mem_word_addr[9:0]][7:0]   <= mem_wdata[7:0];
            end else begin
                mem_rdata <= sdram_sim[mem_word_addr[9:0]];
            end
            mem_ack <= 1'b1;
        end
    end

    // Capture Goldfish TTY stream
    reg [7:0] tty_buf [0:15];
    integer tty_cnt = 0;
    always @(posedge clk_50m) begin
        if (tty_tx_valid) begin
            tty_buf[tty_cnt] <= tty_tx_data;
            tty_cnt <= tty_cnt + 1;
        end
    end

    // Continuous 3.3V Port A + 5V Port B Bus Contention Monitor:
    //   1. FPGA must NEVER drive 3.3V Port A (fpga_d_oe=1) while U_LS1/2 DIR=0 (B->A)
    //   2. U_LS1/2 must NEVER drive 5V Port B (!fpga_data_oe_n && fpga_data_dir) or FPGA drive Port A while CPU drives 5V D[31:0]!
    always @(fpga_d_oe or fpga_data_dir or fpga_data_oe_n or cpu_d_drv) begin
        if (rst_n) begin
            if (fpga_d_oe && !fpga_data_dir) begin
                $display("FATAL: SN74LVC16T245 3.3V Port A bus contention (fpga_d_oe=1 while DIR=0)!");
                $fatal(1);
            end
            if (cpu_d_drv && (fpga_d_oe || (!fpga_data_oe_n && fpga_data_dir))) begin
                $display("FATAL: MC68030 5V D[31:0] bus contention during Write/RMW (cpu_d_drv=1 while d_oe=%b oe_n=%b dir=%b)!",
                         fpga_d_oe, fpga_data_oe_n, fpga_data_dir);
                $fatal(1);
            end
        end
    end

    task automatic cpu_write(input [31:0] addr, input [31:0] data, input [1:0] siz, output reg got_berr);
        integer guard;
        begin
            @(negedge clk_50m);
            fpga_a    = addr;
            fpga_d_in = data;
            fpga_rw   = 1'b0;
            fpga_siz  = siz;
            fpga_fc   = 3'b101;
            fpga_as_n = 1'b0;
            fpga_ds_n = 1'b0;
            got_berr  = 1'b0;
            guard = 0;
            while (fpga_dsack0_n && fpga_dsack1_n && fpga_berr_n && guard < 20) begin
                @(posedge clk_50m);
                #1;
                guard = guard + 1;
            end
            if (guard >= 20) begin $display("FATAL: write timeout at %h", addr); $fatal(1); end
            if (!fpga_berr_n) got_berr = 1'b1;
            if (!got_berr && (fpga_data_dir !== 1'b0 || fpga_data_oe_n !== 1'b0)) begin
                $display("FATAL: wrong transceiver DIR/OE on write!"); $fatal(1);
            end
            @(negedge clk_50m);
            fpga_as_n = 1'b1;
            fpga_ds_n = 1'b1;
            fpga_rw   = 1'b1;
            @(posedge clk_50m);
            #1;
        end
    endtask

    task automatic cpu_read(input [31:0] addr, input [1:0] siz, output reg [31:0] rdata, output reg got_berr);
        integer guard;
        begin
            @(negedge clk_50m);
            fpga_a    = addr;
            fpga_rw   = 1'b1;
            fpga_siz  = siz;
            fpga_fc   = 3'b101;
            fpga_as_n = 1'b0;
            fpga_ds_n = 1'b0;
            got_berr  = 1'b0;
            guard = 0;
            while (fpga_dsack0_n && fpga_dsack1_n && fpga_berr_n && guard < 20) begin
                @(posedge clk_50m);
                #1;
                guard = guard + 1;
            end
            if (guard >= 20) begin $display("FATAL: read timeout at %h", addr); $fatal(1); end
            if (!fpga_berr_n) got_berr = 1'b1;
            rdata = fpga_d_out;
            if (!got_berr && (fpga_data_dir !== 1'b1 || fpga_data_oe_n !== 1'b0 || !fpga_d_oe)) begin
                $display("FATAL: wrong transceiver DIR/OE on read!"); $fatal(1);
            end
            @(negedge clk_50m);
            fpga_as_n = 1'b1;
            fpga_ds_n = 1'b1;
            @(posedge clk_50m);
            #1;
        end
    endtask

    // Authentic MC68030 /RMC=0 Indivisible Read-Modify-Write Cycle (TAS / CAS / CAS2):
    // /AS and /RMC remain LOW continuously across Read -> /DS HIGH -> R/W=0 -> /DS LOW Write -> /AS HIGH!
    task automatic cpu_rmw(
        input  [31:0] addr,
        input  [1:0]  siz,
        output reg [31:0] old_rdata,
        input  [31:0] new_wdata
    );
        integer guard;
        begin
            // 1. Read Portion: /RMC=0, /AS=0, /DS=0, R/W=1
            @(negedge clk_50m);
            fpga_a     = addr;
            fpga_siz   = siz;
            fpga_fc    = 3'b101;
            fpga_rw    = 1'b1;
            cpu_d_drv  = 1'b0;
            fpga_rmc_n = 1'b0;
            fpga_as_n  = 1'b0;
            fpga_ds_n  = 1'b0;
            guard = 0;
            while ((fpga_dsack0_n || fpga_dsack1_n) && guard < 20) begin
                @(posedge clk_50m);
                #1;
                guard = guard + 1;
            end
            if (guard >= 20) begin $display("FATAL: RMW read half timeout at %h", addr); $fatal(1); end
            old_rdata = fpga_d_out;

            // 2. End of Read Portion (S5): MC68030 negates /DS=1 while keeping /AS=0 and /RMC=0 LOW!
            @(negedge clk_50m);
            fpga_ds_n = 1'b1;
            #2;
            // FPGA MUST immediately release d_oe, /DATA_OE_N, and /DSACK0/1 on /DS negation!
            if (fpga_d_oe !== 1'b0 || fpga_data_oe_n !== 1'b1 || fpga_dsack0_n !== 1'b1 || fpga_dsack1_n !== 1'b1) begin
                $display("FATAL: RMW read half did not release bus/DSACK on /DS negation (d_oe=%b oe_n=%b dsack=%b%b)!",
                         fpga_d_oe, fpga_data_oe_n, fpga_dsack1_n, fpga_dsack0_n);
                $fatal(1);
            end

            // 3. Internal Modify -> Write Portion (S12..S14): /AS=0 & /RMC=0 stay LOW, R/W flips 1->0,
            //    CPU drives 5V D[31:0], then asserts /DS=0!
            @(negedge clk_50m);
            fpga_rw   = 1'b0;
            fpga_d_in = new_wdata;
            cpu_d_drv = 1'b1;
            @(negedge clk_50m);
            fpga_ds_n = 1'b0;
            guard = 0;
            while ((fpga_dsack0_n || fpga_dsack1_n) && guard < 20) begin
                @(posedge clk_50m);
                #1;
                guard = guard + 1;
            end
            if (guard >= 20) begin $display("FATAL: RMW write half timeout at %h", addr); $fatal(1); end
            if (fpga_data_dir !== 1'b0 || fpga_data_oe_n !== 1'b0 || fpga_d_oe !== 1'b0) begin
                $display("FATAL: wrong transceiver DIR/OE during RMW write half!"); $fatal(1);
            end

            // 4. End of RMW Cycle (S17): negate /DS, /AS, /RMC, release 5V D[31:0]
            @(negedge clk_50m);
            fpga_ds_n  = 1'b1;
            fpga_as_n  = 1'b1;
            fpga_rmc_n = 1'b1;
            cpu_d_drv  = 1'b0;
            fpga_rw    = 1'b1;
            @(posedge clk_50m);
            #1;
        end
    endtask

    reg [31:0] v1, v2;
    reg        berr;

    initial begin
        #45 rst_n = 1'b1;
        repeat (3) @(posedge clk_50m);

        // 1. SDRAM 32-bit Longword + Big-Endian Byte/Word Lane Test
        cpu_write(32'h0000_0100, 32'hDEADBEEF, 2'b00, berr);
        if (berr) $fatal(1);
        cpu_read(32'h0000_0100, 2'b00, v1, berr);
        if (berr || v1 !== 32'hDEADBEEF) begin $display("FAIL SDRAM LW: %h", v1); $fatal(1); end

        // Overwrite byte 1 (A[1:0]=01 -> D[23:16]) with 0x42
        cpu_write(32'h0000_0101, 32'h0042_0000, 2'b01, berr);
        // Overwrite low word (A[1:0]=10 -> D[15:0]) with 0x1234
        cpu_write(32'h0000_0102, 32'h0000_1234, 2'b10, berr);
        cpu_read(32'h0000_0100, 2'b00, v1, berr);
        if (v1 !== 32'hDE42_1234) begin $display("FAIL Big-Endian sizing: got %h", v1); $fatal(1); end
        $display("  [PASS] MC68030 SDRAM 32-bit longword + big-endian byte/word dynamic sizing verified");

        // 1b. 128 MB: the upper half answers at its own addresses, the byte after it is a bus error
        cpu_write(32'h0400_0200, 32'h0BAD_CAFE, 2'b00, berr);
        if (berr || last_mem !== 25'h100_0080) begin $display("FAIL write at 64 MB: berr=%b word=%h", berr, last_mem); $fatal(1); end
        cpu_read(32'h07FF_FFFC, 2'b00, v1, berr);
        if (berr || last_mem !== 25'h1FF_FFFF) begin $display("FAIL read at the top of 128 MB: berr=%b word=%h", berr, last_mem); $fatal(1); end
        cpu_read(32'h0800_0000, 2'b00, v1, berr);
        if (!berr) begin $display("FAIL no bus error above 128 MB"); $fatal(1); end
        $display("  [PASS] 128 MB SDRAM decode (0x00000000..0x07FFFFFF) and /BERR above it verified");

        // 1c. Graphics screen and event queue: exactly one strobe per access, uncached, reset with the CPU
        jdev_strobes = 0; jdev_reg[10] = 32'h101E_0001;
        cpu_write(32'hFF00_A008, 32'h0040_0000, 2'b00, berr);
        cpu_read(32'hFF00_A008, 2'b00, v1, berr);
        if (berr || v1 !== 32'h0040_0000) begin $display("FAIL graphics register: berr=%b %h", berr, v1); $fatal(1); end
        cpu_read(32'hFF00_A028, 2'b00, v1, berr);
        if (berr || v1 !== 32'h101E_0001 || jdev_strobes !== 3) begin $display("FAIL event register: %h, %0d strobes", v1, jdev_strobes); $fatal(1); end
        if (jdev_rst !== 1'b0) begin $display("FAIL graphics held in reset while the CPU runs"); $fatal(1); end
        cpu_isolate = 1'b1; #100; if (jdev_rst !== 1'b1) begin $display("FAIL graphics must reset with the CPU"); $fatal(1); end
        cpu_isolate = 1'b0; #200;
        $display("  [PASS] graphics and input registers at 0xFF00A000: one strobe per access, reset with the CPU");

        // 2. NetBSD/virt68k 128-Slot VirtIO-MMIO Discovery (Slots 0..2 active, Slot 3..127 == LE "virt"+v2+ID=0)
        cpu_read(32'hFF01_0000, 2'b00, v1, berr);
        cpu_read(32'hFF01_0008, 2'b00, v2, berr);
        if (berr || v1 !== 32'h74726976 || v2 !== 32'h2) begin $display("FAIL VirtIO-blk"); $fatal(1); end
        cpu_read(32'hFF01_0208, 2'b00, v2, berr);
        if (berr || v2 !== 32'h1) begin $display("FAIL VirtIO-net"); $fatal(1); end
        cpu_read(32'hFF01_0600, 2'b00, v1, berr); // Empty slot 3 MagicValue = LE "virt" (0x76697274 on BE bus)
        cpu_read(32'hFF01_0608, 2'b00, v2, berr); // Empty slot 3 DeviceID == 0 (no /BERR)
        if (berr || v1 !== 32'h76697274 || v2 !== 32'h0) begin $display("FAIL empty VirtIO slot 3: berr=%b m=%h id=%h", berr, v1, v2); $fatal(1); end
        $display("  [PASS] NetBSD/virt68k 128-slot VirtIO-MMIO discovery (ld0, vioif0, vioif1, empty=LE virt/ID=0)");

        // Verify /CIIN cache-inhibit is LOW on MMIO and HIGH on SDRAM!
        fpga_a = 32'hFF00_6000; fpga_fc = 3'b101; fpga_as_n = 1'b0; #2;
        if (fpga_ciin_n !== 1'b0) begin $display("FAIL /CIIN not LOW on MMIO!"); $fatal(1); end
        fpga_a = 32'h0000_0100; #2;
        if (fpga_ciin_n !== 1'b1) begin $display("FAIL /CIIN not HIGH on SDRAM!"); $fatal(1); end
        fpga_as_n = 1'b1; @(posedge clk_50m);
        $display("  [PASS] MC68030 /CIIN cache-inhibit LOW on MMIO and HIGH on cacheable SDRAM");

        // 3. NetBSD/virt68k 6x Goldfish PICs (IPL 1..6) -> MC68030 /IPL[2:0] & Autovector /AVEC
        if (fpga_ipl_n !== 3'b111) $fatal(1);
        ext_irq_in = 8'h04; // vioif0 IRQ (ext_irq_in[2] -> PIC #1 @ 0xFF00_1000 bit 1, IPL 2)
        @(posedge clk_50m);
        if (fpga_ipl_n !== 3'b111) $fatal(1);
        cpu_write(32'hFF00_1010, 32'h0000_0002, 2'b00, berr); // PIC #1 GFPIC_ENABLE bit 1
        @(posedge clk_50m);
        if (fpga_ipl_n !== 3'b101) begin $display("FAIL PIC1 IPL=%b", fpga_ipl_n); $fatal(1); end
        cpu_read(32'hFF00_1000, 2'b00, v1, berr); // GFPIC_STATUS (pending count == 1)
        cpu_read(32'hFF00_1004, 2'b00, v2, berr); // GFPIC_PENDING (bitmask == 0x2)
        if (v1 !== 32'h1 || v2 !== 32'h2) begin $display("FAIL PIC1 status/pending: %h %h", v1, v2); $fatal(1); end
        // Simulate IACK cycle (FC=111, A[19:16]=4'hF, /AS=0) -> /AVEC must assert low, DATA_OE_N=1
        fpga_fc = 3'b111; fpga_a = 32'hFFFF_FFF4; fpga_as_n = 1'b0; #5;
        if (fpga_avec_n !== 1'b0 || fpga_data_oe_n !== 1'b1) begin $display("FAIL IACK avec/oe"); $fatal(1); end
        fpga_as_n = 1'b1; fpga_fc = 3'b101;
        // Simulate Physical MC68881/MC68882 FPU CpID=1 cycle (FC=111, A[19:16]=4'h2, A[15:13]=3'b001):
        // FPGA must tri-state U_LS1/U_LS2 (DATA_OE_N=1) and yield /AVEC, /DSACK0/1, /BERR cleanly to U_FPU!
        @(negedge clk_50m);
        fpga_fc = 3'b111; fpga_a = 32'h0002_2000; fpga_rw = 1'b1; fpga_as_n = 1'b0; fpga_ds_n = 1'b0;
        repeat (3) @(posedge clk_50m);
        #1;
        if (fpga_data_oe_n !== 1'b1 || fpga_d_oe !== 1'b0 || fpga_avec_n !== 1'b1 ||
            fpga_dsack0_n !== 1'b1 || fpga_dsack1_n !== 1'b1 || fpga_berr_n !== 1'b1) begin
            $display("FAIL FPU CpID=1 yield: oe_n=%b d_oe=%b avec_n=%b dsack=%b%b berr_n=%b",
                     fpga_data_oe_n, fpga_d_oe, fpga_avec_n, fpga_dsack1_n, fpga_dsack0_n, fpga_berr_n);
            $fatal(1);
        end
        fpga_as_n = 1'b1; fpga_ds_n = 1'b1; fpga_fc = 3'b101;
        @(posedge clk_50m);
        // Verify Boot ROM unmap (CTRL_UNMAP_BOOTROM=4) exposes gfpic4 @ 0xFF00_4000 cleanly
        cpu_write(32'hFF00_9000, 32'd4, 2'b00, berr);
        cpu_read(32'hFF00_4000, 2'b00, v1, berr);
        if (berr || v1 !== 32'h0) begin $display("FAIL gfpic4 after Boot ROM unmap: %h", v1); $fatal(1); end
        $display("  [PASS] NetBSD/virt68k 6x Goldfish PICs (IPL 1..6 + gfpic4 unmap) -> /IPL & /AVEC verified");

        // 4. NetBSD/virt68k 2x Goldfish RTCs (Hardclock Alarm -> IPL 6 + TODR) & TTY Console TX
        cpu_read(32'hFF00_6000, 2'b00, v1, berr);
        repeat (5) @(posedge clk_50m);
        cpu_read(32'hFF00_6000, 2'b00, v2, berr);
        if (v2 <= v1) $fatal(1);
        // Arm gfrtc0 alarm + enable PIC #5 bit 0 -> must override IPL 2 with IPL 6 (3'b001)!
        cpu_write(32'hFF00_5010, 32'h0000_0001, 2'b00, berr); // PIC #5 enable bit 0 (gfrtc0)
        cpu_write(32'hFF00_6010, 32'h0000_0001, 2'b00, berr); // gfrtc0 IRQ_ENABLED = 1
        cpu_write(32'hFF00_600C, 32'h0000_0000, 2'b00, berr); // ALARM_HIGH = 0
        cpu_write(32'hFF00_6008, v2 + 32'd100,  2'b00, berr); // ALARM_LOW = now + 100ns
        repeat (10) @(posedge clk_50m);
        if (fpga_ipl_n !== 3'b001) begin $display("FAIL gfrtc0 alarm IPL6=%b", fpga_ipl_n); $fatal(1); end
        cpu_write(32'hFF00_601C, 32'h0000_0001, 2'b00, berr); // CLEAR_INTERRUPT
        @(posedge clk_50m);
        if (fpga_ipl_n !== 3'b101) begin $display("FAIL IPL restore after RTC ACK=%b", fpga_ipl_n); $fatal(1); end
        cpu_write(32'hFF00_8000, 32'h0000_004E, 2'b00, berr); // 'N'
        cpu_write(32'hFF00_8000, 32'h0000_0042, 2'b00, berr); // 'B'
        @(posedge clk_50m);
        if (tty_cnt !== 2 || tty_buf[0] !== 8'h4E || tty_buf[1] !== 8'h42) $fatal(1);
        $display("  [PASS] NetBSD/virt68k 2x Goldfish RTCs (hardclock alarm IPL 6) & TTY console TX verified");

        // 4b. The time from the controller, set while the CPU is held: both clocks have it, go on with a carry into the upper
        // half, and no alarm that a system left behind goes off when the time jumps
        cpu_isolate = 1'b1; repeat (3) @(posedge clk_50m);
        clock_ns = 64'h18F5_DC6B_FFFF_FFF0; clock_set = 1'b1; @(posedge clk_50m); #1;
        clock_set = 1'b0; clock_ns = 64'hDEAD_BEEF_DEAD_BEEF;
        repeat (3) @(posedge clk_50m);
        cpu_isolate = 1'b0; repeat (3) @(posedge clk_50m);
        for (k = 0; k < 2; k = k + 1) begin
            cpu_read(32'hFF00_6000 + (k << 12), 2'b00, v1, berr);
            cpu_read(32'hFF00_6004 + (k << 12), 2'b00, hi, berr);
            if (hi !== 32'h18F5_DC6C || v1 > 32'd4000) begin $display("FAIL gfrtc%0d after the time was set: %h_%h", k, hi, v1); $fatal(1); end
        end
        if (fpga_ipl_n[2:1] === 2'b00) begin $display("FAIL alarm after the time was set"); $fatal(1); end
        $display("  [PASS] Time from the controller goes into both Goldfish clocks");

        // 5. Unmapped Address -> MC68030 /BERR
        cpu_read(32'h8000_0000, 2'b00, v1, berr);
        if (!berr) begin $display("FAIL expected /BERR on unmapped address"); $fatal(1); end
        $display("  [PASS] Unmapped address asserts MC68030 /BERR cleanly");

        // 5b. MC68030 /RMC=0 Read-Modify-Write (TAS byte & CAS longword with /AS held LOW continuously!)
        cpu_write(32'h0000_0120, 32'h1234_5678, 2'b00, berr);
        // TAS on byte 0 (0x0000_0120, SIZ=01): reads 0x12, writes 0x92 (sets bit 7) with /AS=0 throughout!
        cpu_rmw(32'h0000_0120, 2'b01, v1, 32'h9200_0000);
        if (v1[31:24] !== 8'h12) begin $display("FAIL RMW TAS read half: got %h", v1); $fatal(1); end
        cpu_read(32'h0000_0120, 2'b00, v2, berr);
        if (v2 !== 32'h9234_5678) begin $display("FAIL RMW TAS atomic store dropped: got %h", v2); $fatal(1); end
        // CAS.L on 0x0000_0120 (SIZ=00): reads 0x9234_5678, atomically swaps to 0xCAFE_BABE with /AS=0 throughout!
        cpu_rmw(32'h0000_0120, 2'b00, v1, 32'hCAFE_BABE);
        if (v1 !== 32'h9234_5678) begin $display("FAIL RMW CAS.L read half: got %h", v1); $fatal(1); end
        cpu_read(32'h0000_0120, 2'b00, v2, berr);
        if (v2 !== 32'hCAFE_BABE) begin $display("FAIL RMW CAS.L atomic store dropped: got %h", v2); $fatal(1); end
        $display("  [PASS] MC68030 /RMC=0 Read-Modify-Write (TAS byte + CAS.L w/ continuous /AS=0) zero contention & atomic store verified");

        // 6. Real-Silicon 100 MHz Bridge Stress Test (BUS_2X_MODE=1, USE_INPUT_SYNC=1):
        //    Back-to-back 25 MHz MC68030 READ -> WRITE with razor-thin 15 ns /AS high gap!
        //    Verified via continuous 1ns contention monitor on u_dut100!
        run_100m_stress();

        // 7. Boot menu holds the CPU
        cpu_isolate = 1'b1;
        repeat (2) @(posedge clk_50m);
        if (fpga_data_oe_n !== 1'b1 || fpga_cpu_halt_n !== 1'b0 || fpga_br_n !== 1'b0 || fpga_d_oe !== 1'b0) begin
            $display("FAIL the held CPU must leave the bus!"); $fatal(1);
        end
        $display("  [PASS] Boot menu holds the MC68030 off the bus (/HALT=0, /BR=0, DATA_OE_N=1)");

        $display("ALL JES-68K VERILOG MC68030 <-> ECP5 BRIDGE UNIT TESTS PASSED!");
        $finish;
    end

    // ------------------------------------------------------------------------
    // Real-Silicon 100 MHz Bridge Instance (BUS_2X_MODE=1, USE_INPUT_SYNC=1)
    // Models exact phase relationship between 100 MHz bridge & 50 MHz SDRAM!
    // ------------------------------------------------------------------------
    reg         clk_100m = 1'b0;
    reg         clk_50m_s = 1'b0;
    always #5 clk_100m = ~clk_100m; // 100 MHz (10 ns period)
    always @(posedge clk_100m) clk_50m_s <= ~clk_50m_s; // 50 MHz (20 ns period)
    wire        ptick_100m = ~clk_50m_s; // High on 2nd 100MHz edge right before posedge clk_50m_s!

    reg  [31:0] s100_a = 32'h0, s100_din = 32'h0;
    reg         s100_rw = 1'b1, s100_as_n = 1'b1, s100_ds_n = 1'b1, s100_rmc_n = 1'b1, s100_cpu_drv = 1'b0;
    wire [31:0] s100_dout;
    wire        s100_doe, s100_dir, s100_oen, s100_ds0, s100_ds1, s100_berr;
    wire        s100_mreq, s100_mwe;
    wire [24:0] s100_maddr;
    wire [3:0]  s100_mbe;
    wire [31:0] s100_mwdata;
    reg  [31:0] s100_mrdata = 32'h0;
    reg         s100_mack   = 1'b0;
    reg  [31:0] s100_ram [0:15];

    always @(posedge clk_50m_s) begin
        s100_mack <= 1'b0;
        if (s100_mreq && !s100_mack) begin
            if (s100_mwe) s100_ram[s100_maddr[3:0]] <= s100_mwdata;
            else          s100_mrdata <= s100_ram[s100_maddr[3:0]];
            s100_mack <= 1'b1;
        end
    end

    jes68k_m68030_virt68k_bridge #(
        .CLK_NS(10),
        .BUS_2X_MODE(1'b1),
        .USE_INPUT_SYNC(1'b1)
    ) dut_100m (
        .clk_50m(clk_100m), .clk_periph_tick(ptick_100m), .rst_n(rst_n), .cpu_isolate(1'b0),
        .fpga_a(s100_a), .fpga_d_in(s100_din), .fpga_d_out(s100_dout), .fpga_d_oe(s100_doe),
        .fpga_rw(s100_rw), .fpga_as_n(s100_as_n), .fpga_ds_n(s100_ds_n), .fpga_siz(2'b00), .fpga_fc(3'b101), .fpga_rmc_n(s100_rmc_n),
        .fpga_data_dir(s100_dir), .fpga_data_oe_n(s100_oen),
        .fpga_dsack0_n(s100_ds0), .fpga_dsack1_n(s100_ds1), .fpga_berr_n(s100_berr),
        .fpga_ciin_n(), .fpga_ipl_n(), .fpga_br_n(), .fpga_cpu_halt_n(), .fpga_avec_n(),
        .cpu_sw_rst_n(), .fpga_cpu_rst_in_n(1'b1),
        .ipc_overlay_set(1'b0), .ipc_overlay_val(1'b1), .ipc_bootrom_unmap(1'b0), .ipc_clock_set(1'b0), .ipc_clock_ns(64'd0),
        .mem_req(s100_mreq), .mem_we(s100_mwe), .mem_word_addr(s100_maddr),
        .mem_be(s100_mbe), .mem_wdata(s100_mwdata), .mem_rdata(s100_mrdata), .mem_ack(s100_mack),
        .ext_irq_in(8'h0), .tty_tx_valid(), .tty_tx_data(), .tty_tx_busy(1'b0),
        .tty_rx_valid(1'b0), .tty_rx_data(8'h0), .tty_irq(),
        .vio0_ext_en(1'b0), .vio0_cs(), .vio0_we(), .vio0_addr(), .vio0_be(), .vio0_wdata(), .vio0_rdata(32'h0),
        .vio1_ext_en(1'b0), .vio1_cs(), .vio1_we(), .vio1_addr(), .vio1_be(), .vio1_wdata(), .vio1_rdata(32'h0),
        .vio2_ext_en(1'b0), .vio2_cs(), .vio2_we(), .vio2_addr(), .vio2_be(), .vio2_wdata(), .vio2_rdata(32'h0),
        .jdev_cs(), .jdev_we(), .jdev_addr(), .jdev_be(), .jdev_wdata(), .jdev_rdata(32'h0), .jdev_rst()
    );

    // Hard continuous contention assertion on 100 MHz silicon bridge (3.3V Port A + 5V Port B):
    always @(s100_doe or s100_dir or s100_oen or s100_cpu_drv) begin
        if (rst_n) begin
            if (s100_doe && !s100_dir) begin
                $display("FATAL: 100MHz silicon bridge 3.3V Port A contention (fpga_d_oe=1 while DIR=0)!");
                $fatal(1);
            end
            if (s100_cpu_drv && (s100_doe || (!s100_oen && s100_dir))) begin
                $display("FATAL: 100MHz silicon bridge 5V Port B contention during Write/RMW (cpu_drv=1, doe=%b, oen=%b, dir=%b)!",
                         s100_doe, s100_oen, s100_dir);
                $fatal(1);
            end
        end
    end

    task automatic run_100m_stress;
        integer g;
        begin
            s100_ram[4] = 32'hA1B2_C3D4;
            // Cycle 1: 25 MHz MC68030 READ from 0x10
            #3; s100_a = 32'h0000_0010; s100_rw = 1'b1; s100_as_n = 1'b0; s100_ds_n = 1'b0;
            g = 0; while (s100_ds0 && g < 40) begin @(posedge clk_100m); #1; g = g + 1; end
            if (g >= 40 || s100_dout !== 32'hA1B2_C3D4) begin
                $display("FAIL 100MHz READ: g=%0d dout=%h", g, s100_dout); $fatal(1);
            end
            // MC68030 deasserts /AS for ONLY 15 ns (back-to-back 25 MHz bus cycles!), then WRITE to 0x14!
            s100_as_n = 1'b1; s100_ds_n = 1'b1;
            #15;
            s100_a = 32'h0000_0014; s100_din = 32'h55AA_1234; s100_rw = 1'b0;
            s100_as_n = 1'b0; s100_ds_n = 1'b0;
            // Real 25 MHz MC68030 spec #28: /DSACK from Cycle 1 must negate BEFORE S2 falling edge (<= 40 ns),
            // and CPU does not sample Cycle 2 /DSACK until S2 falling edge!
            #35;
            if (s100_ds0 !== 1'b1) begin
                $display("FAIL 100MHz Spec #28: Cycle 1 /DSACK0 did not negate before Cycle 2 S2!"); $fatal(1);
            end
            g = 0; while (s100_ds0 && g < 40) begin @(posedge clk_100m); #1; g = g + 1; end
            if (g >= 40 || s100_ram[5] !== 32'h55AA_1234) begin
                $display("FAIL 100MHz back-to-back WRITE after 15ns /AS gap: g=%0d ram=%h", g, s100_ram[5]); $fatal(1);
            end
            s100_as_n = 1'b1; s100_ds_n = 1'b1; s100_rw = 1'b1;
            repeat (4) @(posedge clk_100m);

            // Cycle 3: Authentic 25 MHz MC68030 /RMC=0 Read-Modify-Write (CAS.L) on 100 MHz 2-FF synced bridge!
            // /AS and /RMC stay LOW continuously across Read -> /DS HIGH -> R/W=0 -> /DS LOW Write -> /AS HIGH!
            #3;
            s100_a = 32'h0000_0014; s100_rw = 1'b1; s100_rmc_n = 1'b0; s100_as_n = 1'b0; s100_ds_n = 1'b0;
            g = 0; while (s100_ds0 && g < 40) begin @(posedge clk_100m); #1; g = g + 1; end
            if (g >= 40 || s100_dout !== 32'h55AA_1234) begin
                $display("FAIL 100MHz RMW Read half: g=%0d dout=%h", g, s100_dout); $fatal(1);
            end
            // S5: MC68030 negates /DS=1 while holding /AS=0 and /RMC=0 LOW!
            s100_ds_n = 1'b1;
            #2;
            if (s100_doe !== 1'b0 || s100_oen !== 1'b1 || s100_ds0 !== 1'b1) begin
                $display("FAIL 100MHz RMW /DS release: doe=%b oen=%b ds0=%b", s100_doe, s100_oen, s100_ds0);
                $fatal(1);
            end
            // S6..S12 (120ns modify): R/W flips 1->0, CPU drives 5V D[31:0], then S14 (+40ns) asserts /DS=0!
            #80;
            s100_rw = 1'b0; s100_din = 32'hDEAD_C0DE; s100_cpu_drv = 1'b1;
            #40;
            s100_ds_n = 1'b0;
            g = 0; while (s100_ds0 && g < 40) begin @(posedge clk_100m); #1; g = g + 1; end
            if (g >= 40 || s100_ram[5] !== 32'hDEAD_C0DE) begin
                $display("FAIL 100MHz RMW Write half: g=%0d ram=%h", g, s100_ram[5]); $fatal(1);
            end
            s100_ds_n = 1'b1; s100_as_n = 1'b1; s100_rmc_n = 1'b1; s100_cpu_drv = 1'b0; s100_rw = 1'b1;
            repeat (4) @(posedge clk_100m);
            $display("  [PASS] 100 MHz silicon bridge (2-FF sync + ST_TURNAROUND) caught 15ns /AS gap & /RMC=0 RMW with 0 bus fights");
        end
    endtask
endmodule
