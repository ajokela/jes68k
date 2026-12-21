ENTRY(_start)
MEMORY {
    ROM (rx)  : ORIGIN = 0x00400000, LENGTH = 64K
    RAM (rwx) : ORIGIN = 0x00008000, LENGTH = 224K
}
SECTIONS {
    .vectors 0x00400000 : {
        KEEP(*(.vectors))
    } > ROM
    .text : {
        *(.text*)
        *(.rodata*)
    } > ROM
    . = ALIGN(4);
    _etext = .;
    .data : AT(_etext) {
        _sdata = .;
        *(.data*)
        . = ALIGN(4);
        _edata = .;
    } > RAM
    .bss (NOLOAD) : {
        _sbss = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        _ebss = .;
    } > RAM
}
