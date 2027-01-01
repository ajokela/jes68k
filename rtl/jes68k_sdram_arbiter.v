// ============================================================================
// JES-68K — who may use the SDRAM next
//   RP2350B link, CPU, two network ports, SD card (one word each) and the
//   graphics screen (32 words at a time, read only).
// Moved out of jes68k_ecp5_top.v unchanged when the screen was added, so that
// tb_jes68k_video_input.v can load it with every user at once.
// ============================================================================
`timescale 1ns/1ps

module jes68k_sdram_arbiter (
    input  wire        clk,
    input  wire        rst_n,
    input  wire        cpu_rmc_n,        // low during an indivisible read-modify-write of the MC68030

    input  wire        ipc_req,
    input  wire        ipc_we,
    input  wire [24:0] ipc_addr,
    input  wire [3:0]  ipc_be,
    input  wire [31:0] ipc_wdata,
    output wire        ipc_ack,

    input  wire        cpu_req,
    input  wire        cpu_we,
    input  wire [24:0] cpu_addr,
    input  wire [3:0]  cpu_be,
    input  wire [31:0] cpu_wdata,
    output wire        cpu_ack,

    input  wire        net0_req,
    input  wire        net0_we,
    input  wire [24:0] net0_addr,
    input  wire [3:0]  net0_be,
    input  wire [31:0] net0_wdata,
    output wire        net0_ack,

    input  wire        net1_req,
    input  wire        net1_we,
    input  wire [24:0] net1_addr,
    input  wire [3:0]  net1_be,
    input  wire [31:0] net1_wdata,
    output wire        net1_ack,

    input  wire        blk_req,
    input  wire        blk_we,
    input  wire [24:0] blk_addr,
    input  wire [3:0]  blk_be,
    input  wire [31:0] blk_wdata,
    output wire        blk_ack,

    input  wire        vid_req,
    input  wire        vid_urgent,
    input  wire [24:0] vid_addr,
    output wire        vid_ack,

    output wire        sdram_req,
    output wire        sdram_we,
    output wire        sdram_burst,
    output wire [24:0] sdram_word_addr,
    output wire [3:0]  sdram_be,
    output wire [31:0] sdram_wdata,
    input  wire        sdram_ack
);
    localparam [2:0] G_IDLE = 3'd0, G_CPU = 3'd1, G_NET0 = 3'd2, G_NET1 = 3'd3, G_BLK = 3'd4, G_IPC = 3'd5, G_VID = 3'd6;
    reg [2:0] arb_grant;
    reg [1:0] arb_rr;
    reg [1:0] rmc_50m_sync;
    reg       rmc_lock_active;
    reg [7:0] rmc_lock_tmo;

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            arb_grant       <= G_IDLE;
            arb_rr          <= 2'd0;
            rmc_50m_sync    <= 2'b11;
            rmc_lock_active <= 1'b0;
            rmc_lock_tmo    <= 8'd0;
        end else begin
            rmc_50m_sync <= {rmc_50m_sync[0], cpu_rmc_n};
            if (rmc_50m_sync[1] || rmc_lock_tmo == 8'hFF) begin
                rmc_lock_active <= 1'b0;
                rmc_lock_tmo    <= 8'd0;
            end else if (rmc_lock_active) begin
                rmc_lock_tmo <= rmc_lock_tmo + 8'd1;
            end else if (arb_grant == G_CPU && !rmc_50m_sync[1]) begin
                rmc_lock_active <= 1'b1;
                rmc_lock_tmo    <= 8'd0;
            end

            case (arb_grant)
                G_IDLE: begin
                    // Preserve atomic SDRAM Read-Modify-Write while MC68030 holds /RMC LOW
                    if (rmc_lock_active) begin
                        if (cpu_req) arb_grant <= G_CPU;
                    // RP2350B IPC SDRAM Loader gets immediate priority (mostly runs while CPU is held!)
                    end else if (ipc_req) begin
                        arb_grant <= G_IPC;
                    // The screen goes first only while its pixel buffer is less than half full ...
                    end else if (vid_req && vid_urgent) begin
                        arb_grant <= G_VID;
                    // ... otherwise it takes the clocks that nobody else wants
                    end else if (vid_req && !(cpu_req || net0_req || net1_req || blk_req)) begin
                        arb_grant <= G_VID;
                    end else case (arb_rr)
                        2'd0: begin
                            if (cpu_req)       begin arb_grant <= G_CPU;  arb_rr <= 2'd1; end
                            else if (net0_req) begin arb_grant <= G_NET0; arb_rr <= 2'd2; end
                            else if (net1_req) begin arb_grant <= G_NET1; arb_rr <= 2'd3; end
                            else if (blk_req)  begin arb_grant <= G_BLK;  arb_rr <= 2'd0; end
                        end
                        2'd1: begin
                            if (net0_req)      begin arb_grant <= G_NET0; arb_rr <= 2'd2; end
                            else if (net1_req) begin arb_grant <= G_NET1; arb_rr <= 2'd3; end
                            else if (blk_req)  begin arb_grant <= G_BLK;  arb_rr <= 2'd0; end
                            else if (cpu_req)  begin arb_grant <= G_CPU;  arb_rr <= 2'd1; end
                        end
                        2'd2: begin
                            if (net1_req)      begin arb_grant <= G_NET1; arb_rr <= 2'd3; end
                            else if (blk_req)  begin arb_grant <= G_BLK;  arb_rr <= 2'd0; end
                            else if (cpu_req)  begin arb_grant <= G_CPU;  arb_rr <= 2'd1; end
                            else if (net0_req) begin arb_grant <= G_NET0; arb_rr <= 2'd2; end
                        end
                        default: begin
                            if (blk_req)       begin arb_grant <= G_BLK;  arb_rr <= 2'd0; end
                            else if (cpu_req)  begin arb_grant <= G_CPU;  arb_rr <= 2'd1; end
                            else if (net0_req) begin arb_grant <= G_NET0; arb_rr <= 2'd2; end
                            else if (net1_req) begin arb_grant <= G_NET1; arb_rr <= 2'd3; end
                        end
                    endcase
                end
                G_IPC:  if (sdram_ack || !ipc_req)  arb_grant <= G_IDLE;
                G_CPU:  if (sdram_ack || !cpu_req)  arb_grant <= G_IDLE;
                G_NET0: if (sdram_ack || !net0_req) arb_grant <= G_IDLE;
                G_NET1: if (sdram_ack || !net1_req) arb_grant <= G_IDLE;
                G_BLK:  if (sdram_ack || !blk_req)  arb_grant <= G_IDLE;
                G_VID:  if (sdram_ack || !vid_req)  arb_grant <= G_IDLE;
                default: arb_grant <= G_IDLE;
            endcase
        end
    end

    assign sdram_req       = (arb_grant == G_IPC)  ? ipc_req   :
                             (arb_grant == G_CPU)  ? cpu_req   :
                             (arb_grant == G_NET0) ? net0_req  :
                             (arb_grant == G_NET1) ? net1_req  :
                             (arb_grant == G_BLK)  ? blk_req   :
                             (arb_grant == G_VID)  ? vid_req   : 1'b0;
    assign sdram_burst     = (arb_grant == G_VID);
    assign sdram_we        = (arb_grant == G_IPC)  ? ipc_we    :
                             (arb_grant == G_CPU)  ? cpu_we    :
                             (arb_grant == G_NET0) ? net0_we   :
                             (arb_grant == G_NET1) ? net1_we   :
                             (arb_grant == G_BLK)  ? blk_we    : 1'b0;
    assign sdram_word_addr = (arb_grant == G_IPC)  ? ipc_addr  :
                             (arb_grant == G_CPU)  ? cpu_addr  :
                             (arb_grant == G_NET0) ? net0_addr :
                             (arb_grant == G_NET1) ? net1_addr :
                             (arb_grant == G_VID)  ? vid_addr  : blk_addr;
    assign sdram_be        = (arb_grant == G_IPC)  ? ipc_be    :
                             (arb_grant == G_CPU)  ? cpu_be    :
                             (arb_grant == G_NET0) ? net0_be   :
                             (arb_grant == G_NET1) ? net1_be   : blk_be;
    assign sdram_wdata     = (arb_grant == G_IPC)  ? ipc_wdata :
                             (arb_grant == G_CPU)  ? cpu_wdata :
                             (arb_grant == G_NET0) ? net0_wdata:
                             (arb_grant == G_NET1) ? net1_wdata: blk_wdata;
    assign ipc_ack         = (arb_grant == G_IPC)  && sdram_ack;
    assign cpu_ack         = (arb_grant == G_CPU)  && sdram_ack;
    assign net0_ack        = (arb_grant == G_NET0) && sdram_ack;
    assign net1_ack        = (arb_grant == G_NET1) && sdram_ack;
    assign blk_ack         = (arb_grant == G_BLK)  && sdram_ack;
    assign vid_ack         = (arb_grant == G_VID)  && sdram_ack;

endmodule
