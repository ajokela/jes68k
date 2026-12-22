#ifndef JES16_Z80_H
#define JES16_Z80_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * JES-16 (jes68k) — Clean-Room Zilog Z80 CPU Emulator Core (3.579545 MHz)
 * Full instruction set including CB, ED, DD (IX), FD (IY), DD CB / FD CB,
 * undocumented IXH/IXL/IYH/IYL & SLL ops, EI delay, and IM 0/1/2 interrupts
 * for Sega Genesis / Mega Drive Z80 sound drivers (SMPS, GEMS, Echo, XGM).
 */

typedef uint8_t (*jes16_z80_read_fn)(void *ctx, uint16_t addr);
typedef void    (*jes16_z80_write_fn)(void *ctx, uint16_t addr, uint8_t val);
typedef uint8_t (*jes16_z80_in_fn)(void *ctx, uint16_t port);
typedef void    (*jes16_z80_out_fn)(void *ctx, uint16_t port, uint8_t val);

typedef struct {
    /* Main register set */
    uint8_t  a, f;
    uint8_t  b, c;
    uint8_t  d, e;
    uint8_t  h, l;
    /* Alternate (shadow) register set */
    uint8_t  a2, f2;
    uint8_t  b2, c2;
    uint8_t  d2, e2;
    uint8_t  h2, l2;
    /* Index, stack, program counter, special */
    uint16_t ix, iy;
    uint16_t sp, pc;
    uint8_t  i, r;
    uint8_t  im;
    bool     iff1;
    bool     iff2;
    bool     ei_delay;
    bool     halted;
    bool     irq_line;
    bool     nmi_pending;
    uint64_t total_cycles;

    /* Bus callbacks */
    void              *ctx;
    jes16_z80_read_fn  mem_read;
    jes16_z80_write_fn mem_write;
    jes16_z80_in_fn    io_read;
    jes16_z80_out_fn   io_write;
} jes16_z80_t;

void jes16_z80_init(
    jes16_z80_t *z,
    void *ctx,
    jes16_z80_read_fn mem_read,
    jes16_z80_write_fn mem_write,
    jes16_z80_in_fn io_read,
    jes16_z80_out_fn io_write
);
void jes16_z80_reset(jes16_z80_t *z);
void jes16_z80_set_irq(jes16_z80_t *z, bool level);
void jes16_z80_pulse_nmi(jes16_z80_t *z);
int  jes16_z80_step(jes16_z80_t *z);
int  jes16_z80_exec(jes16_z80_t *z, int cycles);

#ifdef __cplusplus
}
#endif

#endif /* JES16_Z80_H */
