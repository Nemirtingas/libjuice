cmake_minimum_required(VERSION 3.10)
project(juice_bench LANGUAGES C)

set(JUICE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.." CACHE PATH "libjuice source tree to benchmark")
option(JUICE_NO_BATCH_API "libjuice without juice_send_batch()" OFF)

set(NO_TESTS ON CACHE BOOL "" FORCE)
add_subdirectory(${JUICE_SOURCE_DIR} libjuice EXCLUDE_FROM_ALL)

add_executable(bench bench.c)
target_link_libraries(bench PRIVATE LibJuice::LibJuiceStatic)
if(JUICE_NO_BATCH_API)
	target_compile_definitions(bench PRIVATE NO_BATCH_API)
endif()
