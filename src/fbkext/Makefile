# SPDX-License-Identifier: MIT
# Pure Makefile build for AMDGarnetAPUFramebuffer.kext (zero IONDRVSupport dependency).
# Supports both macOS native Xcode CLT and Linux x86_64-apple-darwin cross-compilation.

MAKEFLAGS += --no-builtin-rules
.SUFFIXES:

UNAME_S := $(shell uname -s)

CC       ?= clang
CXX      ?= clang++
BUILD    ?= ../../build/fbkext
MKSDK    ?= ../../third_party/MacKernelSDK

ifeq ($(UNAME_S),Darwin)
SIGN    ?= 1
KEXT_NM ?= $(shell xcrun -f nm 2>/dev/null || command -v llvm-nm || echo nm)
KEXT_LD ?= $(shell xcrun -f ld 2>/dev/null || echo ld)
else
SIGN    ?= 0
KEXT_NM ?= $(shell command -v llvm-nm || command -v x86_64-apple-darwin-nm || echo nm)
KEXT_LD ?= $(shell command -v x86_64-apple-darwin-ld || echo x86_64-apple-darwin-ld)
endif

KEXT_NAME := AMDGarnetAPUFramebuffer
BUNDLE_ID := org.garnetapu.AMDGarnetAPUFramebuffer
VERSION   := 0.1.0

BUNDLE    := $(BUILD)/$(KEXT_NAME).kext
CONTENTS  := $(BUNDLE)/Contents
MACOS_DIR := $(CONTENTS)/MacOS
EXEC      := $(MACOS_DIR)/$(KEXT_NAME)
PLIST_OUT := $(CONTENTS)/Info.plist
OBJ_DIR   := $(BUILD)/obj

COMMON_DIR := ../common

LIBKMOD     := $(MKSDK)/Library/x86_64/libkmod.a
LIBKMOD_CPP := $(wildcard $(MKSDK)/Library/x86_64/libkmodc++.a)

COMMON_DEFS := \
	-DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT \
	-D__MAC_OS_X_VERSION_MIN_REQUIRED=110000

INCLUDES := \
	-isystem $(MKSDK)/Headers \
	-I$(COMMON_DIR) \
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
	$(COMMON_DIR)/gapu_edid.c

FBKEXT_CPP_SRCS := \
	agdc.cpp \
	display_controller.cpp \
	framebuffer.cpp

KMOD_C_SRC := $(OBJ_DIR)/kmod_info.c
KMOD_OBJ   := $(OBJ_DIR)/kmod_info.o

COMMON_OBJS := $(patsubst $(COMMON_DIR)/%.c,$(OBJ_DIR)/common/%.o,$(COMMON_C_SRCS))
FBKEXT_OBJS := $(patsubst %.cpp,$(OBJ_DIR)/fbkext/%.o,$(FBKEXT_CPP_SRCS))
OBJS        := $(KMOD_OBJ) $(COMMON_OBJS) $(FBKEXT_OBJS)

.PHONY: all check-deps clean

all: check-deps $(EXEC) $(PLIST_OUT)
ifeq ($(SIGN),1)
	@xattr -cr "$(BUNDLE)" 2>/dev/null || true
	codesign --force --sign - "$(BUNDLE)"
endif
	@echo "Built $(BUNDLE) (VERSION=$(VERSION), SIGN=$(SIGN))"

check-deps:
	@test -d "$(MKSDK)/Headers/IOKit/graphics" || { echo "FAIL: MacKernelSDK graphics headers not found at $(MKSDK)" >&2; exit 1; }
	@test -f "$(LIBKMOD)" || { echo "FAIL: libkmod.a not found at $(LIBKMOD)" >&2; exit 1; }

$(OBJ_DIR) $(MACOS_DIR):
	@mkdir -p $@

$(KMOD_C_SRC): | $(OBJ_DIR)
	@printf '%s\n' \
		'#include <mach/mach_types.h>' \
		'extern kern_return_t _start(kmod_info_t *, void *);' \
		'extern kern_return_t _stop(kmod_info_t *, void *);' \
		'__attribute__((visibility("default"))) KMOD_EXPLICIT_DECL($(BUNDLE_ID), "$(VERSION)", _start, _stop)' \
		'__private_extern__ kmod_start_func_t *_realmain = 0;' \
		'__private_extern__ kmod_stop_func_t *_antimain = 0;' \
		'__private_extern__ int _kext_apple_cc = __APPLE_CC__;' > $@

$(KMOD_OBJ): $(KMOD_C_SRC)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ_DIR)/common/%.o: $(COMMON_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ_DIR)/fbkext/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(EXEC): $(OBJS) | $(MACOS_DIR)
	$(KEXT_LD) -arch x86_64 -kext -macosx_version_min 11.0 \
		-o $@ $(OBJS) $(LIBKMOD) $(LIBKMOD_CPP)
	@echo "=== Checking zero IONDRVSupport dependency ($(KEXT_NAME)) ==="
	@if $(KEXT_NM) -u $@ | grep -qi "IONDRV"; then \
		echo "FAIL: forbidden IONDRVSupport symbol detected!" >&2; \
		exit 1; \
	fi
	@echo "OK: zero IONDRVSupport imports verified"

$(PLIST_OUT): Info.plist | $(MACOS_DIR)
	cp $< $@

clean:
	rm -rf $(BUILD)

-include $(OBJS:.o=.d)
