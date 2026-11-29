cmake_minimum_required(VERSION 3.13)
include(${PICO_SDK_PATH}/external/pico_sdk_import.cmake)
project(ntpods_if820_ram_backup C CXX ASM)
set(CMAKE_C_STANDARD 11)
if(CMAKE_BUILD_TYPE STREQUAL "Release" OR CMAKE_CONFIGURATION_TYPES)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT lto_supported OUTPUT lto_error LANGUAGES C CXX)
    if(NOT lto_supported)
        message(FATAL_ERROR "Release backup firmware requires C/C++ LTO support: ${lto_error}")
    endif()
endif()
pico_sdk_init()
add_executable(ntpods_if820_ram_backup main.c)
# Includes the SDK/USB interface sources; Debug and boot-stage assembly are unchanged.
set_property(TARGET ntpods_if820_ram_backup PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
# GNU --wrap is applied after LTO; these SDK entry points can also be referenced
# by non-LTO newlib code loaded after whole-program optimization.
foreach(symbol printf vprintf puts putchar sprintf)
    target_link_options(ntpods_if820_ram_backup PRIVATE "$<$<CONFIG:Release>:LINKER:--undefined=__wrap_${symbol}>")
endforeach()
target_link_options(ntpods_if820_ram_backup PRIVATE "$<$<CONFIG:Release>:LINKER:--undefined=__assert_func>")
pico_set_binary_type(ntpods_if820_ram_backup no_flash)
target_link_libraries(ntpods_if820_ram_backup pico_stdlib hardware_flash hardware_watchdog pico_unique_id)
target_compile_definitions(ntpods_if820_ram_backup PRIVATE
    PICO_STDIO_USB_ENABLE_RESET_VIA_BAUD_RATE=0
    PICO_STDIO_USB_ENABLE_RESET_VIA_VENDOR_INTERFACE=0
    PICO_STDIO_DEFAULT_CRLF=0
    USBD_VID=0xCAFE USBD_PID=0x4020
    USBD_MANUFACTURER="NTPods"
    USBD_PRODUCT="IF820 RAM Backup")
pico_enable_stdio_usb(ntpods_if820_ram_backup 1)
pico_enable_stdio_uart(ntpods_if820_ram_backup 0)
pico_add_extra_outputs(ntpods_if820_ram_backup)
