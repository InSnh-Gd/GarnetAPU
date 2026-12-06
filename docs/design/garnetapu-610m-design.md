# GarnetAPU — AMD Radeon 610M Unified Headed & Dual-Headless macOS Driver Design (Route A+)

- **Status:** Approved v4.1 — macOS 26 Tahoe Primary (macOS 15 Sequoia Deferred to Phase 2+)
- **Date:** 2026-12-06
- **Target Repository:** `GarnetAPU` (standalone **MIT** repository — initialized)
- **Primary Research Artifacts (read alongside this design for hardware tables and register citations):**
  - [`amd-610m-headless-driver.md`](../research/amd-610m-headless-driver.md) — Hardware IP versions, PCI IDs, firmware blobs, 44-bit DMA, VCN 3.1.x, and WindowServer headless mechanics.
  - [`amd-610m-apple-native-rdna2-analysis.md`](../research/amd-610m-apple-native-rdna2-analysis.md) — Apple `AMDRadeonX6000*` stack anatomy, late-2026 RDNA 2/3/3.5 ecosystem evidence, `Radeonized` custom `IOFramebuffer` (`ATY,fb_offset` + `'amtr'`), `m8-hackintosh` VCN & cross-OS ABI findings, `660m-Metal` `vtrim`, and NullMoth NVIDIA coexistence evidence.

---

## 1. Intent & Why

Every AMD AM5 Ryzen 7000/9000 desktop CPU, Dragon Range / Fire Range HX laptop, and Mendocino 7020 mobile APU ships an integrated **AMD Radeon 610M** (RDNA 2, `GC 10.3.6` / `10.3.7`, `VCN 3.1.2` / `3.1.1`, `DCN 3.1.5` / `3.1.6`), yet Apple never shipped RDNA 2 APU drivers for macOS. Existing community RDNA 2 APU patches (`raphael-610m-gfx`, `RembrandtGfx`, `660m-Metal`, `wzh4869`, `m8-hackintosh`) are GPL-2.0, require manual Linux Live-USB VBIOS dumping + source editing + per-build static RVAs, disable VCN on Raphael, suffer 512 MiB UMA OOMs, and match the *first* `vendor=0x1002` PCI device—breaking dual-AMD machines.

**GarnetAPU (Route A+)** is a **MIT**, zero-manual-VBIOS, multi-GPU-safe driver suite that bridges Radeon 610M onto Apple's frozen x86_64 **`AMDRadeonX6000*` + `AMDRadeonVADriver2`** stack, paired with a **unified multi-head-ready custom MIT display stack (`AMDGarnetAPUFramebuffer.kext`)** replacing Apple's `AMDRadeonX6000Framebuffer` for 610M.

Core product value on **macOS 26 Tahoe** (the final x86_64 macOS release; macOS 15 Sequoia deferred to Phase 2+):
1. **Native Apple Graphics & Compute Stack** — full Apple Metal 3, OpenGL, OpenCL, MPS, CoreImage, and Ray Tracing with zero shader-translation overhead.
2. **Native Apple-Signed `AppleGVA` Media Engine** — `AMDRadeonVADriver2` hardware H.264 & HEVC (8/10-bit) decode/encode + HEIC/QuickLook/Preview/Photos working cleanly inside Safari/WebKit/VideoToolbox sandboxes with **zero Seatbelt `_mac_file_check_mmap` hooks**.
3. **True Shared-System-Memory iGPU Architecture (Shared-RAM-Primary / GTT-First)** — retains only a minimal ~64–128 MiB UMA floor for PSP/SMU/VCN firmware & base scanout reservation while routing 95%+ of userland GPU allocations directly into 48-bit GPUVM shared system RAM (`SysMemory` / GTT) with residency `pageIn` exemption—breaking the 512 MiB BIOS UMA ceiling.
4. **4-Layer Deep Native iGPU Semantics** — exposes `Bus: Built-In` / dynamic VRAM reporting in System Information (`SPDisplaysReporter`), `MTLDevice.isLowPower = YES` + `BuiltIn` + dynamic working-set size in Metal, and automatic `AppleGVA` Board-ID/router adaptation so productivity apps (FCP, Compressor, Premiere, DaVinci, HandBrake, OBS, QuickLook, Safari) treat 610M as a native macOS integrated GPU—without ever spoofing `vendor-id = 0x8086`.
5. **Unified 3-Mode Operation (Headed + Dual-Headless)**:
   - **Mode 1 (`headless`, EFI-only capable)**: Co-GPU displayless co-processor alongside **NullMoth NVIDIA RTX** (supplying native Apple-signed `AppleGVA`, native GL/CL/Metal fallback, and `isLowPower` app offload via `nvmtl-gpu-policy.txt`) or **Garnet RX 9060 XT** (native Apple Metal/GL/CL fallback + opt-in native `AMDRadeonVADriver2` via `gapugva=prefer`).
   - **Mode 2 (`vfb`, AuxKC)**: Pre-login Metal 3 Virtual Display without an HDMI dummy plug—turning any dGPU-free or `-garnetoff` AM5 Ryzen machine into an unattended headless Mac mini / VNC / Parsec / Sunshine+Moonlight remote workstation.
   - **Mode 3 (`display`, AuxKC, Phase 1B)**: Native physical DCN 3.1.5/3.1.6 display output (desktop HDMI/DP + hybrid laptop eDP with PWM backlight & Night Shift hardware gamma) with zero `IONDRVSupport` dependency.

---

## 2. Complete Decision Ledger (`[User Decision]` vs `[Agent Call]`)

| ID | Decision | Origin |
|---|---|---|
| **D1** | **Route A+ Architecture:** MIT Lilu plugin (`GarnetAPU.kext`) hooking Apple's `AMDRadeonX6000*` / `HWLibs` / `AMDRadeonVADriver2` + unified custom MIT display kext (`AMDGarnetAPUFramebuffer.kext`, zero `IONDRVSupport` dependency). | `[User Decision]` |
| **D2** | **Unified Scope (Headed + Dual-Headless):** Support Mode 1 (co-GPU displayless), Mode 2 (monitorless virtual display), and Mode 3 (physical DCN 3.1.5/3.1.6 display). | `[User Decision]` |
| **D3** | **Phased Delivery:** **Phase 0** live probe & X6000/SPDisplaysReporter RE → **Phase 1A** kernel + EFI-only Mode 1 & AuxKC Mode 2 + native Metal 3/GL/CL/MPS + native `AMDRadeonVADriver2` (H.264/HEVC) + 4-layer iGPU identity + Shared-RAM-Primary GTT-First + Garnet & NullMoth coexistence → **Phase 1B** Mode 3 physical display → **Phase 2** SIP-clean AV1/VP9 `MediaExtension`, DSC 1.2a / HDMI 2.1 FRL / HDAU audio, S3/GFXOFF, macOS 15 Sequoia backport, Mendocino live QA. | `[User Decision]` |
| **D4** | **Target Hardware:** Primary live validation on AM5 `GC 10.3.6` (`1002:164E` Raphael / Dragon Range, `1002:13C0` Granite Ridge / Fire Range); table-ready support for Mendocino `GC 10.3.7` (`1002:1506`). Data-driven ASIC table so Rembrandt (`1002:1681`/`164D`) is not hardcoded out. | `[User Decision]` + `[Agent Call]` |
| **D5** | **Standalone Repository & Identity:** New standalone **MIT** repo `GarnetAPU`, EFI plugin `GarnetAPU.kext` (`org.garnetapu.GarnetAPU`) + AuxKC display kext `AMDGarnetAPUFramebuffer.kext` (`org.garnetapu.AMDGarnetAPUFramebuffer`). | `[User Decision]` |
| **D6** | **Target OS Scope (macOS 26.x Tahoe Primary):** Focus 100% on **macOS 26.x Tahoe** for Phase 0, Phase 1A, and Phase 1B live verification. Defer **macOS 15 Sequoia** support and dual-boot verification to Phase 2+ (keep dynamic symbol/pattern resolution clean so Sequoia can plug in later without refactoring). | `[User Decision]` |
| **D7** | **First-Class Multi-GPU Coexistence:** Coexist cleanly with **Garnet (`RX 9060 XT`)**, **NullMoth (`NVIDIA RTX`)**, and (with documented UMD caveat) Apple-native AMD dGPUs. | `[User Decision]` |
| **D8** | **4-Layer Deep Native iGPU Masquerade:** Expose System Information `Bus: Built-In` (+ extended/dynamic VRAM budget; literal `"VRAM (Dynamic, Max)"` string best-effort only via pure IORegistry—never binary-patching `SPDisplaysReporter`), Metal `isLowPower=YES` + `BuiltIn` + dynamic `recommendedMaxWorkingSetSize` (`hasUnifiedMemory=YES` strictly Phase 0 experimental/opt-in due to `_cs_validate_page` discrete-texture validation risk), and automatic `AppleGVA` routing (`unfairgva`/`FeatureUnlock`-style). **Never** spoof PCI `vendor-id = 0x8086` or Intel `IOVARendererID`. | `[User Decision]` + `[Agent Call]` (feasibility tightening) |
| **D9** | **Shared-RAM-Primary Memory Architecture (Dual-Mechanism Phase 0 Selection):** Keep only minimal ~64–128 MiB UMA floor for PSP/SMU/VCN firmware, page tables, & base scanout reservation; route bulk userland GPU memory into system RAM via **Phase 0 selection between Mechanism A (`AMDAccelSysMemory` GTT-resident execution with `makeResident`/`pageIn` exemption) and Mechanism B (Lazy System-RAM-Backed Invisible Upper VRAM `512 MiB .. 4 GiB+` translated via VMID 0 + VMID 1–15 `PTE_SYSTEM \| PTE_SNOOPED` hooks)**—backed by Tier-1 `vtrim` + dual-region safety net. | `[User Decision]` + `[Agent Call]` (Mechanism B upgrade) |
| **D10** | **Phase 1B Mode 3 Scope & Multi-Head Hierarchy:** Build multi-head-ready parent controller (`AMDGarnetAPUDisplayController`) + per-head child `AMDGarnetAPUFramebuffer` nubs from Phase 1A. Phase 1B focuses on single/dual-head GOP-inherited link + HUBP/DPP hardware scaling + basic DMUB/AtomBIOS re-timing + uncompressed DP 1.4 / HDMI 2.0 TMDS & eDP up to 120 Hz + eDP PWM backlight & HW gamma. Defer 240 Hz DSC 1.2a, HDMI 2.1 FRL, unlit-port cold link training, and HDMI/DP digital audio (`HDAU`) to Phase 2. | `[User Decision]` |
| **D11** | **Phase 1A Raphael `VCN 3.1.2` Encode Go/No-Go Policy:** Target both H.264/HEVC decode AND encode in Phase 1A; if encode hits an unresolved `VCN0EncLLQ` freeze on `SMU 13.0.5`, decouple cleanly (exit Phase 1A with decode + HEIC passing and encode gated off via `gapuvcnenc=0` default while encode iterates in parallel, never blocking Phase 1B). | `[User Decision]` |
| **D12** | **Shared AM5 Bench Isolation & Mode 2 Staging:** Reuse the existing test bench ESP with strictly independent `GarnetAPU` backup/state paths (`/Users/Shared/GarnetAPUTest/`, `config.plist.garnetapu-pre`, never touching `<garnet-test-root>` or Garnet's `active-backup` / `<garnet-pre-backup-plist>`). Stage Mode 2 verification on the shared bench via `-garnetoff`. | `[User Decision]` |
| **D13** | **Runtime ACPI `VFCT` Extraction:** Read VBIOS directly from `AppleACPIPlatformExpert` (`ACPI Tables -> VFCT`) in kernel and augment in memory at boot, with optional `ATY,bin_image` property override if a board omits `VFCT`. | `[Agent Call]` |
| **D14** | **Firmware Packaging & MIT Hygiene:** Never commit proprietary AMD microcode, Apple binaries, GPL-2.0, or PolyForm-NC code to git. Fetch exact `linux-firmware` files at build time verified against a SHA-256 lockfile, embed verbatim as opaque bytes sliced at runtime, and bundle verbatim `LICENSE.amdgpu` in `Contents/Resources/`. | `[Agent Call]` |
| **D15** | **EFI-Only Mode 1 & Stock AMFI Support:** `GarnetAPU.kext` itself owns Mode 1 detection, `isHeadless = YES`, and dangling UEFI GOP quiescing—so Mode 1 runs strictly **EFI-only** (zero AuxKC, zero `/Library/Extensions`, zero SysKC↔AuxKC race). AuxKC `AMDGarnetAPUFramebuffer.kext` is needed only for Mode 2/3 (accepting `CSR_ALLOW_UNTRUSTED_KEXTS`). Standalone (non-NullMoth) setups preserve **stock AMFI ON** via signature-preserving `_cs_validate_page` (while remaining 100% compatible with `amfi=0x80 + AMFIPass` alongside NullMoth). | `[Agent Call]` |
| **D16** | **Deterministic `gapumode=auto` & `gapugva=auto\|prefer\|off` Arbitration:** `gapumode=auto` keys off active/enabled companion display drivers (honoring `-garnetoff` and `-nvoff`, never raw PCI `class 0x03`, so `-garnetoff` cleanly enters Mode 2 `vfb`). `gapugva=auto` suppresses 610M `IOGVA*` only when an active RDNA 4 Garnet GPU (`7550/7551/7590`, neither `-garnetoff` nor `garnet-gva=0`) is present; `gapugva=prefer` unconditionally publishes 610M `AMDRadeonVADriver2` (alongside Garnet, pair with Garnet's `garnet-gva=0` / `GARNET_NO_VT=1` without modifying `Garnet.kext`). | `[Agent Call]` |
| **D17** | **Phase 2 `MediaExtension` Forward-Compatibility:** Phase 1A `src/plugin/vcn.*` serializes VCN ring/MMHUB/SMU coordination behind a dedicated `IOLock`; Phase 2 adds a minimal host `GarnetAPU.app` embedding `GarnetAPUVideoDecoder.appex` (`pluginkit` registration, transport finalized in Phase 2 entry probe). | `[Agent Call]` |
| **D18** | **Non-Interactive 60-Second Boot Watchdog & Emulated-NVRAM Fallback:** Clears strictly on **non-interactive system health** (`LaunchDaemon` verifying `WindowServer` + GPU alive at 60 s uptime, no interactive login required). Uses hardware `IODTNVRAM` when `WriteFlash=true` is verified in Phase 0, with automatic Data-volume pending-boot sentinel fallback (`/Library/Application Support/GarnetAPU/boot-pending`) on emulated-NVRAM boards + OpenCore `-gapuoff` rescue entry. | `[Agent Call]` |

---

## 3. Goals, Non-Goals & Anti-Goals

### Goals
- **MIT 2-kext suite** (`GarnetAPU.kext` in EFI + optional/unified `AMDGarnetAPUFramebuffer.kext` in AuxKC) targeting Radeon 610M (`1002:164E`, `1002:13C0`, `1002:1506`) on x86_64 **macOS 26.x Tahoe** (with dynamic resolver architecture keeping macOS 15 Sequoia backport clean for Phase 2+).
- **Zero-touch installation UX**: automatic ACPI `VFCT` VBIOS extraction, strict per-device 610M PCI binding, dynamic cross-OS symbol/pattern resolution, explicit HWLibs↔Accelerator synchronization (zero timing races), EFI-only Mode 1 option, and non-interactive 60-second boot watchdog.
- **Full native Apple graphics & compute**: Metal 3, OpenGL, OpenCL, MPS, CoreImage, Ray Tracing with `pipeBankXor = 0` tiling across Metal, GL, and VA UMDs under stock AMFI.
- **Native Apple-signed H.264 & HEVC (8/10-bit) decode + encode + HEIC**: via `AMDRadeonVADriver2` (`VCN 3.1.2` / `3.1.1`) with SMU `vcnboost`, MMHUB 2.3/2.4 remap, fail-closed codec suppression, and decoupled encode exit policy (D11).
- **Shared-RAM-Primary / GTT-First memory architecture (D9)**: break the 512 MiB UMA bottleneck by running userland working sets directly from 48-bit GPUVM `SysMemory` (GTT) with residency `pageIn` exemption, backed by `vtrim` + dual-region safety net.
- **4-layer deep native iGPU masquerade (D8)**: `Bus: Built-In` + dynamic VRAM reporting in System Information, `isLowPower=YES` + `BuiltIn` + dynamic `recommendedMaxWorkingSetSize` in Metal, and automatic `AppleGVA` routing.
- **Unified multi-head-ready 3-mode display/headless operation (D2, D10)**: EFI-only Mode 1 co-GPU headless, AuxKC Mode 2 pre-login Metal 3 Virtual Display (`1080p`/`1440p`/`4K` HiDPI @ `60`/`120 Hz`, zero DCN writes), and Phase 1B Mode 3 physical DCN 3.1.5/3.1.6 display (GOP-inherited link + HUBP/DPP scaling + uncompressed DP 1.4 / HDMI 2.0 / eDP 120 Hz + eDP PWM backlight + Night Shift gamma).
- **Zero-conflict coexistence** with Garnet (`RX 9060 XT`) and NullMoth (`NVIDIA RTX`).

### Non-Goals
- **FairPlay 2.x/3.x/4.x DRM** (Safari 4K Netflix / Apple TV+ hardware decryption): impossible in headless mode (no HDCP sink) and blocked by `PSP 13.0.5` RSA TA verification rejecting Navi 23 (`PSP 11.0.12`) TAs.
- **RDNA 3 / 3.5 iGPUs (`780M`/`760M`/`890M`)**: `AMDRadeonX6000*` stops at RDNA 2 (`gfx10.3`).
- **Native Vulkan 1.4 or Metal 4**: capped at Apple's x86_64 Metal 3 + MoltenVK.
- **Phase 1B advanced display features (deferred to Phase 2)**: 240 Hz DSC 1.2a, HDMI 2.1 FRL, unlit-port cold link training, USB-C DP Alt Mode PHY bring-up, and HDMI/DP digital audio (`HDAU`).
- **Apple Silicon / T2-only features**: iPhone Mirroring, Apple Intelligence, hardware ProRes engine, Apple `gmux` hardware Automatic Graphics Switching UI.
- **SSV unsealing for AV1/VP9 in Phase 1**: Phase 1 stays strictly SSV-clean; AV1/VP9 is deferred to Phase 2 SIP-clean `MediaExtension`.

### Anti-Goals
- Never copy GPL-2.0 or PolyForm-NC source code into `GarnetAPU`.
- Never ship single-build hardcoded RVA tables that silently corrupt memory on point updates; fail closed with diagnostics on any signature mismatch.
- Never globally filter AMD GPUs by `vendor-id == 0x1002` alone or globally decline `AMDRadeonX6000Framebuffer`.
- Never spoof PCI `vendor-id = 0x8086` or Intel `IOVARendererID`.
- Never modify `Garnet.kext`, `/Library/NullMoth`, `NVMTLDriver.bundle`, `<garnet-test-root>`, Garnet's `active-backup`, or `<garnet-pre-backup-plist>`.

---

## 4. Target Silicon & Hardware Truth Table

| ASIC Profile | PCI IDs | GC / GFX | PSP | SMU & Mailbox | SDMA | VCN & `smu_if` | DCN | MMHUB / GFXHUB / NBIO / IH | Geometry (`GB_ADDR_CONFIG`) |
|---|---|---|---|---|---|---|---|---|---|
| **Raphael / Dragon Range** (Primary AM5 / HX) | `1002:164E` | `10.3.6` (`gfx1036`) | `13.0.5` (`psp_13_0_5_{toc,ta}`) | `13.0.5` (`C2PMSG_2/33/34` via SMN `PCIE_INDEX2/DATA2`) | `5.2.6` (1 inst) | `3.1.2` (`vcn_3_1_2.bin`, `smu_if=2`) | `3.1.5` (`dcn_3_1_5_dmcub`) | `MMHUB 2.4.x` (`mmhub_v2_3` map), `GFXHUB 2.1`, `NBIO 7.7.0` (desktop) / `7.3.0` (mobile), `IH 5.2` | `1 SE / 1 SA / 1 WGP (2 CU, 128 SP) / 1 RB / 2 TCC`, `0x42`, `DMA 44-bit` |
| **Granite Ridge / Fire Range** (Primary AM5 / HX) | `1002:13C0` | `10.3.6` (`gfx1036`) | `13.0.5` | `13.0.5` | `5.2.6` (1 inst) | `3.1.2` (`smu_if=2`) | `3.1.5` | Same as Raphael (`NBIO 7.7.0` / `7.3.0`) | Same (`0x42`, `DMA 44-bit`) |
| **Mendocino** (Table-ready Phase 2 live QA) | `1002:1506` | `10.3.7` (`gfx1036`) | `13.0.8` (`psp_13_0_8_{toc,ta}`) | `13.0.8` (`yellow_carp_ppt`, `C2PMSG_66/90/82`) | `5.2.7` (1 inst) | `3.1.1` (`yellow_carp_vcn.bin`, `smu_if=1`) | `3.1.6` (`dcn_3_1_6_dmcub`) | `MMHUB 2.4.x` (`mmhub_v2_3`), `GFXHUB 2.1`, `NBIO 7.5.1`, `IH 5.2`, TMZ default ON | Same (`0x42`, `DMA 44-bit`) |

*Hardware invariants verified in primary sources:*
- **No IMU, no MES, no OS-loaded PSP SOS or SMU FW** (BIOS boots PSP TOS + SMU before OS handoff).
- **Bare-metal IH coherency**: APU IH writeback can bypass CPU cache (`IH_RB_WPTR` stale -> IRQ storm); IH reader MUST read MMIO `IH_RB_WPTR` and `clflush` IH ring cache lines.
- **UMA physical address offset**: APU VRAM sits at system physical offset `GCMC_VM_FB_OFFSET << 24`; every VRAM PDE/PTE and page-table base must add `vram_base_offset`.
- **48-bit per-process GPUVM vs 1 GiB global GART**: Per-process 4-level 48-bit GPUVM maps arbitrary non-contiguous DDR5 system pages (`PTE_SYSTEM | PTE_SNOOPED`, `DMA_BIT_MASK(44)` = 16 TiB), bypassing the 1 GiB legacy global GART aperture.
- **Dangling UEFI GOP**: If BIOS lit UEFI GOP on 610M before Mode 1 handoff, OPTC/HUBP still scans UMA offset 0; `GarnetAPU.kext` MUST cleanly quiesce dangling OPTC/HUBP or reserve `vbios_fb_size` before acceleration starts.

---

## 5. System Architecture

### 5.1 Two-Kext Component Split & Multi-Head IOKit Hierarchy

```mermaid
flowchart TD
  OC["OpenCore EFI/OC/Kexts"] --> Lilu["Lilu.kext"]
  Lilu --> GAPU["GarnetAPU.kext (MIT, EFI)<br/>PCI binder · ACPI VFCT · HWLibs sync · Mode 1 owner<br/>PSP13/SMU13/GC/SDMA/IH/VCN · Shared-RAM GTT + vtrim · iGPU/UMD"]

  GAPU -->|binds ONLY 164E/13C0/1506| X6000["Apple AMDRadeonX6000* + HWServices + HWLibs<br/>(Navi 23 template, APU IPs & FW swapped)"]
  GAPU -.->|declines ONLY on 610M| X6FB["Apple AMDRadeonX6000Framebuffer (bypassed)"]
  GAPU -->|Mode 1 EFI-only| M1["isHeadless=YES, isLowPower=YES<br/>Dangling GOP quiesced, ZERO AuxKC needed"]
  GAPU -->|"_cs_validate_page (stock AMFI safe)"| UMD["AMDRadeonX6000MTLDriver / GLDriver / AMDRadeonVADriver2<br/>pipeBankXor=0 · isLowPower · dynamic WorkingSet · AppleGVA policy"]

  AuxKC["/Library/Extensions AuxKC (Mode 2 & 3)<br/>ZERO IONDRVSupport dep"] --> CTRL["AMDGarnetAPUDisplayController (MIT)<br/>matches IOPCIDevice (GarnetAPUOwner=true)"]
  CTRL --> H0["AMDGarnetAPUFramebuffer [Head 0]<br/>(subclasses IOGraphicsFamily::IOFramebuffer)"]
  CTRL -.->|Phase 1B dual-head| H1["AMDGarnetAPUFramebuffer [Head 1]"]
  X6000 <-->|"Per-head ATY,fb_offset / ATY,fb_size + 'amtr' atomic flip"| H0

  H0 -->|Mode 2: vfb| M2["Synthetic EDID + HiDPI 60/120Hz + timer VBL<br/>Zero DCN writes -> Pre-login Metal 3 WindowServer"]
  H0 -->|Mode 3: display, Ph1B| M3["DCN 3.1.5/3.1.6 GOP-link + HUBP/DPP flip + VBL IRQ<br/>DP 1.4 / HDMI 2.0 / eDP 120Hz + PWM Backlight + HW Gamma"]

  UMD --> Apps["WindowServer · FCP · Premiere · DaVinci · Safari · QuickLook · Sunshine"]
```

### 5.2 `GarnetAPU.kext` (OpenCore EFI Lilu Plugin)

1. **Strict Per-Instance Multi-GPU Ownership (`src/plugin/pci_owner.*`)**:
   - Registers early `IOPCIDevice` publish observer + PCI config/property hooks **before** any Apple AMD kext matches.
   - Matches ONLY real unspoofed `vendor-id == 0x1002` and `device-id ∈ {0x164E, 0x13C0, 0x1506}`.
   - Records `GapuDeviceRecord { IOPCIDevice *pci; uint32_t bdf; uint16_t realDevId; uint8_t realRevId; const GapuAsicProfile *profile; IOMemoryDescriptor *bar0; IOMemoryDescriptor *bar5; void *hwCtx; void *accelCtx; GapuMode resolvedMode; }`.
   - Injects Navi 23 matching properties (`device-id = 0x73FF`, `compatible = "pci1002,73ff"`, `revision-id = 0xC7` when hardware rev absent from Navi 23 TTL table, `LoadAccelerator = true`, `LoadHWServices = true`, `AAPL,iokit-ignore-ndrv = 1`, `built-in = <00>`, `AAPL,slot-name = "Built In"`, `GarnetAPUOwner = true`, `model = "AMD Radeon 610M"`) strictly onto `GapuDeviceRecord::pci`.
   - **Invariant:** Every hook in `HWLibs`, `AMDRadeonX6000`, `AMDRadeonX6000Framebuffer`, `SMU`, `PSP`, `MMIO`, and `VCN` verifies `isOwnedDevice(...)` before altering behavior; non-610M GPUs (Garnet `1002:7590`, NullMoth `0x10DE:*`, Apple-native RX 6000) execute unmodified original code.

2. **EFI-Only Mode 1 Ownership & Mode Resolution (`src/plugin/mode_policy.*`)**:
   - `GarnetAPU.kext` resolves `gapumode=auto|headless|vfb|display` **before** `AMDRadeonX6000` attaches, eliminating any SysKC↔AuxKC startup race (D15, D16):
     - If `gapumode=headless` OR `AMDGarnetAPUFramebuffer.kext` is not installed/linked in AuxKC → **Mode 1 (`headless`)**: `GarnetAPU.kext` itself sets `isHeadless = YES`, quiesces any dangling UEFI GOP OPTC/HUBP pipe (or reserves `vbios_fb_size`), and publishes `GarnetAPUMode = "headless"` so AuxKC FB (if present) stays inert.
     - If `gapumode=vfb` → **Mode 2 (`vfb`)**: publishes `GarnetAPUMode = "vfb"` immediately (zero wait on companion dGPU settle timers).
     - If `gapumode=display` → **Mode 3 (`display`)**: publishes `GarnetAPUMode = "display"` (Phase 1B+; fails closed to `vfb`/`headless` if zero physical sinks detected).
     - If `gapumode=auto` (with AuxKC FB present): in Phase 1B+, checks live physical sink HPD / active 610M GOP → Mode 3 (`display`); else checks whether an active non-610M display driver is configured and **not disabled** (e.g., Garnet PCI `7550/7551/7590` without `-garnetoff`, NullMoth `0x10DE:*` without `-nvoff`, or native Apple GPU) → Mode 1 (`headless`); otherwise (standalone 610M or `-garnetoff` / `-nvoff`) → Mode 2 (`vfb`).

3. **Automatic Runtime ACPI `VFCT` VBIOS Extraction (`src/plugin/vbios_vfct.*`)**:
   - Reads `IOService:/AppleACPIPlatformExpert` → `"ACPI Tables"` → `"VFCT"` (`OSData`).
   - Validates `"VFCT"` header, checksum, and `GOP_VBIOS_CONTENT` image matching 610M; augments ATOM VBIOS in memory (VRAM carve-out size from `GCMC_VM_FB_LOCATION` / `CONFIG_MEMSIZE`, memory bus width, Navi-expected ATOM master table entries) and attaches `ATY,bin_image` to `GapuDeviceRecord::pci`.
   - Preserves any explicit OpenCore `DeviceProperties` `ATY,bin_image` override; fails closed with diagnostic log if neither exists.

4. **Dynamic Cross-OS Symbol/Pattern Resolver & Explicit HWLibs Sync (`src/plugin/resolver.*`)**:
   - Resolves Apple symbols by exported name first, with bounded prologue/instruction-signature checks across **macOS 26.x Tahoe** builds (extensible to macOS 15.8.x in Phase 2+); any mismatch disables only the affected optional subsystem or fails closed cleanly.
   - **Zero boot race:** Gates `AMDRadeonX6000` accelerator's `createHWInterface` on a bounded condition variable (up to 2 s) until `processHWLibs` completes all `HWLibs` route installations—eliminating `Radeonized`'s ~3 ms race without binary ballast.

5. **APU IP Bring-up Hooks (`src/plugin/hw_ip/`, `src/plugin/fw_blobs.*`)**:
   - **IP Discovery & Caps:** Normalizes `IpiGetDiscoveryInfo` / `ttlSetDeviceCapabilityEntry` (`GC 10.3.6/7 -> 10.3.4`, `PSP 13.0.5/8 -> 11.0.11`, `SDMA 5.2.6/7 -> 5.2.3`) preserving real MMIO bases; skips `gc_10_3_1_initialize_utcl2_bypass_groups` on `GC 10.3.6`.
   - **Firmware Blob Substitution:** Runtime-sliced verbatim `linux-firmware` blobs (`gc_10_3_6_{ce,pfp,me,mec,mec2,rlc}`, `psp_13_0_5_{toc,ta}`, `sdma_5_2_6`, `vcn_3_1_2`, `dcn_3_1_5_dmcub`, plus Mendocino equivalents).
   - **PSP 13.0.x & SMU 13.0.x:** MIT mailbox drivers (`DisallowGfxOff`, `PowerUpVcn`/`PowerDownVcn`, `PowerUpJpeg`/`PowerDownJpeg`, `SetHardMinVcn`, APU TOC/TA load skipping dGPU SOS reload), serialized by dedicated `IOLock`.
   - **Golden Registers & UMA Offset:** Applies `GB_ADDR_CONFIG = 0x42`, `GL2C_ADDR_MATCH_MASK = 0xfffffff3`, `SDMA0_GB_ADDR_CONFIG` post-BGM/VM init and inside GPU reset/resume hooks; enables `vram_base_offset = GCMC_VM_FB_OFFSET << 24` in HWLibs VM init and `AMDRadeonX6000` PDE/PTE writers.
   - **IH & SDMA:** Reads MMIO `IH_RB_WPTR` + `clflush` on IH ring entries; remaps `AMDHardware::getHWChannel(engine=2)` → `engine=1` (single SDMA instance).
   - **Selective Framebuffer Bypass:** Declines `AMDRadeonX6000_AmdGpuWrangler` / `AmdRadeonFramebuffer::start` strictly when provider matches `GapuDeviceRecord::pci`.

6. **Native `AMDRadeonVADriver2` VCN 3.1.x Media Engine (`src/plugin/vcn.*`)**:
   - All VCN ring, MMHUB, and SMU power/clock operations serialize through a dedicated **`vcnLock` (`IOLock`)** (forward-compatible with Phase 2 `MediaExtension` transport, D17).
   - Supplies `vcn_3_1_2.bin` (`yellow_carp_vcn.bin` on Mendocino) via `AmdTtlServices::getFirmware("ativvaxy_vcn3_1.dat")`.
   - Remaps MMHUB 2.0 register tables to MMHUB 2.3/2.4 in both `HWLibs` and `AMDRadeonX6000_AMDMMHub_2_*::fillVMRegisters`.
   - Sets `MMMC_VM_MX_L1_TLB_CNTL.ENABLE_ADVANCED_DRIVER_MODEL = 1`.
   - Hooks `_Phw_SwSmu_PowerGateVcn` (guarding early double-gating) and implements `vcnboost` (`SetHardMinVcn` during active decode/encode, release after 3 s idle; `sysctl debug.gapu_vcnboost=0|1|2`).
   - Adds optional 1 ms `stampPoll` on `AMDAccelEventMachine::waitForStamp` (kill-switch `-gapunostamppoll`).
   - **Independent encode gate (`gapuvcnenc=1|0`) & fail-closed suppression:** Supports gating encode independently from decode (D11); if VCN fails initialization or `-gapunovcn` is set, suppresses all `IOGVA*` hardware codec advertisement to prevent 2 s GPU-reset / WindowServer watchdog loops.

7. **Shared-RAM-Primary Memory Subsystem (`src/plugin/uma_mem.*`, D9)**:
   - **Design Principle:** Treat the BIOS UMA carve-out (even at 512 MiB default) strictly as a **minimal hardware floor (~64–128 MiB)** for PSP TOC/TMR, SMU 13.0.5 tables, VCN FW metadata, GPUVM page-table roots, and Apple's mandatory non-zero `ATY,fb_offset` scanout base—while backing bulk userland GPU memory dynamically from DDR5 shared system RAM (`PTE_SYSTEM | PTE_SNOOPED`, `DMA_BIT_MASK(44)` = 16 TiB).
   - **Two Candidate Mechanisms Evaluated in Phase 0 (Ship the Cleaner Winner in Phase 1A):**
     - **Mechanism B (Preferred Low-Risk Candidate — Lazy System-RAM-Backed Invisible Upper VRAM):** Exploits the fact that Apple's `AMDRadeonX6000` already natively splits discrete VRAM into *"CPU-visible BAR0 lower VRAM"* (`0 .. 512 MiB` = real BIOS UMA) and *"GPU-only invisible upper VRAM"* (`512 MiB .. 4 GiB+`, zero CPU BAR0 dereferences). When `AMDHWMemory` allocates a block at `offset >= 512 MiB`, `GarnetAPU` lazily wires ordinary macOS system RAM pages (`IOBufferMemoryDescriptor`, `< 16 TiB`) and frees them back to macOS on deallocation/`vtrim`. Both the **process VMID 1–15 PTE hook** (already installed for `vram_base_offset`) and an **extended VMID 0 page table** (`GCMC_VM_CONTEXT0_PAGE_TABLE_{START,END}_ADDR` covering the virtual upper range for kernel SDMA paging copies) translate `offset >= 512 MiB` to the lazily-wired system RAM physical pages with `PTE_SYSTEM | PTE_SNOOPED`. **Advantage:** zero `AMDAccelVidMemory` vs `AMDAccelSysMemory` C++ class mismatch and zero `makeResident`/`pageIn` thrashing!
     - **Mechanism A (`AMDAccelSysMemory` GTT-Resident Execution):** Hooks `AMDRadeonX6000_AMDAccelResource` / `AMDHWMemory` allocation domain → `SysMemory` + hooks `makeResident` / `pageIn` residency policy so redirected resources execute directly from coherent DDR5 `SysMemory` without SDMA paging back to UMA. **Advantage:** arbitrary per-process memory without VMID 0 table sizing; **Risk:** higher closed-source C++ class invariant surface inside `IOAcceleratorFamily2` / `AMDRadeonX6000`.
     - Both mechanisms require a Phase 0 **SNOOPED DCC / tiling audit** to disable discrete-VRAM-only compression bits on system-RAM-backed textures if artifacts appear.
   - **Fallback Safety Net (Tier-1, always compiled in; `-gapunogtt` kill-switch):**
     - `vtrim` background kernel thread invoking Apple's non-waiting orphan-cache reclamation (`testAllEvent` + `pruneOrphanedMappings`) under Apple's lock order (reserve `gapuvtrim=<MB>`, max 128 MiB/hold; kill-switch `-gapunovtrim`), plus lower-region dual-split fallback retry on `AMDHWMemory::allocateLargeBlocks`/`allocateNonContiguous`.

8. **4-Layer Deep Native iGPU Masquerade & UMD Patching (`src/plugin/umd_patch.*`, `src/plugin/igpu_identity.*`, D8)**:
   - **Stock-AMFI-safe `_cs_validate_page` / `_cs_validate_range`** using instruction-pattern matching + minimal same-page in-place patches (or verified code-cave jumps) across macOS 26.x `dyld_shared_cache` builds:
     1. Zeroes `Gfx10Lib::HwlComputePipeBankXor` in `AMDRadeonX6000MTLDriver`, `AMDRadeonX6000GLDriver`, and `AMDRadeonVADriver2` (kill-switch `-gapunoumd`).
     2. **Metal iGPU semantics (`AMDRadeonX6000MTLDriver` + `IOAccelerator`):** Exposes `MTLDevice.isLowPower = YES` (kernel config or 3-byte in-place patch), `MTLDevice.location = MTLDeviceLocationBuiltIn`, mode-accurate `isHeadless`, and **kernel-reported dynamic shared-RAM `recommendedMaxWorkingSetSize`** (e.g., 2–8 GiB matching our Shared-RAM budget, so Premiere/DaVinci/FCP/Blender never reject 610M for `< 2 GiB VRAM`). **`hasUnifiedMemory = YES` + `MTLStorageModeShared` textures is explicitly Phase 0 experimental/opt-in only** (only enabled if Phase 0 proves `newTextureWithDescriptor:` validation does not require fragile multi-branch binary surgery).
   - **System Information (`SPDisplaysReporter.spreporter`):** Publishes `built-in = <00>`, `AAPL,slot-name = "Built In"`, and Phase-0-verified pure-IORegistry keys for `Bus: Built-In` (`spdisplays_builtin`) and accurate VRAM reporting. Literal `"VRAM (Dynamic, Max)"` (`spdisplays_vram_shared`) is best-effort via pure IORegistry only—never binary-patching `SPDisplaysReporter` or spoofing global `vendor-id = 0x8086`.
   - **Automatic `AppleGVA` Routing (`gapugva=auto|prefer|off`, D16):**
     - Integrates `unfairgva` / `FeatureUnlock`-style `AppleGVA` Board-ID/router adaptation so `iMac19,x` / `iMac20,x` / `MacBookPro16,x` SMBIOSes route VideoToolbox / QuickLook / Safari / AirPlay (and Sidecar pending Phase 0 verification) onto `AMDRadeonVADriver2` automatically without manual `defaults write` hacks or SMBIOS swaps.
     - `auto`: suppresses 610M `IOGVA*` only when an active RDNA 4 Garnet GPU (`7550/7551/7590`, neither `-garnetoff` nor `garnet-gva=0`) is present; otherwise (standalone 610M, `-garnetoff`, or 610M + NullMoth) publishes full `AMDRadeonVADriver2` `IOGVA*`.
     - `prefer`: unconditionally publishes 610M `AMDRadeonVADriver2` `IOGVA*` (alongside Garnet, user pairs with Garnet's documented `garnet-gva=0` and optional `GARNET_NO_VT=1` without editing `Garnet.kext`).

---

### 5.3 `AMDGarnetAPUFramebuffer.kext` (Multi-Head-Ready Unified Display Driver, AuxKC)

Installed in `/Library/Extensions/AMDGarnetAPUFramebuffer.kext` and linked into AuxKC (only required for Mode 2 & Mode 3; omitted in EFI-only Mode 1 installs).
- **Zero `IONDRVSupport` dependency:** Subclasses `IOService` / `IOFramebuffer` directly from `com.apple.iokit.IOGraphicsFamily` → 100% immune to NullMoth's `Kernel > Block: com.apple.iokit.IONDRVSupport`.
- **Multi-Head-Ready IOKit Hierarchy + `IONDRVFramebuffer` Displacement + Minimal AGDC (D10):**
  - **`AMDGarnetAPUDisplayController`** matches `IOPCIDevice` using **`IOMatchCategory = IOFramebuffer`**, **`IOProbeScore = 30000`**, and `IOPropertyMatch = { "GarnetAPUOwner": true }` (paired with `AAPL,iokit-ignore-ndrv = <01000000>` and selective decline of `AMDRadeonX6000_AmdGpuWrangler` at `60000` on 610M only). Using **`IOMatchCategory = IOFramebuffer`** is mandatory so `AMDGarnetAPUDisplayController` cleanly **displaces `IONDRVFramebuffer` (`20000`)** on non-NullMoth systems—preventing `CoreDisplay` from ORing `0x01` (unknown vendor) and shutting the `IOPresentment` gate!
  - `AMDGarnetAPUDisplayController` hosts a **minimal AGDC (`AppleGraphicsDeviceControl`) responder** (matching `Radeonized`'s `rbgpu_agdc` requirement when bypassing `AMDRadeonX6000Framebuffer`, exact selectors verified in Phase 0) and spawns **1 child head nub (`AMDGarnetAPUDisplayHead`, Head 0) in Mode 2**, or **1–2 child head nubs (Head 0..N) in Phase 1B Mode 3**.
  - **`AMDGarnetAPUFramebuffer`** (class name contains `"AMD"` so `CoreDisplay::GetGPUVendorForFramebufferService` returns `0x04` and activates hardware `IOPresentment` with zero CoreDisplay patches!) attaches to each active `AMDGarnetAPUDisplayHead` nub. *(Phase 0 verifies that `AMDRadeonX6000_AMDHWDisplay` resolves `IOPCIDevice` across the 2-hop Controller → Head → Framebuffer hierarchy cleanly; if 1-hop is ever required for Head 0, fallback is documented cleanly before Phase 1A code freeze.)*
- **Per-Head `AMDRadeonX6000` Handshake:**
  - Publishes 8-byte `OSData` **`ATY,fb_offset`** (strictly non-zero, aligned inside the minimal UMA base reservation) and **`ATY,fb_size`**, plus `IOFBGammaWidth`/`Count`/`HeaderSize`, `VRAM,totalMB` (or dynamic shared-VRAM keys from Phase 0 `SPDisplaysReporter` audit), and `model`.
  - Implements `getAttributeForConnection` / `setAttributeForConnection` for **`'amtr'`** (AMD atomic flip transaction) without allocating under the accelerator lock.
- **Mode Implementations:**
  - **Mode 1 (`headless`):** `AMDGarnetAPUDisplayController::start()` sees `GarnetAPUMode == "headless"` and returns `false` (zero heads spawned).
  - **Mode 2 (`vfb`, Phase 1A):** Spawns Head 0 with synthetic EDID, HiDPI + LoDPI timing ladder (`1920×1080`, `2560×1440`, `3840×2160` @ `60 Hz` / `120 Hz`), non-zero `ATY,fb_offset`/`ATY,fb_size`, `'amtr'` acknowledgment, and `thread_call` timer-paced VBL interrupts (**zero DCN MMIO writes**). Drives pre-login Metal 3 `WindowServer` for unattended VNC / Parsec / Sunshine+Moonlight without an HDMI dummy plug.
  - **Mode 3 (`display`, Phase 1B — scoped per D10):**
    - *Stage 1B.1:* GOP-inherited active pipe scanout + DCN 3.1.5/3.1.6 HUBP primary surface address flip on `'amtr'` (with pending-flip deferral to prevent tearing) + hardware VBL IRQ + hardware gamma LUT (Night Shift).
    - *Stage 1B.2:* Single/dual-head support over GOP-trained links + HUBP/DPP hardware scaling + AUX/DDC EDID parsing + basic DMUB/AtomBIOS CRTC re-timing for uncompressed DP 1.4 / HDMI 2.0 TMDS and laptop eDP up to 120 Hz + eDP PWM backlight (`AppleBacklightDisplay` slider & Fn hotkeys). *(240 Hz DSC 1.2a, HDMI 2.1 FRL, unlit-port cold link training, USB-C DP-alt PHY, and `HDAU` digital audio remain Phase 2.)*

---

## 6. Multi-GPU Coexistence Contracts

| Coexisting Driver | Contract & Verified Invariants | OpenCore / User Configuration |
|---|---|---|
| **Garnet (`RX 9060 XT`, `1002:7590`)** | • **Zero modifications to `Garnet.kext`** (`GarnetAPU` installs zero Seatbelt `_mac_file_check_mmap` hooks).<br>• Disjoint PCI binding (`164E/13C0/1506` vs `7590`) and disjoint `MetalPluginName` (`AMDRadeonX6000MTLDriver` vs `GarnetMetal`).<br>• EFI-only Mode 1 never touches `/Library/Extensions` or `AMDGarnetPrimaryFramebuffer`.<br>• `gapugva=auto` defers GVA to Garnet VCN 5.0 unless user selects `gapugva=prefer` + `garnet-gva=0` (and optional `GARNET_NO_VT=1`).<br>• With `-garnetoff`, `gapumode=auto` cleanly detects Garnet inactive and boots 610M into Mode 2 (`vfb`). | Place `Lilu.kext` → `GarnetAPU.kext` in OpenCore `EFI/OC/Kexts/`. Shared test bench uses independent backup path `/Users/Shared/GarnetAPUTest/` & `config.plist.garnetapu-pre`, never touching `<garnet-test-root>` or Garnet's `active-backup`. |
| **NullMoth (`NVIDIA RTX`, `0x10DE`)** | • Zero shared files/paths (`GarnetAPU` never writes `/Library/NullMoth` or `NVMTLDriver.bundle`; NullMoth install/upgrade/uninstall cannot break `GarnetAPU`).<br>• Zero `IONDRVSupport` dependency → survives NullMoth's mandatory `Kernel > Block: com.apple.iokit.IONDRVSupport`.<br>• Single processes see **both** GPUs in `MTLCopyAllDevices()`: 610M (`isLowPower=YES`, `BuiltIn`) + RTX (`isLowPower=NO`), directly powering NullMoth `/Library/GPUBundles/nvmtl-gpu-policy.txt` (`mode apple` / `igpu <App>`).<br>• 610M automatically supplies the native Apple-signed `AMDRadeonVADriver2` (`AppleGVA`) engine NullMoth lacks.<br>• Boot IRQ ordering: document stock NullMoth `nvrmsettle=5000` boot-arg if hybrid RTX + 610M shows boot IRQ race; Mode 3 is mutually exclusive with NullMoth's opt-in `nmhybrid=1` / `NMGopFB.kext`. | Standard NullMoth EFI (`Lilu` + `AMFIPass` + `amfi=0x80` + `SecureBootModel=Disabled` + `Block: IONDRVSupport`) works directly with `GarnetAPU.kext` after `Lilu.kext`. |
| **Apple-Native AMD dGPU (RX 5000/6000)** | • Kernel & FB hooks are strictly per-`GapuDeviceRecord::pci`.<br>• **Explicit Guard:** Because `_cs_validate_page` patches `HwlComputePipeBankXor = 0` in shared-cache UMD pages globally, `GarnetAPU` detects coexisting Apple-native Navi 21/23 PCI IDs (`73A*/73B*/73E*/73F*`) and refuses UMD patching with a clear warning unless overridden. | Simultaneous real Navi 21/23 dGPU + 610M is out of Phase 1 scope. |

---

## 7. Safety, Recovery & Operational Guardrails

1. **Stock Recovery & Installer Bypass:** Both kexts check `/chosen/boot-file` (and Recovery/DMG markers) and remain completely inert in macOS Recovery and Installers.
2. **Non-Interactive 60-Second Boot-Survival Watchdog (D18):**
   - Installer/staging sets a pending-boot marker before reboot; an early `LaunchDaemon` clears it **strictly on non-interactive system health** (`WindowServer` + GPU alive at 60 s uptime, zero interactive login required—safe for unattended Mode 2 VNC/SSH boots).
   - Uses hardware kernel `IODTNVRAM` when `WriteFlash=true` is verified in Phase 0; automatically falls back to a Data-volume pending-boot sentinel (`/Library/Application Support/GarnetAPU/boot-pending`) on emulated-NVRAM boards, paired with an OpenCore `-gapuoff` rescue entry.
3. **Granular Kill-Switches (Boot-Args):**
   - `-gapuoff` — total inert bypass.
   - `gapumode=auto|headless|vfb|display` — explicit mode selection.
   - `gapugva=auto|prefer|off` — `AppleGVA` arbitration override.
   - `-gapunovcn`, `gapuvcnenc=1|0`, `-gapunostamppoll` — VCN bring-up, independent encode gate, and completion poller toggles.
   - `-gapunogtt`, `-gapunovtrim`, `gapuvtrim=<MB>` — Shared-RAM GTT-First and `vtrim` controls.
   - `-gapunoumd` — disable `_cs_validate_page` UMD patching.
4. **Installer & Bench Safety (D12):**
   - Pure Bash 3.2 macOS target scripts (no Python/Homebrew requirement), atomic SHA-256 verification, two install profiles (`--mode1-efi-only` vs `--full-auxkc`), and `--restore` rollback.
   - On `<am5-test-host>`, stores all backups and staged configs exclusively under `/Users/Shared/GarnetAPUTest/` and `EFI/OC/config.plist.garnetapu-pre`, strictly preserving Garnet's `<garnet-test-root>`, `active-backup`, and `<garnet-pre-backup-plist>`.

---

## 8. Phased Roadmap & Verification Gates

### Phase 0 — Live Hardware Probe & Binary Reverse-Engineering Gate (macOS 26.x Tahoe)
- **Deliverables:** Read-only `-gapuprobe` kext mode + offline `tools/kc-audit.py` scanning local macOS 26.x `SystemKernelExtensions.kc`, `dyld_shared_cache`, and `SPDisplaysReporter.spreporter`.
- **Must Answer Empirically:**
  1. Confirm AM5 bench `1002:164E`/`13C0` PCI rev, BAR0/BAR5, BIOS UMA (512 MiB default), `GCMC_VM_FB_OFFSET`, exact IP Discovery table (`NBIO`, `MMHUB`, `DCN`, `VCN`, `SMU`, `PSP`), hardware NVRAM `WriteFlash` behavior, and UEFI GOP state under both dGPU-primary and iGPU-primary boot on macOS 26.x Tahoe.
  2. Confirm `AppleACPIPlatformExpert` `"ACPI Tables" -> "VFCT"` availability & valid ATOM VBIOS in both dGPU-primary and iGPU-primary BIOS settings.
  3. Verify macOS 26.x Tahoe patterns/symbols for `AMDRadeonX6000HWLibs`, `AMDRadeonX6000`, `IOAcceleratorFamily2` (`vtrim`), UMD `HwlComputePipeBankXor` under **stock AMFI**, minimal `AGDC` selectors, and `AMDRadeonX6000_AMDHWDisplay` 2-hop Controller → Head → `IOFramebuffer` parent resolution.
  4. **Shared-RAM Mechanism A vs B RE:** Compare hook surface & feasibility of **Mechanism B** (lazy system-RAM-backed invisible upper VRAM `>= 512 MiB` via VMID 0 + VMID 1–15 `PTE_SYSTEM | PTE_SNOOPED`) vs **Mechanism A** (`AMDAccelSysMemory` GTT-resident execution + `makeResident`/`pageIn` exemption), plus `SNOOPED` DCC flags.
  5. **Deep iGPU Masquerade RE:** Disassemble `SPDisplaysReporter.spreporter` (`spdisplays_builtin` / `spdisplays_vram_shared` keys), `AMDRadeonX6000MTLDriver` (`isLowPower`, `location`, `recommendedMaxWorkingSetSize`, and experimental `newTextureWithDescriptor:` check for `hasUnifiedMemory`), and `AppleGVA` / `SidecarDisplayAgent` routing.

### Phase 1A — Core Kernel + Dual-Headless (Mode 1 & 2) + Native Metal/GL/CL + VCN + Shared-RAM GTT (macOS 26.x Tahoe)
- **Linux Offline Host Tests (`nix-shell -p clang gnumake python3 llvm`):**
  - ASan/UBSan unit tests + fuzzer for ACPI `VFCT` parser & ATOM VBIOS augmenter.
  - Multi-GPU PCI isolation unit tests (proving RX 9060 XT `7590`, RTX `10DE:*`, and native Navi 21/23 `73FF` are never claimed).
  - IP-discovery normalizer (`164E`, `13C0`, `1506`), firmware slicer + SHA-256 digest verification, MMHUB 2.3/2.4 remap tables, GTT/UMA policy state machine, and `AMDGarnetAPUDisplayController` + `AMDGarnetAPUFramebuffer` 3-mode & multi-head state-machine tests.
- **macOS 26.x Tahoe Live Bare-Metal Acceptance Gates (D6):**
  1. **EFI-Only Mode 1 Co-GPU Headless alongside Garnet RX 9060 XT (and NullMoth NVIDIA when available):** Zero AuxKC installed; both GPUs visible in `MTLCopyAllDevices()`; 610M reports `isLowPower=YES`, `BuiltIn`, `isHeadless=YES`; System Information displays `Bus: Built-In` (+ dynamic VRAM if Phase 0 confirms pure-IORegistry key); zero display theft; zero panics/resets over 30-min mixed load; stock AMFI verified ON on standalone profile.
  2. **Native Metal 3 + OpenGL + OpenCL + MPS Correctness:** Bit-exact Metal compute & rasterization readback, OpenGL/WebGL glyph & texture readback (clean Safari text), OpenCL/MPS pass.
  3. **Native `AMDRadeonVADriver2` H.264 & HEVC (8/10-bit) + HEIC:** Hardware decode + HEIC + QuickLook/Safari verified with zero Seatbelt hooks and `vcnboost` active; hardware encode targeted & verified under 10-min concurrent Metal + VCN stress (or cleanly gated off via `gapuvcnenc=0` per D11 decoupled policy if `VCN0EncLLQ` blocks on `SMU 13.0.5`).
  4. **512 MiB BIOS UMA Shared-RAM Stress Gate:** At 512 MiB BIOS UMA, Shared-RAM-Primary GTT-First (or Tier-1 `vtrim` fallback for any whitelisted UMA-only class) passes sustained multi-GB working-set allocation & dynamic `recommendedMaxWorkingSetSize` stress with 0 unrecovered GPU resets and bit-exact readback.
  5. **Mode 2 Monitorless Virtual Display (staged via `-garnetoff` on `<am5-test-host>`, D12):** Note that if BIOS lit UEFI GOP on RX 9060 XT, `-garnetoff` alone allows `IONDRVFramebuffer` to attach to the un-driven 9060 XT and poison `CoreDisplay`'s vendor mask (`0x01`), shutting `IOPresentment`! Therefore Mode 2 `-garnetoff` staging pairs with BIOS IGFX-primary **or** `AAPL,iokit-ignore-ndrv = <01000000>` on 9060 XT (or temporary `IONDRVSupport` block, matching NullMoth). Under that clean setup, `AMDGarnetAPUFramebuffer.kext` boots unattended straight into pre-login Metal 3 `WindowServer` (60 s watchdog clears non-interactively); Screen Sharing (VNC) renders 1080p/4K HiDPI smoothly with Liquid Glass working and zero DCN MMIO writes.
  6. **Garnet Zero-Lilu Regression Hygiene:** `tools/install.sh --restore` cleanly restores `EFI/OC/config.plist.garnetapu-pre` (removing `Lilu.kext`, `GarnetAPU.kext`, and AuxKC `AMDGarnetAPUFramebuffer.kext`) so `<am5-test-host>` can return to Garnet's stock zero-Lilu regression baseline at any time without touching Garnet's `active-backup`.

### Phase 1B — Mode 3 Physical Display (`DCN 3.1.5` GOP-Link + Uncompressed DP 1.4 / HDMI 2.0 / eDP 120 Hz, D10)
- **Offline Tests:** DCN 3.1.5/3.1.6 register-offset verification against Linux headers, EDID/DisplayID parser & timing ladder unit tests, HUBP/DPP scaling & pitch/tiling math tests.
- **macOS Live Bare-Metal Acceptance Gates:**
  1. AM5 desktop HDMI 2.0 / DP 1.4 physical monitor (single & dual-head path verified) driven directly by `AMDGarnetAPUDisplayController` + `AMDGarnetAPUFramebuffer` + `AMDRadeonX6000` (zero `AMDRadeonX6000Framebuffer`, zero `IONDRVSupport`): smooth 60/120 Hz compositing, zero tearing (pending-flip deferral verified), Night Shift hardware gamma LUT working, resolution/scaling switch stable.
  2. Hybrid laptop eDP path (`DCN 3.1.5` up to 120 Hz uncompressed + PWM backlight `AppleBacklightDisplay` + NullMoth `nvmtl-gpu-policy.txt` integration) implemented & host-tested (live QA when Dragon Range / Fire Range laptop available).

### Phase 2 — Ecosystem Polish, Advanced Display & Secondary Hardware
- **SIP-Clean AV1 & VP9 Hardware Decode:** Lightweight host `GarnetAPU.app` + `GarnetAPUVideoDecoder.appex` (`MediaExtension` `MEVideoDecoder`) using the Phase-1A-serialized VCN lock without unsealing SSV.
- **Advanced Mode 3 Display:** 240 Hz DSC 1.2a, HDMI 2.1 FRL (4K@120 Hz), unlit-port cold link training, USB-C DP Alt Mode PHY investigation, and HDMI/DP digital audio (`HDAU` / Azalia ELD).
- **Power Management:** S3 / S0ix display & GPU sleep/wake (`PMinit` / `setPowerState`, VBIOS `ASIC_Init` wake replay) and `GFXOFF` tuning.
- **macOS 15 Sequoia Backport:** Offline `kc-audit.py` pattern check + optional dual-boot live verification.
- **Mendocino (`1002:1506`, `GC 10.3.7`, `SMU 13.0.8`, `VCN 3.1.1`, `DCN 3.1.6`)** live bare-metal validation.

---

## 9. Repository Layout & What's Left to the Builder

### Proposed Standalone Layout (`GarnetAPU`)
```text
GarnetAPU/
├── LICENSE                         # MIT
├── README.md
├── Makefile                        # Linux/macOS host tests, kext builds, fw digest check
├── deps/
│   └── firmware.lock.json          # Exact pinned linux-firmware URLs + SHA-256 digests (no blobs in git)
├── third_party/
│   ├── LICENSE.amdgpu              # Verbatim AMD firmware redistribution license
│   └── README.md                   # Fetch instructions for MacKernelSDK & Lilu (BSD-3-Clause)
├── src/
│   ├── common/                     # Shared pure C/C++ (ASIC table, VFCT/ATOM parser, DCN/MMHUB/GTT math)
│   ├── plugin/                     # GarnetAPU.kext (EFI Lilu plugin: PCI owner, mode policy, VFCT, resolver, HWLibs/X6000/VCN/UMA-GTT/UMD/iGPU)
│   ├── fbkext/                     # AMDGarnetAPUFramebuffer.kext (AuxKC: DisplayController + multi-head Framebuffer Mode 1/2/3)
│   └── mediaext/                   # Phase 2: GarnetAPU.app host + GarnetAPUVideoDecoder.appex (MediaExtension)
├── tools/
│   ├── fetch-firmware.sh           # Downloads & SHA-256 verifies AMD blobs into untracked build/fw/
│   ├── kc-audit.py                 # Offline macOS 26.x KC, DSC & SPDisplaysReporter verifier
│   ├── install.sh                  # Pure Bash 3.2 (--mode1-efi-only | --full-auxkc | --restore, 60s watchdog)
│   └── probes/                     # Metal, OpenGL, VCN VideoToolbox, iGPU identity, & 512 MiB Shared-RAM probes
└── tests/                          # Linux & macOS ASan/UBSan host unit tests
```

### Explicitly Left to the Builder
- Internal C++ class/file decomposition inside `src/plugin/` and `src/fbkext/`.
- Exact non-zero `ATY,fb_offset` alignment inside the minimal UMA floor (non-overlapping with PSP/SMU/VCN firmware metadata).
- Synthetic EDID vendor/product strings for Mode 2 virtual display (standard VESA/CEA HiDPI timings).
- Exact byte-pattern signatures chosen after Phase 0 dumps of local macOS 26.x KCs, `dyld_shared_cache`, and `SPDisplaysReporter`.
- Build flags bridging Xcode CLT kext compilation and Linux NixOS offline tests (`nix-shell -p clang gnumake python3 llvm`).
