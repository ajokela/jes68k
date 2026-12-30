/* The emulator's FPU code once more, with registers of its own and an operand buffer where it expects memory. */
#include <string.h>
#define m68ki_cpu              mc68882_regs
#define m68ki_remaining_cycles mc68882_unused_cycles
#define m68kx_read             mc68882_operand_read
#define m68kx_write            mc68882_operand_write
#define m68040_fpu_op0         mc68882_unused_op0
#define m68040_fpu_op1         mc68882_unused_op1
#include "../../emulator/third_party/musashi/m68kfpu.c"
#include "mc68882_math.h"

m68ki_cpu_core mc68882_regs;
int            mc68882_unused_cycles;
static uint8_t operand[16];

uint mc68882_operand_read(uint a, uint size, uint fc)          { uint v = 0; while (size--) v = v << 8 | operand[a++ & 15]; return v; }
void mc68882_operand_write(uint a, uint size, uint fc, uint v) { while (size--) operand[a++ & 15] = (uint8_t)(v >> 8 * size); }

/* FPSR: exceptions of the last instruction, and those since they were last cleared */
enum { BSUN = 0x8000, SNAN = 0x4000, OPERR = 0x2000, OVFL = 0x1000, UNFL = 0x0800, DZ = 0x0400, INEX2 = 0x0200, INEX1 = 0x0100 };
static int8 rounding;
static void happened(uint exc)
{
	REG_FPSR = (REG_FPSR & ~0xFF00u) | exc;
	if (exc & (BSUN | SNAN | OPERR)) REG_FPSR |= 0x80;
	if (exc & OVFL)                  REG_FPSR |= 0x40;
	if ((exc & UNFL) && (exc & INEX2)) REG_FPSR |= 0x20;
	if (exc & DZ)                    REG_FPSR |= 0x10;
	if (exc & (INEX1 | INEX2 | OVFL)) REG_FPSR |= 0x08;
}
static void begin(uint ir) { rounding = float_rounding_mode; float_rounding_mode = REG_FPCR >> 4 & 3; float_exception_flags = 0; REG_IR = ir; REG_A[0] = 0; }
static uint end(int moving)
{
	const int f = float_exception_flags;
	float_rounding_mode = rounding; float_exception_flags = 0;
	return (f & float_flag_invalid ? moving ? SNAN : OPERR : 0) | (f & float_flag_overflow ? OVFL : 0) | (f & float_flag_underflow ? UNFL : 0) | (f & float_flag_divbyzero ? DZ : 0) | (f & float_flag_inexact ? INEX2 : 0);
}

void mc68882_math_reset(void)
{
	int i;
	memset(&mc68882_regs, 0, sizeof mc68882_regs);
	CPU_TYPE = CPU_TYPE_030; FLAG_S = 4;
	for (i = 0; i < 8; i++) { REG_FP[i].high = 0x7FFF; REG_FP[i].low = ~(uint64)0; }
}

/* Table 8-2 of the manual (register to register), less what the dialog takes by itself */
int mc68882_math_clocks(unsigned cmd)
{
	static const short t[64] = {
		33, 55, 667, 55, 107, -1, 571, -1, 645, 661, 403, -1, 581, 703, 391, 473,      /* move int sinh intrz sqrt - lognp1 - etoxm1 tanh atan - asin atanh sin tan */
		497, 567, 567, -1, 525, 581, 581, -1, 35, 607, 35, -1, 625, 391, 45, 31,       /* etox twotox tentox - logn log10 log2 - abs cosh neg - acos cos getexp getman */
		103, 70, 51, 71, 69, 100, 41, 59, 51, -1, -1, -1, -1, -1, -1, -1,              /* div mod add mul sgldiv rem scale sglmul sub */
		461, 461, 461, 461, 461, 461, 461, 461, 33, -1, 33, -1, -1, -1, -1, -1 };      /* sincos cmp tst */
	const int fmt = cmd >> 10 & 7, op = cmd & 0x7F;
	int n;
	if (cmd >> 13 == 2 && fmt == 7) return 13;                                         /* FMOVECR */
	if (op > 63 || t[op] < 0) return -1;
	n = t[op] - 16;
	return cmd >> 13 == 2 ? n + (fmt == 3 ? 820 : fmt == 0 || fmt == 4 || fmt == 6 ? 10 : 4) : n;
}
static void load(const uint32_t *in) { int i; for (i = 0; i < 12; i++) operand[i] = (uint8_t)(in[i >> 2] >> (24 - 8 * (i & 3))); }

void mc68882_math_run(unsigned cmd, const uint32_t *in)
{
	if (in) load(in);
	begin(0xF210);                                                                     /* (A0) with A0 = 0: the operand buffer */
	fpgen_rm_reg((uint16)cmd);
	happened(end((cmd & 0x7F) == 0 || (cmd & 0x7F) == 0x3A));
}
void mc68882_math_store(unsigned cmd, int k, uint32_t *out)
{
	const int fmt = cmd >> 10 & 7;
	uint exc = 0; int i;
	memset(operand, 0, sizeof operand);
	begin(0xF210);
	if (fmt == 4 || fmt == 6) {
		const sint32 most = fmt == 4 ? 32767 : 127, v = floatx80_to_int32(REG_FP[cmd >> 7 & 7]);
		if (v > most || v < -most - 1) exc = OPERR;
	}
	REG_D[cmd >> 4 & 7] = (uint)k;
	fmove_reg_mem((uint16)cmd);
	happened(end(fmt == 1 || fmt == 2 || fmt == 5) | exc);
	for (i = 0; i < 3; i++) out[i] = mc68882_operand_read(4 * i, 4, 5);
}
int mc68882_math_test(unsigned p)
{
	if ((p & 0x10) && (REG_FPSR & FPCC_NAN)) REG_FPSR |= BSUN | 0x80;
	return TEST_CONDITION(p & 0x1F);
}
int mc68882_math_trap(void)
{
	const uint e = REG_FPSR & REG_FPCR & 0xFF00;
	return e & BSUN ? 48 : e & SNAN ? 54 : e & OPERR ? 52 : e & OVFL ? 53 : e & UNFL ? 51 : e & DZ ? 50 : e ? 49 : 0;
}
uint32_t mc68882_math_control(int which) { return which & 4 ? REG_FPCR : which & 2 ? REG_FPSR : REG_FPIAR; }
void mc68882_math_set_control(int which, uint32_t v) { if (which & 4) REG_FPCR = v & 0xFFF0; else if (which & 2) REG_FPSR = v & 0x0FFFFFF8; else REG_FPIAR = v; }
void mc68882_math_get(int r, uint32_t out[3]) { out[0] = (uint32_t)REG_FP[r].high << 16; out[1] = (uint32_t)(REG_FP[r].low >> 32); out[2] = (uint32_t)REG_FP[r].low; }
void mc68882_math_put(int r, const uint32_t in[3]) { REG_FP[r].high = (uint16)(in[0] >> 16); REG_FP[r].low = (uint64)in[1] << 32 | in[2]; }
