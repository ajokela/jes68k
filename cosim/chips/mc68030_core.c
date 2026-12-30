/* The virtual MC68030's side of the instruction core: what needs its registers. Mostly the dialog with a coprocessor as in
 * section 10 of the MC68030 User's Manual. Nothing here knows what the coprocessor calculates: it says through its response
 * register what it wants done.
 *
 * One thing differs from the real chip. After a page fault in the middle of a dialog the real one continues where it was;
 * the core starts the instruction again. So the dialog is broken off (abort to the control register) before the fault. */
#include "m68kcpu.h"

enum { RESPONSE = 0x00, CONTROL = 0x02, SAVE = 0x04, RESTORE = 0x06, COMMAND = 0x0A, CONDITION = 0x0E, OPERAND = 0x10, SELECT = 0x14, ADDRESS = 0x18 };
enum { XA = 2, AB = 1 };
enum { PROTOCOL_VIOLATION = 13, FORMAT_ERROR = 14 };

/* One access to an interface register of coprocessor `cpid`. 0 = done, 1 = bus error */
extern int  m68kx_cp(uint cpid, uint reg, int is_write, uint size, uint *value);
extern void m68kx_cp_fault(uint la, int is_write, uint size);
extern int  m68kx_irq(void);

static uint cpid;
static int  talking;                               /* a dialog is open */
static struct { int on; uint op, pc; } parked;     /* an instruction that RTE has to continue */

int  mc68030_core_stopped(void) { return (CPU_STOPPED & STOP_LEVEL_STOP) != 0; }
void mc68030_core_go(unsigned pc) { CPU_STOPPED = 0; parked.on = 0; m68ki_jump(pc); }
int  mc68030_core_mask(void)    { return (int)(FLAG_INT_MASK >> 8); }
int  mc68030_core_waiting(void) { return parked.on; }
void mc68030_core_abort(void)   { uint v = AB; if (talking) { talking = 0; m68kx_cp(cpid, CONTROL, 1, 2, &v); } }

static uint get(uint reg, uint size)
{
	uint v = 0;
	if (m68kx_cp(cpid, reg, 0, size, &v)) { talking = 0; m68kx_cp_fault(0x20000u | cpid << 13 | reg, 0, size); }
	return v;
}
static void put(uint reg, uint size, uint v)
{
	if (m68kx_cp(cpid, reg, 1, size, &v)) { talking = 0; m68kx_cp_fault(0x20000u | cpid << 13 | reg, 1, size); }
}

/* ------------------------------------------------------------------------------------------------ exceptions */
static void trap_before(uint vector)               /* four words, the instruction starts again after RTE */
{
	uint sr = m68ki_init_exception();
	talking = 0;
	m68ki_stack_frame_0000(REG_PPC, sr, vector);
	m68ki_jump_vector(vector);
	USE_CYCLES(20);
}
static void frame_9(uint sr, uint vector)          /* ten words, the dialog goes on after RTE */
{
	m68ki_push_32(0);                              /* the evaluated address: only of interest to a trap in the middle of FMOVE out */
	m68ki_push_16(REG_IR);
	m68ki_push_16(0);
	m68ki_push_32(REG_PPC);
	m68ki_push_16(0x9000 | vector << 2);
	m68ki_push_32(REG_PC);
	m68ki_push_16(sr);
}
static void trap_inside(uint vector)
{
	uint sr = m68ki_init_exception();
	talking = 0;
	frame_9(sr, vector);
	m68ki_jump_vector(vector);
	USE_CYCLES(20);
}
static void interrupt_inside(uint level)
{
	uint vector = m68ki_int_ack(level), sr, pc;
	if (vector == M68K_INT_ACK_AUTOVECTOR) vector = EXCEPTION_INTERRUPT_AUTOVECTOR + level;
	else if (vector == M68K_INT_ACK_SPURIOUS) vector = EXCEPTION_SPURIOUS_INTERRUPT;
	talking = 0;
	sr = m68ki_init_exception();
	FLAG_INT_MASK = level << 8;
	pc = m68ki_read_data_32((vector << 2) + REG_VBR);
	frame_9(sr, vector);
	if (FLAG_M) { m68ki_set_sm_flag(FLAG_S); m68ki_stack_frame_0001(REG_PC, sr | 0x2000, vector); }
	m68ki_jump(pc);
	USE_CYCLES(30);
}

void m68kx_mid_return(void)
{
	uint sr = m68ki_pull_16(), scan = m68ki_pull_32(), pc, op;
	m68ki_pull_16();
	pc = m68ki_pull_32();
	m68ki_pull_16();
	op = m68ki_pull_16();
	m68ki_pull_32();
	m68ki_set_sr_noint(sr);
	m68ki_jump(scan);
	parked.on = 1; parked.op = op; parked.pc = pc;
}

/* ------------------------------------------------------------------------------------------------- operands */
enum { DATA = 1, MEMORY = 2, CTRL = 4, ALTERABLE = 8 };
static uint ea_class(uint ea)
{
	uint mode = ea >> 3 & 7, reg = ea & 7;
	switch (mode) {
	case 0:  return DATA | ALTERABLE;
	case 1:  return ALTERABLE;
	case 3:
	case 4:  return DATA | MEMORY | ALTERABLE;
	case 7:  return reg <= 1 ? DATA | MEMORY | CTRL | ALTERABLE : reg <= 3 ? DATA | MEMORY | CTRL : reg == 4 ? DATA | MEMORY : 0;
	default: return DATA | MEMORY | CTRL | ALTERABLE;
	}
}
static uint data_space(void) { return (FLAG_S | FUNCTION_CODE_USER_DATA); }

/* The address of all modes that only calculate one; `space` = the function code to use there */
static uint ea_control(uint ea, uint *space)
{
	uint an = REG_A[ea & 7];
	*space = data_space();
	switch (ea >> 3 & 7) {
	case 5: return an + MAKE_INT_16(OPER_I_16());
	case 6: return m68ki_get_ea_ix(an);
	case 7:
		switch (ea & 7) {
		case 0: return MAKE_INT_16(OPER_I_16());
		case 1: return OPER_I_32();
		case 2: *space = FLAG_S | FUNCTION_CODE_USER_PROGRAM; return EA_PCDI_32();
		case 3: *space = FLAG_S | FUNCTION_CODE_USER_PROGRAM; return EA_PCIX_32();
		}
	}
	return an;
}
static void move(uint a, uint space, uint len, int to_memory)
{
	while (len) {
		uint n = len >= 4 ? 4 : len >= 2 ? 2 : 1;
		if (to_memory) m68kx_write(a, n, space, get(OPERAND, n));
		else put(OPERAND, n, m68kx_read(a, n, space));
		a += n; len -= n;
	}
}

/* Evaluate effective address and transfer data. 0 = an exception was taken instead */
static int transfer(uint r)
{
	static const uint8 needs[8] = { CTRL | ALTERABLE, DATA | ALTERABLE, MEMORY | ALTERABLE, ALTERABLE, CTRL, DATA, MEMORY, 0 };
	uint ea = REG_IR & 0x3F, mode = ea >> 3, reg = ea & 7, len = r & 0xFF, out = r & 0x2000, need = needs[r >> 8 & 7], has = ea_class(ea), space, a;
	if (!has || (has & need) != need) { mc68030_core_abort(); trap_before(EXCEPTION_1111); return 0; }
	if ((out && !(has & ALTERABLE)) || (mode <= 1 && len != 1 && len != 2 && len != 4)) { trap_inside(PROTOCOL_VIOLATION); return 0; }
	if (mode <= 1) {
		uint *rn = &REG_DA[ea & 15];
		if (!out) put(OPERAND, len, len == 4 ? *rn : *rn & ((1u << 8 * len) - 1));
		else {
			uint v = get(OPERAND, len);
			if (mode == 1) *rn = len == 2 ? (uint)MAKE_INT_16(v) : len == 1 ? (uint)MAKE_INT_8(v) : v;
			else *rn = len == 4 ? v : (*rn & ~((1u << 8 * len) - 1)) | v;
		}
	} else if (ea == 0x3C) {
		if (len == 1) put(OPERAND, 1, OPER_I_16() & 0xFF);
		else for (; len; len -= len >= 4 ? 4 : 2) { if (len >= 4) put(OPERAND, 4, OPER_I_32()); else put(OPERAND, 2, OPER_I_16()); }
	} else if (mode == 3 || mode == 4) {
		uint step = len == 1 && reg == 7 ? 2 : len;
		if (mode == 4) REG_A[reg] -= step;
		move(REG_A[reg], data_space(), len, out != 0);
		if (mode == 3) REG_A[reg] += step;
	} else { a = ea_control(ea, &space); move(a, space, len, out != 0); }
	return 1;
}

/* Transfer multiple coprocessor registers */
static int transfer_list(uint r)
{
	uint ea = REG_IR & 0x3F, mode = ea >> 3, reg = ea & 7, len = r & 0xFF, out = r & 0x2000, has = ea_class(ea), n = 0, list, space, a = 0;
	if (out ? !((has & (CTRL | ALTERABLE)) == (CTRL | ALTERABLE) || mode == 4) : !((has & CTRL) || mode == 3)) { mc68030_core_abort(); trap_before(EXCEPTION_1111); return 0; }
	if (len & 1) { trap_inside(PROTOCOL_VIOLATION); return 0; }
	if (mode != 3 && mode != 4) a = ea_control(ea, &space); else space = data_space();
	for (list = get(SELECT, 2); list; list &= list - 1) n++;
	while (n--) {
		if (mode == 4)      { REG_A[reg] -= len; move(REG_A[reg], space, len, 1); }
		else if (mode == 3) { move(REG_A[reg], space, len, 0); REG_A[reg] += len; }
		else                { move(a, space, len, out != 0); a += len; }
	}
	return 1;
}

/* ------------------------------------------------------------------------------------------------- the dialog */
static void conditional(uint type, int yes)        /* the coprocessor has answered: what the instruction does with it */
{
	uint ea = REG_IR & 0x3F, mode = ea >> 3, reg = ea & 7, d, space, a;
	if (type == 2)      { d = OPER_I_16(); if (yes) m68ki_branch_16(d - 2); }
	else if (type == 3) { d = OPER_I_32(); if (yes) m68ki_branch_32(d - 4); }
	else if (mode == 1) {                          /* cpDBcc */
		d = OPER_I_16();
		if (!yes) {
			uint n = (REG_D[reg] - 1) & 0xFFFF;
			REG_D[reg] = (REG_D[reg] & 0xFFFF0000) | n;
			if (n != 0xFFFF) m68ki_branch_16(d - 2);
		}
	} else if (ea >= 0x3A) {                       /* cpTRAPcc */
		REG_PC += ea == 0x3A ? 2 : ea == 0x3B ? 4 : 0;
		if (yes) m68ki_exception_trap(EXCEPTION_TRAPV);
	} else if (mode == 0) REG_D[reg] = (REG_D[reg] & 0xFFFFFF00) | (yes ? 0xFF : 0);
	else {                                         /* cpScc */
		uint step = reg == 7 ? 2 : 1;
		if (mode == 4) REG_A[reg] -= step;
		a = mode == 3 || mode == 4 ? (space = data_space(), REG_A[reg]) : ea_control(ea, &space);
		m68kx_write(a, 1, space, yes ? 0xFF : 0);
		if (mode == 3) REG_A[reg] += step;
	}
}

static void dialog(uint type)
{
	talking = 1;
	for (;;) {
		uint r = get(RESPONSE, 2), f = r >> 8 & 0x1F;
		int  go_on = 1;
		if (r & 0x4000) put(ADDRESS, 4, REG_PPC);
		if (type && f != 0x08 && f != 0x09 && f != 0x04 && f != 0x1C && f != 0x1D && f != 0x1E) { trap_inside(PROTOCOL_VIOLATION); return; }
		if (f == 0x08 || f == 0x09) {              /* null */
			if (r & 0x8000) {
				uint level = (uint)m68kx_irq();
				if (f == 0x09 && (level == 7 || level << 8 > FLAG_INT_MASK)) { interrupt_inside(level); return; }
				continue;
			}
			talking = 0;
			if (type) conditional(type, r & 1);
			return;
		}
		else if ((f & 0x18) == 0x10) go_on = transfer(r);
		else if (f == 0x01) go_on = transfer_list(r);
		else if (f == 0x0C && !(r & 0x2000)) put(OPERAND, 4, REG_DA[r & 15]);
		else if (f == 0x04) { talking = 0; REG_PC = REG_PPC; m68ki_refill(); return; }       /* busy: start again */
		else if (f == 0x1C) { put(CONTROL, 2, XA); trap_before(r & 0xFF); return; }
		else if (f == 0x1D) { put(CONTROL, 2, XA); trap_inside(r & 0xFF); return; }
		else if (f == 0x1E) { put(CONTROL, 2, XA); talking = 0; m68ki_exception_trap(r & 0xFF); return; }
		else { trap_inside(PROTOCOL_VIOLATION); return; }
		if (!go_on) return;
		if (!(r & 0x8000)) { talking = 0; return; }
	}
}

static void save(void)
{
	uint ea = REG_IR & 0x3F, reg = ea & 7, has = ea_class(ea), v, size, a, space;
	if (!((has & (CTRL | ALTERABLE)) == (CTRL | ALTERABLE) || ea >> 3 == 4)) { m68ki_exception_1111(); return; }
	for (;;) {
		if (m68kx_cp(cpid, SAVE, 0, 2, &v)) { m68ki_exception_1111(); return; }
		if (v >> 8 != 1) break;
		if ((uint)m68kx_irq() << 8 > FLAG_INT_MASK) { REG_PC = REG_PPC; m68ki_refill(); return; }
	}
	talking = 1;
	size = v >> 8 ? v & 0xFF : 0;
	if (v >> 8 == 2 || size & 3) { mc68030_core_abort(); trap_before(FORMAT_ERROR); return; }
	if (ea >> 3 == 4) { a = REG_A[reg] -= size + 4; space = data_space(); } else a = ea_control(ea, &space);
	m68kx_write(a, 4, space, v << 16);
	for (; size; size -= 4) m68kx_write(a + size, 4, space, get(OPERAND, 4));
	talking = 0;
}
static void restore(void)
{
	uint ea = REG_IR & 0x3F, reg = ea & 7, has = ea_class(ea), v, r, size, a, i, space;
	if (!((has & CTRL) || ea >> 3 == 3)) { m68ki_exception_1111(); return; }
	if (ea >> 3 == 3) { a = REG_A[reg]; space = data_space(); } else a = ea_control(ea, &space);
	v = m68kx_read(a, 4, space) >> 16;
	r = v;
	if (m68kx_cp(cpid, RESTORE, 1, 2, &r)) { m68ki_exception_1111(); return; }
	talking = 1;
	do r = get(RESTORE, 2); while (r >> 8 == 1);
	size = v >> 8 ? v & 0xFF : 0;
	if (r >> 8 == 2 || size & 3) { mc68030_core_abort(); trap_before(FORMAT_ERROR); return; }
	for (i = 4; i <= size; i += 4) put(OPERAND, 4, m68kx_read(a + i, 4, space));
	talking = 0;
	if (ea >> 3 == 3) REG_A[reg] += size + 4;
}

/* F-line instructions for coprocessor 1..7. Without an answer to the first access it is an F-line trap */
void m68kx_coprocessor(void)
{
	uint type = REG_IR >> 6 & 7, v;
	cpid = REG_IR >> 9 & 7;
	talking = 0;
	if (type >= 6 || (type == 1 && (REG_IR & 0x3F) > 0x3C)) { m68ki_exception_1111(); return; }
	if (type >= 4) {
		if (!FLAG_S) m68ki_exception_privilege_violation(); else if (type == 4) save(); else restore();
		return;
	}
	v = type >= 2 ? REG_IR & 0x3F : OPER_I_16();
	if (m68kx_cp(cpid, type == 0 ? COMMAND : CONDITION, 1, 2, &v)) { m68ki_exception_1111(); return; }
	dialog(type);
}
int m68kx_resume(void)
{
	if (!parked.on) return 0;
	parked.on = 0;
	REG_IR = parked.op; REG_PPC = parked.pc;
	cpid = REG_IR >> 9 & 7;
	dialog(REG_IR >> 6 & 7);
	return 1;
}
