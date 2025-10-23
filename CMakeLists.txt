cmake_minimum_required(VERSION 3.10)
project(lfu_cache C)

# Флаги компиляции
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wall -Wextra -O2")

find_package(Threads REQUIRED)

add_library(cached_io cached_io.c)
target_link_libraries(cached_io Threads::Threads)

add_executable(benchmark_write benchmark_write.c)
target_link_libraries(benchmark_write cached_io)