# QNX 8.0 build with the SDP toolchain (qcc). Run from the repository root:
#   source ~/qnx800/qnxsdp-env.sh
#   make qnx                 # x86_64, for the QEMU image
#   make qnx ARCH=aarch64le  # Raspberry Pi 5
ARCH    ?= x86_64
QCC     ?= qcc
CFLAGS  := -Vgcc_nto$(ARCH) -std=gnu99 -O2 -g -Wall -Wextra -Iinclude
OUT     := build/qnx-$(ARCH)
CORE    := src/core/trace.c src/core/solve.c src/core/output.c src/core/text.c src/core/service.c

all: $(OUT)/blame-resmgr $(OUT)/bq-demo

$(OUT)/blame-resmgr: $(CORE) src/qnx/blame_resmgr.c include/bq/*.h
	@mkdir -p $(OUT)
	$(QCC) $(CFLAGS) -o $@ $(CORE) src/qnx/blame_resmgr.c

$(OUT)/bq-demo: src/qnx/demo/bq_demo.c include/bq/abi.h
	@mkdir -p $(OUT)
	$(QCC) $(CFLAGS) -o $@ src/qnx/demo/bq_demo.c

.PHONY: all
