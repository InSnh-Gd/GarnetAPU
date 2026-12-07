#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Pure Bash 3.2 macOS read-only hardware probe collector for GarnetAPU (-gapuprobe).
# Zero Python or Homebrew dependencies; never touches Garnet test roots or EFI configs.
#
# Usage:
#   tools/probe-collect.sh [out-dir] [--check-nvram]

set -euo pipefail

OUT_DIR="/Users/Shared/GarnetAPUTest/probe-$(date +%Y%m%d-%H%M%S)"
CHECK_NVRAM=0

for arg in "$@"; do
    case "$arg" in
        --check-nvram) CHECK_NVRAM=1 ;;
        -h|--help)
            printf 'Usage: %s [out-dir] [--check-nvram]\n' "$0" >&2
            exit 2
            ;;
        *) OUT_DIR="$arg" ;;
    esac
done

mkdir -p "$OUT_DIR"

{
    echo "=== OS & Hardware ==="
    sw_vers
    uname -a
    sysctl -n hw.model 2>/dev/null || true
    sysctl -n machdep.cpu.brand_string 2>/dev/null || true
    sysctl -n hw.memsize 2>/dev/null || true
    echo "=== Boot Args ==="
    nvram boot-args 2>/dev/null || true
} > "$OUT_DIR/system-info.txt"

echo "=== Capturing GapuProbe IORegistry properties ==="
ioreg -r -c IOPCIDevice -l > "$OUT_DIR/ioreg-pci-full.txt" 2>/dev/null || true
grep -n -E 'GapuProbe,|GarnetAPU|vendor-id|device-id|revision-id|class-code|built-in|ATY,' \
    "$OUT_DIR/ioreg-pci-full.txt" > "$OUT_DIR/gapu-probe-props.txt" 2>/dev/null || true

echo "=== Capturing ACPI VFCT presence & IODTNVRAM summary ==="
ioreg -r -c AppleACPIPlatformExpert -d 2 -l | grep -n -E 'VFCT|ACPI Tables' \
    > "$OUT_DIR/acpi-vfct-check.txt" 2>/dev/null || true
ioreg -r -c IODTNVRAM -l > "$OUT_DIR/iodtnvram-readonly.txt" 2>/dev/null || true

echo "=== Capturing GarnetAPU kernel log lines (last 15m) ==="
log show --last 15m --predicate 'eventMessage CONTAINS "gapu"' --style compact \
    > "$OUT_DIR/kernel-log.txt" 2>/dev/null || true

if [ "$CHECK_NVRAM" -eq 1 ]; then
    # Safe, idempotent userspace WriteFlash check with immediate cleanup.
    TEST_KEY="GarnetAPUProbeTest"
    TEST_VAL="ok-$(date +%s)"
    {
        echo "=== Userspace NVRAM Write/Readback/Delete Test ==="
        if sudo nvram "${TEST_KEY}=${TEST_VAL}" 2>&1; then
            readback=$(nvram "${TEST_KEY}" 2>&1 || true)
            echo "READBACK: $readback"
            sudo nvram -d "${TEST_KEY}" 2>&1 || true
            echo "CLEANUP: done (reboot-persistence requires checking across a reboot)"
        else
            echo "WRITE_FAILED (likely emulated NVRAM or SIP/permission restriction)"
        fi
    } > "$OUT_DIR/nvram-test.txt"
fi

printf 'OK: hardware probe bundle saved to %s\n' "$OUT_DIR"
printf 'Key files:\n  - %s/system-info.txt\n  - %s/gapu-probe-props.txt\n  - %s/kernel-log.txt\n' \
    "$OUT_DIR" "$OUT_DIR" "$OUT_DIR"
