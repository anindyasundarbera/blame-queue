# Host build: the portable core, the offline `blame replay` tool and the tests.
# The QNX build (qcc, aarch64le / x86_64) lives in qnx/Makefile.
CC      ?= cc
CFLAGS  ?= -std=c99 -D_POSIX_C_SOURCE=200809L -O2 -g -Wall -Wextra -Werror -Iinclude
SAN     ?= -fsanitize=address,undefined -fno-omit-frame-pointer

CORE := src/core/trace.c src/core/solve.c src/core/output.c src/core/text.c
OUT  := build/host

.PHONY: all test clean
all: $(OUT)/blame-replay

$(OUT)/blame-replay: $(CORE) tools/blame_replay.c include/bq/core.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -o $@ $(CORE) tools/blame_replay.c

$(OUT)/test_core: $(CORE) tests/test_core.c include/bq/core.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(SAN) -o $@ $(CORE) tests/test_core.c

test: $(OUT)/test_core $(OUT)/blame-replay
	$(OUT)/test_core tests/traces
	tests/golden.sh $(OUT)/blame-replay

clean:
	rm -rf build
