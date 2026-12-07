# SPDX-License-Identifier: MIT
# Pure Makefile build for GarnetAPU.kext (supports both macOS native Xcode CLT
# and Linux x86_64-apple-darwin cross-compilation via MacKernelSDK + cctools ld64).

MAKEFLAGS += --no-builtin-rules
.SUFFIXES:

UNAME_S := $(shell uname -s)

CC       ?= clang
CXX      ?= clang++
BUILD    ?= ../../build/plugin
MKSDK    ?= ../../third_party/MacKernelSDK
LILU_DIR ?= ../../third_party/Lilu
EMBED_FW ?= 0
PROFILES ?= gc_10_3_6

ifeq ($(UNAME_S),Darwin)
SIGN    ?= 1
KEXT_NM ?= $(shell xcrun -f nm 2>/dev/null || command -v llvm-nm || echo nm)
KEXT_LD ?= $(shell xcrun -f ld 2>/dev/null || echo ld)
else
SIGN    ?= 0
KEXT_NM ?= $(shell command -v llvm-nm || command -v x86_64-apple-darwin-nm || echo nm)
KEXT_LD ?= $(shell command -v x86_64-apple-darwin-ld || echo x86_64-apple-darwin-ld)
endif

KEXT_NAME := GarnetAPU
BUNDLE_ID := org.garnetapu.GarnetAPU
VERSION   := 0.1.0

BUNDLE    := $(BUILD)/$(KEXT_NAME).kext
CONTENTS  := $(BUNDLE)/Contents
MACOS_DIR := $(CONTENTS)/MacOS
RES_DIR   := $(CONTENTS)/Resources
EXEC      := $(MACOS_DIR)/$(KEXT_NAME)
PLIST_OUT := $(CONTENTS)/Info.plist
OBJ_DIR   := $(BUILD)/obj

COMMON_DIR := ../common
LILU_INC   := $(LILU_DIR)/Lilu
LILU_START := $(LILU_DIR)/Lilu/Library/plugin_start.cpp

LIBKMOD     := $(MKSDK)/Library/x86_64/libkmod.a
LIBKMOD_CPP := $(wildcard $(MKSDK)/Library/x86_64/libkmodc++.a)

COMMON_DEFS := \
	-DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT \
	-D__MAC_OS_X_VERSION_MIN_REQUIRED=110000 \
	-DPRODUCT_NAME=$(KEXT_NAME) \
	-DMODULE_VERSION=$(VERSION) \
	-DLILU_KEXTPATCH_SUPPORT=1

INCLUDES := \
	-isystem $(MKSDK)/Headers \
	-isystem $(LILU_INC) \
	-I$(COMMON_DIR) \
	-Idisplay \
	-I.

BASE_FLAGS := \
	-target x86_64-apple-macos11.0 \
	-Wall -Wextra -Werror -Os -g -MMD -MP \
	-nostdinc -fno-builtin -fno-common -fno-stack-protector -fno-jump-tables \
	-mkernel -mno-sse -mno-mmx -mno-80387 -mno-red-zone \
	-Wframe-larger-than=3072 -Werror=frame-larger-than \
	$(COMMON_DEFS) $(INCLUDES)

CFLAGS   := -std=c11 $(BASE_FLAGS)
CXXFLAGS := -std=c++17 $(BASE_FLAGS) \
	-fapple-kext -fno-exceptions -fno-rtti -fno-c++-static-destructors -fcheck-new

COMMON_C_SRCS := \
	$(COMMON_DIR)/gapu_abi_probe.c \
	$(COMMON_DIR)/gapu_asic.c \
	$(COMMON_DIR)/gapu_atom.c \
	$(COMMON_DIR)/gapu_codec_parse.c \
	$(COMMON_DIR)/gapu_dcn.c \
	$(COMMON_DIR)/gapu_dcn_adv.c \
	$(COMMON_DIR)/gapu_edid.c \
	$(COMMON_DIR)/gapu_fw.c \
	$(COMMON_DIR)/gapu_ih52.c \
	$(COMMON_DIR)/gapu_ip_norm.c \
	$(COMMON_DIR)/gapu_ipdisc.c \
	$(COMMON_DIR)/gapu_macho_scan.c \
	$(COMMON_DIR)/gapu_mem_policy.c \
	$(COMMON_DIR)/gapu_mode.c \
	$(COMMON_DIR)/gapu_pattern.c \
	$(COMMON_DIR)/gapu_psp13.c \
	$(COMMON_DIR)/gapu_smu13.c \
	$(COMMON_DIR)/gapu_vcn_rdecode.c \
	$(COMMON_DIR)/gapu_vfct.c

PLUGIN_CPP_SRCS := \
	kern_start.cpp \
	resolver.cpp \
	pci_owner.cpp \
	mode_policy.cpp \
	vbios_vfct.cpp \
	fw_store.cpp \
	hw_ip/ip_discovery.cpp \
	hw_ip/ih52_icm.cpp \
	hw_ip/smu13.cpp \
	hw_ip/psp13.cpp \
	hw_ip/gc_golden.cpp \
	power/power_mgr.cpp \
	mem/shared_ram.cpp \
	mem/vtrim.cpp \
	vcn/vcn3.cpp \
	vcn/vcn_userclient.cpp \
	display/agdc.cpp \
	display/dcn31.cpp \
	display/dcn31_adv.cpp \
	display/fb_latebind.cpp \
	display/display_controller.cpp \
	umd/cs_patch.cpp \
	umd/igpu_identity.cpp \
	probe/probe.cpp

KMOD_C_SRC := $(OBJ_DIR)/kmod_info.c
KMOD_OBJ   := $(OBJ_DIR)/kmod_info.o
LILU_OBJ   := $(OBJ_DIR)/lilu_plugin_start.o

COMMON_OBJS := $(patsubst $(COMMON_DIR)/%.c,$(OBJ_DIR)/common/%.o,$(COMMON_C_SRCS))
PLUGIN_OBJS := $(patsubst %.cpp,$(OBJ_DIR)/plugin/%.o,$(PLUGIN_CPP_SRCS))
OBJS        := $(KMOD_OBJ) $(LILU_OBJ) $(COMMON_OBJS) $(PLUGIN_OBJS)

ifeq ($(EMBED_FW),1)
FW_GEN_DIR ?= $(BUILD)/../fw/gen
FW_LICENSE ?= ../../build/fw/LICENSE.amdgpu
FW_GEN_S   := $(FW_GEN_DIR)/gapu_fw_blobs.S
FW_OBJ     := $(OBJ_DIR)/gapu_fw_blobs.o
CXXFLAGS   += -DGAPU_EMBED_FW=1 -I$(FW_GEN_DIR)
OBJS       += $(FW_OBJ)
endif

.PHONY: all check-deps clean

all: check-deps $(EXEC) $(PLIST_OUT)
ifeq ($(EMBED_FW),1)
	@test -f "$(FW_LICENSE)" || { echo "FAIL: missing $(FW_LICENSE) for EMBED_FW=1" >&2; exit 1; }
	@mkdir -p "$(RES_DIR)"
	cp "$(FW_LICENSE)" "$(RES_DIR)/LICENSE.amdgpu"
endif
ifeq ($(SIGN),1)
	@xattr -cr "$(BUNDLE)" 2>/dev/null || true
	codesign --force --sign - "$(BUNDLE)"
endif
	@echo "Built $(BUNDLE) (VERSION=$(VERSION), EMBED_FW=$(EMBED_FW), SIGN=$(SIGN))"

check-deps:
	@test -d "$(MKSDK)/Headers/IOKit" || { echo "FAIL: MacKernelSDK not found at $(MKSDK)" >&2; exit 1; }
	@test -f "$(LIBKMOD)" || { echo "FAIL: libkmod.a not found at $(LIBKMOD)" >&2; exit 1; }
	@test -f "$(LILU_START)" || { echo "FAIL: Lilu headers/plugin_start.cpp not found at $(LILU_DIR)" >&2; exit 1; }

$(OBJ_DIR) $(MACOS_DIR):
	@mkdir -p $@

$(KMOD_C_SRC): | $(OBJ_DIR)
	@printf '%s\n' \
		'#include <mach/mach_types.h>' \
		'extern kern_return_t $(KEXT_NAME)_kern_start(kmod_info_t *, void *);' \
		'extern kern_return_t $(KEXT_NAME)_kern_stop(kmod_info_t *, void *);' \
		'extern kern_return_t _start(kmod_info_t *, void *);' \
		'extern kern_return_t _stop(kmod_info_t *, void *);' \
		'__attribute__((visibility("default"))) KMOD_EXPLICIT_DECL($(BUNDLE_ID), "$(VERSION)", _start, _stop)' \
		'__private_extern__ kmod_start_func_t *_realmain = $(KEXT_NAME)_kern_start;' \
		'__private_extern__ kmod_stop_func_t *_antimain = $(KEXT_NAME)_kern_stop;' \
		'__private_extern__ int _kext_apple_cc = __APPLE_CC__;' > $@

$(KMOD_OBJ): $(KMOD_C_SRC)
	$(CC) $(CFLAGS) -c $< -o $@

$(LILU_OBJ): $(LILU_START) | $(OBJ_DIR)
	$(CXX) $(CXXFLAGS) -Wno-unused-parameter -Wno-deprecated-declarations -c $< -o $@

$(OBJ_DIR)/common/%.o: $(COMMON_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ_DIR)/plugin/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

ifeq ($(EMBED_FW),1)
$(FW_OBJ): $(FW_GEN_S) | $(OBJ_DIR)
	$(CC) -target x86_64-apple-macos11.0 -c $< -o $@
endif

$(EXEC): $(OBJS) | $(MACOS_DIR)
	$(KEXT_LD) -arch x86_64 -kext -macosx_version_min 11.0 \
		-o $@ $(OBJS) $(LIBKMOD) $(LIBKMOD_CPP)
	@echo "=== Undefined external symbols ($(KEXT_NAME)) ==="
	@$(KEXT_NM) -u $@
	@if $(KEXT_NM) -u $@ | grep -E 'IOFramebuffer|IOGraphics|IONDRV' >/dev/null 2>&1; then \
		echo "FAIL: BootKC Full-SIP violation — forbidden IOGraphicsFamily/IONDRVSupport import in $(KEXT_NAME)" >&2; \
		$(KEXT_NM) -u $@ | grep -E 'IOFramebuffer|IOGraphics|IONDRV' >&2; \
		exit 1; \
	fi

$(PLIST_OUT): Info.plist | $(MACOS_DIR)
	cp $< $@

clean:
	rm -rf $(BUILD)

-include $(OBJS:.o=.d)
