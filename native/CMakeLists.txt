cmake_minimum_required(VERSION 3.22.1)
project(wifi_hid_native C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

if(NOT ANDROID)
    message(WARNING
        "wifi-hid native targets are meant to be cross-compiled for Android with the NDK "
        "toolchain file; see build-android.ps1.")
endif()

# Standalone builds (build-android.ps1) also build the CLI tools and tests.
# The Gradle externalNativeBuild passes -DWIFI_HID_BUILD_TOOLS=OFF to build
# only libuhidbridge.so for the APK.
option(WIFI_HID_BUILD_TOOLS "Build uhid_smoke_test, uhid_daemon and uhid_proto_tests" ON)

enable_testing()

# ---------------------------------------------------------------------------
# uhidcore: reusable native code shared by the smoke tool, daemon, JNI .so
# (Phase 3) and the on-device unit tests. Pure C11 + libc, no OpenSSL.
# ---------------------------------------------------------------------------
add_library(uhidcore STATIC
    src/descriptors.c
    src/crypto.c
    src/rand.c
    src/log.c
    src/protocol.c
    src/net.c
    src/uhid_device.c
    src/server.c
    src/selfcheck.c
)
set_target_properties(uhidcore PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(uhidcore PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(uhidcore PRIVATE -Wall -Wextra -Werror)

# ---------------------------------------------------------------------------
# Phase 3: libuhidbridge.so - JNI library loaded by the Shizuku UserService
# process (uid 2000). Links the same uhidcore used by the adb daemon.
# ---------------------------------------------------------------------------
if(ANDROID)
    add_library(uhidbridge SHARED jni/uhid_service_jni.c)
    target_link_libraries(uhidbridge PRIVATE uhidcore log)
    target_compile_options(uhidbridge PRIVATE -Wall -Wextra -Werror)
    # Do not export internal uhidcore symbols from the JNI library.
    target_link_options(uhidbridge PRIVATE
        "-Wl,--exclude-libs,libuhidcore.a"
        "-Wl,-z,max-page-size=16384")
endif()

if(WIFI_HID_BUILD_TOOLS)
    # -----------------------------------------------------------------------
    # Phase 1: standalone /dev/uhid smoke verification tool (no APK needed).
    # -----------------------------------------------------------------------
    add_executable(uhid_smoke_test tools/uhid_smoke_test.c)
    target_link_libraries(uhid_smoke_test PRIVATE uhidcore)
    target_compile_options(uhid_smoke_test PRIVATE -Wall -Wextra -Werror)

    # -----------------------------------------------------------------------
    # Phase 2: standalone native daemon (TCP + protocol + HMAC + dual uhid).
    # -----------------------------------------------------------------------
    add_executable(uhid_daemon tools/uhid_daemon.c)
    target_link_libraries(uhid_daemon PRIVATE uhidcore)
    target_compile_options(uhid_daemon PRIVATE -Wall -Wextra -Werror)

    # -----------------------------------------------------------------------
    # Phase 2: on-device unit tests (crypto vectors, protocol framing/parser).
    # -----------------------------------------------------------------------
    add_executable(uhid_proto_tests tests/uhid_proto_tests.c)
    target_link_libraries(uhid_proto_tests PRIVATE uhidcore)
    target_compile_options(uhid_proto_tests PRIVATE -Wall -Wextra -Werror)
    add_test(NAME uhid_proto_tests COMMAND uhid_proto_tests)

    # -----------------------------------------------------------------------
    # Phase 7: portable ESP controller core (shared with the ESP-IDF firmware
    # in ../esp/src/core) + host-side unit tests and protocol simulator.
    # -----------------------------------------------------------------------
    set(WH_CORE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../esp/src/core)
    set(WH_HOST_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../esp/host)
    add_library(whcore STATIC
        ${WH_CORE_DIR}/wh_crypto.c
        ${WH_CORE_DIR}/wh_proto.c
        ${WH_CORE_DIR}/wh_disc.c
        ${WH_CORE_DIR}/wh_kbd.c
        ${WH_CORE_DIR}/wh_link.c
        ${WH_CORE_DIR}/wh_switch.c
        ${WH_CORE_DIR}/wh_text.c
        ${WH_CORE_DIR}/wh_client.c
        ${WH_CORE_DIR}/wh_ed25519.c
        ${WH_CORE_DIR}/wh_ota.c
    )
    target_include_directories(whcore PUBLIC ${WH_CORE_DIR})
    target_compile_options(whcore PRIVATE -Wall -Wextra -Werror)

    add_executable(wh_core_tests
        ${WH_HOST_DIR}/wh_core_tests.c
        ${WH_HOST_DIR}/wh_host_port.c
    )
    target_link_libraries(wh_core_tests PRIVATE whcore)
    target_compile_options(wh_core_tests PRIVATE -Wall -Wextra -Werror)
    add_test(NAME wh_core_tests COMMAND wh_core_tests)

    add_executable(wh_esp_sim
        ${WH_HOST_DIR}/wh_esp_sim.c
        ${WH_HOST_DIR}/wh_host_port.c
    )
    target_link_libraries(wh_esp_sim PRIVATE whcore)
    target_compile_options(wh_esp_sim PRIVATE -Wall -Wextra -Werror)
endif()
