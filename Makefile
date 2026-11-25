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

PROGRAMS := sensor_resmgr test_client safety_manifest ipc_benchmark
TARGETS := $(addprefix $(BINDIR)/,$(PROGRAMS))
IPC_SRC := src/ipc_channel.c src/shmem_ring.c
IPC_HDR := include/ipc_channel.h ipc/include/qpulse/ipc_channel.h ipc/include/qpulse/shmem_ring.h
VARIANT_STAMP := $(BINDIR)/.variant-$(VARIANT)

.PHONY: all $(PROGRAMS) manifest test clean net-rebinder nto-compat
all: $(TARGETS)

$(PROGRAMS): %: $(BINDIR)/%

$(BINDIR):
	@mkdir -p "$@"

# Rebuild outputs if the selected QNX variant changes in this directory.
$(VARIANT_STAMP): | $(BINDIR)
	@rm -f "$(BINDIR)/.variant-gcc_ntox86_64" "$(BINDIR)/.variant-gcc_ntoaarch64le"
	@touch "$@"

$(BINDIR)/sensor_resmgr: private LDLIBS += -lm
$(BINDIR)/safety_manifest: include/safety_manifest.h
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

nto-compat:
	cd net && cargo test --features tokio-runtime

clean:
	rm -f $(TARGETS) $(addsuffix .exe,$(TARGETS)) "$(BINDIR)/.variant-gcc_ntox86_64" "$(BINDIR)/.variant-gcc_ntoaarch64le" hostbuild/test_net_rebinder
