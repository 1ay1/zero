cmake_minimum_required(VERSION 3.28)
# The oldest macOS a build runs on (must precede project()). Homebrew GCC
# otherwise stamps the build machine's own version in, and a binary from a
# macOS 15 runner refuses to start on 14. 14: the release links Homebrew's
# libstdc++.a, built for the runner's macOS, and CI's oldest runner is 15.
if(NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET AND NOT DEFINED ENV{MACOSX_DEPLOYMENT_TARGET})
    set(CMAKE_OSX_DEPLOYMENT_TARGET 15.0 CACHE STRING "Oldest macOS to run on")
endif()
project(zero VERSION 0.8.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "GNU" OR CMAKE_CXX_COMPILER_VERSION VERSION_LESS 16)
    message(FATAL_ERROR "zero needs GCC >= 16 (C++26 static reflection, -freflection)")
endif()

find_program(ZERO_CCACHE ccache)
if(ZERO_CCACHE)
    set(CMAKE_CXX_COMPILER_LAUNCHER ${ZERO_CCACHE})
endif()
find_program(ZERO_MOLD mold)
if(ZERO_MOLD AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_link_options(-fuse-ld=mold)
endif()

option(ZERO_BUILD_TESTS "Build zero's tests" ${PROJECT_IS_TOP_LEVEL})
option(ZERO_STATIC "Link a fully static binary (the releases: runs on any distro)" OFF)

# A static build is the one that ships (releases, packages): it must run on any CPU of its architecture, so no
# -march=native in maya. (v0.4.2 had it: the build machine's AVX-512 in
# memcpy, SIGILL on CPUs without it.) A local build keeps the tuning.
if(ZERO_STATIC)
    set(MAYA_NATIVE_TUNING OFF CACHE BOOL "" FORCE)
endif()
# macOS has no static libc (libSystem is the one dylib every program links),
# so there "static" means everything else: GCC's libstdc++ and libgcc go
# into the binary instead of pointing at Homebrew's /opt/homebrew/opt/gcc,
# which a Mac without Homebrew GCC doesn't have.
set(ZERO_STATIC_LINK -static)
if(APPLE)
    set(ZERO_STATIC_LINK -static-libstdc++ -static-libgcc)
endif()

# ── dependencies (vendored as submodules) ─────────────────────────────────
set(TOE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(TOE_INSTALL OFF CACHE BOOL "" FORCE)
set(MAYA_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(MAYA_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(MAYA_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory(external/toe EXCLUDE_FROM_ALL SYSTEM)
add_subdirectory(external/maya EXCLUDE_FROM_ALL SYSTEM)

# VIBE (github.com/1ay1/vibe): the config format. A single header; compiled
# once here, as C.
add_library(vibe STATIC external/vibe/vibe.c)
target_include_directories(vibe SYSTEM PUBLIC external/vibe)
set_target_properties(vibe PROPERTIES C_STANDARD 11 POSITION_INDEPENDENT_CODE ON)

# ── zero ──────────────────────────────────────────────────────────────────
# Small translation units on purpose: the maya-heavy UI lives alone in
# ui/*.cpp so editing the server or the protocol never recompiles it.
add_library(zero_core STATIC
    src/sys/pty.cpp
    src/sys/conpty.cpp
    src/sys/paths.cpp
    src/sys/paths_view.cpp
    src/sys/shell_hooks.cpp
    src/sys/session_env.cpp
    src/term/snapshot.cpp
    src/term/pictures.cpp
    src/term/png.cpp
)
target_include_directories(zero_core PUBLIC include)
target_compile_options(zero_core PUBLIC -freflection -Wall -Wextra)

# Windows: Microsoft's current pseudoconsole host, carried in zero.exe
# (src/sys/conpty.cpp). OpenConsole.exe from Microsoft.Windows.Console.ConPTY
# (MIT; what Windows Terminal and WezTerm ship): the inbox conhost swallows a
# program's colour queries (OSC 10/11/4), so a TUI in a tab never learns your
# background. Fetched once at configure, pinned by hash; without it (offline,
# ZERO_CONPTY_VERSION="") the inbox host is used, as before.
if(WIN32)
    set(ZERO_CONPTY_VERSION "1.25.261109001" CACHE STRING "Microsoft.Windows.Console.ConPTY embedded in zero.exe ('' = none)")
    set(ZERO_CONPTY_SHA256 "3D77F535DF848E44225C2A8912AC844FECB23F3057732B639F3034B587496F09" CACHE STRING "SHA-256 of that .nupkg")
    if(ZERO_CONPTY_VERSION)
        set(_cp ${CMAKE_BINARY_DIR}/_deps/conpty-${ZERO_CONPTY_VERSION})
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "ARM64|aarch64")
            set(_arch arm64)
        else()
            set(_arch x64)
        endif()
        set(_host ${_cp}/build/native/runtimes/${_arch}/OpenConsole.exe)
        if(NOT EXISTS ${_host})
            # TLS_VERIFY OFF for intercepting proxies; the hash is the check.
            file(DOWNLOAD https://www.nuget.org/api/v2/package/Microsoft.Windows.Console.ConPTY/${ZERO_CONPTY_VERSION}
                 ${_cp}.zip STATUS _st TLS_VERIFY OFF EXPECTED_HASH SHA256=${ZERO_CONPTY_SHA256})
            list(GET _st 0 _code)
            if(_code EQUAL 0)
                file(ARCHIVE_EXTRACT INPUT ${_cp}.zip DESTINATION ${_cp})
            else()
                message(WARNING "zero: could not fetch ConPTY ${ZERO_CONPTY_VERSION} (${_st}); tabs use the inbox conhost")
            endif()
        endif()
        if(EXISTS ${_host})
            set_source_files_properties(src/sys/conpty.cpp PROPERTIES
                COMPILE_DEFINITIONS "ZERO_CONPTY_VERSION=\"${ZERO_CONPTY_VERSION}\";ZERO_OPENCONSOLE=\"${_host}\""
                OBJECT_DEPENDS ${_host})
        endif()
    endif()
endif()
# zero -> maya -> jaal, strictly: zero's code names maya (its runtime is
# maya::runtime, its view maya::maya); jaal is maya's implementation and
# never zero's dependency. tools/hierarchy.sh keeps it true.
target_link_libraries(zero_core PUBLIC toe::toe maya::runtime)

if(EXISTS ${PROJECT_SOURCE_DIR}/src/main.cpp)
    include(cmake/zero_targets.cmake)
endif()

if(ZERO_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
