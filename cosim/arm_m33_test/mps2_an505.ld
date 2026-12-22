/*
 * Linker script for QEMU ARM MPS2+ AN505 (ARMv8-M Cortex-M33 w/ FPU + DSP) Bare-Metal Test Harness
 *   - FLASH (SSRAM1 @ 0x10000000, 4 MB): Code + vector table + rodata
 *   - RAM   (SSRAM2+3 @ 0x38000000, 4 MB): .data, .bss, heap, and 64 KB stack
 * Note: Code also mirrors cleanly at 0x00000000 (MPS2-AN505 SSRAM1 boot alias).
 */
MEMORY {
    FLASH (rx)  : ORIGIN = 0x10000000, LENGTH = 4M
    RAM   (rwx) : ORIGIN = 0x38000000, LENGTH = 4M
}

ENTRY(Reset_Handler)

SECTIONS {
    .isr_vector : {
        . = ALIGN(4);
        KEEP(*(.isr_vector))
        . = ALIGN(4);
    } > FLASH

    .text : {
        . = ALIGN(4);
        *(.text*)
        *(.rodata*)
        . = ALIGN(4);
    } > FLASH

    .ARM.exidx : {
        *(.ARM.exidx* .gnu.linkonce.armexidx.*)
        . = ALIGN(4);
        _etext = .;
    } > FLASH

    .data : AT(_etext) {
        . = ALIGN(4);
        _sdata = .;
        *(.data*)
        . = ALIGN(4);
        _edata = .;
    } > RAM

    .bss (NOLOAD) : {
        . = ALIGN(4);
        _sbss = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        _ebss = .;
        end = .;
        _end = .;
    } > RAM

    _estack = ORIGIN(RAM) + LENGTH(RAM);
    _heap_limit = _estack - 0x10000; /* Reserve 64 KB stack at top of RAM */
}
