#
# Makefile - QNX SDP 8.0 sensor pipeline build
#
# Targets:
#   make            - build sensor_resmgr and test_client (VARIANT=gcc_ntox86_64)
#   make VARIANT=gcc_ntoaarch64le - cross-build for aarch64le
#   make clean       - remove all binaries and objects
#   make net-rebinder - build + run the network re-binder test (POSIX host)
#   make nto-compat  - run the Rust nto_compat tests (needs cargo)
#

VARIANT ?= gcc_ntox86_64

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

# Target binaries
TARGETS = sensor_resmgr test_client

all: $(TARGETS)

sensor_resmgr: src/sensor_resmgr.c include/ipc_contract.h
	$(QCC) $(QCC_FLAGS) -o bin/sensor_resmgr src/sensor_resmgr.c

test_client: src/test_client.c include/ipc_contract.h
	$(QCC) $(QCC_FLAGS) -o bin/test_client src/test_client.c

# ---- Member 2: dynamic network re-binder (Feature B) ----
# POSIX only: Windows/MinGW has no <ifaddrs.h>, so run this on Linux/WSL/QNX.
NET_CC     ?= cc
NET_CFLAGS  = -std=c11 -Wall -Wextra -O2
NET_SRC     = net/src/net_rebinder.c net/tests/test_net_rebinder.c

net-rebinder: hostbuild
	$(NET_CC) $(NET_CFLAGS) -I net/include $(NET_SRC) -o hostbuild/test_net_rebinder -lpthread
	./hostbuild/test_net_rebinder

hostbuild:
	@mkdir -p hostbuild

# ---- Member 2: Rust/Tokio QNX compatibility shim (Feature C) ----
nto-compat:
	cd net && cargo test --features tokio-runtime

clean:
	rm -f bin/sensor_resmgr bin/test_client hostbuild/test_net_rebinder
	@echo "Cleaned build artifacts."

.PHONY: all net-rebinder nto-compat clean
