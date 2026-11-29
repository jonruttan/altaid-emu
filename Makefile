# This Makefile targets GNU make.

CC ?= cc
WERROR ?= -Werror
CFLAGS ?= -std=c99 -O2 -Wall -Wextra $(WERROR)

INCLUDES = -I./include -I./src

PLATFORM_LIBS =

# Stable ordering keeps incremental builds predictable across hosts.
SRC_ALL := $(shell find src -type f -name '*.c' -print | LC_ALL=C sort)
LIB_SRCS := $(filter-out src/main.c,$(SRC_ALL))

OBJS = $(SRC_ALL:.c=.o)
DEPS = $(OBJS:.o=.d)

TEST_RUNNER ?= tests/test-runner/test-runner.sh
TEST_PATH ?= tests
TESTS ?= $(TEST_PATH)/unit

all: altaid-emu tools

altaid-emu: $(OBJS)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(PLATFORM_LIBS)

# Standalone converter tools (TAPE <-> WAV).  Self-contained -- no
# dependency on the emu's objects -- so they build independently and
# unit-test without dragging the emulator in.
TOOL_BINS := tools/wav2tape tools/tape2wav

tools: $(TOOL_BINS)

tools/wav2tape: tools/wav2tape.c
	$(CC) $(CFLAGS) -o $@ $<

tools/tape2wav: tools/tape2wav.c
	$(CC) $(CFLAGS) -o $@ $<

# -MMD writes a .d file beside each object naming the headers it read, so a
# header change rebuilds every object that includes it.
%.o: %.c
	$(CC) $(CFLAGS) $(INCLUDES) -MMD -MP -c $< -o $@

-include $(DEPS)

clean:
	rm -f $(OBJS) $(DEPS) altaid-emu $(TOOL_BINS)

distclean: clean

dist:
	./tools/dist.sh

check-style:
	./tools/check_style.sh

.PHONY: all tools clean distclean dist check-style

test-wrapped:
	@if [ ! -f "$(TEST_RUNNER)" ]; then \
		echo "ERROR: test runner not found at $(TEST_RUNNER)"; \
		echo "Hint: git submodule update --init --recursive"; \
		echo "Alt (GitHub source archive): download test-runner main.zip and extract into: tests/test-runner/"; \
		echo "  https://github.com/jonruttan/test-runner/archive/refs/heads/main.zip"; \
		exit 1; \
	fi
	@CFLAGS="$(CFLAGS) -g -Og -I./src -I./include -I./tools -DTESTS" sh "$(TEST_RUNNER)" $(TESTS)

test:
	@WRAPPER=command TESTS=$(TESTS) $(MAKE) test-wrapped

test-unit:
	@TESTS=$(TEST_PATH)/unit $(MAKE) test

test-wrapped-unit:
	@TESTS=$(TEST_PATH)/unit $(MAKE) test-wrapped

test-e2e: altaid-emu
	@TESTS=$(TEST_PATH)/e2e $(MAKE) test

test-wrapped-e2e: altaid-emu
	@TESTS=$(TEST_PATH)/e2e $(MAKE) test-wrapped

test-all: test-unit test-e2e
test-wrapped-all: test-wrapped-unit test-wrapped-e2e

.PHONY: test-wrapped test test-unit test-wrapped-unit test-e2e test-wrapped-e2e test-all test-wrapped-all
