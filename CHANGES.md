# GarnetAPU changelog

Single-kext BootKC macOS 26 Tahoe (`x86_64`) graphics, display, compute, and video driver for integrated AMD Radeon 610M RDNA 2 GPUs (`1002:164E`, `1002:13C0`, `1002:1506`), paired with an optional userspace AV1/VP9 `MediaExtension` (`GarnetAPU.app` + `GarnetAPUVideoDecoder.appex`).

## Release v0.1.0 (pre-release)

> **Bare-metal status: `UNTESTED / RELEASE-BLOCKING`.** All offline gates (host unit tests, mock-hardware bring-up simulation, 20,000-iteration fuzzing, Darwin `GarnetAPU.kext` build with embedded `gc_10_3_6` and `gc_10_3_7` microcode, and macOS 26.7.2 Tahoe `25G332` kernel cache audits) pass locally. Physical AM5 and Mendocino hardware testing is deferred; follow the staged checklist in [docs/testing.md](docs/testing.md) starting from Stage 0 (`-gapuprobe`).

### Single-kext BootKC core, PCI ownership, and ACPI `VFCT`

- Ships as a single BootKC `Lilu.kext` plugin (`EFI/OC/Kexts/GarnetAPU.kext`, `org.garnetapu.GarnetAPU`) with zero `/Library/Extensions` kexts and zero static `IOGraphicsFamily` or `IONDRVSupport` imports, targeting Full SIP (`0x00000000`), sealed SSV, stock AMFI (native or `AMFIAnchor`), and `SecureBootModel=Default`.
- Matches strictly on real unspoofed Radeon 610M PCI IDs (`1002:164E` Raphael / Dragon Range, `1002:13C0` Granite Ridge / Fire Range, `1002:1506` Mendocino) and scopes every kernel, memory, VCN, and display hook to owned `GapuDeviceRecord` instances so companion discrete GPUs execute unmodified code.
- Extracts the Radeon 610M VBIOS directly from ACPI `VFCT` (`AppleACPIPlatformExpert` -> `ACPI Tables` -> `VFCT`) at boot, validates the `GOP_VBIOS_CONTENT` header, augments ATOM fields from live VRAM registers, and preserves any explicit OpenCore `ATY,bin_image` property.
- Resolves Apple kernel symbols dynamically across macOS builds, verifies prologues, routes every hook exclusively with `routeMultipleLong` (6-byte slotted `MediumJump`), and synchronizes `AMDRadeonX6000HWLibs` hook installation with `AMDRadeonX6000_AMDGraphicsAccelerator::createHWInterface` via a bounded 2-second barrier.
- Embeds SHA-256 verified `linux-firmware` microcode (`deps/firmware.lock.json`, tag `20261124`) for both `gc_10_3_6` and `gc_10_3_7` profiles at build time (`EMBED_FW=1`), slicing `$PS1` and GFX v1 MEC/JT payloads at runtime and bundling verbatim `LICENSE.amdgpu` in `Contents/Resources/`.

### Native APU IP engines and power management

- **IP Discovery and HWLibs shims:** Normalizes APU IP versions in `_create_discovery_tbl` (`GC 10.3.6/7 -> 10.3.4`, `PSP 13.0.5/8 -> 11.0.11`, `SDMA 5.2.6/7 -> 5.2.3`) while keeping real MMIO bases; replays `GB_ADDR_CONFIG=0x42`, `GL2C_ADDR_MATCH_MASK=0xfffffff3`, `SDMA0_GB_ADDR_CONFIG`, and MMHUB ADM across init, GPU reset, and S3 wake; remaps `SDMA1` to `SDMA0`; skips discrete-only UTCL2 bypass and STB collection; overrides discrete-only RLC/SDMA autoload polls.
- **Native PSP 13 (`13.0.5` / `13.0.8`):** Drives MP0 directly over GPU-MC allocations from Apple's `cgsSvcs` allocator (with validated lower-UMA fallback, never passing raw host PAs to VMID 0). Runs `LOAD_TOC`, `SETUP_TMR`, `LOAD_ASD`, on-demand `LOAD_IP_FW`, and `AUTOLOAD_RLC`, always skipping `DMCUB` to preserve live UEFI GOP firmware. Leaves `_psp_sw_exit` unhooked (avoiding its 6-byte PIC hazard) by allocating `pspCtx` through Apple's `cosSvcs`. Includes `gapupsp=apple` fallback for A/B triage.
- **Native SMU 13 (`13.0.5` / `13.0.8`):** Implements all 21 `_smu_hw_init` callbacks backed by visible-VRAM `TransferTableSmu2Dram` metrics and DPM table transfers. Forwards `AllowGfxOff` / `DisallowGfxOff` live by default, with `gapunogfxoff=1` for triage.
- **IH 5.2 interrupt controller:** Manages a 44-bit DMA 64 KiB interrupt ring and PCI MSI `IOFilterInterruptEventSource`, reading MMIO `IH_RB_WPTR` with `clflush` cache invalidation, `0xFFFFFFFF` bus-disconnect detection, and workloop teardown barrier (`syncWorkLoopBarrier()`). Bypassable with `-gapunoih`.
- **S3 power management:** Coordinates system sleep and wake around `AMDRadeonX6000` queue drain, IH 5.2 suspend/resume, golden-register replay, and display-controller S3 callbacks without disrupting headless compute on display-only sleep (`-gapunopm` disables).

### Shared system RAM, `vtrim`, and UMD tiling alignment

- Uses Apple's native split-VRAM `AMDHWMemory` allocator (`+0x68` CPU-visible lower BIOS UMA, `+0x70` GPU-only invisible upper VRAM) to keep firmware, page tables, and display scanout in real lower UMA while lazily wiring 44-bit DDR5 system RAM (`PTE_SYSTEM | PTE_SNOOPED`, bit-62 internal segment tag) for upper allocations (`-gapunogtt` disables; `gapudcc=0|1` controls non-scanout DCC).
- Synchronizes asynchronous `vtrim` (`gapuvtrim=3072` MiB default, `-gapunovtrim` disables) and `shared_ram` lifecycles with `IOGraphicsAccelerator2::acceleratorLock()`, `IOAccelMemory::getPrepareCount() == 0`, `AMDAccelVidMemory::free()` teardown tracking, and `inFlightSegs` / `dying` DMA refcounting.
- Aligns userspace `Gfx10Lib::HwlComputePipeBankXor = 0` across `AMDRadeonX6000MTLDriver`, `AMDRadeonX6000GLDriver`, and `AMDRadeonVADriver2` using lock-free `_cs_validate_range` / `_cs_validate_page` patching under stock AMFI, plus an opt-in dynamic Mach-O `vm_map_write_user` backend (`gapuumd=vm`, `-gapunoumd` disables). Automatically refuses global UMD patching when an Apple-native discrete Navi 21/23 GPU is present.
- Exposes `MTLDevice.isLowPower = YES`, mode-accurate `isHeadless`, dynamic working-set size, `AAPL,slot-name = "Built In"`, and runtime sysctls `debug.gapu_status` and `debug.gapu_vcnboost`.

### VCN 3.1.x media engine and AV1/VP9 MediaExtension

- Feeds `vcn_3_1_2.bin` (or `yellow_carp_vcn.bin` on Mendocino) to Apple's `AMDRadeonVADriver2` / `AppleGVA` for H.264 and HEVC (8/10-bit) hardware decode/encode and HEIC/QuickLook, remaps MMHUB `2.0 -> 2.3/2.4` registers, provides `debug.gapu_vcnboost` clock boosting with 3-second idle decay, supports an independent encode gate (`gapuvcnenc=0|1`), and strips `IOGVA*` fail-closed if VCN is disabled or unhealthy.
- Serializes all VCN ring, MMHUB, SMU VCN power/clock, and `AMDRadeonX6000` VCN submissions behind `GapuVcn3::lockVcn()`.
- Exposes `AMDGarnetAPUVcnUserClient` with VCN 3.0 internal 16-bit `PACKET0` ring/IB encoding (`VCN_DEC_KMD_CMD` `PACKET_START`/`PACKET_END`, `VCN_DEC_CMD_FENCE`, Mesa `ac_vcn_dec.h` command/codec IDs) and GPU-MC-translated RBC Save/Switch/Restore for the optional SIP-clean `src/mediaext/` AV1/VP9 `MediaExtension` (`-gapunomediaext` disables).

### 1-hop late-bound BootKC display stack (Modes 1, 2, and 3)

- `AMDGarnetAPUBootDisplayController` attaches directly to owned 610M `IOPCIDevice` instances (`IOProbeScore = 31000`, `IOMatchCategory = IOFramebuffer`, hosting AGDC), then synthesizes `AMDGarnetAPUFramebuffer` as a 1-hop child once `IOGraphicsFamily` loads from `SystemKernelExtensions.kc`.
- **Mode 1 (`headless`):** Displayless co-GPU mode; quiesces dangling UEFI GOP scanout and spawns 0 framebuffers.
- **Mode 2 (`vfb`):** Pre-login Metal 3 virtual display (1080p/1440p/4K HiDPI at 60/120 Hz, timer-paced VBL, lower-UMA `ATY,fb_offset`, zero DCN MMIO writes).
- **Mode 3 (`display`, opt-in `gapumode=display`):** Physical DCN `3.1.5`/`3.1.6` output covering GOP-inherited links, HUBP/DPP scaling, DMCUB Inbox1 `SET_PIXEL_CLOCK` via `DMCUB_REGION3_CW*` with pre-OTG fallback, AUX/DDC EDID parsing, IH 5.2 hardware VBL and debounced boot-head HPD hotplug, 10-bit Night Shift gamma LUT, lower-UMA `'amtr'` flip validation, and eDP PWM backlight. Fails closed to `vfb`/`headless` if zero physical sinks are detected. Opt-in `gapudcnadv=1` enables DSC 1.2a, HDMI 2.1 FRL, DP 1.4 cold link training, and HDAU audio ELD.

### Multi-GPU coexistence, installer, watchdog, and offline verification

- **Garnet RDNA 4 coexistence (Full SIP):** Disjoint PCI binding, disjoint watchdogs, automatic `gapugva=auto` yield to Garnet VCN 5.0, and automatic failover to 610M Mode 2 (`vfb`) + `AppleGVA` when Garnet is disabled (`-garnetoff`, `garnet=0`, `GarnetRecover.efi`, or parked watchdog).
- **NullMoth v3.2 coexistence (relaxed SIP):** Independent EFI BootKC loading without `IONDRVSupport`; automatic unspoofed yield to `NMGopFB` under `nmhybrid=1..4` (reclaimable with `-nmgopfboff`); read-only recognition of `-nvoff`, `nv_disable=1`, `-wegnoegpu`, `nvfb=0`, `nullmoth-remove`, `nullmoth-guard-off-this-boot`, and `nullmoth-nv-starts >= 2` for Mode 2 failover.
- **Installer and watchdog:** Pure Bash 3.2 `tools/install.sh` (`--install-efi`, `--apply-gva-defaults`, `--verify-full-sip`, `--restore`), `tools/watchdog.sh` (60-second vendor-GUID NVRAM boot-survival watchdog skipping healthy-boot NVRAM writes, plus ESP-UUID fallback), `tools/probe-collect.sh`, and Safe Mode (`-x`) / Recovery (`root-dmg`) bypass.
- **Offline verification summary (`v0.1.0`):**
  - `make CC=gcc test`, `make CC=clang test`, and `make CC=clang fuzz` (20,000 iterations, ASan/UBSan): passed.
  - `GarnetAPU.kext` (`EMBED_FW=1`, `gc_10_3_6` + `gc_10_3_7`, `-Wall -Wextra -Werror -Wframe-larger-than=3072`): passed.
  - `tools/audit-kext.py` against macOS 26.7.2 Tahoe (`25G332`) BootKC + SysKC: 74 hook sites (68 unique), 73 clean + 1 guarded allowlist (`populateAccelConfig`), 0 failures; 425 undefined imports (412 BootKC + 13 Lilu, 0 SysKC-only); Lilu `tempExecutableMemory` 1503 B (< 3072 B).
  - `tools/kc-audit.py --check-lock`, `--scan-binary` (`25G332`), and `tools/check-hygiene.sh`: passed.
