// ============================================================================
// JES-68K: the MC68030's bus pins <-> one simple request at a time
//
// Used by the systems whose chips take one access after the other (Genesis, TI
// calculators, OpenBSD's MVME147, Mac). Runs on the 100 MHz bus clock, the system's chips on 50 MHz (same PLL).
// Handshake with the chips: c_req stays up until c_done, c_done until c_req
// has gone; address, data and answer stand still meanwhile.
//
// Pin timing as in jes68k_m68030_virt68k_bridge.v: answers appear registered and
// vanish with /AS or /DS; the data buffers never change direction while on.
// Nothing is cached (/CIIN), so that every access is seen and timed here, except where the
// system says so: cache_ok follows cpu_a without a clock, and is 1 only where memory answers.
// For a read there, c_rdata has to hold the whole long word.
//
// NO_FPU = 1: the software must not see the MC68882. The board selects that chip
// without asking the FPGA, so its cycles are ended with /BERR at once; the CPU
// then takes the line F exception, as if the socket were empty.
//
// VECTORS = 1: the chips give interrupt vectors. An acknowledge cycle is then a read with
// c_fc = 7 and the level in c_addr[3:1]. Otherwise /AVEC answers it, and iack_req reports it.
// ============================================================================
`timescale 1ns/1ps

module jes68k_m68030_port #(parameter NO_FPU = 0, VECTORS = 0) (
    input  wire        clk,
    input  wire        rst_n,
    input  wire        hold,             // the boot menu holds the CPU
    input  wire        cache_ok,         // the long word at cpu_a may stay in the CPU's caches

    input  wire [31:0] cpu_a,
    input  wire [31:0] cpu_d_out,        // from the CPU
    output reg  [31:0] cpu_d_in,         // to the CPU
    output wire        fpga_d_oe,
    input  wire        cpu_rw,
    input  wire        cpu_as_n,
    input  wire        cpu_ds_n,
    input  wire [1:0]  cpu_siz,
    input  wire [2:0]  cpu_fc,
    input  wire        cpu_rmc_n,
    output reg         cpu_data_dir,     // 1 = to the CPU
    output wire        cpu_data_oe_n,
    output wire        cpu_dsack0_n,
    output wire        cpu_dsack1_n,
    output wire        cpu_berr_n,
    output wire        cpu_ciin_n,
    output wire        cpu_avec_n,

    output reg         c_req,
    output reg         c_we,
    output reg         c_rmw,
    output reg  [23:0] c_addr,
    output reg         c_a31,
    output reg  [6:0]  c_a30_24,
    output reg  [2:0]  c_fc,
    output reg  [3:0]  c_be,             // 32-bit port, [3] = D31..D24
    output reg  [1:0]  c_be16,           // 16-bit port, [1] = D31..D24
    output reg  [31:0] c_wdata,
    input  wire        c_done,
    input  wire [31:0] c_rdata,
    input  wire        c_port16,
    input  wire        c_berr,           // with c_done: nobody is there

    output reg         iack_req,         // the CPU takes the interrupt iack_level
    output reg  [2:0]  iack_level,
    input  wire        iack_done
);
    reg [1:0] as_s, ds_s, rw_s, rmc_s, done_s, idone_s;
    always @(posedge clk or negedge rst_n)
        if (!rst_n) begin
            as_s <= 2'b11; ds_s <= 2'b11; rw_s <= 2'b11; rmc_s <= 2'b11; done_s <= 2'b00; idone_s <= 2'b00;
        end else begin
            as_s <= {as_s[0], cpu_as_n}; ds_s <= {ds_s[0], cpu_ds_n}; rw_s <= {rw_s[0], cpu_rw}; rmc_s <= {rmc_s[0], cpu_rmc_n};
            done_s <= {done_s[0], c_done}; idone_s <= {idone_s[0], iack_done};
        end

    wire cpu_space = (cpu_fc == 3'b111);
    wire is_iack   = cpu_space && (cpu_a[19:16] == 4'hF);
    wire is_fpu    = cpu_space && (cpu_a[19:16] == 4'h2) && (cpu_a[15:13] == 3'd1);   // the MC68882 answers itself
    wire no_cop    = (NO_FPU != 0) && !hold && cpu_space && (cpu_a[19:16] == 4'h2) && !cpu_as_n;
    wire off       = cpu_as_n || cpu_ds_n || as_s[0] || ds_s[0];

    reg d_oe_r, oe_n_r, ds0_r, ds1_r, berr_r;
    assign fpga_d_oe     = off ? 1'b0 : d_oe_r;
    assign cpu_data_oe_n = off ? 1'b1 : oe_n_r;
    assign cpu_dsack0_n  = off ? 1'b1 : ds0_r;
    assign cpu_dsack1_n  = off ? 1'b1 : ds1_r;
    assign cpu_berr_n    = no_cop ? 1'b0 : off ? 1'b1 : berr_r;
    assign cpu_ciin_n    = !(!hold && !cpu_as_n && !cpu_space && !cache_ok);
    assign cpu_avec_n    = !(!hold && !cpu_as_n && is_iack && VECTORS == 0);

    // Bytes of a 32-bit port from this address on (MC68030 manual, table 7-4)
    wire [2:0] size  = (cpu_siz == 2'd0) ? 3'd4 : {1'b0, cpu_siz};
    wire [3:0] ones  = (size == 3'd1) ? 4'b1000 : (size == 3'd2) ? 4'b1100 : (size == 3'd3) ? 4'b1110 : 4'b1111;

    localparam [2:0] B_IDLE = 3'd0, B_WR1 = 3'd1, B_WR2 = 3'd2, B_WAIT = 3'd3, B_ACK = 3'd4, B_END = 3'd5, B_IACK = 3'd6;
    reg [2:0] st;
    always @(posedge clk or negedge rst_n)
        if (!rst_n) begin
            st <= B_IDLE; cpu_d_in <= 32'd0; cpu_data_dir <= 1'b1; d_oe_r <= 1'b0; oe_n_r <= 1'b1; ds0_r <= 1'b1; ds1_r <= 1'b1; berr_r <= 1'b1;
            c_req <= 1'b0; c_we <= 1'b0; c_rmw <= 1'b0; c_addr <= 24'd0; c_a31 <= 1'b0; c_a30_24 <= 7'd0; c_fc <= 3'd0; c_be <= 4'd0; c_be16 <= 2'd0; c_wdata <= 32'd0;
            iack_req <= 1'b0; iack_level <= 3'd0;
        end else begin
            if (idone_s[1]) iack_req <= 1'b0;
            case (st)
                B_IDLE: if (!hold && !as_s[1] && !ds_s[1] && !is_fpu && !c_req && !done_s[1]) begin
                    c_addr <= cpu_a[23:0];
                    c_a31  <= cpu_a[31];
                    c_a30_24 <= cpu_a[30:24];
                    c_fc   <= cpu_fc;
                    c_we   <= !rw_s[1];
                    c_rmw  <= !rmc_s[1];
                    c_be   <= ones >> cpu_a[1:0];
                    c_be16 <= {!cpu_a[0], cpu_a[0] || size != 3'd1};
                    if (is_iack && VECTORS == 0) begin
                        iack_req <= 1'b1; iack_level <= cpu_a[3:1]; st <= B_IACK;
                    end else if (cpu_space && !is_iack) begin
                        berr_r <= 1'b0; st <= B_ACK;
                    end else if (!rw_s[1]) begin
                        cpu_data_dir <= 1'b0; oe_n_r <= 1'b0; st <= B_WR1;
                    end else begin
                        cpu_data_dir <= 1'b1; c_req <= 1'b1; st <= B_WAIT;
                    end
                end
                B_WR1: st <= B_WR2;                            // the buffers need up to 7.4 ns to open
                B_WR2: begin c_wdata <= cpu_d_out; c_req <= 1'b1; st <= B_WAIT; end
                B_WAIT: if (done_s[1]) begin
                    c_req    <= 1'b0;
                    cpu_d_in <= c_rdata;
                    d_oe_r   <= !c_we && !c_berr; oe_n_r <= !c_we && c_berr;
                    ds0_r    <= c_port16 || c_berr; ds1_r <= c_berr; berr_r <= !c_berr;
                    st       <= B_ACK;
                end else if (as_s[1]) begin                    // the CPU has given up (reset)
                    oe_n_r <= 1'b1; c_req <= 1'b0; st <= B_END;
                end
                B_ACK: if (as_s[0] || ds_s[0]) begin
                    d_oe_r <= 1'b0; oe_n_r <= 1'b1; ds0_r <= 1'b1; ds1_r <= 1'b1; berr_r <= 1'b1; st <= B_END;
                end
                B_IACK: if (as_s[1]) st <= B_END;
                default: st <= B_IDLE;
            endcase
            if (hold) begin
                st <= B_IDLE; d_oe_r <= 1'b0; oe_n_r <= 1'b1; ds0_r <= 1'b1; ds1_r <= 1'b1; berr_r <= 1'b1; c_req <= 1'b0; iack_req <= 1'b0;
            end
        end
endmodule
