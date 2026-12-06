# SPDX-License-Identifier: MIT
# Standalone macOS Xcode CLT / clang build for GarnetAPU.app + GarnetAPUVideoDecoder.appex
# Full-SIP / Sealed-SSV AV1 & VP9 MediaExtension talking to AMDGarnetAPUVcnUserClient.

MAKEFLAGS += --no-builtin-rules
.SUFFIXES:

UNAME_S := $(shell uname -s)
ifneq ($(UNAME_S),Darwin)
$(warning src/mediaext/Makefile targets macOS 15+ Xcode CLT; host is $(UNAME_S))
endif

CC       ?= clang
CXX      ?= clang++
CODESIGN ?= codesign
PLUGINKIT ?= pluginkit
SIGN_ID  ?= -
ARCH     ?= x86_64
MACOS_MIN ?= 15.0

BUILD       ?= ../../build/mediaext
COMMON_DIR  := ../common

APP_NAME    := GarnetAPU
APP_BUNDLE  := $(BUILD)/$(APP_NAME).app
APP_BIN     := $(APP_BUNDLE)/Contents/MacOS/$(APP_NAME)
APP_PLIST   := $(APP_BUNDLE)/Contents/Info.plist
APP_ENT     := GarnetAPUApp/GarnetAPUApp.entitlements

APPEX_NAME   := GarnetAPUVideoDecoder
APPEX_BUNDLE := $(APP_BUNDLE)/Contents/PlugIns/$(APPEX_NAME).appex
APPEX_BIN    := $(APPEX_BUNDLE)/Contents/MacOS/$(APPEX_NAME)
APPEX_PLIST  := $(APPEX_BUNDLE)/Contents/Info.plist
APPEX_ENT    := GarnetAPUVideoDecoder/GarnetAPUVideoDecoder.entitlements

OBJ_DIR := $(BUILD)/obj

BASE_WARN := -Wall -Wextra -Werror -O2 -g
COMMON_CFLAGS := -std=c11 -arch $(ARCH) -mmacosx-version-min=$(MACOS_MIN) \
	$(BASE_WARN) -I$(COMMON_DIR)
OBJC_FLAGS := -arch $(ARCH) -mmacosx-version-min=$(MACOS_MIN) \
	-fobjc-arc $(BASE_WARN) -I$(COMMON_DIR)
OBJCXX_FLAGS := -std=c++17 -arch $(ARCH) -mmacosx-version-min=$(MACOS_MIN) \
	-fobjc-arc $(BASE_WARN) -I$(COMMON_DIR)

APP_FRAMEWORKS := -framework Foundation -framework AppKit
APPEX_FRAMEWORKS := \
	-framework Foundation \
	-framework CoreFoundation \
	-framework CoreMedia \
	-framework CoreVideo \
	-framework IOSurface \
	-framework IOKit \
	-framework ExtensionFoundation \
	-framework MediaExtension

APP_OBJS := $(OBJ_DIR)/app_main.o
APPEX_OBJS := \
	$(OBJ_DIR)/gapu_codec_parse.o \
	$(OBJ_DIR)/GapuVcnClient.o \
	$(OBJ_DIR)/GapuVideoDecoder.o \
	$(OBJ_DIR)/appex_main.o

.PHONY: all app appex sign register unregister clean

all: app appex sign

app: $(APP_BIN) $(APP_PLIST)
appex: $(APPEX_BIN) $(APPEX_PLIST)

$(OBJ_DIR) $(dir $(APP_BIN)) $(dir $(APPEX_BIN)):
	@mkdir -p $@

$(OBJ_DIR)/app_main.o: GarnetAPUApp/main.m | $(OBJ_DIR)
	$(CC) $(OBJC_FLAGS) -c $< -o $@

$(APP_BIN): $(APP_OBJS) | $(dir $(APP_BIN))
	$(CC) -arch $(ARCH) -mmacosx-version-min=$(MACOS_MIN) $(APP_OBJS) $(APP_FRAMEWORKS) -o $@

$(APP_PLIST): GarnetAPUApp/Info.plist | $(dir $(APP_BIN))
	cp $< $@

$(OBJ_DIR)/gapu_codec_parse.o: $(COMMON_DIR)/gapu_codec_parse.c $(COMMON_DIR)/gapu_codec_parse.h | $(OBJ_DIR)
	$(CC) $(COMMON_CFLAGS) -c $< -o $@

$(OBJ_DIR)/GapuVcnClient.o: GarnetAPUVideoDecoder/GapuVcnClient.mm GarnetAPUVideoDecoder/GapuVcnClient.h $(COMMON_DIR)/gapu_vcn_uapi.h | $(OBJ_DIR)
	$(CXX) $(OBJCXX_FLAGS) -c $< -o $@

$(OBJ_DIR)/GapuVideoDecoder.o: GarnetAPUVideoDecoder/GapuVideoDecoder.mm GarnetAPUVideoDecoder/GapuVideoDecoder.h GarnetAPUVideoDecoder/GapuVcnClient.h $(COMMON_DIR)/gapu_codec_parse.h $(COMMON_DIR)/gapu_vcn_uapi.h | $(OBJ_DIR)
	$(CXX) $(OBJCXX_FLAGS) -c $< -o $@

$(OBJ_DIR)/appex_main.o: GarnetAPUVideoDecoder/main.m | $(OBJ_DIR)
	$(CC) $(OBJC_FLAGS) -c $< -o $@

$(APPEX_BIN): $(APPEX_OBJS) | $(dir $(APPEX_BIN))
	$(CXX) -arch $(ARCH) -mmacosx-version-min=$(MACOS_MIN) \
		-fobjc-arc $(APPEX_OBJS) $(APPEX_FRAMEWORKS) -o $@

$(APPEX_PLIST): GarnetAPUVideoDecoder/Info.plist | $(dir $(APPEX_BIN))
	cp $< $@

sign: app appex
	$(CODESIGN) --force --sign "$(SIGN_ID)" --entitlements $(APPEX_ENT) "$(APPEX_BUNDLE)"
	$(CODESIGN) --force --sign "$(SIGN_ID)" --entitlements $(APP_ENT) "$(APP_BUNDLE)"
	@echo "Signed $(APP_BUNDLE) + $(APPEX_BUNDLE)"

register: sign
	$(PLUGINKIT) -a "$(APPEX_BUNDLE)"
	$(PLUGINKIT) -e use -i org.garnetapu.GarnetAPUApp.VideoDecoder

unregister:
	-$(PLUGINKIT) -r "$(APPEX_BUNDLE)"

clean:
	rm -rf "$(BUILD)"
