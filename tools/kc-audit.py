#!/usr/bin/env python3
"""Phase 0 offline macOS 26 Tahoe symbol/binary and firmware-lock auditor for GarnetAPU."""

from __future__ import annotations

import argparse
import json
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

PHASE0_TARGETS = {
    "AMDRadeonX6000HWLibs": [
        "_ttl_initialize",
        "_IpiGetDiscoveryInfo",
        "_psp_asic_type_init",
        "_smu_sw_init",
        "_smu_hw_init",
        "_Phw_SwSmu_PowerGateVcn",
        "_vm_10_3_3_hw_init",
        "_vm_10_1_get_uma_physical_fb_offset",
        "_gc_10_3_1_initialize_utcl2_bypass_groups",
        "__ZN14AmdTtlServices11getFirmwareEPKcP10_TtlFwInfo",
    ],
    "AMDRadeonX6000": [
        "__ZN26AMDRadeonX6000_AMDHardware12getHWChannelEjj",
        "__ZN26AMDRadeonX6000_AMDHWDisplay14getDisplayInfoE",
        "__ZN26AMDRadeonX6000_AMDHWMemory19allocateLargeBlocksE",
        "__ZN26AMDRadeonX6000_AMDHWMemory21allocateNonContiguousE",
        "__ZN32AMDRadeonX6000_AMDAccelVidMemory13allocPhysicalEv",
        "__ZN29AMDRadeonX6000_AMDMMHub_2_0_015fillVMRegistersE",
        "AMDAccelSysMemory",
        "makeResident",
        "waitForStamp",
    ],
    "AMDRadeonX6000Framebuffer": [
        "__ZN35AMDRadeonX6000_AmdRadeonFramebuffer5startEP9IOService",
        "AmdGpuWrangler",
    ],
    "IOAcceleratorFamily2": [
        "pruneOrphanedMappings",
        "testAllEvent",
    ],
    "Userspace_DSC_Targets": [
        "HwlComputePipeBankXor",
        "isLowPower",
        "recommendedMaxWorkingSetSize",
        "newTextureWithDescriptor",
        "AVD_CreateAVDAccelerator",
        "spdisplays_builtin",
        "spdisplays_vram_shared",
    ],
}


def check_firmware_lock(lock_path: Path) -> int:
    data = json.loads(lock_path.read_text(encoding="utf-8"))
    if data.get("schema_version") != 1:
        print(f"FAIL: unexpected schema_version in {lock_path}", file=sys.stderr)
        return 1
    profiles = data.get("profiles", {})
    for req in ("gc_10_3_6", "gc_10_3_7"):
        if req not in profiles:
            print(f"FAIL: missing profile {req}", file=sys.stderr)
            return 1
        files = profiles[req].get("files", [])
        roles = {f["role"] for f in files}
        needed = {
            "gc_ce", "gc_pfp", "gc_me", "gc_mec", "gc_mec2", "gc_rlc",
            "psp_toc", "psp_ta", "sdma", "vcn", "dmcub",
        }
        missing = sorted(needed - roles)
        if missing:
            print(f"FAIL: profile {req} missing roles: {missing}", file=sys.stderr)
            return 1
    print(f"OK: {lock_path.name} defines {len(profiles)} valid profiles (gc_10_3_6, gc_10_3_7)")
    return 0


def print_checklist() -> int:
    print("GarnetAPU Phase 0 Audit Checklist (macOS 26.x Tahoe):")
    for module, needles in PHASE0_TARGETS.items():
        print(f"\n[{module}]")
        for s in needles:
            print(f"  - {s}")
    return 0


def scan_binary(path: Path, as_json: bool) -> int:
    if not path.is_file():
        print(f"ERROR: file not found: {path}", file=sys.stderr)
        return 2

    nm_bin = shutil.which("llvm-nm") or shutil.which("nm")
    haystack = ""
    if nm_bin:
        proc = subprocess.run([nm_bin, "-gU", str(path)], capture_output=True, text=True)
        if proc.returncode == 0 and proc.stdout:
            haystack = proc.stdout

    # Fallback raw ASCII search for Mach-O filesets or stripped binaries.
    raw = path.read_bytes()
    report: dict[str, dict[str, bool]] = {}
    for module, needles in PHASE0_TARGETS.items():
        hits: dict[str, bool] = {}
        for needle in needles:
            found = (needle in haystack) or (needle.encode("ascii") in raw)
            hits[needle] = found
        report[module] = hits

    if as_json:
        print(json.dumps(report, indent=2))
    else:
        for module, hits in report.items():
            matched = sum(1 for v in hits.values() if v)
            print(f"{module}: {matched}/{len(hits)} markers present in {path.name}")
            for k, v in hits.items():
                print(f"  [{'HIT' if v else '---'}] {k}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--checklist", action="store_true", help="Print Phase 0 Tahoe 26 audit checklist")
    parser.add_argument("--check-lock", action="store_true", help="Validate deps/firmware.lock.json")
    parser.add_argument("--scan-binary", type=Path, help="Scan a macOS 26 KC/kext/Mach-O binary for Phase 0 symbols")
    parser.add_argument("--json", action="store_true", help="Emit scan results as JSON")
    args = parser.parse_args()

    rc = 0
    if args.check_lock:
        rc |= check_firmware_lock(ROOT / "deps" / "firmware.lock.json")
    if args.checklist:
        rc |= print_checklist()
    if args.scan_binary is not None:
        rc |= scan_binary(args.scan_binary, args.json)
    if not (args.check_lock or args.checklist or args.scan_binary):
        parser.print_help()
    return rc


if __name__ == "__main__":
    raise SystemExit(main())
