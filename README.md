# GarnetAPU

MIT-licensed macOS graphics and media driver suite for **AMD Radeon 610M** integrated RDNA 2 GPUs (`1002:164E` Raphael / Dragon Range, `1002:13C0` Granite Ridge / Fire Range, and `1002:1506` Mendocino), targeting **macOS 26 Tahoe** (x86_64) with multi-OS **macOS 15 Sequoia** ABI probing and audit support.

> **Verification Status:** All offline host tests, fuzzing, mock-hardware simulation, and `25G332` KC/binary audits run locally; live AM5 bare-metal validation of Sprint 2 paths is currently **`UNTESTED / RELEASE-BLOCKING`** until physical bench testing resumes.

## Architecture Overview (100% BootKC Single-Kext, v5.1)

GarnetAPU delivers all three operating modes (Mode 1 `headless`, Mode 2 `vfb`, Mode 3 `display`) from a **single OpenCore BootKC kext (`GarnetAPU.kext` in `EFI/OC/Kexts/`)** — with **zero `/Library/Extensions` display kext even when SIP is disabled**, zero `IOGraphicsFamily` / `IONDRVSupport` static imports, sealed SSV, and stock AMFI compatibility:

- **`GarnetAPU.kext`** (100% BootKC single kext, Full SIP `0x00000000` + Sealed SSV + Stock AMFI):
  - **Strict Per-Device PCI Ownership & Multi-GPU Coexistence:** Claims only `1002:164E` / `13C0` / `1506` — never touches coexisting Garnet (`RX 9060 XT`), NullMoth v3.2 (`NVIDIA RTX`), or Apple-native discrete AMD GPUs. Honors NullMoth v3.2 boot-guard signals (`-nvoff`, `nullmoth-remove`, `nullmoth-guard-off-this-boot`, raw 1-byte `nullmoth-nv-starts >= 2`) for automatic Mode 2/3 failover, cleanly yields 610M unspoofed (`GAPU_MODE_OFF`) to `NMGopFB` under `nmhybrid=1..4` (reclaimable with `-nmgopfboff` to pair 610M with `nvmtl-gpu-policy.txt`), and remains 100% BootKC-only so NullMoth's `/Library/Extensions` `install.sh`/`uninstall.sh` rebuilds never interfere.
  - **Runtime ACPI `VFCT` VBIOS & Dynamic x86_64 ABI Probing:** Extracts VBIOS from ACPI `VFCT` at boot (no manual Linux Live-USB ROM dump) and dynamically probes Apple `AMDRadeonX6000*` / `HWLibs` struct layouts across macOS point updates. All hooks use Lilu `routeMultipleLong` (6B slotted `MediumJump`).
  - **MIT Native PSP 13.0.5/13.0.8 & SMU 13.0.5/13.0.8 (`gapupsp=apple`, `gapunogfxoff=1` triage):** Native MIT PSP 13 GPU-MC KM ring (`LOAD_TOC` -> `SETUP_TMR` -> `LOAD_ASD`, on-demand per-IP `LOAD_IP_FW` + `AUTOLOAD_RLC`, always preserving live UEFI GOP `DMCUB`; `gapupsp=apple` selects the Apple-compat fallback) and 21-slot MIT SMU 13 (`TransferTableSmu2Dram` DMA metrics/DPM tables + live `AllowGfxOff` passthrough by default; `gapunogfxoff=1` clamps GFXOFF disabled for triage).
  - **MIT IH 5.2 Hardware ICM (`-gapunoih` fallback):** 44-bit DMA 64 KiB interrupt ring + PCI MSI `IOFilterInterruptEventSource` + MMIO `IH_RB_WPTR` / `clflush` IV dispatcher serving `AMDRadeonX6000` EOP/VCN/VM-fault interrupts and Mode 3 DCN VBL/HPD interrupts.
  - **Single-SDMA Remap, Golden Registers & S3 Power Management (`-gapunopm` kill-switch):** Remaps SDMA1 -> SDMA0 on 1-SDMA 610M silicon, enforces MMHUB `ENABLE_ADVANCED_DRIVER_MODEL`, replays golden registers on GPU reset/wake, and coordinates S3 sleep/wake ordering around `AMDRadeonX6000` queue drain without shutting down IH 5.2 on display-only sleep.
  - **Shared-RAM Mechanism B & `vtrim` (`gapudcc=0|1`, `-gapunogtt`):** Breaks the 512 MiB BIOS UMA ceiling with lazy 44-bit DDR5-backed invisible upper VRAM, lower-UMA scanout isolation, deadlock-free dual-pool fallback with async `vtrim`, and DCC kill-switch.
  - **Native Metal 3, OpenGL, OpenCL, MPS & `AMDRadeonVADriver2` (H.264/HEVC):** Stock-AMFI dual-backend UMD tiling fix (lock-free `_cs_validate_range`/`_cs_validate_page` default; dynamic `TASK_DYLD_INFO` + 64-bit Mach-O `__TEXT` scanner under `gapuumd=vm`), `"Built In"` slot-name + `isLowPower` iGPU identity, and `tools/install.sh --apply-gva-defaults` for Full-SIP `com.apple.AppleGVA` setup.
  - **1-Hop Runtime Late-Bound Display Stack (`AMDGarnetAPUBootDisplayController` -> `AMDGarnetAPUFramebuffer`):**
    - **Mode 1 (`headless`):** Co-GPU displayless peer alongside Garnet or NullMoth (0 display heads).
    - **Mode 2 (`vfb`):** Pre-login Metal 3 Virtual Display (1080p/1440p/4K HiDPI @ 60/120 Hz, zero DCN MMIO writes) for monitorless workstations.
    - **Mode 3 (`display`, opt-in `gapumode=display`):** Real DCN 3.1.5 / 3.1.6 single/dual-head physical output (OTG/HUBP/DPP scaling + real MIT `dmub_cmd.h` Inbox1 pixel-clock re-timing with `DMCUB_REGION3_CW*` translation and pre-OTG fallback, AUX/DDC EDID 1.4/CEA-861/DisplayID 1.3, lower-UMA `'amtr'` flip validation, IH 5.2 HW VBL & boot-head HPD hotplug, 10-bit Gamma LUT, eDP PWM backlight). Fails closed cleanly to Mode 2/1 if zero physical sinks are active. Opt-in `gapudcnadv=1` enables DSC 1.2a, HDMI 2.1 FRL SCDC, DP 1.4 cold link training, and HDAU Azalia ELD.
  - **VCN 3.1.x AV1 / VP9 Hardware Decode Bridge (`-gapunomediaext` kill-switch):** `AMDGarnetAPUVcnUserClient` (`vcnLock`-serialized alongside `AMDRadeonX6000` H.264/HEVC submits, MMHUB VMID 0 AGP/GART GPU-MC translation, real MIT `vcn_v3_0` `PACKET0`/IB/`VCN_DEC_CMD_FENCE` over RBC Save/Switch/Restore) powering the SIP-clean userspace **`src/mediaext/`** `MediaExtension` (`GarnetAPU.app` + `GarnetAPUVideoDecoder.appex` for `av01` and `vp09`).

## Key Boot-Args

| Boot-Arg | Default | Purpose |
|---|---|---|
| `gapumode=auto\|headless\|vfb\|display` | `auto` | Select operating mode (`display` opt-in for Mode 3 physical DCN) |
| `gapugva=auto\|prefer\|off` | `auto` | Arbitrate `AppleGVA` publication alongside Garnet/NullMoth |
| `gapupsp=apple` | MIT native PSP 13 | Fall back to Apple-compat PSP hook path for A/B triage |
| `gapunogfxoff=1` | `0` (passthrough) | Clamp SMU 13 `AllowGfxOff` disabled for triage |
| `gapudcc=0\|1`, `gapudcnadv=1`, `gapuumd=vm` | `1` / `0` / CS | Scanout DCC toggle, opt-in Advanced DCN, opt-in Backend 2 UMD |
| `-gapuoff`, `-gapunoih`, `-gapunopm`, `-gapunovcn`, `-gapunomediaext`, `-gapunogtt`, `-gapunovtrim`, `-gapunoumd` | off | Per-subsystem safety kill-switches |

## Documentation

- Parent Architecture Design (v5.1): [`docs/design/garnetapu-610m-design.md`](docs/design/garnetapu-610m-design.md)
- Offline Sprint 1 Completion Spec: [`docs/design/garnetapu-offline-completion-spec.md`](docs/design/garnetapu-offline-completion-spec.md)
- Offline Sprint 2 Spec (MIT PSP 13/SMU 13, VCN RBC, DCN DMCUB+HPD, Gates): [`docs/design/garnetapu-offline-sprint2-spec.md`](docs/design/garnetapu-offline-sprint2-spec.md)
- Tahoe `25G332` Kernel & Userspace Binary Audit: [`docs/research/phase0-tahoe26-audit.md`](docs/research/phase0-tahoe26-audit.md)
- Hardware & Linux `amdgpu` Research: [`docs/research/amd-610m-headless-driver.md`](docs/research/amd-610m-headless-driver.md)
- Apple `AMDRadeonX6000*` & Ecosystem Analysis: [`docs/research/amd-610m-apple-native-rdna2-analysis.md`](docs/research/amd-610m-apple-native-rdna2-analysis.md)

## Host Unit Tests & Deterministic Fuzzing (Linux & macOS)

On Linux or macOS (ASan + UBSan + `-Wall -Wextra -Werror -Wpedantic`):

```sh
make test          # Unit tests + fast 2,000-iteration fuzz pass + firmware lock + repo hygiene
make fuzz          # Full 20,000-iteration deterministic parser fuzz sweep
```

On NixOS (where `clang`, `gcc`, `make`, and `python3` are not on global `$PATH`):

```sh
nix-shell -p gcc clang gnumake python3 --run "make CC=gcc test && make CC=clang test && make CC=clang fuzz"
```

## Offline Kext Safety Audit, Multi-OS KC Audit & Installer

```sh
# Audit 6B MediumJump PIC trampoline safety, 100% BootKC+Lilu imports (0 SysKC static imports),
# and Lilu tempExecutableMemory (< 3072 B / 4096 B pool). Pass --kc-dir or set GAPU_KC_DIR:
python3 tools/audit-kext.py --require-kc --kc-dir /path/to/macos-kc-dir --kext build/plugin/GarnetAPU.kext/Contents/MacOS/GarnetAPU

# Multi-OS KC checklist & diff (Tahoe 26 & Sequoia 15)
python3 tools/kc-audit.py --os tahoe --checklist
python3 tools/kc-audit.py --os sequoia --checklist
python3 tools/kc-audit.py --diff tahoe.json sequoia.json

# Pure-EFI Full-SIP installer (zero /Library/Extensions writes)
sudo bash tools/install.sh --install-efi --esp /Volumes/EFI --apply-gva-defaults
```

## License

Code in this repository is licensed under the **MIT License** ([`LICENSE`](LICENSE)). Third-party SDKs (`Lilu`, `MacKernelSDK`) and AMD binary microcode blobs from `linux-firmware` are fetched separately at build time and remain under their respective licenses; see [`third_party/README.md`](third_party/README.md).
