#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Read-only macOS 26 Tahoe userspace GPU audit collector (pure Bash 3.2 + system tools).
# Collects OS build, SPDisplaysReporter strings/disassembly markers, and dyld_shared_cache
# exports for AMDRadeonX6000MTLDriver, AMDRadeonX6000GLDriver, AMDRadeonVADriver2, and AppleGVA.
# Never modifies any system file, kext, NVRAM, or EFI configuration.

set -euo pipefail

OUT_DIR="${1:-/tmp/garnetapu-userspace-audit}"
mkdir -p "$OUT_DIR"

echo "=== OS & Hardware Info ===" > "$OUT_DIR/summary.txt"
sw_vers >> "$OUT_DIR/summary.txt"
uname -a >> "$OUT_DIR/summary.txt"
sysctl -n hw.model >> "$OUT_DIR/summary.txt" 2>/dev/null || true

SP_BIN="/System/Library/SystemProfiler/SPDisplaysReporter.spreporter/Contents/MacOS/SPDisplaysReporter"
if [ -f "$SP_BIN" ]; then
    cp "$SP_BIN" "$OUT_DIR/SPDisplaysReporter"
    strings "$SP_BIN" | grep -E 'spdisplays_|VRAM|built-in|AAPL,slot-name|IOModel|ATY,' > "$OUT_DIR/spdisplays-strings.txt" 2>/dev/null || true
    if command -v otool >/dev/null 2>&1; then
        otool -tvV "$SP_BIN" > "$OUT_DIR/spdisplays-disasm.txt" 2>/dev/null || true
    fi
fi

# Locate active dyld_shared_cache (Tahoe x86_64h).
DSC=""
for cand in \
    /System/Volumes/Preboot/Cryptexes/OS/System/Library/dyld/dyld_shared_cache_x86_64h \
    /System/Library/dyld/dyld_shared_cache_x86_64h; do
    if [ -f "$cand" ]; then
        DSC="$cand"
        break
    fi
done
echo "DSC=${DSC:-NOT_FOUND}" >> "$OUT_DIR/summary.txt"

if [ -n "$DSC" ] && command -v dyld_info >/dev/null 2>&1; then
    for img in \
        "/System/Library/Extensions/AMDRadeonX6000MTLDriver.bundle/Contents/MacOS/AMDRadeonX6000MTLDriver" \
        "/System/Library/Extensions/AMDRadeonX6000GLDriver.bundle/Contents/MacOS/AMDRadeonX6000GLDriver" \
        "/System/Library/Extensions/AMDRadeonVADriver2.bundle/Contents/MacOS/AMDRadeonVADriver2" \
        "/System/Library/PrivateFrameworks/AppleGVA.framework/Versions/A/AppleGVA"; do
        base=$(basename "$img")
        dyld_info -exports "$img" > "$OUT_DIR/${base}.exports.txt" 2>/dev/null || true
    done
fi

# Standalone on-disk GLDriver bundle (lives outside dyld_shared_cache on macOS with its own AddrLib).
GL_BIN="/System/Library/Extensions/AMDRadeonX6000GLDriver.bundle/Contents/MacOS/AMDRadeonX6000GLDriver"
if [ -f "$GL_BIN" ]; then
    if command -v nm >/dev/null 2>&1; then
        nm -gU "$GL_BIN" | grep -E 'DetermineSwizzleMode|HwlComputePipeBankXor|Addr' > "$OUT_DIR/AMDRadeonX6000GLDriver.syms.txt" 2>/dev/null || true
    fi
    if command -v otool >/dev/null 2>&1; then
        otool -tvV "$GL_BIN" | grep -A 40 -E 'glrAMD_GFX10_DetermineSwizzleMode|HwlComputePipeBankXor' > "$OUT_DIR/AMDRadeonX6000GLDriver.swizzle.txt" 2>/dev/null || true
    fi
fi

# Capture non-mutating IORegistry GPU snapshot for baseline comparison.
ioreg -r -c IOPCIDevice -l > "$OUT_DIR/ioreg-pci.txt" 2>/dev/null || true

printf 'OK: read-only Tahoe userspace audit saved under %s\n' "$OUT_DIR"
