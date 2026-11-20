#
# Makefile - QNX SDP 8.0 sensor pipeline build
#
# Targets:
#   make            - build sensor_resmgr and test_client (VARIANT=gcc_ntox86_64)
#   make VARIANT=gcc_ntoaarch64le - cross-build for aarch64le
#   make USE_HW_MMIO=1  - build sensor_resmgr with the real-hardware MMIO path
#   make bench        - build host benchmarks (gcc, no QNX needed)
#   make verify       - run scripts/verify_deliverables.sh
#   make clean       - remove all binaries and objects
#

VARIANT ?= gcc_ntox86_64
USE_HW_MMIO ?= 0

# Derive compiler and flags from variant
ifeq ($(VARIANT), gcc_ntox86_64)
  QCC          = qcc
  QCC_FLAGS    = -Vgcc_ntox86_64 -Wall -Wextra -O2
else ifeq ($(VARIANT), gcc_ntoaarch64le)
  QCC          = qcc
  QCC_FLAGS    = -Vgcc_ntoaarch64le -Wall -Wextra -O2
else
  $(error Unknown VARIANT=$(VARIANT). Use gcc_ntox86_64 or gcc_ntoaarch64le.)
endif

ifeq ($(USE_HW_MMIO), 1)
  QCC_FLAGS += -DUSE_HW_MMIO
endif

# Target binaries
TARGETS = sensor_resmgr test_client

# Host compiler for benchmarks (no QNX toolchain needed)
HOST_CXX   ?= g++
HOST_CXX_FLAGS = -std=c++17 -Wall -Wextra -O2
HOST_INC   = -I middleware/include -I include
HOST_SRC   = middleware/src/rt.cpp middleware/src/pubsub.cpp middleware/src/wakeup_posix.cpp
HOST_LIBS  = -lpthread

BENCHES = wakeup_bench pubsub_latency_bench priority_inversion_bench

all: $(TARGETS)

bin:
	@mkdir -p bin

sensor_resmgr: bin src/sensor_resmgr.c include/ipc_contract.h
	$(QCC) $(QCC_FLAGS) -o bin/sensor_resmgr src/sensor_resmgr.c

test_client: bin src/test_client.c include/ipc_contract.h
	$(QCC) $(QCC_FLAGS) -o bin/test_client src/test_client.c

# ---- Host benchmarks (Engineer 3 & 4 verification gaps) ----
bench: bin $(addprefix bin/,$(BENCHES))

bin/wakeup_bench: middleware/src/wakeup_bench.cpp $(HOST_SRC)
	$(HOST_CXX) $(HOST_CXX_FLAGS) $(HOST_INC) $(HOST_SRC) middleware/src/wakeup_bench.cpp -o bin/wakeup_bench $(HOST_LIBS)

bin/pubsub_latency_bench: middleware/src/pubsub_latency_bench.cpp $(HOST_SRC)
	$(HOST_CXX) $(HOST_CXX_FLAGS) $(HOST_INC) $(HOST_SRC) middleware/src/pubsub_latency_bench.cpp -o bin/pubsub_latency_bench $(HOST_LIBS)

bin/priority_inversion_bench: middleware/src/priority_inversion_bench.cpp
	$(HOST_CXX) $(HOST_CXX_FLAGS) middleware/src/priority_inversion_bench.cpp -o bin/priority_inversion_bench $(HOST_LIBS)

# ---- Verification ----
verify: bench
	bash scripts/verify_deliverables.sh $(VARIANT)

clean:
	rm -f bin/sensor_resmgr bin/test_client $(addprefix bin/,$(BENCHES))
	@echo "Cleaned build artifacts."

.PHONY: all bench verify clean
