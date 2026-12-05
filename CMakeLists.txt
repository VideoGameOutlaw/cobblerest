cmake_minimum_required(VERSION 3.16)
project(cobblerest C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
option(COBBLEREST_UCONTEXT "Use ucontext instead of the assembly context switch" OFF)

add_compile_options(-Wall -Wextra -Werror -ffp-contract=off)

add_library(cobblerest STATIC
  src/sched.c src/mutex.c src/sync.c src/queue.c src/timer.c src/trace.c src/check.c src/port_host.c)
target_include_directories(cobblerest PUBLIC include src)
if(COBBLEREST_UCONTEXT)
  target_compile_definitions(cobblerest PRIVATE COBBLEREST_UCONTEXT=1)
endif()

add_library(cobblerest_sim STATIC src/sim/scenario.c src/sim/rta.c src/sim/json.c)
target_include_directories(cobblerest_sim PUBLIC src/sim)
target_link_libraries(cobblerest_sim PUBLIC cobblerest)

add_executable(cobblerest-sim tools/sim_main.c)
add_executable(cobblerest-rta tools/rta_main.c)
add_executable(cobblerest-tests tests/test_main.c tests/test_kernel.c tests/test_objects.c
  tests/test_mutex.c tests/test_stress.c tests/test_rta.c tests/test_verify.c)
add_executable(cobblerest-bench bench/bench.c)
foreach(t cobblerest-sim cobblerest-rta cobblerest-tests cobblerest-bench)
  target_link_libraries(${t} PRIVATE cobblerest_sim)
endforeach()

enable_testing()
add_test(NAME unit COMMAND cobblerest-tests ${CMAKE_SOURCE_DIR})
