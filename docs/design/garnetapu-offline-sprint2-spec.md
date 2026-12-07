# GarnetAPU — Offline Sprint 2 Specification (MIT Native PSP 13 / SMU 13, VCN RBC Ring, Mode 3 DMCUB+HPD, & Regression Gates)

- **Status:** Approved v1.1 (Executing via Parallel `/swarm`)
- **Date:** 2026-12-07
- **Parent Architecture:** [`garnetapu-610m-design.md`](./garnetapu-610m-design.md)
- **Prior Sprint:** [`garnetapu-offline-completion-spec.md`](./garnetapu-offline-completion-spec.md)
- **Baseline Commit:** `14e270b` (3 atomic baseline commits covering Boot #3 `fb_latebind` AB/BA deadlock fix, `populateAccelConfig` 6B trampoline guard, `routeMultipleLong`, lock-free `cs_validate_range`, IH 5.2 `0xFFFFFFFF` guard, and GFX v1 MEC/JT slicer + PSP staging probe)

---

## 1. Intent & Why

Bare-metal AM5 testing is intentionally postponed while we close every remaining architectural gap offline. Post-Boot #3 audits plus a fresh builder-check review exposed concrete unfinished areas and real-silicon protocol traps that must be completed and proven offline before the next physical boot:

1. **Apple Discrete Navi 23 PSP/SMU Friction:** Apple's `AMDRadeonX6000HWLibs` only implements discrete `PSP 11.0.x` and `SMU 11.0.12` (never `PSP 13.0.5/13.0.8` or `SMU 13.0.5/13.0.8`). Current `smu13.cpp` fills all 21 `_smu_hw_init` callback slots with an argument-blind stub returning `0`, while `psp13.cpp` tries to massage Apple's discrete PSP flow — and the remaining `AMDRadeonX6000HWLibs` / `AMDRadeonX6000` bring-up path (including `_ttlIsApuDevice`'s 5 callers) has not yet been exhaustively audited statically.
2. **VCN 3.1.x AV1/VP9 Ring Not Live & Wire/Domain Gaps:** `AMDGarnetAPUVcnUserClient::start()` only checks `MMUVD_LMI_RBC_64BIT_BAR == ringBuf_.dmaAddr` without programming or switching the RBC ring; existing `gapu_vcn_rdecode.c` emits synthetic `<< 12` `RDECODE_PKT0` / `GPCOM_VCPU_CMD` instead of real MIT `vcn_v3_0` `PACKET0` (`<< 28` + SOC15 `vcnSeg0Base`) and `mmUVD_LMI_RBC_IB_64BIT_BAR`; raw host PAs are not yet translated into MMHUB VMID 0 GPU MC space; and `AMDRadeonX6000`'s H.264/HEVC VCN submit/doorbell path does not yet share `GapuVcn3::lockVcn()`.
3. **Mode 3 DCN 3.1.5/3.1.6 DMCUB Inbox1 Wire/Window Gaps & HPD Unwired:** `dcn31.cpp::notifyDmcubClockAndTiming()` writes only `DMCUB_SCRATCH0/1` without submitting to `DMCUB_INBOX1`; existing `gapu_dcn.c` uses a synthetic 64B packet conflicting with real MIT `dmub_cmd.h` (`DMUB_CMD__VBIOS=66`, `SET_PIXEL_CLOCK=2`, `set_pixel_clock_parameter_v1_7`); `DMCUB_INBOX1_BASE` is a 32-bit DMCUB CW window address requiring `DMCUB_REGION3_CW*` translation; `setDisplayMode()` disables OTG before checking Inbox1; and IH 5.2 HPD interrupts are not wired through EDID re-probe to `fb_latebind`'s `connectSlot`.
4. **Offline Gates, Hardware Simulation & Doc Hygiene:** Trampoline PIC safety and `BootKC + Lilu` import checks live only in scratch scripts instead of repository `tools/` / `Makefile` gates; there is no end-to-end mock-MMIO/SMN/GPU-MC hardware simulation test; and `docs/design/garnetapu-610m-design.md` still contains stale legacy AuxKC / `src/fbkext/` references.

---

## 2. Settled Design Decisions (`[User Decision]` vs `[Agent Call]`)

| ID | Decision | Origin |
|---|---|---|
| **R1** | **Full 4-Block Offline Scope:** Execute all four blocks in dependency order: (1) baseline commits (landed at `14e270b`), (2) full `25G332` static bring-up audit + MIT native PSP 13 / SMU 13 replacement, (3) real VCN 3.1.x RBC ring & Mode 3 DCN DMCUB/HPD hardware paths, (4) formalized offline audit gates, end-to-end mock hardware simulation tests, and doc cleanup. | `[User Decision]` (Q1) |
| **R2** | **MIT Native PSP 13.0.5/13.0.8 & SMU 13.0.5/13.0.8 Default + Escape Hatches:** Replace Apple `HWLibs`'s discrete Navi 23 PSP and SMU flows with native MIT PSP 13 (`_psp_{sw,hw}_{init,exit}` + `MP0_SMN_C2PMSG_64/67/69/70/71/81` KM ring) and real 21-slot MIT SMU 13 (`_smu_{sw,hw}_{init,exit}`), enabled by default. Retain `gapupsp=apple` for PSP A/B triage and `gapunogfxoff=1` for GFXOFF triage. | `[User Decision]` (Q2, Q3, B3) |
| **R3** | **Exhaustive `25G332` Remaining Bring-Up Static Audit:** Audit all remaining Navi 23 bring-up paths in `AMDRadeonX6000HWLibs` and `AMDRadeonX6000` — specifically all 5 callers of `_ttlIsApuDevice` (`_ttl_sw_init`, `_TtlRtsQueryGpuInfo`, `_ipi_gvm_hw_init`, `_ipi_psp_hw_init`, `_ipi_smu_sw_init`), `_gc_sw_init`/`_gc_hw_init`, `_sdma_*`, `_vm_10_3_*`, `_vcn_sw_init`/`_vcn_hw_init`, `AMDRadeonX6000_AMDGraphicsAccelerator::start`, `AMDHWMemory::initVRAMInfo`, and MMHUB AGP/GART setup — and fix every verified discrete-GPU assumption offline. | `[User Decision]` (Q3, B1) |
| **R4** | **GPU MC / MMHUB VMID 0 Address Domain (No Untranslated Raw Host PAs):** Neither PSP 13 (`MP0`) nor VCN 3.1.x has a sysmem-bypass bit. PSP 13 allocates/maps KM ring, command buffer, fence, staging buffer, and TMR in **GPU MC space** via Apple's `extSvcs` GPU-MC allocator (`_psp_allocate_private_mem` / `hwIn` VRAM TMR) with validated lower-UMA BAR0/`MM_INDEX` carveout fallback. VCN 3.1.x reads and validates `MMMC_VM_AGP_BASE/BOT/TOP` to translate 44-bit DMA addresses into GPU MC space — or, if `25G332` `AMDRadeonX6000` leaves AGP unconfigured, maps/translates via `AMDHWMemory`/GART (failing closed rather than issuing untranslated raw host PAs). | `[User Decision]` (B1) |
| **R5** | **PSP 13 On-Demand Per-IP Lifecycle & Live GOP `DMCUB` Preservation:** `_psp_hw_init` verifies BIOS PSP SOS alive (`C2PMSG_81 != 0`), creates the KM ring, and runs `LOAD_TOC` → `SETUP_TMR` → `LOAD_ASD`. Apple's subsequent `hwOut+0x08` (`_psp_load_firmware`) calls dispatch `LOAD_IP_FW` per IP in Apple's exact IP-init / S3-resume / ASIC-reset order (using embedded `$PS1`-sliced `GapuFwStore` blobs) and trigger `AUTOLOAD_RLC` when Apple requests RLC autoload (or after RLC/GFX loads complete). **Never** reload `DMCUB` via PSP 13 (always preserve live UEFI GOP DMCUB for Mode 3 & NullMoth `NMGopFB` coexistence); skip `VCN0` under `-gapunovcn`; skip discrete-only FWs (`SMU`, `SDMA1`, `VCN1`, `RLC_P`, tap delays). | `[User Decision]` (B4) + `[Agent Call]` (Builder #3b) |
| **R6** | **SMU 13 Live `AllowGfxOff` Passthrough & Full `TransferTableSmu2Dram` DMA Metrics/DPM:** Disassemble all 21 `_smu_hw_init` callbacks (`+0x08..+0xa8`) in `25G332` `AMDRadeonX6000HWLibs`. Wire `_smu_gfx_off_control` to forward `AllowGfxOff` / `DisallowGfxOff` normally to MP1 by default (with explicit `gapunogfxoff=1` kill-switch for triage; golden-register preservation relies on PSP-loaded RLC save-restore lists + `gc_golden` post-reset hooks). Implement full `TransferTableSmu2Dram` (`SetToolsDramAddrHigh/Low` + `TransferTableSmu2Dram` using MIT packed `SmuMetrics_t` / `DpmClocks_t` structs for both **SMU 13.0.5** and **SMU 13.0.8**, verified against MIT Linux `smu_v13_0_5_ppt.c` / `yellow_carp_ppt.c`) to serve real live clocks, thermals, power, and DPM tables across `_smu_dpm_control`, `_smu_thermal_control`, `_smu_power_control`, `_smu_pp_table_control`, `_smu_power_feature_caps`, `_smu_notify_number_of_displays`, `_smu_event_notify`, and `_smu_perform_full_asic_reset`. | `[User Decision]` (B3) |
| **R7** | **VCN 3.1.x RBC Save/Switch/Restore, Real MIT `vcn_v3_0` Wire Format, & X6000 Concurrency Lock:** Upgrade `gapu_vcn_rdecode.{h,c}` to real MIT `vcn_v3_0` `PACKET0` (`<< 28`, 18-bit SOC15 `vcnSeg0Base + reg`), `mmUVD_LMI_RBC_IB_64BIT_BAR_LO/HI` + `mmUVD_RBC_IB_SIZE`, and `VCN_DEC_CMD_FENCE` memory writeback to a private GPU-MC-translated fence buffer (never clobbering Apple's `MMUVD_SCRATCH9`). Disassemble `25G332` `AMDRadeonX6000`'s VCN ring submit/doorbell path and wrap it under `GapuVcn3::lockVcn()` where a safe 6B PIC hook exists so concurrent H.264/HEVC + AV1/VP9 never races. Under `lockVcn()`, verify VCPU active via `MMUVD_STATUS` (fail-closed if VCPU halted — cold RBC init is **RBC registers only**, not ~800 LOC VCPU/DPG cold boot), wait bounded for RBC idle (`RPTR == WPTR`), save Apple RBC regs, program private GPU-MC `ringBuf_`, submit IB + bounded wait on private DMA fence, and restore Apple RBC regs cleanly. | `[User Decision]` (Q4, B2) + `[Agent Call]` (Builder #5) |
| **R8** | **Mode 3 DCN 3.1.5/3.1.6 Real MIT `dmub_cmd.h` Inbox1 + CW-Window Translation + Boot-Head HPD Hotplug:** Replace synthetic `gapu_dcn.c` packet builder with real MIT `dmub_cmd.h` wire encoding (`DMUB_CMD__VBIOS=66`, `DMUB_CMD__VBIOS_SET_PIXEL_CLOCK=2`, byte 2 `ret_status`, byte 3 `payload_bytes`, AtomBIOS `set_pixel_clock_parameter_v1_7`). Translate 32-bit `DMCUB_INBOX1_BASE` through `DMCUB_REGION3_CW*_BASE_ADDRESS/TOP_ADDRESS/OFFSET/OFFSET_HIGH_32` into UMA MC address and validate bounds against `[umaBase, umaBase + realUmaBytes)` **before** disabling OTG in `dcn31.cpp::setDisplayMode()` (falling back cleanly to scratch + HUBP/DPP scaling if DMCUB is inactive). Wire IH 5.2 HPD interrupts → debounced `HPD_INT_STATUS` → AUX/DDC EDID re-probe → `GapuFbLateBind::deliverHwHpd()` on **boot-probed heads only** (`0..headCount_-1`, preserving S4 Mode 3 → Mode 2 fallback when 0 physical sinks are present at boot). | `[User Decision]` (Q5, B4) + `[Agent Call]` (Builder #2, #7) |
| **R9** | **Formal Offline Audit Tooling, Mock-HW Sim Suite, & Parallel `/swarm` Execution:** Formalize trampoline PIC safety + `BootKC + Lilu` undefined-import + Lilu 4096 B `tempExecutableMemory` budget verification into `tools/audit-kext.py` (optional `--kc-dir`, zero hardcoded local paths) wired into `Makefile`; add `tests/test_sim_bringup.c` simulating end-to-end MIT PSP 13, SMU 13 (incl. `TransferTableSmu2Dram`), VCN 3.1.x RBC Save/Switch/Restore (incl. GPU-MC/AGP translation & `VCN_DEC_CMD_FENCE`), and DCN 3.1.5/3.1.6 DMCUB Inbox1 (incl. `DMCUB_REGION3_CW*` translation & `dmub_cmd.h` VBIOS packets) + HPD; clean stale AuxKC references in `docs/design/garnetapu-610m-design.md`; execute via parallel `/swarm` (`neon-high` workers) with strictly disjoint file ownership. | `[User Decision]` (Q6) |
| **R10** | **Strict Single-Kext & Feature Preservation Invariants:** Maintain 100% BootKC single-kext (`0` SysKC static imports), Full SIP + Sealed SSV + Stock AMFI compatibility, Mode 1/2/3 intact, Standalone 610M / Garnet RDNA 4 / NullMoth v3.2 coexistence intact, and `routeMultipleLong` (6B slotted `MediumJump`) across every hook. Never silently disable existing features. | `[Agent Call]` |

---

## 3. Goals, Non-Goals, Anti-Goals & Constraints

### Goals
1. **Pure-C MIT PSP 13.0.5 / 13.0.8 & SMU 13.0.5 / 13.0.8 Engines (`src/common/gapu_psp13.{h,c}`, `src/common/gapu_smu13.{h,c}`):** Hardware-accurate, host-testable register/command/DMA-table cores decoupled from XNU IOKit via clean MMIO/SMN/GPU-MC callback vtables, wired into `src/plugin/hw_ip/psp13.cpp` and `src/plugin/hw_ip/smu13.cpp`.
2. **Complete `25G332` Static Bring-Up Audit Report & Fixes:** Document every verified APU-vs-dGPU finding across `_ttlIsApuDevice` (all 5 callers), GC, SDMA, VM/GMC/MMHUB AGP/GART, VCN, and `AMDRadeonX6000` in `docs/research/phase0-tahoe26-audit.md` and land minimal root-cause fixes for every confirmed hazard.
3. **Live VCN 3.1.x RBC Ring Bridge:** Upgrade `src/common/gapu_vcn_rdecode.{h,c}` + `src/plugin/vcn/vcn3.{hpp,cpp}` + `src/plugin/vcn/vcn_userclient.{hpp,cpp}` with real MIT `vcn_v3_0` `PACKET0` / `IB` / `VCN_DEC_CMD_FENCE`, GPU MC address translation (`MMMC_VM_AGP` or `AMDHWMemory`/GART), `AMDRadeonX6000` VCN submit lock integration, and RBC register idle-check/save/program/restore so `ringReady_` becomes genuinely operational while coexisting safely with `AMDRadeonVADriver2`.
4. **Live Mode 3 DMCUB Inbox1 & HPD Hotplug:** Upgrade `src/common/gapu_dcn.{h,c}` + `src/plugin/display/dcn31.{hpp,cpp}` + `src/plugin/display/fb_latebind.{hpp,cpp}` + `src/plugin/hw_ip/ih52_icm.{hpp,cpp}` for real MIT `dmub_cmd.h` Inbox1 submission (with `DMCUB_REGION3_CW*` translation and pre-OTG readiness check) and end-to-end IH 5.2 HPD hotplug on boot-probed heads.
5. **Permanent Offline Guardrails & Mock-HW Sim Suite:** Ship `tools/audit-kext.py`, integrate `audit-kext` target in `Makefile`, add `tests/test_sim_bringup.c` covering all 4 hardware engines under GCC + Clang ASan/UBSan + fuzzing, update `tests/test_common.c` for real MIT VCN/DCN wire formats, and update `docs/design/garnetapu-610m-design.md` to eliminate stale AuxKC / `src/fbkext/` remnants.

### Non-Goals & Anti-Goals
- **Zero remote bench actions:** Do NOT SSH, deploy, modify ESP/NVRAM, or reboot the AM5 bench during Sprint 2.
- **Zero unverified guessed offsets:** Every Apple struct offset, callback signature, or VCN submit hook touched in `HWLibs`/`X6000` must be verified directly against local `25G332` KC disassembly and dynamically probed where feasible.
- **Zero untranslated host PAs to MMHUB VMID 0 engines:** Never program raw host physical addresses into PSP 13 (`MP0`) or VCN 3.1.x without verified GPU MC / AGP / GART / lower-UMA mapping (note: SMU 13 `SetToolsDramAddr` takes host DRAM physical address on APUs via DF/SMU — verify explicitly against MIT `smu_v13_0_5_ppt.c` / `yellow_carp_ppt.c`).
- **Zero repo hygiene leaks:** Never commit local filesystem paths, IPs, usernames, bench UUIDs, firmware binaries, or Apple KCs. Never push to git remotes.
- **Zero Lilu trampoline regressions:** Total hooks must stay safely inside Lilu's 4096-byte `tempExecutableMemory` budget (target `< 2,800 B` across all GarnetAPU hooks) with `0` unguarded `DANGER_6B` prologues.

---

## 4. Technical Contracts (Grounded in `25G332` KC & MIT Linux `amdgpu`)

### 4.1 MIT Native PSP 13.0.5 / 13.0.8 (`gapu_psp13.{h,c}` + `psp13.{hpp,cpp}`)
- **APU MP0 Mailbox Registers (via SMN / MP0 seg0, MIT `mp_13_0_5_offset.h` / `mp_13_0_8_offset.h`):**
  - SOS alive check: `MP0_SMN_C2PMSG_81 != 0` (BIOS already booted PSP SOS — never load KDB/SYS_DRV/SOS on APU).
  - KM Ring setup: `C2PMSG_64 = PSP_RING_TYPE__KM << 16` (`0x00030000` destroy first if stale, then `C2PMSG_69 = ring_mc_lo`, `C2PMSG_70 = ring_mc_hi`, `C2PMSG_71 = ring_size_bytes`, `C2PMSG_64 = 0x00020000` create; poll `C2PMSG_64` bit 31 = `0x80000000` with bounded timeout).
  - Ring submission: write 16-byte `psp_gfx_rb_frame` (`cmd_buf_mc_lo/hi`, `cmd_buf_size`, `fence_mc_lo/hi`, `fence_value`), flush/barrier, write dword index to `C2PMSG_67`, poll fence memory + `resp.status` (bounded timeout; fail closed on non-zero TOS error).
- **GPU MC Memory Placement (`R4`):**
  - Prefer Apple's `extSvcs` GPU-MC allocator (`_psp_allocate_private_mem` / `initIn` `extSvcs` callbacks + `hwIn` VRAM TMR buffer) for TMR, KM ring (4 KiB), command buffer (4 KiB), fence (4 KiB), and 1 MiB staging buffer so every address given to MP0 is a genuine MMHUB VMID 0 GPU MC address.
  - Fallback when `extSvcs` allocation is unavailable: validated carveout inside lower UMA (`[umaBase, umaBase + realUmaBytes)`) accessed via BAR0 direct mapping or `MM_INDEX`/`MM_DATA` indirect VRAM R/W (fail closed if neither GPU-MC allocator nor valid lower-UMA window is available).
- **On-Demand Per-IP Lifecycle (`R5`):**
  - `_psp_sw_init(initIn[0x278], initOut[0x10])`: dynamically probe/validate `initIn`/`initOut` ABI, allocate opaque MIT PSP context, save `extSvcs` allocator pointers, set `initOut+0x04 = 0x200000` (or probed TMR hint) and `initOut+0x08 = pspCtx`.
  - `_psp_hw_init(pspCtx, hwIn[0x40], hwOut[0x138])`: verify `C2PMSG_81 != 0`, allocate GPU-MC ring/cmd/fence/staging, create KM ring, submit `GFX_CMD_ID_LOAD_TOC` (`0x0c`) → `GFX_CMD_ID_SETUP_TMR` (`0x05`, using `hwIn` VRAM TMR when `>= resp.tmr_size` else lower-UMA fallback) → `GFX_CMD_ID_LOAD_ASD` (`0x04`, TA type 1). Populate verified `hwOut` callback table (`+0x08` `_psp_load_firmware`, `+0x10` `_psp_get_firmware_load_status`, `+0x20` `_psp_event_notification`, `+0x28` `_psp_update_vcn_sram`, `+0xa8` `_psp_full_asic_reset`, `+0xb0` `_psp_security_feature_caps_query`, `+0xe8` `_psp_program_register`, plus clean safe handlers for all remaining probed slots in `+0x08..+0x120`).
  - `_psp_load_firmware` (`hwOut+0x08`): map Apple's requested IP firmware enum to embedded `$PS1`-sliced `GapuFwStore` blob (`CE`, `PFP`, `ME`, `MEC1` code+jt, `MEC2` code+jt, `RLC` ucode/sr_list_cntl/sr_list_gpm/sr_list_srm/iram/dram, `SDMA0`, `VCN0`), copy to GPU-MC staging buffer, and submit `GFX_CMD_ID_LOAD_IP_FW` (`0x06`).
    - **Skip & return success cleanly for:** `DMCUB` (ALWAYS preserve live UEFI GOP DMCUB!), `VCN0` when `-gapunovcn` is set, and discrete-only IPs (`SMU`, `SDMA1`, `VCN1`, `RLC_P`, tap delays).
    - Trigger `GFX_CMD_ID_AUTOLOAD_RLC` (`0x0d`) once RLC + GFX prerequisite FWs have loaded (or when Apple invokes its autoload hook / `_psp_event_notification` autoload trigger), and support clean re-execution across S3 resume and `_psp_full_asic_reset`.
  - `_psp_hw_exit` / `_psp_sw_exit`: cleanly submit `DESTROY_TMR` + `RING_DESTROY` and free GPU-MC/host allocations.
  - `gapupsp=apple` boot-arg: bypasses native MIT `_psp_{sw,hw}_{init,exit}` replacement and activates the existing `IpiSetFwEntry` / `hookPspCmdKmSubmit` compatibility path for A/B triage.

### 4.2 MIT Native SMU 13.0.5 / 13.0.8 & `25G332` Bring-Up Audit (`gapu_smu13.{h,c}`, `smu13.cpp`, `ip_discovery.cpp`, `gc_golden.cpp`)
- **21-Slot Verified `_smu_hw_init` Callback Table (`+0x08..+0xa8` on `25G332`):**
  - Disassemble all 21 Apple `_smu_*` handlers (`0xc2dd54e..0xc2dd640`) to record exact argument counts, struct sizes, and output fields.
- **Full MIT `TransferTableSmu2Dram` DMA Engine (`R6`):**
  - Allocate a 4 KiB-aligned physically contiguous DMA table buffer (`SetToolsDramAddrHigh` / `SetToolsDramAddrLow` — verified against MIT Linux `smu_v13_0_5_ppt.c` for SMU `13.0.5` and `yellow_carp_ppt.c` / `smu_v13_0_8` for SMU `13.0.8` to confirm exact host-DRAM-PA vs GPU-MC semantics and message opcodes `TransferTableSmu2Dram` for `TABLE_SMU_METRICS`, `TABLE_DPMCLOCKS`, `TABLE_WATERMARKS`).
  - Define exact MIT packed structs in `src/common/gapu_smu13.h`:
    - `gapu_smu13_0_5_metrics_t` & `gapu_smu13_0_5_dpm_clocks_t` (Mendocino / `13.0.5`)
    - `gapu_smu13_0_8_metrics_t` & `gapu_smu13_0_8_dpm_clocks_t` (Raphael / Granite Ridge / `13.0.8`)
  - Rate-limit/cache table DMA refreshes (e.g., 1–5 ms cache window) with strict bounds checking and safe APU fallback values if a mailbox transfer returns error/timeout.
- **Live GFXOFF Passthrough (`R6`):**
  - `_smu_gfx_off_control` forwards `AllowGfxOff` / `DisallowGfxOff` normally to MP1 (`SMU 13.0.5` & `13.0.8` opcodes) by default; when boot-arg `gapunogfxoff=1` is present, clamps GFXOFF disabled for triage. Ensure `gc_golden.cpp` no longer unconditionally blocks `AllowGfxOff` when `gapunogfxoff` is unset (while keeping `DisallowGfxOff` during reset/golden programming windows).
- **`_ttlIsApuDevice` & Remaining Bring-Up Audit (`R3`):**
  - Disassemble all 5 `_ttlIsApuDevice` callers (`_ttl_sw_init`, `_TtlRtsQueryGpuInfo`, `_ipi_gvm_hw_init`, `_ipi_psp_hw_init`, `_ipi_smu_sw_init`) plus `_gc_sw_init`/`_gc_hw_init`, `_sdma_*`, `_vcn_{sw,hw}_init`, `AMDRadeonX6000` startup (`start`, `initVRAMInfo`, `AMDHWChannel`), and MMHUB AGP/GART configuration; document every finding in `docs/research/phase0-tahoe26-audit.md` and land minimal fixes for every confirmed hazard.

### 4.3 VCN 3.1.x RBC Ring Save/Switch/Restore, Real MIT Wire Format & X6000 Lock (`gapu_vcn_rdecode.{h,c}`, `vcn3.{hpp,cpp}`, `vcn_userclient.{hpp,cpp}`)
- **Real MIT `vcn_v3_0` Ring Packet Encoding (`R7`):**
  - Replace synthetic `RDECODE_PKT0` (`<< 12`) with real MIT `vcn_v3_0` `PACKET0(reg_soc15, n)` (`(0 << 28) | ((n) << 18) | ((reg_soc15) & 0x3FFFF)`) and `PACKET2` NOP (`0x80000000U`), taking `uint32_t vcn_seg0_base`.
  - Emit IB submission using real `vcn_v3_0` registers: `mmUVD_LMI_RBC_IB_64BIT_BAR_LOW`, `mmUVD_LMI_RBC_IB_64BIT_BAR_HIGH`, `mmUVD_RBC_IB_SIZE` (in dwords), followed by `VCN_DEC_CMD_FENCE` (`mmUVD_LMI_RBC_IB_VMID = 0`, `mmUVD_GPCOM_VCPU_DATA0/1` / `VCN_DEC_CMD_FENCE` memory writeback to a dedicated 4 KiB GPU-MC-translated fence slot inside `ringBuf_` — keeping Apple's `MMUVD_SCRATCH9` completely untouched).
- **MMHUB VMID 0 / GPU MC Address Translation (`R4`):**
  - Read and validate `MMMC_VM_AGP_BASE`, `MMMC_VM_AGP_BOT`, and `MMMC_VM_AGP_TOP` from MMHUB registers (verified offsets from IP discovery + `25G332` `AMDRadeonX6000` audit). When AGP aperture is active and covers the 44-bit `IODMACommand` physical address, compute `gpuMcAddr = (agpBot << 24) + (hostPhysAddr - (agpBase << 24))` (exact MIT `amdgpu_gmc_agp_addr` formula verified in pure-C helper).
  - If `25G332` `AMDRadeonX6000` leaves AGP unconfigured (`AGP_BOT > AGP_TOP`), bind/map buffers via `AMDHWMemory` / GART (as established by `25G332` audit) or fail closed (`ringReady_ = false`, never programming raw host PAs).
- **X6000 VCN Submit Concurrency Lock (`R7`):**
  - Disassemble `25G332` `AMDRadeonX6000`'s VCN ring submit / doorbell write path; wrap the verified 6B PIC-safe entry point under `GapuVcn3::lockVcn()` (adding it to `tools/audit-kext.py` & `tools/kc-audit.py`) so Apple's `AMDRadeonVADriver2` (H.264/HEVC) and `AMDGarnetAPUVcnUserClient` (AV1/VP9) are strictly serialized.
- **Idle Save/Switch/Restore & RBC-Only Cold Init (`R7`):**
  - Pure-C helper `gapu_vcn_rbc_plan_t` + register save/program/restore in `gapu_vcn_rdecode.{h,c}`:
    1. Under `GapuVcn3::lockVcn()`, ungate & boost VCN via `GapuVcn3::prepareHardwareForDecode(*rec_)`.
    2. Check `MMUVD_STATUS` (VCPU alive/idle): if VCPU is halted/unbooted, **fail closed** (`kIOReturnNotReady`) without modifying registers (no VCPU/DPG cold boot in Sprint 2).
    3. Inspect `MMUVD_RBC_RB_CNTL`, `RPTR`, `WPTR`: if enabled and busy (`RPTR != WPTR`), poll with bounded timeout (`<= 25 ms`); if still busy, fail closed (`kIOReturnBusy`) without touching hardware.
    4. Snapshot Apple's `LMI_RBC_64BIT_BAR_LO/HI`, `RBC_RB_CNTL`, `RPTR`, `WPTR`, `RPTR_ADDR_LO/HI`.
    5. Halt fetch (`RB_NO_FETCH = 1`), program private GPU-MC `ringBuf_.gpuMcAddr`, disable shadow `RPTR_ADDR` writeback during our frame so Apple's RPTR page isn't clobbered, set ring size & `RPTR = WPTR = 0`, clear `RB_NO_FETCH`, write MIT `vcn_v3_0` `PACKET0` IB + `VCN_DEC_CMD_FENCE`, flush, advance `WPTR`, poll private fence memory with bounded timeout.
    6. Halt fetch, restore Apple's saved RBC registers verbatim (including `RPTR_ADDR_LO/HI`), and release VCN refcount.
  - `handleGetCaps` reports `GAPU_VCN_CAP_FLAG_RING_READY` & `hw_ready = 1` when `vcnSeg0Ready_ && rec_->vcnHealthy && ringBuf_.gpuMcAddr != 0`.

### 4.4 Mode 3 DCN 3.1.5/3.1.6 Real MIT `dmub_cmd.h` Inbox1 & Boot-Head HPD (`gapu_dcn.{h,c}`, `dcn31.{hpp,cpp}`, `fb_latebind.{hpp,cpp}`, `ih52_icm.{hpp,cpp}`)
- **Real MIT `dmub_cmd.h` Wire ABI (`R8`):**
  - Replace synthetic `gapu_dcn_build_dmcub_pclk_cmd()` with real MIT `dmub_cmd.h` 64-byte command layout:
    - Header (4 bytes): `type = 66` (`DMUB_CMD__VBIOS`), `sub_type = 2` (`DMUB_CMD__VBIOS_SET_PIXEL_CLOCK`), `ret_status = 0`, `payload_bytes = sizeof(atom_set_pixel_clock_parameter_v1_7)` (plus valid `DMUB_CMD__VBIOS` subtype constants matching MIT `dmub_cmd.h`; drop nonexistent synthetic `SUB_SET_CRTC_TIMING`).
    - Payload: exact packed AtomBIOS `set_pixel_clock_parameter_v1_7` (10 kHz pixel clock, CRTC ID, color depth, transmitter/encoder/PLL IDs, misc info).
- **`DMCUB_REGION3_CW*` Window Translation & Pre-OTG Check (`R8`):**
  - Pure-C `gapu_dcn_dmcub_translate_cw_to_mc()` reads `DMCUB_REGION3_CW{0..7}_BASE_ADDRESS`, `TOP_ADDRESS`, `OFFSET`, `OFFSET_HIGH_32` to map 32-bit `DMCUB_INBOX1_BASE` into a 64-bit UMA MC address, and validates `DMCUB_CNTL.ENABLE == 1`, `SOFT_RESET == 0`, `INBOX1_SIZE` is a power-of-two/64B multiple (`64..65536`), and translated `[mcBase, mcBase + inbox1Size)` lies strictly inside `[umaBase, umaBase + realUmaBytes)`.
  - In `dcn31.cpp::setDisplayMode()`, **validate Inbox1 readiness FIRST before disabling OTG**: if Inbox1 is inactive/unmapped, skip OTG teardown and fall back cleanly to scratch + HUBP/DPP scaling (never blanking a live display into an inactive DMCUB).
  - When Inbox1 is active, write the 64-byte `dmub_rb_cmd` at `translatedMcBase + wptr` (via BAR0 sub-map or `MM_INDEX`/`MM_DATA` fallback), advance `DMCUB_INBOX1_WPTR` modulo `INBOX1_SIZE`, and poll `DMCUB_INBOX1_RPTR == newWptr` with bounded timeout.
- **IH 5.2 HPD Hotplug Closure (Boot-Probed Heads Only, `R8`):**
  - `ih52_icm.{hpp,cpp}` registers DCN HPD listeners (`setHpdRegistrar` / `onHwHpdInterrupt`, mirroring the existing VBL registrar pattern) for verified DCN 3.1.5/3.1.6 `IH_CLIENTID_DCE` HPD `src_id` values.
  - `dcn31.cpp` handles HPD IRQ for boot-probed heads `0..headCount_-1`: reads & acks `HPDx_INT_STATUS`, debounces sense bit, re-reads EDID via AUX/DDC on connect (updating `gHeads[head].edidInfo` & `head.online`), and calls `GapuFbLateBind::deliverHwHpd(headIdx, connected)` which dispatches `ex->connectSlot.proc(target, ref)` under `vblSpinLock` snapshot. Preserves S4 Mode 3 → Mode 2 fallback when `headCount_ == 0` at boot.

### 4.5 Offline Audit Tooling, Mock-HW Simulation & Docs (`tools/audit-kext.py`, `Makefile`, `tests/test_sim_bringup.c`, `docs/`)
- **`tools/audit-kext.py`:** Self-contained Python 3 audit tool checking:
  1. Every `GapuHookSpec` symbol exists in `--kc-dir` `BootKernelExtensions.kc` / `SystemKernelExtensions.kc` and passes 6B `MediumJump` PIC trampoline safety (with explicit allowlist ONLY for verified guarded entries like `populateAccelConfig` + check that the guard exists);
  2. Every `llvm-nm -u` undefined import in `GarnetAPU.kext` resolves in `BootKernelExtensions.kc` or Lilu's exported symbols (`0` SysKC static imports);
  3. Estimated Lilu `tempExecutableMemory` usage stays strictly `< 3072 B` (leaving headroom for companion Lilu plugins inside Lilu's 4096 B global pool).
- **`tests/test_sim_bringup.c`:** Deterministic host ASan/UBSan integration test using a mock MMIO/SMN/GPU-MC/DMA register & firmware-blob simulator exercising:
  - MIT PSP 13 (`gc_10_3_6` + `gc_10_3_7`, GPU-MC allocation, on-demand `_psp_load_firmware` dispatch, `DMCUB` skip invariant, `-gapunovcn` `VCN0` skip, `AUTOLOAD_RLC`, reset/S3 reload, plus real staged blobs when present),
  - MIT SMU 13 (`13.0.5` + `13.0.8`, all 21 callbacks, `AllowGfxOff` default passthrough + `gapunogfxoff=1` clamp, `TransferTableSmu2Dram` DMA metrics & DPM clock parsing),
  - VCN 3.1.x RBC Save/Switch/Restore (MIT `vcn_v3_0` `PACKET0`/`IB`/`VCN_DEC_CMD_FENCE`, `MMMC_VM_AGP` translation + fail-closed when AGP disabled, idle/busy/VCPU-halted/restore, X6000 lock serialization),
  - Mode 3 DCN 3.1.5/3.1.6 DMCUB Inbox1 (`DMCUB_REGION3_CW*` translation, real `dmub_cmd.h` VBIOS pixel-clock packet, wraparound, pre-OTG fallback when DMCUB inactive) + IH 5.2 HPD plug/unplug.
- **Doc Sync:** Update `docs/design/garnetapu-610m-design.md` (remove all remaining stale AuxKC / `src/fbkext/` / `--mode1-efi-only` / `--full-auxkc` mentions) and append the Sprint 2 `25G332` static audit findings to `docs/research/phase0-tahoe26-audit.md`.

---

## 5. Parallel `/swarm` Execution Tracks (`neon-high`, Disjoint Ownership)

| Worker (`neon-high`) | Track | Disjoint Owned Files |
|---|---|---|
| `psp-smu-audit` | T1: `25G332` Full Bring-Up Audit + MIT Native PSP 13 (GPU-MC, on-demand, preserve GOP DMCUB) & SMU 13 (21 slots, `AllowGfxOff`, `TransferTableSmu2Dram` 13.0.5/13.0.8) | `src/common/gapu_psp13.{h,c}`, `src/common/gapu_smu13.{h,c}`, `src/common/gapu_abi_probe.{h,c}`, `src/plugin/hw_ip/psp13.{hpp,cpp}`, `src/plugin/hw_ip/smu13.{hpp,cpp}`, `src/plugin/hw_ip/ip_discovery.cpp`, `src/plugin/hw_ip/gc_golden.cpp`, `docs/research/phase0-tahoe26-audit.md` |
| `vcn-rbc` | T2: VCN 3.1.x MIT `vcn_v3_0` Wire Format, GPU-MC/AGP Translation, X6000 Submit Lock, & RBC Save/Switch/Restore | `src/common/gapu_vcn_rdecode.{h,c}`, `src/plugin/vcn/vcn_userclient.{hpp,cpp}`, `src/plugin/vcn/vcn3.{hpp,cpp}` |
| `dcn-dmcub-hpd` | T3: Mode 3 Real MIT `dmub_cmd.h` Inbox1 + `DMCUB_REGION3_CW*` + Pre-OTG Fallback & Boot-Head IH 5.2 HPD Hotplug | `src/common/gapu_dcn.{h,c}`, `src/plugin/display/dcn31.{hpp,cpp}`, `src/plugin/display/fb_latebind.{hpp,cpp}`, `src/plugin/display/display_controller.cpp`, `src/plugin/hw_ip/ih52_icm.{hpp,cpp}` |
| `gates-sim-docs` | T4: `tools/audit-kext.py`, `tests/test_sim_bringup.c`, `tests/test_common.c` wire-ABI updates, `Makefile`, `gapu_contract.h`, `mode_policy`, `kern_start`, & Doc Cleanup (lands integration after T1–T3 merge) | `tools/audit-kext.py`, `tests/test_sim_bringup.c`, `tests/test_common.c`, `tests/fuzz_parsers.c`, `Makefile`, `src/plugin/Makefile`, `src/common/gapu_contract.h`, `src/plugin/mode_policy.{hpp,cpp}`, `src/plugin/kern_start.cpp`, `docs/design/garnetapu-610m-design.md`, `README.md` |
| `verifier` | Continuous Read-Only QA & Gate Runner | Reviews every track diff, runs GCC + Clang ASan/UBSan tests & 20k fuzzer, cross-builds `GarnetAPU.kext` (`EMBED_FW=1`), runs `tools/audit-kext.py`, `tools/kc-audit.py`, and `tools/check-hygiene.sh` |
| `monitor` | Stall Monitor | Loaded from `swarm_monitor` skill |

---

## 6. Verification Gates (100% Offline, Mandatory Before Sign-Off)

1. `make CC=gcc test && make CC=clang test && make CC=clang fuzz` (including `test_sim_bringup` + 22 real staged blobs + 20,000-iter fuzzer under ASan/UBSan + `-Wall -Wextra -Werror -Wpedantic`).
2. Clean cross-build of `GarnetAPU.kext` (`EMBED_FW=1`) with `-Wall -Wextra -Werror -Wframe-larger-than=3072`.
3. `python3 tools/audit-kext.py` passing against local `25G332` KCs: `0` missing hook symbols, `0` unguarded `DANGER_6B` trampolines, `0` forbidden SysKC static imports, `100%` BootKC+Lilu import resolution, Lilu `tempExecutableMemory` `< 3072 B`.
4. `python3 tools/kc-audit.py --check-lock` & `--scan-binary` + `bash tools/check-hygiene.sh` + `git diff` regression audit proving zero features or coexistence paths were silently disabled.
5. Clean atomic commits on local `main` (never pushed).

---

## 7. Explicitly Left to the Builder

- Exact internal helper decomposition inside `gapu_psp13.c`, `gapu_smu13.c`, and `test_sim_bringup.c`.
- Exact numeric struct field offsets inside each of the 21 Apple `_smu_*` callbacks, `_psp_hw_init` `hwOut` handlers, `AMDRadeonX6000` VCN submit/doorbell symbol, and MMHUB AGP/GART configuration, extracted directly from `25G332` disassembly during Tracks 1–2.
- Exact HPD interrupt `client_id` / `src_id` values cross-checked against `25G332` `AMDRadeonX6000Framebuffer` / MIT DCN 3.1.5 headers during Track 3.
- Exact atomic commit boundaries on local `main`.
