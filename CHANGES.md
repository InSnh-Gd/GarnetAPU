# GarnetAPU changelog

Single-kext BootKC macOS 26 (`x86_64`) graphics, display, compute, and video driver for integrated AMD Radeon 610M RDNA 2 GPUs (`1002:164E`, `1002:13C0`, `1002:1506`), paired with an optional AV1/VP9 `MediaExtension`.

## Release v0.1.0 (pre-release)

Initial pre-release build. Offline host unit tests, mock-hardware bring-up simulations, 20,000-iteration parser fuzzing, Darwin `GarnetAPU.kext` compilation (`gc_10_3_6` and `gc_10_3_7` microcode embedded), and macOS 26.7.2 (`25G332`) kernel cache audits pass locally. Physical hardware testing on AM5 and Mendocino systems has not been run yet; see [docs/testing.md](docs/testing.md).

### BootKC core, PCI binding, and ACPI `VFCT`

`GarnetAPU.kext` (`org.garnetapu.GarnetAPU`) loads from OpenCore `EFI/OC/Kexts/` with zero static imports from `IOGraphicsFamily` or `IONDRVSupport`, supporting Full SIP (`0x00000000`), sealed SSV, stock AMFI (native or `AMFIAnchor`), and `SecureBootModel=Default`. PCI ownership matches only real unspoofed `1002:164E`, `1002:13C0`, and `1002:1506` devices, scoping every hook to owned `GapuDeviceRecord` instances so companion GPUs stay on unmodified paths.

At boot, `vbios_vfct.cpp` reads the Radeon 610M VBIOS directly from ACPI `VFCT`, validates the `GOP_VBIOS_CONTENT` image, updates ATOM fields from live VRAM registers, and keeps any explicit OpenCore `ATY,bin_image` override. Symbol resolution checks prologues dynamically across macOS builds, routes every hook through Lilu `routeMultipleLong`, and synchronizes `AMDRadeonX6000HWLibs` hooking with `createHWInterface` via a 2-second barrier. `EMBED_FW=1` packages verified `linux-firmware` microcode (`deps/firmware.lock.json`, tag `20261124`) for both `gc_10_3_6` and `gc_10_3_7` alongside `LICENSE.amdgpu`.

### APU hardware IPs and power management

IP Discovery normalization runs in a post-hook on `_create_discovery_tbl` (`GC 10.3.6/7 -> 10.3.4`, `PSP 13.0.5/8 -> 11.0.11`, `SDMA 5.2.6/7 -> 5.2.3`) while keeping real MMIO bases. `gc_golden.cpp` replays `GB_ADDR_CONFIG=0x42`, `GL2C_ADDR_MATCH_MASK=0xfffffff3`, `SDMA0_GB_ADDR_CONFIG`, and MMHUB ADM across init, GPU reset, and S3 resume, remaps `SDMA1` to `SDMA0`, skips discrete-only UTCL2 bypass and STB collection, and overrides discrete-only RLC/SDMA autoload checks.

Native PSP `13.0.5`/`13.0.8` allocates command, ring, fence, staging, and TMR buffers in GPU MC space via Apple's `cgsSvcs` (falling back to a validated lower-UMA carveout, never passing raw host physical addresses to MP0), runs `LOAD_TOC`, `SETUP_TMR`, `LOAD_ASD`, on-demand `LOAD_IP_FW`, and `AUTOLOAD_RLC`, and always skips `DMCUB` so live UEFI GOP firmware stays intact. `_psp_sw_exit` is left unhooked to avoid its 6-byte PIC hazard (`pspCtx` is allocated via Apple's `cosSvcs`); `gapupsp=apple` keeps the Apple-compat fallback for triage.

Native SMU `13.0.5`/`13.0.8` implements all 21 `_smu_hw_init` callbacks backed by visible-VRAM `TransferTableSmu2Dram` metrics and DPM tables, passing `AllowGfxOff` through live unless `gapunogfxoff=1` is set. `ih52_icm.cpp` drives a 44-bit DMA 64 KiB IH 5.2 ring over PCI MSI with MMIO `IH_RB_WPTR` reads, `clflush` invalidation, `0xFFFFFFFF` bus-disconnect checks, and `syncWorkLoopBarrier()` teardown (`-gapunoih` disables). `power_mgr.cpp` coordinates S3 suspend/resume around `AMDRadeonX6000` queue drain without breaking headless compute on display-only sleep (`-gapunopm` disables).

### Shared system RAM, `vtrim`, and UMD tiling

`shared_ram.cpp` uses Apple's split-VRAM `AMDHWMemory` pools so firmware, GPUVM page tables, and display scanout stay in real lower BIOS UMA while upper allocations lazily wire 44-bit DDR5 system pages (`PTE_SYSTEM | PTE_SNOOPED`, `-gapunogtt` disables, `gapudcc=0|1`). `vtrim.cpp` (default 3072 MiB threshold, `-gapunovtrim` disables) synchronizes orphan-mapping pruning with `IOGraphicsAccelerator2::acceleratorLock()`, `IOAccelMemory::getPrepareCount() == 0`, `AMDAccelVidMemory::free()` teardown tracking, and `inFlightSegs` / `dying` DMA refcounting.

`cs_patch.cpp` zeroes `Gfx10Lib::HwlComputePipeBankXor` across `AMDRadeonX6000MTLDriver`, `AMDRadeonX6000GLDriver`, and `AMDRadeonVADriver2` via `_cs_validate_range`/`_cs_validate_page` (plus opt-in dynamic Mach-O `gapuumd=vm`, `-gapunoumd` disables), refusing global UMD patching automatically if an Apple-native discrete Navi 21/23 card is present. `igpu_identity.cpp` sets `MTLDevice.isLowPower = YES`, publishes `AAPL,slot-name = "Built In"`, and registers `debug.gapu_status` and `debug.gapu_vcnboost`.

### VCN 3.1.x and AV1/VP9 MediaExtension

`vcn3.cpp` supplies `vcn_3_1_2.bin` (or `yellow_carp_vcn.bin` on Mendocino) to `AMDRadeonVADriver2` / `AppleGVA` for H.264 and HEVC (8/10-bit) decode and encode plus HEIC/QuickLook, remaps MMHUB `2.0 -> 2.3/2.4` registers, adds `debug.gapu_vcnboost` with 3-second idle decay, supports `gapuvcnenc=0|1` to toggle encode independently, and strips `IOGVA*` keys if VCN is off or unhealthy.

All VCN hardware operations serialize behind `GapuVcn3::lockVcn()`. `vcn_userclient.cpp` implements `AMDGarnetAPUVcnUserClient` with VCN 3.0 internal 16-bit `PACKET0` ring/IB encoding (`VCN_DEC_KMD_CMD` `PACKET_START`/`PACKET_END`, `VCN_DEC_CMD_FENCE`, Mesa `ac_vcn_dec.h` IDs) and GPU-MC RBC Save/Switch/Restore for the optional `src/mediaext/` AV1/VP9 `MediaExtension` (`-gapunomediaext` disables).

### Late-bound display stack (Modes 1, 2, and 3)

`AMDGarnetAPUBootDisplayController` attaches directly to owned 610M `IOPCIDevice` instances (`IOProbeScore = 31000`, `IOMatchCategory = IOFramebuffer`, hosting AGDC), then synthesizes `AMDGarnetAPUFramebuffer` as a direct child once `IOGraphicsFamily` loads from `SystemKernelExtensions.kc`.

Mode 1 (`headless`) disables dangling UEFI GOP scanout and spawns no framebuffers. Mode 2 (`vfb`) provides a pre-login Metal 3 virtual display up to 4K@120Hz HiDPI with timer VBL and no DCN MMIO writes. Opt-in Mode 3 (`gapumode=display`) drives DCN `3.1.5`/`3.1.6` physical outputs with GOP-inherited links, HUBP/DPP scaling, DMCUB Inbox1 `SET_PIXEL_CLOCK` (falling back safely before OTG teardown if DMCUB is inactive), AUX/DDC EDID parsing, IH 5.2 VBL and debounced HPD hotplug, 10-bit Night Shift gamma LUT, lower-UMA `'amtr'` flip validation, and eDP PWM backlight, dropping back to `vfb` or `headless` if no physical monitor is found. Opt-in `gapudcnadv=1` adds DSC 1.2a, HDMI 2.1 FRL, DP 1.4 cold link training, and HDAU audio ELD.

### Coexistence, installer, watchdog, and offline verification

Garnet RDNA 4 coexistence works under Full SIP with disjoint PCI IDs and watchdogs, automatic `gapugva=auto` yield to Garnet VCN 5.0, and automatic failover to 610M `vfb` when Garnet is disabled or parked. NullMoth v3.2 coexistence works under relaxed SIP without `IONDRVSupport`, yielding 610M unspoofed to `NMGopFB` under `nmhybrid=1..4` (reclaimable with `-nmgopfboff`) and failing over to `vfb` on NullMoth disable or boot-guard signals.

Pure Bash 3.2 `tools/install.sh`, `tools/watchdog.sh` (60-second vendor-GUID NVRAM watchdog skipping healthy-boot writes, plus ESP-UUID fallback), and `tools/probe-collect.sh` handle installation, probing, and rollback alongside Safe Mode (`-x`) and Recovery bypass.

Offline verification on `v0.1.0`:

| Check | Result |
| --- | --- |
| `make CC=gcc test`, `make CC=clang test`, `make CC=clang fuzz` (20,000 iterations, ASan/UBSan) | Passed |
| `GarnetAPU.kext` (`EMBED_FW=1`, `gc_10_3_6` + `gc_10_3_7`, `-Werror`, `-Wframe-larger-than=3072`) | Passed (`5.4 MiB` binary) |
| `tools/audit-kext.py` against macOS 26.7.2 (`25G332`) BootKC + SysKC | 74 hook sites (68 unique), 73 clean + 1 guarded allowlist, 0 failures; 425 undefined imports (412 BootKC + 13 Lilu, 0 SysKC-only); Lilu trampoline pool `1503 B` (`< 3072 B`) |
| `tools/kc-audit.py --check-lock`, `--scan-binary` (`25G332`), `tools/check-hygiene.sh` | Passed |
