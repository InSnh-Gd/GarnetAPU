# SPDX-License-Identifier: MIT
CC      ?= clang
PYTHON  ?= python3
BUILD   ?= build

CFLAGS  := -std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic \
           -fsanitize=address,undefined -fno-omit-frame-pointer \
           -Isrc/common

COMMON_SRCS := src/common/gapu_asic.c \
               src/common/gapu_mode.c \
               src/common/gapu_vfct.c

TEST_BIN := $(BUILD)/test_common

.PHONY: all test clean audit-checklist

all: test

$(BUILD):
	mkdir -p $(BUILD)

$(TEST_BIN): $(COMMON_SRCS) tests/test_common.c | $(BUILD)
	$(CC) $(CFLAGS) $(COMMON_SRCS) tests/test_common.c -o $@

test: $(TEST_BIN)
	$(TEST_BIN)
	$(PYTHON) tools/kc-audit.py --check-lock

audit-checklist:
	$(PYTHON) tools/kc-audit.py --checklist

clean:
	rm -rf $(BUILD)
