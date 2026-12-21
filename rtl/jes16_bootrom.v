// ============================================================================
// JES-16 (jes68k) — 4 KB On-Chip MC68030RC Stage-1 Boot ROM
// Mapped permanently at 0xFF00_4000..0xFF00_4FFF, with reset vectors
// (0x0000_0000..0x0000_0007) overlaid onto address 0 on power-on reset
// until cleared by writing 0x0000_0001 to JES16_CTRL_BASE (0xFF00_9000).
//
// Verified Motorola MC68030 Machine Code:
//   0x0000: Initial SSP = 0x03FFFFF0 (top of 64 MB SDRAM)
//   0x0004: Initial PC  = 0xFF004040 (high Boot ROM address)
//   0x0040: Print ANSI green banner to Goldfish TTY (0xFF008000 -> HDMI + UART)
//   0x0054: 64 MB SDRAM write/readback test @ 0x00010000 & 0x03FF0000
//   0x007C: Clear reset vector overlay (0xFF009000 <- 1) & print "OK" / "FAIL"
//   0x009E: If magic "JES1" (0x4A455331) is staged @ 0x00001000 -> jmp 0x00001004
//   0x00B2: Otherwise stop #0x2700 cleanly
// ============================================================================
`timescale 1ns/1ps

module jes16_bootrom (
    input  wire [9:0]  word_addr, // 1024 x 32-bit Big-Endian words (4 KB)
    output reg  [31:0] rdata
);
    always @(*) begin
        case (word_addr)
            // Reset Exception Vectors (overlaid at 0x0000_0000..0x0000_0007 on reset)
            10'h000: rdata = 32'h03FF_FFF0; // Initial SSP (top of 64 MB SDRAM)
            10'h001: rdata = 32'hFF00_4040; // Initial PC  (0xFF00_4040)

            // Stage-1 MC68030 Boot & SDRAM Self-Test Code (0x0040..0x00B7)
            // 0x0040: movea.l #0xFF008000, a1  ; 227C FF00 8000
            // 0x0046: lea.l (0x0100, pc), a0   ; 41FA 00B8
            // 0x004A: moveq #0, d0             ; 7000
            // 0x004C: move.b (a0)+, d0         ; 1018
            // 0x004E: beq.s +4 (0x0054)        ; 6704
            // 0x0050: move.l d0, (a1)          ; 2280
            // 0x0052: bra.s -8 (0x004C)        ; 60F8
            10'h010: rdata = 32'h227C_FF00; // 0x0040
            10'h011: rdata = 32'h8000_41FA; // 0x0044
            10'h012: rdata = 32'h00B8_7000; // 0x0048
            10'h013: rdata = 32'h1018_6704; // 0x004C
            10'h014: rdata = 32'h2280_60F8; // 0x0050

            // 0x0054: movea.l #0x00010000, a2  ; 247C 0001 0000
            // 0x005A: move.l #0xA55A1234, d0   ; 203C A55A 1234
            // 0x0060: move.l d0, (a2)          ; 2480
            // 0x0062: move.l (a2), d1          ; 2212
            // 0x0064: cmp.l d0, d1             ; B280
            // 0x0066: bne.s +0x2C (0x0094)     ; 662C
            10'h015: rdata = 32'h247C_0001; // 0x0054
            10'h016: rdata = 32'h0000_203C; // 0x0058
            10'h017: rdata = 32'hA55A_1234; // 0x005C
            10'h018: rdata = 32'h2480_2212; // 0x0060
            10'h019: rdata = 32'hB280_662C; // 0x0064

            // 0x0068: movea.l #0x03FF0000, a2  ; 247C 03FF 0000
            // 0x006E: move.l #0xCAFEBABE, d0   ; 203C CAFE BABE
            // 0x0074: move.l d0, (a2)          ; 2480
            // 0x0076: move.l (a2), d1          ; 2212
            // 0x0078: cmp.l d0, d1             ; B280
            // 0x007A: bne.s +0x18 (0x0094)     ; 6618
            10'h01A: rdata = 32'h247C_03FF; // 0x0068
            10'h01B: rdata = 32'h0000_203C; // 0x006C
            10'h01C: rdata = 32'hCAFE_BABE; // 0x0070
            10'h01D: rdata = 32'h2480_2212; // 0x0074
            10'h01E: rdata = 32'hB280_6618; // 0x0078

            // 0x007C: movea.l #0xFF009000, a2  ; 247C FF00 9000 (JES16_CTRL_BASE)
            // 0x0082: moveq #1, d0             ; 7001 (CTRL_CLEAR_OVERLAY)
            // 0x0084: move.l d0, (a2)          ; 2480
            // 0x0086: lea.l (0x0150, pc), a0   ; 41FA 00C8
            // 0x008A: moveq #0, d0             ; 7000
            // 0x008C: move.b (a0)+, d0         ; 1018
            // 0x008E: beq.s +0x0E (0x009E)     ; 670E
            // 0x0090: move.l d0, (a1)          ; 2280
            // 0x0092: bra.s -8 (0x008C)        ; 60F8
            10'h01F: rdata = 32'h247C_FF00; // 0x007C
            10'h020: rdata = 32'h9000_7001; // 0x0080
            10'h021: rdata = 32'h2480_41FA; // 0x0084
            10'h022: rdata = 32'h00C8_7000; // 0x0088
            10'h023: rdata = 32'h1018_670E; // 0x008C
            10'h024: rdata = 32'h2280_60F8; // 0x0090

            // 0x0094: sdram_fail:
            //         lea.l (0x0160, pc), a0   ; 41FA 00CA
            // 0x0098: bra.s -0x10 (0x008A)     ; 60F0
            // 0x009A: nop; nop                 ; 4E71 4E71
            10'h025: rdata = 32'h41FA_00CA; // 0x0094
            10'h026: rdata = 32'h60F0_4E71; // 0x0098
            // 0x009C: nop (4E71) + 0x009E: movea.l #0x00001000, a2 (247C 0000 1000)
            // 0x00A4: cmpi.l #0x4A455331, (a2) ; 0C92 4A45 5331
            // 0x00AA: bne.s +6 (0x00B2)        ; 6606
            // 0x00AC: jmp 0x00001004.l         ; 4EF9 0000 1004
            // 0x00B2: stop #0x2700             ; 4E72 2700
            // 0x00B6: bra.s -6 (0x00B2)        ; 60FA
            10'h027: rdata = 32'h4E71_247C; // 0x009C
            10'h028: rdata = 32'h0000_1000; // 0x00A0
            10'h029: rdata = 32'h0C92_4A45; // 0x00A4
            10'h02A: rdata = 32'h5331_6606; // 0x00A8
            10'h02B: rdata = 32'h4EF9_0000; // 0x00AC
            10'h02C: rdata = 32'h1004_4E72; // 0x00B0
            10'h02D: rdata = 32'h2700_60FA; // 0x00B4

            // 0x0100: "\x1B[1;32mJES-16 (jes68k) MC68030 Boot ROM v1.0\r\n\x1B[0m64MB SDRAM: \0"
            10'h040: rdata = 32'h1B5B_313B; // ESC [ 1 ;
            10'h041: rdata = 32'h3332_6D4A; // 3 2 m J
            10'h042: rdata = 32'h4553_2D31; // E S - 1
            10'h043: rdata = 32'h3620_286A; // 6   ( j
            10'h044: rdata = 32'h6573_3638; // e s 6 8
            10'h045: rdata = 32'h6B29_204D; // k )   M
            10'h046: rdata = 32'h4336_3830; // C 6 8 0
            10'h047: rdata = 32'h3330_2042; // 3 0   B
            10'h048: rdata = 32'h6F6F_7420; // o o t  
            10'h049: rdata = 32'h524F_4D20; // R O M  
            10'h04A: rdata = 32'h7631_2E30; // v 1 . 0
            10'h04B: rdata = 32'h0D0A_1B5B; // \r \n ESC [
            10'h04C: rdata = 32'h306D_3634; // 0 m 6 4
            10'h04D: rdata = 32'h4D42_2053; // M B   S
            10'h04E: rdata = 32'h4452_414D; // D R A M
            10'h04F: rdata = 32'h3A20_0000; // :   \0 \0

            // 0x0150: "\x1B[32mOK\x1B[0m\r\n\0"
            10'h054: rdata = 32'h1B5B_3332; // ESC [ 3 2
            10'h055: rdata = 32'h6D4F_4B1B; // m O K ESC
            10'h056: rdata = 32'h5B30_6D0D; // [ 0 m \r
            10'h057: rdata = 32'h0A00_0000; // \n \0

            // 0x0160: "\x1B[31mFAIL\x1B[0m\r\n\0"
            10'h058: rdata = 32'h1B5B_3331; // ESC [ 3 1
            10'h059: rdata = 32'h6D46_4149; // m F A I
            10'h05A: rdata = 32'h4C1B_5B30; // L ESC [ 0
            10'h05B: rdata = 32'h6D0D_0A00; // m \r \n \0

            default: rdata = 32'h4E71_4E71; // NOP fill
        endcase
    end
endmodule
