add_executable(zero_tests
    test_main.cpp
    wire_test.cpp
    cli_test.cpp
    snapshot_test.cpp
    keys_test.cpp
    outer_test.cpp
    ui_test.cpp
    config_test.cpp
    theme_test.cpp
    png_test.cpp
    pictures_test.cpp
    handoff_test.cpp
    sys_test.cpp
    ${PROJECT_SOURCE_DIR}/src/server/handoff.cpp
    ${PROJECT_SOURCE_DIR}/src/client/keys.cpp
    ${PROJECT_SOURCE_DIR}/src/client/outer.cpp
    ${PROJECT_SOURCE_DIR}/src/client/settings.cpp
)
target_link_libraries(zero_tests PRIVATE zero_core zero_ui vibe)
# maya ships LTO bytecode; mold only reads it through GCC's plugin when the
# first object it pulls is bytecode too, which a test that reaches maya only
# through zero_ui isn't. The GNU linker always loads the plugin.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(zero_tests PRIVATE -fuse-ld=bfd)
endif()
add_test(NAME zero_tests COMMAND zero_tests)
set_tests_properties(zero_tests PROPERTIES TIMEOUT 60)

# the server's program, headless (Server::update): what a client can send that
# a terminal never would, and frames a terminal has no rows for
add_executable(zero_server_tests test_main.cpp server_test.cpp shared_test.cpp)
target_link_libraries(zero_server_tests PRIVATE zero_server zero_ui)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(zero_server_tests PRIVATE -fuse-ld=bfd)
endif()
add_test(NAME zero_server_tests COMMAND zero_server_tests)
set_tests_properties(zero_server_tests PROPERTIES TIMEOUT 60)

# the hot path, alone, for MB/s and profiling (not a test)
add_executable(zero_bench_path bench_path.cpp)
target_link_libraries(zero_bench_path PRIVATE zero_client)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(zero_bench_path PRIVATE -fuse-ld=bfd)
endif()

# zero doesn't slow down: every server operation timed with 1 tab and with
# 200 full ones, fresh and after a long run (the real Server, headless)
add_executable(zero_scale scale_test.cpp)
target_link_libraries(zero_scale PRIVATE zero_server zero_ui)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(zero_scale PRIVATE -fuse-ld=bfd)
endif()
add_test(NAME zero_scale COMMAND zero_scale)
# (alone: it measures microseconds, which mean nothing while e2e loads every core)
set_tests_properties(zero_scale PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)

# the end-to-end suite: the real zero in ptys (it finds its test servers in
# /proc on Linux, through libproc on macOS)
if(TARGET zero AND CMAKE_SYSTEM_NAME MATCHES "Linux|Darwin")
    add_executable(zero_e2e e2e.cpp)
    # (one enormous function that mostly waits: optimising it is minutes of
    # compile for nothing -- what's measured and sanitized is zero itself)
    set_source_files_properties(e2e.cpp PROPERTIES COMPILE_OPTIONS "-O0;-fno-sanitize=undefined")
    target_link_libraries(zero_e2e PRIVATE zero_core)
    target_compile_definitions(zero_e2e PRIVATE ZERO_BIN="$<TARGET_FILE:zero>")
    add_dependencies(zero_e2e zero)
    add_test(NAME zero_e2e COMMAND zero_e2e)
    set_tests_properties(zero_e2e PROPERTIES TIMEOUT 300)
endif()

# the real zero in a pseudo-console, end to end, on every OS (maya's pty:
# ConPTY on Windows): keys in, the shell's answer out, detach.
if(TARGET zero)
    add_executable(zero_smoke ${PROJECT_SOURCE_DIR}/tools/win_smoke.cpp)
    target_link_libraries(zero_smoke PRIVATE zero_core)
    add_dependencies(zero_smoke zero)
    add_test(NAME zero_smoke COMMAND zero_smoke $<TARGET_FILE:zero>
             WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/smoke" "${CMAKE_CURRENT_BINARY_DIR}/smoke/home" "${CMAKE_CURRENT_BINARY_DIR}/smoke/config" "${CMAKE_CURRENT_BINARY_DIR}/smoke/appdata")
    # Keep the smoke independent of the shell/configuration of whoever runs CTest.
    set_tests_properties(zero_smoke PROPERTIES TIMEOUT 60
        ENVIRONMENT "HOME=${CMAKE_CURRENT_BINARY_DIR}/smoke/home;XDG_CONFIG_HOME=${CMAKE_CURRENT_BINARY_DIR}/smoke/config;APPDATA=${CMAKE_CURRENT_BINARY_DIR}/smoke/appdata;SHELL=/bin/sh;ZERO_SMOKE_SHELL=/bin/sh;TERM=xterm-256color;ZERO_NO_TOUR=1;ZERO_SOCKET=${CMAKE_CURRENT_BINARY_DIR}/smoke/s.sock;ZERO_STATE=;ZERO_WINDOW=;ZERO_NESTED=")
    add_executable(zero_handoff_probe ${PROJECT_SOURCE_DIR}/tools/handoff_probe.cpp)
    target_link_libraries(zero_handoff_probe PRIVATE zero_core)
endif()

# a still of the real zero, scrollback included, as HTML (tools/zero_shot.cpp): not a test
if(TARGET zero AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(zero_shot ${PROJECT_SOURCE_DIR}/tools/zero_shot.cpp)
    target_link_libraries(zero_shot PRIVATE toe::toe util)
    # recordings of the real zero as maya cell frames (site demos, README gifs)
    add_executable(zero_cast ${PROJECT_SOURCE_DIR}/tools/zero_cast.cpp)
    target_link_libraries(zero_cast PRIVATE toe::toe maya::maya util)
    target_link_options(zero_cast PRIVATE -fuse-ld=bfd)  # (maya's LTO bytecode: see above)
endif()
