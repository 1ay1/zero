# zero's own targets, split so the expensive maya UI is one TU that rarely
# changes, and server/client logic each recompile alone.

add_library(zero_ui STATIC src/ui/overlay.cpp src/ui/inline.cpp src/ui/view.cpp src/ui/theme.cpp)
target_link_libraries(zero_ui PUBLIC zero_core maya::maya)

add_library(zero_server STATIC src/server/program.cpp src/server/host.cpp src/server/handoff.cpp src/server/parse.cpp)
target_link_libraries(zero_server PUBLIC zero_core)

add_library(zero_client STATIC
    src/client/keys.cpp
    src/client/settings.cpp
    src/client/hosts.cpp
    src/client/outer.cpp
    src/client/program.cpp
    src/client/client.cpp
    src/client/oneshot.cpp
    src/client/reference.cpp
)
target_link_libraries(zero_client PUBLIC zero_core zero_ui vibe)

add_executable(zero src/main.cpp src/remote.cpp)
target_compile_definitions(zero PRIVATE ZERO_VERSION="${PROJECT_VERSION}")
target_link_libraries(zero PRIVATE zero_server zero_client maya::app)
if(ZERO_STATIC)
    target_link_options(zero PRIVATE -static)
endif()
install(TARGETS zero RUNTIME DESTINATION bin)
