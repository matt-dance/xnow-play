cmake_minimum_required(VERSION 3.24)
project(XNOW LANGUAGES C CXX)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(XNOW_KBM_ONLY "Build only the xnow-kbm LAN keyboard & mouse sender (requires only Mbed TLS)" OFF)

find_package(Threads REQUIRED)
if(XNOW_KBM_ONLY)
    find_package(MbedTLS CONFIG QUIET)
    if(NOT TARGET MbedTLS::mbedcrypto)
        find_path(MBEDTLS_INCLUDE_DIR mbedtls/chachapoly.h REQUIRED)
        find_library(MBEDCRYPTO_LIBRARY mbedcrypto REQUIRED)
        add_library(MbedTLS::mbedcrypto UNKNOWN IMPORTED)
        set_target_properties(MbedTLS::mbedcrypto PROPERTIES
            IMPORTED_LOCATION "${MBEDCRYPTO_LIBRARY}"
            INTERFACE_INCLUDE_DIRECTORIES "${MBEDTLS_INCLUDE_DIR}")
    endif()
    add_executable(xnow-kbm
        tools/xnow_kbm.cpp
        core/src/input/lan_input.cpp
        core/src/platform.cpp
        core/src/random.cpp
        core/libpeer/socket.c
        core/libpeer/address.c)
    target_include_directories(xnow-kbm PRIVATE core/src core/libpeer)
    target_compile_definitions(xnow-kbm PRIVATE LOG_LEVEL=1 LOG_REDIRECT=1)
    target_link_libraries(xnow-kbm PRIVATE MbedTLS::mbedcrypto Threads::Threads)
    if(WIN32)
        target_include_directories(xnow-kbm BEFORE PRIVATE core/compat/win)
        target_compile_definitions(xnow-kbm PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE
            _WIN32_WINNT=0x0A00 WINVER=0x0A00 _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS _WINSOCK_DEPRECATED_NO_WARNINGS)
        target_link_libraries(xnow-kbm PRIVATE ws2_32 bcrypt user32)
    elseif(APPLE)
        target_link_libraries(xnow-kbm PRIVATE "-framework ApplicationServices" "-framework CoreFoundation")
    endif()
    if(MSVC)
        target_compile_definitions(xnow-kbm PRIVATE __ORDER_LITTLE_ENDIAN__=1234 __ORDER_BIG_ENDIAN__=4321 __BYTE_ORDER__=1234)
        target_compile_options(xnow-kbm PRIVATE /utf-8 /Zc:__cplusplus /EHsc)
    endif()
    return()
endif()

find_package(CURL REQUIRED)
find_package(MbedTLS CONFIG REQUIRED)
find_package(libSRTP CONFIG REQUIRED)
find_package(unofficial-usrsctp CONFIG REQUIRED)
find_package(Opus CONFIG REQUIRED)

file(GLOB PEER_SOURCES CONFIGURE_DEPENDS core/libpeer/*.c)
add_library(core STATIC
    ${PEER_SOURCES}
    core/src/vendor/cJSON.c core/src/vendor/qrcodegen.c
    core/src/app.cpp core/src/cloud.cpp core/src/gfn.cpp core/src/http.cpp core/src/platform.cpp core/src/preferences.cpp
    core/src/classic_audio.cpp core/src/classic_control.cpp core/src/classic_dtls.cpp core/src/classic_input.cpp
    core/src/classic_media.cpp core/src/classic_probe.cpp core/src/classic_rtsp.cpp core/src/classic_sctp.cpp
    core/src/classic_stream.cpp core/src/native_transport.cpp
    core/src/input/lan_input.cpp
    core/src/random.cpp core/src/secure_store.cpp
    core/src/stream/audio_receiver.cpp core/src/stream/media.cpp core/src/stream/nvst_sdp.cpp
    core/src/stream/sdp.cpp core/src/stream/stream.cpp core/src/stream/WebSocketClient.cpp)
target_include_directories(core PUBLIC core/src core/libpeer core/src/vendor)
# LOG_LEVEL 1: warnings and errors. libpeer's info level prints network addresses.
target_compile_definitions(core PUBLIC LOG_LEVEL=1 LOG_REDIRECT=1 CONFIG_USE_USRSCTP=1)
target_link_libraries(core PUBLIC CURL::libcurl MbedTLS::mbedtls MbedTLS::mbedx509 MbedTLS::mbedcrypto
    libSRTP::srtp2 unofficial::usrsctp::usrsctp Opus::opus Threads::Threads)
if(WIN32)
    target_include_directories(core BEFORE PUBLIC core/compat/win)
    target_compile_definitions(core PUBLIC WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE
        _WIN32_WINNT=0x0A00 WINVER=0x0A00 _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS _WINSOCK_DEPRECATED_NO_WARNINGS)
endif()
if(MSVC)
    # MSVC has no byte-order macros; every Windows target is little endian.
    target_compile_definitions(core PUBLIC __ORDER_LITTLE_ENDIAN__=1234 __ORDER_BIG_ENDIAN__=4321 __BYTE_ORDER__=1234)
    target_compile_options(core PUBLIC /utf-8 /Zc:__cplusplus /EHsc)
    # Per file: Visual Studio projects cannot vary target options by language.
    set_source_files_properties(${PEER_SOURCES} PROPERTIES COMPILE_OPTIONS "/experimental:c11atomics")
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "WindowsStore")
    add_subdirectory(xbox)
else()
    if(WIN32)
        target_link_libraries(core PUBLIC ws2_32 bcrypt crypt32)
        add_executable(ui-shots tests/ui_shots.cpp xbox/interface.cpp)
        target_link_libraries(ui-shots PRIVATE core d3d11 d2d1 dwrite windowscodecs ole32 windowsapp)
    endif()
    add_executable(xnow-cli cli/main.cpp)
    target_link_libraries(xnow-cli PRIVATE core)
    add_executable(xnow-kbm tools/xnow_kbm.cpp)
    target_link_libraries(xnow-kbm PRIVATE core)
    if(WIN32)
        target_link_libraries(xnow-kbm PRIVATE user32)
    elseif(APPLE)
        target_link_libraries(xnow-kbm PRIVATE "-framework ApplicationServices" "-framework CoreFoundation")
    endif()
    enable_testing()
    foreach(part audio control input media probe rtsp sctp stream)
        add_executable(classic-${part}-test tests/classic_${part}_test.cpp)
        target_link_libraries(classic-${part}-test PRIVATE core)
        # Upstream checks use assert, including in test setup.
        target_compile_options(classic-${part}-test PRIVATE $<IF:$<CXX_COMPILER_ID:MSVC>,/UNDEBUG,-UNDEBUG>)
        add_test(NAME classic-${part} COMMAND classic-${part}-test)
        set_tests_properties(classic-${part} PROPERTIES TIMEOUT 30)
    endforeach()
    add_executable(cover-test tests/cover_test.cpp xbox/cover_queue.cpp)
    target_link_libraries(cover-test PRIVATE core)
    if(WIN32)
        target_link_libraries(cover-test PRIVATE windowsapp)
    endif()
    add_test(NAME covers COMMAND cover-test)
    set_tests_properties(covers PROPERTIES TIMEOUT 20)
    add_executable(app-test tests/app_test.cpp xbox/navigation.cpp)
    target_link_libraries(app-test PRIVATE core)
    add_test(NAME app COMMAND app-test)
    set_tests_properties(app PROPERTIES TIMEOUT 30)
    add_executable(core-test tests/core_test.cpp)
    target_link_libraries(core-test PRIVATE core)
    add_executable(rtp-layout-test tests/rtp_layout_test.c)
    target_link_libraries(rtp-layout-test PRIVATE core)
    add_test(NAME rtp-layout COMMAND rtp-layout-test)
    add_executable(peer-test tests/peer_test.cpp)
    target_link_libraries(peer-test PRIVATE core)
    add_test(NAME peer COMMAND peer-test)
    set_tests_properties(peer PROPERTIES TIMEOUT 60)
    add_test(NAME core COMMAND core-test WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
endif()
