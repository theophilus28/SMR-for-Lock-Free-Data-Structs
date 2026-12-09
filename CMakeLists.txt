cmake_minimum_required(VERSION 3.20)
project(smr_project LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

add_library(smr
    src/harris.cpp
    src/harris_michael.cpp
    src/harris_SCOT.cpp
    src/epoch_based.cpp
    src/hazard_pointer.cpp
)

target_include_directories(smr PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(smr PUBLIC Threads::Threads)

if(MSVC)
  target_compile_options(smr PRIVATE /W4)
else()
  target_compile_options(smr PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(test_list tests/test_list.cpp)
target_link_libraries(test_list PRIVATE smr)

add_executable(benchmark benchmarks/benchmark.cpp)
target_link_libraries(benchmark PRIVATE smr)

add_executable(benchmark_stalled
    benchmarks/benchmark_stalled.cpp
)
target_link_libraries(benchmark_stalled
    PRIVATE smr
)

enable_testing()
add_test(NAME list_test COMMAND test_list)

add_executable(test_ebr
    tests/test_ebr.cpp
)
target_link_libraries(test_ebr PRIVATE smr)
add_test(NAME test_ebr COMMAND test_ebr)
set_tests_properties(test_ebr PROPERTIES TIMEOUT 30)

add_executable(test_hp tests/test_hp.cpp)
target_link_libraries(test_hp PRIVATE smr)
add_test(NAME hp_test COMMAND test_hp)
set_tests_properties(hp_test PROPERTIES TIMEOUT 60)