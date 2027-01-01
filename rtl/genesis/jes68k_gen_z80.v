// ============================================================================
// JES-68K — Sega Genesis sound processor (Zilog Z80) for the FPGA
//
// All documented and undocumented instructions, flags 3 and 5 and the internal
// register WZ included, interrupt modes 0, 1 and 2, NMI and HALT.
//
// Speed: the chip works through an instruction as fast as the memory allows and
// then waits. `bal` is the clock periods of the finished instructions minus the
// cen pulses; the next instruction starts when it is not above 0. It stops at
// -32, so a long bus grant is not caught up afterwards.
//
// Bus: req stays high with stable addr, we, io and wdata until ack (one clock,
// at any time, rdata valid with it). Then req is low for at least one clock. A
// running bus cycle ends in order even when z_reset comes.
//
// Bus grant: busack follows busreq as soon as no bus cycle is running, also
// between two bus cycles of an instruction and during z_reset (a real Z80 does
// not answer during reset). The whole chip stands still while the bus is granted.
//
// All inputs belong to clk. While halted there are no bus cycles, only
// instr_done every 4 clock periods. The data bus reads FF when an interrupt is
// taken: mode 0 is RST 38, mode 2 takes the address at I:FF.
//
// cosim/genesis/test_z80.cpp compares it with emulator/src/jes68k_z80.c and
// lists where that differs from the documented Z80.
// ============================================================================
`timescale 1ns/1ps

module jes68k_gen_z80 (
    input  wire        clk,
    input  wire        rst_n,
    input  wire        z_reset,       // /RESET of the Z80, active high
    input  wire        cen,           // one clock per clock period of the Z80
    input  wire        busreq,
    output reg         busack,
    input  wire        irq,           // level
    input  wire        nmi,           // rising edge

    output reg         req,
    output reg         we,
    output reg         io,            // 1 = IN or OUT
    output reg  [15:0] addr,
    output wire [7:0]  wdata,
    input  wire [7:0]  rdata,
    input  wire        ack,

    output reg         instr_done,    // one clock; a second DD or FD in a row counts on its own
    output reg  [5:0]  instr_cycles,
    output wire        halted
);
    // ------------------------------------------------------------------------
    // Registers
    // ------------------------------------------------------------------------
    // Pairs in a small memory: 0 BC, 1 DE, 2 HL, 3 SP, 4 BC', 5 DE', 6 HL',
    // 7 AF', 10 IX, 11 IY. EXX flips bank; EX DE,HL flips sw of that bank,
    // which then exchanges the places of DE and HL.
    reg [7:0]  rfh [0:15];
    reg [7:0]  rfl [0:15];
    reg        bank;
    reg [1:0]  sw;
    reg [7:0]  acc, flg;
    reg [7:0]  ireg, rreg;
    reg [15:0] pc, wz;
    reg [1:0]  im;
    reg        iff1, iff2;
    reg        eidly;                  // EI was the last instruction: no interrupt yet
    reg        chain;                  // a DD or FD was the last one: neither
    reg        hlt;

    localparam FC = 0, FN = 1, FP = 2, FX = 3, FH = 4, FY = 5, FZ = 6, FS = 7;

    // Working registers
    reg [6:0]  st;
    reg [7:0]  ir;
    reg        pcb, ped;               // behind CB, behind ED
    reg [1:0]  idx;                    // 1 = IX, 2 = IY instead of HL
    reg [7:0]  d;                      // last byte read, byte to write, operand
    reg [5:0]  cyc;                    // clock periods of this instruction
    reg        cond;                   // jump taken
    reg        ppc;                    // the push states store PC, not a pair
    reg        vec;                    // interrupt mode 2
    reg        kp;                     // parity from the block I/O sum
    reg signed [7:0] bal;
    reg        nmi_q, nmi_pend;
    reg        rst_pend;               // one clock of reset after rst_n

    assign wdata  = d;
    assign halted = hlt;

    wire [1:0] x = ir[7:6];
    wire [2:0] y = ir[5:3];
    wire [2:0] z = ir[2:0];
    wire [1:0] p = ir[5:4];
    wire       q = ir[3];
    wire       main = !pcb && !ped;
    wire       ix   = (idx != 2'd0);

    // Condition of JR, JP, CALL and RET
    wire [1:0] cc_sel = (x == 2'd0) ? {1'b0, y[1]} : y[2:1];
    wire       cc_bit = (cc_sel == 2'd0) ? flg[FZ] : (cc_sel == 2'd1) ? flg[FC] : (cc_sel == 2'd2) ? flg[FP] : flg[FS];
    wire       cc     = (cc_bit == y[0]);

    // ------------------------------------------------------------------------
    // States
    // ------------------------------------------------------------------------
    localparam [6:0]
        S_INIT = 7'd0,  S_NEXT = 7'd1,  S_OP   = 7'd2,  S_EX   = 7'd3,  S_DONE = 7'd4,
        S_CBD  = 7'd5,  S_CBO  = 7'd6,  S_CBI  = 7'd7,  S_CBX  = 7'd8,  S_CBW  = 7'd9,     // CB
        S_PH0  = 7'd10, S_PH1  = 7'd11, S_PH2  = 7'd12, S_PH3  = 7'd13, S_PH4  = 7'd14,    // push
        S_V1   = 7'd15, S_V2   = 7'd16, S_V3   = 7'd17, S_V4   = 7'd18, S_PCWZ = 7'd19,    // vector, jump
        S_NN1  = 7'd20, S_NN2  = 7'd21, S_NN3  = 7'd22, S_NN4  = 7'd23, S_NN5  = 7'd24, S_NN6 = 7'd25,   // nn, (nn)
        S_LRP  = 7'd26, S_STA1 = 7'd27, S_STA2 = 7'd28, S_LDA  = 7'd29, S_LDR  = 7'd30,    // loads
        S_ID1  = 7'd31, S_ALU  = 7'd32, S_ACC  = 7'd33,                                    // arithmetic
        S_IXD  = 7'd34, S_IXN  = 7'd35, S_MEM  = 7'd36, S_MW   = 7'd37,                    // (HL), (IX+d)
        S_JR0  = 7'd38, S_JR1  = 7'd39,
        S_POP1 = 7'd40, S_POP2 = 7'd41, S_POP3 = 7'd42,
        S_XS1  = 7'd43, S_XS2  = 7'd44, S_XS3  = 7'd45, S_XS4  = 7'd46, S_XS5  = 7'd47, S_XS6 = 7'd48,   // EX (SP),HL
        S_IO1  = 7'd49, S_IO2  = 7'd50, S_IO3  = 7'd51, S_INF  = 7'd52, S_OUTC = 7'd53,    // IN, OUT
        S_LAI  = 7'd54, S_RLD  = 7'd55, S_ADD1 = 7'd56, S_ADD2 = 7'd57,
        S_LD1  = 7'd58, S_LD2  = 7'd59, S_CP1  = 7'd60, S_CP2  = 7'd61,                    // LDI, CPI
        S_IN1  = 7'd62, S_DECB = 7'd63, S_OUT2 = 7'd64, S_K1   = 7'd65, S_K2   = 7'd66, S_K3  = 7'd67,   // INI, OUTI
        S_REP1 = 7'd68, S_REP2 = 7'd69, S_LD3  = 7'd70;

    // Each state takes two clocks: first its control signals go into registers
    // (e_...), then they act (run). The chip moves only when no bus cycle is
    // running and the bus is its own.
    reg  ex;
    wire zrst  = z_reset || rst_pend;  // leaves a running bus cycle alone
    wire start = !instr_done && (bal <= 8'sd0);
    wire own   = !req && !busreq && !busack;
    wire dec   = own && !ex && (st != S_NEXT || start);
    wire run   = own && ex;

    wire take_nmi = nmi_pend && !chain;
    wire take_irq = irq && iff1 && !eidly && !chain;

    // ------------------------------------------------------------------------
    // Control signals of each state
    // ------------------------------------------------------------------------
    localparam [1:0] R_BC = 2'd0, R_DE = 2'd1, R_HL = 2'd2, R_SP = 2'd3;
    localparam [1:0] X_RF = 2'd0, X_PC = 2'd1, X_WZ = 2'd2;
    localparam [2:0] Y_0 = 3'd0, Y_P1 = 3'd1, Y_M1 = 3'd2, Y_MB = 3'd3, Y_D = 3'd4, Y_RF = 3'd5, Y_RFN = 3'd6;
    localparam [2:0] B_H = 3'd0, B_L = 3'd1, B_A = 3'd2, B_F = 3'd3, B_I = 3'd4, B_R = 3'd5, B_0 = 3'd6;
    localparam [1:0] D_KEEP = 2'd0, D_REG = 2'd1, D_ALU = 2'd2, D_RLD = 2'd3;
    localparam [1:0] W_SUM = 2'd0, W_ALU = 2'd1, W_AF = 2'd2;
    localparam [2:0] Z_SUM = 3'd0, Z_D = 3'd1, Z_NMI = 3'd2, Z_INT = 3'd3, Z_RST = 3'd4, Z_VEC = 3'd5;
    localparam [4:0] A_ADD = 5'd0, A_ADC = 5'd1, A_SUB = 5'd2, A_SBC = 5'd3, A_AND = 5'd4, A_XOR = 5'd5, A_OR = 5'd6, A_CP = 5'd7,
                     A_INC = 5'd8, A_DEC = 5'd9, A_NEG = 5'd10, A_DAA = 5'd11, A_CPH = 5'd12, A_D = 5'd13, A_RLD = 5'd14, A_CPL = 5'd15,
                     A_ROT = 5'd16, A_BIT = 5'd17;
    localparam [4:0] F_KEEP = 5'd0, F_ARI = 5'd1, F_CP = 5'd2, F_INC = 5'd3, F_LOG = 5'd4, F_DAA = 5'd5, F_ROTA = 5'd6, F_CPL = 5'd7,
                     F_SCF = 5'd8, F_CCF = 5'd9, F_ROT = 5'd10, F_BIT = 5'd11, F_SZP = 5'd12, F_LAI = 5'd13, F_ADD16 = 5'd14, F_ADC16 = 5'd15,
                     F_LDI = 5'd16, F_CPI = 5'd17, F_CPH = 5'd18, F_K1 = 5'd19, F_K3 = 5'd20, F_REPIO = 5'd21, F_REPXY = 5'd22, F_D = 5'd23, F_AF2 = 5'd24;

    reg [6:0] nst;                     // next state
    reg [1:0] rs, ws;                  // register pair to read, to write
    reg       rx, wx;                  // HL there means IX or IY behind a prefix
    reg       wh, wl;                  // write high byte, low byte
    reg [1:0] wsel;
    reg [1:0] xs;                      // 16-bit adder: left, right
    reg [2:0] ys;
    reg       pcw;                     // PC <= sum
    reg       wzh, wzl;
    reg [2:0] wzs;
    reg [2:0] bs;                      // byte for d
    reg [1:0] ds;
    reg       aw;                      // A <= result
    reg [4:0] aop, fk;
    reg       go, gw, gio;             // start a bus cycle at the left adder input
    reg       rinc;
    reg [2:0] cy;                      // clock periods to add

    // An 8-bit register number: 0..7 = B C D E H L - A
    task read_r8(input [2:0] n, input ux);
        begin
            rs = n[2:1]; rx = ux; xs = X_RF; ds = D_REG;
            bs = (n == 3'd7) ? B_A : n[0] ? B_L : B_H;
        end
    endtask
    task write_r8(input [2:0] n, input ux);
        begin
            ws = n[2:1]; wx = ux; wsel = W_ALU;
            if (n == 3'd7) aw = 1'b1; else begin wh = !n[0]; wl = n[0]; end
        end
    endtask
    task write_rp(input [1:0] n);
        begin ws = n; wh = 1'b1; wl = 1'b1; end
    endtask
    // The next byte of the program: 3 clock periods, an opcode 4 and R counts
    task fetch(input [2:0] n);
        begin go = 1'b1; xs = X_PC; ys = Y_P1; pcw = 1'b1; cy = n; end
    endtask
    task fetch_op;
        begin fetch(3'd4); rinc = 1'b1; end
    endtask
    task read_sp(input inc);
        begin go = 1'b1; rs = R_SP; if (inc) begin ys = Y_P1; write_rp(R_SP); end end
    endtask

    wire [2:0] step  = q ? Y_M1 : Y_P1;         // block instructions: down or up
    wire       is16  = ped || !y[1];            // LD (nn): a pair, not A
    wire       ret   = ped || z == 3'd0 || q;   // the pop states load PC, not a pair

    always @* begin
        nst = S_DONE;
        rs = R_HL; rx = 1'b1; ws = R_HL; wx = 1'b1; wh = 1'b0; wl = 1'b0; wsel = W_SUM;
        xs = X_RF; ys = Y_0; pcw = 1'b0;
        wzh = 1'b0; wzl = 1'b0; wzs = Z_SUM;
        bs = B_A; ds = D_KEEP; aw = 1'b0; aop = A_D; fk = F_KEEP;
        go = 1'b0; gw = 1'b0; gio = 1'b0; rinc = 1'b0; cy = 3'd0;

        case (st)
            // After a reset: AF, SP, IX, IY = FFFF, the rest 0; cyc counts
            S_INIT: begin
                xs = X_WZ; ys = (cyc[3:0] == 4'd3 || cyc[3:1] == 3'd5) ? Y_M1 : Y_0;
                wh = 1'b1; wl = 1'b1; cy = 3'd1;
                nst = (cyc[3:0] == 4'd15) ? S_NEXT : S_INIT;
            end

            S_NEXT:
                if (take_nmi)      begin rinc = 1'b1; cy = 3'd5; wzh = 1'b1; wzl = 1'b1; wzs = Z_NMI; nst = S_PH0; end
                else if (take_irq) begin rinc = 1'b1; cy = 3'd7; wzh = 1'b1; wzl = 1'b1; wzs = Z_INT; nst = S_PH0; end
                else if (hlt)      begin rinc = 1'b1; cy = 3'd4; end
                else               begin fetch_op; nst = S_OP; end

            // The opcode is in d
            S_OP: begin
                nst = S_EX;
                if (main) case (d)
                    8'hCB: if (ix) begin fetch(3'd3); nst = S_CBD; end else begin fetch_op; nst = S_OP; end
                    8'hED: begin fetch_op; nst = S_OP; end
                    8'hDD, 8'hFD: if (ix) nst = S_DONE; else begin fetch_op; nst = S_OP; end
                    default: ;
                endcase
            end

            S_EX:
                if (pcb) begin
                    nst = S_CBX;
                    if (z == 3'd6) begin go = 1'b1; cy = 3'd4; end
                    else read_r8(z, 1'b0);
                end
                else if (ped) case (x)
                    2'd1: case (z)
                        3'd0: begin rs = R_BC; go = 1'b1; gio = 1'b1; cy = 3'd4; ys = Y_P1; wzh = 1'b1; wzl = 1'b1; nst = S_INF; end
                        3'd1: begin read_r8(y, 1'b0); if (y == 3'd6) bs = B_0; nst = S_OUTC; end
                        3'd2: begin wzh = 1'b1; wzl = 1'b1; nst = S_ADD1; end
                        3'd3: begin fetch(3'd3); nst = S_NN1; end
                        3'd4: begin ds = D_REG; nst = S_ACC; end
                        3'd5: begin read_sp(1'b1); cy = 3'd3; nst = S_POP1; end
                        3'd6: ;
                        3'd7: case (y)
                            3'd0, 3'd1: cy = 3'd1;
                            3'd2: begin ds = D_REG; bs = B_I; cy = 3'd1; nst = S_LAI; end
                            3'd3: begin ds = D_REG; bs = B_R; cy = 3'd1; nst = S_LAI; end
                            3'd4, 3'd5: begin go = 1'b1; cy = 3'd3; ys = Y_P1; wzh = 1'b1; wzl = 1'b1; nst = S_RLD; end
                            default: ;
                        endcase
                    endcase
                    2'd2: if (y[2] && !z[2]) begin
                        go = 1'b1; cy = 3'd3; ys = step;
                        if (z[1:0] == 2'd2) begin rs = R_BC; gio = 1'b1; cy = 3'd5; wzh = 1'b1; wzl = 1'b1; end
                        else write_rp(R_HL);
                        case (z[1:0])
                            2'd0: nst = S_LD1;
                            2'd1: nst = S_CP1;
                            2'd2: nst = S_IN1;
                            2'd3: begin cy = 3'd4; nst = S_DECB; end
                        endcase
                    end
                    default: ;
                endcase
                else case (x)
                    2'd0: case (z)
                        3'd0: case (y)
                            3'd0: ;                                                         // NOP
                            3'd1: begin aw = 1'b1; fk = F_AF2; wh = 1'b1; wl = 1'b1; wsel = W_AF; end   // EX AF,AF'
                            3'd2: begin rs = R_BC; ys = Y_MB; write_rp(R_BC); cy = 3'd1; nst = S_JR0; end   // DJNZ
                            default: nst = S_JR0;                                           // JR
                        endcase
                        3'd1: if (!q) begin fetch(3'd3); nst = S_LRP; end                   // LD rp,nn
                              else begin wzh = 1'b1; wzl = 1'b1; nst = S_ADD1; end          // ADD HL,rp
                        3'd2: if (y[2]) begin fetch(3'd3); nst = S_NN1; end                 // LD (nn),HL / A
                              else if (!q) begin ds = D_REG; nst = S_STA1; end              // LD (BC),A
                              else begin rs = p; go = 1'b1; cy = 3'd3; ys = Y_P1; wzh = 1'b1; wzl = 1'b1; nst = S_LDA; end
                        3'd3: begin rs = p; ys = q ? Y_M1 : Y_P1; write_rp(p); cy = 3'd2; end   // INC rp
                        3'd4, 3'd5:                                                         // INC r
                            if (y != 3'd6) begin read_r8(y, 1'b1); nst = S_ID1; end
                            else if (ix) begin fetch(3'd3); nst = S_IXD; end
                            else nst = S_MEM;
                        3'd6: begin                                                         // LD r,n
                            fetch(3'd3);
                            nst = (y != 3'd6) ? S_LDR : ix ? S_IXD : S_MW;
                        end
                        3'd7: begin ds = D_REG; nst = S_ACC; end                            // RLCA ... CCF
                    endcase
                    2'd1:
                        if (y == 3'd6 && z == 3'd6) ;                                       // HALT
                        else if (y != 3'd6 && z != 3'd6) begin read_r8(z, 1'b1); nst = S_LDR; end
                        else if (ix) begin fetch(3'd3); nst = S_IXD; end
                        else nst = S_MEM;
                    2'd2:
                        if (z != 3'd6) begin read_r8(z, 1'b1); nst = S_ALU; end
                        else if (ix) begin fetch(3'd3); nst = S_IXD; end
                        else nst = S_MEM;
                    2'd3: case (z)
                        3'd0: begin                                                         // RET cc
                            cy = 3'd1;
                            if (cc) begin read_sp(1'b1); cy = 3'd4; nst = S_POP1; end
                        end
                        3'd1: if (!q || p == 2'd0) begin read_sp(1'b1); cy = 3'd3; nst = S_POP1; end    // POP, RET
                              else if (p == 2'd2) pcw = 1'b1;                               // JP (HL)
                              else if (p == 2'd3) begin write_rp(R_SP); cy = 3'd2; end      // LD SP,HL
                        3'd2: begin fetch(3'd3); nst = S_NN1; end                           // JP cc
                        3'd3: case (y)
                            3'd0: begin fetch(3'd3); nst = S_NN1; end                       // JP
                            3'd2, 3'd3: begin fetch(3'd3); nst = S_IO1; end                 // OUT (n),A
                            3'd4: begin read_sp(1'b1); cy = 3'd3; nst = S_XS1; end          // EX (SP),HL
                            default: ;                                                      // EX DE,HL, DI, EI
                        endcase
                        3'd4: begin fetch(3'd3); nst = S_NN1; end                           // CALL cc
                        3'd5: if (q) begin fetch(3'd3); nst = S_NN1; end                    // CALL
                              else begin cy = 3'd1; nst = S_PH0; end                        // PUSH
                        3'd6: begin fetch(3'd3); nst = S_ALU; end                           // ALU A,n
                        3'd7: begin cy = 3'd1; wzh = 1'b1; wzl = 1'b1; wzs = Z_RST; nst = S_PH0; end    // RST
                    endcase
                endcase

            // CB: with IX or IY the displacement comes before the opcode
            S_CBD: begin ys = Y_D; wzh = 1'b1; wzl = 1'b1; nst = S_CBO; end
            S_CBO: begin fetch(3'd5); nst = S_CBI; end
            S_CBI: begin go = 1'b1; xs = X_WZ; cy = 3'd4; nst = S_CBX; end
            S_CBX: begin
                aop = (x == 2'd0) ? A_ROT : A_BIT;
                fk  = (x == 2'd0) ? F_ROT : (x == 2'd1) ? F_BIT : F_KEEP;
                if (x != 2'd1) begin
                    if (ix || z == 3'd6) begin ds = D_ALU; nst = S_CBW; end
                    else write_r8(z, 1'b0);
                end
            end
            S_CBW: begin
                go = 1'b1; gw = 1'b1; cy = 3'd3; if (ix) xs = X_WZ;
                if (z != 3'd6) write_r8(z, 1'b0);
            end

            // Push PC or a pair, high byte first
            S_PH0: begin rs = R_SP; ys = Y_M1; write_rp(R_SP); nst = S_PH1; end
            S_PH1: begin
                rs = p; ds = D_REG; bs = B_H; nst = S_PH2;
                if (ppc) xs = X_PC; else if (p == 2'd3) bs = B_A;
            end
            S_PH2: begin go = 1'b1; gw = 1'b1; cy = 3'd3; rs = R_SP; ys = Y_M1; write_rp(R_SP); nst = S_PH3; end
            S_PH3: begin
                rs = p; ds = D_REG; bs = B_L; nst = S_PH4;
                if (ppc) xs = X_PC; else if (p == 2'd3) bs = B_F;
            end
            S_PH4: begin go = 1'b1; gw = 1'b1; cy = 3'd3; rs = R_SP; nst = !ppc ? S_DONE : vec ? S_V1 : S_PCWZ; end

            // Interrupt mode 2
            S_V1: begin ds = D_REG; bs = B_I; nst = S_V2; end
            S_V2: begin wzh = 1'b1; wzl = 1'b1; wzs = Z_VEC; nst = S_V3; end
            S_V3: begin go = 1'b1; cy = 3'd3; xs = X_WZ; ys = Y_P1; wzh = 1'b1; wzl = 1'b1; nst = S_V4; end
            S_V4: begin go = 1'b1; cy = 3'd3; xs = X_WZ; wzl = 1'b1; wzs = Z_D; nst = S_POP3; end
            S_PCWZ: begin xs = X_WZ; pcw = 1'b1; end

            // nn into WZ, then a jump, a call or a load
            S_NN1: begin wzl = 1'b1; wzs = Z_D; fetch(3'd3); nst = S_NN2; end
            S_NN2: begin
                wzh = 1'b1; wzs = Z_D;
                if (main && x == 2'd3) begin
                    if (z[0] || cc) begin
                        nst = z[2] ? S_PH0 : S_PCWZ;
                        if (z[2]) cy = 3'd1;
                    end
                end else begin
                    ds = D_REG; rs = p; bs = is16 ? B_L : B_A; nst = S_NN3;
                end
            end
            S_NN3: begin
                go = 1'b1; gw = !q; cy = 3'd3; xs = X_WZ; ys = Y_P1; wzh = 1'b1; wzl = 1'b1;
                nst = is16 ? S_NN4 : q ? S_LDA : S_STA2;
            end
            S_NN4: begin
                nst = S_NN5; rs = p; ws = p; wsel = W_ALU;
                if (q) wl = 1'b1; else begin ds = D_REG; bs = B_H; end
            end
            S_NN5: begin go = 1'b1; gw = !q; cy = 3'd3; xs = X_WZ; if (q) nst = S_NN6; end
            S_NN6: begin ws = p; wh = 1'b1; wsel = W_ALU; end
            S_LRP: begin ws = p; wl = 1'b1; wsel = W_ALU; fetch(3'd3); nst = S_NN6; end

            S_STA1: begin go = 1'b1; gw = 1'b1; cy = 3'd3; rs = p; ys = Y_P1; wzh = 1'b1; wzl = 1'b1; nst = S_STA2; end
            S_STA2: begin wzh = 1'b1; wzs = Z_D; end                       // A is the high byte of WZ then
            S_LDA:  aw = 1'b1;
            S_LDR:  write_r8(y, x == 2'd0 || z != 3'd6);                    // next to (IX+d), H and L stay H and L

            S_ID1: begin
                aop = z[0] ? A_DEC : A_INC; fk = F_INC;
                if (y == 3'd6) begin ds = D_ALU; nst = S_MW; end else write_r8(y, 1'b1);
            end
            S_ALU: begin
                aop = {2'b00, y}; aw = (y != 3'd7);
                fk  = (y == 3'd7) ? F_CP : y[2] ? F_LOG : F_ARI;
            end
            S_ACC: begin
                aw = 1'b1;
                if (ped) begin aop = A_NEG; fk = F_ARI; end
                else case (y)
                    3'd4:    begin aop = A_DAA; fk = F_DAA; end
                    3'd5:    begin aop = A_CPL; fk = F_CPL; end
                    3'd6:    fk = F_SCF;
                    3'd7:    fk = F_CCF;
                    default: begin aop = A_ROT; fk = F_ROTA; end
                endcase
            end

            // Operand in memory: WZ = IX+d, or HL
            S_IXD: begin
                ys = Y_D; wzh = 1'b1; wzl = 1'b1;
                if (x == 2'd0 && z == 3'd6) nst = S_IXN; else begin cy = 3'd5; nst = S_MEM; end
            end
            S_IXN: begin fetch(3'd5); nst = S_MW; end
            S_MEM:
                if (x == 2'd1 && y == 3'd6) begin read_r8(z, 1'b0); nst = S_MW; end
                else begin
                    go = 1'b1; if (ix) xs = X_WZ;
                    cy  = (x == 2'd0) ? 3'd4 : 3'd3;
                    nst = (x == 2'd0) ? S_ID1 : (x == 2'd1) ? S_LDR : S_ALU;
                end
            S_MW: begin go = 1'b1; gw = 1'b1; cy = 3'd3; if (ix) xs = X_WZ; end

            S_JR0: begin fetch(3'd3); nst = S_JR1; end
            S_JR1: if (cond) begin xs = X_PC; ys = Y_D; wzh = 1'b1; wzl = 1'b1; cy = 3'd5; nst = S_PCWZ; end

            // Pop into a pair, or into PC through WZ
            S_POP1: begin
                nst = S_POP2; ws = p; wsel = W_ALU;
                if (ret) begin wzl = 1'b1; wzs = Z_D; end
                else if (p == 2'd3) fk = F_D;
                else wl = 1'b1;
            end
            S_POP2: begin read_sp(1'b1); cy = 3'd3; nst = S_POP3; end
            S_POP3: begin
                ws = p; wsel = W_ALU;
                if (ppc || ret) begin wzh = 1'b1; wzs = Z_D; nst = S_PCWZ; end
                else if (p == 2'd3) aw = 1'b1;
                else wh = 1'b1;
            end

            S_XS1: begin wzl = 1'b1; wzs = Z_D; read_sp(1'b0); cy = 3'd4; nst = S_XS2; end
            S_XS2: begin wzh = 1'b1; wzs = Z_D; ds = D_REG; bs = B_H; nst = S_XS3; end
            S_XS3: begin go = 1'b1; gw = 1'b1; cy = 3'd3; rs = R_SP; ys = Y_M1; write_rp(R_SP); nst = S_XS4; end
            S_XS4: begin ds = D_REG; bs = B_L; nst = S_XS5; end
            S_XS5: begin go = 1'b1; gw = 1'b1; cy = 3'd5; rs = R_SP; nst = S_XS6; end
            S_XS6: begin xs = X_WZ; write_rp(R_HL); end

            // IN A,(n) and OUT (n),A: A is the high byte of the address
            S_IO1: begin wzl = 1'b1; wzs = Z_D; ds = D_REG; nst = S_IO2; end
            S_IO2: begin wzh = 1'b1; wzs = Z_D; nst = S_IO3; end
            S_IO3: begin
                go = 1'b1; gio = 1'b1; gw = !q; cy = 3'd4; xs = X_WZ; ys = Y_P1; wzh = 1'b1; wzl = 1'b1;
                nst = q ? S_LDA : S_STA2;
            end
            S_INF:  begin fk = F_SZP; if (y != 3'd6) write_r8(y, 1'b0); end
            S_OUTC: begin rs = R_BC; go = 1'b1; gio = 1'b1; gw = 1'b1; cy = 3'd4; ys = Y_P1; wzh = 1'b1; wzl = 1'b1; end

            S_LAI: begin aw = 1'b1; fk = F_LAI; end
            S_RLD: begin aw = 1'b1; aop = A_RLD; fk = F_SZP; ds = D_RLD; cy = 3'd4; nst = S_MW; end

            // 16-bit sums: HL waits in WZ, which is HL+1 afterwards
            S_ADD1: begin
                xs = X_WZ; rs = p; ys = (ped && !q) ? Y_RFN : Y_RF; write_rp(R_HL); cy = 3'd7;
                fk = ped ? F_ADC16 : F_ADD16; nst = S_ADD2;
            end
            S_ADD2: begin xs = X_WZ; ys = Y_P1; wzh = 1'b1; wzl = 1'b1; end

            // Block instructions
            S_LD1: begin rs = R_DE; go = 1'b1; gw = 1'b1; cy = 3'd5; ys = step; write_rp(R_DE); nst = S_LD2; end
            S_LD2: begin
                rs = R_BC; ys = Y_M1; write_rp(R_BC); aop = A_ADD; fk = F_LDI; nst = S_LD3;
            end
            S_LD3: if (y[1] && flg[FP]) nst = S_REP1;
            S_CP1: begin rs = R_BC; ys = Y_M1; write_rp(R_BC); aop = A_SUB; fk = F_CPI; cy = 3'd5; nst = S_CP2; end
            S_CP2: begin
                aop = A_CPH; fk = F_CPH; xs = X_WZ; ys = step; wzh = 1'b1; wzl = 1'b1;
                if (y[1] && flg[FP] && !flg[FZ]) nst = S_REP1;
            end
            S_IN1:  begin go = 1'b1; gw = 1'b1; cy = 3'd3; ys = step; write_rp(R_HL); nst = S_DECB; end
            S_DECB: begin rs = R_BC; ys = Y_MB; write_rp(R_BC); nst = z[0] ? S_OUT2 : S_K1; end
            S_OUT2: begin rs = R_BC; go = 1'b1; gio = 1'b1; gw = 1'b1; cy = 3'd4; ys = step; wzh = 1'b1; wzl = 1'b1; nst = S_K1; end
            // Flags: the byte plus C+1 or C-1 (IN, in WZ) or plus L (OUT), then B
            S_K1:   begin if (!z[0]) xs = X_WZ; ys = Y_D; fk = F_K1; nst = S_K2; end
            S_K2:   begin rs = R_BC; ds = D_REG; bs = B_H; nst = S_K3; end
            S_K3:   begin fk = F_K3; if (y[1] && d != 8'd0) nst = S_REP1; end
            // Repeat: back to the ED; WZ stops one behind it
            S_REP1: begin xs = X_PC; ys = Y_M1; pcw = 1'b1; wzh = 1'b1; wzl = 1'b1; cy = 3'd5; if (z[1]) fk = F_REPIO; nst = S_REP2; end
            S_REP2: begin xs = X_PC; ys = Y_M1; pcw = 1'b1; fk = F_REPXY; end

            S_DONE:  nst = S_NEXT;
            default: ;
        endcase
    end

    // Places in the memory of register pairs: DE is 01 and HL is 10 until
    // EX DE,HL exchanges them
    wire       swn = sw[bank];
    wire [3:0] ra  = (wsel == W_AF)               ? 4'd7 :
                     (rs == R_HL && rx && ix)     ? {3'b101, idx[1]} :
                     (rs == R_SP)                 ? 4'd3 :
                     (rs == R_BC)                 ? {1'b0, bank, 2'b00} : {1'b0, bank, rs ^ {2{swn}}};
    wire [3:0] wa  = (st == S_INIT)               ? cyc[3:0] :
                     (wsel == W_AF)               ? 4'd7 :
                     (ws == R_HL && wx && ix)     ? {3'b101, idx[1]} :
                     (ws == R_SP)                 ? 4'd3 :
                     (ws == R_BC)                 ? {1'b0, bank, 2'b00} : {1'b0, bank, ws ^ {2{swn}}};

    reg [6:0] e_nst;
    reg [3:0] e_ra, e_wa;
    reg       e_wh, e_wl, e_pcw, e_wzh, e_wzl, e_aw, e_go, e_gw, e_gio, e_rinc, e_nmi, e_irq;
    reg [1:0] e_wsel, e_xs, e_ds;
    reg [2:0] e_ys, e_wzs, e_bs, e_cy;
    reg [4:0] e_aop, e_fk;
    always @(posedge clk) if (dec) begin
        e_nst <= nst; e_ra <= ra; e_wa <= wa; e_wh <= wh; e_wl <= wl; e_wsel <= wsel;
        e_xs <= xs; e_ys <= ys; e_pcw <= pcw; e_wzh <= wzh; e_wzl <= wzl; e_wzs <= wzs;
        e_bs <= bs; e_ds <= ds; e_aw <= aw; e_aop <= aop; e_fk <= fk;
        e_go <= go; e_gw <= gw; e_gio <= gio; e_rinc <= rinc; e_cy <= cy;
        e_nmi <= take_nmi; e_irq <= take_irq && !take_nmi;
    end

    wire [15:0] rq = {rfh[e_ra], rfl[e_ra]};

    // ------------------------------------------------------------------------
    // 16-bit adder: addresses, PC, SP, pairs
    // ------------------------------------------------------------------------
    wire [15:0] xv = (e_xs == X_WZ) ? wz : (e_xs == X_PC) ? pc : rq;
    reg  [15:0] yv;
    always @* case (e_ys)
        Y_P1:    yv = 16'h0001;
        Y_M1:    yv = 16'hFFFF;
        Y_MB:    yv = 16'hFF00;
        Y_D:     yv = {{8{d[7]}}, d};
        Y_RF:    yv = rq;
        Y_RFN:   yv = ~rq;
        default: yv = 16'h0000;
    endcase
    wire        ci16 = (e_fk == F_ADC16) && (flg[FC] ^ !q);
    wire [16:0] s17  = {1'b0, xv} + {1'b0, yv} + {16'd0, ci16};
    wire [15:0] s    = s17[15:0];
    wire        s16n = (e_ys == Y_RFN);
    wire        h16  = xv[12] ^ yv[12] ^ s[12] ^ s16n;
    wire        c16  = s17[16] ^ s16n;
    wire        v16  = (xv[15] == yv[15]) && (xv[15] != s[15]);
    wire        c8k  = xv[8] ^ yv[8] ^ s[8];
    wire        bzero = (s[15:8] == 8'd0);
    wire        szero = bzero && (s[7:0] == 8'd0);

    // ------------------------------------------------------------------------
    // 8-bit unit: A or nothing on the left, d on the right
    // ------------------------------------------------------------------------
    wire       lo6 = flg[FH] || (acc[3:0] > 4'd9);
    wire       hi6 = flg[FC] || (acc > 8'h99);
    reg  [7:0] al, bl;
    reg        asub, aci;
    always @* begin
        al = acc; bl = d; asub = 1'b0; aci = 1'b0;
        case (e_aop)
            A_ADC:       aci = flg[FC];
            A_SUB, A_CP: begin asub = 1'b1; aci = 1'b1; end
            A_SBC:       begin asub = 1'b1; aci = !flg[FC]; end
            A_CPH:       begin asub = 1'b1; aci = !flg[FH]; end
            A_NEG:       begin asub = 1'b1; aci = 1'b1; al = 8'd0; end
            A_INC:       begin al = d; bl = 8'd0; aci = 1'b1; end
            A_DEC:       begin al = d; bl = 8'd0; asub = 1'b1; end
            A_DAA:       begin bl = {1'b0, hi6, hi6, 2'b00, lo6, lo6, 1'b0}; asub = flg[FN]; aci = flg[FN]; end
            default: ;
        endcase
    end
    wire [7:0] bx  = bl ^ {8{asub}};
    wire [8:0] sum = {1'b0, al} + {1'b0, bx} + {8'd0, aci};
    wire       h8  = al[4] ^ bl[4] ^ sum[4];
    wire       c8  = sum[8] ^ asub;
    wire       v8  = (al[7] == bx[7]) && (al[7] != sum[7]);

    reg  [7:0] rot;
    always @* case (y)
        3'd0:    rot = {d[6:0], d[7]};
        3'd1:    rot = {d[0], d[7:1]};
        3'd2:    rot = {d[6:0], flg[FC]};
        3'd3:    rot = {flg[FC], d[7:1]};
        3'd4:    rot = {d[6:0], 1'b0};
        3'd5:    rot = {d[7], d[7:1]};
        3'd6:    rot = {d[6:0], 1'b1};
        default: rot = {1'b0, d[7:1]};
    endcase
    wire       rotc = y[0] ? d[0] : d[7];
    wire [7:0] mask = 8'd1 << y;

    reg  [7:0] r;
    always @* case (e_aop)
        A_AND:   r = acc & d;
        A_XOR:   r = acc ^ d;
        A_OR:    r = acc | d;
        A_D:     r = d;
        A_CPL:   r = ~d;
        A_RLD:   r = {acc[7:4], q ? d[7:4] : d[3:0]};
        A_ROT:   r = rot;
        A_BIT:   r = (x == 2'd1) ? (d & mask) : (x == 2'd2) ? (d & ~mask) : (d | mask);
        default: r = sum[7:0];
    endcase

    // ------------------------------------------------------------------------
    // Flags
    // ------------------------------------------------------------------------
    wire rz = (r == 8'd0);
    wire rp = ~^r;
    // the last three bits of B, B+1 or B-1: parity while a block IN or OUT repeats
    wire [2:0] badj = d[2:0] + (!flg[FC] ? 3'd0 : flg[FN] ? 3'd7 : 3'd1);
    reg  [7:0] fn;
    always @* begin
        fn = flg;
        case (e_fk)
            F_ARI:   fn = {r[7], rz, r[5], h8, r[3], v8, asub, c8};
            F_CP:    fn = {r[7], rz, d[5], h8, d[3], v8, 1'b1, c8};
            F_INC:   fn = {r[7], rz, r[5], h8, r[3], v8, asub, flg[FC]};
            F_LOG:   fn = {r[7], rz, r[5], (y == 3'd4), r[3], rp, 2'b00};
            F_DAA:   fn = {r[7], rz, r[5], h8, r[3], rp, flg[FN], hi6};
            F_ROTA:  fn = {flg[7:6], r[5], 1'b0, r[3], flg[FP], 1'b0, rotc};
            F_CPL:   fn = {flg[7:6], r[5], 1'b1, r[3], flg[FP], 1'b1, flg[FC]};
            F_SCF:   fn = {flg[7:6], r[5], 1'b0, r[3], flg[FP], 1'b0, 1'b1};
            F_CCF:   fn = {flg[7:6], r[5], flg[FC], r[3], flg[FP], 1'b0, !flg[FC]};
            F_ROT:   fn = {r[7], rz, r[5], 1'b0, r[3], rp, 1'b0, rotc};
            F_BIT:   fn = {r[7], rz, 1'b0, 1'b1, 1'b0, rz, 1'b0, flg[FC]} |
                          ((ix || z == 3'd6) ? {2'b00, wz[13], 1'b0, wz[11], 3'b000} : {2'b00, d[5], 1'b0, d[3], 3'b000});
            F_SZP:   fn = {r[7], rz, r[5], 1'b0, r[3], rp, 1'b0, flg[FC]};
            F_LAI:   fn = {r[7], rz, r[5], 1'b0, r[3], iff2, 1'b0, flg[FC]};
            F_ADD16: fn = {flg[7:6], s[13], h16, s[11], flg[FP], 1'b0, c16};
            F_ADC16: fn = {s[15], szero, s[13], h16, s[11], v16, s16n, c16};
            F_LDI:   fn = {flg[7:6], r[1], 1'b0, r[3], !szero, 1'b0, flg[FC]};
            F_CPI:   fn = {r[7], rz, 1'b0, h8, 1'b0, !szero, 1'b1, flg[FC]};
            F_CPH:   begin fn[FY] = r[1]; fn[FX] = r[3]; end
            F_K1:    begin fn[FH] = c8k; fn[FC] = c8k; fn[FN] = d[7]; end
            F_K3:    begin fn[FS] = r[7]; fn[FZ] = rz; fn[FY] = r[5]; fn[FX] = r[3]; fn[FP] = rp ^ kp; end
            F_REPIO: begin
                fn[FP] = flg[FP] ^ (^badj);
                fn[FH] = flg[FC] && (d[3:0] == (flg[FN] ? 4'h0 : 4'hF));
            end
            F_REPXY: begin fn[FY] = s[13]; fn[FX] = s[11]; end
            F_D:     fn = d;
            F_AF2:   fn = rq[7:0];
            default: ;
        endcase
    end

    // ------------------------------------------------------------------------
    // Clocked part
    // ------------------------------------------------------------------------
    reg [7:0] db;
    always @* case (e_bs)
        B_H:     db = xv[15:8];
        B_L:     db = xv[7:0];
        B_A:     db = acc;
        B_F:     db = flg;
        B_I:     db = ireg;
        B_R:     db = rreg;
        default: db = 8'h00;
    endcase

    wire [7:0] wdh = (e_wsel == W_AF) ? acc : (e_wsel == W_ALU) ? r : s[15:8];
    wire [7:0] wdl = (e_wsel == W_AF) ? flg : (e_wsel == W_ALU) ? r : s[7:0];
    always @(posedge clk) if (run && e_wh) rfh[e_wa] <= wdh;
    always @(posedge clk) if (run && e_wl) rfl[e_wa] <= wdl;

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            req <= 1'b0; busack <= 1'b0; instr_done <= 1'b0; rst_pend <= 1'b1;
        end else begin
            rst_pend   <= 1'b0;
            busack     <= busreq && (!req || ack);
            instr_done <= run && st == S_DONE && !zrst;
            if (req) begin
                if (ack) req <= 1'b0;
            end else if (run && e_go && !zrst) req <= 1'b1;
        end
    end

    wire cb_now = run && st == S_OP && main && d == 8'hCB;
    wire ed_now = run && st == S_OP && main && d == 8'hED;
    wire ix_now = run && st == S_OP && main && (d == 8'hDD || d == 8'hFD);
    wire ex_now = run && st == S_EX;
    wire ex_ed  = ex_now && ped && x == 2'd1;
    wire ex_3   = ex_now && main && x == 2'd3;

    always @(posedge clk) begin
        nmi_q <= nmi;
        if (zrst) begin
            st <= S_INIT; ex <= 1'b0; cyc <= 6'd0; bal <= 8'sd0; instr_cycles <= 6'd0;
            acc <= 8'hFF; flg <= 8'hFF; pc <= 16'd0; wz <= 16'd0; ireg <= 8'd0; rreg <= 8'd0;
            bank <= 1'b0; sw <= 2'b00; im <= 2'd0; iff1 <= 1'b0; iff2 <= 1'b0; eidly <= 1'b0; chain <= 1'b0; hlt <= 1'b0;
            pcb <= 1'b0; ped <= 1'b0; idx <= 2'd0; ppc <= 1'b0; vec <= 1'b0; nmi_pend <= 1'b0;
        end else begin
            if (nmi && !nmi_q) nmi_pend <= 1'b1;
            if (instr_done || cen)
                if (bal > -8'sd32 || instr_done)
                    bal <= bal + (instr_done ? {2'b00, instr_cycles} : 8'd0) - {7'd0, cen};

            if (req && ack && !we) d <= rdata;

            if (dec) ex <= 1'b1;
            if (run) begin
                ex  <= 1'b0;
                st  <= e_nst;
                cyc <= ((st == S_NEXT) ? 6'd0 : cyc) + {3'd0, e_cy};
                if (e_pcw) pc <= s;
                if (e_wzl) case (e_wzs)
                    Z_SUM:   wz[7:0] <= s[7:0];
                    Z_D:     wz[7:0] <= d;
                    Z_NMI:   wz[7:0] <= 8'h66;
                    Z_INT:   wz[7:0] <= 8'h38;
                    Z_RST:   wz[7:0] <= {2'b00, y, 3'b000};
                    default: wz[7:0] <= 8'hFF;
                endcase
                if (e_wzh) case (e_wzs)
                    Z_SUM:   wz[15:8] <= s[15:8];
                    Z_D, Z_VEC: wz[15:8] <= d;
                    default: wz[15:8] <= 8'h00;
                endcase
                case (e_ds)
                    D_REG:   d <= db;
                    D_ALU:   d <= r;
                    D_RLD:   d <= q ? {d[3:0], acc[3:0]} : {acc[3:0], d[7:4]};
                    default: ;
                endcase
                if (e_aw) acc <= (e_fk == F_AF2) ? rq[15:8] : r;
                flg <= fn;
                if (e_fk == F_K1) kp <= ^s[2:0];
                if (e_rinc) rreg[6:0] <= rreg[6:0] + 7'd1;
                if (e_go) begin addr <= xv; we <= e_gw; io <= e_gio; end

                if (st == S_NEXT) begin
                    eidly <= 1'b0; chain <= 1'b0; ppc <= 1'b0; vec <= 1'b0;
                    if (e_nmi) begin
                        nmi_pend <= nmi && !nmi_q; iff1 <= 1'b0; hlt <= 1'b0; ppc <= 1'b1;
                    end else if (e_irq) begin
                        iff1 <= 1'b0; iff2 <= 1'b0; hlt <= 1'b0; ppc <= 1'b1; vec <= (im == 2'd2);
                    end
                end
                if (st == S_OP || st == S_CBI) ir <= d;
                if (cb_now) pcb <= 1'b1;
                if (ed_now) begin ped <= 1'b1; idx <= 2'd0; end
                if (ix_now) begin idx <= d[5] ? 2'd2 : 2'd1; chain <= ix; end
                if (st == S_DONE) begin
                    instr_cycles <= cyc;
                    pcb <= 1'b0; ped <= 1'b0;
                    if (!chain) idx <= 2'd0;
                end
            end
            if (ex_now && x == 2'd0) cond <= (y == 3'd2) ? !bzero : (y == 3'd3) || cc;
            if (ex_ed && z == 3'd5) iff1 <= iff2;
            if (ex_ed && z == 3'd6) im   <= !y[1] ? 2'd0 : y[0] ? 2'd2 : 2'd1;
            if (ex_ed && z == 3'd7 && y == 3'd0) ireg <= acc;
            if (ex_ed && z == 3'd7 && y == 3'd1) rreg <= acc;
            if (ex_now && main && ir == 8'h76) hlt <= 1'b1;
            if (ex_3 && z == 3'd1 && y == 3'd3) bank <= !bank;
            if (ex_3 && z == 3'd3 && y == 3'd5) sw[bank] <= !swn;
            if (ex_3 && z == 3'd3 && y == 3'd6) begin iff1 <= 1'b0; iff2 <= 1'b0; end
            if (ex_3 && z == 3'd3 && y == 3'd7) begin iff1 <= 1'b1; iff2 <= 1'b1; eidly <= 1'b1; end
            if (ex_3 && (z == 3'd4 || (z == 3'd5 && q) || z == 3'd7)) ppc <= 1'b1;
        end
    end
endmodule
