cmake_minimum_required(VERSION 3.13)

# Build flashable RP2350B .uf2 firmware for JES-DG64 Sega Genesis 64-Pin USB-C Dock:
#   cmake -B build/fw_dg64 -S firmware/cart_dock_genesis -G Ninja
#   cmake --build build/fw_dg64
if(NOT DEFINED ENV{PICO_SDK_PATH} OR "$ENV{PICO_SDK_PATH}" STREQUAL "")
    if(EXISTS "$ENV{HOME}/tools/pico-sdk")
        set(ENV{PICO_SDK_PATH} "$ENV{HOME}/tools/pico-sdk")
    endif()
endif()

set(PICO_BOARD_HEADER_DIRS "${CMAKE_CURRENT_LIST_DIR}/boards" CACHE STRING "JES-DG64 custom board headers")
set(PICO_BOARD jes_dg64_rp2350b CACHE STRING "Target JES-DG64 RP2350B board")
set(PICO_PLATFORM rp2350 CACHE STRING "Target RP2350 platform")

include($ENV{PICO_SDK_PATH}/external/pico_sdk_import.cmake)

project(jes_dg64_dock C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

pico_sdk_init()

set(DG64_SRCS
    src/genesis_reader.c
    src/dg64_bus.c
    src/dg64_dock.c
    src/jecd_protocol.c
    src/usb_descriptors.c
    src/main_pico.c
)

add_executable(jes_dg64_dock ${DG64_SRCS})

set_source_files_properties(${DG64_SRCS} PROPERTIES
    COMPILE_OPTIONS "-Wall;-Wextra;-Werror"
)

target_include_directories(jes_dg64_dock PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/include
)

target_link_libraries(jes_dg64_dock
    pico_stdlib
    pico_unique_id
    hardware_gpio
    tinyusb_device
)

pico_enable_stdio_usb(jes_dg64_dock 0)
pico_enable_stdio_uart(jes_dg64_dock 0)
pico_add_extra_outputs(jes_dg64_dock) # Generates jes_dg64_dock.uf2 + .bin + .hex + .elf
