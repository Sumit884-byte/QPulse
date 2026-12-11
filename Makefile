# SPDX-License-Identifier: MIT
# QNX SDP 8.0 sensor pipeline. Set BINDIR to keep variant outputs separate.
VARIANT ?= gcc_ntox86_64
BINDIR ?= bin
QCC ?= qcc
RUNNER ?=

ifeq ($(filter $(VARIANT),gcc_ntox86_64 gcc_ntoaarch64le),)
  $(error Unknown VARIANT=$(VARIANT). Use gcc_ntox86_64 or gcc_ntoaarch64le.)
endif
ifneq ($(filter default undefined,$(origin CC)),)
  CC := $(QCC)
endif
QNX_FLAGS = $(if $(filter $(QCC) qcc qcc.exe,$(firstword $(CC)) $(notdir $(firstword $(CC)))),-V$(VARIANT) -D_QNX_SOURCE)
CFLAGS ?= -O2 -Wall -Wextra
# Append required include paths even when CFLAGS is provided on the command line.
override CFLAGS += -std=c11 -Iinclude -Iipc/include
CPPFLAGS += -D_POSIX_C_SOURCE=200809L

PROGRAMS := sensor_resmgr test_client safety_manifest ipc_benchmark supervisor
TARGETS := $(addprefix $(BINDIR)/,$(PROGRAMS))
IPC_SRC := src/ipc_channel.c src/shmem_ring.c
IPC_HDR := include/ipc_channel.h ipc/include/qpulse/ipc_channel.h ipc/include/qpulse/shmem_ring.h
SENSOR_SRC := src/imu_model.c src/sensor_fault.c
SENSOR_HDR := include/imu_model.h include/sensor_fault.h include/qp_trace.h
SUP_SRC := src/supervisor_core.c src/sensor_link.c
SUP_HDR := include/supervisor.h include/sensor_link.h include/qpulse/ipc_contract.h
VARIANT_STAMP := $(BINDIR)/.variant-$(VARIANT)

.PHONY: all $(PROGRAMS) manifest test clean net-rebinder nto-compat host-test fuzz
all: $(TARGETS)

$(PROGRAMS): %: $(BINDIR)/%

$(BINDIR):
	@mkdir -p "$@"

# Rebuild outputs if the selected QNX variant changes in this directory.
$(VARIANT_STAMP): | $(BINDIR)
	@rm -f "$(BINDIR)/.variant-gcc_ntox86_64" "$(BINDIR)/.variant-gcc_ntoaarch64le"
	@touch "$@"

$(BINDIR)/sensor_resmgr: private LDLIBS += -lm
$(BINDIR)/sensor_resmgr: $(SENSOR_SRC) $(SENSOR_HDR)
$(BINDIR)/supervisor: private LDLIBS += -lm $(if $(QNX_FLAGS),,-lpthread)
$(BINDIR)/supervisor: $(SUP_SRC) $(SENSOR_SRC) $(SENSOR_HDR) $(SUP_HDR)
$(BINDIR)/safety_manifest: include/safety_manifest.h $(SENSOR_SRC) src/supervisor_core.c include/supervisor.h $(SENSOR_HDR)
$(BINDIR)/safety_manifest: private LDLIBS += -lm
$(BINDIR)/ipc_benchmark: private LDLIBS += $(if $(QNX_FLAGS),-lsocket)
$(BINDIR)/ipc_benchmark: $(IPC_SRC) $(IPC_HDR)

# Each target is the file that the compiler actually writes; library sources
# are only linked into the benchmark, not treated as standalone executables.
$(TARGETS): $(BINDIR)/%: src/%.c include/ipc_contract.h Makefile $(VARIANT_STAMP)
	$(CC) $(QNX_FLAGS) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o "$@" $(filter %.c,$^) $(LDLIBS)

# Run on the target (sensor_resmgr must already be up for test), with RUNNER,
# or build manifest alone with a native POSIX CC and a separate BINDIR.
manifest: $(BINDIR)/safety_manifest
	$(RUNNER) "$(abspath $<)" --emit-safety-manifest

test: $(BINDIR)/test_client
	$(RUNNER) "$(abspath $<)"

# Member 2: POSIX dynamic network re-binder test.
NET_CC ?= cc
NET_CFLAGS ?= -std=c11 -Wall -Wextra -O2
NET_SRC := net/src/net_rebinder.c net/tests/test_net_rebinder.c
net-rebinder: | hostbuild
	$(NET_CC) $(NET_CFLAGS) -I net/include $(NET_SRC) -o hostbuild/test_net_rebinder -lpthread
	./hostbuild/test_net_rebinder

ifneq ($(BINDIR),hostbuild)
hostbuild:
	@mkdir -p "$@"
endif

# Safety supervisor + IMU model unit tests and the dbg_proxy fuzzer, with a
# native compiler (no QNX needed). The fuzzer uses ASan + UBSan.
HOST_CC ?= cc
HOST_CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror
host-test: | hostbuild
	$(HOST_CC) $(HOST_CFLAGS) -Iinclude $(SENSOR_SRC) tests/host/test_imu_model.c -o hostbuild/test_imu_model -lm
	$(HOST_CC) $(HOST_CFLAGS) -Iinclude $(SENSOR_SRC) src/supervisor_core.c tests/host/test_supervisor.c -o hostbuild/test_supervisor -lm
	./hostbuild/test_imu_model
	./hostbuild/test_supervisor

fuzz:
	CC="$(HOST_CC)" OUT=hostbuild sh tests/fuzz/run_fuzz.sh

nto-compat:
	cd net && cargo test --features tokio-runtime

clean:
	rm -f $(TARGETS) $(addsuffix .exe,$(TARGETS)) "$(BINDIR)/.variant-gcc_ntox86_64" "$(BINDIR)/.variant-gcc_ntoaarch64le" hostbuild/test_net_rebinder \
	      hostbuild/test_imu_model hostbuild/test_supervisor hostbuild/fuzz_dbg
