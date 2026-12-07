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
               src/common/gapu_codec_parse.c \
               src/common/gapu_dcn.c \
               src/common/gapu_dcn_adv.c \
               src/common/gapu_edid.c \
               src/common/gapu_fw.c \
               src/common/gapu_ih52.c \
               src/common/gapu_ip_norm.c \
               src/common/gapu_ipdisc.c \
               src/common/gapu_macho_scan.c \
               src/common/gapu_mem_policy.c \
               src/common/gapu_mode.c \
               src/common/gapu_pattern.c \
               src/common/gapu_psp13.c \
               src/common/gapu_smu13.c \
               src/common/gapu_vcn_rdecode.c \
               src/common/gapu_vfct.c

TEST_BIN   := $(BUILD)/test_common
SIM_BIN    := $(BUILD)/test_sim_bringup
FUZZ_BIN   := $(BUILD)/fuzz_parsers
FUZZ_ITERS ?= 20000
KC_DIR     ?= $(GAPU_KC_DIR)

.PHONY: all test fuzz check-hygiene fw-gen plugin probes audit-checklist audit-kext clean distclean

all: test

$(BUILD):
	mkdir -p $(BUILD)

$(TEST_BIN): $(COMMON_SRCS) tests/test_common.c src/common/gapu_contract.h | $(BUILD)
	$(CC) $(CFLAGS) $(COMMON_SRCS) tests/test_common.c -o $@

$(SIM_BIN): $(COMMON_SRCS) tests/test_sim_bringup.c src/common/gapu_contract.h | $(BUILD)
	$(CC) $(CFLAGS) $(COMMON_SRCS) tests/test_sim_bringup.c -o $@

$(FUZZ_BIN): $(COMMON_SRCS) tests/fuzz_parsers.c src/common/gapu_contract.h | $(BUILD)
	$(CC) $(CFLAGS) $(COMMON_SRCS) tests/fuzz_parsers.c -o $@

test: $(TEST_BIN) $(SIM_BIN) $(FUZZ_BIN)
	$(TEST_BIN)
	$(SIM_BIN)
	$(FUZZ_BIN) --iters 2000
	$(PYTHON) tools/kc-audit.py --check-lock
	bash tools/check-hygiene.sh

fuzz: $(FUZZ_BIN)
	$(FUZZ_BIN) --iters $(FUZZ_ITERS)

check-hygiene:
	bash tools/check-hygiene.sh

fw-gen:
	PROFILES="$(PROFILES)" FW_DIR="$(BUILD)/fw" GEN_DIR="$(BUILD)/fw/gen" bash tools/gen-fw-asm.sh

plugin:
	$(MAKE) -C src/plugin BUILD="$(CURDIR)/$(BUILD)/plugin"

probes:
	$(MAKE) -C tools/probes BUILD="$(CURDIR)/$(BUILD)/probes"

audit-checklist:
	$(PYTHON) tools/kc-audit.py --checklist

audit-kext:
	$(PYTHON) tools/audit-kext.py $(if $(KC_DIR),--kc-dir "$(KC_DIR)") $(if $(KEXT_BIN),--kext "$(KEXT_BIN)")

clean:
	rm -rf $(TEST_BIN) $(SIM_BIN) $(FUZZ_BIN) $(BUILD)/plugin $(BUILD)/probes $(BUILD)/fw/gen

distclean:
	rm -rf $(BUILD)
