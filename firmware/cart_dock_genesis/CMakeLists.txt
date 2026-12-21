cmake_minimum_required(VERSION 3.13)

# Build flashable RP2350B .uf2 firmware for JES-DG64 Sega Genesis 64-Pin USB-C Dock:
#   export PICO_SDK_PATH=/path/to/pico-sdk
#   cmake -B build -DPICO_BOARD=pico2 -DPICO_PLATFORM=rp2350
#   cmake --build build
set(PICO_BOARD pico2 CACHE STRING "Target RP2350B board")
set(PICO_PLATFORM rp2350 CACHE STRING "Target RP2350 platform")

include($ENV{PICO_SDK_PATH}/external/pico_sdk_import.cmake)

project(jes_dg64_dock C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

pico_sdk_init()

add_executable(jes_dg64_dock
    src/genesis_reader.c
    src/jecd_protocol.c
    src/main_pico.c
)

target_include_directories(jes_dg64_dock PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/include
)

target_compile_options(jes_dg64_dock PRIVATE -Wall -Wextra -Werror)

target_link_libraries(jes_dg64_dock
    pico_stdlib
    hardware_gpio
    tinyusb_device
    tinyusb_board
)

pico_enable_stdio_usb(jes_dg64_dock 0)
pico_enable_stdio_uart(jes_dg64_dock 0)
pico_add_extra_outputs(jes_dg64_dock) # Generates jes_dg64_dock.uf2 + .bin + .hex
