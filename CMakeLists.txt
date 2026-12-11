# SPDX-License-Identifier: MIT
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

# ---- Sensor model, fault injection and safety supervisor logic (portable C11) ----
add_library(qpulse_sensor STATIC src/imu_model.c src/sensor_fault.c src/supervisor_core.c)
target_link_libraries(qpulse_sensor PUBLIC qpulse_contract)
if(NOT MSVC)
    target_link_libraries(qpulse_sensor PUBLIC m)
endif()
qpulse_c_warnings(qpulse_sensor)

foreach(t test_imu_model test_supervisor)
    add_executable(${t} tests/host/${t}.c)
    target_link_libraries(${t} PRIVATE qpulse_sensor)
    qpulse_c_warnings(${t})
    add_test(NAME ${t} COMMAND ${t})
endforeach()

# ---- Member 4: standalone safety report ----
if(UNIX OR MINGW OR CMAKE_SYSTEM_NAME STREQUAL "QNX")
    add_executable(safety_manifest src/safety_manifest.c)
    target_link_libraries(safety_manifest PRIVATE qpulse_sensor)
    qpulse_c_warnings(safety_manifest)
endif()

# ---- Safety supervisor daemon and its QNX VM test (POSIX threads + /dev/sensor0) ----
if(UNIX OR CMAKE_SYSTEM_NAME STREQUAL "QNX")
    add_library(qpulse_sensor_link STATIC src/sensor_link.c)
    target_link_libraries(qpulse_sensor_link PUBLIC qpulse_sensor Threads::Threads)
    qpulse_c_warnings(qpulse_sensor_link)

    add_executable(supervisor src/supervisor.c)
    target_link_libraries(supervisor PRIVATE qpulse_sensor_link)
    qpulse_c_warnings(supervisor)

    # Built everywhere so it can't rot; it only runs against a live /dev/sensor0.
    add_executable(supervisor_test tests/qnx/supervisor_test.c)
    target_link_libraries(supervisor_test PRIVATE qpulse_sensor_link)
    qpulse_c_warnings(supervisor_test)
endif()

# ---- Debug-protocol okdata parser and its fuzzer (PR #9) ----
add_library(qpulse_dbg STATIC src/dbg_proxy.c)
target_include_directories(qpulse_dbg PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
qpulse_c_warnings(qpulse_dbg)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "QNX" AND NOT WIN32 AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    set(QPULSE_FUZZ_DEFAULT ON)
else()
    set(QPULSE_FUZZ_DEFAULT OFF)
endif()
option(QPULSE_FUZZ "Build and run the dbg_proxy fuzzer with ASan + UBSan" ${QPULSE_FUZZ_DEFAULT})
set(QPULSE_FUZZ_ITERATIONS 300000 CACHE STRING "Fuzzer iterations per seed in CTest")
if(QPULSE_FUZZ)
    # The parser is compiled into the fuzzer with the sanitizers, not linked from
    # the plain library, so every byte it touches is checked.
    set(QPULSE_SAN -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
    add_executable(fuzz_dbg tests/fuzz/fuzz_dbg.c src/dbg_proxy.c)
    target_include_directories(fuzz_dbg PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_options(fuzz_dbg PRIVATE -O1 -g ${QPULSE_SAN})
    target_link_options(fuzz_dbg PRIVATE ${QPULSE_SAN})
    qpulse_c_warnings(fuzz_dbg)
    foreach(seed 1 2 3)
        add_test(NAME fuzz_dbg_seed${seed} COMMAND fuzz_dbg ${seed} ${QPULSE_FUZZ_ITERATIONS})
    endforeach()
endif()

# ---- Engineer 1: QNX resource manager and device client ----
if(CMAKE_SYSTEM_NAME STREQUAL "QNX")
    add_executable(sensor_resmgr src/sensor_resmgr.c)
    target_link_libraries(sensor_resmgr PRIVATE qpulse_sensor m)
    qpulse_c_warnings(sensor_resmgr)

    add_executable(test_client src/test_client.c)
    target_link_libraries(test_client PRIVATE qpulse_contract)
    qpulse_c_warnings(test_client)

    # QNX-only verification tests (run in the VM suite, tools/qnx-mac/build-image.sh).
    foreach(t bench_pulse_burst bench_prio_inherit name_persist_test pulse_survival_test)
        add_executable(${t} tests/qnx/${t}.c)
        target_link_libraries(${t} PRIVATE qpulse_contract Threads::Threads)
        target_compile_options(${t} PRIVATE -Wall -Wextra) # QNX-only: not built by host CI
    endforeach()
    add_executable(net_rebind_vm_test tests/qnx/net_rebind_vm_test.c)
    target_link_libraries(net_rebind_vm_test PRIVATE qpulse_net_rebinder socket)
    target_compile_options(net_rebind_vm_test PRIVATE -Wall -Wextra)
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
