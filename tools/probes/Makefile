# SPDX-License-Identifier: MIT
# Native macOS GPU & media verification probes for GarnetAPU (Objective-C / C11).

CC     ?= clang
BUILD  ?= ../../build/probes
CFLAGS := -O2 -Wall -Wextra -Werror

PROBES := $(BUILD)/mtl_probe $(BUILD)/vcn_probe $(BUILD)/gl_probe

.PHONY: all clean

all: $(PROBES)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/mtl_probe: mtl_probe.m | $(BUILD)
	$(CC) $(CFLAGS) -fobjc-arc $< -framework Foundation -framework Metal -o $@

$(BUILD)/vcn_probe: vcn_probe.m | $(BUILD)
	$(CC) $(CFLAGS) -fobjc-arc $< -framework Foundation -framework CoreMedia -framework CoreVideo -framework VideoToolbox -o $@

$(BUILD)/gl_probe: gl_probe.m | $(BUILD)
	$(CC) $(CFLAGS) -DGL_SILENCE_DEPRECATION -fobjc-arc $< -framework Foundation -framework OpenGL -o $@

clean:
	rm -rf $(BUILD)
