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
add_executable(arena_server server/src/main.cpp server/src/Room.cpp server/src/Game.cpp server/src/SelectionMessages.cpp)
target_include_directories(arena_server PRIVATE server/include)
target_link_libraries(arena_server PRIVATE arena_common)

add_executable(selection_test tests/selection_test.cpp server/src/Room.cpp server/src/Game.cpp server/src/SelectionMessages.cpp)
target_include_directories(selection_test PRIVATE server/include)
target_link_libraries(selection_test PRIVATE arena_common)
add_test(NAME selection_test COMMAND selection_test)

# client
add_executable(arena_client client/src/main.cpp)
target_link_libraries(arena_client PRIVATE arena_common)
