#!/usr/bin/env python3
"""Phase 0 offline macOS 26 Tahoe symbol/binary and firmware-lock auditor for GarnetAPU."""

from __future__ import annotations

import argparse
import json
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

PHASE0_TARGETS = {
    "AMDRadeonX6000HWLibs": [
        "_ttl_initialize",
        "_ttlSetDeviceCapabilityEntry",
        "_IpiGetDiscoveryInfo",
        "_gc_get_hw_version",
        "_psp_asic_type_init",
        "_psp_cmd_km_submit",
        "_smu_sw_init",
        "_smu_hw_init",
        "_Phw_SwSmu_PowerGateVcn",
        "_vm_10_3_3_hw_init",
        "_vm_10_1_get_uma_physical_fb_offset",
        "_gc_10_3_1_initialize_utcl2_bypass_groups",
        "_gc_10_1_cp_dma_copy",
        "_mmhub_2_3_0_initialize_registers",
        "_sdma_5_2_3_ucode",
        "__ZN14AmdTtlServices11getFirmwareEPKcP10_TtlFwInfo",
    ],
    "AMDRadeonX6000HWServices": [
        "__ZN38AMDRadeonX6000_AMDRadeonHWServicesNavi16getMatchPropertyEv",
        "__ZN38AMDRadeonX6000_AMDRadeonHWServicesSWIP18createTtlInterfaceEP11IOPCIDevice",
    ],
    "AMDRadeonX6000": [
        "__ZN37AMDRadeonX6000_AMDGraphicsAccelerator19populateAccelConfigEP13IOAccelConfig",
        "__ZN37AMDRadeonX6000_AMDGraphicsAccelerator17createHWInterfaceEP11IOPCIDevice",
        "__ZN28AMDRadeonX6000_AMDRTHardware12getHWChannelE18_eAMD_CHANNEL_TYPE11SS_PRIORITYj",
        "__ZN27AMDRadeonX6000_AMDHWDisplay14getDisplayInfoEjbbPvP17_FRAMEBUFFER_INFO",
        "__ZN27AMDRadeonX6000_AMDHWDisplay13detectBuiltInEv",
        "__ZN26AMDRadeonX6000_AMDHWMemory12initVRAMInfoEv",
        "__ZN26AMDRadeonX6000_AMDHWMemory17enableAllocationsEv",
        "__ZN26AMDRadeonX6000_AMDHWMemory19allocateLargeBlocksE",
        "__ZN26AMDRadeonX6000_AMDHWMemory21allocateNonContiguousE",
        "__ZN26AMDRadeonX6000_AMDHWMemory17adjustVRAMAddressEy",
        "__ZN32AMDRadeonX6000_AMDAccelVidMemory13allocPhysicalEv",
        "__ZN32AMDRadeonX6000_AMDAccelVidMemory15deallocPhysicalEv",
        "__ZN32AMDRadeonX6000_AMDAccelVidMemory18getPhysicalSegmentEyPy",
        "__ZN26AMDRadeonX6000_AMDGFX10VMM11getPTEValueE",
        "__ZN29AMDRadeonX6000_AMDGFX10HWGart13getEntryValueEy",
        "__ZN29AMDRadeonX6000_AMDMMHub_2_1_115fillVMRegistersE",
        "__ZN32AMDRadeonX6000_AMDNavi23Hardware11collect_stbEP10AmdStbInfo",
        "__ZN35AMDRadeonX6000_AMDAccelEventMachine12waitForStampEijPj",
        "__ZNK36AMDRadeonX6000_AMDAccelResourceAddr221shouldAllocScanoutDccEjjjj",
    ],
    "AMDRadeonX6000Framebuffer": [
        "__ZN35AMDRadeonX6000_AmdRadeonFramebuffer5startEP9IOService",
        "AmdGpuWrangler",
        "__ZN30AMDRadeonX6000_AmdAgdcServices24vendor_doDeviceAttributeE",
    ],
    "IOAcceleratorFamily2": [
        "__ZN13IOAccelMemory12testAllEventEv",
        "__ZN13IOAccelMemory21pruneOrphanedMappingsEv",
        "__ZN21IOAccelDisplayMachine17found_framebufferEP13IOFramebuffer",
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

BUNDLE_MAP = {
    "AMDRadeonX6000HWLibs": "com.apple.kext.AMDRadeonX6000HWLibs",
    "AMDRadeonX6000HWServices": "com.apple.kext.AMDRadeonX6000HWServices",
    "AMDRadeonX6000": "com.apple.kext.AMDRadeonX6000",
    "AMDRadeonX6000Framebuffer": "com.apple.kext.AMDRadeonX6000Framebuffer",
    "IOAcceleratorFamily2": "com.apple.iokit.IOAcceleratorFamily2",
}


def _is_hex(value: object, length: int) -> bool:
    return isinstance(value, str) and len(value) == length and all(c in "0123456789abcdef" for c in value)


def check_firmware_lock(lock_path: Path) -> int:
    data = json.loads(lock_path.read_text(encoding="utf-8"))
    if data.get("schema_version") != 1:
        print(f"FAIL: unexpected schema_version in {lock_path}", file=sys.stderr)
        return 1
    if not _is_hex(data.get("commit"), 40):
        print(f"FAIL: unpinned or invalid commit in {lock_path}: {data.get('commit')}", file=sys.stderr)
        return 1
    if not _is_hex(data.get("license_sha256"), 64):
        print(f"FAIL: invalid license_sha256 in {lock_path}", file=sys.stderr)
        return 1
    profiles = data.get("profiles", {})
    total_files = 0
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
        for entry in files:
            if not _is_hex(entry.get("sha256"), 64):
                print(f"FAIL: invalid sha256 for {entry.get('path')} in {req}", file=sys.stderr)
                return 1
            if not isinstance(entry.get("size"), int) or entry["size"] <= 0:
                print(f"FAIL: invalid size for {entry.get('path')} in {req}", file=sys.stderr)
                return 1
            total_files += 1
    print(f"OK: {lock_path.name} pinned at {data['commit'][:12]} with {total_files} verified blob entries")
    return 0


def print_checklist() -> int:
    print("GarnetAPU Phase 0 Audit Checklist (macOS 26.x Tahoe):")
    for module, needles in PHASE0_TARGETS.items():
        print(f"\n[{module}]")
        for s in needles:
            print(f"  - {s}")
    return 0


def _extract_fileset_symbols(raw: bytes) -> dict[str, list[str]] | None:
    if len(raw) < 32:
        return None
    magic, _, _, filetype, ncmds, _, _, _ = struct.unpack_from("<IIIIIIII", raw, 0)
    if magic != 0xFEEDFACF or filetype != 12:  # MH_MAGIC_64 + MH_FILESET
        return None

    entries: dict[str, int] = {}
    off = 32
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", raw, off)
        if cmd == 0x80000035:  # LC_FILESET_ENTRY
            _, fileoff, entry_id_off, _ = struct.unpack_from("<QQII", raw, off + 8)
            end = raw.index(b"\x00", off + entry_id_off)
            entries[raw[off + entry_id_off : end].decode("utf-8", "replace")] = fileoff
        off += cmdsize

    wanted_bundles = set(BUNDLE_MAP.values())
    out: dict[str, list[str]] = {}
    for bundle_id, fileoff in entries.items():
        if bundle_id not in wanted_bundles:
            continue
        _, _, _, _, m_ncmds, _, _, _ = struct.unpack_from("<IIIIIIII", raw, fileoff)
        moff = fileoff + 32
        symoff = nsyms = stroff = strsize = 0
        for _ in range(m_ncmds):
            cmd, cmdsize = struct.unpack_from("<II", raw, moff)
            if cmd == 0x2:  # LC_SYMTAB
                symoff, nsyms, stroff, strsize = struct.unpack_from("<IIII", raw, moff + 8)
            moff += cmdsize
        syms: list[str] = []
        for i in range(nsyms):
            n_strx, n_type, _, _, _ = struct.unpack_from("<IBBHQ", raw, symoff + i * 16)
            if n_strx == 0 or n_strx >= strsize or (n_type & 0x0E) != 0x0E:
                continue
            send = raw.index(b"\x00", stroff + n_strx)
            syms.append(raw[stroff + n_strx : send].decode("utf-8", "replace"))
        out[bundle_id] = syms
    return out


def scan_binary(path: Path, as_json: bool) -> int:
    if not path.is_file():
        print(f"ERROR: file not found: {path}", file=sys.stderr)
        return 2

    raw = path.read_bytes()
    fileset_syms = _extract_fileset_symbols(raw)

    haystack = ""
    if fileset_syms is None:
        nm_bin = shutil.which("llvm-nm") or shutil.which("nm")
        if nm_bin:
            proc = subprocess.run([nm_bin, "-gU", str(path)], capture_output=True, text=True)
            if proc.returncode == 0 and proc.stdout:
                haystack = proc.stdout

    report: dict[str, dict[str, bool]] = {}
    for module, needles in PHASE0_TARGETS.items():
        hits: dict[str, bool] = {}
        if fileset_syms is not None and module in BUNDLE_MAP:
            bundle_syms = fileset_syms.get(BUNDLE_MAP[module], [])
            for needle in needles:
                hits[needle] = any(needle in s for s in bundle_syms)
        else:
            for needle in needles:
                hits[needle] = (needle in haystack) or (needle.encode("ascii") in raw)
        report[module] = hits

    if as_json:
        print(json.dumps(report, indent=2))
    else:
        mode = "Mach-O MH_FILESET LC_SYMTAB" if fileset_syms is not None else "raw/nm"
        print(f"Scanned {path.name} ({mode}):")
        for module, hits in report.items():
            matched = sum(1 for v in hits.values() if v)
            print(f"{module}: {matched}/{len(hits)} markers present")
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
