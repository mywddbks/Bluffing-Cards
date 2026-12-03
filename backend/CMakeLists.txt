cmake_minimum_required(VERSION 3.9)
project(bluff_server CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(bluff-server
  src/main.cpp
  src/engine.cpp
  src/server.cpp
)
target_include_directories(bluff-server PRIVATE src)
if(WIN32)
  target_compile_definitions(bluff-server PRIVATE _WIN32_WINNT=0x0601 NOMINMAX)
  target_link_libraries(bluff-server PRIVATE ws2_32)
else()
  find_package(Threads REQUIRED)
  target_link_libraries(bluff-server PRIVATE Threads::Threads)
endif()

add_executable(bluff-engine-tests
  tests/engine_test.cpp
  src/engine.cpp
)
target_include_directories(bluff-engine-tests PRIVATE src)
if(NOT WIN32)
  find_package(Threads REQUIRED)
  target_link_libraries(bluff-engine-tests PRIVATE Threads::Threads)
endif()

enable_testing()
add_test(NAME engine COMMAND bluff-engine-tests)
