#ifndef JES16_M68KCONF_H
#define JES16_M68KCONF_H

/*
 * JES-16 (jes68k) Musashi v4.60 Configuration
 * Targets Motorola MC68030RC + built-in 68030 PMMU + 68882 softfloat FPU +
 * authentic autovector /AVEC interrupt acknowledge and RESET instruction hook.
 */

#define M68K_OPT_OFF             0
#define M68K_OPT_ON              1
#define M68K_OPT_SPECIFY_HANDLER 2

#ifndef M68K_EXTERNAL_BUS          /* the simulated board's virtual MC68030 (cosim/chips) brings its own bus unit */
#define M68K_EXTERNAL_BUS          M68K_OPT_OFF
#endif

#define M68K_COMPILE_FOR_MAME      M68K_OPT_OFF

#define M68K_EMULATE_010           M68K_OPT_ON
#define M68K_EMULATE_EC020         M68K_OPT_ON
#define M68K_EMULATE_020           M68K_OPT_ON
#define M68K_EMULATE_030           M68K_OPT_ON
#define M68K_EMULATE_040           M68K_OPT_OFF

#define M68K_SEPARATE_READS        M68K_OPT_OFF
#define M68K_SIMULATE_PD_WRITES    M68K_OPT_OFF

#define M68K_EMULATE_INT_ACK       M68K_OPT_ON
#define M68K_INT_ACK_CALLBACK(A)   jes16_cpu_int_ack(A)

#define M68K_EMULATE_BKPT_ACK      M68K_EXTERNAL_BUS
#define M68K_BKPT_ACK_CALLBACK()   0

#define M68K_EMULATE_TRACE         M68K_OPT_OFF

#define M68K_EMULATE_RESET         M68K_OPT_ON
#define M68K_RESET_CALLBACK()      jes16_cpu_reset_instr()

#define M68K_CMPILD_HAS_CALLBACK   M68K_OPT_OFF
#define M68K_RTE_HAS_CALLBACK      M68K_OPT_OFF
#define M68K_TAS_HAS_CALLBACK      M68K_OPT_OFF
#define M68K_ILLG_HAS_CALLBACK     M68K_OPT_OFF
#define M68K_TRAP_HAS_CALLBACK     M68K_OPT_OFF
#ifndef M68K_EMULATE_FC            /* the full-board simulation shows it on the pins FC2..FC0 */
#define M68K_EMULATE_FC            M68K_OPT_OFF
#endif
#define M68K_MONITOR_PC            M68K_OPT_OFF
#define M68K_INSTRUCTION_HOOK      M68K_OPT_OFF
#define M68K_EMULATE_PREFETCH      M68K_OPT_OFF
#define M68K_EMULATE_ADDRESS_ERROR M68K_OPT_OFF

#define M68K_LOG_ENABLE            M68K_OPT_OFF
#define M68K_LOG_1010_1111         M68K_OPT_OFF
#define M68K_LOG_TRAP              M68K_OPT_OFF

#define M68K_EMULATE_PMMU          M68K_OPT_ON
#define M68K_USE_64_BIT            M68K_OPT_ON

#endif /* JES16_M68KCONF_H */
