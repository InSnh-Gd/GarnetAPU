# GarnetAPU

English | [简体中文](README.zh-CN.md)

GarnetAPU is an open-source macOS 26 graphics, display, compute, and video driver for integrated AMD Radeon 610M (RDNA 2) GPUs on x86_64 OpenCore systems. It ships as a single BootKC `Lilu.kext` plugin (`GarnetAPU.kext`) with an optional AV1/VP9 `MediaExtension`.

> [!WARNING]
> GarnetAPU talks to GPU hardware directly and has **not** been tested on physical hardware yet. Offline builds and kernel cache audits pass, and the hardware verification checklist lives in [docs/testing.md](docs/testing.md). A mismatched macOS build, BIOS quirk, or bad build can freeze the machine, reboot it, or output blank or corrupted video. Keep an OpenCore `-gapuoff` boot entry ready and use it only on a recoverable test machine at your own risk; see [LICENSE](LICENSE).

## Supported GPUs

| Integrated GPU | PCI ID | IP profile | Status |
| --- | --- | --- | --- |
| Radeon 610M (Raphael / Dragon Range) | `1002:164E` | `GC 10.3.6`, `PSP 13.0.5`, `SMU 13.0.5`, `SDMA 5.2.6`, `VCN 3.1.2`, `DCN 3.1.5` | Primary target, unverified on hardware |
| Radeon 610M (Granite Ridge / Fire Range) | `1002:13C0` | `GC 10.3.6`, `PSP 13.0.5`, `SMU 13.0.5`, `SDMA 5.2.6`, `VCN 3.1.2`, `DCN 3.1.5` | Primary target, unverified on hardware |
| Radeon 610M (Mendocino 7020 mobile) | `1002:1506` | `GC 10.3.7`, `PSP 13.0.8`, `SMU 13.0.8`, `SDMA 5.2.7`, `VCN 3.1.1`, `DCN 3.1.6` | Experimental, unverified on hardware |

Firmware sets (`gc_10_3_6` and `gc_10_3_7`) are fetched from upstream `linux-firmware` using SHA-256 digests pinned in [deps/firmware.lock.json](deps/firmware.lock.json) and embedded into `GarnetAPU.kext` when built with `EMBED_FW=1`. VBIOS images are read automatically from ACPI `VFCT` at boot (an explicit OpenCore `ATY,bin_image` property overrides it). Offline kernel cache and userspace checks target x86_64 macOS 26.7.2 (`25G332`), while dynamic ABI probing and [tools/kc-audit.py](tools/kc-audit.py) also track macOS 15 Sequoia.

## Core features

Default builds enable the components below without extra boot arguments.

| Area | Included by default |
| --- | --- |
| Install and security | Single `EFI/OC/Kexts/GarnetAPU.kext` with no static `IOGraphicsFamily` or `IONDRVSupport` imports. Targets Full SIP (`0x00000000`), sealed SSV, stock AMFI (native or `AMFIAnchor`), and `SecureBootModel=Default`, and also works in relaxed-SIP setups with NullMoth v3.2. Includes a 60-second NVRAM boot watchdog (no NVRAM writes on healthy boots), plus Safe Mode (`-x`) and Recovery bypass. |
| Graphics and compute | Bridges Radeon 610M onto Apple's x86_64 `AMDRadeonX6000` stack for Metal 3, OpenGL, OpenCL, and MPS. Binds strictly to unspoofed `164E`/`13C0`/`1506` devices so companion dGPUs run untouched; patches Metal, OpenGL, and VA texture tiling alignment and reports an internal low-power GPU (`isLowPower=YES`, `AAPL,slot-name="Built In"`). |
| APU IP engines and power | Native PSP `13.0.5`/`13.0.8` firmware loader (never reloads live UEFI GOP DMCUB), SMU `13.0.5`/`13.0.8` power and clock control (live `AllowGfxOff` passthrough), IH 5.2 hardware interrupt controller, single-SDMA channel remap, golden-register replay across resets, and S3 sleep/wake hooks. |
| Shared system RAM | Keeps firmware, page tables, and display scanout in lower BIOS UMA while backing large GPU allocations from 44-bit DDR5 system RAM past the 512 MiB UMA limit, paired with asynchronous idle-mapping trimming (`vtrim`, default threshold 3072 MiB). |
| Headless and virtual display | Runtime late-bound `IOFramebuffer` and minimal AGDC inside `GarnetAPU.kext`. Under `gapumode=auto`, runs headless (disabling leftover UEFI GOP scanout) when another active display GPU is present, or brings up a pre-login Metal 3 virtual display (`vfb`, up to 4K@120Hz HiDPI, no DCN writes) when standalone or when the dGPU is off. |
| Hardware video | Apple-signed `AMDRadeonVADriver2` / `AppleGVA` H.264 and HEVC (8/10-bit) decode and encode plus HEIC/QuickLook on VCN `3.1.2`/`3.1.1`, with VCN clock boost (3-second idle decay) and an independent encode switch. Exposes a kernel VCN user client for the optional AV1/VP9 `MediaExtension`. |
| Multi-GPU coexistence | Coexists with Garnet RDNA 4 under Full SIP (yields `AppleGVA` to Garnet VCN 5.0 by default, switches to `vfb` automatically if Garnet is disabled or parked) and with NullMoth v3.2 under relaxed SIP (yields 610M unspoofed to `NMGopFB` under `nmhybrid=1..4` unless `-nmgopfboff` is passed). |
| Tooling and audits | Bash 3.2 `install.sh`, `watchdog.sh`, and `probe-collect.sh`; offline hook and kernel cache auditors (`audit-kext.py`, `kc-audit.py`); and Metal, OpenGL, and VideoToolbox probes. |

## Optional and experimental features

| Area | Entry point or flag | Notes |
| --- | --- | --- |
| Physical display (Mode 3) | `gapumode=display` | Drives DCN `3.1.5`/`3.1.6` outputs (HDMI, DP, hybrid laptop eDP backlight, DMCUB mode switching, EDID, IH 5.2 VBL and hotplug, 10-bit Night Shift gamma LUT). Falls back to `vfb` or `headless` if no physical monitor is detected. |
| Extended DCN 3.1 paths | `gapudcnadv=1` | Enables DSC 1.2a, HDMI 2.1 FRL, DP 1.4 cold link training, and HDAU audio ELD on Mode 3. |
| AV1 / VP9 MediaExtension | `src/mediaext/`, `make -C src/mediaext register` | Builds and registers `GarnetAPU.app` + `GarnetAPUVideoDecoder.appex` for hardware AV1 (8/10-bit) and VP9 decode (`-gapunomediaext` disables the kernel bridge). |
| Dynamic VM UMD patcher | `gapuumd=vm` | Uses dynamic Mach-O scanning and `vm_map_write_user` instead of default code-signing validation callbacks. |
| Read-only hardware probe | `-gapuprobe`, `tools/probe-collect.sh` | Publishes PCI, BAR, UMA, IP Discovery, ACPI `VFCT`, and GOP state under `GapuProbe,*` without hooking Apple kexts or writing MMIO/NVRAM. |
| Bring-up fallbacks | `gapupsp=apple`, `gapunogfxoff=1`, `gapuvcnenc=0`, `gapudcc=0` | A/B switches for Apple-compat PSP hooks, GFXOFF clamp, VCN hardware encode, and non-scanout DCC. |

## Known limits

None of the target GPUs (Raphael `1002:164E`, Granite Ridge `1002:13C0`, Mendocino `1002:1506`) or macOS 15 Sequoia have completed physical hardware testing yet. Only host unit tests, mock-hardware simulations, Darwin kext builds, and `25G332` kernel cache audits have run so far; see [docs/testing.md](docs/testing.md) for the staged verification plan.

RDNA 3 and RDNA 3.5 integrated GPUs (`760M`, `780M`, `890M`) are unsupported because Apple's x86_64 `AMDRadeonX6000` stack ends at RDNA 2. FairPlay hardware DRM does not work because PSP 13 rejects Navi 23 TA signatures. Graphics support caps at Apple's x86_64 Metal 3 (no native Vulkan 1.4 or Metal 4).

Running an accelerated 610M alongside an Apple-native discrete Navi 21/23 card shares the same `AMDRadeonX6000` UMD libraries. GarnetAPU detects native Navi 21/23 PCI IDs (`73A*`/`73B*`/`73E*`/`73F*`) and skips global UMD tiling patches automatically so the discrete GPU is not corrupted.

## Installation

> [!IMPORTANT]
> Requires a bare-metal x86_64 OpenCore PC running macOS 26.x with `Lilu.kext` 1.7.2 or newer (or `-lilubetaall` on older Lilu builds). Enable the iGPU in BIOS with at least 512 MiB UMA frame buffer, mount your EFI partition before running `tools/install.sh`, and keep an OpenCore `-gapuoff` boot entry ready.

> [!NOTE]
> Multi-GPU setups: with Garnet RDNA 4, keep Full SIP (`0x00000000`) and order `GarnetAPU.kext` after `Lilu`, `AMFIAnchor`, `GarnetAnchorInjector`, `Garnet`, and `GarnetAccel`. With NullMoth v3.2 (relaxed SIP `0x0A43`), keep `GarnetAPU.kext` in `EFI/OC/Kexts/`; pass `-nmgopfboff` alongside `nmhybrid=1..4` if you want GarnetAPU rather than `NMGopFB` to own the 610M. Do not install `NMXGPU.kext` alongside `GarnetAPU.kext`. See [docs/coexistence.md](docs/coexistence.md).

> [!WARNING]
> Before installing any macOS Software Update (including point updates), disable GarnetAPU with `-gapuoff` or restore your pre-install config with `tools/install.sh --restore`. System updates rebuild kernel collections and should be checked with `tools/audit-kext.py` before re-enabling.

### Operating modes

| Mode | Boot-arg | Use case |
| --- | --- | --- |
| Mode 1 (`headless`) | `gapumode=auto` (with active dGPU) or `gapumode=headless` | Displayless co-GPU, disables leftover UEFI GOP scanout, spawns no framebuffer |
| Mode 2 (`vfb`) | `gapumode=auto` (standalone or dGPU off) or `gapumode=vfb` | Monitorless Metal 3 virtual display (1080p/1440p/4K HiDPI @ 60/120 Hz, no DCN writes) |
| Mode 3 (`display`) | `gapumode=display` | Physical DCN output (HDMI/DP/eDP); drops back to `vfb` or `headless` if no monitor is found |

### 1. Prepare `GarnetAPU.kext`

Extract a pre-release archive, or build from source (see [docs/building.md](docs/building.md)):

```sh
bash tools/fetch-firmware.sh
make fw-gen PROFILES="gc_10_3_6 gc_10_3_7"
make -C src/plugin EMBED_FW=1
```

### 2. Run one read-only probe boot (`-gapuprobe`)

Mount your EFI partition, preview the changes, and boot once in read-only probe mode to check registers and ACPI `VFCT`:

```sh
bash tools/install.sh --install-efi --esp /Volumes/EFI --boot-args "-gapuprobe" --dry-run
sudo bash tools/install.sh --install-efi --esp /Volumes/EFI --boot-args "-gapuprobe"
```

After rebooting, collect the probe output:

```sh
bash tools/probe-collect.sh
```

### 3. Install and check status

1. Install without `-gapuprobe` (for initial hardware bring-up, follow the staged flags in [docs/testing.md](docs/testing.md)):

   ```sh
   sudo bash tools/install.sh --install-efi --esp /Volumes/EFI
   ```

   `tools/install.sh` saves a backup to `EFI/OC/config.plist.garnetapu-pre`, places `GarnetAPU.kext` in `Kernel -> Add`, and installs `/Library/Application Support/GarnetAPU/watchdog.sh` plus the `org.garnetapu.watchdog` `LaunchDaemon` without touching Garnet or NullMoth backups.

2. Reboot and check runtime status:

   ```sh
   sysctl debug.gapu_status
   bash tools/install.sh --verify-full-sip
   bash tools/watchdog.sh --status
   ```

3. Optional: apply `com.apple.AppleGVA` AMD hardware defaults, or build and register the AV1/VP9 `MediaExtension`:

   ```sh
   sudo bash tools/install.sh --apply-gva-defaults
   make -C src/mediaext register
   ```

### Troubleshooting, uninstall, and recovery

| Task | Command or boot action |
| --- | --- |
| Skip GarnetAPU for one boot | Add `-gapuoff` to OpenCore `boot-args`. Safe Mode (`-x`) and Recovery bypass GarnetAPU automatically. |
| Inspect status and logs | `sysctl debug.gapu_status`; `log show --last 5m --predicate 'eventMessage CONTAINS "GarnetAPU" OR eventMessage CONTAINS "gapu"'`. |
| Adjust VCN boost | `sudo sysctl debug.gapu_vcnboost=1` (`0` off, `1` auto with 3 s decay, `2` always on). |
| Reset the 60-second watchdog | After two incomplete boots in a row, GarnetAPU parks before hooking. Pass `-gapunowatchdog` for one boot, or reset with `sudo bash tools/watchdog.sh --disarm`. |
| Uninstall and restore EFI | `sudo bash tools/install.sh --restore --esp /Volumes/EFI` (restores `config.plist.garnetapu-pre` and removes GarnetAPU files and watchdog). |

## Building from source

Firmware blobs, Apple kernel collections, and external SDKs are kept out of git. Prepare these before building `GarnetAPU.kext`:

| Dependency | Source / revision | Purpose |
| --- | --- | --- |
| `MacKernelSDK` | [Acidanthera MacKernelSDK](https://github.com/acidanthera/MacKernelSDK) (BSD-3-Clause) | Kernel SDK (`MKSDK`) |
| `Lilu` | [Acidanthera Lilu](https://github.com/acidanthera/Lilu) (BSD-3-Clause, 1.7.2+) | Headers and `Lilu/Library/plugin_start.cpp` (`LILU_DIR`) |
| `linux-firmware` | Tag `20261124` pinned in [deps/firmware.lock.json](deps/firmware.lock.json) | Fetched and SHA-256 checked into `build/fw/` by `tools/fetch-firmware.sh` |
| macOS 26.x kernel collections | `BootKernelExtensions.kc` / `SystemKernelExtensions.kc` | Optional offline checks via `audit-kext.py` and `kc-audit.py` |

Host tests, mock-hardware simulation, and 20,000-iteration fuzzing run on Linux or macOS without any Apple SDK or firmware:

```sh
make CC=gcc test
make CC=clang test
make CC=clang fuzz
```

Build `GarnetAPU.kext` and run the offline audit (macOS Xcode CLT, or Linux `clang` + cctools `ld64`; see [docs/building.md](docs/building.md) and [third_party/README.md](third_party/README.md)):

```sh
bash tools/fetch-firmware.sh
make fw-gen PROFILES="gc_10_3_6 gc_10_3_7"
make -C src/plugin EMBED_FW=1
make audit-kext KC_DIR=/path/to/kc/dir
```

Build macOS probes and the optional `MediaExtension`:

```sh
make probes
make -C src/mediaext
```

### Repository layout

| Path | Contents |
| --- | --- |
| `src/common/` | Portable C11 core (ASIC table, ACPI `VFCT`/ATOM, mode and watchdog logic, IP Discovery, PSP 13, SMU 13, IH 5.2, DCN 3.1/EDID, VCN 3 RDECODE, AV1/VP9 parsers, Mach-O scanner) |
| `src/plugin/` | `GarnetAPU.kext` sources (PCI binding, mode policy, VFCT, resolver, `hw_ip/`, `power/`, `mem/`, `vcn/`, `display/`, `umd/`, `probe/`) |
| `src/mediaext/` | Optional `GarnetAPU.app` host and `GarnetAPUVideoDecoder.appex` |
| `tests/` | Unit tests (`test_common.c`), mock hardware bring-up (`test_sim_bringup.c`), and fuzzer (`fuzz_parsers.c`) |
| `deps/firmware.lock.json` | Pinned `linux-firmware` paths, sizes, and SHA-256 digests |
| `third_party/` | SDK setup and firmware redistribution terms |
| `tools/` | Offline auditors, firmware scripts, installer, watchdog, hardware probe collector, and `probes/` |
| `docs/` | [Documentation index](docs/README.md) and subsystem guides |

## Architecture and boot arguments

```text
  Metal 3 / OpenGL / OpenCL / MPS / VideoToolbox / Safari / WindowServer
         │                                               │
         ▼                                               ▼
  AMDRadeonX6000MTLDriver / GLDriver /        GarnetAPUVideoDecoder.appex
  AMDRadeonVADriver2 (pipeBankXor=0)          (AV1/VP9 MediaExtension)
         │                                               │
         ▼                                               ▼ IOUserClient (vcnLock)
  Apple AMDRadeonX6000 / HWServices / HWLibs   AMDGarnetAPUBootDisplayController
  (Navi 23 template, APU IPs & FW swapped)     └── AMDGarnetAPUFramebuffer (late-bound)
         ▲                                               ▲
         └───────────────┬───────────────────────────────┘
                         │  routeMultipleLong (6B PIC-safe) + BootKC IOService
                  GarnetAPU.kext (EFI/OC/Kexts/)
                         │
                  Lilu.kext (1.7.2+) -> OpenCore BootKC
```

The kernel side maps 610M onto `AMDRadeonX6000`'s Navi 23 path and swaps in APU IP Discovery, PSP 13, SMU 13, IH 5.2, MMHUB `2.3`/`2.4`, and split-pool shared memory. For display output, `AMDGarnetAPUBootDisplayController` (`IOProbeScore = 31000`) hosts AGDC and attaches `AMDGarnetAPUFramebuffer` dynamically once `IOGraphicsFamily` loads. Detailed internals and lock ordering live in [docs/architecture.md](docs/architecture.md) and [docs/tahoe-abi-notes.md](docs/tahoe-abi-notes.md).

### Common flags and sysctls

Full reference in [docs/configuration.md](docs/configuration.md).

| Category | Flags |
| --- | --- |
| Disable and triage | `-gapuoff` (disable driver), `-gapunowatchdog` (ignore watchdog), `-gapunobootkcfb` (disable framebuffer), `-gapunoih` (disable IH 5.2), `-gapunopm` (disable S3 hooks), `-gapunogtt` (disable shared RAM), `-gapunovtrim` (disable `vtrim`), `-gapunoumd` (disable UMD tiling patch), `-gapunovcn` (disable VCN and strip `IOGVA*`), `-gapunostamppoll` (disable 1 ms poll), `-gapunomediaext` (disable VCN user client), `gapuvcnenc=0` (disable VCN encode only), `gapudcc=0` (disable non-scanout DCC) |
| Mode and opt-in | `-gapuprobe` (read-only probe), `gapumode=auto\|headless\|vfb\|display`, `gapugva=auto\|prefer\|off`, `gapupsp=apple` (Apple-compat PSP), `gapunogfxoff=1` or `-gapunogfxoff` (disable GFXOFF), `gapuvtrim=<MB>` (default `3072`, min `256`), `gapuumd=cs\|vm`, `gapudcnadv=1` (Mode 3 extended DCN), `gapuwatchdog-eager=1` (arm watchdog every boot) |
| Sysctls | `debug.gapu_status` (read-only status line), `debug.gapu_vcnboost=0\|1\|2` (VCN boost: `0` off, `1` auto 3 s decay, `2` always on) |

More documentation: [CHANGES.md](CHANGES.md), [docs/README.md](docs/README.md), [docs/architecture.md](docs/architecture.md), [docs/configuration.md](docs/configuration.md), [docs/coexistence.md](docs/coexistence.md), [docs/building.md](docs/building.md), [docs/testing.md](docs/testing.md), [docs/tahoe-abi-notes.md](docs/tahoe-abi-notes.md), and [CONTRIBUTING.md](CONTRIBUTING.md).

## Credits and licenses

GarnetAPU source code is licensed under the [MIT License](LICENSE). When built with `EMBED_FW=1`, the build scripts fetch verified microcode from upstream `linux-firmware` and bundle `LICENSE.amdgpu` verbatim in `GarnetAPU.kext/Contents/Resources/`. External build SDKs (`MacKernelSDK` and `Lilu`, BSD-3-Clause) are fetched separately per [third_party/README.md](third_party/README.md).

Hardware register offsets, wire structures, and protocol definitions reference upstream MIT-licensed Linux `amdgpu` and Mesa headers. AMD and Apple do not sponsor or endorse GarnetAPU.
