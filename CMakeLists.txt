cmake_minimum_required(VERSION 3.16)
project(qpulse LANGUAGES C CXX)

# Native POSIX and QNX cross-builds use the same source graph.
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(QPULSE_WERROR "Treat warnings as errors" ON)

if(CMAKE_SYSTEM_NAME STREQUAL "QNX")
    # qcc strict ISO modes hide Neutrino and POSIX declarations otherwise.
    add_compile_definitions(_QNX_SOURCE)
endif()

function(qpulse_c_warnings target)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic $<$<BOOL:${QPULSE_WERROR}>:-Werror>)
endfunction()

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
if(UNIX OR CMAKE_SYSTEM_NAME STREQUAL "QNX")
    add_library(qpulse_net_rebinder STATIC net/src/net_rebinder.c)
    target_include_directories(qpulse_net_rebinder PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/net/include)
    target_link_libraries(qpulse_net_rebinder PUBLIC Threads::Threads)
    if(CMAKE_SYSTEM_NAME STREQUAL "QNX")
        target_link_libraries(qpulse_net_rebinder PUBLIC socket)
    endif()
    target_compile_options(qpulse_net_rebinder PRIVATE -Wall -Wextra $<$<BOOL:${QPULSE_WERROR}>:-Werror>)

    add_executable(test_net_rebinder net/tests/test_net_rebinder.c)
    target_link_libraries(test_net_rebinder PRIVATE qpulse_net_rebinder)
    target_compile_options(test_net_rebinder PRIVATE -Wall -Wextra $<$<BOOL:${QPULSE_WERROR}>:-Werror>)
    add_test(NAME net_rebinder COMMAND test_net_rebinder)
endif()

# ---- Member 4: standalone safety report ----
if(UNIX OR MINGW OR CMAKE_SYSTEM_NAME STREQUAL "QNX")
    add_executable(safety_manifest src/safety_manifest.c)
    target_link_libraries(safety_manifest PRIVATE qpulse_contract)
    qpulse_c_warnings(safety_manifest)
endif()

# ---- Engineer 1: QNX resource manager and device client ----
if(CMAKE_SYSTEM_NAME STREQUAL "QNX")
    add_executable(sensor_resmgr src/sensor_resmgr.c)
    target_link_libraries(sensor_resmgr PRIVATE qpulse_contract m)
    qpulse_c_warnings(sensor_resmgr)

    add_executable(test_client src/test_client.c)
    target_link_libraries(test_client PRIVATE qpulse_contract)
    qpulse_c_warnings(test_client)
endif()

# ---- Engineer 1: native IPC and shared-memory Feature A ----
if(UNIX OR CMAKE_SYSTEM_NAME STREQUAL "QNX")
    add_library(qpulse_ipc STATIC src/ipc_channel.c src/shmem_ring.c)
    target_include_directories(qpulse_ipc PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/ipc/include)
    target_link_libraries(qpulse_ipc PUBLIC qpulse_contract Threads::Threads)
    qpulse_c_warnings(qpulse_ipc)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "QNX")
        find_library(QPULSE_RT_LIB rt) # Older glibc has shm_open in librt.
        if(QPULSE_RT_LIB)
            target_link_libraries(qpulse_ipc PUBLIC ${QPULSE_RT_LIB})
        endif()
    endif()

    foreach(t test_shmem_ring test_ipc_channel)
        add_executable(${t} ipc/tests/${t}.c)
        target_link_libraries(${t} PRIVATE qpulse_ipc)
        qpulse_c_warnings(${t})
    endforeach()
    add_test(NAME shmem_ring COMMAND test_shmem_ring)
    add_test(NAME ipc_channel COMMAND test_ipc_channel)
    set_tests_properties(shmem_ring ipc_channel PROPERTIES TIMEOUT 30)
    set_tests_properties(ipc_channel PROPERTIES SKIP_RETURN_CODE 77)

    add_executable(ipc_benchmark src/ipc_benchmark.c)
    target_link_libraries(ipc_benchmark PRIVATE qpulse_ipc)
    if(CMAKE_SYSTEM_NAME STREQUAL "QNX")
        target_link_libraries(ipc_benchmark PRIVATE socket)
    endif()
    qpulse_c_warnings(ipc_benchmark)
endif()
