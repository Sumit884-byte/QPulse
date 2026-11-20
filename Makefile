#
# Makefile - QNX SDP 8.0 sensor pipeline build
#
# Targets:
#   make            - build sensor_resmgr and test_client (VARIANT=gcc_ntox86_64)
#   make VARIANT=gcc_ntoaarch64le - cross-build for aarch64le
#   make clean       - remove all binaries and objects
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

clean:
	rm -f bin/sensor_resmgr bin/test_client
	@echo "Cleaned build artifacts."

.PHONY: all clean
