cmake_minimum_required(VERSION 3.20)
project(NTPodsIF820Host LANGUAGES C CXX)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
include(CheckIPOSupported)
check_ipo_supported(LANGUAGES C CXX)
set(BTSTACK_ROOT "${CMAKE_CURRENT_LIST_DIR}/../deps/btstack" CACHE PATH "BTstack checkout")
set(CODECS_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../third-party" CACHE PATH "Shared pinned audio codec sources")
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE STRING "" FORCE)
# FDK AAC uses an older CMake policy baseline; enable IPO for its target too.
set(CMAKE_POLICY_DEFAULT_CMP0069 NEW)
add_subdirectory("${CODECS_ROOT}/fdk-aac" fdk-aac)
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
add_library(ldac STATIC "${CODECS_ROOT}/ldacBT/libldac/src/ldaclib.c" "${CODECS_ROOT}/ldacBT/libldac/src/ldacBT.c")
target_include_directories(ldac PUBLIC "${CODECS_ROOT}/ldacBT/libldac/inc")
target_include_directories(ldac PRIVATE compat)
target_compile_options(ldac PRIVATE /FI${CMAKE_CURRENT_LIST_DIR}/compat/compiler.h)
set(RNNOISE_ROOT "${CMAKE_CURRENT_LIST_DIR}/third_party/rnnoise")
add_library(rnnoise STATIC
 "${RNNOISE_ROOT}/src/denoise.c" "${RNNOISE_ROOT}/src/rnn.c"
 "${RNNOISE_ROOT}/src/rnn_data.c" "${RNNOISE_ROOT}/src/rnn_reader.c"
 "${RNNOISE_ROOT}/src/pitch.c" "${RNNOISE_ROOT}/src/kiss_fft.c"
 "${RNNOISE_ROOT}/src/celt_lpc.c")
target_include_directories(rnnoise PUBLIC "${RNNOISE_ROOT}/include" PRIVATE "${RNNOISE_ROOT}/src")
target_compile_definitions(rnnoise PRIVATE _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS)
add_executable(NTPods-IF820 src/main.c src/audio_bridge.c src/serial_config_test.c src/compat.c src/if820_chipset.c src/ntpods_protocol.c src/volume_sync.c src/heart_rate.c src/external_control.c src/att_bridge.c src/playback_probe.c src/aaceld_packetizer_test.c src/microphone_gain_test.c src/microphone_effects.c src/microphone_effects_test.c src/btstack/btstack_avdtp_source.c src/btstack/btstack_hci.c src/btstack/btstack_aacp.c src/btstack/aacp_mic_dec.c)
target_include_directories(NTPods-IF820 PRIVATE src compat)
target_link_libraries(NTPods-IF820 PRIVATE btstack fdk-aac ldac rnnoise winmm)
target_compile_definitions(btstack PUBLIC _CRT_SECURE_NO_WARNINGS WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_definitions(NTPods-IF820 PRIVATE _CRT_SECURE_NO_WARNINGS)
target_compile_options(NTPods-IF820 PRIVATE /UNDEBUG /we4013)
set_property(TARGET NTPods-IF820 btstack fdk-aac ldac rnnoise
 PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
set(NTPODS_HOST_OUTPUT_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}/../dist" CACHE PATH "Companion output folder")
set_target_properties(NTPods-IF820 PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${NTPODS_HOST_OUTPUT_DIRECTORY}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${NTPODS_HOST_OUTPUT_DIRECTORY}")
