/* The arithmetic unit of the virtual MC68882: registers and calculations, no bus. */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
void      mc68882_math_reset(void);                              /* registers = NAN, control registers = 0 */
int       mc68882_math_clocks(unsigned cmd);                     /* how long this calculation takes, -1 = no such command */
void      mc68882_math_run(unsigned cmd, const uint32_t *in);    /* register or operand (left-aligned) to register */
void      mc68882_math_store(unsigned cmd, int k, uint32_t *out);/* register to operand */
int       mc68882_math_test(unsigned predicate);                 /* conditions; sets BSUN where the manual says so */
int       mc68882_math_trap(void);                               /* vector of the worst exception that has happened and is enabled, 0 = none */
uint32_t  mc68882_math_control(int which);                       /* 4 = FPCR, 2 = FPSR, 1 = FPIAR */
void      mc68882_math_set_control(int which, uint32_t v);
void      mc68882_math_get(int reg, uint32_t out[3]);
void      mc68882_math_put(int reg, const uint32_t in[3]);
#ifdef __cplusplus
}
#endif
