# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
cmake_minimum_required(VERSION 3.13)

set(PICO_BOARD adafruit_fruit_jam)
set(PICO_PLATFORM rp2350)
list(APPEND PICO_BOARD_HEADER_DIRS "${CMAKE_CURRENT_LIST_DIR}/boards")

include($ENV{PICO_SDK_PATH}/external/pico_sdk_import.cmake)

project(p2nux_m0_stub C CXX ASM)
pico_sdk_init()

option(P2NUX_FAULT_CAPTURE "Report a diagnostic kernel fault after watchdog reset" OFF)
option(P2NUX_WATCHDOG_BOOTSEL "Dev: a kernel watchdog timeout reboots into USB BOOTSEL" OFF)
option(P2NUX_USB_RESET "A USB host may reboot the board into BOOTSEL (1200-baud touch, vendor interface)" ON)
option(P2NUX_BOOT_SEED_FAIL_TEST "Test only: skip the TRNG as if it failed, so Linux gets no rng-seed" OFF)
option(P2NUX_BOOT_SEED_DTB_FAIL_TEST "Test only: a public synthetic seed, corrupted in PSRAM so the DTB check fails" OFF)
add_executable(p2nux_m0_stub
  main.c
  clocks_324.c
  flash_image.c
  flash_xip.c
  jump_kernel.c
  boot_seed.c
  sha256_block.c
  image_hash.c
  uart_early.c
  cdc_log.c
  neo_early.c
  irqs_quiesce.c
  psram.c
)

target_include_directories(p2nux_m0_stub PRIVATE
  ${CMAKE_CURRENT_LIST_DIR}
)

target_link_libraries(p2nux_m0_stub
  pico_stdlib
  pico_stdio_usb
  hardware_clocks
  hardware_vreg
  hardware_gpio
  hardware_xip_cache
  hardware_sync
  hardware_uart
  hardware_pio
  hardware_resets
)
if(P2NUX_BOOT_SEED_FAIL_TEST)
  target_compile_definitions(p2nux_m0_stub PRIVATE P2NUX_BOOT_SEED_FAIL_TEST=1)
endif()
if(P2NUX_BOOT_SEED_DTB_FAIL_TEST)
  target_compile_definitions(p2nux_m0_stub PRIVATE P2NUX_BOOT_SEED_DTB_FAIL_TEST=1)
endif()

pico_enable_stdio_usb(p2nux_m0_stub 1)
# Production keeps the USB console's BOOTSEL resets out, as SECURITY.md says of production images; lab and dev keep
# the debugger path. The SDK reads these when pico_stdio_usb compiles.
if(NOT P2NUX_USB_RESET)
  target_compile_definitions(p2nux_m0_stub PRIVATE
    PICO_STDIO_USB_ENABLE_RESET_VIA_BAUD_RATE=0
    PICO_STDIO_USB_ENABLE_RESET_VIA_VENDOR_INTERFACE=0)
endif()
pico_enable_stdio_uart(p2nux_m0_stub 0)
pico_add_extra_outputs(p2nux_m0_stub)
# Reproducible builds: pin the SDK binary-info build date (it defaults to __DATE__).
set(P2NUX_BUILD_DATE "" CACHE STRING "Pinned program build date, e.g. \"Sep 15 2026\"; empty = __DATE__")
if(P2NUX_BUILD_DATE)
  target_compile_definitions(p2nux_m0_stub PRIVATE PICO_PROGRAM_BUILD_DATE="${P2NUX_BUILD_DATE}")
endif()

if(P2NUX_FAULT_CAPTURE)
  target_sources(p2nux_m0_stub PRIVATE fault_capture.c)
  target_compile_definitions(p2nux_m0_stub PRIVATE P2NUX_FAULT_CAPTURE=1)
  set_source_files_properties(fault_capture.c PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Werror")
endif()
set_source_files_properties(sha256_block.c image_hash.c PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Werror")

if(P2NUX_WATCHDOG_BOOTSEL)
  target_compile_definitions(p2nux_m0_stub PRIVATE P2NUX_WATCHDOG_BOOTSEL=1)
  target_link_libraries(p2nux_m0_stub hardware_watchdog pico_bootrom)
endif()

