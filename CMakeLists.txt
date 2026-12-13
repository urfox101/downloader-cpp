cmake_minimum_required(VERSION 3.20)
project(downloader-cpp VERSION 0.12.1 LANGUAGES CXX)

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
    src/protocols/mp4mux.cpp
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

# An executable that links dlcore and gets the project's warning flags.
function(add_dlcore_executable target)
    add_executable(${target} ${ARGN})
    target_link_libraries(${target} PRIVATE dlcore)
    if(NOT MSVC)
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

# CLI: dlx
add_dlcore_executable(dlx src/cli/dlx.cpp)

# CLI: dlxctl
add_dlcore_executable(dlxctl
    src/cli/dlxctl/main.cpp
    src/cli/dlxctl/output.cpp
    src/cli/dlxctl/commands.cpp
    src/cli/dlxctl/help.cpp
    src/cli/dlxctl/schema.cpp
    src/cli/dlxctl/args.cpp
    src/cli/dlxctl/remote_api.cpp
    src/cli/dlxctl/queue.cpp
    src/cli/dlxctl/serve.cpp
    src/cli/dlxctl/doctor.cpp
    src/cli/dlxctl/modules.cpp
    src/cli/dlxctl/tools.cpp
)

# Browser Native Messaging Host: downloader-host
add_dlcore_executable(downloader-host src/cli/host.cpp)

# Native Win32 GUI: downloader-gui (Windows only)
if(WIN32)
    enable_language(RC)
    add_executable(downloader-gui WIN32
        src/gui/main_win32.cpp
        src/gui/main_window.cpp
        src/gui/main_window_actions.cpp
        src/gui/main_window_details.cpp
        src/gui/main_window_layout.cpp
        src/gui/main_window_list.cpp
        src/gui/main_window_sidebar.cpp
        src/gui/main_window_toolbar.cpp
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

    add_dlcore_executable(test_core tests/unit/test_core.cpp)
    add_test(NAME unit_core COMMAND test_core)

    add_dlcore_executable(test_remote tests/unit/test_remote.cpp)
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

    # Invariant and historical-regression properties.
    foreach(property IN ITEMS state numeric)
        add_dlcore_executable(test_${property}_properties tests/properties/test_${property}_properties.cpp)
        add_test(NAME property_${property} COMMAND test_${property}_properties)
        set_tests_properties(property_${property} PROPERTIES TIMEOUT 90)
    endforeach()
    add_dlcore_executable(test_engine_history tests/properties/test_engine_history.cpp)
    add_test(NAME property_engine_history COMMAND test_engine_history)
    set_tests_properties(property_engine_history PROPERTIES TIMEOUT 90)

    # Development-only example module (never packaged); also the fake module in unit_modules.
    add_dlcore_executable(dlx-module-example modules/examples/example-resolver/dlx_module_example.cpp)

    add_dlcore_executable(test_modules tests/unit/test_modules.cpp)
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
        add_test(NAME integration_unicode_args
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/test_unicode_args_win.py"
                $<TARGET_FILE:dlx> $<TARGET_FILE:dlxctl>)
        set_tests_properties(integration_unicode_args PROPERTIES TIMEOUT 90)
    else()
        add_dlcore_executable(test_download_e2e tests/integration/test_download_e2e.cpp)
        add_test(NAME integration_download_e2e COMMAND test_download_e2e $<TARGET_FILE:dlx> $<TARGET_FILE:dlxctl>)
    endif()
    set_tests_properties(integration_download_e2e PROPERTIES TIMEOUT 90)

    if(NOT WIN32)
        find_package(Python3 3.9 QUIET COMPONENTS Interpreter)
    endif()
    if(Python3_Interpreter_FOUND)
        set(history_script "${CMAKE_CURRENT_SOURCE_DIR}/tests/properties/test_history.py")
        add_test(NAME property_cli_history COMMAND "${Python3_EXECUTABLE}" "${history_script}"
            cli "${CMAKE_CURRENT_SOURCE_DIR}" $<TARGET_FILE:dlxctl>)
        if(WIN32)
            add_test(NAME property_window_title COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/properties/test_window_title.py" $<TARGET_FILE:downloader-gui>)
            set_tests_properties(property_window_title PROPERTIES TIMEOUT 90)
            add_test(NAME property_list_selection COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/properties/test_list_selection.py" $<TARGET_FILE:downloader-gui>)
            set_tests_properties(property_list_selection PROPERTIES TIMEOUT 90)
            find_program(DOWNLOADER_ISCC NAMES ISCC
                HINTS "$ENV{LOCALAPPDATA}/Programs/Inno Setup 6"
                      "$ENV{ProgramFiles\(x86\)}/Inno Setup 6" "$ENV{ProgramFiles}/Inno Setup 6")
            if(DOWNLOADER_ISCC)
                add_test(NAME property_installer_history COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/properties/test_installer_history.py"
                    "${CMAKE_CURRENT_SOURCE_DIR}/installer/downloader-cpp.iss" "${DOWNLOADER_ISCC}")
                set_tests_properties(property_installer_history PROPERTIES TIMEOUT 150)
            else()
                message(STATUS "Installer history properties require Inno Setup 6 (DOWNLOADER_ISCC)")
            endif()
            if(CMAKE_GENERATOR STREQUAL "Ninja")
                add_test(NAME property_embedded_resources COMMAND "${Python3_EXECUTABLE}" "${history_script}"
                    resources "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_MAKE_PROGRAM}" "${CMAKE_CURRENT_BINARY_DIR}")
            endif()
        endif()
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
