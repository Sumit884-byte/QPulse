cmake_minimum_required(VERSION 3.16)
project(qpulse LANGUAGES C CXX)

# Host:  cmake -B build && cmake --build build && ctest --test-dir build
# QNX:   cmake -B build-qnx -DCMAKE_TOOLCHAIN_FILE=<Engineer 4's qnx toolchain file>
#        (qcc defines __QNXNTO__, which selects the QNX code paths)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(QPULSE_WERROR "Treat warnings as errors" ON)

# ---- shared contract (header-only, C and C++) ----
add_library(qpulse_contract INTERFACE)
target_include_directories(qpulse_contract INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)

# ---- Engineer 3: middleware ----
add_library(qpulse_middleware
    middleware/src/rt.cpp
    middleware/src/pubsub.cpp
    middleware/src/wakeup_qnx.cpp    # compiles to nothing off QNX
    middleware/src/wakeup_posix.cpp  # compiles to nothing on QNX
)
target_include_directories(qpulse_middleware PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/middleware/include)
target_link_libraries(qpulse_middleware PUBLIC qpulse_contract)
target_compile_options(qpulse_middleware PRIVATE -Wall -Wextra -Wpedantic $<$<BOOL:${QPULSE_WERROR}>:-Werror>)

find_package(Threads REQUIRED)
target_link_libraries(qpulse_middleware PUBLIC Threads::Threads)

enable_testing()
foreach(t test_pubsub test_priority)
    add_executable(${t} middleware/tests/${t}.cpp)
    target_link_libraries(${t} PRIVATE qpulse_middleware)
    target_compile_options(${t} PRIVATE -Wall -Wextra $<$<BOOL:${QPULSE_WERROR}>:-Werror>)
endforeach()
add_test(NAME pubsub COMMAND test_pubsub)
add_test(NAME priority_fixed COMMAND test_priority)

# Engineer 3 & 4 verification-gap benchmarks (host-buildable).
foreach(b wakeup_bench pubsub_latency_bench priority_inversion_bench)
    add_executable(${b} middleware/src/${b}.cpp)
    target_link_libraries(${b} PRIVATE qpulse_middleware)
    target_compile_options(${b} PRIVATE -Wall -Wextra $<$<BOOL:${QPULSE_WERROR}>:-Werror>)
endforeach()
add_test(NAME wakeup_bench COMMAND wakeup_bench)
add_test(NAME pubsub_latency_bench COMMAND pubsub_latency_bench)
add_test(NAME priority_inversion_bench COMMAND priority_inversion_bench)

# ---- Engineer 2: dynamic network re-binder (POSIX only) ----
# Windows has no <ifaddrs.h>; skip the target there rather than fail the build.
if(UNIX)
    add_library(qpulse_net_rebinder STATIC net/src/net_rebinder.c)
    target_include_directories(qpulse_net_rebinder PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/net/include)
    target_link_libraries(qpulse_net_rebinder PUBLIC Threads::Threads)
    target_compile_options(qpulse_net_rebinder PRIVATE -Wall -Wextra $<$<BOOL:${QPULSE_WERROR}>:-Werror>)

    add_executable(test_net_rebinder net/tests/test_net_rebinder.c)
    target_link_libraries(test_net_rebinder PRIVATE qpulse_net_rebinder)
    target_compile_options(test_net_rebinder PRIVATE -Wall -Wextra $<$<BOOL:${QPULSE_WERROR}>:-Werror>)
    add_test(NAME net_rebinder COMMAND test_net_rebinder)
endif()
