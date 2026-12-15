# QNX 8.0 build with the SDP toolchain (qcc). Run from the repository root:
#   source ~/qnx800/qnxsdp-env.sh
#   make qnx                 # x86_64, for the QEMU image
#   make qnx ARCH=aarch64le  # Raspberry Pi 5
ARCH    ?= x86_64
QCC     ?= qcc
CFLAGS  := -Vgcc_nto$(ARCH) -std=gnu99 -O2 -g -Wall -Wextra -Iinclude
OUT     := build/qnx-$(ARCH)
CORE    := src/core/trace.c src/core/solve.c src/core/output.c src/core/text.c src/core/service.c src/core/export.c
HDRS    := $(wildcard include/bq/*.h)

all: $(OUT)/blame-resmgr $(OUT)/blame $(OUT)/bq-kev $(OUT)/bq-demo $(OUT)/blame-replay
	cp scripts/demo.sh $(OUT)/
	@echo "Built for QNX 8.0 $(ARCH) in $(OUT). Copy that directory to the target."

$(OUT)/blame-resmgr: $(CORE) src/qnx/blame_resmgr.c $(HDRS)
	@mkdir -p $(OUT)
	$(QCC) $(CFLAGS) -o $@ $(CORE) src/qnx/blame_resmgr.c

$(OUT)/blame: $(CORE) src/qnx/blame_cli.c $(HDRS)
	@mkdir -p $(OUT)
	$(QCC) $(CFLAGS) -o $@ $(CORE) src/qnx/blame_cli.c

$(OUT)/bq-kev: $(CORE) src/qnx/bq_kev.c $(HDRS)
	@mkdir -p $(OUT)
	$(QCC) $(CFLAGS) -o $@ $(CORE) src/qnx/bq_kev.c -Wl,-Bstatic -ltraceparser -Wl,-Bdynamic

$(OUT)/bq-demo: src/qnx/demo/bq_demo.c $(HDRS)
	@mkdir -p $(OUT)
	$(QCC) $(CFLAGS) -o $@ src/qnx/demo/bq_demo.c

$(OUT)/blame-replay: $(CORE) tools/blame_replay.c $(HDRS)
	@mkdir -p $(OUT)
	$(QCC) $(CFLAGS) -o $@ $(CORE) tools/blame_replay.c

.PHONY: all
