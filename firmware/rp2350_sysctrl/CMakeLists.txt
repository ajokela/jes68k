cmake_minimum_required(VERSION 3.13)

# Build flashable RP2350B .uf2 firmware for JES-16 Rev 0.1 Motherboard:
#   export PICO_SDK_PATH=/path/to/pico-sdk
#   cmake -B build -DPICO_BOARD=pico2 -DPICO_PLATFORM=rp2350
#   cmake --build build
set(PICO_BOARD pico2 CACHE STRING "Target RP2350B board")
set(PICO_PLATFORM rp2350 CACHE STRING "Target RP2350 platform")

include($ENV{PICO_SDK_PATH}/external/pico_sdk_import.cmake)

project(jes16_sysctrl C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

pico_sdk_init()

add_executable(jes16_sysctrl
    src/jes16_boot.c
    src/jes16_fat32.c
    src/jes16_w25q.c
    src/jes16_cli.c
    src/jes16_hid_kbd.c
    src/main_pico.c
)

target_include_directories(jes16_sysctrl PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/include
    ${CMAKE_CURRENT_LIST_DIR}/../../boot/m68k_bootrom
)

target_compile_options(jes16_sysctrl PRIVATE -Wall -Wextra -Werror)

target_link_libraries(jes16_sysctrl
    pico_stdlib
    hardware_gpio
    hardware_spi
    hardware_uart
    hardware_i2c
    tinyusb_device
    tinyusb_board
)

pico_enable_stdio_usb(jes16_sysctrl 1)
pico_enable_stdio_uart(jes16_sysctrl 0)
pico_add_extra_outputs(jes16_sysctrl) # Generates jes16_sysctrl.uf2 + .bin + .hex
