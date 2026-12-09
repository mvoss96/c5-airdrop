# PC program for the C5 AirDrop stick.
# Windows: configure with the vcpkg toolchain file so OpenSSL comes from pc/vcpkg.json.
# Linux: plain CMake with the distribution's OpenSSL; only the shared core and its tests
# are built there (the Linux program is postponed).
cmake_minimum_required(VERSION 3.22)
project(c5_airdrop_pc CXX)

file(STRINGS VERSION C5PC_VERSION LIMIT_COUNT 1)
# Configure again when the version changes, so the program reports the new one.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS VERSION)
enable_testing()

set(FW ${CMAKE_CURRENT_SOURCE_DIR}/../firmware)

# Warnings for our own code; MSVC also needs UTF-8 sources and a lean windows.h.
function(c5_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
        target_compile_definitions(${target} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra)
    endif()
endfunction()

# The firmware's decision code as C++17. The PC uses its link_* part; its unit tests run
# here too. Its rules (no exceptions, no RTTI) are enforced by the firmware's own build.
file(GLOB FW_CORE_SOURCES ${FW}/core/*.cpp)
add_library(c5_fw_core STATIC ${FW_CORE_SOURCES})
target_include_directories(c5_fw_core PUBLIC ${FW}/core)
set_target_properties(c5_fw_core PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
c5_warnings(c5_fw_core)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    # GCC 13 at -O2 reports writes past the end of std::array in link_msg.cpp's
    # Reader::arr, a range-for over the array itself; a false positive.
    target_compile_options(c5_fw_core PRIVATE -Wno-stringop-overflow)
endif()

file(GLOB FW_TESTS ${FW}/tests/unit/test_*.cpp)
foreach(test_src ${FW_TESTS})
    get_filename_component(name ${test_src} NAME_WE)
    add_executable(fw_${name} ${test_src})
    target_include_directories(fw_${name} PRIVATE ${FW}/tests/unit)
    target_link_libraries(fw_${name} PRIVATE c5_fw_core)
    set_target_properties(fw_${name} PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
    if(MSVC)
        target_compile_definitions(fw_${name} PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    add_test(NAME fw_${name} COMMAND fw_${name} ${FW}/tests/reference)
endforeach()

# Everything below is PC code: C++20 with exceptions (plan, "C++ rules").
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(ZLIB REQUIRED)
if(WIN32)
    set(SERIAL_SOURCE core/serial_win.cpp)
else()
    set(SERIAL_SOURCE core/serial_posix.cpp)
endif()
add_library(c5_core STATIC
    core/version.cpp
    core/link.cpp
    ${SERIAL_SOURCE}
    core/paths.cpp
    core/plist.cpp
    core/http.cpp
    core/upload.cpp
    core/tls.cpp
    core/receiver.cpp
    core/sender.cpp
    core/settings.cpp
    core/firmware.cpp
    core/flasher.cpp)
target_include_directories(c5_core PUBLIC core)
# The firmware package used when the program runs from a build folder.
target_compile_definitions(c5_core PRIVATE C5PC_VERSION="${C5PC_VERSION}"
                           C5PC_DEV_FIRMWARE="${FW}/out/firmware.tgz")
target_link_libraries(c5_core PUBLIC c5_fw_core Threads::Threads OpenSSL::SSL OpenSSL::Crypto
                      ZLIB::ZLIB)
if(WIN32)
    target_link_libraries(c5_core PUBLIC setupapi cfgmgr32 shell32 ole32)
endif()
c5_warnings(c5_core)

foreach(name plist http upload settings)
    add_executable(pc_test_${name} tests/test_${name}.cpp)
    target_include_directories(pc_test_${name} PRIVATE ${FW}/tests/unit)
    target_link_libraries(pc_test_${name} PRIVATE c5_core)
    c5_warnings(pc_test_${name})
    add_test(NAME pc_test_${name} COMMAND pc_test_${name})
endforeach()
set_tests_properties(pc_test_plist PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# Protocol scenarios against a stick with the test build (P1).
add_executable(linkcheck tools/linkcheck.cpp)
target_link_libraries(linkcheck PRIVATE c5_core)
c5_warnings(linkcheck)

# Receiving (P2) and sending (P6) on the command line.
add_executable(c5receive tools/c5receive.cpp)
target_link_libraries(c5receive PRIVATE c5_core)
c5_warnings(c5receive)
add_executable(c5send tools/c5send.cpp)
target_link_libraries(c5send PRIVATE c5_core)
c5_warnings(c5send)
# Writing the firmware package through the ROM loader (P7).
add_executable(c5flash tools/c5flash.cpp)
target_link_libraries(c5flash PRIVATE c5_core)
c5_warnings(c5flash)

if(WIN32)
    # Velopack (installer and updates): the C/C++ SDK from its GitHub release, checked by hash.
    include(FetchContent)
    FetchContent_Declare(velopack
        URL https://github.com/velopack/velopack/releases/download/1.2.161/velopack_libc_1.2.161.zip
        URL_HASH SHA256=31de8f2cf05a47bd5328a9f98b0c41aec1582156f6075f1058b26941f7f17c20
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_MakeAvailable(velopack)
    add_library(velopack SHARED IMPORTED)
    set_target_properties(velopack PROPERTIES
        IMPORTED_LOCATION ${velopack_SOURCE_DIR}/lib/velopack_libc_win_x64_msvc.dll
        IMPORTED_IMPLIB ${velopack_SOURCE_DIR}/lib/velopack_libc_win_x64_msvc.dll.lib
        INTERFACE_INCLUDE_DIRECTORIES ${velopack_SOURCE_DIR}/include)

    # Status icon and notifications; C++/WinRT comes with the Windows SDK.
    enable_language(RC)
    # The version for app.rc's version resource, as numbers and as "0.6.0" (a dev
    # build's "-dev.N" only in the text).
    string(REGEX MATCH "^[0-9]+\\.[0-9]+\\.[0-9]+" C5PC_VERSION_NUM "${C5PC_VERSION}")
    string(REPLACE "." ";" C5PC_VERSION_PARTS "${C5PC_VERSION_NUM}")
    list(GET C5PC_VERSION_PARTS 0 C5PC_V1)
    list(GET C5PC_VERSION_PARTS 1 C5PC_V2)
    list(GET C5PC_VERSION_PARTS 2 C5PC_V3)
    set_source_files_properties(windows/app.rc PROPERTIES COMPILE_DEFINITIONS
        "C5PC_V1=${C5PC_V1};C5PC_V2=${C5PC_V2};C5PC_V3=${C5PC_V3};C5PC_VERSION_DOTTED=${C5PC_VERSION}")
    # The program's texts: lang.cpp and the translations in lang/*.json, compiled in.
    file(GLOB LANG_FILES ${CMAKE_CURRENT_SOURCE_DIR}/lang/*.json)
    set(LANG_TABLES ${CMAKE_CURRENT_BINARY_DIR}/lang_tables.cpp)
    add_custom_command(OUTPUT ${LANG_TABLES}
        COMMAND ${CMAKE_COMMAND} -DOUT=${LANG_TABLES} -P ${CMAKE_CURRENT_SOURCE_DIR}/lang/embed.cmake
                ${LANG_FILES}
        DEPENDS ${LANG_FILES} ${CMAKE_CURRENT_SOURCE_DIR}/lang/embed.cmake)
    # Configure again when a language file is added.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/lang)
    add_library(c5_lang STATIC windows/lang.cpp ${LANG_TABLES})
    target_include_directories(c5_lang PUBLIC windows)
    c5_warnings(c5_lang)
    add_executable(c5airdrop WIN32 windows/main.cpp windows/toast.cpp windows/update.cpp
                   windows/firmware_fetch.cpp windows/settings_window.cpp windows/send_window.cpp
                   windows/ui.cpp windows/app.rc windows/app.manifest)
    target_link_libraries(c5airdrop PRIVATE c5_core c5_lang windowsapp user32 propsys comctl32 gdiplus
                          msimg32 dwmapi velopack winhttp bcrypt)
    c5_warnings(c5airdrop)
    # The import library names the DLL velopack_libc.dll.
    add_custom_command(TARGET c5airdrop POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${velopack_SOURCE_DIR}/lib/velopack_libc_win_x64_msvc.dll
                $<TARGET_FILE_DIR:c5airdrop>/velopack_libc.dll)
    # Shows the settings window with sample values.
    add_executable(settingscheck WIN32 tools/settingscheck.cpp windows/settings_window.cpp windows/ui.cpp
                   windows/app.rc windows/app.manifest)
    target_include_directories(settingscheck PRIVATE windows)
    target_link_libraries(settingscheck PRIVATE c5_core c5_lang windowsapp comctl32 gdiplus msimg32 dwmapi)
    target_link_options(settingscheck PRIVATE /ENTRY:wmainCRTStartup)
    c5_warnings(settingscheck)
    # Shows the program's window with made-up devices and transfers.
    add_executable(sendcheck WIN32 tools/sendcheck.cpp windows/send_window.cpp windows/settings_window.cpp
                   windows/ui.cpp windows/app.rc windows/app.manifest)
    target_include_directories(sendcheck PRIVATE windows)
    target_link_libraries(sendcheck PRIVATE c5_core c5_lang windowsapp comctl32 gdiplus msimg32 dwmapi)
    target_link_options(sendcheck PRIVATE /ENTRY:wmainCRTStartup)
    c5_warnings(sendcheck)
    # Shows the notifications without an Apple device.
    add_executable(toastcheck tools/toastcheck.cpp windows/toast.cpp)
    target_include_directories(toastcheck PRIVATE windows)
    target_link_libraries(toastcheck PRIVATE c5_core c5_lang windowsapp propsys)
    c5_warnings(toastcheck)
endif()
