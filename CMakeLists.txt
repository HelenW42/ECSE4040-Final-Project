cmake_minimum_required(VERSION 3.14)
project(lsm_tree CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_CXX_FLAGS_RELEASE "-O2")

add_library(lsm INTERFACE)
target_include_directories(lsm INTERFACE src)
target_compile_options(lsm INTERFACE -Wall -Wextra)

add_executable(lsm_bench src/bench.cpp)
target_link_libraries(lsm_bench PRIVATE lsm)

add_executable(lsm_test src/test.cpp)
target_link_libraries(lsm_test PRIVATE lsm)

enable_testing()
add_test(NAME lsm_correctness COMMAND lsm_test)
