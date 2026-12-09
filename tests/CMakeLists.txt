# Engineer 2 targets: bounded okdata receiver, fuzzer, QNX transport tests.
#
# Two ways to use this file:
#   1. From the root CMakeLists.txt:   enable_testing()  +  add_subdirectory(tests)
#   2. Standalone (what CI does):      cmake -S tests -B build-fuzz
#
# Assumes src/dbg_proxy.c and include/dbg_proxy.h (one level above tests/).
cmake_minimum_required(VERSION 3.16)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(qpulse_eng2 C)
  enable_testing()
endif()

set(QP_ROOT ${CMAKE_CURRENT_LIST_DIR}/..)
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Reusable library (other code can link this).
add_library(dbg_proxy STATIC ${QP_ROOT}/src/dbg_proxy.c)
target_include_directories(dbg_proxy PUBLIC ${QP_ROOT}/include)

# ---- Fuzzer (host: ASan + UBSan; QNX: plain build) ------------------------
# dbg_proxy.c is compiled straight into the fuzzer so the sanitizers
# instrument the code under test as well.
add_executable(fuzz_dbg fuzz_dbg.c ${QP_ROOT}/src/dbg_proxy.c)
target_include_directories(fuzz_dbg PRIVATE ${QP_ROOT}/include)

option(QP_SANITIZE "Build the fuzzer with AddressSanitizer + UBSan" ON)
if(QP_SANITIZE AND NOT CMAKE_SYSTEM_NAME STREQUAL "QNX")
  target_compile_options(fuzz_dbg PRIVATE
    -g -O1 -Wall -Wextra
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
  target_link_options(fuzz_dbg PRIVATE -fsanitize=address,undefined)
endif()

# Fixed iteration count per seed; any crash/sanitizer report => non-zero exit.
set(QP_FUZZ_ITERS 500000 CACHE STRING "Fuzzer iterations per seed")
foreach(seed 1 2 3)
  add_test(NAME fuzz_dbg_seed${seed} COMMAND fuzz_dbg ${seed} ${QP_FUZZ_ITERS})
endforeach()

# ---- QNX-only tests (built only with the QNX toolchain file) --------------
if(CMAKE_SYSTEM_NAME STREQUAL "QNX")
  foreach(t bench_pulse_burst bench_prio_inherit name_persist_test)
    add_executable(${t} ${t}.c)
    target_include_directories(${t} PRIVATE ${QP_ROOT}/include)
  endforeach()
endif()
