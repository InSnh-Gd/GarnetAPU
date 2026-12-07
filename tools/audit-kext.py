#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Offline kext safety & single-kext regression auditor for GarnetAPU.kext.

Performs three strict offline checks (exiting non-zero on any failure):
  1. Hook Symbol & 6B MediumJump Trampoline PIC Safety:
     - Parses all GapuHookSpec / RouteRequest / route* hook targets across src/plugin/.
     - Rejects any non-Long routeMultiple( / routeMultipleShort( / routeFunction( calls.
     - Verifies every target symbol exists in BootKernelExtensions.kc or
       SystemKernelExtensions.kc, disassembles its first 16+ bytes via objdump,
       flags any PC-relative / branch / RIP-relative instruction inside the 6-byte
       Lilu MediumJump overwrite window (DANGER_6B), and permits ONLY explicitly
       allowlisted entries whose source-level safety guard is verified present.
  2. 100% BootKC Single-Kext Undefined Import Audit:
     - Runs llvm-nm -u (or nm -u) on the built GarnetAPU Mach-O executable.
     - Verifies 100% of undefined symbols resolve in BootKernelExtensions.kc or
       Lilu's exported symbol table, with ZERO SysKC-only static imports.
  3. Lilu tempExecutableMemory Budget Check:
     - Computes GarnetAPU's Lilu tempExecutableMemory footprint for 6B slotted
       MediumJump trampolines (copied_prologue_len + 14B LongJump per hook) and
       asserts strictly < 3072 B (leaving headroom inside Lilu's 4096 B pool).
"""

from __future__ import annotations

import argparse
import bisect
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from dataclasses import dataclass, field
from pathlib import Path

LILU_POOL_BYTES = 4096
DEFAULT_BUDGET_BYTES = 3072
LILU_MEDIUM_JUMP_BYTES = 6
LILU_LONG_JUMP_BYTES = 14
# Theoretical x86_64 worst case for a 15-byte instruction starting at offset +5:
# copied_len = 5 + 15 = 20 B, plus 14 B inner LongJump = 34 B per hook.
WORST_CASE_BYTES_PER_HOOK = 34

DEFAULT_KEXT_REL = Path("src/plugin/build/GarnetAPU.kext/Contents/MacOS/GarnetAPU")
FALLBACK_KEXT_REL = Path("build/plugin/GarnetAPU.kext/Contents/MacOS/GarnetAPU")

# Static imports that MUST NEVER appear in BootKC-only GarnetAPU.kext (checked even without KCs).
FORBIDDEN_STATIC_IMPORT_SUBSTRINGS = (
    "IOFramebuffer",
    "IOGraphics",
    "IONDRV",
    "AMDRadeonX6000",
)

# Verified guarded DANGER_6B allowlist: ONLY permitted after confirming the exact
# source-level guard regex still exists in the repository.
GUARDED_DANGER_6B_ALLOWLIST: dict[str, dict[str, str]] = {
    "__ZN37AMDRadeonX6000_AMDGraphicsAccelerator19populateAccelConfigEP13IOAccelConfig": {
        "source_rel": "src/plugin/umd/igpu_identity.cpp",
        "guard_regex": (
            r"void\s+hookPopulateAccelConfig\s*\([^)]*\)\s*\{[^}]*"
            r"if\s*\(\s*!\s*ioAccelConfig\s*\)\s*\{\s*return\s*;\s*\}"
        ),
        "reason": (
            "Tahoe 25G332 prologue begins with `test %rsi,%rsi; je ret` at +3; "
            "hookPopulateAccelConfig NULL-guards `ioAccelConfig` before invoking original trampoline."
        ),
    },
}

# Verified Lilu EXPORT symbols / C++ namespace mangling prefixes (used when no
# compiled Lilu Mach-O binary is passed via --lilu or found in lib/Lilu.kext).
LILU_KNOWN_C_EXPORTS = frozenset(
    {
        "_lilu",
        "_lilu_os_log",
        "_lilu_os_memcpy",
        "_lilu_os_memcmp",
        "_lilu_os_memchr",
        "_lilu_os_strncpy",
        "_lilu_os_strlcpy",
        "_lilu_os_qsort",
    }
)

LILU_KNOWN_CPP_PREFIXES = (
    "__ZN7LiluAPI",
    "__ZNK7LiluAPI",
    "__ZN13KernelPatcher",
    "__ZNK13KernelPatcher",
    "__ZN8MachInfo",
    "__ZNK8MachInfo",
    "__ZN6WIOKit",
    "__ZN4Page",
    "__ZNK4Page",
    "__ZN11UserPatcher",
    "__ZNK11UserPatcher",
    "__ZN12Disassembler",
    "__ZN10DeviceInfo",
    "__ZNK10DeviceInfo",
    "__ZN5ADDPR",
    "__ZN4SYSL",
)

# Relative/PC-dependent x86_64 branch/call mnemonics (AT&T and Intel spellings).
RELATIVE_BRANCH_MNEMONICS = frozenset(
    {
        "jmp", "jmpq", "jo", "jno", "jb", "jnae", "jc", "jnb", "jae", "jnc",
        "jz", "je", "jnz", "jne", "jbe", "jna", "jnbe", "ja", "js", "jns",
        "jp", "jpe", "jnp", "jpo", "jl", "jnge", "jnl", "jge", "jle", "jng",
        "jnle", "jg", "jcxz", "jecxz", "jrcxz", "loop", "loope", "loopz",
        "loopne", "loopnz", "call", "callq",
    }
)

TERMINATOR_MNEMONICS = frozenset({"ret", "retq", "ud2", "int3", "hlt"})
X86_INSN_PREFIXES = frozenset(
    {
        "lock", "rep", "repe", "repz", "repne", "repnz", "bnd", "notrack",
        "cs", "ds", "es", "fs", "gs", "ss", "data16", "addr32", "rex",
        "rex.w", "rex.r", "rex.x", "rex.b",
    }
)


@dataclass
class HookEntry:
    symbol: str
    rel_path: str
    line: int
    source: str  # "GapuHookSpec" or "RouteRequest"


@dataclass
class KcImage:
    name: str
    raw: bytes
    symbols: dict[str, tuple[str, int]]  # sym -> (bundle_id, vmaddr)
    seg_starts: list[int]
    segments: list[tuple[int, int, int, int]]  # sorted (vmaddr, vmsize, fileoff, filesize)

    def read_bytes_at(self, vaddr: int, count: int) -> bytes | None:
        idx = bisect.bisect_right(self.seg_starts, vaddr) - 1
        if idx < 0:
            return None
        vmaddr, _vmsize, fileoff, filesize = self.segments[idx]
        if vmaddr <= vaddr < vmaddr + filesize:
            off = fileoff + (vaddr - vmaddr)
            avail = min(count, (fileoff + filesize) - off)
            if avail <= 0 or off + avail > len(self.raw):
                return None
            return self.raw[off : off + avail]
        return None


@dataclass
class AuditReport:
    errors: list[str] = field(default_factory=list)
    warnings: list[str] = field(default_factory=list)
    hooks: list[dict[str, object]] = field(default_factory=list)
    import_summary: dict[str, object] = field(default_factory=dict)
    budget_summary: dict[str, object] = field(default_factory=dict)
    kc_checked: bool = False


def strip_cpp_comments_preserve_lines(text: str) -> str:
    """Remove C/C++ comments while preserving newlines and string literals."""
    out: list[str] = []
    i = 0
    n = len(text)
    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if ch == '"' or ch == "'":
            quote = ch
            out.append(ch)
            i += 1
            while i < n:
                c = text[i]
                out.append(c)
                if c == "\\" and i + 1 < n:
                    out.append(text[i + 1])
                    i += 2
                    continue
                i += 1
                if c == quote:
                    break
        elif ch == "/" and nxt == "/":
            i += 2
            while i < n and text[i] != "\n":
                i += 1
        elif ch == "/" and nxt == "*":
            i += 2
            while i + 1 < n and not (text[i] == "*" and text[i + 1] == "/"):
                if text[i] == "\n":
                    out.append("\n")
                i += 1
            i += 2
        else:
            out.append(ch)
            i += 1
    return "".join(out)


def _line_of_offset(text: str, offset: int) -> int:
    return text.count("\n", 0, offset) + 1


def _find_matching_brace(text: str, open_idx: int) -> int:
    depth = 0
    in_str = ""
    i = open_idx
    n = len(text)
    while i < n:
        ch = text[i]
        if in_str:
            if ch == "\\":
                i += 2
                continue
            if ch == in_str:
                in_str = ""
        else:
            if ch in ('"', "'"):
                in_str = ch
            elif ch == "{":
                depth += 1
            elif ch == "}":
                depth -= 1
                if depth == 0:
                    return i
        i += 1
    return -1


def parse_plugin_hooks(repo_root: Path) -> tuple[list[HookEntry], list[str]]:
    """Parse all hook targets and check for forbidden non-Long routing calls."""
    plugin_dir = repo_root / "src" / "plugin"
    hooks: list[HookEntry] = []
    errors: list[str] = []

    if not plugin_dir.is_dir():
        errors.append(f"src/plugin directory not found under {repo_root}")
        return hooks, errors

    forbidden_route_re = re.compile(
        r"\b(routeMultiple|routeMultipleShort|routeFunction)\s*\("
    )
    hook_spec_decl_re = re.compile(
        r"\bGapuHookSpec\b[^=;{}]*=\s*\{", re.MULTILINE
    )
    route_req_re = re.compile(
        r"\bRouteRequest\s+\w+\s*\(\s*\"([^\"]+)\""
    )
    entry_sym_re = re.compile(r"\{\s*\"(_[^\"]+)\"")

    route_long_found = False

    source_files = sorted(
        list(plugin_dir.rglob("*.cpp")) + list(plugin_dir.rglob("*.hpp"))
    )
    for path in source_files:
        rel = path.relative_to(repo_root).as_posix()
        raw = path.read_text(encoding="utf-8", errors="replace")
        cleaned = strip_cpp_comments_preserve_lines(raw)

        if "routeMultipleLong(" in cleaned:
            route_long_found = True

        for m in forbidden_route_re.finditer(cleaned):
            line = _line_of_offset(cleaned, m.start())
            errors.append(
                f"FORBIDDEN_NON_LONG_ROUTE: {rel}:{line} calls `{m.group(1)}(` "
                f"(must use `routeMultipleLong` for 6B slotted MediumJump safety)"
            )

        if path.suffix != ".cpp":
            continue

        # 1. GapuHookSpec arrays / single structs
        for decl in hook_spec_decl_re.finditer(cleaned):
            brace_open = decl.end() - 1
            brace_close = _find_matching_brace(cleaned, brace_open)
            if brace_close < 0:
                continue
            block = cleaned[brace_open : brace_close + 1]
            # Check for array of structs `{ { "_sym", ... }, ... }` vs single struct `{ "_sym", ... }`
            sub_matches = list(entry_sym_re.finditer(block))
            for sm in sub_matches:
                line = _line_of_offset(cleaned, brace_open + sm.start())
                hooks.append(
                    HookEntry(
                        symbol=sm.group(1),
                        rel_path=rel,
                        line=line,
                        source="GapuHookSpec",
                    )
                )

        # 2. Direct KernelPatcher::RouteRequest("<sym>", ...) calls or arrays
        for rm in route_req_re.finditer(cleaned):
            line = _line_of_offset(cleaned, rm.start())
            hooks.append(
                HookEntry(
                    symbol=rm.group(1),
                    rel_path=rel,
                    line=line,
                    source="RouteRequest",
                )
            )
        for decl in re.finditer(r"\bRouteRequest\b[^=;{}]*=\s*\{", cleaned, re.MULTILINE):
            brace_open = decl.end() - 1
            brace_close = _find_matching_brace(cleaned, brace_open)
            if brace_close < 0:
                continue
            block = cleaned[brace_open : brace_close + 1]
            for sm in entry_sym_re.finditer(block):
                line = _line_of_offset(cleaned, brace_open + sm.start())
                hooks.append(
                    HookEntry(
                        symbol=sm.group(1),
                        rel_path=rel,
                        line=line,
                        source="RouteRequest",
                    )
                )

    if not route_long_found:
        errors.append("No `routeMultipleLong(` call found anywhere in src/plugin/")
    if not hooks:
        errors.append("Parsed 0 hook specs from src/plugin/**/*.cpp")

    return hooks, errors


def parse_kc_macho(kc_path: Path) -> KcImage:
    """Parse a macOS BootKC / SysKC Mach-O MH_FILESET (or standalone 64-bit Mach-O)."""
    raw = kc_path.read_bytes()
    if len(raw) < 32:
        raise ValueError(f"{kc_path} is too small to be a Mach-O binary")

    magic, _cpu, _sub, ftype, ncmds, _sizeofcmds, _flags, _res = struct.unpack_from(
        "<IIIIIIII", raw, 0
    )
    if magic != 0xFEEDFACF:
        raise ValueError(f"{kc_path} has unexpected Mach-O magic {hex(magic)} (expected 0xfeedfacf)")

    seg_set: set[tuple[int, int, int, int]] = set()
    syms: dict[str, tuple[str, int]] = {}

    def read_macho_header(hdr_off: int, bundle_id: str) -> list[tuple[str, int]]:
        if hdr_off + 32 > len(raw):
            return []
        m_magic, _, _, _, m_ncmds, _, _, _ = struct.unpack_from("<IIIIIIII", raw, hdr_off)
        if m_magic != 0xFEEDFACF:
            return []
        moff = hdr_off + 32
        symoff = nsyms = stroff = strsize = 0
        sub_entries: list[tuple[str, int]] = []
        for _ in range(m_ncmds):
            if moff + 8 > len(raw):
                break
            cmd, cmdsize = struct.unpack_from("<II", raw, moff)
            if cmdsize < 8:
                break
            if cmd == 0x19 and cmdsize >= 56:  # LC_SEGMENT_64
                _segname, vmaddr, vmsize, fileoff, filesize = struct.unpack_from(
                    "<16sQQQQ", raw, moff + 8
                )
                if filesize > 0 and fileoff + filesize <= len(raw):
                    seg_set.add((vmaddr, vmsize, fileoff, filesize))
            elif cmd == 0x2 and cmdsize >= 24:  # LC_SYMTAB
                symoff, nsyms, stroff, strsize = struct.unpack_from("<IIII", raw, moff + 8)
            elif cmd == 0x80000035 and cmdsize >= 32:  # LC_FILESET_ENTRY
                _vmaddr, fileoff, entry_id_off, _ = struct.unpack_from("<QQII", raw, moff + 8)
                id_start = moff + entry_id_off
                if id_start < len(raw):
                    id_end = raw.find(b"\x00", id_start)
                    if id_end > id_start:
                        bid = raw[id_start:id_end].decode("utf-8", "replace")
                        sub_entries.append((bid, fileoff))
            moff += cmdsize

        if nsyms > 0 and symoff + nsyms * 16 <= len(raw) and stroff + strsize <= len(raw):
            for i in range(nsyms):
                n_strx, n_type, _n_sect, _n_desc, n_value = struct.unpack_from(
                    "<IBBHQ", raw, symoff + i * 16
                )
                if n_strx == 0 or n_strx >= strsize:
                    continue
                # N_SECT defined symbol (exclude STAB debugging entries n_type & 0xE0 != 0)
                if (n_type & 0xE0) != 0 or (n_type & 0x0E) != 0x0E:
                    continue
                s_start = stroff + n_strx
                s_end = raw.find(b"\x00", s_start, stroff + strsize)
                if s_end <= s_start:
                    continue
                name = raw[s_start:s_end].decode("utf-8", "replace")
                if name not in syms:
                    syms[name] = (bundle_id, n_value)
        return sub_entries

    fsets = read_macho_header(0, "kernel" if ftype == 12 else kc_path.name)
    for bid, foff in fsets:
        read_macho_header(foff, bid)

    segments = sorted(seg_set, key=lambda s: s[0])
    seg_starts = [s[0] for s in segments]
    return KcImage(
        name=kc_path.name,
        raw=raw,
        symbols=syms,
        seg_starts=seg_starts,
        segments=segments,
    )


def find_objdump() -> tuple[str, list[str]] | None:
    """Locate GNU objdump (preferred for -b binary) or llvm-objdump."""
    gnu = shutil.which("objdump")
    if gnu:
        return gnu, ["-D", "-b", "binary", "-m", "i386:x86-64"]
    llvm = shutil.which("llvm-objdump")
    if llvm:
        return llvm, ["-D", "-b", "binary", "--arch-name=x86_64"]
    return None


def find_nm() -> str | None:
    return shutil.which("llvm-nm") or shutil.which("nm")


def disassemble_prologue(
    objdump_bin: str, objdump_args: list[str], code_bytes: bytes
) -> list[tuple[int, int, str]]:
    """Disassemble x86_64 raw bytes and return [(offset, byte_len, insn_text), ...]."""
    with tempfile.NamedTemporaryFile(suffix=".bin") as tf:
        tf.write(code_bytes)
        tf.flush()
        proc = subprocess.run(
            [objdump_bin, *objdump_args, tf.name],
            capture_output=True,
            text=True,
            check=False,
        )
    if proc.returncode != 0:
        raise RuntimeError(f"{objdump_bin} failed (rc={proc.returncode}): {proc.stderr.strip()}")

    insns: list[tuple[int, int, str]] = []
    line_re = re.compile(r"^\s*([0-9a-fA-F]+):\s+((?:[0-9a-fA-F]{2}\s+)+)\s*(.+?)\s*$")
    for line in proc.stdout.splitlines():
        m = line_re.match(line)
        if not m:
            continue
        off = int(m.group(1), 16)
        nbytes = len(m.group(2).split())
        text = m.group(3).strip()
        insns.append((off, nbytes, text))
    return insns


def inspect_6b_pic_safety(
    insns: list[tuple[int, int, str]],
) -> tuple[int, list[str], list[str]]:
    """Inspect instructions overlapping Lilu's 6-byte MediumJump overwrite window.

    Returns (copied_len, window_insns, danger_reasons).
    """
    window = [x for x in insns if x[0] < LILU_MEDIUM_JUMP_BYTES]
    copied_len = sum(x[1] for x in window)
    window_strs = [f"+{off}:{text}" for off, _nb, text in window]
    dangers: list[str] = []

    if copied_len < LILU_MEDIUM_JUMP_BYTES:
        dangers.append(f"short-decode({copied_len}B < 6B)")
        return copied_len, window_strs, dangers

    for off, _nb, text in window:
        low = text.lower()
        tokens = low.split()
        idx = 0
        while idx < len(tokens) and tokens[idx] in X86_INSN_PREFIXES:
            idx += 1
        mnem = tokens[idx] if idx < len(tokens) else ""
        operand = " ".join(tokens[idx + 1 :]).strip() if idx + 1 < len(tokens) else ""

        if "(%rip)" in low or "[rip" in low:
            dangers.append(f"+{off}:{text} (RIP-relative)")
            continue

        if mnem in TERMINATOR_MNEMONICS:
            dangers.append(f"+{off}:{text} (function terminator inside 6B window)")
            continue

        if mnem in RELATIVE_BRANCH_MNEMONICS:
            # Indirect register/memory jumps like `jmp *%rax` without %rip are PIC-safe;
            # direct relative branches/calls (`je 0x...`, `jmp 0x...`, `call 0x...`) are NOT.
            if not operand.startswith("*"):
                dangers.append(f"+{off}:{text} (PC-relative branch/call)")

    return copied_len, window_strs, dangers


def verify_allowlist_guard(repo_root: Path, symbol: str) -> tuple[bool, str]:
    entry = GUARDED_DANGER_6B_ALLOWLIST.get(symbol)
    if not entry:
        return False, ""
    src_path = repo_root / entry["source_rel"]
    if not src_path.is_file():
        return False, f"allowlist source file missing: {entry['source_rel']}"
    cleaned = strip_cpp_comments_preserve_lines(
        src_path.read_text(encoding="utf-8", errors="replace")
    )
    if not re.search(entry["guard_regex"], cleaned, re.DOTALL):
        return (
            False,
            f"allowlist source guard NOT found in {entry['source_rel']} for {symbol}",
        )
    return True, entry["reason"]


def resolve_kext_path(repo_root: Path, kext_arg: str | None) -> Path:
    if kext_arg is not None:
        p = Path(kext_arg)
        if not p.is_absolute():
            p = repo_root / p
    else:
        p = repo_root / DEFAULT_KEXT_REL
        if not p.exists():
            alt = repo_root / FALLBACK_KEXT_REL
            if alt.exists():
                p = alt
    if p.is_dir():
        candidate = p / "Contents" / "MacOS" / "GarnetAPU"
        if candidate.is_file():
            return candidate
    return p


def load_lilu_exports(
    repo_root: Path, lilu_arg: str | None, nm_bin: str | None
) -> tuple[set[str] | None, str]:
    """Return (exact_export_set_or_None, description)."""
    candidates: list[Path] = []
    if lilu_arg:
        p = Path(lilu_arg)
        if not p.is_absolute():
            p = repo_root / p
        candidates.append(p)
    else:
        candidates.append(repo_root / "lib" / "Lilu.kext" / "Contents" / "MacOS" / "Lilu")

    for cand in candidates:
        if cand.is_dir():
            cand = cand / "Contents" / "MacOS" / "Lilu"
        if cand.is_file() and nm_bin:
            proc = subprocess.run(
                [nm_bin, "-gU", str(cand)], capture_output=True, text=True, check=False
            )
            if proc.returncode == 0 and proc.stdout.strip():
                exports: set[str] = set()
                for line in proc.stdout.splitlines():
                    parts = line.split()
                    if parts:
                        exports.add(parts[-1])
                return exports, f"binary:{cand}"

    return None, "built-in Lilu EXPORT ABI table"


def is_lilu_symbol(sym: str, lilu_binary_exports: set[str] | None) -> bool:
    if lilu_binary_exports is not None:
        return sym in lilu_binary_exports
    if sym in LILU_KNOWN_C_EXPORTS:
        return True
    return any(sym.startswith(pfx) for pfx in LILU_KNOWN_CPP_PREFIXES)


def audit_undefined_imports(
    kext_path: Path,
    nm_bin: str | None,
    boot_kc: KcImage | None,
    sys_kc: KcImage | None,
    lilu_exports: set[str] | None,
    lilu_source: str,
    report: AuditReport,
) -> None:
    if not kext_path.is_file():
        report.errors.append(
            f"KEXT_MISSING: built GarnetAPU Mach-O not found at {kext_path} "
            f"(pass --kext <path> or build GarnetAPU.kext first)"
        )
        return
    if not nm_bin:
        report.errors.append("TOOL_MISSING: neither `llvm-nm` nor `nm` found in PATH")
        return

    proc = subprocess.run(
        [nm_bin, "-u", str(kext_path)], capture_output=True, text=True, check=False
    )
    if proc.returncode != 0:
        report.errors.append(
            f"NM_FAILED: `{nm_bin} -u {kext_path}` exited {proc.returncode}: {proc.stderr.strip()}"
        )
        return

    undef_syms = sorted(
        {line.strip().split()[-1] for line in proc.stdout.splitlines() if line.strip()}
    )
    if not undef_syms:
        report.errors.append(f"NM_EMPTY: `{nm_bin} -u {kext_path}` returned 0 undefined symbols")
        return

    forbidden_hits: list[str] = []
    for sym in undef_syms:
        if any(sub in sym for sub in FORBIDDEN_STATIC_IMPORT_SUBSTRINGS):
            forbidden_hits.append(sym)
    for sym in forbidden_hits:
        report.errors.append(
            f"FORBIDDEN_STATIC_IMPORT: {sym} (BootKC single-kext prohibits IOGraphics/IONDRV/X6000 static imports)"
        )

    boot_resolved = 0
    lilu_resolved = 0
    syskc_only: list[str] = []
    unresolved: list[str] = []

    if boot_kc is not None and sys_kc is not None:
        for sym in undef_syms:
            if sym in boot_kc.symbols:
                boot_resolved += 1
            elif sym in sys_kc.symbols:
                syskc_only.append(sym)
            elif is_lilu_symbol(sym, lilu_exports):
                lilu_resolved += 1
            else:
                unresolved.append(sym)

        for sym in syskc_only:
            bundle, _ = sys_kc.symbols[sym]
            report.errors.append(
                f"FORBIDDEN_SYSKC_IMPORT: {sym} (only in SystemKernelExtensions.kc:{bundle})"
            )
        for sym in unresolved:
            report.errors.append(
                f"UNRESOLVED_IMPORT: {sym} (not found in BootKernelExtensions.kc or Lilu exports)"
            )
    else:
        for sym in undef_syms:
            if is_lilu_symbol(sym, lilu_exports):
                lilu_resolved += 1

    report.import_summary = {
        "kext": str(kext_path),
        "nm": nm_bin,
        "lilu_source": lilu_source,
        "total_undefined": len(undef_syms),
        "bootkc_resolved": boot_resolved if boot_kc is not None else None,
        "lilu_resolved": lilu_resolved,
        "forbidden_pattern_hits": len(forbidden_hits),
        "syskc_only_imports": len(syskc_only) if sys_kc is not None else None,
        "unresolved_imports": len(unresolved) if boot_kc is not None else None,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--kext",
        default=None,
        help=(
            "Path to built GarnetAPU Mach-O executable or .kext bundle "
            f"(default: {DEFAULT_KEXT_REL}, auto-fallback: {FALLBACK_KEXT_REL})"
        ),
    )
    parser.add_argument(
        "--repo-root",
        type=Path,
        default=Path("."),
        help="Path to GarnetAPU repository root (default: .)",
    )
    parser.add_argument(
        "--kc-dir",
        type=Path,
        default=None,
        help=(
            "Directory containing BootKernelExtensions.kc and SystemKernelExtensions.kc "
            "(falls back to env GAPU_KC_DIR)"
        ),
    )
    parser.add_argument(
        "--require-kc",
        action="store_true",
        help="Fail non-zero if KC files are unavailable instead of skipping KC-only checks",
    )
    parser.add_argument(
        "--lilu",
        default=None,
        help="Optional path to Lilu Mach-O or Lilu.kext to read Lilu exported symbols dynamically",
    )
    parser.add_argument(
        "--budget",
        type=int,
        default=DEFAULT_BUDGET_BYTES,
        help=f"Strict Lilu tempExecutableMemory budget ceiling in bytes (default: {DEFAULT_BUDGET_BYTES})",
    )
    parser.add_argument(
        "--source-only",
        action="store_true",
        help="Skip built kext undefined-import audit (still audits hook specs, KC prologues, and budget)",
    )
    parser.add_argument("--verbose", "-v", action="store_true", help="Print per-hook details")
    parser.add_argument("--json", action="store_true", help="Emit JSON report")
    args = parser.parse_args()

    repo_root = args.repo_root.resolve()
    report = AuditReport()

    # Resolve KC directory from --kc-dir or GAPU_KC_DIR (ZERO hardcoded local host paths).
    kc_dir: Path | None = args.kc_dir
    if kc_dir is None:
        env_kc = os.environ.get("GAPU_KC_DIR", "").strip()
        if env_kc:
            kc_dir = Path(env_kc)

    boot_kc: KcImage | None = None
    sys_kc: KcImage | None = None
    if kc_dir is not None:
        boot_path = kc_dir / "BootKernelExtensions.kc"
        sys_path = kc_dir / "SystemKernelExtensions.kc"
        missing_kcs = [str(p) for p in (boot_path, sys_path) if not p.is_file()]
        if missing_kcs:
            msg = f"KC files missing in {kc_dir}: {', '.join(missing_kcs)}"
            if args.require_kc:
                report.errors.append(f"KC_MISSING: {msg}")
            else:
                report.warnings.append(f"{msg} — skipping KC-only checks")
        else:
            try:
                boot_kc = parse_kc_macho(boot_path)
                sys_kc = parse_kc_macho(sys_path)
                report.kc_checked = True
            except Exception as exc:
                report.errors.append(f"KC_PARSE_ERROR: {exc}")
    else:
        msg = "No --kc-dir or GAPU_KC_DIR specified"
        if args.require_kc:
            report.errors.append(f"KC_REQUIRED: {msg} (pass --kc-dir <dir> or set GAPU_KC_DIR)")
        else:
            report.warnings.append(f"{msg} — skipping KC symbol/disassembly & BootKC import checks")

    # ------------------------------------------------------------------
    # Check (a): Hook symbol parsing, routeMultipleLong invariant, 6B PIC safety
    # ------------------------------------------------------------------
    hooks, parse_errors = parse_plugin_hooks(repo_root)
    report.errors.extend(parse_errors)

    objdump_info = find_objdump()
    if report.kc_checked and objdump_info is None:
        report.errors.append("TOOL_MISSING: neither `objdump` nor `llvm-objdump` found in PATH")

    exact_trampoline_bytes = 0
    all_hooks_disassembled = report.kc_checked and objdump_info is not None and len(hooks) > 0
    seen_symbols: dict[str, str] = {}

    for h in hooks:
        loc = f"{h.rel_path}:{h.line}"
        if h.symbol in seen_symbols:
            report.warnings.append(
                f"Duplicate hook symbol {h.symbol} at {loc} (first seen at {seen_symbols[h.symbol]})"
            )
        else:
            seen_symbols[h.symbol] = loc

        entry_info: dict[str, object] = {
            "symbol": h.symbol,
            "location": loc,
            "source": h.source,
            "status": "SOURCE_ONLY",
        }

        if report.kc_checked and boot_kc is not None and sys_kc is not None and objdump_info is not None:
            kc_obj: KcImage | None = None
            if h.symbol in boot_kc.symbols:
                kc_obj = boot_kc
            elif h.symbol in sys_kc.symbols:
                kc_obj = sys_kc

            if kc_obj is None:
                entry_info["status"] = "MISSING_SYMBOL"
                all_hooks_disassembled = False
                report.errors.append(
                    f"MISSING_HOOK_SYMBOL: {h.symbol} ({loc}) not found in BootKC or SysKC"
                )
            else:
                bundle, vaddr = kc_obj.symbols[h.symbol]
                entry_info["kc"] = kc_obj.name
                entry_info["bundle"] = bundle
                entry_info["vmaddr"] = hex(vaddr)
                # Read 24 bytes so any instruction starting before +16 decodes cleanly.
                code = kc_obj.read_bytes_at(vaddr, 24)
                if not code or len(code) < 16:
                    entry_info["status"] = "READ_FAILED"
                    all_hooks_disassembled = False
                    report.errors.append(
                        f"PROLOGUE_READ_FAILED: {h.symbol} ({loc}) @ {hex(vaddr)} in {kc_obj.name}"
                    )
                else:
                    insns = disassemble_prologue(objdump_info[0], objdump_info[1], code)
                    copied_len, window_insns, dangers = inspect_6b_pic_safety(insns)
                    tramp_bytes = copied_len + LILU_LONG_JUMP_BYTES
                    exact_trampoline_bytes += tramp_bytes
                    entry_info["copied_len"] = copied_len
                    entry_info["trampoline_bytes"] = tramp_bytes
                    entry_info["window_6b"] = window_insns

                    if dangers:
                        guard_ok, guard_msg = verify_allowlist_guard(repo_root, h.symbol)
                        if guard_ok:
                            entry_info["status"] = "ALLOWLISTED_GUARDED_6B"
                            entry_info["dangers"] = dangers
                            entry_info["guard_note"] = guard_msg
                        else:
                            entry_info["status"] = "DANGER_6B"
                            entry_info["dangers"] = dangers
                            extra = f" [{guard_msg}]" if guard_msg else ""
                            report.errors.append(
                                f"DANGER_6B: {h.symbol} ({loc}) in {kc_obj.name}:{bundle} "
                                f"has PIC-unsafe 6B prologue: {', '.join(dangers)}{extra}"
                            )
                    else:
                        entry_info["status"] = "OK"

        report.hooks.append(entry_info)

    # ------------------------------------------------------------------
    # Check (b): 100% BootKC Single-Kext Undefined Import Audit
    # ------------------------------------------------------------------
    if not args.source_only:
        nm_bin = find_nm()
        kext_path = resolve_kext_path(repo_root, args.kext)
        lilu_exports, lilu_src = load_lilu_exports(repo_root, args.lilu, nm_bin)
        audit_undefined_imports(
            kext_path=kext_path,
            nm_bin=nm_bin,
            boot_kc=boot_kc,
            sys_kc=sys_kc,
            lilu_exports=lilu_exports,
            lilu_source=lilu_src,
            report=report,
        )
    else:
        report.warnings.append("--source-only specified — skipping built kext undefined-import audit")

    # ------------------------------------------------------------------
    # Check (c): Lilu tempExecutableMemory Budget Check
    # ------------------------------------------------------------------
    total_hooks = len(hooks)
    unique_hooks = len(seen_symbols)
    worst_case_bytes = total_hooks * WORST_CASE_BYTES_PER_HOOK
    measured_bytes = exact_trampoline_bytes if all_hooks_disassembled else None
    effective_bytes = measured_bytes if measured_bytes is not None else worst_case_bytes

    report.budget_summary = {
        "total_hooks": total_hooks,
        "unique_hooks": unique_hooks,
        "measured_trampoline_bytes": measured_bytes,
        "worst_case_trampoline_bytes": worst_case_bytes,
        "effective_bytes": effective_bytes,
        "budget_limit_bytes": args.budget,
        "lilu_pool_bytes": LILU_POOL_BYTES,
        "headroom_bytes": LILU_POOL_BYTES - effective_bytes,
    }

    if effective_bytes >= args.budget:
        report.errors.append(
            f"LILU_BUDGET_EXCEEDED: {effective_bytes} B >= {args.budget} B ceiling "
            f"(hooks={total_hooks}, pool={LILU_POOL_BYTES} B)"
        )

    # ------------------------------------------------------------------
    # Emit Report
    # ------------------------------------------------------------------
    passed = len(report.errors) == 0
    if args.json:
        payload = {
            "passed": passed,
            "kc_checked": report.kc_checked,
            "errors": report.errors,
            "warnings": report.warnings,
            "imports": report.import_summary,
            "budget": report.budget_summary,
            "hooks": report.hooks,
        }
        print(json.dumps(payload, indent=2))
    else:
        print("=== GarnetAPU Offline Kext Audit ===")
        for w in report.warnings:
            print(f"WARN: {w}")

        # (a) Hooks
        ok_cnt = sum(1 for h in report.hooks if h["status"] == "OK")
        allow_cnt = sum(1 for h in report.hooks if h["status"] == "ALLOWLISTED_GUARDED_6B")
        fail_cnt = sum(
            1 for h in report.hooks if h["status"] in ("MISSING_SYMBOL", "DANGER_6B", "READ_FAILED")
        )
        print(
            f"[Check 1: Hook Symbols & 6B MediumJump PIC] "
            f"total={total_hooks} unique={unique_hooks} "
            + (
                f"ok={ok_cnt} guarded_allowlist={allow_cnt} fail={fail_cnt}"
                if report.kc_checked
                else "(source-level routeMultipleLong check only; KC skipped)"
            )
        )
        for h in report.hooks:
            st = str(h["status"])
            if args.verbose or st not in ("OK", "SOURCE_ONLY"):
                extra = ""
                if "copied_len" in h:
                    extra = f" copy={h['copied_len']}B tramp={h['trampoline_bytes']}B"
                if "dangers" in h:
                    extra += f" dangers={h['dangers']}"
                print(f"  [{st:22s}] {h['symbol']} ({h['location']}){extra}")

        # (b) Imports
        if report.import_summary:
            imp = report.import_summary
            if report.kc_checked:
                print(
                    f"[Check 2: BootKC Single-Kext Imports] "
                    f"undef={imp['total_undefined']} bootkc={imp['bootkc_resolved']} "
                    f"lilu={imp['lilu_resolved']} ({imp['lilu_source']}) "
                    f"syskc_only={imp['syskc_only_imports']} unresolved={imp['unresolved_imports']}"
                )
            else:
                print(
                    f"[Check 2: BootKC Single-Kext Imports] "
                    f"undef={imp['total_undefined']} forbidden_pattern_hits={imp['forbidden_pattern_hits']} "
                    f"(BootKC/SysKC symbol check skipped)"
                )

        # (c) Budget
        b = report.budget_summary
        if b["measured_trampoline_bytes"] is not None:
            avg = b["measured_trampoline_bytes"] / max(1, total_hooks)
            print(
                f"[Check 3: Lilu tempExecutableMemory Budget] "
                f"measured={b['measured_trampoline_bytes']} B ({total_hooks} hooks, avg {avg:.1f} B/hook), "
                f"theoretical_max={b['worst_case_trampoline_bytes']} B, "
                f"limit=<{b['budget_limit_bytes']} B (pool={b['lilu_pool_bytes']} B, "
                f"headroom={b['headroom_bytes']} B)"
            )
        else:
            print(
                f"[Check 3: Lilu tempExecutableMemory Budget] "
                f"worst_case={b['worst_case_trampoline_bytes']} B ({total_hooks} hooks * {WORST_CASE_BYTES_PER_HOOK} B), "
                f"limit=<{b['budget_limit_bytes']} B (pool={b['lilu_pool_bytes']} B)"
            )

        if report.errors:
            print("\nFAILURES:", file=sys.stderr)
            for err in report.errors:
                print(f"  FAIL: {err}", file=sys.stderr)
            print(f"\nRESULT: FAIL ({len(report.errors)} error(s))", file=sys.stderr)
        else:
            print("\nRESULT: PASS (0 errors)")

    return 0 if passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
