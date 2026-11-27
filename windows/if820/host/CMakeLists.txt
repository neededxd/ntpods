cmake_minimum_required(VERSION 3.20)
project(NTPodsIF820Host LANGUAGES C CXX)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(BTSTACK_ROOT "${CMAKE_CURRENT_LIST_DIR}/../deps/btstack" CACHE PATH "BTstack checkout")
set(USBPODS_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../pico2w/firmware" CACHE PATH "Pinned USBPods source")
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE STRING "" FORCE)
add_subdirectory("${USBPODS_ROOT}/3rd-party/fdk-aac" fdk-aac)
file(GLOB BTSTACK_SOURCES CONFIGURE_DEPENDS "${BTSTACK_ROOT}/src/*.c" "${BTSTACK_ROOT}/src/classic/*.c")
list(FILTER BTSTACK_SOURCES EXCLUDE REGEX "btstack_lc3_google\\.c$")
file(GLOB SBC_SOURCES CONFIGURE_DEPENDS "${BTSTACK_ROOT}/3rd-party/bluedroid/encoder/srce/*.c" "${BTSTACK_ROOT}/3rd-party/bluedroid/decoder/srce/*.c")
add_library(btstack STATIC ${BTSTACK_SOURCES} ${SBC_SOURCES}
 src/run_loop_windows.c
 "${BTSTACK_ROOT}/platform/windows/btstack_tlv_windows.c"
 "${BTSTACK_ROOT}/3rd-party/md5/md5.c"
 "${BTSTACK_ROOT}/3rd-party/rijndael/rijndael.c"
 "${BTSTACK_ROOT}/3rd-party/yxml/yxml.c"
 src/hci_uart_windows.c)
target_include_directories(btstack PUBLIC . "${BTSTACK_ROOT}/src" "${BTSTACK_ROOT}/platform/windows" "${BTSTACK_ROOT}/platform/embedded" "${BTSTACK_ROOT}/chipset/bcm"
 "${BTSTACK_ROOT}/3rd-party/bluedroid/encoder/include" "${BTSTACK_ROOT}/3rd-party/bluedroid/decoder/include" "${BTSTACK_ROOT}/3rd-party/md5" "${BTSTACK_ROOT}/3rd-party/rijndael" "${BTSTACK_ROOT}/3rd-party/yxml")
add_library(ldac STATIC "${USBPODS_ROOT}/3rd-party/ldacBT/libldac/src/ldaclib.c" "${USBPODS_ROOT}/3rd-party/ldacBT/libldac/src/ldacBT.c")
target_include_directories(ldac PUBLIC "${USBPODS_ROOT}/3rd-party/ldacBT/libldac/inc")
target_include_directories(ldac PRIVATE compat)
target_compile_options(ldac PRIVATE /FI${CMAKE_CURRENT_LIST_DIR}/compat/compiler.h)
add_executable(NTPods-IF820 src/main.c src/audio_bridge.c src/compat.c src/if820_chipset.c src/ntpods_protocol.c src/volume_sync.c src/heart_rate.c src/external_control.c src/att_bridge.c src/btstack/btstack_avdtp_source.c src/btstack/btstack_hci.c src/btstack/btstack_aacp.c src/btstack/aacp_mic_dec.c)
target_include_directories(NTPods-IF820 PRIVATE src compat)
target_link_libraries(NTPods-IF820 PRIVATE btstack fdk-aac ldac winmm)
target_compile_definitions(btstack PUBLIC _CRT_SECURE_NO_WARNINGS WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_definitions(NTPods-IF820 PRIVATE _CRT_SECURE_NO_WARNINGS)
target_compile_options(NTPods-IF820 PRIVATE /UNDEBUG /we4013)
set(NTPODS_HOST_OUTPUT_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}/../dist" CACHE PATH "Companion output folder")
set_target_properties(NTPods-IF820 PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${NTPODS_HOST_OUTPUT_DIRECTORY}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${NTPODS_HOST_OUTPUT_DIRECTORY}")
