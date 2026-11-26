cmake_minimum_required(VERSION 3.13)
include(${PICO_SDK_PATH}/external/pico_sdk_import.cmake)
project(ntpods_if820_ram_backup C CXX ASM)
set(CMAKE_C_STANDARD 11)
pico_sdk_init()
add_executable(ntpods_if820_ram_backup main.c)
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
