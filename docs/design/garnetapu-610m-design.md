# GarnetAPU — AMD Radeon 610M Unified Headed & Dual-Headless macOS Driver Design (Route A+)

- **Status:** Approved v5.1 — 100% BootKC Single-Kext Architecture · Sprint 1 & Sprint 2 Offline Engineering (`garnetapu-offline-completion-spec.md`, `garnetapu-offline-sprint2-spec.md`) · Full SIP (`0x00000000`) + Sealed SSV + Stock AMFI + `SecureBootModel=Default` on macOS 26 Tahoe (with macOS 15 Sequoia Multi-OS ABI Probing & KC Audit Readiness) · **Bare-Metal AM5 Verification: `UNTESTED / RELEASE-BLOCKING`** (physical bench testing deferred until offline Sprint 2 gates close)
- **Date:** 2026-12-07
- **Target Repository:** `GarnetAPU` (standalone **MIT** repository — 100% BootKC single-kext)
- **Offline Specifications:**
  - [`garnetapu-offline-completion-spec.md`](./garnetapu-offline-completion-spec.md) — Sprint 1 decisions `S1–S15`: MIT IH 5.2 hardware ICM (`-gapunoih`), 100% BootKC single-kext architecture, Mode 3 opt-in (`gapumode=display`) DCN 3.1.5/3.1.6 + Advanced DCN (`gapudcnadv=1`), Shared-RAM lower-UMA scanout isolation & `gapudcc`, dynamic Mach-O Backend 2 (`gapuumd=vm`), S3 Power Management (`-gapunopm`), and AV1/VP9 `RDECODE` `MediaExtension` (`-gapunomediaext`).
  - [`garnetapu-offline-sprint2-spec.md`](./garnetapu-offline-sprint2-spec.md) — Sprint 2 decisions `R1–R10`: MIT native PSP 13.0.5/13.0.8 (`gapupsp=apple` fallback) & SMU 13.0.5/13.0.8 (`TransferTableSmu2Dram` + live `AllowGfxOff` with `gapunogfxoff=1` kill-switch), exhaustive `25G332` bring-up audit, live VCN 3.1.x RBC Save/Switch/Restore with MIT `vcn_v3_0` packets & GPU-MC/AGP translation, Mode 3 DCN real MIT `dmub_cmd.h` Inbox1 (`DMCUB_REGION3_CW*`) + boot-head IH 5.2 HPD hotplug, `tools/audit-kext.py`, and `tests/test_sim_bringup.c`.
- **Primary Research Artifacts (read alongside this design for hardware tables and register citations):**
  - [`phase0-tahoe26-audit.md`](../research/phase0-tahoe26-audit.md) — Verified `25G332` Kernel & Userspace (`AMDRadeonX6000*`, `AMDRadeonVADriver2`, `SPDisplaysReporter`, `AppleGVA`) disassembly audit.
  - [`amd-610m-headless-driver.md`](../research/amd-610m-headless-driver.md) — Hardware IP versions, PCI IDs, firmware blobs, 44-bit DMA, VCN 3.1.x, and WindowServer headless mechanics.
  - [`amd-610m-apple-native-rdna2-analysis.md`](../research/amd-610m-apple-native-rdna2-analysis.md) — Apple `AMDRadeonX6000*` stack anatomy, late-2026 RDNA 2/3/3.5 ecosystem evidence, `Radeonized` custom `IOFramebuffer` (`ATY,fb_offset` + `'amtr'`), `m8-hackintosh` VCN & cross-OS ABI findings, `660m-Metal` `vtrim`, and NullMoth NVIDIA coexistence evidence.

---

## 1. Intent & Why

Every AMD AM5 Ryzen 7000/9000 desktop CPU, Dragon Range / Fire Range HX laptop, and Mendocino 7020 mobile APU ships an integrated **AMD Radeon 610M** (RDNA 2, `GC 10.3.6` / `10.3.7`, `VCN 3.1.2` / `3.1.1`, `DCN 3.1.5` / `3.1.6`), yet Apple never shipped RDNA 2 APU drivers for macOS. Existing community RDNA 2 APU patches (`raphael-610m-gfx`, `RembrandtGfx`, `660m-Metal`, `wzh4869`, `m8-hackintosh`) are GPL-2.0, require manual Linux Live-USB VBIOS dumping + source editing + per-build static RVAs, disable VCN on Raphael, suffer 512 MiB UMA OOMs, and match the *first* `vendor=0x1002` PCI device—breaking dual-AMD machines.

**GarnetAPU (Route A+)** is a **MIT**, zero-manual-VBIOS, multi-GPU-safe **100% BootKC single-kext** driver (`GarnetAPU.kext` in `EFI/OC/Kexts/`) that bridges Radeon 610M onto Apple's frozen x86_64 **`AMDRadeonX6000*` + `AMDRadeonVADriver2`** stack while hosting a **1-hop runtime late-bound MIT display stack (`AMDGarnetAPUBootDisplayController` -> `AMDGarnetAPUFramebuffer`)** with zero `/Library/Extensions` install and zero `IOGraphicsFamily`/`IONDRVSupport` static imports.

Core product value on **macOS 26 Tahoe** (with macOS 15 Sequoia multi-OS ABI probing and KC audit readiness):
1. **Native Apple Graphics & Compute Stack** — full Apple Metal 3, OpenGL, OpenCL, MPS, CoreImage, and Ray Tracing with zero shader-translation overhead.
2. **Native Apple-Signed `AppleGVA` Media Engine + SIP-Clean AV1/VP9 `MediaExtension`** — `AMDRadeonVADriver2` hardware H.264 & HEVC (8/10-bit) decode/encode + HEIC/QuickLook/Preview/Photos working cleanly inside Safari/WebKit/VideoToolbox sandboxes with **zero Seatbelt `_mac_file_check_mmap` hooks**, paired with `AMDGarnetAPUVcnUserClient` + `src/mediaext/` (`GarnetAPUVideoDecoder.appex`) for hardware AV1/VP9 decode over VCN 3.1.x RBC.
3. **True Shared-System-Memory iGPU Architecture (Mechanism B + `vtrim`)** — retains a lower real-UMA floor for PSP/SMU/VCN firmware, page tables, and display scanout isolation while backing bulk userland GPU allocations lazily from 44-bit DDR5 shared system RAM (`PTE_SYSTEM | PTE_SNOOPED`)—breaking the 512 MiB BIOS UMA ceiling.
4. **4-Layer Deep Native iGPU Semantics** — exposes `Bus: Built-In` / dynamic VRAM reporting in System Information (`SPDisplaysReporter`), `MTLDevice.isLowPower = YES` + `BuiltIn` + dynamic working-set size in Metal, and automatic `AppleGVA` policy adaptation—without ever spoofing `vendor-id = 0x8086`.
5. **Unified 3-Mode Operation (100% BootKC Single-Kext Across All Modes)**:
   - **Mode 1 (`headless`)**: Co-GPU displayless co-processor alongside **NullMoth NVIDIA RTX** (supplying native Apple-signed `AppleGVA`, AV1/VP9 decode, native GL/CL/Metal fallback, and `isLowPower` app offload via `nvmtl-gpu-policy.txt`) or **Garnet RX 9060 XT** (native Apple Metal/GL/CL fallback + opt-in native `AMDRadeonVADriver2` via `gapugva=prefer`).
   - **Mode 2 (`vfb`)**: Pre-login Metal 3 Virtual Display without an HDMI dummy plug—turning any dGPU-free or `-garnetoff`/`-nvoff` AM5 Ryzen machine into an unattended headless Mac mini / VNC / Parsec / Sunshine+Moonlight remote workstation.
   - **Mode 3 (`display`, opt-in `gapumode=display`)**: Native physical DCN 3.1.5/3.1.6 display output (desktop HDMI/DP + hybrid laptop eDP with PWM backlight, 10-bit Night Shift gamma LUT, MIT `dmub_cmd.h` Inbox1 clock/timing, and IH 5.2 HPD hotplug; plus opt-in `gapudcnadv=1` for DSC 1.2a, HDMI 2.1 FRL, DP 1.4 cold link training, and HDAU audio) with zero `IONDRVSupport` dependency.

---

## 2. Complete Decision Ledger (`[User Decision]` vs `[Agent Call]`)

| ID | Decision | Origin |
|---|---|---|
| **D1** | **Route A+ Single-Kext Architecture:** MIT Lilu BootKC plugin (`GarnetAPU.kext`) hooking Apple's `AMDRadeonX6000*` / `HWLibs` / `AMDRadeonVADriver2` via `routeMultipleLong` (6B slotted `MediumJump`) and hosting the runtime late-bound MIT display stack (`AMDGarnetAPUBootDisplayController` -> `AMDGarnetAPUFramebuffer`, zero `IOGraphicsFamily`/`IONDRVSupport` static imports). | `[User Decision]` |
| **D2** | **Unified Scope (Headed + Dual-Headless):** Support Mode 1 (co-GPU displayless), Mode 2 (monitorless virtual display), and Mode 3 (physical DCN 3.1.5/3.1.6 display) from the single BootKC kext. | `[User Decision]` |
| **D3** | **Phased Offline + Bare-Metal Delivery:** Complete Phase 1A, Phase 1B, Phase 2, and Sprint 2 native MIT PSP 13 / SMU 13 / VCN RBC / DCN DMCUB+HPD offline with full ASan/UBSan + fuzzing + mock-HW simulation + `tools/audit-kext.py` gates; keep live AM5 bare-metal verification explicitly tracked as **`UNTESTED / RELEASE-BLOCKING`** until physical bench testing resumes. | `[User Decision]` |
| **D4** | **Target Hardware:** Primary validation target on AM5 `GC 10.3.6` (`1002:164E` Raphael / Dragon Range, `1002:13C0` Granite Ridge / Fire Range); table-ready support for Mendocino `GC 10.3.7` (`1002:1506`). Data-driven ASIC table so Rembrandt (`1002:1681`/`164D`) is not hardcoded out. | `[User Decision]` + `[Agent Call]` |
| **D5** | **Standalone Repository & 100% BootKC Full-SIP Delivery:** Standalone **MIT** repo `GarnetAPU`. Single BootKC EFI kext **`GarnetAPU.kext`** (`org.garnetapu.GarnetAPU`, `0` SysKC static imports) installed exclusively to `EFI/OC/Kexts/` across all modes and all SIP postures—zero `/Library/Extensions` display kext. | `[User Decision]` |
| **D6** | **Target OS Scope (macOS 26.x Tahoe Primary + Sequoia 15 Multi-OS Readiness):** Primary verification against macOS 26.x Tahoe (`25G332` BootKC/SysKC/DSC); dynamic `gapu_abi_probe` + `tools/kc-audit.py --os sequoia --diff` keep macOS 15 Sequoia support clean without hardcoded single-build RVAs. | `[User Decision]` |
| **D7** | **First-Class Multi-GPU Coexistence:** Coexist cleanly with **Garnet (`RX 9060 XT`)**, **NullMoth v3.2 (`NVIDIA RTX`)**, and (with documented UMD guard) Apple-native AMD dGPUs. | `[User Decision]` |
| **D8** | **4-Layer Deep Native iGPU Masquerade:** Expose System Information `Bus: Built-In` (`AAPL,slot-name = "Built In"`, `built-in = <00>`) + dynamic VRAM reporting via pure IORegistry (never binary-patching `SPDisplaysReporter`), Metal `isLowPower=YES` + `BuiltIn` + dynamic `recommendedMaxWorkingSetSize`, and `AppleGVA` arbitration (`tools/install.sh --apply-gva-defaults` for Full SIP). **Never** spoof PCI `vendor-id = 0x8086` or Intel `IOVARendererID`. | `[User Decision]` + `[Agent Call]` |
| **D9** | **Shared-RAM Mechanism B + Scanout Isolation + `vtrim`:** Retain lower real-UMA for PSP/SMU/VCN firmware, page tables, and display scanout (all scanout surfaces forced into lower real-UMA pool `+0x68` and validated in Mode 3 `'amtr'`), while lazily backing invisible upper VRAM (`>= realUmaBytes`) from 44-bit DDR5 system RAM (`PTE_SYSTEM | PTE_SNOOPED`) via VMID 1–15 PTE hooks—backed by deadlock-free dual-pool fallback, async `vtrim` (`-gapunovtrim`, `gapuvtrim=<MB>`), and `gapudcc=0|1`. | `[User Decision]` + `[Agent Call]` |
| **D10** | **Mode 3 DCN 3.1.5/3.1.6 Scope & Activation Guardrail:** Opt-in via `gapumode=display` (`gapumode=auto` stays safely on Mode 1/2 until bare-metal monitor sign-off; fails closed to Mode 2/1 if 0 physical sinks are detected). Covers GOP-inherited links, HUBP/DPP scaling, full OTG CRTC + real MIT `dmub_cmd.h` Inbox1 (`DMCUB_REGION3_CW*`) pixel-clock modesetting, AUX/DDC EDID 1.4/CEA-861/DisplayID 1.3, IH 5.2 HW VBL & boot-head HPD hotplug, 10-bit Gamma LUT, and eDP PWM backlight. Advanced DCN (DSC 1.2a, HDMI 2.1 FRL SCDC, DP 1.4 cold link training, HDAU Azalia ELD) is opt-in via `gapudcnadv=1`. | `[User Decision]` |
| **D11** | **Raphael `VCN 3.1.2` Encode Go/No-Go Policy:** Target both H.264/HEVC decode AND encode via `AMDRadeonVADriver2`; keep independent encode gate (`gapuvcnenc=1|0`) so encode can be decoupled cleanly if `VCN0EncLLQ` blocks on bare metal without delaying decode or Mode 3. | `[User Decision]` |
| **D12** | **Shared AM5 Bench Isolation:** Reuse the AM5 test bench ESP with strictly independent `GarnetAPU` backup/state paths (`/Users/Shared/GarnetAPUTest/`, `config.plist.garnetapu-pre`, never touching `<garnet-test-root>` or Garnet's `active-backup` / `<garnet-pre-backup-plist>`). | `[User Decision]` |
| **D13** | **Runtime ACPI `VFCT` Extraction:** Read VBIOS directly from `AppleACPIPlatformExpert` (`ACPI Tables -> VFCT`) in kernel and augment in memory at boot, preserving any explicit `ATY,bin_image` DeviceProperties override. | `[Agent Call]` |
| **D14** | **Firmware Packaging & MIT Hygiene:** Never commit proprietary AMD microcode, Apple binaries, GPL-2.0, or PolyForm-NC code to git. Fetch exact `linux-firmware` files at build time verified against `deps/firmware.lock.json`, embed verbatim as opaque bytes sliced at runtime, and bundle verbatim `LICENSE.amdgpu` in `Contents/Resources/`. | `[Agent Call]` |
| **D15** | **100% BootKC Single-Kext Across All Modes (`S3`/`S5`):** `GarnetAPU.kext` runs exclusively from OpenCore `EFI/OC/Kexts/` (BootKC) across Mode 1 (`headless`), Mode 2 (`vfb`), and Mode 3 (`display`) regardless of SIP posture, with zero `/Library/Extensions` writes, zero SSV edits, and stock AMFI compatibility. | `[User Decision]` |
| **D16** | **Deterministic `gapumode=auto` & `gapugva=auto\|prefer\|off` Arbitration (Garnet & NullMoth v3.2 Mainline Aligned):** `gapumode=auto` honors Garnet (`garnet=0`, `-garnetoff`, and read-only `GarnetBootWatchdog >= 2` parked state) and NullMoth v3.2 mainline (`-nvoff`, `nv_disable=1`, `-wegnoegpu`, `nvfb=0`, presence-checked `nullmoth-remove`, registry-root `nullmoth-guard-off-this-boot` latch, and raw 1-byte `nullmoth-nv-starts >= 2`). When NullMoth `nmhybrid=1..4` (without `-nmgopfboff`) is active alongside an enabled RTX, `GarnetAPU` defers early PCI ID spoofing and yields 610M completely (`GAPU_MODE_OFF`, `GarnetAPUStatus="yielded-to-nmgopfb"`, unspoofed `1002:164E/13C0/1506`, zero BAR0/MMIO/OTG touch) so `NMGopFB` (`IOProbeScore=60000`) probes cleanly and owns BAR0 GOP; pass `-nmgopfboff` to reclaim 610M for `GarnetAPU` alongside `nmhybrid=1..4` + `nvmtl-gpu-policy.txt`. `gapugva=auto` yields 610M `IOGVA*` only when an active RDNA 4 Garnet GPU (`7550/7551/7590`, none of `garnet=0`/`-garnetoff`/`garnet-gva=0`/`garnet-vcn=0`/`garnet-vt=0`/watchdog-parked) is present; `gapugva=prefer` unconditionally publishes 610M `AMDRadeonVADriver2`. | `[Agent Call]` + `[User Decision]` |
| **D17** | **VCN 3.1.x Concurrency & SIP-Clean `MediaExtension` (`S8`/`R7`):** All VCN ring, MMHUB, and SMU power/clock operations—plus `AMDRadeonX6000`'s H.264/HEVC submit path—serialize behind `GapuVcn3::lockVcn()`. `AMDGarnetAPUVcnUserClient` drives real MIT `vcn_v3_0` `PACKET0`/IB/`VCN_DEC_CMD_FENCE` over GPU-MC-translated RBC Save/Switch/Restore for `GarnetAPU.app` + `GarnetAPUVideoDecoder.appex` (AV1/VP9, kill-switch `-gapunomediaext`). | `[User Decision]` |
| **D18** | **Zero-Wear Full-SIP 60-Second Boot Watchdog & Recovery (Updated by D22):** Clears strictly on non-interactive system health (`WindowServer` + `GarnetAPUOwner` alive at 60 s uptime). Uses dedicated vendor GUID NVRAM (`47415055-6172-4E65-8061-707557646F67:GarnetAPUBootWatchdog`) via `IOService` properties + `IONVRAM-SYNCNOW-PROPERTY` (zero SPI flash writes on healthy boots), paired with ESP-UUID-locked `EFI/OC/config.plist` fallback on emulated-NVRAM boards and OpenCore `-gapuoff` rescue entry. | `[User Decision]` |
| **D19** | **Full SIP + Sealed SSV + Stock AMFI + `SecureBootModel=Default` Hard Gate:** All 3 modes (Mode 1/2/3) target `csr-active-config = 00000000`, `csrutil authenticated-root = enabled`, stock AMFI (pure native or Garnet `AMFIAnchor`, zero `amfi=0x80` / `AMFIPass`), `SecureBootModel = Default` (`AppleSecureBootPolicy >= %01`, compatible with `ApECID != 0` `%02` Full Security), and intact OTA delta updates. Coexistence with non-SIP NullMoth (`0x0A43`) remains fully supported as a secondary posture. | `[User Decision]` |
| **D20** | **1-Hop Runtime Late-Bound `IOFramebuffer` Inside `GarnetAPU.kext`:** `AMDGarnetAPUBootDisplayController` (`IOService`, BootKC-safe) lives directly in `GarnetAPU.kext`. Once `SystemKernelExtensions.kc` loads `com.apple.iokit.IOGraphicsFamily`, `GarnetAPU.kext` resolves `IOFramebuffer` symbols via Lilu `onKextLoad`, verifies class size (`0x1d0`), vtable pure-virtual slots, Itanium ABI PMF offsets, and x86_64 prologues, synthesizes a cloned vtable, and registers `AMDGarnetAPUFramebuffer` (1-hop child of controller) via `LateMetaClass` + `OSMetaClass::preModLoad/postModLoad` + `OSObject::operator new/delete` + `meta->instanceConstructed()`. | `[User Decision]` |
| **D21** | **Dual-Backend Fail-Safe UMD Swizzle Patching Under Full SIP:** Backend 1 uses lock-free `_cs_validate_range`/`_cs_validate_page` with `MachInfo::setKernelWriting(true/false)`. Opt-in Backend 2 (`gapuumd=vm`) uses lazy `IOGraphicsAccelerator2::newUserClient` + dynamic `TASK_DYLD_INFO` + 64-bit Mach-O `__TEXT` scanning + `vm_protect(RW) -> vm_map_write_user -> vm_protect(RX)` (zero `CS_KILL`/AMFI surgery). Any unverified build skips userspace writes and falls back safely to the kernel `getPreferredSwizzleMode2` guard. | `[User Decision]` |
| **D22** | **Full-SIP NVRAM One-Shot Watchdog + ESP UUID Fallback:** Because Full SIP blocks userspace `nvram boot-args`, `GarnetAPU` tracks boot health in its own non-system vendor GUID NVRAM variable (`pending -> tripped` / count `>= 2` auto-parked in kernel before hooks activate, zero flash writes on healthy boots), plus LaunchDaemon ESP-UUID-locked `config.plist` auto-disable fallback for emulated-NVRAM boards. | `[User Decision]` |
| **D23** | **Pure-EFI Installer & Security Audit:** `tools/install.sh` uses `--install-efi` (inserting `GarnetAPU.kext` after `Lilu.kext` / `AMFIAnchor` / `Garnet*`), preserves `config.plist.garnet-pre-garnet`, `GarnetRecover.efi`, and `/Library/NullMoth`, adds `--apply-gva-defaults` and `--verify-full-sip` (reporting `full-sip-standalone`, `full-sip-with-garnet`, or `relaxed-sip-with-nullmoth`), and `--restore` cleanly rolls back ESP & any historical display artifacts. | `[User Decision]` |
| **D24** | **Sprint 2 MIT Native PSP 13 & SMU 13 Engines + Offline Gates (`R2`–`R9`):** Replace Apple `HWLibs`'s discrete Navi 23 PSP/SMU flows with pure-C MIT PSP 13.0.5/13.0.8 (GPU-MC `extSvcs` allocator + lower-UMA fallback, on-demand per-IP `LOAD_IP_FW` + `AUTOLOAD_RLC`, strict GOP `DMCUB` preservation; `gapupsp=apple` fallback) and MIT SMU 13.0.5/13.0.8 (all 21 callbacks, `TransferTableSmu2Dram` DMA metrics/DPM tables, live `AllowGfxOff` default passthrough with `gapunogfxoff=1` kill-switch). Enforce `routeMultipleLong` + 6B PIC safety + `100%` BootKC/Lilu imports + `< 3072 B` Lilu `tempExecutableMemory` via `tools/audit-kext.py` and end-to-end mock-HW verification via `tests/test_sim_bringup.c`. | `[User Decision]` |

---

## 3. Goals, Non-Goals & Anti-Goals

### Goals
- **MIT 100% BootKC single-kext (`GarnetAPU.kext`)** + optional SIP-clean userspace **`src/mediaext/`** targeting Radeon 610M (`1002:164E`, `1002:13C0`, `1002:1506`) on x86_64 **macOS 26.x Tahoe** (with dynamic ABI probing and KC diffing keeping macOS 15 Sequoia ready).
- **Zero-touch installation UX**: automatic ACPI `VFCT` VBIOS extraction, strict per-device 610M PCI binding, dynamic cross-OS symbol/pattern resolution, explicit HWLibs↔Accelerator synchronization (zero timing races), pure-EFI `--install-efi`, and non-interactive 60-second boot watchdog.
- **Native MIT hardware IP cores**: PSP 13.0.5/13.0.8, SMU 13.0.5/13.0.8 (`TransferTableSmu2Dram` + live `AllowGfxOff`), IH 5.2 hardware ICM, single-SDMA remap, and golden register replay across GPU resets and S3 sleep/wake.
- **Full native Apple graphics & compute**: Metal 3, OpenGL, OpenCL, MPS, CoreImage, Ray Tracing with `pipeBankXor = 0` tiling across Metal, GL, and VA UMDs under stock AMFI.
- **Native Apple-signed H.264/HEVC (`AMDRadeonVADriver2`) + SIP-clean AV1/VP9 (`MediaExtension`)**: real MIT `vcn_v3_0` `PACKET0`/IB/`VCN_DEC_CMD_FENCE` over GPU-MC-translated RBC Save/Switch/Restore, serialized with `AMDRadeonX6000` under `vcnLock`, with `vcnboost`, MMHUB 2.3/2.4 remap, independent encode gate (`gapuvcnenc`), and fail-closed codec suppression.
- **Shared-RAM Mechanism B memory architecture (D9)**: break the 512 MiB UMA bottleneck via lazy 44-bit DDR5-backed invisible upper VRAM with lower-UMA scanout isolation, dual-pool fallback, async `vtrim`, and `gapudcc=0|1`.
- **Unified 1-hop 3-mode display/headless operation (D2, D10, D20)**: Mode 1 co-GPU headless, Mode 2 pre-login Metal 3 Virtual Display (`1080p`/`1440p`/`4K` HiDPI @ `60`/`120 Hz`, zero DCN writes), and opt-in Mode 3 physical DCN 3.1.5/3.1.6 display (GOP-inherited link + HUBP/DPP scaling + OTG & MIT `dmub_cmd.h` Inbox1 CRTC re-timing + IH 5.2 HW VBL & boot-head HPD + 10-bit Gamma LUT + eDP PWM backlight + opt-in `gapudcnadv=1` DSC/FRL/DP-LT/HDAU).
- **Zero-conflict coexistence** with Garnet (`RX 9060 XT`) and NullMoth v3.2 (`NVIDIA RTX`).
- **Automated offline regression gates**: `make CC=gcc test`, `make CC=clang test`, `make CC=clang fuzz`, `tests/test_sim_bringup.c`, `tools/audit-kext.py` (6B `MediumJump` PIC safety, 0 SysKC static imports, `< 3072 B` Lilu trampoline budget), `tools/kc-audit.py`, and `tools/check-hygiene.sh`.

### Non-Goals
- **FairPlay 2.x/3.x/4.x DRM** (Safari 4K Netflix / Apple TV+ hardware decryption): blocked by `PSP 13.0.5` RSA TA verification rejecting Navi 23 (`PSP 11.0.12`) TAs.
- **RDNA 3 / 3.5 iGPUs (`780M`/`760M`/`890M`)**: `AMDRadeonX6000*` stops at RDNA 2 (`gfx10.3`).
- **Native Vulkan 1.4 or Metal 4**: capped at Apple's x86_64 Metal 3 + MoltenVK.
- **Apple Silicon / T2-only features**: iPhone Mirroring, Apple Intelligence, hardware ProRes engine, Apple `gmux` hardware Automatic Graphics Switching UI.
- **SSV unsealing or `/Library/Extensions` display kexts**: GarnetAPU remains 100% BootKC single-kext and SSV-sealed.

### Anti-Goals
- Never copy GPL-2.0 or PolyForm-NC source code into `GarnetAPU`.
- Never ship single-build hardcoded RVA tables that silently corrupt memory on point updates; fail closed with diagnostics on any signature mismatch.
- Never pass raw untranslated host physical addresses to MMHUB VMID 0 engines (PSP 13 `MP0` or VCN 3.1.x).
- Never reload or overwrite UEFI GOP `DMCUB` firmware via PSP 13.
- Never globally filter AMD GPUs by `vendor-id == 0x1002` alone or globally decline `AMDRadeonX6000Framebuffer`.
- Never spoof PCI `vendor-id = 0x8086` or Intel `IOVARendererID`.
- Never modify `Garnet.kext`, `/Library/NullMoth`, `NVMTLDriver.bundle`, `<garnet-test-root>`, Garnet's `active-backup`, or `<garnet-pre-backup-plist>`.

---

## 4. Target Silicon & Hardware Truth Table

| ASIC Profile | PCI IDs | GC / GFX | PSP | SMU & Mailbox | SDMA | VCN & `smu_if` | DCN | MMHUB / GFXHUB / NBIO / IH | Geometry (`GB_ADDR_CONFIG`) |
|---|---|---|---|---|---|---|---|---|---|
| **Raphael / Dragon Range** (Primary AM5 / HX) | `1002:164E` | `10.3.6` (`gfx1036`) | `13.0.5` (`psp_13_0_5_{toc,ta}`) | `13.0.5` (`C2PMSG_2/33/34` via SMN `PCIE_INDEX2/DATA2`) | `5.2.6` (1 inst) | `3.1.2` (`vcn_3_1_2.bin`, `smu_if=2`) | `3.1.5` (`dcn_3_1_5_dmcub`) | `MMHUB 2.4.x` (`mmhub_v2_3` map), `GFXHUB 2.1`, `NBIO 7.7.0` (desktop) / `7.3.0` (mobile), `IH 5.2` | `1 SE / 1 SA / 1 WGP (2 CU, 128 SP) / 1 RB / 2 TCC`, `0x42`, `DMA 44-bit` |
| **Granite Ridge / Fire Range** (Primary AM5 / HX) | `1002:13C0` | `10.3.6` (`gfx1036`) | `13.0.5` | `13.0.5` | `5.2.6` (1 inst) | `3.1.2` (`smu_if=2`) | `3.1.5` | Same as Raphael (`NBIO 7.7.0` / `7.3.0`) | Same (`0x42`, `DMA 44-bit`) |
| **Mendocino** (Table-ready live QA) | `1002:1506` | `10.3.7` (`gfx1036`) | `13.0.8` (`psp_13_0_8_{toc,ta}`) | `13.0.8` (`yellow_carp_ppt`, `C2PMSG_66/90/82`) | `5.2.7` (1 inst) | `3.1.1` (`yellow_carp_vcn.bin`, `smu_if=1`) | `3.1.6` (`dcn_3_1_6_dmcub`) | `MMHUB 2.4.x` (`mmhub_v2_3`), `GFXHUB 2.1`, `NBIO 7.5.1`, `IH 5.2`, TMZ default ON | Same (`0x42`, `DMA 44-bit`) |

*Hardware invariants verified in primary sources:*
- **No IMU, no MES, no OS-loaded PSP SOS or SMU FW** (BIOS boots PSP TOS + SMU before OS handoff).
- **MMHUB VMID 0 address domain**: Neither PSP 13 (`MP0`) nor VCN 3.1.x has a sysmem-bypass bit; both require valid GPU MC addresses (via `extSvcs` GPU-MC allocator, validated lower-UMA carveout, or `MMMC_VM_AGP` / GART translation).
- **Bare-metal IH coherency**: APU IH writeback can bypass CPU cache (`IH_RB_WPTR` stale -> IRQ storm); IH reader MUST read MMIO `IH_RB_WPTR` and `clflush` IH ring cache lines.
- **UMA physical address offset**: APU VRAM sits at system physical offset `GCMC_VM_FB_OFFSET << 24`; every VRAM PDE/PTE and page-table base must add `vram_base_offset`.
- **48-bit per-process GPUVM vs 1 GiB global GART**: Per-process 4-level 48-bit GPUVM maps arbitrary non-contiguous DDR5 system pages (`PTE_SYSTEM | PTE_SNOOPED`, `DMA_BIT_MASK(44)` = 16 TiB), bypassing the 1 GiB legacy global GART aperture.
- **Dangling UEFI GOP & live `DMCUB`**: If BIOS lit UEFI GOP on 610M before Mode 1 handoff, OPTC/HUBP still scans UMA offset 0; `GarnetAPU.kext` cleanly quiesces dangling OPTC/HUBP in Mode 1 while **never** reloading `DMCUB` via PSP 13 (preserving live GOP `DMCUB` for Mode 3 and NullMoth `NMGopFB` coexistence).

---

## 5. System Architecture

### 5.1 100% BootKC Single-Kext Component Architecture & 1-Hop IOKit Hierarchy

```mermaid
flowchart TD
  OC["OpenCore EFI/OC/Kexts (Full SIP 0x00000000 · Sealed SSV · SecureBootModel=Default)"] --> Lilu["Lilu.kext (1.7.2+)"]
  Lilu --> GAPU["GarnetAPU.kext (MIT, 100% BootKC Single-Kext, 0 SysKC Static Imports)<br/>PCI binder · ACPI VFCT · HWLibs sync · Zero-wear NVRAM watchdog<br/>MIT PSP13/SMU13 · IH52 ICM · GC/SDMA/S3 · VCN3 RBC · Mech B + vtrim · Dual-backend UMD"]

  GAPU -->|binds ONLY 164E/13C0/1506| X6000["Apple AMDRadeonX6000* + HWServices + HWLibs<br/>(Navi 23 template, APU IPs & FW swapped via routeMultipleLong)"]
  GAPU -.->|declines ONLY on 610M| X6FB["Apple AMDRadeonX6000Framebuffer (bypassed)"]
  GAPU -->|Mode 1| M1["isHeadless=YES, isLowPower=YES<br/>Dangling GOP quiesced (yields unspoofed if nmhybrid=1..4)"]
  GAPU -->|"Dual-backend (Stock AMFI / Full SIP)"| UMD["AMDRadeonX6000MTLDriver (Cryptex) / GLDriver / AMDRadeonVADriver2<br/>pipeBankXor=0 · isLowPower · dynamic WorkingSet · AppleGVA policy"]
  GAPU -->|"vcnLock-serialized IOUserClient"| MEXT["GarnetAPU.app + GarnetAPUVideoDecoder.appex (MediaExtension)<br/>SIP-clean AV1 / VP9 via MIT vcn_v3_0 RBC Save/Switch/Restore"]

  GAPU -->|"Pure IOService (BootKC, zero IONDRVSupport)"| CTRL["AMDGarnetAPUBootDisplayController (MIT)<br/>matches IOPCIDevice (GarnetAPUOwner=true, score=30000)"]
  CTRL -->|"1-hop runtime late-bound on IOGraphicsFamily load"| H0["AMDGarnetAPUFramebuffer [Head 0]<br/>(LateMetaClass + cloned __ZTV13IOFramebuffer)"]
  CTRL -.->|Mode 3 dual-head| H1["AMDGarnetAPUFramebuffer [Head 1]"]
  X6000 <-->|"Lower-UMA ATY,fb_offset / ATY,fb_size + 'amtr' atomic flip"| H0

  H0 -->|Mode 2: vfb| M2["Synthetic EDID + HiDPI 60/120Hz + timer VBL<br/>Zero DCN writes -> Pre-login Metal 3 WindowServer"]
  H0 -->|Mode 3: display, opt-in| M3["DCN 3.1.5/3.1.6 GOP-link + HUBP/DPP + MIT dmub_cmd.h Inbox1<br/>IH 5.2 HW VBL & boot-head HPD + 10-bit Gamma + eDP PWM (+ gapudcnadv=1)"]

  UMD --> Apps["WindowServer · FCP · Premiere · DaVinci · Safari · QuickLook · Sunshine"]
  MEXT --> Apps
```

### 5.2 `GarnetAPU.kext` Kernel Subsystems (`src/plugin/`)

1. **Strict Per-Instance Multi-GPU Ownership (`src/plugin/pci_owner.*`)**:
   - Registers early `IOPCIDevice` publish observer + PCI config/property hooks **before** any Apple AMD kext matches.
   - Matches ONLY real unspoofed `vendor-id == 0x1002` and `device-id ∈ {0x164E, 0x13C0, 0x1506}`.
   - Records `GapuDeviceRecord { IOPCIDevice *pci; uint32_t bdf; uint16_t realDevId; uint8_t realRevId; const GapuAsicProfile *profile; IOMemoryDescriptor *bar0; IOMemoryDescriptor *bar5; void *hwCtx; void *accelCtx; GapuMode resolvedMode; }`.
   - Injects Navi 23 matching properties (`device-id = 0x73FF`, `compatible = "pci1002,73ff"`, `revision-id = 0xC7` when hardware rev absent from Navi 23 TTL table, `LoadAccelerator = true`, `LoadHWServices = true`, `AAPL,iokit-ignore-ndrv = 1`, `built-in = <00>`, `AAPL,slot-name = "Built In"`, `GarnetAPUOwner = true`, `model = "AMD Radeon 610M"`) strictly onto `GapuDeviceRecord::pci` (unless yielded unspoofed to NullMoth `NMGopFB` under `nmhybrid=1..4`).
   - **Invariant:** Every hook in `HWLibs`, `AMDRadeonX6000`, `AMDRadeonX6000Framebuffer`, `SMU`, `PSP`, `MMIO`, and `VCN` verifies `isOwnedDevice(...)` before altering behavior; non-610M GPUs (Garnet `1002:7590`, NullMoth `0x10DE:*`, Apple-native RX 6000) execute unmodified original code.

2. **Deterministic Mode Resolution (`src/plugin/mode_policy.*`)**:
   - `GarnetAPU.kext` resolves `gapumode=auto|headless|vfb|display` **before** `AMDRadeonX6000` attaches (D15, D16):
     - If `gapumode=headless` → **Mode 1 (`headless`)**: sets `isHeadless = YES`, quiesces any dangling UEFI GOP OPTC/HUBP pipe (or reserves `vbios_fb_size`), and publishes `GarnetAPUMode = "headless"` so `AMDGarnetAPUBootDisplayController` spawns 0 heads.
     - If `gapumode=vfb` → **Mode 2 (`vfb`)**: publishes `GarnetAPUMode = "vfb"` immediately (zero wait on companion dGPU settle timers).
     - If `gapumode=display` → **Mode 3 (`display`)**: opt-in physical DCN 3.1.5/3.1.6 output; fails closed cleanly to Mode 2 (`vfb`) / Mode 1 (`headless`) if zero physical sinks are detected at boot.
     - If `gapumode=auto`: checks whether an active non-610M display driver is configured and **not disabled** (Garnet PCI `7550/7551/7590` without `garnet=0`/`-garnetoff`/watchdog-parked, NullMoth `0x10DE:*` without `-nvoff`/`nv_disable=1`/`-wegnoegpu`/`nvfb=0`/boot-guard latches, or native Apple GPU) → Mode 1 (`headless`); otherwise (standalone 610M or disabled dGPU) → Mode 2 (`vfb`). Under NullMoth `nmhybrid=1..4` without `-nmgopfboff`, yields 610M unspoofed (`GAPU_MODE_OFF`) to `NMGopFB`.

3. **Automatic Runtime ACPI `VFCT` VBIOS Extraction (`src/plugin/vbios_vfct.*`)**:
   - Reads `IOService:/AppleACPIPlatformExpert` → `"ACPI Tables"` → `"VFCT"` (`OSData`).
   - Validates `"VFCT"` header, checksum, and `GOP_VBIOS_CONTENT` image matching 610M; augments ATOM VBIOS in memory (VRAM carve-out size from `GCMC_VM_FB_LOCATION` / `CONFIG_MEMSIZE`, memory bus width, Navi-expected ATOM master table entries) and attaches `ATY,bin_image` to `GapuDeviceRecord::pci`.
   - Preserves any explicit OpenCore `DeviceProperties` `ATY,bin_image` override; fails closed with diagnostic log if neither exists.

4. **Dynamic Cross-OS Symbol/Pattern Resolver & `routeMultipleLong` Invariant (`src/plugin/resolver.*`, `src/common/gapu_abi_probe.*`)**:
   - Resolves Apple symbols dynamically with bounded prologue/ABI-probe verification across **macOS 26.x Tahoe** builds (and macOS 15 Sequoia); every hook installs exclusively via Lilu `routeMultipleLong` (6B slotted `MediumJump`), verified offline by `tools/audit-kext.py` (0 unguarded `DANGER_6B` prologues, `< 3072 B` inside Lilu's `4096 B` `tempExecutableMemory` pool).
   - **Zero boot race:** Gates `AMDRadeonX6000` accelerator's `createHWInterface` on a bounded condition variable (up to 2 s) until `processHWLibs` completes all `HWLibs` route installations.

5. **Native MIT APU IP Engines (`src/common/gapu_{psp13,smu13,ih52}.*`, `src/plugin/hw_ip/`, `src/plugin/fw_store.*`)**:
   - **IP Discovery & Caps (`ip_discovery.cpp`):** Normalizes `IpiGetDiscoveryInfo` / `ttlSetDeviceCapabilityEntry` (`GC 10.3.6/7 -> 10.3.4`, `PSP 13.0.5/8 -> 11.0.11`, `SDMA 5.2.6/7 -> 5.2.3`) preserving real MMIO bases; skips `gc_10_3_1_initialize_utcl2_bypass_groups` on `GC 10.3.6`.
   - **Firmware Blob Store (`fw_store.cpp`):** Runtime `$PS1`-sliced verbatim `linux-firmware` blobs (`gc_10_3_6_{ce,pfp,me,mec,mec2,rlc}` incl. GFX v1 MEC/JT slicing, `psp_13_0_5_{toc,ta}`, `sdma_5_2_6`, `vcn_3_1_2`, `dcn_3_1_5_dmcub`, plus Mendocino equivalents).
   - **MIT Native PSP 13.0.5 / 13.0.8 (`gapu_psp13.{h,c}`, `psp13.{hpp,cpp}`):** Enabled by default (`gapupsp=apple` retains Apple-compat path for A/B triage). Checks BIOS PSP SOS alive (`MP0_SMN_C2PMSG_81 != 0`), allocates KM ring/cmd/fence/staging/TMR strictly in **GPU MC space** via Apple's `extSvcs` allocator (with validated lower-UMA BAR0/`MM_INDEX` fallback — zero untranslated host PAs), initializes KM ring (`C2PMSG_64/67/69/70/71`) and runs `LOAD_TOC` → `SETUP_TMR` → `LOAD_ASD`. On-demand `_psp_load_firmware` (`hwOut+0x08`) loads each requested IP blob and triggers `AUTOLOAD_RLC`, while **never** reloading `DMCUB` (preserving live GOP DMCUB), skipping `VCN0` under `-gapunovcn`, and skipping discrete-only IPs (`SMU`, `SDMA1`, `VCN1`, `RLC_P`, tap delays).
   - **MIT Native SMU 13.0.5 / 13.0.8 (`gapu_smu13.{h,c}`, `smu13.{hpp,cpp}`):** Implements all 21 `_smu_hw_init` callbacks (`+0x08..+0xa8`) backed by full `TransferTableSmu2Dram` DMA metrics/DPM table transfers (`SetToolsDramAddrHigh/Low` + packed MIT `SmuMetrics_t`/`DpmClocks_t` structs for both `13.0.5` and `13.0.8`). `_smu_gfx_off_control` forwards `AllowGfxOff`/`DisallowGfxOff` normally by default, with `gapunogfxoff=1` kill-switch for triage.
   - **MIT IH 5.2 Hardware ICM (`gapu_ih52.{h,c}`, `ih52_icm.{hpp,cpp}`):** 44-bit DMA 64 KiB interrupt ring + PCI MSI `IOFilterInterruptEventSource` + MMIO `IH_RB_WPTR` / `clflush` IV dispatcher serving `AMDRadeonX6000` EOP/VCN/VM-fault interrupts and Mode 3 DCN VBL/HPD interrupts (kill-switch `-gapunoih`, with `0xFFFFFFFF` bus-disconnect guard).
   - **Golden Registers, UMA Offset, Single-SDMA & S3 PM (`gc_golden.cpp`, `power/power_mgr.cpp`):** Applies `GB_ADDR_CONFIG = 0x42`, `GL2C_ADDR_MATCH_MASK = 0xfffffff3`, `SDMA0_GB_ADDR_CONFIG` post-init and across GPU reset/S3 wake; enables `vram_base_offset = GCMC_VM_FB_OFFSET << 24`; remaps `AMDHardware::getHWChannel(engine=2)` → `engine=1`; coordinates S3 sleep/wake around `AMDRadeonX6000` queue drain without disrupting headless compute on display-only sleep (`-gapunopm` kill-switch).
   - **Selective Framebuffer Bypass:** Declines `AMDRadeonX6000_AmdGpuWrangler` / `AmdRadeonFramebuffer::start` strictly when provider matches `GapuDeviceRecord::pci`.

6. **VCN 3.1.x Media Engine & AV1/VP9 RBC Bridge (`src/common/gapu_vcn_rdecode.*`, `src/plugin/vcn/*`, `src/mediaext/`)**:
   - All VCN ring, MMHUB, and SMU power/clock operations—plus `AMDRadeonX6000`'s H.264/HEVC VCN submit path—serialize behind **`GapuVcn3::lockVcn()`** (D17).
   - Supplies `vcn_3_1_2.bin` (`yellow_carp_vcn.bin` on Mendocino) via `AmdTtlServices::getFirmware("ativvaxy_vcn3_1.dat")`, remaps MMHUB 2.0 → 2.3/2.4 registers, sets `MMMC_VM_MX_L1_TLB_CNTL.ENABLE_ADVANCED_DRIVER_MODEL = 1`, implements `vcnboost` (`sysctl debug.gapu_vcnboost=0|1|2`), and adds optional 1 ms `stampPoll` (`-gapunostamppoll`).
   - **Live VCN 3.1.x RBC Save/Switch/Restore (`AMDGarnetAPUVcnUserClient`, `-gapunomediaext` kill-switch):** Translates 44-bit DMA ring/IB/fence buffers into MMHUB VMID 0 GPU MC space (`MMMC_VM_AGP` aperture or `AMDHWMemory`/GART, failing closed rather than issuing raw host PAs), verifies VCPU active via `MMUVD_STATUS`, waits bounded for RBC idle, snapshots Apple's RBC registers, submits real MIT `vcn_v3_0` `PACKET0` (`<< 28`, SOC15 `vcnSeg0Base`) + `mmUVD_LMI_RBC_IB_64BIT_BAR` + `VCN_DEC_CMD_FENCE` to a private DMA fence slot (preserving Apple's `MMUVD_SCRATCH9`), and restores Apple's RBC registers cleanly. Powers `src/mediaext/` (`GarnetAPU.app` + `GarnetAPUVideoDecoder.appex`) for SIP-clean AV1/VP9 decode.
   - **Independent encode gate (`gapuvcnenc=1|0`) & fail-closed suppression:** Supports gating encode independently from decode (D11); if VCN fails initialization or `-gapunovcn` is set, suppresses `IOGVA*` hardware codec advertisement to prevent watchdog loops.

7. **Shared-RAM Mechanism B & `vtrim` (`src/plugin/mem/shared_ram.cpp`, `src/plugin/mem/vtrim.cpp`, D9)**:
   - Exploits Apple's native lower-UMA vs invisible-upper-VRAM split: keeps lower real-UMA for firmware, page tables, and display scanout (forcing all scanout allocations into lower pool `+0x68` and rejecting upper Mechanism B addresses in Mode 3 `'amtr'`), while lazily wiring 44-bit DDR5 system RAM (`IOBufferMemoryDescriptor`, `PTE_SYSTEM | PTE_SNOOPED`) for allocations at `offset >= realUmaBytes`.
   - Backed by deadlock-free dual-pool fallback, asynchronous `vtrim` orphan-cache reclamation via `thread_call` (`gapuvtrim=<MB>`, kill-switch `-gapunovtrim`), DCC toggle (`gapudcc=0|1`), and `-gapunogtt` kill-switch.

8. **4-Layer Native iGPU Identity & Dual-Backend UMD Patching (`src/plugin/umd/cs_patch.cpp`, `src/plugin/umd/igpu_identity.cpp`, D8, D21)**:
   - **Backend 1 (default, Stock AMFI / Full SIP):** Lock-free `_cs_validate_range` / `_cs_validate_page` with `MachInfo::setKernelWriting(true/false)` zeroing `Gfx10Lib::HwlComputePipeBankXor` across `AMDRadeonX6000MTLDriver`, `AMDRadeonX6000GLDriver`, and `AMDRadeonVADriver2` (kill-switch `-gapunoumd`).
   - **Backend 2 (opt-in `gapuumd=vm`):** Lazy `IOGraphicsAccelerator2::newUserClient` hook (filtered to owned 610M) using dynamic `TASK_DYLD_INFO` + 64-bit Mach-O `__TEXT` scanning + `vm_protect(RW) -> vm_map_write_user -> vm_protect(RX)`.
   - **Metal & System Information Semantics:** Exposes `MTLDevice.isLowPower = YES` (`populateAccelConfig` with verified NULL-guard before trampoline call), `BuiltIn`, mode-accurate `isHeadless`, dynamic `recommendedMaxWorkingSetSize`, and pure-IORegistry `"Built In"` / `built-in = <00>` properties + `tools/install.sh --apply-gva-defaults` for Full-SIP `AppleGVA` routing (`gapugva=auto|prefer|off`).

### 5.3 1-Hop Runtime Late-Bound Display Stack Inside `GarnetAPU.kext` (`src/plugin/display/`)

Hosted entirely inside BootKC `GarnetAPU.kext` — **zero `/Library/Extensions` display kext and zero static `IOGraphicsFamily`/`IONDRVSupport` imports** (verified by `tools/audit-kext.py`):
- **`AMDGarnetAPUBootDisplayController`** (`src/plugin/display/display_controller.cpp`) subclasses `IOService` directly (BootKC-safe), matches `IOPCIDevice` with **`IOMatchCategory = IOFramebuffer`**, **`IOProbeScore = 30000`**, and `IOPropertyMatch = { "GarnetAPUOwner": true }` (paired with `AAPL,iokit-ignore-ndrv = <01000000>` and selective decline of `AMDRadeonX6000_AmdGpuWrangler` on 610M only) to displace `IONDRVFramebuffer` (`20000`) cleanly. Hosts the minimal **AGDC (`AppleGraphicsDeviceControl`)** responder (`src/plugin/display/agdc.cpp`).
- **`AMDGarnetAPUFramebuffer`** (`src/plugin/display/fb_latebind.cpp`) is synthesized at runtime once `SystemKernelExtensions.kc` loads `com.apple.iokit.IOGraphicsFamily` via Lilu `onKextLoad` + `LateMetaClass` + cloned `__ZTV13IOFramebuffer` (1-hop child of `AMDGarnetAPUBootDisplayController`, class name containing `"AMD"` so `CoreDisplay::GetGPUVendorForFramebufferService` returns `0x04` and activates hardware `IOPresentment` with zero CoreDisplay patches).
- **Per-Head `AMDRadeonX6000` Handshake:** Publishes 8-byte `OSData` **`ATY,fb_offset`** (strictly non-zero, aligned inside lower real-UMA) and **`ATY,fb_size`**, `IOFBGammaWidth`/`Count`/`HeaderSize`, `VRAM,totalMB`, and `model`, and handles **`'amtr'`** atomic flip transactions without allocating under the accelerator lock or taking AB/BA-unsafe locks.
- **Mode Implementations:**
  - **Mode 1 (`headless`):** `AMDGarnetAPUBootDisplayController` spawns 0 heads (`GarnetAPUMode == "headless"`).
  - **Mode 2 (`vfb`):** Spawns Head 0 with synthetic EDID, HiDPI + LoDPI timing ladder (`1920×1080`, `2560×1440`, `3840×2160` @ `60`/`120 Hz`), non-zero lower-UMA `ATY,fb_offset`/`ATY,fb_size`, `'amtr'` acknowledgment, and `thread_call` timer-paced VBL interrupts (**zero DCN MMIO writes**).
  - **Mode 3 (`display`, opt-in `gapumode=display`, `src/plugin/display/dcn31.{hpp,cpp}`, `dcn31_adv.{hpp,cpp}`):**
    - Real DCN 3.1.5/3.1.6 single/dual-head physical output: GOP-inherited active pipes, HUBP/DPP hardware scaling, full OTG timing + real MIT `dmub_cmd.h` Inbox1 (`DMUB_CMD__VBIOS=66`, `SET_PIXEL_CLOCK=2`, `set_pixel_clock_parameter_v1_7`) translated through `DMCUB_REGION3_CW*` into validated UMA MC space (**checked before OTG teardown**, falling back cleanly to scratch + HUBP/DPP scaling if DMCUB is inactive), AUX/DDC EDID 1.4/CEA-861/DisplayID 1.3 parsing, lower-UMA `'amtr'` flip validation, IH 5.2 HW VBL + debounced boot-head HPD hotplug (`deliverHwHpd`), 10-bit Gamma LUT (Night Shift), and eDP PWM backlight (`AppleBacklightDisplay`). Fails closed cleanly to Mode 2/1 if 0 physical sinks are detected at boot.
    - Opt-in `gapudcnadv=1` activates real register paths for DSC 1.2a PPS/encoder, HDMI 2.1 FRL SCDC/PHY, DP 1.4 cold link training, and HDAU/Azalia ELD.

---

## 6. Multi-GPU Coexistence Contracts

| Coexisting Driver | Contract & Verified Invariants | OpenCore / User Configuration |
|---|---|---|
| **Garnet (`RX 9060 XT`, `1002:7590`, Full-SIP BootKC + `AMFIAnchor`)** | • **Both drivers run simultaneously under 100% Full SIP (`csr-active-config = 00000000`) + Sealed SSV + Stock AMFI (`AMFIAnchor`) + `SecureBootModel=Default`!**<br>• **Zero modifications to `Garnet.kext` / `GarnetAccel.kext`** (`GarnetAPU` installs zero Seatbelt hooks and zero `/Library/Extensions` files).<br>• Disjoint PCI binding (`164E/13C0/1506` vs `7590`), disjoint `MetalPluginName` (`AMDRadeonX6000MTLDriver` vs `GarnetMetal`), disjoint NVRAM watchdog GUIDs (`GarnetAPUBootWatchdog` vs `GarnetBootWatchdog`), and XNU-serialized `OSMetaClass::preModLoad/postModLoad` for concurrent `IOFramebuffer` late-binding.<br>• `gapugva=auto` defers GVA to Garnet VCN 5.0 (`libgarnetvt` / AppleGVA) unless `garnet=0`, `-garnetoff`, `garnet-gva=0`, `garnet-vcn=0`, `garnet-vt=0`, Garnet watchdog-parked (`>= 2`), or `gapugva=prefer`.<br>• When `GarnetRecover.efi [1] Safe Boot Once` (`garnet=0 garnet-aux=0`) or `-garnetoff` parks Garnet, `gapumode=auto` automatically switches 610M into Mode 2 (`vfb`) + `AppleGVA`. | Full-SIP BootKC `Kernel -> Add` order: `Lilu.kext (1.7.2+)` → `AMFIAnchor.kext` → `GarnetAnchorInjector.kext` → (`GarnetPCIBarCompat.kext`) → `Garnet.kext` → `GarnetAccel.kext` → **`GarnetAPU.kext`**. Preserves `EFI/OC/config.plist.garnet-pre-garnet`, `GarnetRecover.efi`, and Garnet's `active-backup`; stages GarnetAPU backups solely under `/Users/Shared/GarnetAPUTest/` & `config.plist.garnetapu-pre`. |
| **NullMoth v3.2 Mainline (`NVIDIA RTX`, `0x10DE`, Non-SIP `/Library/Extensions`)** | • **NullMoth requires SIP disabled (`0x0A43`) + `amfi=0x80` + `AMFIPass` + `SecureBootModel=Disabled` + `Block: IONDRVSupport` + `/Library/Extensions` driver bundle.** `GarnetAPU.kext` runs 100% from EFI BootKC with zero `/Library/Extensions` files and zero `IONDRVSupport` dependency, so NullMoth `install.sh` / `uninstall.sh` / kernel-collection rebuilds never touch or break `GarnetAPU`.<br>• Zero shared files/paths (`GarnetAPU` never writes `/Library/NullMoth`, `NVMTLDriver.bundle`, `com.nullmoth.*`, or `nvfb/nvaccel` args); `NMSMN.kext` (`1022:0000` host bridge SMN), `NMDRM.kext` (`IOMatchCategory=NMDRM`, read-only PCI props), `NMXAudio.kext` (`0403` HDA), `NVPrimarySelector.kext` (`0x10DE` only), `NVRMAGDC.kext`, and `nvrtd3=1` are completely orthogonal. **Mutual exclusion:** do not install NullMoth's separate experimental AMD driver `NMXGPU.kext` alongside `GarnetAPU.kext` (warned by `tools/install.sh --verify-full-sip`).<br>• **Desktop RTX + 610M (no `nmhybrid`):** `GarnetAPU` runs Mode 1 (`headless`) + `AppleGVA` active + `GarnetAPUVideoDecoder.appex` (supplying hardware AV1/VP9 decode missing on Blackwell/Turing under `libnvencvt.dylib`) and exposes 610M (`isLowPower=YES`, `BuiltIn`) alongside RTX (`isLowPower=NO`) in `MTLCopyAllDevices()`.<br>• **Hybrid laptop arbitration (`nmhybrid=1..4`):** Without `-nmgopfboff`, `GarnetAPU` defers early PCI ID spoofing and yields 610M completely (`GAPU_MODE_OFF`, `GarnetAPUStatus="yielded-to-nmgopfb"`, unspoofed `1002:164E/13C0/1506`, zero BAR0/MMIO/OTG touch) so `NMGopFB` (`IOProbeScore=60000`) probes cleanly and owns BAR0 GOP without `AMDRadeonX6000` overwriting BAR0 (accepted as healthy by `tools/watchdog.sh`). Passing `-nmgopfboff` reclaims 610M for `GarnetAPU` (Mode 1 or Mode 3 `gapumode=display`) while keeping `debug.nmhybrid > 0` so `nvmtl-gpu-policy.txt` (`mode apple` / `igpu <App>`) and `NVAccel` headless detection (`debug.nvaccel_headless=1` when 610M drives the display) work natively.<br>• Recognizes all NullMoth v3.2 disable & boot-guard signals (`-nvoff`, `nv_disable=1`, `-wegnoegpu`, `nvfb=0`, presence-checked `nullmoth-remove`, registry-root `nullmoth-guard-off-this-boot` latch, and raw 1-byte `nullmoth-nv-starts >= 2`) to fail over cleanly to 610M Mode 2 (`vfb`) or Mode 3 (`display`). | Standard NullMoth EFI (`Lilu` → `AMFIPass` → **`GarnetAPU.kext`** in `Kernel -> Add`, `csr-active-config=<430A0000>`, `SecureBootModel=Disabled`, `Block: IONDRVSupport`). Zero `gfxrst=4` needed (`GarnetAPU` is not `WhateverGreen`). `install.sh --verify-full-sip` reports `relaxed-sip-with-nullmoth`, `NMGopFB`/`nmhybrid`/boot-guard status, and warns if `NMXGPU.kext` is present. |
| **Apple-Native AMD dGPU (RX 5000/6000)** | • Kernel & display hooks are strictly per-`GapuDeviceRecord::pci`.<br>• **Explicit Guard:** Because `_cs_validate_range`/`_cs_validate_page` patches `HwlComputePipeBankXor = 0` in shared-cache UMD pages globally, `GarnetAPU` detects coexisting Apple-native Navi 21/23 PCI IDs (`73A*/73B*/73E*/73F*`) and refuses UMD patching with a clear warning unless overridden. | Simultaneous real Navi 21/23 dGPU + 610M is out of Phase 1 scope. |

---

## 7. Safety, Recovery & Operational Guardrails

1. **Stock Recovery & Installer Bypass:** `GarnetAPU.kext` checks `/chosen/boot-file` (and Recovery/DMG markers) and remains completely inert in macOS Recovery and Installers.
2. **Zero-Wear Full-SIP 60-Second Boot-Survival Watchdog (D18, D22):**
   - Installer/staging arms a pending-boot state before reboot; an early `LaunchDaemon` clears it **strictly on non-interactive system health** (`WindowServer` + `GarnetAPUOwner` alive at 60 s uptime, zero interactive login required—safe for unattended Mode 2 VNC/SSH boots).
   - Tracks state in vendor GUID NVRAM (`47415055-6172-4E65-8061-707557646F67:GarnetAPUBootWatchdog`, auto-parking on `>= 2` failed boots with zero SPI flash writes on healthy boots), paired with ESP-UUID-locked `EFI/OC/config.plist` auto-disable fallback on emulated-NVRAM boards and an OpenCore `-gapuoff` rescue entry.
3. **Granular Kill-Switches & Triage Boot-Args:**
   - `-gapuoff` — total inert bypass.
   - `-gapuprobe` — read-only hardware/ACPI/PCI probe mode.
   - `gapumode=auto|headless|vfb|display` — explicit operating mode (`display` opt-in for Mode 3).
   - `gapugva=auto|prefer|off` — `AppleGVA` arbitration override.
   - `gapupsp=apple` — bypass native MIT PSP 13 and fall back to Apple-compat PSP hook path for A/B triage (default: MIT native PSP 13).
   - `gapunogfxoff=1` (or `-gapunogfxoff`) — clamp SMU 13 `AllowGfxOff` disabled for triage (default: live `AllowGfxOff` passthrough).
   - `-gapunoih` — disable MIT IH 5.2 hardware ICM fallback.
   - `-gapunopm` — disable S3 power-management coordination hooks.
   - `-gapunovcn`, `gapuvcnenc=1|0`, `-gapunostamppoll`, `-gapunomediaext` — VCN bring-up, independent encode gate, completion poller, and AV1/VP9 `AMDGarnetAPUVcnUserClient` toggles.
   - `-gapunogtt`, `-gapunovtrim`, `gapuvtrim=<MB>`, `gapudcc=0|1` — Shared-RAM Mechanism B, `vtrim`, and scanout DCC controls.
   - `-gapunoumd`, `gapuumd=vm` — disable UMD tiling patches or opt into dynamic Mach-O Backend 2.
   - `gapudcnadv=1` — opt-in Mode 3 Advanced DCN (DSC 1.2a, HDMI 2.1 FRL, DP 1.4 cold link training, HDAU Azalia ELD).
4. **Pure-EFI Installer & Bench Safety (D12, D23):**
   - Pure Bash 3.2 macOS target scripts (`tools/install.sh --install-efi`, `--apply-gva-defaults`, `--verify-full-sip`, `--restore`), atomic SHA-256 verification, zero `/Library/Extensions` writes, and clean rollback.
   - On `<am5-test-host>`, stores all backups and staged configs exclusively under `/Users/Shared/GarnetAPUTest/` and `EFI/OC/config.plist.garnetapu-pre`, strictly preserving Garnet's `<garnet-test-root>`, `active-backup`, and `<garnet-pre-backup-plist>`.

---

## 8. Verification Gates & Status

### Offline Verification Gates (Automated, 100% Local)
1. **Host Unit Tests, Mock-HW Bring-Up Sim & Deterministic Fuzzing (`make CC=gcc test && make CC=clang test && make CC=clang fuzz`):**
   - Pure-C ASan/UBSan (`-Wall -Wextra -Werror -Wpedantic`) unit tests (`tests/test_common.c`), 20,000-iteration deterministic parser fuzzer (`tests/fuzz_parsers.c`), and end-to-end mock-MMIO/SMN/GPU-MC/DMA hardware simulation (`tests/test_sim_bringup.c`) exercising MIT PSP 13 (`gc_10_3_6`/`gc_10_3_7` + GOP `DMCUB` skip invariant), MIT SMU 13 (`13.0.5`/`13.0.8` 21 callbacks + `TransferTableSmu2Dram` + `AllowGfxOff`/`gapunogfxoff=1`), VCN 3.1.x RBC Save/Switch/Restore (MIT `vcn_v3_0` packets + `MMMC_VM_AGP` translation + X6000 lock), and Mode 3 DCN 3.1.5/3.1.6 DMCUB Inbox1 (`DMCUB_REGION3_CW*` + `dmub_cmd.h` VBIOS packets + pre-OTG fallback) + IH 5.2 HPD hotplug.
2. **Cross-Compiled Single-Kext Build (`EMBED_FW=1`):**
   - Clean `GarnetAPU.kext` build with `-Wall -Wextra -Werror -Wframe-larger-than=3072`.
3. **Offline Kext Safety Audit (`tools/audit-kext.py`):**
   - Verifies every hook target exists in `BootKernelExtensions.kc` / `SystemKernelExtensions.kc`, uses `routeMultipleLong` (zero `routeMultiple`/`routeFunction`), passes 6B `MediumJump` PIC disassembly (only verified source-guarded allowlist entries such as `populateAccelConfig` permitted), resolves `100%` of `GarnetAPU` undefined imports in `BootKernelExtensions.kc` + Lilu (`0` SysKC-only static imports), and keeps Lilu `tempExecutableMemory` strictly `< 3072 B` inside Lilu's `4096 B` pool.
4. **Multi-OS KC Audit & Repo Hygiene (`tools/kc-audit.py`, `tools/check-hygiene.sh`):**
   - Firmware SHA-256 lockfile validation, Tahoe 26 / Sequoia 15 KC symbol checklist & diffing, and zero private paths/IPs/UUIDs/binaries tracked in git.

### Live Bare-Metal AM5 Acceptance Gates — **`UNTESTED / RELEASE-BLOCKING`**
Physical AM5 bench testing is deferred until all Sprint 2 offline gates close; none of the live gates below may be considered passed until verified on bare metal:
1. **Mode 1 Co-GPU Headless alongside Garnet RX 9060 XT (and NullMoth v3.2 NVIDIA):** Full SIP (`0x00000000`) + Sealed SSV + Stock AMFI (`AMFIAnchor`); both GPUs in `MTLCopyAllDevices()`; 610M reports `isLowPower=YES`, `BuiltIn`, `isHeadless=YES`; System Information shows `Bus: Built-In`; zero display theft; 30-min mixed load with 0 panics/resets.
2. **Native Metal 3 + OpenGL + OpenCL + MPS + MIT PSP 13 / SMU 13 Live Bring-Up:** Bit-exact Metal/GL/CL/MPS readback, live `AllowGfxOff` stability (with `gapunogfxoff=1` A/B check), and live `TransferTableSmu2Dram` clock/thermal telemetry.
3. **Native `AMDRadeonVADriver2` (H.264/HEVC/HEIC) + AV1/VP9 `MediaExtension` RBC:** Hardware decode + QuickLook/Safari verified with zero Seatbelt hooks and `vcnboost` active; H.264/HEVC encode verified under concurrent stress (or decoupled via `gapuvcnenc=0` per D11); AV1/VP9 `MediaExtension` verified concurrently alongside H.264/HEVC under `vcnLock`.
4. **512 MiB BIOS UMA Shared-RAM Stress Gate:** Mechanism B + `vtrim` passes sustained multi-GB working-set stress with 0 unrecovered GPU resets and bit-exact readback.
5. **Mode 2 Monitorless Virtual Display (staged via `-garnetoff` on `<am5-test-host>`):** Single-kext BootKC `AMDGarnetAPUBootDisplayController` + late-bound `AMDGarnetAPUFramebuffer` boots unattended straight into pre-login Metal 3 `WindowServer` (60 s watchdog clears non-interactively) with 1080p/4K HiDPI VNC and zero DCN MMIO writes.
6. **Mode 3 Physical Display (`gapumode=display`):** AM5 desktop HDMI 2.0 / DP 1.4 physical monitor (and hybrid laptop eDP when available) driven directly by DCN 3.1.5/3.1.6 with smooth 60/120 Hz compositing, MIT `dmub_cmd.h` Inbox1 re-timing, IH 5.2 HW VBL & HPD hotplug, Night Shift 10-bit gamma LUT, and lower-UMA scanout isolation.
7. **S3 Sleep/Wake & Zero-Lilu Rollback Hygiene:** S3 suspend/resume cleanly replays golden registers & restarts IH 5.2; `tools/install.sh --restore` returns `<am5-test-host>` to Garnet's stock baseline without touching Garnet's `active-backup`.
8. **Secondary Platforms (`UNTESTED / RELEASE-BLOCKING`):** macOS 15 Sequoia dual-boot live verification and Mendocino (`1002:1506`, `GC 10.3.7`, `SMU 13.0.8`, `VCN 3.1.1`, `DCN 3.1.6`) live QA.

---

## 9. Repository Layout

```text
GarnetAPU/
├── LICENSE                         # MIT
├── README.md
├── Makefile                        # Linux/macOS host tests, mock-HW sim, fuzzing, kext build, audits
├── deps/
│   └── firmware.lock.json          # Exact pinned linux-firmware URLs + SHA-256 digests (no blobs in git)
├── third_party/
│   └── README.md                   # Fetch instructions for MacKernelSDK & Lilu (BSD-3-Clause)
├── docs/
│   ├── design/                     # Parent architecture design (v5.1) & Sprint 1/2 specs
│   └── research/                   # 25G332 KC/userspace audit & RDNA 2 APU hardware research
├── src/
│   ├── common/                     # Shared pure C11 (ASIC table, VFCT/ATOM, PSP13/SMU13/IH52, DCN/EDID, VCN3 RDECODE, ABI probe)
│   ├── plugin/                     # GarnetAPU.kext (100% BootKC single-kext: PCI owner, mode policy, VFCT, resolver,
│   │                               #   hw_ip/, power/, mem/, vcn/, display/ late-bound IOFramebuffer + DCN 3.1, umd/, probe/)
│   └── mediaext/                   # SIP-clean GarnetAPU.app host + GarnetAPUVideoDecoder.appex (AV1/VP9 MediaExtension)
├── tools/
│   ├── audit-kext.py               # Offline 6B PIC trampoline, 100% BootKC+Lilu import, & Lilu <3072B budget auditor
│   ├── kc-audit.py                 # Offline macOS 26 Tahoe / 15 Sequoia KC symbol & firmware-lock verifier
│   ├── check-hygiene.sh            # Public repo hygiene guard (zero local paths, IPs, UUIDs, or binaries)
│   ├── fetch-firmware.sh           # Downloads & SHA-256 verifies AMD blobs into untracked build/fw/
│   ├── gen-fw-asm.sh               # Generates embedded firmware assembly from verified blobs
│   ├── install.sh                  # Pure Bash 3.2 (--install-efi | --apply-gva-defaults | --verify-full-sip | --restore)
│   ├── watchdog.sh                 # Zero-wear Full-SIP 60-second boot-survival watchdog
│   └── probes/                     # Metal, OpenGL, VCN VideoToolbox, iGPU identity, & Shared-RAM probes
└── tests/
    ├── test_common.c               # ASan/UBSan pure-C unit tests (wire formats, parsers, policies)
    ├── test_sim_bringup.c          # End-to-end mock-MMIO/SMN/GPU-MC/DMA hardware bring-up simulation
    └── fuzz_parsers.c              # Deterministic 20,000-iteration parser fuzz harness
```
