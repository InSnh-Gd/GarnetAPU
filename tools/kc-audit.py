#!/usr/bin/env python3
"""Offline macOS 26 Tahoe / macOS 15 Sequoia symbol, KC diff, and firmware-lock auditor for GarnetAPU."""

from __future__ import annotations

import argparse
import json
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

OS_PROFILES = {
    "tahoe": {
        "label": "macOS 26.x Tahoe (Darwin 25.x)",
        "min_darwin": 25,
        "notes": "Verified baseline: 25G332 BootKC + SysKC + DSC (100% BootKC single-kext).",
    },
    "sequoia": {
        "label": "macOS 15.x Sequoia (Darwin 24.x)",
        "min_darwin": 24,
        "notes": "Multi-OS target: verify shifted struct offsets via gapu_abi_probe and compare KC symbols with --diff.",
    },
}

PHASE0_TARGETS = {
    "AMDRadeonX6000HWLibs": [
        "_gc_get_hw_version",
        "_create_discovery_tbl",
        "_ipconfig_get_ip_discovery_info",
        "__ZN14AmdTtlServices10initializeEP30_TtlLibraryInitializationInput",
        "_ttlSetInternalRevisionId",
        "_ttlSetExternalRevisionId",
        "_ttlSetDeviceCapabilityEntry",
        "_IpiSetFwEntry",
        "__ZN14AmdTtlServices20icmRegisterInterruptEPvP29_TtlIcmRegisterInterruptInputP30_TtlIcmRegisterInterruptOutput",
        "__ZN14AmdTtlServices22icmUnregisterInterruptEPvP31_TtlIcmUnregisterInterruptInput",
        "__ZN14AmdTtlServices11getFirmwareEPKcP10_TtlFwInfo",
        "_psp_sw_init",
        "_psp_hw_init",
        "_psp_hw_exit",
        "_psp_asic_type_init",
        "_psp_allocate_private_mem",
        "_psp_cmd_km_submit",
        "_psp_full_asic_reset",
        "_gc_cos_alloc_mem_handle",
        "_gc_fw_autoload_is_completed",
        "_sdma_5_2_1_fw_autoload_is_completed",
        "_sdma_5_2_fw_autoload_is_completed",
        "_smu_sw_init",
        "_smu_hw_init",
        "_smu_hw_exit",
        "_smu_sw_exit",
        "_Phw_SwSmu_PowerGateVcn",
        "_vm_10_1_get_uma_physical_fb_offset",
        "_gc_10_3_1_initialize_utcl2_bypass_groups",
        "_mmhub_2_3_0_initialize_registers",
    ],
    "AMDRadeonX6000HWServices": [
        "__ZN38AMDRadeonX6000_AMDRadeonHWServicesSWIP18createTtlInterfaceEP11IOPCIDevice",
        "__ZN38AMDRadeonX6000_AMDRadeonHWServicesNavi16getMatchPropertyEv",
    ],
    "AMDRadeonX6000": [
        "__ZN37AMDRadeonX6000_AMDGraphicsAccelerator19populateAccelConfigEP13IOAccelConfig",
        "__ZN37AMDRadeonX6000_AMDGraphicsAccelerator17createHWInterfaceEP11IOPCIDevice",
        "__ZN37AMDRadeonX6000_AMDGraphicsAccelerator16internalDidSleepEv",
        "__ZN37AMDRadeonX6000_AMDGraphicsAccelerator15internalDidWakeEv",
        "__ZN26AMDRadeonX6000_AMDHardware8willWakeEv",
        "__ZN26AMDRadeonX6000_AMDHardware12getHWChannelE20_eAMD_HW_ENGINE_TYPE18_eAMD_HW_RING_TYPE",
        "__ZN32AMDRadeonX6000_AMDAccelCPContext13setGPURestartEv",
        "__ZN33AMDRadeonX6000_AMDHWAlignManager224getPreferredSwizzleMode2EP33_ADDR2_COMPUTE_SURFACE_INFO_INPUT",
        "__ZN27AMDRadeonX6000_AMDHWDisplay13detectBuiltInEv",
        "__ZN26AMDRadeonX6000_AMDHWMemory12initVRAMInfoEv",
        "__ZN26AMDRadeonX6000_AMDHWMemory19allocateLargeBlocksEP16AMDMemoryElementyyy15_eOP_ORIGINATOR9_eOP_TYPEb",
        "__ZN26AMDRadeonX6000_AMDHWMemory21allocateNonContiguousEP16AMDMemoryElementyyyybby15_eOP_ORIGINATOR9_eOP_TYPE",
        "__ZN26AMDRadeonX6000_AMDHWMemory21allocateNonContiguousEP16AMDMemoryElementyy28_eAMD_MEMORY_ALLOCATION_TYPEbby15_eOP_ORIGINATOR9_eOP_TYPE",
        "__ZN26AMDRadeonX6000_AMDHWMemory17adjustVRAMAddressEy",
        "__ZN32AMDRadeonX6000_AMDAccelVidMemory13allocPhysicalEv",
        "__ZN32AMDRadeonX6000_AMDAccelVidMemory15deallocPhysicalEv",
        "__ZN32AMDRadeonX6000_AMDAccelVidMemory18getPhysicalSegmentEyPy",
        "__ZN26AMDRadeonX6000_AMDGFX10VMM11getPTEValueE15eAMD_VMPT_LEVELyN24AMDRadeonX6000_IAMDHWVMM10VmMapFlagsEj",
        "__ZN29AMDRadeonX6000_AMDMMHub_2_1_115fillVMRegistersEP25AMD_GFX10_VM_REGS_PER_HUB",
        "__ZN32AMDRadeonX6000_AMDNavi23Hardware11collect_stbEP10AmdStbInfo",
        "__ZN35AMDRadeonX6000_AMDAccelEventMachine12waitForStampEijPj",
        "__ZNK36AMDRadeonX6000_AMDAccelResourceAddr221shouldAllocScanoutDccEjjjj",
        "__ZN36AMDRadeonX6000_AMDAccelResourceAddr240determineMaskMemoryAllocBytesForDccAddr2EjRjPK31_AMD_MASK_SURFACE_BUFFER_PARAMS",
        "__ZN32AMDRadeonX6000_AMDVCN2DecChannel27commitIndirectCommandBufferEP30AMD_SUBMIT_COMMAND_BUFFER_INFO",
        "__ZN36AMDRadeonX6000_AMDVCN3UnifiedChannel27commitIndirectCommandBufferEP30AMD_SUBMIT_COMMAND_BUFFER_INFO",
        "__ZN24AMDRadeonX6000_AMDHWGart3addEP18IOMemoryDescriptorPyj15_eOP_ORIGINATOR9_eOP_TYPEbb",
        "__ZN24AMDRadeonX6000_AMDHWGart6removeEP18IOMemoryDescriptory",
    ],
    "AMDRadeonX6000Framebuffer": [
        "__ZN29AMDRadeonX6000_AmdGpuWrangler5probeEP9IOServicePi",
        "__ZN35AMDRadeonX6000_AmdRadeonFramebuffer5startEP9IOService",
    ],
    "IOAcceleratorFamily2": [
        "__ZN13IOAccelMemory12testAllEventEv",
        "__ZN13IOAccelMemory21pruneOrphanedMappingsEv",
        "__ZN22IOGraphicsAccelerator213newUserClientEP4taskPvjPP12IOUserClient",
    ],
    "IOGraphicsFamily": [
        "__ZTV13IOFramebuffer",
        "__ZN13IOFramebufferC2EPK11OSMetaClass",
        "__ZN13IOFramebufferD2Ev",
        "__ZN13IOFramebuffer11handleEventEiPv",
        "__ZN13IOFramebuffer5startEP9IOService",
        "__ZN13IOFramebuffer16enableControllerEv",
        "__ZN13IOFramebuffer12getVRAMRangeEv",
        "__ZN13IOFramebuffer10getVBLTimeEPyS0_",
    ],
    "Userspace_DSC_Targets": [
        "HwlComputePipeBankXor",
        "Addr2ComputePipeBankXor",
        "AVD_CreateAVDAccelerator",
        "gvaForceAMDAVCDecode",
        "gvaForceAMDHEVCDecode",
        "gvaForceAMDAVCEncode",
        "gvaAMDPerformanceMode",
        "spdisplays_builtin",
        "spdisplays_vram_shared",
        "AAPL,slot-name",
    ],
}

BUNDLE_MAP = {
    "AMDRadeonX6000HWLibs": "com.apple.kext.AMDRadeonX6000HWLibs",
    "AMDRadeonX6000HWServices": "com.apple.kext.AMDRadeonX6000HWServices",
    "AMDRadeonX6000": "com.apple.kext.AMDRadeonX6000",
    "AMDRadeonX6000Framebuffer": "com.apple.kext.AMDRadeonX6000Framebuffer",
    "IOAcceleratorFamily2": "com.apple.iokit.IOAcceleratorFamily2",
    "IOGraphicsFamily": "com.apple.iokit.IOGraphicsFamily",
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


def print_checklist(os_name: str) -> int:
    prof = OS_PROFILES[os_name]
    print(f"GarnetAPU Audit Checklist ({prof['label']}):")
    print(f"Notes: {prof['notes']}")
    total = 0
    for module, needles in PHASE0_TARGETS.items():
        print(f"\n[{module}] ({len(needles)} symbols)")
        for s in needles:
            print(f"  - {s}")
            total += 1
    print(f"\nTotal tracked audit markers ({os_name}): {total}")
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


def scan_binary(path: Path, os_name: str, as_json: bool) -> int:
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

    modules: dict[str, dict[str, bool]] = {}
    for module, needles in PHASE0_TARGETS.items():
        hits: dict[str, bool] = {}
        if fileset_syms is not None and module in BUNDLE_MAP:
            bundle_syms = fileset_syms.get(BUNDLE_MAP[module], [])
            for needle in needles:
                hits[needle] = any(needle in s for s in bundle_syms)
        else:
            for needle in needles:
                hits[needle] = (needle in haystack) or (needle.encode("ascii") in raw)
        modules[module] = hits

    if as_json:
        payload = {
            "_meta": {
                "os": os_name,
                "os_label": OS_PROFILES[os_name]["label"],
                "binary": path.name,
                "mode": "Mach-O MH_FILESET LC_SYMTAB" if fileset_syms is not None else "raw/nm",
            },
            "modules": modules,
        }
        print(json.dumps(payload, indent=2))
    else:
        mode = "Mach-O MH_FILESET LC_SYMTAB" if fileset_syms is not None else "raw/nm"
        print(f"Scanned {path.name} [{OS_PROFILES[os_name]['label']}] ({mode}):")
        for module, hits in modules.items():
            matched = sum(1 for v in hits.values() if v)
            print(f"{module}: {matched}/{len(hits)} markers present")
            for k, v in hits.items():
                print(f"  [{'HIT' if v else '---'}] {k}")
    return 0


def _load_scan_modules(path: Path) -> tuple[str, dict[str, dict[str, bool]]]:
    data = json.loads(path.read_text(encoding="utf-8"))
    if isinstance(data, dict) and "modules" in data and isinstance(data["modules"], dict):
        meta = data.get("_meta", {})
        label = f"{meta.get('os', 'unknown')}:{meta.get('binary', path.name)}"
        return label, data["modules"]
    # Backward-compatible with flat module-keyed JSON reports.
    return path.name, {k: v for k, v in data.items() if isinstance(v, dict)}


def diff_reports(path_a: Path, path_b: Path, as_json: bool) -> int:
    for p in (path_a, path_b):
        if not p.is_file():
            print(f"ERROR: report file not found: {p}", file=sys.stderr)
            return 2

    label_a, mods_a = _load_scan_modules(path_a)
    label_b, mods_b = _load_scan_modules(path_b)

    all_modules = sorted(set(mods_a.keys()) | set(mods_b.keys()))
    diff_summary: dict[str, dict[str, list[str]]] = {}
    total_regressions = 0
    total_gains = 0
    total_both_hit = 0
    total_both_miss = 0

    for mod in all_modules:
        sa = mods_a.get(mod, {})
        sb = mods_b.get(mod, {})
        all_syms = sorted(set(sa.keys()) | set(sb.keys()))
        only_a: list[str] = []
        only_b: list[str] = []
        both_hit: list[str] = []
        both_miss: list[str] = []
        for sym in all_syms:
            ha = bool(sa.get(sym, False))
            hb = bool(sb.get(sym, False))
            if ha and not hb:
                only_a.append(sym)
            elif hb and not ha:
                only_b.append(sym)
            elif ha and hb:
                both_hit.append(sym)
            else:
                both_miss.append(sym)
        total_regressions += len(only_a)
        total_gains += len(only_b)
        total_both_hit += len(both_hit)
        total_both_miss += len(both_miss)
        diff_summary[mod] = {
            "only_in_a": only_a,
            "only_in_b": only_b,
            "both_present": both_hit,
            "both_absent": both_miss,
        }

    if as_json:
        print(
            json.dumps(
                {
                    "a": label_a,
                    "b": label_b,
                    "summary": {
                        "both_present": total_both_hit,
                        "only_in_a": total_regressions,
                        "only_in_b": total_gains,
                        "both_absent": total_both_miss,
                    },
                    "modules": diff_summary,
                },
                indent=2,
            )
        )
    else:
        print(f"Multi-OS KC Symbol Diff: A={label_a} vs B={label_b}")
        print(
            f"Summary: both_present={total_both_hit} only_in_A={total_regressions} "
            f"only_in_B={total_gains} both_absent={total_both_miss}"
        )
        for mod in all_modules:
            entry = diff_summary[mod]
            if not entry["only_in_a"] and not entry["only_in_b"]:
                print(
                    f"  [{mod}] parity ({len(entry['both_present'])} present, "
                    f"{len(entry['both_absent'])} absent)"
                )
                continue
            print(f"  [{mod}] DELTA:")
            for s in entry["only_in_a"]:
                print(f"    - A only (missing in B): {s}")
            for s in entry["only_in_b"]:
                print(f"    + B only (added in B):   {s}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--os",
        choices=sorted(OS_PROFILES.keys()),
        default="tahoe",
        help="Target macOS profile (default: tahoe)",
    )
    parser.add_argument("--checklist", action="store_true", help="Print audit checklist for selected --os")
    parser.add_argument("--check-lock", action="store_true", help="Validate deps/firmware.lock.json")
    parser.add_argument("--scan-binary", type=Path, help="Scan a macOS KC/kext/Mach-O binary for target symbols")
    parser.add_argument(
        "--diff",
        nargs=2,
        type=Path,
        metavar=("JSON_A", "JSON_B"),
        help="Compare two --scan-binary --json reports (e.g. Tahoe vs Sequoia)",
    )
    parser.add_argument("--json", action="store_true", help="Emit scan/diff results as JSON")
    args = parser.parse_args()

    rc = 0
    if args.check_lock:
        rc |= check_firmware_lock(ROOT / "deps" / "firmware.lock.json")
    if args.checklist:
        rc |= print_checklist(args.os)
    if args.scan_binary is not None:
        rc |= scan_binary(args.scan_binary, args.os, args.json)
    if args.diff is not None:
        rc |= diff_reports(args.diff[0], args.diff[1], args.json)
    if not (args.check_lock or args.checklist or args.scan_binary or args.diff):
        parser.print_help()
    return rc


if __name__ == "__main__":
    raise SystemExit(main())
