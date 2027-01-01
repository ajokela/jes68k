cmake_minimum_required(VERSION 3.13)

# Build flashable RP2350B .uf2 firmware for JES-68K Rev 0.1 Motherboard:
#   cmake -B build/fw_sysctrl -S firmware/rp2350_sysctrl -G Ninja
#   cmake --build build/fw_sysctrl
if(NOT DEFINED ENV{PICO_SDK_PATH} OR "$ENV{PICO_SDK_PATH}" STREQUAL "")
    if(EXISTS "$ENV{HOME}/tools/pico-sdk")
        set(ENV{PICO_SDK_PATH} "$ENV{HOME}/tools/pico-sdk")
    endif()
endif()

if(NOT DEFINED PICO_PIO_USB_PATH OR "${PICO_PIO_USB_PATH}" STREQUAL "")
    if(DEFINED ENV{PICO_PIO_USB_PATH} AND NOT "$ENV{PICO_PIO_USB_PATH}" STREQUAL "")
        set(PICO_PIO_USB_PATH "$ENV{PICO_PIO_USB_PATH}")
    elseif(EXISTS "$ENV{HOME}/tools/Pico-PIO-USB")
        set(PICO_PIO_USB_PATH "$ENV{HOME}/tools/Pico-PIO-USB")
    endif()
endif()

set(PICO_BOARD_HEADER_DIRS "${CMAKE_CURRENT_LIST_DIR}/boards" CACHE STRING "JES-68K custom board headers")
set(PICO_BOARD jes68k_rp2350b CACHE STRING "Target JES-68K RP2350B board")
set(PICO_PLATFORM rp2350 CACHE STRING "Target RP2350 platform")

include($ENV{PICO_SDK_PATH}/external/pico_sdk_import.cmake)

project(jes68k_sysctrl C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

pico_sdk_init()

if(NOT EXISTS "${PICO_PIO_USB_PATH}/CMakeLists.txt")
    message(FATAL_ERROR "Pico-PIO-USB not found at '${PICO_PIO_USB_PATH}'. Set PICO_PIO_USB_PATH or clone into ~/tools/Pico-PIO-USB.")
endif()
add_subdirectory("${PICO_PIO_USB_PATH}" pico_pio_usb)

set(JES68K_SYSCTRL_SRCS
    src/jes68k_boot.c
    src/jes68k_fat32.c
    src/jes68k_w25q.c
    src/jes68k_cli.c
    src/jes68k_hid_kbd.c
    src/jes68k_bt.c
    src/jes68k_bt_cyw43.c
    src/jes68k_menu.c
    src/jes68k_rtc.c
    src/jes68k_clock_edit.c
    src/jes68k_hotkey.c
    src/jes68k_dock.c
    src/jes68k_bootmenu.c
    src/jes68k_saves.c
    src/jes68k_ti.c
    src/jes68k_mac_boot.c
    src/jes68k_ti_keys.c
    src/jes68k_sdspi.c
    src/jes68k_fat32_write.c
    src/usb_descriptors.c
    src/main_pico.c
)

# The framing of the dock's protocol is the dock's own source file, not a copy. Its include folder is for this file only:
# it also has a tusb_config.h.
set(JES_DG64_DIR ${CMAKE_CURRENT_LIST_DIR}/../cart_dock_genesis)
set(JECD_SRC ${JES_DG64_DIR}/src/jecd_protocol.c)
set_source_files_properties(${JECD_SRC} PROPERTIES INCLUDE_DIRECTORIES ${JES_DG64_DIR}/include)

add_executable(jes68k_sysctrl
    ${JES68K_SYSCTRL_SRCS}
    ${JECD_SRC}
    ${PICO_TINYUSB_PATH}/src/portable/raspberrypi/pio_usb/dcd_pio_usb.c
    ${PICO_TINYUSB_PATH}/src/portable/raspberrypi/pio_usb/hcd_pio_usb.c
)

set_source_files_properties(${JES68K_SYSCTRL_SRCS} ${JECD_SRC} PROPERTIES
    COMPILE_OPTIONS "-Wall;-Wextra;-Werror"
)

target_compile_definitions(jes68k_sysctrl PRIVATE
    PIO_USB_USE_TINYUSB
    CYW43_ENABLE_BLUETOOTH=1
    CYW43_LWIP=0
    CYW43_PIO_CLOCK_DIV_INT=4
    PICO_STACK_SIZE=0x1000
)

target_include_directories(jes68k_sysctrl PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/include
    ${CMAKE_CURRENT_LIST_DIR}/../../boot/m68k_bootrom
)

target_link_libraries(jes68k_sysctrl
    pico_stdlib
    pico_multicore
    pico_unique_id
    pico_rand
    pico_pio_usb
    pico_cyw43_arch_none
    pico_btstack_classic
    pico_btstack_ble
    pico_btstack_cyw43
    hardware_adc
    hardware_clocks
    hardware_gpio
    hardware_spi
    hardware_uart
    hardware_i2c
    tinyusb_device
    tinyusb_host
)

pico_enable_stdio_usb(jes68k_sysctrl 0)
pico_enable_stdio_uart(jes68k_sysctrl 0)
pico_add_extra_outputs(jes68k_sysctrl) # Generates jes68k_sysctrl.uf2 + .bin + .hex + .elf
