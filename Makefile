# Host build: the portable core, the offline `blame replay` tool and the tests.
# The QNX build (qcc, aarch64le / x86_64) lives in qnx/Makefile.
CC      ?= cc
CFLAGS  ?= -std=c99 -D_POSIX_C_SOURCE=200809L -O2 -g -Wall -Wextra -Werror -Iinclude
SAN     ?= -fsanitize=address,undefined -fno-omit-frame-pointer

CORE := src/core/trace.c src/core/solve.c src/core/output.c src/core/text.c src/core/service.c src/core/export.c
OUT  := build/host

.PHONY: all test qnx-syntax qnx clean
all: $(OUT)/blame-replay

$(OUT)/blame-replay: $(CORE) tools/blame_replay.c include/bq/core.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -o $@ $(CORE) tools/blame_replay.c

$(OUT)/test_core: $(CORE) tests/test_core.c include/bq/core.h include/bq/service.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(SAN) -o $@ $(CORE) tests/test_core.c

$(OUT)/test_service: $(CORE) tests/test_service.c include/bq/core.h include/bq/service.h include/bq/abi.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(SAN) -o $@ $(CORE) tests/test_service.c

test: $(OUT)/test_core $(OUT)/test_service $(OUT)/blame-replay
	$(OUT)/test_core tests/traces
	$(OUT)/test_service tests/traces
	tests/golden.sh $(OUT)/blame-replay

# Type-check the QNX sources on a non-QNX host against minimal stand-in headers
# (tests/qnx_stubs). Catches C mistakes early; it is NOT a QNX build.
QNX_SRC := src/qnx/blame_resmgr.c src/qnx/demo/bq_demo.c src/qnx/bq_kev.c src/qnx/blame_cli.c
qnx-syntax:
	@for f in $(QNX_SRC); do \
		$(CC) -std=gnu99 -D__QNX__ -fsyntax-only -Wall -Wextra -Werror -Iinclude -Itests/qnx_stubs $$f || exit 1; \
	done; echo "qnx-syntax: $(words $(QNX_SRC)) file(s) type-check against the stand-in headers"

# Real QNX 8.0 build. Needs the SDP environment: source ~/qnx800/qnxsdp-env.sh
qnx:
	$(MAKE) -f qnx/Makefile

clean:
	rm -rf build
