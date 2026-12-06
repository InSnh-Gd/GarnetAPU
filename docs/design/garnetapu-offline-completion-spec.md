# GarnetAPU — Offline Full-Stack Completion Specification (Phase 1A + 1B + 2, 100% BootKC)

- **Status:** Approved v1.1 (Builder-Check Reconciled)
- **Date:** 2026-12-07
- **Parent Architecture:** [`garnetapu-610m-design.md`](./garnetapu-610m-design.md)
- **Baseline Commit:** `85e8978` (dynamic x86_64 ABI probes + multi-GPU/UMA/VFCT/installer generality hardening)

---

## 1. Intent & Why

Physical AM5 bare-metal testing is temporarily deferred. This specification defines a self-contained **parallel `/swarm` offline engineering sprint** finishing every component across **Phase 1A, Phase 1B, and Phase 2** that can be authored, cross-compiled, and rigorously host-verified without live hardware—so that when physical testing resumes, Mode 1, Mode 2, Mode 3 (including full CRTC/DMCUB/AtomBIOS modesetting & opt-in Advanced DCN), Metal/GL/VCN, full AV1/VP9 `RDECODE` MediaExtension, and S3 Power Management can be tested together in one structured pass.

During pre-design KC inspection (`25G332`), one critical hidden Phase 1A blocker surfaced: because `GarnetAPU` declines Apple's `AMDRadeonX6000Framebuffer` (`AmdGpuWrangler`), `AMDRadeonX6000` routes **all** GPU EOP timestamp, VCN, and VM-fault interrupts through `AmdTtlServices::icmRegisterInterrupt` into our `icmCallbacks`. Replacing the temporary stub with a real MIT **IH 5.2 hardware Interrupt Controller Manager (ICM)** is therefore a P0 Phase 1A foundation reused cleanly by Phase 1B Mode 3 VBL/HPD interrupts.

---

## 2. Settled Design Decisions (`[User Decision]` vs `[Agent Call]`)

| ID | Decision | Origin |
|---|---|---|
| **S1** | **Full Offline Scope:** Execute all offline-completable workstreams across **Phase 1A + Phase 1B + Phase 2** in parallel via `/swarm`, deferring only physical hardware/live-userspace validation. | `[User Decision]` (Q1) |
| **S2** | **Real MIT IH 5.2 Hardware ICM:** Build a real IH 5.2 hardware interrupt ring + MSI `IOFilterInterruptEventSource` + MMIO `IH_RB_WPTR` + `clflush` 32-byte IV dispatcher inside `GarnetAPU.kext` implementing Apple's verified 32-byte `_IofbIcmRegisterInterruptInput` contract for `AMDRadeonX6000` EOP/VCN/VM-fault callbacks and Phase 1B DCN VBL/HPD interrupts. Provide `-gapunoih` fallback kill-switch. | `[User Decision]` (Q2) |
| **S3** | **100% BootKC Single-Kext Architecture (Even Without SIP):** All modes (Mode 1 `headless`, Mode 2 `vfb`, Phase 1B Mode 3 `display`) run exclusively from BootKC `GarnetAPU.kext` (`EFI/OC/Kexts/`) regardless of SIP posture. Zero `/Library/Extensions` AuxKC kext is shipped or maintained. | `[User Decision]` (Q3) |
| **S4** | **Mode 3 Activation Guardrail:** Phase 1B Mode 3 (`DCN 3.1.5 / 3.1.6`) requires explicit `gapumode=display` opt-in (`gapumode=auto` stays safely on Mode 1/2 until real monitor bring-up). If zero GOP-active OTG/physical sinks are detected, Mode 3 fails closed cleanly to Mode 2 `vfb` / Mode 1 `headless`. | `[User Decision]` (Q3) |
| **S5** | **Retire Legacy `src/fbkext/` & `--legacy-auxkc`:** Move shared `agdc.{hpp,cpp}` into `src/plugin/display/`, delete `src/fbkext/`, drop `fbkext` from `Makefile` and `--legacy-auxkc` from `tools/install.sh` (keeping `--restore` cleanup for any historical `/L/E/AMDGarnetAPUFramebuffer.kext`), and update `README.md` + parent design doc to 100% BootKC single-kext. | `[User Decision]` (Q4) |
| **S6** | **Verified Userspace Audit (Read-Only SSH Allowed) + Dynamic Backend 2:** Strictly **read-only** SSH inspection of the remote Tahoe `25G332` host is allowed to capture real `SPDisplaysReporter.spreporter`, `AppleGVA.framework`, and `AMDRadeonVADriver2` facts (zero kext installs, zero ESP/`config.plist` edits, zero reboots). Never embed unverified/guessed byte signatures; add `AMDRadeonVADriver2` / `AppleGVA` / `SPDisplaysReporter` logic strictly from read-only verified captures (keeping any unverified slot fail-closed). Upgrade Backend 2 (`gapuumd=vm`) to dynamic `TASK_DYLD_INFO` / `dyld_all_image_infos` + 64-bit Mach-O `__TEXT` scanning (eliminating hardcoded `25G332` VA `0x7FFB1125CE50` and covering both `GLDriver` & `MTLDriver`). Publish clean pure-IORegistry iGPU properties (`AAPL,slot-name = "Built In"`, `built-in = <00>`, `gapugva` arbitration) + optional `tools/install.sh --apply-gva-defaults` helper. | `[User Decision]` (Q5 + SSH rule) |
| **S7** | **Phase 2 Kernel Gates:** **S3 Power Management** and **VCN MediaExtension `IOUserClient`** (`AMDGarnetAPUVcnUserClient`, serialized by `vcnLock`) are **enabled by default** with kill-switches `-gapunopm` and `-gapunomediaext`. **Advanced DCN** stays **opt-in via `gapudcnadv=1`**. | `[User Decision]` (Q6) |
| **S8** | **Full AV1/VP9 `RDECODE` Hardware Decode Pipeline:** Build complete Linux MIT `vcn_v3_0` AV1 & VP9 `RDECODE` message packet packing (`rvcn_dec_message_{av1,vp9}` + `RDECODE_IB_PARAM_*`), DPB reference-frame management, `IOSurface`/shared-buffer UAPI + 44-bit DMA mapping, and VCN 3.1.x ring/RB/doorbell submission inside `AMDGarnetAPUVcnUserClient` + `src/mediaext/` (with fail-closed fallback returning `MEErrorUnsupportedFeature` if `vcnHealthy == false`, `-gapunomediaext`, or ring unavailable at runtime). | `[User Decision]` (B1) |
| **S9** | **Mode 3 Scanout vs. Mechanism B Isolation:** Force all display/scanout allocations into the lower real-UMA pool (`+0x68`) in `shared_ram.cpp`, and validate/reject upper Mechanism B virtual MC addresses in Mode 3 `'amtr'`—retaining Mechanism B multi-GB VRAM while preventing DCHUB/MMHUB VMID 0 VM faults. | `[User Decision]` (B2) |
| **S10** | **Full Mode 3 CRTC/Clock Modesetting & `gapudcnadv=1` Hardware Register Paths:** Implement real DCN 3.1.5/3.1.6 OTG timing reprogramming + DMCUB mailbox / AtomBIOS pixel-clock & CRTC programming (using fast HUBP/DPP scaling when target fits GOP timing and full CRTC re-timing on mode/refresh changes under `gapumode=display`), plus real hardware MMIO/AUX/SCDC/HDAU register programming for DSC 1.2a PPS/encoder, HDMI 2.1 FRL SCDC/PHY, DP 1.4 cold link training (DPCD CR+EQ + DIO/PHY), and HDAU/Azalia ELD under `gapudcnadv=1`. | `[User Decision]` (B3) |
| **S11** | **Single SDMA Root-Cause Remap:** Hook `AMDRadeonX6000_AMDHardware::getHWChannel(eAMD_HW_ENGINE_TYPE, eAMD_HW_RING_TYPE)` (verified shared callee on `25G332`) to remap `engine == 2` (SDMA1) → `engine = 1` (SDMA0) on owned 610M devices only. | `[Agent Call]` |
| **S12** | **S3 Sibling Ordering & Display-Sleep Separation:** Hook `AMDRadeonX6000_AMDGraphicsAccelerator::{internalDidSleep,internalDidWake}` and `AMDHardware::willWake` (verified present in `25G332` KC) so IH 5.2 suspends strictly *after* `AMDRadeonX6000` drains EOP/VCN queues on sleep and restarts *before* post-wake GPU work (replaying GC/SDMA golden regs, MMHUB ADM bit, and SMU `DisallowGfxOff`). Keep `AMDGarnetAPUBootDisplayController::setPowerState()` scoped strictly to display OTG/HUBP save/restore so Display Sleep never kills headless Metal/VCN. Do **not** emit unverified desktop S0ix SMU mailbox commands (`PrepareMp1ForS0ix`/`AllowGfxOff`). | `[Agent Call]` (Builder Check #4) |
| **S13** | **Deadlock-Free Allocation Recovery & `gapudcc`:** On `AMDHWMemory::allocateLargeBlocks` / `allocateNonContiguous` failure on owned 610M, use **dual-pool fallback** (retry alternate pool when non-scanout flags permit) + **asynchronous** `vtrim` timer wake via `thread_call` (zero synchronous `vtrim` re-entry under `AMDHWMemory` locks). Add `gapudcc=0\|1` (default `1`; `0` forces `determineMaskMemoryAllocBytesForDccAddr2` to return `0`). | `[Agent Call]` (Builder Check #5) |
| **S14** | **Backend 2 Lazy-`dlopen` Trigger Point:** When opt-in Backend 2 (`gapuumd=vm`) is explicitly selected, install an Optional hook on `IOGraphicsAccelerator2::newUserClient` filtered strictly to `GapuPciOwner::findByAccel(this)` (zero touch on Garnet/NullMoth, zero hook installed in default Backend 1), firing right after `GLDriver`/`MTLDriver` is `dlopen()`'d and before surface allocation. | `[Agent Call]` (Builder Check #6) |
| **S15** | **MediaExtension Build Isolation & Deterministic Fuzzing:** Keep `src/mediaext/` as a standalone macOS Xcode/Clang sub-project sharing pure-C `src/common/gapu_vcn_uapi.h`, `gapu_codec_parse.{h,c}`, and `gapu_vcn_rdecode.{h,c}` (100% host-tested under Linux ASan/UBSan). Ship deterministic fuzz harness `tests/fuzz_parsers.c` (`make fuzz` + fast subset in `make test`). | `[Agent Call]` |

---

## 3. Goals, Non-Goals, Anti-Goals & Constraints

### Goals
1. **Complete Phase 1A offline:** Real IH 5.2 ICM, single-SDMA channel remap, MMHUB `ENABLE_ADVANCED_DRIVER_MODEL` + reset/resume golden register replay, Shared-RAM scanout-lower enforcement + dual-pool fallback + `gapudcc` toggle, dynamic Backend 2 UMD Mach-O scanner (`newUserClient` trigger), `"Built In"` slot-name + GVA defaults helper, and 100% BootKC single-kext retirement of `src/fbkext/`.
2. **Complete Phase 1B Mode 3 DCN 3.1.5/3.1.6 stack in BootKC (`gapumode=display`):** Pure-C DCN/EDID/DisplayID/Gamma/PWM/DMCUB/AtomBIOS core + kernel `GapuDcn31` driver wired into `AMDGarnetAPUBootDisplayController` and `fb_latebind` (single/dual-head, `'amtr'` HUBP flip with lower-UMA validation & pending-flip deferral, HW VBL via IH 5.2 ICM, HW Gamma LUT, AUX/DDC EDID read, eDP PWM backlight, HUBP/DPP scaling + full OTG/DMCUB/AtomBIOS CRTC re-timing).
3. **Complete Phase 2 offline implementations:**
   - Full SIP-clean AV1/VP9 `MediaExtension` (`src/mediaext/`) + pure-C AV1/VP9 syntax parser & `vcn_v3_0` `RDECODE` hardware packet/DPB builder (`src/common/gapu_codec_parse.{h,c}`, `gapu_vcn_rdecode.{h,c}`, `gapu_vcn_uapi.h`) + `AMDGarnetAPUVcnUserClient` kernel DMA/ring bridge (`vcnLock`-serialized, default ON, `-gapunomediaext` kill-switch).
   - S3 Power Management (`GapuPowerMgr`: `AMDRadeonX6000` sleep/wake hooks + `AMDGarnetAPUBootDisplayController` `PMinit`/`setPowerState`, default ON, `-gapunopm` kill-switch).
   - Advanced DCN (`src/common/gapu_dcn_adv.{h,c}` + MMIO/AUX/SCDC/HDAU wiring in `dcn31_adv.{hpp,cpp}` behind `gapudcnadv=1`): DSC 1.2a PPS/encoder, HDMI 2.1 FRL SCDC/PHY, DP 1.4 cold link training (DPCD CR+EQ + DIO/PHY), and HDAU/Azalia ELD programming.
   - macOS 15 Sequoia multi-OS readiness in `tools/kc-audit.py` and ABI probe matrix tests.
4. **100% verified offline builds:** GCC + Clang host tests (ASan/UBSan + `-Wall -Wextra -Werror -Wpedantic`), deterministic fuzz pass, `GarnetAPU.kext` (`EMBED_FW=1`) zero-warning cross-compilation (`-Wframe-larger-than=3072`), 100% `BootKC + Lilu` import check, 100% `25G332` KC symbol & live ABI probe check, `bash -n` / `--dry-run`, and `tools/check-hygiene.sh`.

### Non-Goals & Anti-Goals
- **Zero remote deployments or reboots:** Strictly **read-only** SSH inspection/audits on the remote Tahoe `25G332` host are allowed (e.g., inspecting `SPDisplaysReporter`, `AppleGVA`, `AMDRadeonVADriver2`, `ioreg`, or compiling userspace probes in `/tmp` without loading kexts). **Never** install kexts, **never** modify ESP/`config.plist`/NVRAM, and **never** reboot the remote test host.
- **Zero guessed userspace signatures:** Only wire userspace patterns/properties directly confirmed by read-only Tahoe `25G332` inspection; keep anything unverified fail-closed.
- **Zero AuxKC or `IONDRVSupport`:** Never re-introduce `/Library/Extensions` kexts.
- **Zero repo hygiene violations:** Never commit private IPs, usernames, bench UUIDs, firmware blobs, Apple binaries, or push to remotes.

---

## 4. Technical Contracts & Architecture Details

### 4.1 MIT IH 5.2 Hardware ICM (`src/common/gapu_ih52.*` + `src/plugin/hw_ip/ih52_icm.*`)
Verified from `25G332` `AmdTtlServices::icmRegisterInterrupt` (`0xc320cf0`) & `AMDRadeonX6000Framebuffer::__Z20ttlRegisterInterrupt` (`0xbf6c8bd`):
- **`_IofbIcmRegisterInterruptInput` (32 bytes):**
  - `+0x00` (`uint32_t`): `interruptId`
  - `+0x04` (`uint32_t`): `subIndex` / `flags`
  - `+0x08` (`void *`): `aux`
  - `+0x10` (`void *`): `callback`
  - `+0x18` (`void *`): `context`
- **`_IofbIcmRegisterInterruptOutput`:** `*outHandle = slotPtr` (passed back in `*(void **)in` on `unregisterInterrupt`).
- **Hardware Ring (OSSSYS seg0 from IP Discovery):**
  - 44-bit DMA physically contiguous 64 KiB ring (2048 × 32-byte IV entries), configured via `IH_RB_CNTL`, `IH_RB_BASE`, `IH_RB_BASE_HI`, `IH_RB_RPTR`, `IH_RB_WPTR`, `IH_RB_WPTR_ADDR_LO/HI`, `IH_DOORBELL_RPTR`.
  - PCI MSI `IOFilterInterruptEventSource` on `IOPCIDevice` workloop; ISR/handler **always reads MMIO `IH_RB_WPTR`** and executes `clflush` on every consumed 32-byte IV cache line before decoding `client_id` (`[7:0]`), `src_id` (`[15:8]`), `ring_id` (`[23:16]`), `vmid` (`[27:24]`), and `src_data[0..3]`.
  - Dispatches EOP / VCN / VM-fault IVs to registered Apple ICM callbacks and DCN VBL / HPD IVs to Mode 3 `GapuDcn31` listeners. `-gapunoih` falls back cleanly to non-blocking stub.

### 4.2 Single SDMA Remap, MMHUB ADM & S3 Power Management (`gc_golden.cpp`, `power_mgr.*`)
- Hook `__ZN26AMDRadeonX6000_AMDHardware12getHWChannelE20_eAMD_HW_ENGINE_TYPE18_eAMD_HW_RING_TYPE`: on owned 610M (`findByHw(hw)` / `currentOwnedDevice()`), remap `engine == 2` → `engine = 1`.
- Hook `_mmhub_2_3_0_initialize_registers`: post-hook ensures `MMMC_VM_MX_L1_TLB_CNTL` (`mmhubSeg1Base + 0x8F3`) bit 6 (`ENABLE_ADVANCED_DRIVER_MODEL`) is set.
- Hook `__ZN32AMDRadeonX6000_AMDAccelCPContext13setGPURestartEv` and `_psp_full_asic_reset`: replay golden registers (`GB_ADDR_CONFIG = 0x42`, `GL2C_ADDR_MATCH_MASK = 0xFFFFFFF3`, `SDMA0_GB_ADDR_CONFIG`) + MMHUB ADM bit + SMU `DisallowGfxOff`.
- **S3 Power Management (`GapuPowerMgr`, default ON, `-gapunopm` kill-switch):**
  - Hook `AMDRadeonX6000_AMDGraphicsAccelerator::internalDidSleep` → suspend IH 5.2 ring strictly *after* `AMDRadeonX6000` finishes draining queues.
  - Hook `AMDRadeonX6000_AMDGraphicsAccelerator::internalDidWake` & `AMDHardware::willWake` → restart IH 5.2 ring, replay golden regs + MMHUB ADM bit + SMU `DisallowGfxOff` *before* post-wake GPU submission.
  - Wire `PMinit()` + `registerPowerDriver()` + `setPowerState()` on `AMDGarnetAPUBootDisplayController` strictly for display-plane OTG/HUBP snapshot & restore (never shutting down IH 5.2 on display-only sleep).

### 4.3 Shared-RAM Scanout Protection, Dual-Pool Recovery & Dynamic Backend 2
- **Scanout Lower-UMA Enforcement (`S9`):** Detect scanout/display-flagged allocations in `AMDHWMemory::allocateLargeBlocks` / `allocateNonContiguous` / `AMDAccelVidMemory::allocPhysical` on owned 610M and keep them strictly in the CPU-visible lower UMA pool (`+0x68`). In Mode 3 `'amtr'`, verify target surface physical/MC address lies inside `[mcBase, mcBase + real_uma_bytes)` and reject upper Mechanism B addresses cleanly.
- **Deadlock-Free Dual-Pool Fallback (`S13`):** On allocation failure in `allocateLargeBlocks` / `allocateNonContiguous` for non-scanout resources, retry against the alternate pool if flags permit and trigger an *asynchronous* `GapuVtrim::triggerSoon()` wakeup (zero synchronous re-entry under `AMDHWMemory` locks).
- **`gapudcc=0|1`:** Hook `AMDAccelResourceAddr2::determineMaskMemoryAllocBytesForDccAddr2`; when `gapudcc=0` on owned 610M, set `*outSize = inSize` and return `0`.
- **Dynamic Backend 2 (`S6`, `S14`):** Pure-C `src/common/gapu_macho_scan.{h,c}` parses 64-bit Mach-O headers & `LC_SEGMENT_64(__TEXT)` + `dyld_all_image_infos`. When `gapuumd=vm` is explicitly set, hook `IOGraphicsAccelerator2::newUserClient` filtered strictly to `GapuPciOwner::findByAccel(this)`, locate `AMDRadeonX6000GLDriver` and `AMDRadeonX6000MTLDriver` `__TEXT` ranges dynamically in the caller's `vm_map_t`, match `kGfx10PipeBankXorFind` + `kGfx10PipeBankXorMask`, and patch in-place with strict verify-before-write. Delete the hardcoded `25G332` VA.
- **iGPU Identity:** Set `AAPL,slot-name = "Built In"` in `pci_owner.cpp`; add optional `--apply-gva-defaults` to `tools/install.sh` (pure userspace `com.apple.AppleGVA` helper, zero binary patches).

### 4.4 100% BootKC Display Stack: Mode 3 DCN 3.1.5/3.1.6 & Advanced DCN (`S3`, `S4`, `S5`, `S10`)
- **Retire `src/fbkext/`:** Move `agdc.{hpp,cpp}` → `src/plugin/display/agdc.{hpp,cpp}`, delete `src/fbkext/`, clean `Makefile`, `src/plugin/Makefile`, and `tools/install.sh`.
- **Pure-C DCN Core (`src/common/gapu_dcn.{h,c}`):**
  - Verified DCN 3.1.5 / 3.1.6 register offsets relative to `DMU` seg2 base: OTG0/1 timing/control/VBL, HUBP0/1 primary surface address/pitch/tiling/flip control, DPP scaling & 10-bit 256-entry RGAM LUT, DP AUX channel SW mailbox, DMCUB inbound/outbound mailbox + AtomBIOS command descriptors, and eDP `BL0_PWM` registers.
  - Full EDID 1.4 + CEA-861 + DisplayID 1.3 parser, timing ladder builder, HUBP/DPP scaling & pitch math, 10-bit Gamma LUT encoder, and PWM duty-cycle converter.
- **Pure-C Advanced DCN (`src/common/gapu_dcn_adv.{h,c}`):**
  - DSC 1.2a PPS 128-byte packet & RC parameter builder, HDMI 2.1 FRL rate/lane selector (3/6/8/10/12 Gbps) & SCDC register table, DP 1.4 CR+EQ link-training state machine (DPCD 0x100–0x206), and HDAU/Azalia ELD v2 packet builder.
- **BootKC Kernel Display Driver (`src/plugin/display/dcn31.{hpp,cpp}`, `dcn31_adv.{hpp,cpp}`, `display_controller.{hpp,cpp}`, `fb_latebind.cpp`):**
  - Mode 3 (`gapumode=display`) probes DMU OTG0/1 + AUX/DDC EDID/HPD; spawns 1–2 1-hop `AMDGarnetAPUFramebuffer` heads (fails closed to Mode 2/1 if 0 heads).
  - `'amtr'` executes real HUBP primary surface flip with lower-UMA address check + pending-flip deferral; HW VBL IRQ registered via IH 5.2 ICM (timer fallback if `-gapunoih`); `setGammaTable` programs DPP RGAM LUT; eDP head exposes PWM backlight control.
  - `setDisplayMode()` uses HUBP/DPP scaling when target matches GOP link timing, and executes full OTG timing + DMCUB/AtomBIOS pixel-clock & CRTC programming on native timing/refresh changes.
  - Under `gapudcnadv=1`, `dcn31_adv.cpp` executes real hardware MMIO/AUX/SCDC/HDAU register programming for DSC 1.2a, HDMI 2.1 FRL, DP 1.4 cold link training, and HDAU Azalia ELD.

### 4.5 Phase 2 Full AV1/VP9 `RDECODE` MediaExtension (`S7`, `S8`, `S15`)
- **Shared Pure-C Codec & `RDECODE` Core:**
  - `src/common/gapu_vcn_uapi.h`: versioned (`v1`) IOKit `IOUserClient` selector & struct ABI supporting session create/destroy, capability query, `IOSurface`/DMA buffer registration, DPB slot management, and AV1/VP9 frame decode submission + fence wait.
  - `src/common/gapu_codec_parse.{h,c}`: full-syntax AV1 OBU parser (`OBU_SEQUENCE_HEADER`, `OBU_FRAME_HEADER`, `OBU_TILE_GROUP`, `OBU_FRAME`, tile offsets/sizes, quantization/loopfilter/CDEF/LR/ref-frame indices) and VP9 superframe + uncompressed header parser (profile 0–3, color config, ref frames, loopfilter/quant/segmentation/tile cols-rows).
  - `src/common/gapu_vcn_rdecode.{h,c}`: MIT Linux `vcn_v3_0` / `amdgpu_vcn.h` compliant `rvcn_dec_message_header_t`, `rvcn_dec_message_create_t`, `rvcn_dec_message_decode_t`, `rvcn_dec_message_av1_t`, `rvcn_dec_message_vp9_t`, `rvcn_dec_message_index_t`, and DPB reference-slot lifecycle manager + VCN 3.1.x IB/RB command packet emitter (`RDECODE_IB_PARAM_DECODE_BUFFER`).
- **Kernel `IOUserClient` (`src/plugin/vcn/vcn_userclient.{hpp,cpp}`):**
  - `AMDGarnetAPUVcnUserClient` created via `AMDGarnetAPUBootDisplayController::newUserClient`, serialized under `GapuVcn3`'s `vcnLock`.
  - Maps caller bitstream & output `IOMemoryDescriptor` buffers via 44-bit `IODMACommand` (`< 16 TiB`), powers/boosts VCN via `GapuSmu13::powerGateVcn` / `setVcnMinClockMHz`, packs & submits `RDECODE` IB packets to VCN 3.1.x RB/doorbell with bounded fence wait, and fails closed cleanly if `!vcnHealthy` or `-gapunomediaext` or `-gapunovcn`.
- **Userspace `MediaExtension` (`src/mediaext/`):**
  - `GarnetAPU.app` host + `GarnetAPUVideoDecoder.appex` (`MEVideoDecoderExtension` + `MEVideoDecoder` for `av01` and `vp09`), parsing frames with `gapu_codec_parse.c`, managing `CVPixelBuffer`/`IOSurface` output pools, driving `AMDGarnetAPUVcnUserClient` via IOKit, and failing closed (`MEErrorUnsupportedFeature`) when hardware VCN decode is unavailable. Includes `Info.plist`, `entitlements`, and macOS `Makefile`.

### 4.6 Sequoia Multi-OS Readiness, Testing & Documentation
- Extend `tools/kc-audit.py` with `--os {tahoe,sequoia}` profile support and structured JSON diffing.
- Expand `tests/test_common.c` with unit tests for IH 5.2, Mach-O scanner, DCN 3.1.5/3.1.6 (HUBP/DPP/OTG/EDID/DisplayID/Gamma/PWM/DMCUB), Advanced DCN (DSC/FRL/DP-LT/ELD), AV1/VP9 syntax parser & `RDECODE` packet/DPB builder, and AGDC multi-head state machine.
- Add `tests/fuzz_parsers.c` (deterministic ASan/UBSan fuzz & malformed-input harness across all binary parsers).
- Update `README.md`, `docs/design/garnetapu-610m-design.md`, and `docs/research/phase0-tahoe26-audit.md` to 100% single-kext BootKC v5.0 architecture.

---

## 5. Parallel `/swarm` Execution Tracks & Disjoint File Ownership

Each author worker runs in its own `workspace: "share"` working copy with strictly disjoint file ownership; `verifier` runs continuously in `inherit` workspace reviewing diffs, running GCC/Clang ASan/UBSan + fuzzing + macOS kext cross-compile + live `25G332` KC symbol/ABI verification; `monitor` guards against stalls.

| Worker | Track | Disjoint Owned Files |
|---|---|---|
| `ih-power` | T1: IH 5.2 ICM + Single SDMA + Reset/MMHUB + S3 PM | `src/common/gapu_ih52.{h,c}`, `src/plugin/hw_ip/ih52_icm.{hpp,cpp}`, `src/plugin/hw_ip/gc_golden.{hpp,cpp}`, `src/plugin/hw_ip/ip_discovery.cpp` (ICM hookup), `src/plugin/power/power_mgr.{hpp,cpp}` |
| `mem-umd` | T2: Shared-RAM Scanout/Dual-Pool/DCC + Dynamic Backend 2 + iGPU/GVA | `src/common/gapu_macho_scan.{h,c}`, `src/plugin/mem/shared_ram.{hpp,cpp}`, `src/plugin/mem/vtrim.{hpp,cpp}`, `src/plugin/umd/cs_patch.{hpp,cpp}`, `src/plugin/pci_owner.cpp` |
| `dcn-display` | T3: BootKC Cleanup + Mode 3 DCN 3.1.5/3.1.6 + Advanced DCN | Delete `src/fbkext/`, add `src/plugin/display/agdc.{hpp,cpp}`, `src/common/gapu_dcn.{h,c}`, `src/common/gapu_dcn_adv.{h,c}`, `src/plugin/display/dcn31.{hpp,cpp}`, `src/plugin/display/dcn31_adv.{hpp,cpp}`, update `display_controller.{hpp,cpp}` & `fb_latebind.cpp` |
| `vcn-mediaext` | T4: Full AV1/VP9 `RDECODE` + `IOUserClient` + `src/mediaext/` | `src/common/gapu_vcn_uapi.h`, `src/common/gapu_codec_parse.{h,c}`, `src/common/gapu_vcn_rdecode.{h,c}`, `src/plugin/vcn/vcn3.{hpp,cpp}`, `src/plugin/vcn/vcn_userclient.{hpp,cpp}`, `src/mediaext/*` |
| `integrator` | T5: Contract/Boot-Args/Build/Installer/Sequoia/Tests/Fuzz/Docs (lands after T1–T4 merge cleanly) | `src/common/gapu_contract.h`, `src/common/gapu_mode.{h,c}`, `src/plugin/mode_policy.{hpp,cpp}`, `src/plugin/kern_start.cpp`, `Makefile`, `src/plugin/Makefile`, `tools/install.sh`, `tools/kc-audit.py`, `tests/test_common.c`, `tests/fuzz_parsers.c`, `README.md`, `docs/*` |
| `verifier` | Continuous QA & Re-Audit (Read-only) | Reviews every worker's diff, runs GCC/Clang tests + fuzzing + `GarnetAPU.kext` (`EMBED_FW=1`) cross-build + `BootKC`/`SystemKC` symbol & live ABI probe audit + `check-hygiene.sh` |
| `monitor` | Swarm Stall Monitor | Loaded from `swarm_monitor` skill |

---

## 6. Verification Gates (All Offline)

1. `make CC=gcc test` and `make CC=clang test` (ASan + UBSan + `-Wall -Wextra -Werror -Wpedantic`), including all new common unit tests (`ih52`, `macho_scan`, `dcn`, `dcn_adv`, `codec_parse`, `vcn_rdecode`, `agdc`) and fast deterministic fuzz pass (`tests/fuzz_parsers.c`).
2. `make CC=clang fuzz` (extended deterministic malformed-input fuzz sweep with 0 ASan/UBSan findings).
3. `GarnetAPU.kext` (`EMBED_FW=1`) clean macOS cross-compilation with zero warnings and `-Wframe-larger-than=3072`.
4. `100%` `BootKernelExtensions.kc + Lilu` undefined import check (zero missing symbols, zero `IOGraphicsFamily`/`IONDRVSupport` static links).
5. `100%` `SystemKernelExtensions.kc` (`25G332`) dynamic hook/probe symbol check + live C ABI probe verification across all probes.
6. `bash -n tools/*.sh`, `tools/install.sh --dry-run`, `tools/kc-audit.py --check-lock`, `tools/kc-audit.py --os sequoia --checklist`, and `tools/check-hygiene.sh` passing across all tracked files.

---

## 7. Explicitly Left to the Builder

- Exact internal helper decomposition inside each track's `.c`/`.cpp` files.
- Exact Apple TTL `interruptId` → `(client_id, src_id)` numeric lookup values cross-checked directly from `25G332` `AMDRadeonX6000Framebuffer` / `AMDRadeonX6000HWLibs` disassembly during Track 1.
- Exact `IOPCIDevice` MSI interrupt index discovery (`getInterruptType` loop picking `kIOInterruptTypePCIMessaged`) inside `ih52_icm.cpp`.
- Exact commit granularity on local `main` (atomic commits per logical track/integration milestone, never pushed).
