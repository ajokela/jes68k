/*
 * m68kmmu.h - Complete Motorola MC68030 PMMU implementation for Musashi
 * Supports:
 *   - TT0 & TT1 Transparent Translation registers (PMOVE + match bypass)
 *   - SRP (64-bit), CRP (64-bit), TC (32-bit), MMUSR (16-bit)
 *   - 1- to 4-level translation table walk (short 4B & long 8B descriptors,
 *     early termination, indirect descriptors, upper/lower limits)
 *   - Supervisor-only (S) & Write-Protect (WP) checks + Used (U) & Modified (M) updates
 *   - Exact MC68030 Format $A Bus Error page-fault frame (SSW + DCFA) for NetBSD UVM
 *   - PFLUSH / PFLUSHA (proper EA decode) and PTESTR / PTESTW (MMUSR + optional An)
 */

static inline int pmmu_tt_match(uint tt, uint addr, uint fc, uint is_write)
{
	if (!(tt & 0x8000u)) return 0; /* E bit = 0 */

	/* Function code match: FCBase[6:4], FCMask[2:0] (1 = ignore) */
	uint fcmask = (~tt) & 7u;
	uint fcbase = (tt >> 4) & 7u;
	if (((fc ^ fcbase) & fcmask) != 0u) return 0;

	/* R/W match: RWM bit 8 (1 = ignore RW), RW bit 9 (1 = read, 0 = write) */
	if (!(tt & 0x0100u)) {
		uint tt_rw = (tt >> 9) & 1u;
		uint acc_rw = is_write ? 0u : 1u;
		if (tt_rw != acc_rw) return 0;
	}

	/* Logical address bits 31..24: LAB[31:24], LAM[23:16] (1 = ignore) */
	uint amask = (~(tt >> 16)) & 0xFFu;
	uint abase = (tt >> 24) & 0xFFu;
	if ((((addr >> 24) ^ abase) & amask) != 0u) return 0;

	return 1;
}

typedef struct {
	uint   phys_addr;
	uint   desc_addr;
	uint16 status;    /* MC68030 MMUSR bits */
	int    fault;     /* 1 = trigger Bus Error */
#if M68K_EXTERNAL_BUS
	int    ci;        /* CI bit of the page descriptor or of TT0/TT1 */
#endif
} pmmu_walk_t;

#if M68K_EXTERNAL_BUS
/* A table search on the pins: a bus error ends it with B set in the MMUSR */
static int pmmu_table_berr;
#define PMMU_RD(A)      m68kx_table(A, 0, 0, &pmmu_table_berr)
#define PMMU_WR(A, V)   (void)m68kx_table(A, 1, V, &pmmu_table_berr)
#define PMMU_CHECK()    do { if (pmmu_table_berr) { res.status = (uint16)(0x8000u | level); res.fault = 1; return res; } } while (0)
#define PMMU_CI(V)      res.ci = (V)
#else
#define PMMU_RD(A)      m68k_read_memory_32(A)
#define PMMU_WR(A, V)   m68k_write_memory_32(A, V)
#define PMMU_CHECK()
#define PMMU_CI(V)
#endif

/*
 * MC68030 MMUSR bits:
 *   bit 15 (0x8000): B - Bus Error
 *   bit 14 (0x4000): L - Limit Violation
 *   bit 13 (0x2000): S - Supervisor Only Violation
 *   bit 11 (0x0800): W - Write Protected
 *   bit 10 (0x0400): I - Invalid
 *   bit  9 (0x0200): M - Modified
 *   bit  6 (0x0040): T - Transparent Translation hit
 *   bits 2..0:       N - Number of levels walked
 */
static pmmu_walk_t pmmu_walk(uint addr_in, uint fc, uint is_write, int max_levels, int update_um)
{
	pmmu_walk_t res;
	res.phys_addr = addr_in;
	res.desc_addr = 0;
	res.status    = 0;
	res.fault     = 0;
	PMMU_CI(0);

	/* Transparent Translation check (TT0 / TT1) */
	if (pmmu_tt_match(m68ki_cpu.mmu_tt0, addr_in, fc, is_write) ||
	    pmmu_tt_match(m68ki_cpu.mmu_tt1, addr_in, fc, is_write)) {
		res.status = 0x0040u; /* T bit */
		PMMU_CI(((pmmu_tt_match(m68ki_cpu.mmu_tt0, addr_in, fc, is_write) ? m68ki_cpu.mmu_tt0 : 0u) |
		         (pmmu_tt_match(m68ki_cpu.mmu_tt1, addr_in, fc, is_write) ? m68ki_cpu.mmu_tt1 : 0u)) & 0x0400u);
		return res;
	}

	uint tc = m68ki_cpu.mmu_tc;
	uint is_sup = (fc & 4u) != 0u;
	uint root_aptr, root_limit;
	if ((tc & 0x02000000u) && is_sup) { /* SRE enabled & Supervisor FC */
		root_aptr  = m68ki_cpu.mmu_srp_aptr;
		root_limit = m68ki_cpu.mmu_srp_limit;
	} else {
		root_aptr  = m68ki_cpu.mmu_crp_aptr;
		root_limit = m68ki_cpu.mmu_crp_limit;
	}

	uint ps   = (tc >> 20) & 0xFu;
	uint is   = (tc >> 16) & 0xFu;
	uint ti[4];
	ti[0] = (tc >> 12) & 0xFu;
	ti[1] = (tc >> 8)  & 0xFu;
	ti[2] = (tc >> 4)  & 0xFu;
	ti[3] =  tc        & 0xFu;

	uint dt   = root_limit & 3u;
	uint tptr = root_aptr & 0xFFFFFFF0u;
	uint lim_word = root_limit;
	uint has_limit = 1u;
	uint shift = is;
	uint wp_acc = 0u;
	uint sup_acc = 0u;
	uint level = 0u;
	uint desc_hi = 0u, desc_lo = 0u, desc_addr = 0u;
	int  is_long = 0;

	if (dt == 0u) {
		res.status = 0x0400u; /* Invalid */
		res.fault  = 1;
		return res;
	}
	if (dt == 1u) {
		/* Direct root page descriptor */
		uint mask = (ps >= 32u) ? 0u : ((1u << ps) - 1u);
		res.phys_addr = (root_aptr & ~mask) | (addr_in & mask);
		return res;
	}

	for (int lv = 0; lv < 4 && lv < max_levels; lv++) {
		uint bits = ti[lv];
		if (bits == 0u) break;

		uint idx = (bits >= 32u) ? 0u : ((addr_in << shift) >> (32u - bits));
		shift += bits;

		/* Limit check on 8-byte descriptors (MC68030UM §9.5.1.1) */
		if (has_limit) {
			uint lim = (lim_word >> 16) & 0x7FFFu;
			uint is_lower = (lim_word & 0x80000000u) != 0u;
			if ((!is_lower && idx > lim) || (is_lower && idx < lim)) {
				res.status = (uint16)(0x4400u | level); /* L + I */
				res.fault  = 1;
				return res;
			}
		}

		level++;
		if (dt == 2u) {
			is_long   = 0;
			desc_addr = tptr + (idx * 4u);
			desc_lo   = PMMU_RD(desc_addr);
			desc_hi   = desc_lo;
			dt        = desc_lo & 3u;
			has_limit = 0u;
		} else {
			is_long   = 1;
			desc_addr = tptr + (idx * 8u);
			desc_hi   = PMMU_RD(desc_addr);
			desc_lo   = PMMU_RD(desc_addr + 4u);
			dt        = desc_hi & 3u;
			lim_word  = desc_hi;
			has_limit = 1u;
		}
		res.desc_addr = desc_addr;
		PMMU_CHECK();

		if (dt == 0u) {
			res.status = (uint16)(0x0400u | level); /* Invalid */
			res.fault  = 1;
			return res;
		}

		/* Accumulate protection bits (WP = bit 2, S = bit 8 of upper word on long desc) */
		if (desc_hi & 0x00000004u) wp_acc = 1u;
		if (is_long && (desc_hi & 0x00000100u)) sup_acc = 1u;

		/* Determine if this is the final page descriptor */
		int next_has_bits = (lv + 1 < 4 && ti[lv + 1] != 0u);
		if (dt == 1u) {
			/* Page descriptor (or early termination) */
			if (sup_acc && !is_sup) {
				res.status = (uint16)(0x2000u | (wp_acc ? 0x0800u : 0u) | level);
				res.fault  = 1;
				return res;
			}
			if (wp_acc && is_write) {
				res.status = (uint16)(0x0800u | level);
				res.fault  = 1;
				return res;
			}
			/* Update Used (bit 3) and Modified (bit 4) bits in physical memory */
			if (update_um) {
				uint new_hi = desc_hi | 0x00000008u; /* U */
				if (is_write) new_hi |= 0x00000010u; /* M */
				if (new_hi != desc_hi) {
					PMMU_WR(desc_addr, new_hi);
					desc_hi = new_hi;
				}
			}
			PMMU_CHECK();
			PMMU_CI(desc_hi & 0x40u);
			uint page_base = desc_lo & 0xFFFFFF00u;
			uint off_mask  = (shift >= 32u) ? 0u : (0xFFFFFFFFu >> shift);
			res.phys_addr  = (page_base & ~off_mask) | (addr_in & off_mask);
			res.status     = (uint16)((wp_acc ? 0x0800u : 0u) |
			                          ((desc_hi & 0x00000010u) ? 0x0200u : 0u) |
			                          level);
			return res;
		}

		/* Table descriptor (DT == 2 or 3) */
		if (!next_has_bits) {
			/* Indirect descriptor at leaf level (MC68030UM §9.5.1.4) */
			uint ind_addr = desc_lo & 0xFFFFFFFCu;
			uint ind_hi, ind_lo;
			if (dt == 2u) {
				is_long = 0;
				ind_lo  = PMMU_RD(ind_addr);
				ind_hi  = ind_lo;
			} else {
				is_long = 1;
				ind_hi  = PMMU_RD(ind_addr);
				ind_lo  = PMMU_RD(ind_addr + 4u);
			}
			res.desc_addr = ind_addr;
			PMMU_CHECK();
			if ((ind_hi & 3u) != 1u) {
				res.status = (uint16)(0x0400u | level);
				res.fault  = 1;
				return res;
			}
			if (ind_hi & 0x00000004u) wp_acc = 1u;
			if (is_long && (ind_hi & 0x00000100u)) sup_acc = 1u;
			if (sup_acc && !is_sup) {
				res.status = (uint16)(0x2000u | level);
				res.fault  = 1;
				return res;
			}
			if (wp_acc && is_write) {
				res.status = (uint16)(0x0800u | level);
				res.fault  = 1;
				return res;
			}
			if (update_um) {
				uint new_hi = ind_hi | 0x00000008u | (is_write ? 0x00000010u : 0u);
				if (new_hi != ind_hi) {
					PMMU_WR(ind_addr, new_hi);
					ind_hi = new_hi;
				}
			}
			PMMU_CHECK();
			PMMU_CI(ind_hi & 0x40u);
			uint page_base = ind_lo & 0xFFFFFF00u;
			uint off_mask  = (shift >= 32u) ? 0u : (0xFFFFFFFFu >> shift);
			res.phys_addr  = (page_base & ~off_mask) | (addr_in & off_mask);
			res.status     = (uint16)((wp_acc ? 0x0800u : 0u) |
			                          ((ind_hi & 0x00000010u) ? 0x0200u : 0u) |
			                          level);
			return res;
		}

		/* Mark table descriptor Used (bit 3) if needed */
		if (update_um && !(desc_hi & 0x00000008u)) {
			PMMU_WR(desc_addr, desc_hi | 0x00000008u);
			PMMU_CHECK();
		}
		tptr = desc_lo & 0xFFFFFFF0u;
	}

	res.status = (uint16)(0x0400u | level);
	res.fault  = 1;
	return res;
}

#if M68K_EXTERNAL_BUS
/* The 68030's own address translation cache: 22 entries, any page in any of them (MC68030UM 9.4) */
static struct { uint la, pa, used; uint8 fc, valid, bus_error, ci, wp, m; } xatc[22];
static uint xatc_clock;

static void xatc_flush(uint la, uint fc, uint fcmask, int whole_space)
{
	for (int i = 0; i < 22; i++)
		if (((xatc[i].fc ^ fc) & fcmask) == 0u && (whole_space || xatc[i].la == (la & ~m68ki_cpu.mmu_page_mask))) xatc[i].valid = 0;
}

static int xatc_find(uint la, uint fc)
{
	for (int i = 0; i < 22; i++)
		if (xatc[i].valid && xatc[i].fc == (fc & 7u) && xatc[i].la == (la & ~m68ki_cpu.mmu_page_mask)) return i;
	return -1;
}

/* Table search that ends in a new entry; a search that fails leaves one with B set */
static int xatc_load(uint la, uint fc, int is_write)
{
	int i, slot = xatc_find(la, fc);
	pmmu_walk_t w;
	if (slot >= 0) xatc[slot].valid = 0;
	pmmu_table_berr = 0;
	w = pmmu_walk(la, fc, (uint)is_write, 4, 1);
	m68kx_table_end();
	if (slot < 0) {
		slot = 0;
		for (i = 0; i < 22; i++) {
			if (!xatc[i].valid) { slot = i; break; }
			if (xatc[i].used < xatc[slot].used) slot = i;
		}
	}
	xatc[slot].la = la & ~m68ki_cpu.mmu_page_mask; xatc[slot].fc = fc & 7u; xatc[slot].valid = 1;
	xatc[slot].pa = w.phys_addr & ~m68ki_cpu.mmu_page_mask;
	xatc[slot].wp = (w.status & 0x0800u) != 0u; xatc[slot].m = (w.status & 0x0200u) != 0u; xatc[slot].ci = w.ci != 0;
	xatc[slot].bus_error = w.fault && !(w.status == (0x0800u | (w.status & 7u)));   /* write protection alone is kept as WP */
	xatc[slot].used = ++xatc_clock;
	return slot;
}

/* Logical to physical. 0 = done, 1 = this access ends in a bus error */
int m68kx_translate(uint la, uint fc, int is_write, int is_rmw, uint *pa, int *ci)
{
	uint tt[2]; int i, transparent = 0;
	*pa = la; *ci = 0;
	if ((fc & 7u) == 7u) return 0;
	tt[0] = m68ki_cpu.mmu_tt0; tt[1] = m68ki_cpu.mmu_tt1;
	for (i = 0; i < 2; i++) {
		if (is_rmw && !(tt[i] & 0x0100u)) continue;               /* read-modify-write needs RWM set */
		if (pmmu_tt_match(tt[i], la, fc, (uint)is_write)) { *ci |= (tt[i] & 0x0400u) != 0u; transparent = 1; }
	}
	if (transparent || !m68ki_cpu.pmmu_enabled) return 0;
	is_write |= is_rmw;                                               /* a locked read is checked like a write */
	i = xatc_find(la, fc);
	if (i < 0 || (is_write && !xatc[i].wp && !xatc[i].m && !xatc[i].bus_error)) i = xatc_load(la, fc, is_write);
	xatc[i].used = ++xatc_clock;
	if (xatc[i].bus_error || (is_write && xatc[i].wp)) return 1;
	*pa = xatc[i].pa | (la & m68ki_cpu.mmu_page_mask);
	*ci = xatc[i].ci;
	return 0;
}

/* The bus error exception for a data access. Does not come back, except after a double bus fault. */
void m68kx_raise_data(uint la, uint fc, int is_write, uint size, int is_rmw)
{
	m68ki_cpu.mmu_fault_addr = la;
	m68ki_cpu.mmu_fault_ssw  = (uint16)(0x0100u | (is_rmw ? 0x0080u : 0u) | (is_write ? 0u : 0x0040u) | (size & 3u) << 4 | (fc & 7u));
	m68ki_exception_bus_error();
}

/* The same for an instruction word that is used; the stages as in pmmu_translate_addr_with_fc() below */
void m68kx_raise_fetch(uint la, uint fc)
{
	uint delta = la - REG_PPC;
	m68ki_cpu.mmu_fault_addr = la;
	if ((delta == 0u && (la & 0xFFFu) != 0xFFEu) || delta == 2u) m68ki_cpu.mmu_fault_ssw = (uint16)(0x8040u | (fc & 7u));
	else if (delta == 4u)                                         m68ki_cpu.mmu_fault_ssw = (uint16)(0x4040u | (fc & 7u));
	else                                                          m68ki_cpu.mmu_fault_ssw = (uint16)(0x0140u | (fc & 7u));
	m68ki_exception_bus_error();
}
#endif

static inline void pmmu_atc_flush(void)
{
#if M68K_EXTERNAL_BUS
	xatc_flush(0, 0, 0, 1);
	m68ki_refill();
#endif
	if (++m68ki_cpu.mmu_atc_gen == 0u) {
		for (int i = 0; i < 256; i++) m68ki_cpu.mmu_atc[i].gen = 0u;
		m68ki_cpu.mmu_atc_gen = 1u;
	}
}

uint pmmu_translate_addr_with_fc(uint addr_in, uint fc, uint is_write, uint is_ifetch)
{
	m68ki_cpu.mmu_last_va = addr_in;
	uint ps = m68ki_cpu.mmu_ps;
	uint page_mask = m68ki_cpu.mmu_page_mask;
	uint va_page = addr_in & ~page_mask;
	uint fc3 = fc & 7u;
	uint atc_idx = ((va_page >> ps) ^ (fc3 << 5)) & 0xFFu;
	uint atc_tag = va_page | fc3;

	if (m68ki_cpu.mmu_atc[atc_idx].gen == m68ki_cpu.mmu_atc_gen &&
	    m68ki_cpu.mmu_atc[atc_idx].tag == atc_tag &&
	    (!is_write || m68ki_cpu.mmu_atc[atc_idx].writable)) {
		return m68ki_cpu.mmu_atc[atc_idx].pa_page | (addr_in & page_mask);
	}

	pmmu_walk_t w = pmmu_walk(addr_in, fc, is_write, 4, 1);
	if (w.fault) {
		m68ki_cpu.mmu_sr         = w.status;
		m68ki_cpu.mmu_fault_addr = addr_in;
		/* MC68030 Format $A SSW:
		 *   bit 15 (0x8000): FC (stage C instruction fault)
		 *   bit 14 (0x4000): FB (stage B instruction fault)
		 *   bit  8 (0x0100): DF (data fault)
		 *   bit  6 (0x0040): RW (1=read, 0=write)
		 *   bits 2..0:       FC[2:0]
		 */
		if (is_ifetch) {
			uint delta = addr_in - REG_PPC;
			if (delta == 0u) {
				/* MC68030 Format $A: Linux bus_error030 requires FC|FB|DF set!
				 * FC (0x8000) computes PC+2 (same page unless PC is at 0x..FFE);
				 * at exact page-end 0x..FFE use DF=1 so exact DCFA is passed! */
				if ((addr_in & 0xFFFu) == 0xFFEu) {
					m68ki_cpu.mmu_fault_ssw = (uint16)(0x0140u | fc3); /* DF=1, RW=1 */
				} else {
					m68ki_cpu.mmu_fault_ssw = (uint16)(0x8040u | fc3); /* FC=1, RW=1 */
				}
			} else if (delta == 2u) {
				m68ki_cpu.mmu_fault_ssw = (uint16)(0x8040u | fc3); /* FC: PC+2 */
			} else if (delta == 4u) {
				m68ki_cpu.mmu_fault_ssw = (uint16)(0x4040u | fc3); /* FB: PC+4 */
			} else {
				/* Extension word >4 bytes past PPC: pass exact DCFA with DF=1, RW=1 */
				m68ki_cpu.mmu_fault_ssw = (uint16)(0x0140u | fc3);
			}
		} else {
			m68ki_cpu.mmu_fault_ssw = (uint16)(0x0100u | (is_write ? 0u : 0x0040u) | fc3);
		}
		m68ki_exception_bus_error();
		return addr_in; /* unreachable due to longjmp */
	}

	/* Populate ATC entry (only mark writable if !WP and M-bit already set or TT hit) */
	uint8 can_wr = ((w.status & 0x0800u) == 0u) &&
	               (is_write || ((w.status & 0x0240u) != 0u)) ? 1u : 0u;
	m68ki_cpu.mmu_atc[atc_idx].tag      = atc_tag;
	m68ki_cpu.mmu_atc[atc_idx].pa_page  = w.phys_addr & ~page_mask;
	m68ki_cpu.mmu_atc[atc_idx].gen      = m68ki_cpu.mmu_atc_gen;
	m68ki_cpu.mmu_atc[atc_idx].writable = can_wr;
	return w.phys_addr;
}

uint pmmu_translate_addr(uint addr_in)
{
	return pmmu_translate_addr_with_fc(addr_in, FLAG_S | FUNCTION_CODE_USER_DATA, 0, 0);
}

/* Non-faulting physical address lookup for emulator host helpers (never triggers Bus Error) */
uint m68k_pmmu_peek_pa(uint addr_in)
{
	if (!m68ki_cpu.pmmu_enabled) return addr_in;
	pmmu_walk_t w = pmmu_walk(addr_in, 5u, 0u, 4, 0);
	return w.fault ? 0xFFFFFFFFu : w.phys_addr;
}

/* Helper: decode MC68030 MMU FC field (bits 4..0 of extension word) */
static uint pmmu_decode_fc(uint fc_field)
{
	if (fc_field == 0u) return REG_SFC & 7u;
	if (fc_field == 1u) return REG_DFC & 7u;
	if ((fc_field & 0x18u) == 0x08u) return REG_D[fc_field & 7u] & 7u;
	if ((fc_field & 0x18u) == 0x10u) return fc_field & 7u;
	return FLAG_S | FUNCTION_CODE_USER_DATA;
}

/* Helper: compute effective address for control/alterable modes in MMU ops */
static uint pmmu_get_ea(uint ea)
{
	switch (ea & 0x38u) {
		case 0x10u: return REG_A[ea & 7u];                       /* (An) */
		case 0x28u: return EA_AY_DI_32();                        /* (d16,An) */
		case 0x30u: return EA_AY_IX_32();                        /* (d8,An,Xn) */
		case 0x38u:
			switch (ea & 7u) {
				case 0: return EA_AW_32();                       /* xxx.W */
				case 1: return EA_AL_32();                       /* xxx.L */
				case 2: return EA_PCDI_32();                     /* (d16,PC) */
				case 3: return EA_PCIX_32();                     /* (d8,PC,Xn) */
				default: return 0;
			}
		default:
			return 0;
	}
}

/*
 * m68881_mmu_ops: MC68030 COP 0 MMU opcode handling (0xF000..0xF1FF)
 */
void m68881_mmu_ops(void)
{
	uint16 modes;
	uint32 ea = m68ki_cpu.ir & 0x3Fu;
	uint64 temp64;

	if ((m68ki_cpu.ir & 0xFFC0u) == 0xF0C0u || (m68ki_cpu.ir & 0xFFC0u) == 0xF080u) {
		/* PBcc */
		if (m68ki_cpu.ir & 0x40u) (void)OPER_I_32();
		else                      (void)OPER_I_16();
		return;
	}

	switch ((m68ki_cpu.ir >> 9) & 0x7u) {
		case 0:
			modes = OPER_I_16();

			/* PLOAD: 0010_00x0_000x_xxxx — reload single ATC entry for (ea, fc) without evicting PC! */
			if ((modes & 0xFDE0u) == 0x2000u) {
				uint load_addr = pmmu_get_ea(ea);
				uint load_fc   = pmmu_decode_fc(modes & 0x1Fu);
				uint is_write  = ((modes & 0x0200u) == 0u) ? 1u : 0u;
#if M68K_EXTERNAL_BUS
				if (m68ki_cpu.pmmu_enabled) (void)xatc_load(load_addr, load_fc, (int)is_write);
				return;
#endif
				uint ps        = m68ki_cpu.mmu_ps;
				uint page_mask = m68ki_cpu.mmu_page_mask;
				uint va_page   = load_addr & ~page_mask;
				uint fc3       = load_fc & 7u;
				uint atc_idx   = ((va_page >> ps) ^ (fc3 << 5)) & 0xFFu;
				/* Invalidate stale entry first (handles Linux COW), then load fresh translation */
				m68ki_cpu.mmu_atc[atc_idx].gen = 0u;
				if (m68ki_cpu.pmmu_enabled) {
					pmmu_walk_t w = pmmu_walk(load_addr, load_fc, is_write, 4, 1);
					if (!w.fault) {
						uint8 can_wr = ((w.status & 0x0800u) == 0u) &&
						               (is_write || ((w.status & 0x0240u) != 0u)) ? 1u : 0u;
						m68ki_cpu.mmu_atc[atc_idx].tag      = va_page | fc3;
						m68ki_cpu.mmu_atc[atc_idx].pa_page  = w.phys_addr & ~page_mask;
						m68ki_cpu.mmu_atc[atc_idx].gen      = m68ki_cpu.mmu_atc_gen;
						m68ki_cpu.mmu_atc[atc_idx].writable = can_wr;
					}
				}
				return;
			}
			/* PFLUSH / PFLUSHA: 001x_xx00_xxxx_xxxx */
			if ((modes & 0xE200u) == 0x2000u) {
				uint fmode = (modes >> 10) & 7u;
#if M68K_EXTERNAL_BUS
				if (fmode == 4u || fmode == 6u) {
					uint only = fmode == 6u ? pmmu_get_ea(ea) : 0u;
					xatc_flush(only, pmmu_decode_fc(modes & 0x1Fu), (modes >> 5) & 7u, fmode == 4u);
					m68ki_refill();
					return;
				}
#endif
				if (fmode == 6u) {
					/* PFLUSH fc,#mask,<ea> — consume EA extension words! */
					(void)pmmu_get_ea(ea);
				}
				pmmu_atc_flush();
				return;
			}
			/* PFLUSHR */
			if (modes == 0xA000u) {
				(void)pmmu_get_ea(ea);
				pmmu_atc_flush();
				return;
			}
			/* PTESTR / PTESTW: 100x_xxxx_xxxx_xxxx */
			if ((modes & 0xE000u) == 0x8000u) {
				uint test_addr = pmmu_get_ea(ea);
				uint test_fc   = pmmu_decode_fc(modes & 0x1Fu);
				uint is_write  = ((modes & 0x0200u) == 0u) ? 1u : 0u; /* R/W bit 9: 1=read, 0=write */
				int  lvl       = (int)((modes >> 10) & 7u);
#if M68K_EXTERNAL_BUS
				if (lvl == 0 && m68ki_cpu.pmmu_enabled && xatc_find(test_addr, test_fc) >= 0) {
					int e = xatc_find(test_addr, test_fc);
					m68ki_cpu.mmu_sr = (uint16)((xatc[e].bus_error ? 0x8000u : 0u) | (xatc[e].wp ? 0x0800u : 0u) | (xatc[e].m ? 0x0200u : 0u));
					return;
				}
				pmmu_table_berr = 0;
#endif
				if (lvl == 0) {
					/* Level 0 = check TT0/TT1 only */
					m68ki_cpu.mmu_sr = (pmmu_tt_match(m68ki_cpu.mmu_tt0, test_addr, test_fc, is_write) ||
					                    pmmu_tt_match(m68ki_cpu.mmu_tt1, test_addr, test_fc, is_write))
					                   ? 0x0040u : 0x0000u;
				} else {
					pmmu_walk_t w = pmmu_walk(test_addr, test_fc, is_write, lvl, 0);
#if M68K_EXTERNAL_BUS
					m68kx_table_end();
#endif
					m68ki_cpu.mmu_sr = w.status;
					if (modes & 0x0100u) {
						REG_A[(modes >> 5) & 7u] = w.desc_addr;
					}
				}
				return;
			}

			/* PMOVE variants (MC68030UM Table 9-4) */
			switch ((modes >> 13) & 0x7u) {
				case 0: /* 000: MC68030 PMOVE TT0 / TT1 (32-bit, reg 2=TT0, reg 3=TT1) */
					if (modes & 0x0200u) {
						/* Reg -> EA */
						switch ((modes >> 10) & 7u) {
							case 2: WRITE_EA_32(ea, m68ki_cpu.mmu_tt0); break;
							case 3: WRITE_EA_32(ea, m68ki_cpu.mmu_tt1); break;
							default: break;
						}
					} else {
						/* EA -> Reg (bit 8 = FD Flush Disable: skip ATC flush when FD=1!) */
						switch ((modes >> 10) & 7u) {
							case 2: m68ki_cpu.mmu_tt0 = READ_EA_32(ea); if (!(modes & 0x0100u)) pmmu_atc_flush(); break;
							case 3: m68ki_cpu.mmu_tt1 = READ_EA_32(ea); if (!(modes & 0x0100u)) pmmu_atc_flush(); break;
							default: break;
						}
					}
					break;

				case 2: /* 010: PMOVE TC (reg 0, 32b), SRP (reg 2, 64b), CRP (reg 3, 64b) */
					if (modes & 0x0200u) {
						switch ((modes >> 10) & 7u) {
							case 0: WRITE_EA_32(ea, m68ki_cpu.mmu_tc); break;
							case 2: WRITE_EA_64(ea, ((uint64)m68ki_cpu.mmu_srp_limit << 32) | (uint64)m68ki_cpu.mmu_srp_aptr); break;
							case 3: WRITE_EA_64(ea, ((uint64)m68ki_cpu.mmu_crp_limit << 32) | (uint64)m68ki_cpu.mmu_crp_aptr); break;
							default: break;
						}
					} else {
						switch ((modes >> 10) & 7u) {
							case 0: {
								m68ki_cpu.mmu_tc = READ_EA_32(ea);
								m68ki_cpu.pmmu_enabled = (m68ki_cpu.mmu_tc & 0x80000000u) ? 1 : 0;
								uint ps = (m68ki_cpu.mmu_tc >> 20) & 0xFu;
								if (ps < 8u || ps > 15u) ps = 12u;
								m68ki_cpu.mmu_ps = ps;
								m68ki_cpu.mmu_page_mask = (1u << ps) - 1u;
								if (!(modes & 0x0100u)) pmmu_atc_flush();
								break;
							}
							case 2:
								temp64 = READ_EA_64(ea);
								m68ki_cpu.mmu_srp_limit = (uint32)(temp64 >> 32);
								m68ki_cpu.mmu_srp_aptr  = (uint32)(temp64 & 0xFFFFFFFFu);
								if (!(modes & 0x0100u)) pmmu_atc_flush();
								break;
							case 3:
								temp64 = READ_EA_64(ea);
								m68ki_cpu.mmu_crp_limit = (uint32)(temp64 >> 32);
								m68ki_cpu.mmu_crp_aptr  = (uint32)(temp64 & 0xFFFFFFFFu);
								if (!(modes & 0x0100u)) pmmu_atc_flush();
								break;
							default: break;
						}
					}
					break;

				case 3: /* 011: MC68030 PMOVE MMUSR (16-bit!) */
					if (modes & 0x0200u) {
						WRITE_EA_16(ea, m68ki_cpu.mmu_sr);
					} else {
						m68ki_cpu.mmu_sr = (uint16)READ_EA_16(ea);
					}
					break;

				default:
					break;
			}
			break;

		default:
			break;
	}
}
