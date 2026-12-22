/*
 * JES-DG64 Rev 0.1 Sega Genesis Cart Dock — Custom RP2350B (QFN-80, 48-GPIO) Board Header
 * Matches physical U4 (RP2350B) + U5 (W25Q32JVSSIQ 4MB) + Y1 (12MHz XOSC)
 * on hardware/cart_dock_genesis/jes_dg64_cart_dock.kicad_pcb.
 */

// -----------------------------------------------------
// NOTE: INCLUDED BY ASSEMBLER — PREPROCESSOR DIRECTIVES ONLY
// -----------------------------------------------------

// pico_cmake_set PICO_PLATFORM=rp2350

#ifndef _BOARDS_JES_DG64_RP2350B_H
#define _BOARDS_JES_DG64_RP2350B_H

#define JES_DG64_RP2350B_BOARD 1

// RP2350B QFN-80 (48 GPIOs: GPIO0..GPIO47, required for GPIO32..GPIO47 16-bit Genesis data bus!)
#define PICO_RP2350A 0

// Activity LED (LED_ACT = GPIO29)
#ifndef PICO_DEFAULT_LED_PIN
#define PICO_DEFAULT_LED_PIN 29
#endif

// 12 MHz ABM8-272-T3 Crystal w/ 1K XOUT damping resistor
#ifndef PICO_XOSC_STARTUP_DELAY_MULTIPLIER
#define PICO_XOSC_STARTUP_DELAY_MULTIPLIER 64
#endif

// U5: Winbond W25Q32JVSSIQ (4 MB QSPI Flash)
#define PICO_BOOT_STAGE2_CHOOSE_W25Q080 1

#ifndef PICO_FLASH_SPI_CLKDIV
#define PICO_FLASH_SPI_CLKDIV 2
#endif

// pico_cmake_set_default PICO_FLASH_SIZE_BYTES = (4 * 1024 * 1024)
#ifndef PICO_FLASH_SIZE_BYTES
#define PICO_FLASH_SIZE_BYTES (4 * 1024 * 1024)
#endif

// pico_cmake_set_default PICO_RP2350_A2_SUPPORTED = 1
#ifndef PICO_RP2350_A2_SUPPORTED
#define PICO_RP2350_A2_SUPPORTED 1
#endif

#endif /* _BOARDS_JES_DG64_RP2350B_H */
