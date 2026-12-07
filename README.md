# GarnetAPU

English | [简体中文](README.zh-CN.md)

GarnetAPU is an open-source macOS 26 graphics, display, compute, and video driver for integrated AMD Radeon 610M (RDNA 2) GPUs on x86_64 OpenCore systems. It ships as a single BootKC `Lilu.kext` plugin (`GarnetAPU.kext`) with an optional AV1/VP9 `MediaExtension`, leaving `/Library/Extensions` untouched.

> [!WARNING]
> GarnetAPU talks to GPU hardware directly and has **not** completed bare-metal hardware verification yet (deferred; tracked as release-blocking in [docs/testing.md](docs/testing.md)). A mismatched macOS build, BIOS quirk, or bad build can freeze the machine, reboot it, or produce blank or corrupted video. Keep an OpenCore `-gapuoff` rescue entry ready and test only on a dedicated machine you can recover, at your own risk; see [LICENSE](LICENSE).

## Supported GPUs

| Integrated GPU | PCI ID | Architecture and IP profile | Status |
| --- | --- | --- | --- |
| Radeon 610M (Raphael / Dragon Range) | `1002:164E` | `GC 10.3.6` (`gfx1036`), `PSP 13.0.5`, `SMU 13.0.5`, `SDMA 5.2.6`, `VCN 3.1.2`, `DCN 3.1.5` | Primary target, unverified on hardware |
| Radeon 610M (Granite Ridge / Fire Range) | `1002:13C0` | `GC 10.3.6` (`gfx1036`), `PSP 13.0.5`, `SMU 13.0.5`, `SDMA 5.2.6`, `VCN 3.1.2`, `DCN 3.1.5` | Primary target, unverified on hardware |
| Radeon 610M (Mendocino 7020 mobile) | `1002:1506` | `GC 10.3.7` (`gfx1036`), `PSP 13.0.8`, `SMU 13.0.8`, `SDMA 5.2.7`, `VCN 3.1.1`, `DCN 3.1.6` | Experimental, unverified on hardware |

Firmware profiles (`gc_10_3_6` and `gc_10_3_7`) are fetched from upstream `linux-firmware` using SHA-256 hashes pinned in [deps/firmware.lock.json](deps/firmware.lock.json) and embedded verbatim into `GarnetAPU.kext` when built with `EMBED_FW=1`. VBIOS images are extracted automatically from ACPI `VFCT` at boot (any explicit OpenCore `ATY,bin_image` property is preserved). Offline kernel cache and userspace ABI checks are verified against x86_64 macOS 26.7.2 Tahoe (`25G332`); dynamic ABI probing and [tools/kc-audit.py](tools/kc-audit.py) keep macOS 15 Sequoia prepared.

## Core features

The default `GarnetAPU.kext` build enables the components below out of the box without extra boot arguments.

| Area | Included by default |
| --- | --- |
| Install and security | Single BootKC kext in `EFI/OC/Kexts/GarnetAPU.kext` with zero `/Library/Extensions` kexts and zero static `IOGraphicsFamily` or `IONDRVSupport` imports. Targets Full SIP (`0x00000000`), sealed SSV, stock AMFI (native or `AMFIAnchor`), and `SecureBootModel=Default`, and also works in relaxed-SIP setups with NullMoth v3.2. Includes a 60-second vendor-GUID NVRAM boot watchdog (skips NVRAM writes on healthy boots), ESP-UUID fallback, and Safe Mode (`-x`) / Recovery (`root-dmg`) bypass. |
| Metal 3, OpenGL, OpenCL, and MPS | Bridges Radeon 610M onto Apple's x86_64 `AMDRadeonX6000` stack with per-instance PCI binding (`164E`/`13C0`/`1506` only; non-610M GPUs run unmodified). Includes automatic ACPI `VFCT` VBIOS extraction, lock-free `_cs_validate_range`/`_cs_validate_page` UMD `HwlComputePipeBankXor = 0` alignment across `AMDRadeonX6000MTLDriver`, `AMDRadeonX6000GLDriver`, and `AMDRadeonVADriver2`, `MTLDevice.isLowPower = YES`, and `AAPL,slot-name = "Built In"`. |
| APU IP engines and power | Native PSP `13.0.5`/`13.0.8` over GPU-MC allocations from `cgsSvcs` (always skipping `DMCUB` to preserve live UEFI GOP firmware), native SMU `13.0.5`/`13.0.8` implementing all 21 `_smu_hw_init` callbacks with `TransferTableSmu2Dram` metrics and live `AllowGfxOff` passthrough, IH 5.2 44-bit DMA interrupt controller (MMIO `IH_RB_WPTR` + `clflush`), single-SDMA channel remap, golden-register replay (`GB_ADDR_CONFIG`, `GL2C_ADDR_MATCH_MASK`, MMHUB ADM), and S3 sleep/wake coordination (`-gapunopm` disables). |
| Shared system RAM and `vtrim` | Uses Apple's split-VRAM `AMDHWMemory` allocator to keep firmware, GPUVM page tables, and display scanout strictly in lower BIOS UMA (`+0x68`) while lazily backing upper GPU allocations (`+0x70`) from 44-bit DDR5 system RAM (`PTE_SYSTEM \| PTE_SNOOPED`, `-gapunogtt` disables). Pairs with asynchronous `vtrim` orphan-mapping reclamation (`gapuvtrim=3072` MiB default, synchronized via `acceleratorLock()`, `getPrepareCount() == 0`, and `AMDAccelVidMemory::free()`). |
| Headless and virtual display | 1-hop runtime late-bound `AMDGarnetAPUBootDisplayController` -> `AMDGarnetAPUFramebuffer` (with minimal AGDC responder) hosted directly inside `GarnetAPU.kext`. Under `gapumode=auto`, picks Mode 1 (`headless`, quiescing dangling UEFI GOP) when a companion display GPU is active, or Mode 2 (`vfb`, pre-login Metal 3 virtual display up to 4K@120Hz HiDPI with zero DCN MMIO writes) when standalone or when the companion GPU is disabled. |
| Hardware video | Apple-signed `AMDRadeonVADriver2` / `AppleGVA` H.264 and HEVC (8/10-bit) decode and encode plus HEIC/QuickLook on VCN `3.1.2`/`3.1.1`, with MMHUB `2.3`/`2.4` remap, `debug.gapu_vcnboost` clock boosting (3-second idle decay), independent encode gate (`gapuvcnenc=0`), and fail-closed `IOGVA*` suppression. Exposes `AMDGarnetAPUVcnUserClient` (RBC Save/Switch/Restore serialized under `GapuVcn3::lockVcn()`) for the AV1/VP9 MediaExtension. |
| Multi-GPU coexistence | Full-SIP coexistence with Garnet RDNA 4 (disjoint PCI IDs, disjoint watchdogs, automatic `gapugva=auto` yield to Garnet VCN 5.0, and automatic failover to Mode 2 `vfb` when Garnet is disabled or parked) and relaxed-SIP coexistence with NullMoth v3.2 NVIDIA RTX (automatic unspoofed yield to `NMGopFB` under `nmhybrid=1..4`, `-nmgopfboff` reclaim, and boot-guard failover). |
| CLI tools and offline audits | Pure Bash 3.2 `tools/install.sh`, `tools/watchdog.sh`, and `tools/probe-collect.sh`; `tools/audit-kext.py` (6-byte PIC trampoline check, BootKC-only import check, and Lilu `< 3072 B` trampoline budget audit); `tools/kc-audit.py`; and native Objective-C probes (`mtl_probe`, `gl_probe`, `vcn_probe`). |

## Optional and experimental features

These components and toggles stay opt-in or experimental while bare-metal coverage is built out.

| Area | Entry point or flag | Notes |
| --- | --- | --- |
| Mode 3 physical display | `gapumode=display` | Opt-in DCN `3.1.5`/`3.1.6` physical output (GOP-inherited links, HUBP/DPP scaling, DMCUB Inbox1 `SET_PIXEL_CLOCK`, AUX/DDC EDID, IH 5.2 HW VBL and boot-head HPD hotplug, 10-bit Night Shift gamma LUT, eDP PWM backlight). Fails closed to Mode 2 `vfb` or Mode 1 `headless` if zero physical sinks are detected. |
| Advanced DCN 3.1 paths | `gapudcnadv=1` | Opt-in DSC 1.2a, HDMI 2.1 FRL, DP 1.4 cold link training, and HDAU Azalia ELD on top of Mode 3. |
| AV1 / VP9 MediaExtension | `src/mediaext/`, `make -C src/mediaext register` | SIP-clean `GarnetAPU.app` + `GarnetAPUVideoDecoder.appex` decoding AV1 (8/10-bit) and VP9 via `AMDGarnetAPUVcnUserClient` (`-gapunomediaext` disables the kernel bridge). |
| Dynamic VM UMD backend | `gapuumd=vm` | Opt-in lazy `newUserClient` dynamic Mach-O `__TEXT` patching via `vm_map_write_user` instead of default `_cs_validate_range`/`_cs_validate_page` patching. |
| Read-only hardware probe | `-gapuprobe`, `tools/probe-collect.sh` | Publishes PCI, BAR, UMA, IP Discovery, ACPI `VFCT`, and GOP state under `GapuProbe,*` with zero Apple kext hooks and zero MMIO/NVRAM writes. |
| Bring-up triage toggles | `gapupsp=apple`, `gapunogfxoff=1`, `gapuvcnenc=0`, `gapudcc=0` | Independent A/B fallbacks for Apple-compat PSP hooks, GFXOFF clamping, VCN hardware encode, and non-scanout DCC. |

## Known limits

Bare-metal verification has not started yet (`UNTESTED / RELEASE-BLOCKING`). Raphael (`1002:164E`), Granite Ridge (`1002:13C0`), Mendocino (`1002:1506`), and macOS 15 Sequoia have only passed offline host tests, mock-hardware simulations, Darwin kext builds, and `25G332` kernel cache audits. Follow the staged hardware checklist in [docs/testing.md](docs/testing.md) before treating any mode as verified.

RDNA 3 and RDNA 3.5 integrated GPUs (`760M`, `780M`, `890M`) are out of scope because Apple's `AMDRadeonX6000` stack stops at RDNA 2 (`gfx10.3`). FairPlay 2.x/3.x/4.x hardware DRM is unsupported because PSP 13 rejects Navi 23 TA signatures. Native Vulkan 1.4 and Metal 4 are out of scope (Apple's x86_64 stack caps at Metal 3).

Running an accelerated 610M simultaneously alongside an Apple-native discrete Navi 21/23 card shares `AMDRadeonX6000` UMD binaries; GarnetAPU detects native Navi 21/23 PCI IDs (`73A*`/`73B*`/`73E*`/`73F*`) and refuses global `_cs_validate_range` UMD patching automatically.

## Installation

> [!IMPORTANT]
> GarnetAPU targets bare-metal x86_64 OpenCore PCs running macOS 26.x with `Lilu.kext` 1.7.2 or newer (or `-lilubetaall` on older Lilu builds). Enable the integrated GPU in BIOS with at least 512 MiB UMA frame buffer, mount your EFI System Partition before running `tools/install.sh`, and keep an OpenCore boot entry with `-gapuoff` available for recovery.

> [!NOTE]
> Multi-GPU setups: with **Garnet RDNA 4**, keep Full SIP (`0x00000000`) and place `GarnetAPU.kext` after `Lilu.kext`, `AMFIAnchor.kext`, `GarnetAnchorInjector.kext`, `Garnet.kext`, and `GarnetAccel.kext` in `Kernel -> Add`. With **NullMoth v3.2** (relaxed SIP `0x0A43`), `GarnetAPU.kext` stays in `EFI/OC/Kexts/` without `IONDRVSupport`; under `nmhybrid=1..4` without `-nmgopfboff`, GarnetAPU yields 610M unspoofed to `NMGopFB` automatically (pass `-nmgopfboff` to reclaim 610M for GarnetAPU). Do not install `NMXGPU.kext` alongside `GarnetAPU.kext`. See [docs/coexistence.md](docs/coexistence.md).

> [!WARNING]
> Before installing any macOS Software Update (including minor point updates), disable GarnetAPU with `-gapuoff` or restore your pre-install ESP backup with `tools/install.sh --restore`. System updates rebuild the kernel collections and should be checked with `tools/audit-kext.py` before re-enabling.

### Operating modes

| Mode | Boot-arg | SIP posture | Behavior |
| --- | --- | --- | --- |
| Mode 1 (`headless`) | `gapumode=auto` (with active dGPU) or `gapumode=headless` | Full SIP (`0x00000000`) or NullMoth relaxed SIP | Displayless co-GPU (`isHeadless=YES`, `isLowPower=YES`, dangling UEFI GOP quiesced, 0 framebuffers spawned) |
| Mode 2 (`vfb`) | `gapumode=auto` (standalone / dGPU off) or `gapumode=vfb` | Full SIP (`0x00000000`) | Pre-login Metal 3 virtual display (1080p/1440p/4K HiDPI @ 60/120 Hz, timer VBL, zero DCN MMIO writes) |
| Mode 3 (`display`, opt-in) | `gapumode=display` | Full SIP (`0x00000000`) | Physical DCN `3.1.5`/`3.1.6` output (HDMI/DP/eDP); fails closed to `vfb`/`headless` if 0 physical sinks are found |

### 1. Build `GarnetAPU.kext` with embedded firmware

Fetch SHA-256 verified firmware blobs and compile `GarnetAPU.kext` (see [Building from source](#building-from-source) and [docs/building.md](docs/building.md)):

```sh
bash tools/fetch-firmware.sh
make fw-gen PROFILES="gc_10_3_6"
make -C src/plugin EMBED_FW=1
```

### 2. Start with the read-only probe (`-gapuprobe`)

Mount your EFI partition, preview the ESP change, and run one read-only probe boot before enabling full bring-up:

```sh
bash tools/install.sh --install-efi --esp /Volumes/EFI --boot-args "-gapuprobe" --dry-run
sudo bash tools/install.sh --install-efi --esp /Volumes/EFI --boot-args "-gapuprobe"
```

After rebooting, collect hardware and ACPI `VFCT` diagnostics:

```sh
bash tools/probe-collect.sh
```

### 3. Install for normal operation and verify

1. Install `GarnetAPU.kext` without `-gapuprobe` (for first-time bring-up, follow the staged triage flags in [docs/testing.md](docs/testing.md)):

   ```sh
   sudo bash tools/install.sh --install-efi --esp /Volumes/EFI
   ```

   `tools/install.sh` backs up `EFI/OC/config.plist` to `EFI/OC/config.plist.garnetapu-pre`, inserts `GarnetAPU.kext` in the right `Kernel -> Add` order, and installs `/Library/Application Support/GarnetAPU/watchdog.sh` plus the `org.garnetapu.watchdog` `LaunchDaemon` (never modifying Garnet or NullMoth backup paths).

2. Reboot and verify driver status and security posture:

   ```sh
   sysctl debug.gapu_status
   bash tools/install.sh --verify-full-sip
   bash tools/watchdog.sh --status
   ```

3. Optional: set verified `com.apple.AppleGVA` AMD hardware defaults (userspace, Full SIP safe) and build/register the AV1/VP9 `MediaExtension`:

   ```sh
   sudo bash tools/install.sh --apply-gva-defaults
   make -C src/mediaext register
   ```

### Troubleshooting, uninstall, and recovery

| Task | CLI or boot action |
| --- | --- |
| Bypass GarnetAPU for one boot | Add `-gapuoff` in OpenCore `boot-args` (or boot Safe Mode `-x` / macOS Recovery, which bypass GarnetAPU automatically). |
| Inspect live driver telemetry | Run `sysctl debug.gapu_status` and `log show --last 5m --predicate 'eventMessage CONTAINS "GarnetAPU" OR eventMessage CONTAINS "gapu"'`. |
| Tune VCN clock boost | `sudo sysctl debug.gapu_vcnboost=1` (`0` = off, `1` = auto 3 s decay, `2` = always boosted). |
| Collect read-only hardware probe bundle | Boot with `-gapuprobe` and run `bash tools/probe-collect.sh`. |
| Check or reset the 60-second boot watchdog | After two incomplete boots in a row (`count >= 2` in vendor-GUID NVRAM `47415055-6172-4E65-8061-707557646F67:GarnetAPUBootWatchdog`), GarnetAPU parks fail-closed before hooking. Override once with `-gapunowatchdog` or run `sudo bash tools/watchdog.sh --disarm`. |
| Uninstall and restore EFI | Run `sudo bash tools/install.sh --restore --esp /Volumes/EFI` to restore `EFI/OC/config.plist.garnetapu-pre` and remove GarnetAPU kext, watchdog, and staging files without touching Garnet or NullMoth artifacts. |

## Building from source

Binary microcode, Apple kernel caches, and external SDKs are not stored in this repository. Prepare these inputs before building `GarnetAPU.kext`:

| Dependency | Source / revision | Purpose |
| --- | --- | --- |
| `MacKernelSDK` | [Acidanthera MacKernelSDK](https://github.com/acidanthera/MacKernelSDK) (BSD-3-Clause) | Kernel SDK (`MKSDK`) for `GarnetAPU.kext` |
| `Lilu` | [Acidanthera Lilu](https://github.com/acidanthera/Lilu) (BSD-3-Clause, 1.7.2+) | Headers and `Lilu/Library/plugin_start.cpp` (`LILU_DIR`) |
| `linux-firmware` | Tag `20261124` pinned in [deps/firmware.lock.json](deps/firmware.lock.json) | Verified `gc_10_3_6` / `gc_10_3_7` microcode fetched into `build/fw/` by `tools/fetch-firmware.sh` |
| macOS 26.x kernel collections | `BootKernelExtensions.kc` / `SystemKernelExtensions.kc` | Optional offline hook, PIC, and import verification via `tools/audit-kext.py` and `tools/kc-audit.py` |

Host unit tests, mock-hardware bring-up simulation, and 20,000-iteration fuzzing run on Linux or macOS without any Apple SDK or firmware downloads:

```sh
make CC=gcc test
make CC=clang test
make CC=clang fuzz
```

Quick kext build and offline kernel cache audit (on macOS with Xcode CLT, or cross-compiled on Linux with `clang` and cctools `ld64`; see [docs/building.md](docs/building.md) and [third_party/README.md](third_party/README.md)):

```sh
bash tools/fetch-firmware.sh
make fw-gen PROFILES="gc_10_3_6"
make -C src/plugin EMBED_FW=1
make audit-kext KC_DIR=/path/to/kc/dir
```

Build native macOS verification probes (`mtl_probe`, `gl_probe`, `vcn_probe`) and the optional AV1/VP9 `MediaExtension`:

```sh
make probes
make -C src/mediaext
```

### Repository layout

| Path | Contents |
| --- | --- |
| `src/common/` | Shared C11 core: ASIC table, ACPI `VFCT`/ATOM, mode/coexistence/watchdog policy, IP Discovery normalization, PSP 13, SMU 13, IH 5.2, DCN 3.1/DMCUB/EDID, VCN 3 RDECODE, AV1/VP9 bitstream parsers, and Mach-O scanner |
| `src/plugin/` | `GarnetAPU.kext` (BootKC Lilu plugin: PCI owner, mode policy, VFCT, resolver, firmware store, `hw_ip/`, `power/`, `mem/`, `vcn/`, `display/` late-bound framebuffer + DCN 3.1, `umd/`, and `probe/`) |
| `src/mediaext/` | Optional `GarnetAPU.app` host and `GarnetAPUVideoDecoder.appex` (AV1/VP9 `MediaExtension`) |
| `tests/` | ASan/UBSan unit tests (`test_common.c`), mock MMIO/SMN/GPU-MC bring-up simulator (`test_sim_bringup.c`), and parser fuzzer (`fuzz_parsers.c`) |
| `deps/firmware.lock.json` | Pinned `linux-firmware` URLs, file sizes, and SHA-256 digests |
| `third_party/` | Setup instructions and redistribution policy for `MacKernelSDK`, `Lilu`, and AMD microcode |
| `tools/` | `audit-kext.py`, `kc-audit.py`, `check-hygiene.sh`, `fetch-firmware.sh`, `gen-fw-asm.sh`, `install.sh`, `watchdog.sh`, `probe-collect.sh`, `audit-userspace-macos.sh`, and `probes/` |
| `docs/` | [Documentation index](docs/README.md), architecture, configuration, coexistence, build, hardware test plan, and Tahoe ABI notes |

## Architecture and runtime controls

```text
  Metal 3 / OpenGL / OpenCL / MPS / VideoToolbox / Safari / WindowServer
         │                                               │
         ▼                                               ▼
  AMDRadeonX6000MTLDriver / GLDriver /        GarnetAPUVideoDecoder.appex
  AMDRadeonVADriver2 (pipeBankXor=0)          (AV1/VP9 MediaExtension)
         │                                               │
         ▼                                               ▼ IOUserClient (vcnLock)
  Apple AMDRadeonX6000 / HWServices / HWLibs   AMDGarnetAPUBootDisplayController
  (Navi 23 template, APU IPs & FW swapped)     └── AMDGarnetAPUFramebuffer (1-hop late-bind)
         ▲                                               ▲
         └───────────────┬───────────────────────────────┘
                         │  routeMultipleLong (6B PIC-safe) + BootKC IOService
                  GarnetAPU.kext (EFI/OC/Kexts/, 0 SysKC static imports)
                         │
                  Lilu.kext (1.7.2+) -> OpenCore BootKC
```

`GarnetAPU.kext` binds strictly to real `1002:164E`, `1002:13C0`, and `1002:1506` PCI devices, extracts VBIOS from ACPI `VFCT`, normalizes IP Discovery versions in `_create_discovery_tbl`, runs native PSP 13, SMU 13, and IH 5.2 engines, applies APU golden registers and MMHUB `2.3`/`2.4` remaps, splits lower real-UMA scanout/page-table allocations from lazily wired 44-bit DDR5 upper VRAM (with asynchronous `vtrim`), and serializes VCN `3.1.x` between `AMDRadeonX6000` and `AMDGarnetAPUVcnUserClient`.

For display output, `AMDGarnetAPUBootDisplayController` attaches to `IOPCIDevice` at `IOProbeScore = 30000` (`IOMatchCategory = IOFramebuffer`, hosting AGDC), then dynamically synthesizes `AMDGarnetAPUFramebuffer` as a 1-hop child via `LateMetaClass` and a cloned `IOFramebuffer` vtable once `IOGraphicsFamily` loads from `SystemKernelExtensions.kc`. All three modes (headless, virtual display, and opt-in physical DCN `3.1.5`/`3.1.6`) run from the same BootKC binary.

### Boot arguments and sysctls

Normal installations do not need any `gapu*` boot arguments. The switches below are for mode selection, triage, or opt-in features.

| Category | Flags |
| --- | --- |
| Emergency and feature disable switches | `-gapuoff` (disable GarnetAPU completely), `-gapunowatchdog` (ignore parked boot watchdog), `-gapunobootkcfb` (disable late-bound BootKC framebuffer), `-gapunoih` (disable IH 5.2 hardware ICM), `-gapunopm` (disable S3 power-management hooks), `-gapunogtt` (disable Shared-RAM Mechanism B), `-gapunovtrim` (disable async `vtrim`), `-gapunoumd` (disable UMD `HwlComputePipeBankXor` patching), `-gapunovcn` (disable VCN and strip `IOGVA*`), `-gapunostamppoll` (disable 1 ms VCN stamp poller), `-gapunomediaext` (disable `AMDGarnetAPUVcnUserClient`), `gapuvcnenc=0` (disable VCN hardware encode while keeping decode), `gapudcc=0` (disable non-scanout DCC) |
| Mode, triage, and opt-in boot arguments | `-gapuprobe` (read-only hardware probe), `gapumode=auto\|headless\|vfb\|display` (operating mode; `display` opts into Mode 3), `gapugva=auto\|prefer\|off` (`AppleGVA` arbitration), `gapupsp=apple` (Apple-compat PSP fallback), `gapunogfxoff=1` or `-gapunogfxoff` (clamp SMU `AllowGfxOff` disabled), `gapuvtrim=<MB>` (`vtrim` threshold, default `3072`, min `256`), `gapuumd=cs\|vm` (UMD patching backend), `gapudcnadv=1` (Mode 3 DSC/FRL/DP-LT/HDAU), `gapuwatchdog-eager=1` (arm watchdog on every boot) |
| Runtime sysctls | `debug.gapu_status` (read-only driver, PSP, GFXOFF, HWLibs, framebuffer, VCN, shared-RAM, and UMD summary), `debug.gapu_vcnboost=0\|1\|2` (VCN clock boost: `0` off, `1` auto 3 s decay, `2` always) |

More documentation: [docs/README.md](docs/README.md), [docs/architecture.md](docs/architecture.md), [docs/configuration.md](docs/configuration.md), [docs/coexistence.md](docs/coexistence.md), [docs/building.md](docs/building.md), [docs/testing.md](docs/testing.md), [docs/tahoe-abi-notes.md](docs/tahoe-abi-notes.md), and [CONTRIBUTING.md](CONTRIBUTING.md).

## Credits and licenses

GarnetAPU source code is licensed under the [MIT License](LICENSE). No proprietary AMD microcode or Apple binaries are stored in this repository. Build scripts fetch upstream `linux-firmware` microcode verified against [deps/firmware.lock.json](deps/firmware.lock.json) and bundle AMD's `LICENSE.amdgpu` verbatim inside `GarnetAPU.kext/Contents/Resources/` when `EMBED_FW=1`. External build SDKs (`MacKernelSDK` and `Lilu`, BSD-3-Clause) are fetched separately per [third_party/README.md](third_party/README.md).

Hardware register offsets, wire structures, and protocol definitions reference upstream MIT-licensed Linux `amdgpu` and Mesa headers. AMD and Apple do not sponsor or endorse GarnetAPU.
