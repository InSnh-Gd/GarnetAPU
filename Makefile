# SPDX-License-Identifier: MIT
CC       ?= clang
PYTHON   ?= python3
BUILD    ?= build
PROFILES ?= gc_10_3_6 gc_10_3_7

CFLAGS  := -std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic \
           -fsanitize=address,undefined -fno-omit-frame-pointer \
           -Isrc/common

COMMON_SRCS := src/common/gapu_abi_probe.c \
               src/common/gapu_asic.c \
               src/common/gapu_atom.c \
               src/common/gapu_edid.c \
               src/common/gapu_fw.c \
               src/common/gapu_ip_norm.c \
               src/common/gapu_ipdisc.c \
               src/common/gapu_mem_policy.c \
               src/common/gapu_mode.c \
               src/common/gapu_pattern.c \
               src/common/gapu_vfct.c

TEST_BIN := $(BUILD)/test_common

.PHONY: all test check-hygiene fw-gen plugin fbkext probes audit-checklist clean distclean

all: test

$(BUILD):
	mkdir -p $(BUILD)

$(TEST_BIN): $(COMMON_SRCS) tests/test_common.c src/common/gapu_contract.h | $(BUILD)
	$(CC) $(CFLAGS) $(COMMON_SRCS) tests/test_common.c -o $@

test: $(TEST_BIN)
	$(TEST_BIN)
	$(PYTHON) tools/kc-audit.py --check-lock
	bash tools/check-hygiene.sh

check-hygiene:
	bash tools/check-hygiene.sh

fw-gen:
	PROFILES="$(PROFILES)" FW_DIR="$(BUILD)/fw" GEN_DIR="$(BUILD)/fw/gen" bash tools/gen-fw-asm.sh

plugin:
	$(MAKE) -C src/plugin BUILD="$(CURDIR)/$(BUILD)/plugin"

fbkext:
	$(MAKE) -C src/fbkext BUILD="$(CURDIR)/$(BUILD)/fbkext"

probes:
	$(MAKE) -C tools/probes BUILD="$(CURDIR)/$(BUILD)/probes"

audit-checklist:
	$(PYTHON) tools/kc-audit.py --checklist

clean:
	rm -rf $(TEST_BIN) $(BUILD)/plugin $(BUILD)/fbkext $(BUILD)/probes $(BUILD)/fw/gen

distclean:
	rm -rf $(BUILD)
