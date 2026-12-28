# zero's own targets, split so the expensive maya UI is one TU that rarely
# changes, and server/client logic each recompile alone.

add_library(zero_ui STATIC src/ui/overlay.cpp src/ui/inline.cpp src/ui/bar.cpp src/ui/panel.cpp src/ui/panel_pages.cpp
                           src/ui/history.cpp src/ui/theme.cpp)
target_link_libraries(zero_ui PUBLIC zero_core maya::maya)

add_library(zero_server STATIC src/server/program.cpp src/server/host.cpp src/server/handoff.cpp)
target_link_libraries(zero_server PUBLIC zero_core)

add_library(zero_client STATIC
    src/client/keys.cpp
    src/client/settings.cpp
    src/client/outer.cpp
    src/client/program.cpp
    src/client/program_state.cpp
    src/client/program_panel.cpp
    src/client/program_mouse.cpp
    src/client/program_input.cpp
    src/client/program_clip.cpp
    src/client/client.cpp
    src/client/oneshot.cpp
    src/client/reference.cpp
)
target_link_libraries(zero_client PUBLIC zero_core zero_ui vibe)

add_executable(zero src/main.cpp)
target_compile_definitions(zero PRIVATE ZERO_VERSION="${PROJECT_VERSION}")
target_link_libraries(zero PRIVATE zero_server zero_client maya::app)
if(ZERO_STATIC)
    target_link_options(zero PRIVATE ${ZERO_STATIC_LINK})
endif()
# An executable exports nothing anyone needs (dyld finds main through
# LC_MAIN). Left to itself, a static libstdc++ exports its ~5,700 weak
# definitions, and dyld checks each against the system's shared cache on
# every start: 17 ms for `zero version` instead of 4, for the client, the
# server and every one-shot command alike.
if(APPLE)
    target_link_options(zero PRIVATE -Wl,-exported_symbols_list,/dev/null)
endif()
install(TARGETS zero RUNTIME DESTINATION bin)
