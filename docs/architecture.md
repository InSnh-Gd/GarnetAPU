# Architecture

GarnetAPU ships as a single BootKC Lilu plugin (`GarnetAPU.kext` in `EFI/OC/Kexts/`) paired with an optional userspace `MediaExtension` (`GarnetAPU.app` + `GarnetAPUVideoDecoder.appex`). It bridges integrated AMD Radeon 610M RDNA 2 GPUs onto Apple's x86_64 `AMDRadeonX6000` graphics and `AMDRadeonVADriver2` media stack while hosting a late-bound `IOFramebuffer` stack directly inside `GarnetAPU.kext`.

Nothing is installed in `/Library/Extensions`, and `GarnetAPU.kext` carries no static imports from `IOGraphicsFamily` or `IONDRVSupport`. All three operating modes (headless co-GPU, virtual framebuffer, and physical DCN display output) run from the same BootKC kext under full SIP (`csr-active-config = 00000000`), sealed SSV, stock AMFI, and `SecureBootModel = Default`.

## System overview

```mermaid
flowchart TD
  OC["OpenCore EFI/OC/Kexts (BootKC)"] --> Lilu["Lilu.kext (1.7.2+)"]
  Lilu --> GAPU["GarnetAPU.kext (single BootKC kext, 0 SysKC static imports)"]

  GAPU -->|binds 164E / 13C0 / 1506 only| X6000["Apple AMDRadeonX6000 / HWServices / HWLibs (Navi 23 template)"]
  GAPU -.->|declines on owned 610M only| X6FB["Apple AMDRadeonX6000Framebuffer"]
  GAPU -->|Mode 1: headless| M1["isHeadless=YES, isLowPower=YES; quiesces dangling UEFI GOP"]
  GAPU -->|CS validate or opt-in VM patch| UMD["AMDRadeonX6000MTLDriver / GLDriver / AMDRadeonVADriver2"]
  GAPU -->|vcnLock-serialized IOUserClient| MEXT["GarnetAPU.app + GarnetAPUVideoDecoder.appex (AV1 / VP9)"]

  GAPU -->|BootKC IOService, score 30000| CTRL["AMDGarnetAPUBootDisplayController + AGDC"]
  CTRL -->|1-hop runtime late-bind on IOGraphicsFamily load| H0["AMDGarnetAPUFramebuffer (Head 0)"]
  CTRL -.->|Mode 3 multi-head| H1["AMDGarnetAPUFramebuffer (Head 1)"]
  X6000 <-->|lower-UMA ATY,fb_offset / ATY,fb_size + amtr| H0

  H0 -->|Mode 2: vfb| M2["Synthetic EDID, HiDPI 60/120 Hz, timer VBL, no DCN MMIO"]
  H0 -->|Mode 3: display| M3["DCN 3.1.5 / 3.1.6, DMCUB Inbox1, IH 5.2 VBL and HPD, 10-bit LUT, eDP PWM"]
```

## Target silicon and hardware profile

| ASIC profile | PCI IDs | GC / GFX | PSP | SMU and mailbox | SDMA | VCN and `smu_if` | DCN | MMHUB / GFXHUB / NBIO / IH | Geometry (`GB_ADDR_CONFIG`) |
|---|---|---|---|---|---|---|---|---|---|
| Raphael / Dragon Range | `1002:164E` | `10.3.6` (`gfx1036`) | `13.0.5` | `13.0.5` (`C2PMSG_2/33/34`, SMN `PCIE_INDEX2/DATA2`) | `5.2.6` (1 inst) | `3.1.2` (`vcn_3_1_2.bin`, `smu_if=2`) | `3.1.5` | MMHUB 2.4 (`mmhub_v2_3` map), GFXHUB 2.1, NBIO 7.7.0 / 7.3.0, IH 5.2 | 1 SE, 1 SA, 1 WGP (2 CU, 128 SP), 1 RB, 2 TCC, `0x42`, 44-bit DMA |
| Granite Ridge / Fire Range | `1002:13C0` | `10.3.6` (`gfx1036`) | `13.0.5` | `13.0.5` | `5.2.6` (1 inst) | `3.1.2` (`smu_if=2`) | `3.1.5` | Same as Raphael | Same (`0x42`, 44-bit DMA) |
| Mendocino | `1002:1506` | `10.3.7` (`gfx1036`) | `13.0.8` | `13.0.8` (`C2PMSG_66/90/82`) | `5.2.7` (1 inst) | `3.1.1` (`yellow_carp_vcn.bin`, `smu_if=1`) | `3.1.6` | MMHUB 2.4, GFXHUB 2.1, NBIO 7.5.1, IH 5.2, TMZ default on | Same (`0x42`, 44-bit DMA) |

Hardware properties that drive the implementation:

1. BIOS boots PSP TOS and SMU before OS handoff. There is no IMU, no MES, and no OS-loaded PSP SOS or SMU firmware.
2. Neither PSP 13 (`MP0`) nor VCN 3.1.x has a raw system-memory bypass bit on MMHUB VMID 0. Both require valid GPU MC addresses allocated through `cgsSvcs`, validated lower-UMA carveout space, or MMHUB AGP/GART translation.
3. APU interrupt writeback to the IH ring can bypass CPU caches. The IH 5.2 reader reads `IH_RB_WPTR` from MMIO and invalidates IH ring cache lines (`clflush`) before consuming entries.
4. APU VRAM starts at physical offset `GCMC_VM_FB_OFFSET << 24`. VRAM PDEs, PTEs, and page-table bases must apply this offset.
5. Per-process 4-level 48-bit GPUVM can map non-contiguous DDR5 system pages (`PTE_SYSTEM | PTE_SNOOPED`, 44-bit DMA limit = 16 TiB), removing the 1 GiB global GART ceiling.
6. If UEFI GOP initialized a display on the 610M before macOS boot, OPTC/HUBP continues scanning UMA offset 0 and DMCUB firmware is already live. Mode 1 stops dangling OPTC/HUBP scanout, while PSP 13 never reloads `DMCUB` firmware so live GOP display state stays intact for Mode 3 or NullMoth `NMGopFB`.

## Subsystems

| Subsystem | Source location | Responsibility |
|---|---|---|
| PCI ownership | `src/plugin/pci_owner.*` | Matches only unspoofed `1002:164E`, `1002:13C0`, and `1002:1506` devices. Attaches Navi 23 compatibility properties (`device-id=0x73FF`, `AAPL,iokit-ignore-ndrv`, `built-in`, `AAPL,slot-name="Built In"`, `GarnetAPUOwner=true`) strictly to owned `IOPCIDevice` records. Non-610M GPUs pass straight through unmodified. |
| Mode and watchdog policy | `src/common/gapu_mode.*`, `src/plugin/mode_policy.*` | Resolves `gapumode`, `gapugva`, NullMoth/Garnet coexistence rules, and the vendor-GUID NVRAM boot watchdog before `AMDRadeonX6000` attaches. Synchronizes `AMDRadeonX6000HWLibs` hook installation with `createHWInterface` via a bounded 2-second barrier. |
| Runtime VBIOS extraction | `src/common/gapu_vfct.*`, `src/common/gapu_atom.*`, `src/plugin/vbios_vfct.*` | Reads the ACPI `VFCT` table from `AppleACPIPlatformExpert`, validates the `GOP_VBIOS_CONTENT` image, augments ATOM fields from live VRAM registers, and publishes `ATY,bin_image` unless OpenCore `DeviceProperties` already supplies one. |
| Symbol resolver and ABI probe | `src/common/gapu_abi_probe.*`, `src/common/gapu_pattern.*`, `src/plugin/resolver.*` | Dynamically resolves symbols across macOS builds, verifies prologues, and routes every hook through Lilu `routeMultipleLong` (6-byte slotted `MediumJump`). Core-tier hook failures mark the device failed closed. |
| Firmware store | `src/common/gapu_fw.*`, `src/plugin/fw_store.*` | Parses embedded `linux-firmware` blobs at runtime (`$PS1` headers and GFX v1 MEC/JT offsets) and slices payloads for PSP 13 and `AmdTtlServices::getFirmware`. |
| IP Discovery and HWLibs shims | `src/common/gapu_ipdisc.*`, `src/common/gapu_ip_norm.*`, `src/plugin/hw_ip/ip_discovery.*`, `gc_golden.*` | Normalizes APU IP versions in `_create_discovery_tbl` (`GC 10.3.6/7 -> 10.3.4`, `PSP 13.0.5/8 -> 11.0.11`, `SDMA 5.2.6/7 -> 5.2.3`) while keeping real MMIO bases. Replays `GB_ADDR_CONFIG=0x42`, `GL2C_ADDR_MATCH_MASK=0xfffffff3`, `SDMA0_GB_ADDR_CONFIG`, and MMHUB ADM across init, reset, and S3 resume; remaps SDMA1 to SDMA0; skips discrete-only UTCL2 bypass and STB collection. |
| Native PSP 13 | `src/common/gapu_psp13.*`, `src/plugin/hw_ip/psp13.*` | Drives MP0 `13.0.5`/`13.0.8` directly over GPU-MC allocations from `cgsSvcs` (with a validated lower-UMA fallback). Runs `LOAD_TOC`, `SETUP_TMR`, `LOAD_ASD`, on-demand `LOAD_IP_FW`, and `AUTOLOAD_RLC`. Always skips `DMCUB` and discrete-only IPs; bypassable with `gapupsp=apple`. |
| Native SMU 13 | `src/common/gapu_smu13.*`, `src/plugin/hw_ip/smu13.*` | Implements all 21 `_smu_hw_init` callbacks for SMU `13.0.5` and `13.0.8`, backed by `TransferTableSmu2Dram` DMA metrics and DPM tables. Forwards `AllowGfxOff`/`DisallowGfxOff` normally unless `gapunogfxoff=1` is set. |
| IH 5.2 interrupt controller | `src/common/gapu_ih52.*`, `src/plugin/hw_ip/ih52_icm.*` | Manages a 44-bit DMA 64 KiB IH ring and PCI MSI `IOFilterInterruptEventSource`, reading MMIO `IH_RB_WPTR` with `clflush` and dispatching EOP, VCN, VM fault, DCN VBL, and DCN HPD events. Guards against `0xFFFFFFFF` bus disconnect; bypassable with `-gapunoih`. |
| Shared-RAM memory and `vtrim` | `src/common/gapu_mem_policy.*`, `src/plugin/mem/shared_ram.*`, `vtrim.*` | Uses Apple's split-VRAM allocator (`AMDHWMemory` lower CPU-visible pool `+0x68` and upper GPU-only pool `+0x70`). Keeps firmware, page tables, and display scanout in real lower UMA while lazily backing upper allocations from 44-bit DDR5 system RAM (`PTE_SYSTEM | PTE_SNOOPED`). Reclaims orphaned idle mappings asynchronously via `vtrim`. |
| VCN 3.1.x and MediaExtension bridge | `src/common/gapu_vcn_rdecode.*`, `gapu_codec_parse.*`, `src/plugin/vcn/*`, `src/mediaext/` | Feeds `vcn_3_1_2.bin` (or `yellow_carp_vcn.bin`), remaps MMHUB 2.0 to 2.3/2.4 registers, boosts VCN clocks via `debug.gapu_vcnboost`, and serializes all VCN work under `GapuVcn3::lockVcn()`. Exposes `AMDGarnetAPUVcnUserClient` with RBC Save/Switch/Restore (`vcn_v3_0` internal `PACKET0` IB + `VCN_DEC_CMD_FENCE`) for the SIP-clean AV1/VP9 `MediaExtension`. |
| 1-hop late-bound display stack | `src/common/gapu_dcn.*`, `gapu_dcn_adv.*`, `gapu_edid.*`, `src/plugin/display/*` | `AMDGarnetAPUBootDisplayController` attaches to `IOPCIDevice` (score 30000, `IOMatchCategory=IOFramebuffer`) and hosts AGDC. Once `IOGraphicsFamily` loads from SysKC, `fb_latebind.cpp` synthesizes `AMDGarnetAPUFramebuffer` as a 1-hop child via `LateMetaClass` and a cloned `IOFramebuffer` vtable. Drives Mode 2 (`vfb`) or opt-in Mode 3 (`display`, DCN 3.1.5/3.1.6 + DMCUB Inbox1 + IH 5.2 VBL/HPD + 10-bit LUT + eDP PWM). |
| UMD tiling and iGPU identity | `src/common/gapu_macho_scan.*`, `src/plugin/umd/cs_patch.*`, `igpu_identity.*` | Zeroes `Gfx10Lib::HwlComputePipeBankXor` across Metal, OpenGL, and VA UMDs via `_cs_validate_range`/`_cs_validate_page` (or opt-in `gapuumd=vm`), sets `MTLDevice.isLowPower=YES` in `populateAccelConfig`, and publishes `debug.gapu_status` and `debug.gapu_vcnboost`. |
| Power management | `src/plugin/power/power_mgr.*` | Coordinates S3 sleep/wake with `AMDRadeonX6000` queue drain, IH 5.2 suspend/resume, golden-register replay, and optional display-controller S3 hooks without breaking headless compute during display-only sleep. |

## Concurrency and lifecycle invariants

1. **Hook safety:** Every hook uses `routeMultipleLong`. `tools/audit-kext.py` verifies 6-byte `MediumJump` prologue safety against the macOS kernel caches and checks that Lilu `tempExecutableMemory` stays below 3072 bytes (out of Lilu's 4096-byte pool).
2. **Display hierarchy:** Both `IOAccelDisplayMachine::init` and `AMDRadeonX6000_AMDHWDisplay::detectBuiltIn` stop scanning one level below `IOPCIDevice`. Framebuffers must remain direct children of `AMDGarnetAPUBootDisplayController` (`IOPCIDevice -> AMDGarnetAPUBootDisplayController -> AMDGarnetAPUFramebuffer[0..N]`).
3. **VCN serialization:** `AMDRadeonX6000` H.264/HEVC VCN submissions, SMU VCN power/clock changes, and `AMDGarnetAPUVcnUserClient` AV1/VP9 RBC switch windows all serialize behind `GapuVcn3::lockVcn()`.
4. **Shared-RAM and `vtrim` lifecycle:** `vtrim` acquires `IOGraphicsAccelerator2::acceleratorLock()` before calling `IOAccelMemory::testAllEvent()` and `pruneOrphanedMappings()`, skips any object with `getPrepareCount() != 0`, and `AMDAccelVidMemory::free()` removes destroyed objects from the tracked sets before memory is freed. `shared_ram.cpp` tracks `inFlightSegs` and `dying` state so concurrent `getPhysicalSegment()` calls cannot race with `deallocPhysical()`.
5. **Teardown order:** Display and interrupt teardown cancel timers with `thread_call_cancel_wait`, drain the IH 5.2 workloop via `GapuIh52Icm::syncWorkLoopBarrier()` after clearing callbacks, and validate framebuffer ranges against `uint64_t` overflow before calling `IOMemoryDescriptor::prepare()` / `complete()`.
6. **Hardware probe isolation:** Under `-gapuprobe`, `GarnetAPU.kext` installs no Apple kext hooks, performs no PCI spoofing, and makes no MMIO or NVRAM writes. It publishes read-only hardware diagnostics under `GapuProbe,*` IORegistry keys.
