/*
 * JES-16 (jes68k) Rev 0.1 Motherboard — Custom RP2350B (QFN-80, 48-GPIO) Board Header
 * Matches physical U_RP (RP2350B) + U_FL_RP (W25Q128JVSIQ 16MB) + Y2 (12MHz XOSC)
 * on hardware/jes16_rev01.kicad_pcb.
 */

// -----------------------------------------------------
// NOTE: INCLUDED BY ASSEMBLER — PREPROCESSOR DIRECTIVES ONLY
// -----------------------------------------------------

// pico_cmake_set PICO_PLATFORM=rp2350
// pico_cmake_set PICO_CYW43_SUPPORTED = 1

#ifndef _BOARDS_JES16_RP2350B_H
#define _BOARDS_JES16_RP2350B_H

#define JES16_RP2350B_BOARD 1

// RP2350B QFN-80 (48 GPIOs: GPIO0..GPIO47)
#define PICO_RP2350A 0

// Built-In Raspberry Pi Radio Module 2 (U_BT / RMC20452T / CYW43439 BT 5.2 Classic+BLE + Wi-Fi 4)
// Matches hardware/jes16_rev01.kicad_pcb 1:1 on PIO GPIOBASE=16 (GPIO37..40)
#ifndef CYW43_DEFAULT_PIN_WL_REG_ON
#define CYW43_DEFAULT_PIN_WL_REG_ON 37u
#endif
#ifndef CYW43_DEFAULT_PIN_WL_DATA_OUT
#define CYW43_DEFAULT_PIN_WL_DATA_OUT 38u
#endif
#ifndef CYW43_DEFAULT_PIN_WL_DATA_IN
#define CYW43_DEFAULT_PIN_WL_DATA_IN 38u
#endif
#ifndef CYW43_DEFAULT_PIN_WL_HOST_WAKE
#define CYW43_DEFAULT_PIN_WL_HOST_WAKE 38u
#endif
#ifndef CYW43_DEFAULT_PIN_WL_CLOCK
#define CYW43_DEFAULT_PIN_WL_CLOCK 39u
#endif
#ifndef CYW43_DEFAULT_PIN_WL_CS
#define CYW43_DEFAULT_PIN_WL_CS 40u
#endif

// Debug UART0 header (J_UART: GPIO28=TX, GPIO29=RX)
#ifndef PICO_DEFAULT_UART
#define PICO_DEFAULT_UART 0
#endif
#ifndef PICO_DEFAULT_UART_TX_PIN
#define PICO_DEFAULT_UART_TX_PIN 28
#endif
#ifndef PICO_DEFAULT_UART_RX_PIN
#define PICO_DEFAULT_UART_RX_PIN 29
#endif

// HDMI DDC / EDID Hardware I2C0 (GPIO16=SDA, GPIO17=SCL)
#ifndef PICO_DEFAULT_I2C
#define PICO_DEFAULT_I2C 0
#endif
#ifndef PICO_DEFAULT_I2C_SDA_PIN
#define PICO_DEFAULT_I2C_SDA_PIN 16
#endif
#ifndef PICO_DEFAULT_I2C_SCL_PIN
#define PICO_DEFAULT_I2C_SCL_PIN 17
#endif

// Unbrickable microSD SPI0 (GPIO32=MISO, GPIO33=CSn, GPIO34=SCK, GPIO35=MOSI)
#ifndef PICO_DEFAULT_SPI
#define PICO_DEFAULT_SPI 0
#endif
#ifndef PICO_DEFAULT_SPI_RX_PIN
#define PICO_DEFAULT_SPI_RX_PIN 32
#endif
#ifndef PICO_DEFAULT_SPI_CSN_PIN
#define PICO_DEFAULT_SPI_CSN_PIN 33
#endif
#ifndef PICO_DEFAULT_SPI_SCK_PIN
#define PICO_DEFAULT_SPI_SCK_PIN 34
#endif
#ifndef PICO_DEFAULT_SPI_TX_PIN
#define PICO_DEFAULT_SPI_TX_PIN 35
#endif

// 12 MHz ABM8-272-T3 Crystal w/ 1K XOUT damping resistor — generous startup margin
#ifndef PICO_XOSC_STARTUP_DELAY_MULTIPLIER
#define PICO_XOSC_STARTUP_DELAY_MULTIPLIER 64
#endif

// U_FL_RP: Winbond W25Q128JVSIQ (16 MB QSPI Flash)
#define PICO_BOOT_STAGE2_CHOOSE_W25Q080 1

#ifndef PICO_FLASH_SPI_CLKDIV
#define PICO_FLASH_SPI_CLKDIV 2
#endif

// pico_cmake_set_default PICO_FLASH_SIZE_BYTES = (16 * 1024 * 1024)
#ifndef PICO_FLASH_SIZE_BYTES
#define PICO_FLASH_SIZE_BYTES (16 * 1024 * 1024)
#endif

// pico_cmake_set_default PICO_RP2350_A2_SUPPORTED = 1
#ifndef PICO_RP2350_A2_SUPPORTED
#define PICO_RP2350_A2_SUPPORTED 1
#endif

#endif /* _BOARDS_JES16_RP2350B_H */
