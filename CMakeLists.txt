cmake_minimum_required(VERSION 3.20)
project(epsilondb VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(EPSILONDB_TESTS "Build the tests" ON)
set(EPSILONDB_SANITIZE "" CACHE STRING "Sanitizers for every target, e.g. address,undefined or thread")

find_package(ZLIB REQUIRED)
find_package(Threads REQUIRED)

# The database itself is header only.
add_library(epsilondb_core INTERFACE)
target_include_directories(epsilondb_core INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(epsilondb_core INTERFACE ZLIB::ZLIB Threads::Threads)
target_compile_options(epsilondb_core INTERFACE -Wall -Wextra)
if(EPSILONDB_SANITIZE)
  target_compile_options(epsilondb_core INTERFACE -fsanitize=${EPSILONDB_SANITIZE} -g -fno-omit-frame-pointer)
  target_link_options(epsilondb_core INTERFACE -fsanitize=${EPSILONDB_SANITIZE})
endif()

add_executable(epsilondb main.cpp)
target_link_libraries(epsilondb PRIVATE epsilondb_core)
install(TARGETS epsilondb RUNTIME DESTINATION bin)

if(EPSILONDB_TESTS)
  enable_testing()
  foreach(name storage wal tree db server)
    add_executable(test_${name} tests/test_${name}.cpp)
    target_link_libraries(test_${name} PRIVATE epsilondb_core)
    target_compile_options(test_${name} PRIVATE -UNDEBUG) # keep the asserts
    add_test(NAME ${name} COMMAND test_${name})
    set_tests_properties(${name} PROPERTIES TIMEOUT 600)
  endforeach()
endif()

option(EPSILONDB_BENCH "Build the tuning benchmark" OFF)
if(EPSILONDB_BENCH)
  add_executable(tune bench/tune.cpp)
  target_link_libraries(tune PRIVATE epsilondb_core)
endif()
