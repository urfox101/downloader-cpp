cmake_minimum_required(VERSION 3.20)
project(downloader-cpp VERSION 0.11.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(DOWNLOADER_BUILD_TESTS "Build unit and integration tests" ON)

add_library(dlcore STATIC
    src/core/util.cpp
    src/core/checksum.cpp
    src/core/task.cpp
    src/core/limiter.cpp
    src/core/json.cpp
    src/core/http_client.cpp
    src/core/segments.cpp
    src/core/engine.cpp
    src/core/settings.cpp
    src/core/manager.cpp
    src/core/ipc.cpp
    src/core/remote.cpp
    src/core/modules.cpp
    src/core/modules_process.cpp
    src/protocols/protocols.cpp
    src/protocols/sites.cpp
    src/protocols/torrent.cpp
)

target_include_directories(dlcore PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_features(dlcore PUBLIC cxx_std_20)

if(MSVC)
    target_compile_options(dlcore PRIVATE /W4)
else()
    target_compile_options(dlcore PRIVATE -Wall -Wextra -Wpedantic)
endif()

find_package(Threads REQUIRED)
target_link_libraries(dlcore PUBLIC Threads::Threads)

if(WIN32)
    target_compile_definitions(dlcore PUBLIC
        UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00)
    target_link_libraries(dlcore PUBLIC winhttp ws2_32 advapi32 shell32 bcrypt)
else()
    find_package(OpenSSL REQUIRED)
    target_link_libraries(dlcore PUBLIC OpenSSL::SSL OpenSSL::Crypto)
endif()

# CLI: dlx
add_executable(dlx src/cli/dlx.cpp)
target_link_libraries(dlx PRIVATE dlcore)
if(NOT MSVC)
    target_compile_options(dlx PRIVATE -Wall -Wextra -Wpedantic)
endif()

# CLI: dlxctl
add_executable(dlxctl src/cli/dlxctl.cpp)
target_link_libraries(dlxctl PRIVATE dlcore)
if(NOT MSVC)
    target_compile_options(dlxctl PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Browser Native Messaging Host: downloader-host
add_executable(downloader-host src/cli/host.cpp)
target_link_libraries(downloader-host PRIVATE dlcore)
if(NOT MSVC)
    target_compile_options(downloader-host PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Native Win32 GUI: downloader-gui (Windows only)
if(WIN32)
    enable_language(RC)
    add_executable(downloader-gui WIN32
        src/gui/main_win32.cpp
        src/gui/svg_parser.cpp
        src/gui/svg_icons.cpp
        src/gui/add_dialog.cpp
        src/gui/settings_dialog.cpp
        src/gui/task_dialog.cpp
        src/gui/compact_window.cpp
        src/gui/about_dialog.cpp
        src/gui/rounded.cpp
        src/gui/app.rc
    )
    # MinGW's resource compiler does not track files embedded by app.rc.
    file(GLOB downloader_svg_icons CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/icons/*.svg")
    set_property(SOURCE src/gui/app.rc APPEND PROPERTY OBJECT_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/gui/app.manifest"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/gui/resource_ids.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/installer/downloader.ico"
        ${downloader_svg_icons}
    )
    target_link_libraries(downloader-gui PRIVATE
        dlcore comctl32 shell32 ole32 uuid gdi32 gdiplus user32 advapi32 comdlg32 dwmapi uxtheme)
    if(NOT MSVC)
        target_compile_options(downloader-gui PRIVATE -Wall -Wextra -Wpedantic)
        target_link_options(downloader-gui PRIVATE -municode)
    endif()
    if(MSVC)
        # app.rc embeds the application manifest.
        target_link_options(downloader-gui PRIVATE /MANIFEST:NO)
    elseif(MINGW AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        # Some MinGW distributions inject a second manifest through driver specs.
        execute_process(COMMAND "${CMAKE_CXX_COMPILER}" -dumpspecs
            OUTPUT_VARIABLE mingw_specs OUTPUT_STRIP_TRAILING_WHITESPACE)
        string(REGEX MATCH "\\*endfile:\n([^\n]+)" mingw_endfile "${mingw_specs}")
        set(mingw_endfile_spec "${CMAKE_MATCH_1}")
        set(mingw_manifest_spec "%{!shared:%:if-exists(default-manifest.o%s)}")
        string(FIND "${mingw_endfile_spec}" "${mingw_manifest_spec}" mingw_manifest_offset)
        if(NOT mingw_manifest_offset EQUAL -1)
            string(REPLACE "${mingw_manifest_spec}" "" mingw_endfile_spec "${mingw_endfile_spec}")
            set(gui_specs "${CMAKE_CURRENT_BINARY_DIR}/downloader-gui.specs")
            file(CONFIGURE OUTPUT "${gui_specs}" CONTENT "*endfile:\n@mingw_endfile_spec@\n\n" @ONLY)
            target_link_options(downloader-gui PRIVATE "-specs=${gui_specs}")
            set_property(TARGET downloader-gui APPEND PROPERTY LINK_DEPENDS "${gui_specs}")
        endif()
    endif()
endif()

if(DOWNLOADER_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
    enable_testing()

    add_executable(test_core tests/unit/test_core.cpp)
    target_link_libraries(test_core PRIVATE dlcore)
    if(NOT MSVC)
        target_compile_options(test_core PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME unit_core COMMAND test_core)

    add_executable(test_remote tests/unit/test_remote.cpp)
    target_link_libraries(test_remote PRIVATE dlcore)
    if(NOT MSVC)
        target_compile_options(test_remote PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME unit_remote COMMAND test_remote)
    set_tests_properties(unit_remote PROPERTIES TIMEOUT 60)

    add_executable(test_properties tests/unit/test_properties.cpp)
    target_link_libraries(test_properties PRIVATE dlcore)
    if(NOT MSVC)
        target_compile_options(test_properties PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME unit_properties COMMAND test_properties)
    set_tests_properties(unit_properties PROPERTIES TIMEOUT 300)

    add_executable(test_properties_system tests/unit/test_properties_system.cpp)
    target_link_libraries(test_properties_system PRIVATE dlcore)
    if(NOT MSVC)
        target_compile_options(test_properties_system PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME unit_properties_system COMMAND test_properties_system)
    set_tests_properties(unit_properties_system PROPERTIES TIMEOUT 300)

    add_executable(test_properties_engine tests/unit/test_properties_engine.cpp)
    target_link_libraries(test_properties_engine PRIVATE dlcore)
    if(NOT MSVC)
        target_compile_options(test_properties_engine PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME unit_properties_engine COMMAND test_properties_engine)
    set_tests_properties(unit_properties_engine PROPERTIES TIMEOUT 300)

    # Development-only example module (never packaged); also the fake module in unit_modules.
    add_executable(dlx-module-example modules/examples/example-resolver/dlx_module_example.cpp)
    target_link_libraries(dlx-module-example PRIVATE dlcore)
    if(NOT MSVC)
        target_compile_options(dlx-module-example PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_executable(test_modules tests/unit/test_modules.cpp)
    target_link_libraries(test_modules PRIVATE dlcore)
    if(NOT MSVC)
        target_compile_options(test_modules PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_dependencies(test_modules dlx-module-example)
    add_test(NAME unit_modules COMMAND test_modules $<TARGET_FILE:dlx-module-example> $<TARGET_FILE:dlx>)
    set_tests_properties(unit_modules PROPERTIES TIMEOUT 120)

    add_executable(test_svg_parser
        tests/unit/test_svg_parser.cpp
        src/gui/svg_parser.cpp
    )
    target_include_directories(test_svg_parser PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui
    )
    target_compile_features(test_svg_parser PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(test_svg_parser PRIVATE /W4)
    else()
        target_compile_options(test_svg_parser PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME unit_svg_parser
        COMMAND test_svg_parser "${CMAKE_CURRENT_SOURCE_DIR}/assets/icons")

    if(WIN32)
        find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
        add_test(NAME integration_download_e2e
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/test_download_win.py"
                $<TARGET_FILE:dlx> $<TARGET_FILE:dlxctl>)
    else()
        add_executable(test_download_e2e tests/integration/test_download_e2e.cpp)
        target_link_libraries(test_download_e2e PRIVATE dlcore)
        target_compile_options(test_download_e2e PRIVATE -Wall -Wextra -Wpedantic)
        add_test(NAME integration_download_e2e COMMAND test_download_e2e $<TARGET_FILE:dlx> $<TARGET_FILE:dlxctl>)
    endif()
    set_tests_properties(integration_download_e2e PROPERTIES TIMEOUT 90)

    if(NOT WIN32)
        find_package(Python3 3.9 QUIET COMPONENTS Interpreter)
    endif()
    set(openssl_tool_hints "")
    if(WIN32)
        find_package(Git QUIET)
        if(Git_FOUND)
            get_filename_component(git_executable_dir "${GIT_EXECUTABLE}" DIRECTORY)
            list(APPEND openssl_tool_hints "${git_executable_dir}/../usr/bin")
        endif()
    endif()
    find_program(DOWNLOADER_OPENSSL_TOOL NAMES openssl HINTS ${openssl_tool_hints})
    if(Python3_Interpreter_FOUND AND DOWNLOADER_OPENSSL_TOOL)
        add_test(NAME integration_tls_verification
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/test_tls_verification.py"
                $<TARGET_FILE:dlx> "${DOWNLOADER_OPENSSL_TOOL}")
        set_tests_properties(integration_tls_verification PROPERTIES TIMEOUT 45)
    else()
        message(WARNING "TLS verification test requires Python 3.9+ and the openssl command")
    endif()
endif()
