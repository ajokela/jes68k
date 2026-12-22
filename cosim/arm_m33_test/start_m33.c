/*
 * JES-16 (jes68k) — Bare-Metal ARMv8-M Cortex-M33 Startup & Semihosting Runtime
 * Runs real RP2350B C11 firmware modules compiled with the exact RP2350B Cortex-M33
 * ABI (-mcpu=cortex-m33 -mthumb -march=armv8-m.main+fp+dsp -mfloat-abi=softfp)
 * natively on QEMU mps2-an505 (ARM Cortex-M33 w/ VFPv5 FPU + DSP).
 */
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>

extern uint32_t _etext, _sdata, _edata, _sbss, _ebss, _estack, _heap_limit;
extern int main(void);

static inline int32_t sh_call(uint32_t op, const void *arg) {
    register uint32_t r0 __asm__("r0") = op;
    register uint32_t r1 __asm__("r1") = (uint32_t)(uintptr_t)arg;
    __asm__ volatile("bkpt #0xAB" : "+r"(r0) : "r"(r1) : "memory");
    return (int32_t)r0;
}

static void sh_puts(const char *s) {
    sh_call(0x04u /* SYS_WRITE0 */, s);
}

__attribute__((noreturn)) void _exit(int status) {
    uint32_t params[2] = {
        (status == 0) ? 0x20026u /* ADP_Stopped_ApplicationExit */ : 0x20023u,
        (uint32_t)status
    };
    sh_call(0x20u /* SYS_EXIT_EXTENDED */, params);
    for (;;) {
        __asm__ volatile("wfi");
    }
}

/* Minimal newlib syscalls for printf/assert/malloc/calloc/free */
static uint8_t *s_brk = NULL;
static uint32_t s_heap_peak = 0u;

uint32_t m33_get_heap_peak_bytes(void) {
    return s_heap_peak;
}

void *_sbrk(ptrdiff_t incr) {
    if (!s_brk) s_brk = (uint8_t *)&_ebss;
    uint8_t *prev = s_brk;
    if (s_brk + incr > (uint8_t *)&_heap_limit) {
        return (void *)-1;
    }
    s_brk += incr;
    uint32_t used = (uint32_t)(s_brk - (uint8_t *)&_ebss);
    if (used > s_heap_peak) s_heap_peak = used;
    return prev;
}

int _write(int fd, const char *ptr, int len) {
    (void)fd;
    char buf[129];
    int rem = len;
    while (rem > 0) {
        int n = (rem > 128) ? 128 : rem;
        for (int i = 0; i < n; i++) buf[i] = ptr[i];
        buf[n] = '\0';
        sh_puts(buf);
        ptr += n;
        rem -= n;
    }
    return len;
}

int _read(int fd, char *ptr, int len) { (void)fd; (void)ptr; (void)len; return 0; }
int _close(int fd) { (void)fd; return -1; }
int _lseek(int fd, int ptr, int dir) { (void)fd; (void)ptr; (void)dir; return 0; }
int _fstat(int fd, struct stat *st) { (void)fd; st->st_mode = S_IFCHR; return 0; }
int _isatty(int fd) { (void)fd; return 1; }
int _getpid(void) { return 1; }
int _kill(int pid, int sig) { (void)pid; (void)sig; _exit(1); }

static void sh_puthex32(uint32_t v) {
    static const char hex[] = "0123456789ABCDEF";
    char s[11] = "0x00000000";
    for (int i = 0; i < 8; i++) s[9 - i] = hex[(v >> (i * 4)) & 0xFu];
    sh_puts(s);
}

static void fault_trap(const char *name) {
    uint32_t cfsr = *(volatile uint32_t *)0xE000ED28u;
    sh_puts("\n[FATAL ARM Cortex-M33 FAULT] ");
    sh_puts(name);
    sh_puts(" CFSR=");
    sh_puthex32(cfsr);
    sh_puts("\n");
    _exit(1);
}

void NMI_Handler(void)        { fault_trap("NMI"); }
void HardFault_Handler(void)  { fault_trap("HardFault"); }
void MemManage_Handler(void)  { fault_trap("MemManage"); }
void BusFault_Handler(void)   { fault_trap("BusFault"); }
void UsageFault_Handler(void) { fault_trap("UsageFault"); }
void SecureFault_Handler(void){ fault_trap("SecureFault"); }
void Default_Handler(void)    { fault_trap("Unexpected IRQ"); }

void Reset_Handler(void) {
    /* Copy .data from FLASH to RAM */
    uint32_t *src = &_etext;
    uint32_t *dst = &_sdata;
    while (dst < &_edata) *dst++ = *src++;

    /* Zero .bss */
    for (dst = &_sbss; dst < &_ebss; ) *dst++ = 0u;

    /* Enable Cortex-M33 FPU (CPACR CP10/CP11 full access) + Usage/Bus/MemManage faults */
    volatile uint32_t *cpacr = (volatile uint32_t *)0xE000ED88u;
    *cpacr |= (0xFu << 20);
    volatile uint32_t *shcsr = (volatile uint32_t *)0xE000ED24u;
    *shcsr |= (1u << 16) | (1u << 17) | (1u << 18);
    __asm__ volatile("dsb; isb");

    int rc = main();
    _exit(rc);
}

__attribute__((section(".isr_vector"), used))
const uint32_t g_isr_vector[16] = {
    (uint32_t)(uintptr_t)&_estack,
    (uint32_t)(uintptr_t)Reset_Handler,
    (uint32_t)(uintptr_t)NMI_Handler,
    (uint32_t)(uintptr_t)HardFault_Handler,
    (uint32_t)(uintptr_t)MemManage_Handler,
    (uint32_t)(uintptr_t)BusFault_Handler,
    (uint32_t)(uintptr_t)UsageFault_Handler,
    (uint32_t)(uintptr_t)SecureFault_Handler,
    0u, 0u, 0u,
    (uint32_t)(uintptr_t)Default_Handler,
    (uint32_t)(uintptr_t)Default_Handler,
    0u,
    (uint32_t)(uintptr_t)Default_Handler,
    (uint32_t)(uintptr_t)Default_Handler
};
