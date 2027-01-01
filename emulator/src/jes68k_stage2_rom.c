/*
 * JES-68K — Native MC68030 Stage-2 Interactive Hardware Monitor
 * Staged at 0x0000_1000 (starting with "JES1" magic 0x4A455331) so the real
 * Stage-1 Boot ROM (jes68k_bootrom.v @ 0xFF00_4040) runs the 128 MB SDRAM test,
 * clears the reset overlay, and jumps directly to 0x0000_1004 on the MC68030!
 *
 * Every prompt, command parser, hardware probe (CTRL/RTC/VirtIO-blk/vioif0/vioif1),
 * and ANSI colored output runs as authentic Motorola MC68030 machine code!
 */
#include "jes68k_emu.h"

#include <string.h>

typedef struct {
    uint8_t *buf;
    size_t   cap;
    size_t   pos;
    uint32_t base;
} m68k_asm_t;

static void emit16(m68k_asm_t *a, uint16_t w) {
    if (a->pos + 2u <= a->cap) {
        a->buf[a->pos]     = (uint8_t)(w >> 8);
        a->buf[a->pos + 1] = (uint8_t)(w & 0xFFu);
    }
    a->pos += 2u;
}

static void emit32(m68k_asm_t *a, uint32_t v) {
    emit16(a, (uint16_t)(v >> 16));
    emit16(a, (uint16_t)(v & 0xFFFFu));
}

static uint32_t cur_pc(const m68k_asm_t *a) {
    return a->base + (uint32_t)a->pos;
}

static void patch16(m68k_asm_t *a, size_t off, int16_t disp) {
    uint16_t u = (uint16_t)disp;
    a->buf[off]     = (uint8_t)(u >> 8);
    a->buf[off + 1] = (uint8_t)(u & 0xFFu);
}

static uint32_t emit_str(m68k_asm_t *a, const char *s) {
    if (a->pos & 1u) a->buf[a->pos++] = 0u;
    uint32_t addr = cur_pc(a);
    size_t len = strlen(s) + 1u;
    if (a->pos + len <= a->cap) memcpy(a->buf + a->pos, s, len);
    a->pos += len;
    if (a->pos & 1u) {
        if (a->pos < a->cap) a->buf[a->pos] = 0u;
        a->pos++;
    }
    return addr;
}

/* Helper macros for clean 68030 code emission */
static void op_movea_l_imm(m68k_asm_t *a, uint8_t reg, uint32_t imm) {
    emit16(a, (uint16_t)(0x207Cu | ((uint16_t)(reg & 7u) << 9)));
    emit32(a, imm);
}
static void op_jsr_abs(m68k_asm_t *a, uint32_t target) { emit16(a, 0x4EB9u); emit32(a, target); }
static void op_jmp_abs(m68k_asm_t *a, uint32_t target) { emit16(a, 0x4EF9u); emit32(a, target); }
static void op_cmpi_b_d0(m68k_asm_t *a, uint8_t ch)    { emit16(a, 0x0C00u); emit16(a, (uint16_t)ch); }

/*
 * Builds a complete interactive MC68030 Stage-2 monitor at 0x0000_1000:
 *   Commands: h=help, i=hw probe (CTRL/VirtIO-blk/vioif0/vioif1), r=RTC, m=SDRAM test, c=cls, q=halt
 */
size_t jes68k_build_stage2_monitor(uint8_t *dst, size_t cap) {
    if (!dst || cap < 4096u) return 0u;
    memset(dst, 0, cap);

    /* Place all static strings cleanly at offset 0x0800 (0x0000_1800) */
    m68k_asm_t str = { .buf = dst, .cap = cap, .pos = 0x0800u, .base = 0x00001000u };
    uint32_t s_banner = emit_str(&str,
        "\x1B[1;36m============================================================\r\n"
        "  JES-68K MC68030RC Native Interactive Monitor\r\n"
        "  ECP5-85F | 128MB SDRAM | Dual 100M LAN | VirtIO-MMIO v2\r\n"
        "============================================================\x1B[0m\r\n"
        "Type \x1B[1;33mh\x1B[0m (help), \x1B[1;33mi\x1B[0m (probe hw), \x1B[1;33mr\x1B[0m (RTC), "
        "\x1B[1;33mm\x1B[0m (mem), \x1B[1;33mc\x1B[0m (cls), \x1B[1;33mq\x1B[0m (halt)\r\n"
        "Or drop a NetBSD/virt68k ELF kernel / microSD image above.\r\n");
    uint32_t s_prompt = emit_str(&str, "\r\n\x1B[1;32mjes68k>\x1B[0m ");
    uint32_t s_help = emit_str(&str,
        "\r\n\x1B[1;37mMC68030 Monitor Commands (running natively on 68030 CPU):\x1B[0m\r\n"
        "  \x1B[33mh\x1B[0m  Show this command list\r\n"
        "  \x1B[33mi\x1B[0m  Live hardware probe (CTRL, VirtIO-blk ld0, vioif0, vioif1)\r\n"
        "  \x1B[33mr\x1B[0m  Read live 64-bit Goldfish RTC nanosecond counter\r\n"
        "  \x1B[33mm\x1B[0m  Run 128 MB SDRAM stride pattern write/verify test\r\n"
        "  \x1B[33mc\x1B[0m  Clear 80x30 HDMI VT100 console\r\n"
        "  \x1B[33mq\x1B[0m  Halt MC68030 via BI_VIRT_CTRL_BASE (0xFF009000)\r\n");
    uint32_t s_ctrl   = emit_str(&str, "\r\n  BI_VIRT_CTRL (0xFF009000): 0x");
    uint32_t s_vblk   = emit_str(&str, "\r\n  VirtIO-blk ld0   Magic/ID: 0x");
    uint32_t s_vnet0  = emit_str(&str, "\r\n  VirtIO-net vioif0 MAC[0..3]: 0x");
    uint32_t s_vnet1  = emit_str(&str, "\r\n  VirtIO-net vioif1 MAC[0..3]: 0x");
    uint32_t s_rtc    = emit_str(&str, "\r\n  Goldfish RTC (ns): 0x");
    uint32_t s_memok  = emit_str(&str, "\r\n  SDRAM 0x00100000..0x07F00000 pattern verify: \x1B[1;32mPASS\x1B[0m\r\n");
    uint32_t s_memerr = emit_str(&str, "\r\n  SDRAM pattern verify: \x1B[1;31mFAIL\x1B[0m\r\n");
    uint32_t s_cls    = emit_str(&str, "\x1B[2J\x1B[H");
    uint32_t s_halt   = emit_str(&str, "\r\n\x1B[1;33mSystem halted cleanly via CTRL_HALT (0xFF009000 <- 3).\x1B[0m\r\n");
    uint32_t s_unk    = emit_str(&str, "\r\n  Unknown key (press 'h' for help)\r\n");
    uint32_t s_sp     = emit_str(&str, " / 0x");
    uint32_t s_crlf   = emit_str(&str, "\r\n");

    m68k_asm_t a = { .buf = dst, .cap = cap, .pos = 0u, .base = 0x00001000u };

    /* 0x0000_1000: Magic "JES1" checked by jes68k_bootrom.v */
    emit32(&a, 0x4A455331u);
    /* 0x0000_1004: Entry point -> jump over subroutines to main_start */
    size_t main_jmp_off = a.pos + 2u;
    op_jmp_abs(&a, 0u);

    /* ------------------------------------------------------------------------
     * Subroutine: puts(a0 = NUL-terminated string), uses a1=0xFF008000, d0
     * ------------------------------------------------------------------------ */
    uint32_t fn_puts = cur_pc(&a);
    op_movea_l_imm(&a, 1u, JES68K_ADDR_GFTTY_BASE); /* movea.l #0xFF008000, a1 */
    uint32_t puts_loop = cur_pc(&a);
    emit16(&a, 0x7000u); /* moveq #0, d0 */
    emit16(&a, 0x1018u); /* move.b (a0)+, d0 */
    emit16(&a, 0x6704u); /* beq.s +4 (rts) */
    emit16(&a, 0x2280u); /* move.l d0, (a1) */
    emit16(&a, (uint16_t)(0x6000u | (uint8_t)((int32_t)puts_loop - (int32_t)(cur_pc(&a) + 2u))));
    emit16(&a, 0x4E75u); /* rts */

    /* ------------------------------------------------------------------------
     * Subroutine: puthex32(d2 = uint32_t), uses d0, d1, d2, a1=0xFF008000
     * ------------------------------------------------------------------------ */
    uint32_t fn_puthex32 = cur_pc(&a);
    op_movea_l_imm(&a, 1u, JES68K_ADDR_GFTTY_BASE);
    emit16(&a, 0x7207u); /* moveq #7, d1 (8 nibbles) */
    uint32_t hex_loop = cur_pc(&a);
    emit16(&a, 0xE99Au); /* rol.l #4, d2 */
    emit16(&a, 0x2002u); /* move.l d2, d0 */
    emit16(&a, 0x0280u); emit32(&a, 0x0000000Fu); /* andi.l #0xF, d0 */
    emit16(&a, 0x0C00u); emit16(&a, 0x000Au);     /* cmpi.b #10, d0 */
    emit16(&a, 0x6504u); /* bcs.s +4 (digit 0-9) */
    emit16(&a, 0x0600u); emit16(&a, 0x0007u);     /* addi.b #7, d0 ('A'-'0'-10) */
    emit16(&a, 0x0600u); emit16(&a, 0x0030u);     /* addi.b #'0', d0 */
    emit16(&a, 0x2280u); /* move.l d0, (a1) */
    emit16(&a, 0x51C9u); /* dbf d1, hex_loop */
    emit16(&a, (uint16_t)(int16_t)((int32_t)hex_loop - (int32_t)cur_pc(&a)));
    emit16(&a, 0x4E75u); /* rts */

    /* ------------------------------------------------------------------------
     * Subroutine: getc() -> d0 (polls Goldfish TTY BYTES_READY & CMD_READ_BUFFER)
     * Uses scratch byte @ 0x0000_0F00
     * ------------------------------------------------------------------------ */
    uint32_t fn_getc = cur_pc(&a);
    op_movea_l_imm(&a, 1u, JES68K_ADDR_GFTTY_BASE);
    uint32_t getc_poll = cur_pc(&a);
    emit16(&a, 0x2029u); emit16(&a, 0x0004u); /* move.l 4(a1), d0 (BYTES_READY) */
    emit16(&a, 0x4A80u);                      /* tst.l d0 */
    emit16(&a, 0x6700u);
    emit16(&a, (uint16_t)(int16_t)((int32_t)getc_poll - (int32_t)cur_pc(&a)));
    /* Set DATA_PTR = 0x0000_0F00, DATA_LEN = 1, CMD = 3 (CMD_READ_BUFFER) */
    emit16(&a, 0x237Cu); emit32(&a, 0x00000F00u); emit16(&a, 0x0010u); /* move.l #0xF00, 0x10(a1) */
    emit16(&a, 0x237Cu); emit32(&a, 0x00000001u); emit16(&a, 0x0014u); /* move.l #1, 0x14(a1) */
    emit16(&a, 0x237Cu); emit32(&a, 0x00000003u); emit16(&a, 0x0008u); /* move.l #3, 0x08(a1) */
    emit16(&a, 0x7000u);                                               /* moveq #0, d0 */
    emit16(&a, 0x1039u); emit32(&a, 0x00000F00u);                      /* move.b 0x00000F00.l, d0 */
    emit16(&a, 0x4E75u);                                               /* rts */

    /* ------------------------------------------------------------------------
     * Main Entry Point
     * ------------------------------------------------------------------------ */
    uint32_t main_start = cur_pc(&a);
    /* Patch initial JMP target */
    dst[main_jmp_off + 0] = (uint8_t)(main_start >> 24);
    dst[main_jmp_off + 1] = (uint8_t)((main_start >> 16) & 0xFFu);
    dst[main_jmp_off + 2] = (uint8_t)((main_start >> 8) & 0xFFu);
    dst[main_jmp_off + 3] = (uint8_t)(main_start & 0xFFu);

    /* Print banner */
    op_movea_l_imm(&a, 0u, s_banner);
    op_jsr_abs(&a, fn_puts);

    /* Interactive command loop */
    uint32_t cmd_loop = cur_pc(&a);
    op_movea_l_imm(&a, 0u, s_prompt);
    op_jsr_abs(&a, fn_puts);

    op_jsr_abs(&a, fn_getc);
    /* Echo printable key (0x20..0x7E) */
    emit16(&a, 0x0C00u); emit16(&a, 0x0020u); /* cmpi.b #0x20, d0 */
    emit16(&a, 0x6508u);                      /* bcs.s +8 (skip 6B movea + 2B move.l) */
    op_movea_l_imm(&a, 1u, JES68K_ADDR_GFTTY_BASE);
    emit16(&a, 0x2280u);                      /* move.l d0, (a1) */

    /* Ignore CR/LF cleanly */
    op_cmpi_b_d0(&a, '\r'); emit16(&a, 0x6700u); emit16(&a, (uint16_t)(int16_t)((int32_t)cmd_loop - (int32_t)cur_pc(&a)));
    op_cmpi_b_d0(&a, '\n'); emit16(&a, 0x6700u); emit16(&a, (uint16_t)(int16_t)((int32_t)cmd_loop - (int32_t)cur_pc(&a)));

    /* Dispatch table (patch forward branches cleanly) */
    op_cmpi_b_d0(&a, 'h'); emit16(&a, 0x6700u); size_t br_h = a.pos; emit16(&a, 0u);
    op_cmpi_b_d0(&a, 'i'); emit16(&a, 0x6700u); size_t br_i = a.pos; emit16(&a, 0u);
    op_cmpi_b_d0(&a, 'r'); emit16(&a, 0x6700u); size_t br_r = a.pos; emit16(&a, 0u);
    op_cmpi_b_d0(&a, 'm'); emit16(&a, 0x6700u); size_t br_m = a.pos; emit16(&a, 0u);
    op_cmpi_b_d0(&a, 'c'); emit16(&a, 0x6700u); size_t br_c = a.pos; emit16(&a, 0u);
    op_cmpi_b_d0(&a, 'q'); emit16(&a, 0x6700u); size_t br_q = a.pos; emit16(&a, 0u);

    /* Unknown key */
    op_movea_l_imm(&a, 0u, s_unk);
    op_jsr_abs(&a, fn_puts);
    op_jmp_abs(&a, cmd_loop);

    /* 'h': help */
    patch16(&a, br_h, (int16_t)((int32_t)cur_pc(&a) - (int32_t)(a.base + br_h)));
    op_movea_l_imm(&a, 0u, s_help);
    op_jsr_abs(&a, fn_puts);
    op_jmp_abs(&a, cmd_loop);

    /* 'i': live hardware probe (CTRL, VirtIO-blk, vioif0, vioif1) */
    patch16(&a, br_i, (int16_t)((int32_t)cur_pc(&a) - (int32_t)(a.base + br_i)));
    op_movea_l_imm(&a, 0u, s_ctrl);   op_jsr_abs(&a, fn_puts);
    emit16(&a, 0x2439u); emit32(&a, JES68K_ADDR_CTRL_BASE);     op_jsr_abs(&a, fn_puthex32);

    op_movea_l_imm(&a, 0u, s_vblk);   op_jsr_abs(&a, fn_puts);
    emit16(&a, 0x2439u); emit32(&a, JES68K_ADDR_VIO_BLK_BASE);  op_jsr_abs(&a, fn_puthex32);
    op_movea_l_imm(&a, 0u, s_sp);     op_jsr_abs(&a, fn_puts);
    emit16(&a, 0x2439u); emit32(&a, JES68K_ADDR_VIO_BLK_BASE + 8u); op_jsr_abs(&a, fn_puthex32);

    op_movea_l_imm(&a, 0u, s_vnet0);  op_jsr_abs(&a, fn_puts);
    emit16(&a, 0x2439u); emit32(&a, JES68K_ADDR_VIO_NET0_BASE + 0x100u); op_jsr_abs(&a, fn_puthex32);

    op_movea_l_imm(&a, 0u, s_vnet1);  op_jsr_abs(&a, fn_puts);
    emit16(&a, 0x2439u); emit32(&a, JES68K_ADDR_VIO_NET1_BASE + 0x100u); op_jsr_abs(&a, fn_puthex32);

    op_movea_l_imm(&a, 0u, s_crlf);   op_jsr_abs(&a, fn_puts);
    op_jmp_abs(&a, cmd_loop);

    /* 'r': live 64-bit Goldfish RTC read (read low first to latch high!) */
    patch16(&a, br_r, (int16_t)((int32_t)cur_pc(&a) - (int32_t)(a.base + br_r)));
    op_movea_l_imm(&a, 0u, s_rtc);    op_jsr_abs(&a, fn_puts);
    emit16(&a, 0x2639u); emit32(&a, JES68K_ADDR_GFRTC_BASE + 0u); /* move.l 0xFF006000, d3 (low) */
    emit16(&a, 0x2439u); emit32(&a, JES68K_ADDR_GFRTC_BASE + 4u); /* move.l 0xFF006004, d2 (high) */
    op_jsr_abs(&a, fn_puthex32);
    emit16(&a, 0x2403u);                                         /* move.l d3, d2 (low) */
    op_jsr_abs(&a, fn_puthex32);
    op_movea_l_imm(&a, 0u, s_crlf);   op_jsr_abs(&a, fn_puts);
    op_jmp_abs(&a, cmd_loop);

    /* 'm': 128 MB SDRAM stride write/readback verify (0x00100000..0x07F00000, 1 MB steps) */
    patch16(&a, br_m, (int16_t)((int32_t)cur_pc(&a) - (int32_t)(a.base + br_m)));
    op_movea_l_imm(&a, 2u, 0x00100000u); /* a2 = ptr */
    emit16(&a, 0x767Eu);                 /* moveq #126, d3 (127 x 1 MB blocks) */
    uint32_t mem_loop = cur_pc(&a);
    emit16(&a, 0x240Au);                 /* move.l a2, d2 */
    emit16(&a, 0x0A82u); emit32(&a, 0x5A5A1680u); /* eori.l #0x5A5A1680, d2 */
    emit16(&a, 0x2482u);                 /* move.l d2, (a2) */
    emit16(&a, 0xB492u);                 /* cmp.l (a2), d2 */
    emit16(&a, 0x6600u); size_t br_mfail = a.pos; emit16(&a, 0u);
    emit16(&a, 0xD5FCu); emit32(&a, 0x00100000u); /* adda.l #0x00100000, a2 */
    emit16(&a, 0x51CBu);                 /* dbf d3, mem_loop */
    emit16(&a, (uint16_t)(int16_t)((int32_t)mem_loop - (int32_t)cur_pc(&a)));
    op_movea_l_imm(&a, 0u, s_memok);  op_jsr_abs(&a, fn_puts);
    op_jmp_abs(&a, cmd_loop);

    patch16(&a, br_mfail, (int16_t)((int32_t)cur_pc(&a) - (int32_t)(a.base + br_mfail)));
    op_movea_l_imm(&a, 0u, s_memerr); op_jsr_abs(&a, fn_puts);
    op_jmp_abs(&a, cmd_loop);

    /* 'c': clear HDMI VT100 screen */
    patch16(&a, br_c, (int16_t)((int32_t)cur_pc(&a) - (int32_t)(a.base + br_c)));
    op_movea_l_imm(&a, 0u, s_cls);    op_jsr_abs(&a, fn_puts);
    op_jmp_abs(&a, cmd_loop);

    /* 'q': CTRL_HALT (0xFF009000 <- 3) + STOP #0x2700 */
    patch16(&a, br_q, (int16_t)((int32_t)cur_pc(&a) - (int32_t)(a.base + br_q)));
    op_movea_l_imm(&a, 0u, s_halt);   op_jsr_abs(&a, fn_puts);
    op_movea_l_imm(&a, 2u, JES68K_ADDR_CTRL_BASE);
    emit16(&a, 0x7003u); /* moveq #3, d0 */
    emit16(&a, 0x2480u); /* move.l d0, (a2) */
    emit16(&a, 0x4E72u); emit16(&a, 0x2700u); /* stop #0x2700 */
    emit16(&a, 0x60FAu); /* bra.s -6 */

    return str.pos;
}
