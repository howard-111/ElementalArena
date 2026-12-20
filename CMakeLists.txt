cmake_minimum_required(VERSION 3.16)

project(ElementalArena LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

enable_testing()

include(FetchContent)

FetchContent_Declare(
    json
    URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
)

FetchContent_MakeAvailable(json)

add_library(arena_common common/src/Framing.cpp common/src/Protocol.cpp)
target_include_directories(arena_common PUBLIC common/include)
target_link_libraries(arena_common PUBLIC nlohmann_json::nlohmann_json)

# test
add_executable(framing_test tests/framing_test.cpp)
target_link_libraries(framing_test PRIVATE arena_common)

add_test(NAME framing_test COMMAND framing_test)

# server
set(ARENA_MAX_PLAYERS 6 CACHE STRING "Maximum number of players (even number)")
set(ARENA_SERVER_PORT 9000 CACHE STRING "Server TCP listening port")
if(NOT ARENA_MAX_PLAYERS MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR "ARENA_MAX_PLAYERS must be a positive even integer")
endif()
math(EXPR ARENA_PLAYER_REMAINDER "${ARENA_MAX_PLAYERS} % 2")
if(NOT ARENA_PLAYER_REMAINDER EQUAL 0)
    message(FATAL_ERROR "ARENA_MAX_PLAYERS must be a positive even integer")
endif()
if(NOT ARENA_SERVER_PORT MATCHES "^[1-9][0-9]*$" OR ARENA_SERVER_PORT GREATER 65535)
    message(FATAL_ERROR "ARENA_SERVER_PORT must be between 1 and 65535")
endif()

add_executable(arena_server server/src/main.cpp server/src/Room.cpp server/src/Game.cpp server/src/SelectionMessages.cpp)
target_compile_definitions(arena_server PRIVATE
    ARENA_MAX_PLAYERS=${ARENA_MAX_PLAYERS}
    ARENA_SERVER_PORT=${ARENA_SERVER_PORT}
)
target_include_directories(arena_server PRIVATE server/include)
target_link_libraries(arena_server PRIVATE arena_common)

add_executable(selection_test tests/selection_test.cpp server/src/Room.cpp server/src/Game.cpp server/src/SelectionMessages.cpp)
target_include_directories(selection_test PRIVATE server/include)
target_link_libraries(selection_test PRIVATE arena_common)
add_test(NAME selection_test COMMAND selection_test)

# client
add_executable(arena_client client/src/main.cpp)
target_link_libraries(arena_client PRIVATE arena_common)

option(ARENA_WITH_SFML "Build the SFML client" OFF)
if(ARENA_WITH_SFML)
    find_package(SFML 3 CONFIG REQUIRED COMPONENTS Graphics)
    add_executable(arena_gui client/src/main.cpp client/src/ArenaWindow.cpp)
    target_compile_definitions(arena_gui PRIVATE ARENA_WITH_SFML)
    target_link_libraries(arena_gui PRIVATE arena_common SFML::Graphics)

    add_executable(interpolation_test tests/interpolation_test.cpp)
    target_include_directories(interpolation_test PRIVATE client/src)
    target_link_libraries(interpolation_test PRIVATE SFML::Graphics)
    add_test(NAME interpolation_test COMMAND interpolation_test)
endif()
