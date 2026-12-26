cmake_minimum_required(VERSION 3.20)

project(recompinput)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED True)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

file(GLOB CXX_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp)

# Define the library
add_library(recompinput STATIC
    ${CXX_SOURCES}
)

SET(LUNASVG_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
# add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../lib/lunasvg)
SET(RMLUI_SVG_PLUGIN ON CACHE BOOL "" FORCE)
SET(RMLUI_TESTS_ENABLED OFF CACHE BOOL "" FORCE)
SET(LUNASVG_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(RT64_STATIC TRUE)
set(RT64_SDL_WINDOW_VULKAN TRUE)
add_compile_definitions(HLSL_CPU)

target_include_directories(recompinput PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/../lib/GamepadMotionHelpers
    ${CMAKE_CURRENT_SOURCE_DIR}/../recompui/src
    ${CMAKE_CURRENT_SOURCE_DIR}/../recompui/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../recompui/lib/RmlUi/Include
    ${RECOMP_FRONTEND_N64MODERNRUNTIME_PATH}/librecomp/include
    ${RECOMP_FRONTEND_N64MODERNRUNTIME_PATH}/N64Recomp/include
    ${RECOMP_FRONTEND_N64MODERNRUNTIME_PATH}/ultramodern/include
    ${RECOMP_FRONTEND_N64MODERNRUNTIME_PATH}/thirdparty
    ${RECOMP_FRONTEND_N64MODERNRUNTIME_PATH}/thirdparty/concurrentqueue
)

target_include_directories(recompinput PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include/recompinput"
)

if (WIN32)
    target_include_directories(recompinput PRIVATE ${sdl2_SOURCE_DIR}/include)
elseif (APPLE OR CMAKE_SYSTEM_NAME MATCHES "Linux")
    target_include_directories(recompinput PRIVATE ${SDL2_INCLUDE_DIRS})
elseif (EMSCRIPTEN)
    # Emscripten's port of SDL2.
    target_compile_options(recompinput PRIVATE -sUSE_SDL=2)
    target_include_directories(recompinput PRIVATE ${EMSCRIPTEN_SYSROOT}/include/SDL2)
endif()

target_compile_options(recompinput PRIVATE
    -Wno-unused-parameter
)

if (WIN32)
    add_compile_definitions(NOMINMAX)
endif()

target_link_libraries(recompinput PUBLIC)

# A game that turns single-player mode off (set_single_player_mode(false)) plays as single-player mode does, every
# controller and the keyboard as player 1, until players are assigned (src/players.cpp, is_single_player_mode), and an
# assigned player then reads only their own device (src/profiles.cpp, get_n64_input). The first keyboard player's Reset
# to defaults gives them the default keys, and the controls page shows the keyboard's keys of a player 1 on a controller
# who still has it (src/profiles.cpp, reset_profile_bindings and controller_player_has_keyboard). A game that asks for
# two or more players (set_player_count_range) has them assigned first, in Assign Players, as upstream's does.
option(RECOMPINPUT_SINGLE_PLAYER_UNTIL_ASSIGNED "A multiplayer game plays as single-player mode until players are assigned; then the keyboard plays only its player, or player 1 while nobody has it (always on with Emscripten)" OFF)
if (RECOMPINPUT_SINGLE_PLAYER_UNTIL_ASSIGNED OR EMSCRIPTEN)
    target_compile_definitions(recompinput PRIVATE RECOMPINPUT_SINGLE_PLAYER_UNTIL_ASSIGNED=1)
endif()

# And with this one each controller plays a port of its own until then, in the order they were connected, and the
# keyboard port 1 (src/input_state.cpp, controller_for_port): up to four people play with no setup. It turns the option
# above on too. Off with Emscripten as well: a game of several players turns it on (set(RECOMPINPUT_PADS_IN_ORDER ON
# CACHE BOOL "" FORCE) before add_subdirectory) and tells the game which ports have a pad to match
# (get_detected_controller_count, in its get_connected_device_info).
option(RECOMPINPUT_PADS_IN_ORDER "A multiplayer game plays each controller as a port of its own, in the order they were connected, and the keyboard as port 1, until players are assigned" OFF)
if (RECOMPINPUT_PADS_IN_ORDER)
    target_compile_definitions(recompinput PRIVATE RECOMPINPUT_SINGLE_PLAYER_UNTIL_ASSIGNED=1 RECOMPINPUT_PADS_IN_ORDER=1)
endif()

# A controller pulled out and plugged in again goes back to the player who had it (src/players.cpp,
# reconnect_player_controller), where upstream's player kept the controller that went and had no input until players
# were assigned again. On with Emscripten and with RECOMPINPUT_PADS_IN_ORDER.
option(RECOMPINPUT_RECONNECT_PLAYERS "A controller plugged in again goes back to the player who had it (always on with Emscripten and RECOMPINPUT_PADS_IN_ORDER)" OFF)
if (RECOMPINPUT_RECONNECT_PLAYERS OR RECOMPINPUT_PADS_IN_ORDER OR EMSCRIPTEN)
    target_compile_definitions(recompinput PRIVATE RECOMPINPUT_RECONNECT_PLAYERS=1)
endif()

# A Fast-Forward input to hold, listed after the N64's on the controls page and saved with them. It starts unbound: a
# game gives it its defaults (set_default_mapping_for_controller and _keyboard) before the profiles load, reads it with
# profiles::is_input_held, and runs itself faster while it is held. A file saved before the input existed gives it the
# defaults. PUBLIC, because it adds to the GameInput enum the headers declare, and recompui's too, which includes those
# headers without linking this library: without it the controls page didn't list the input.
option(RECOMPINPUT_FAST_FORWARD "A Fast-Forward input the player binds and the game reads (profiles::is_input_held)" OFF)
if (RECOMPINPUT_FAST_FORWARD)
    target_compile_definitions(recompinput PUBLIC RECOMPINPUT_FAST_FORWARD=1)
    target_compile_definitions(recompui PUBLIC RECOMPINPUT_FAST_FORWARD=1)
endif()

# Rewind, Save State and Load State inputs, for a game that can go back to where it was. As RECOMPINPUT_FAST_FORWARD's:
# after the N64's, unbound until the game gives them defaults, read with profiles::is_input_held, and PUBLIC.
option(RECOMPINPUT_REWIND "Rewind, Save State and Load State inputs the player binds and the game reads (profiles::is_input_held)" OFF)
if (RECOMPINPUT_REWIND)
    target_compile_definitions(recompinput PUBLIC RECOMPINPUT_REWIND=1)
    target_compile_definitions(recompui PUBLIC RECOMPINPUT_REWIND=1)
endif()
