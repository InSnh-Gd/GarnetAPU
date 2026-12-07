# Testing and hardware verification plan

## Current verification status

| Layer | Status | Scope |
|---|---|---|
| Host unit tests, mock-HW bring-up sim, fuzzing (`gcc` + `clang`, ASan/UBSan) | Passing offline | `tests/test_common.c`, `tests/test_sim_bringup.c`, `tests/fuzz_parsers.c` (20,000 iterations) |
| Darwin `GarnetAPU.kext` build (`EMBED_FW=1`, `-Werror`, `-Wframe-larger-than=3072`) | Passing offline | Clean single-kext build with embedded `gc_10_3_6` firmware |
| Offline kernel cache and hook audit (`tools/audit-kext.py`, `tools/kc-audit.py`) | Passing offline | Verified against macOS 26 Tahoe (`25G332`) BootKC + SysKC: 74 hook sites (68 unique), 0 unguarded 6-byte PIC hazards, 0 SysKC static imports, Lilu trampoline pool 1503 B (< 3072 B) |
| Repository hygiene (`tools/check-hygiene.sh`) | Passing offline | No forbidden binaries, local paths, IPs, or bench UUIDs tracked |
| Bare-metal AM5 Radeon 610M verification | **UNTESTED / RELEASE-BLOCKING** | Deferred; complete all stages below before any release |
| Secondary platforms (Mendocino `1002:1506`, macOS 15 Sequoia) | **UNTESTED / RELEASE-BLOCKING** | Deferred; verify after primary AM5 Tahoe sign-off |

## Offline test commands

Run these before every commit:

```bash
make CC=gcc test
make CC=clang test
make CC=clang fuzz
python3 tools/kc-audit.py --check-lock
bash tools/check-hygiene.sh
! grep -rn "routeMultiple(" src/plugin/
```

When macOS kernel caches are available, also rebuild `GarnetAPU.kext` with `EMBED_FW=1` and run:

```bash
make audit-kext KC_DIR=/path/to/kc/dir
python3 tools/kc-audit.py --scan-binary /path/to/kc/dir/SystemKernelExtensions.kc
```

## Deferred bare-metal hardware test plan (`UNTESTED / RELEASE-BLOCKING`)

Bare-metal testing on the AM5 host is postponed. When hardware testing resumes, execute the stages strictly in order. Do not skip Stage 0 or Stage 1, and keep a tested OpenCore `-gapuoff` rescue entry ready on the ESP before every reboot.

### Pre-flight safety checklist

Before touching the test machine:

- [ ] Confirm `GarnetAPU.kext` built from the exact current commit (`EMBED_FW=1`) passes `make audit-kext` with 0 failures.
- [ ] Run `tools/install.sh --verify-full-sip` on the target macOS host and record the baseline security posture (`csrutil status`, `csrutil authenticated-root status`, `SecureBootModel`, active companion GPU).
- [ ] Verify an unmodified ESP backup exists (`EFI/OC/config.plist.garnetapu-pre` once staged; never touch Garnet's `config.plist.garnet-pre-garnet`, `GarnetRecover.efi`, or `/Library/NullMoth`).
- [ ] Confirm an OpenCore boot entry or picker shortcut with `-gapuoff` is available for immediate recovery.
- [ ] Verify BIOS UMA frame buffer size (record exact MB, default test target 512 MiB).

### Stage 0: read-only hardware probe (`-gapuprobe`)

Goal: collect real silicon registers, ACPI `VFCT`, IP Discovery table, and GOP state with zero Apple kext hooks and zero MMIO/NVRAM writes.

- [ ] Stage `GarnetAPU.kext` with `--boot-args "-gapuprobe"` using `tools/install.sh --install-efi`.
- [ ] Reboot and confirm clean boot into macOS desktop/SSH with zero panics.
- [ ] Run `bash tools/probe-collect.sh` and archive the output outside the git repo.
- [ ] Verify published `GapuProbe,*` IORegistry properties:
  - [ ] `GapuProbe,VendorID` = `0x1002`, `GapuProbe,DeviceID` = `0x164E` or `0x13C0` (or `0x1506` on Mendocino), real `RevisionID`.
  - [ ] `GapuProbe,BAR0Phys/Size`, `BAR2Phys/Size`, `BAR5Phys/Size`, `ConfigMemsizeMB`, `GcmcVmFbOffset`, `GcmcVmFbLocBase/Top`.
  - [ ] `GapuProbe,IpDiscoverySig` valid and non-empty `IpDiscoveryRaw` matching expected GC/PSP/SMU/SDMA/VCN/DCN/MMHUB/IH versions.
  - [ ] `GapuProbe,VFCTStatus` valid and `VFCTRomLength > 0` (confirm ACPI `VFCT` extraction works without manual VBIOS dump).
  - [ ] `GapuProbe,DcnGopActiveMask` recorded (confirms whether BIOS lit UEFI GOP on 610M).
- [ ] Run `bash tools/audit-userspace-macos.sh` if the macOS build differs from `25G332`, and verify `HwlComputePipeBankXor` prologue matches across `AMDRadeonX6000MTLDriver`, `AMDRadeonX6000GLDriver`, and `AMDRadeonVADriver2`.

### Stage 1: minimal headless bring-up and IP A/B triage

Goal: bring up the 610M core (`AMDRadeonX6000` + PSP 13 + SMU 13 + IH 5.2 + GC/SDMA) in Mode 1 (`headless`) with the smallest blast radius first, then remove triage flags one by one.

- [ ] Boot with conservative triage flags first: `gapumode=headless -gapunogtt -gapunovcn -gapunopm gapunogfxoff=1`.
- [ ] Verify 60-second watchdog clears automatically without interactive login (`tools/watchdog.sh --status` reports healthy standby).
- [ ] Inspect `sysctl debug.gapu_status` and `log show` for `GarnetAPU`:
  - [ ] `owned=1`, `failed=0`, `mode=1`, `hwlibs=1`, `hw=1`, `ttl=0x0`.
  - [ ] Native PSP 13 (`psp=native`) completed `LOAD_TOC`, `SETUP_TMR`, `LOAD_ASD`, `LOAD_IP_FW`, and `AUTOLOAD_RLC`, and skipped `DMCUB`.
  - [ ] Native SMU 13 completed all 21 callbacks and `TransferTableSmu2Dram` without mailbox timeout.
  - [ ] IH 5.2 hardware ICM active (no IRQ storm, no `0xFFFFFFFF` disconnect).
- [ ] A/B test fallback switches only if Stage 1 fails or behaves oddly:
  - [ ] Compare `gapupsp=apple` vs default `psp=native`.
  - [ ] Compare `-gapunoih` vs default IH 5.2 hardware ICM.
- [ ] Remove `gapunogfxoff=1` and verify live `AllowGfxOff` passthrough (`gfxoff=allow`) across idle and active load (no freeze on wake from GFXOFF).

### Stage 2: graphics, compute, shared RAM, `vtrim`, and iGPU identity

Goal: verify Metal 3, OpenGL, OpenCL, MPS, UMD tiling (`pipeBankXor=0`), Shared-RAM Mechanism B, `vtrim`, and Full SIP security posture.

- [ ] Remove `-gapunogtt` (keep `gapumode=headless`) and reboot.
- [ ] Confirm Full SIP posture (`tools/install.sh --verify-full-sip`):
  - [ ] `csrutil status` = enabled (`00000000`), `csrutil authenticated-root` = enabled, stock AMFI (`AMFIAnchor` or native), `SecureBootModel=Default`.
- [ ] Build and run `make probes`:
  - [ ] `build/probes/mtl_probe`: verify 610M appears in `MTLCopyAllDevices()` with `isLowPower=YES`, `isHeadless=YES` (Mode 1), `recommendedMaxWorkingSetSize` reflecting virtual VRAM budget (> 512 MiB), and bit-exact compute/render readback.
  - [ ] `build/probes/gl_probe`: verify OpenGL context creation, texture swizzle readback (confirms `HwlComputePipeBankXor = 0` in `AMDRadeonX6000GLDriver`), and zero artifacts.
  - [ ] Run CoreImage / MPS / OpenCL readback checks on the 610M.
- [ ] Verify System Information (`SPDisplaysReporter`): 610M reports `AAPL,slot-name = "Built In"`, correct model name, and dynamic VRAM total.
- [ ] Verify UMD patching counter (`umd_pages > 0` in `debug.gapu_status`), and A/B check `gapudcc=0` vs default `gapudcc=1` for any tiling or compression artifacts on system-RAM textures.
- [ ] Stress-test Shared-RAM Mechanism B + `vtrim` on a 512 MiB BIOS UMA board:
  - [ ] Allocate and thrash a multi-GB GPU working set (> `gapuvtrim` threshold) while monitoring `wired_mb` and `objs` in `debug.gapu_status`.
  - [ ] Verify `vtrim` reclaims orphaned allocations cleanly with 0 panics, 0 UAFs, 0 GPU resets, and bit-exact buffer readback.
  - [ ] Verify `-gapunogtt`, `-gapunovtrim`, and opt-in `gapuumd=vm` behave cleanly when toggled.

### Stage 3: VCN 3.1.2 video decode/encode and AV1/VP9 MediaExtension

Goal: validate hardware H.264/HEVC via Apple's signed `AMDRadeonVADriver2` and hardware AV1/VP9 via `AMDGarnetAPUVcnUserClient` + `GarnetAPUVideoDecoder.appex`.

- [ ] Remove `-gapunovcn` (and optionally run `tools/install.sh --apply-gva-defaults` for standalone/NullMoth tests; pass `gapugva=prefer` when testing alongside Garnet).
- [ ] Verify `vcn=1` in `debug.gapu_status`, `IOGVA*` keys published in IORegistry, and `debug.gapu_vcnboost` transitions (`0`, `1` auto with 3 s decay, `2` always).
- [ ] Run `build/probes/vcn_probe` and real apps (Safari, QuickLook, Preview HEIC, VideoToolbox):
  - [ ] H.264 8-bit hardware decode (1080p and 4K60) with zero Seatbelt hooks and zero frame corruption.
  - [ ] HEVC 8-bit and 10-bit hardware decode + HEIC decoding.
  - [ ] H.264 and HEVC hardware encode under concurrent stress. If `VCN0EncLLQ` stalls or resets on bare metal, verify `gapuvcnenc=0` cleanly decouples encode while keeping decode healthy.
- [ ] Build and register `src/mediaext/` (`make -C src/mediaext register`):
  - [ ] Decode AV1 (8-bit and 10-bit) and VP9 streams through `GarnetAPUVideoDecoder.appex` over `AMDGarnetAPUVcnUserClient`.
  - [ ] Stress-test concurrent AV1/VP9 decode (`MediaExtension`) + H.264/HEVC decode (`AMDRadeonVADriver2`) simultaneously to confirm `GapuVcn3::lockVcn()` and RBC Save/Switch/Restore never corrupt Apple's VCN ring or hang `MMUVD_SCRATCH9`.
- [ ] Test fail-closed flags: `-gapunovcn` (strips `IOGVA*`, no VideoToolbox hang), `-gapunomediaext`, and `-gapunostamppoll`.

### Stage 4: Mode 2 virtual display (`vfb`) and Mode 3 physical DCN display (`display`)

Goal: validate the 1-hop late-bound BootKC framebuffer in both monitorless virtual mode and live physical HDMI/DP/eDP mode.

- [ ] **Mode 2 (`vfb`):**
  - [ ] Boot standalone (or with `-garnetoff` / `-nvoff` on a multi-GPU bench) using `gapumode=auto` (verify auto selects `vfb`) and `gapumode=vfb`.
  - [ ] Confirm unattended pre-login Metal 3 `WindowServer` startup and 60-second watchdog clearance without interactive login.
  - [ ] Connect over VNC / Screen Sharing and switch resolutions (`1920x1080`, `2560x1440`, `3840x2160` HiDPI and LoDPI at 60/120 Hz).
  - [ ] Confirm zero DCN MMIO writes in Mode 2 and non-zero lower-UMA `ATY,fb_offset`.
- [ ] **Mode 3 (`display`, opt-in `gapumode=display`):**
  - [ ] Connect a physical HDMI 2.0 or DisplayPort 1.4 monitor directly to the AM5 motherboard video output and boot with `gapumode=display`.
  - [ ] Confirm fail-closed behavior first with no monitor attached (drops cleanly to Mode 2 `vfb` without black-screen hang).
  - [ ] With physical monitor attached, verify:
    - [ ] Smooth 60/120 Hz Metal 3 compositing and `'amtr'` atomic flips strictly inside lower real-UMA.
    - [ ] Mode switching via DMCUB Inbox1 (`SET_PIXEL_CLOCK`) or safe fallback to HUBP/DPP scaling if DMCUB is inactive.
    - [ ] EDID parsing (native timing, HiDPI scaling, multi-head if two outputs are wired).
    - [ ] IH 5.2 hardware VBL interrupts and physical cable unplug/replug HPD hotplug (`deliverHwHpd`) without panic or deadlock.
    - [ ] Night Shift / 10-bit gamma LUT updates.
    - [ ] On hybrid laptops with eDP: PWM backlight control via `AppleBacklightDisplay`.
    - [ ] Opt-in `gapudcnadv=1`: DSC 1.2a, HDMI 2.1 FRL, DP 1.4 cold link training, and HDAU audio output.

### Stage 5: S3 sleep/wake, GPU reset recovery, and soak testing

- [ ] Remove `-gapunopm` and verify S3 sleep and wake across Mode 1, Mode 2, and Mode 3:
  - [ ] System suspends cleanly after `AMDRadeonX6000` queue drain and IH 5.2 suspend.
  - [ ] System wakes cleanly with golden registers (`GB_ADDR_CONFIG`, `GL2C_ADDR_MATCH_MASK`, MMHUB ADM), IH 5.2, SMU clocks, and display pipes restored.
  - [ ] Display-only sleep in Mode 1 does not kill running headless Metal compute jobs.
- [ ] Trigger a deliberate GPU reset / hang recovery path and confirm golden register replay and clean recovery without 40-second STB deadlock.
- [ ] Run a 30-minute mixed soak workload (Metal + OpenGL + VCN decode + `vtrim` memory churn) with 0 panics, 0 unrecovered resets, and stable memory/thermal telemetry.

### Stage 6: coexistence, watchdog fault injection, rollback, and secondary targets

- [ ] **Garnet RDNA 4 coexistence (Full SIP):**
  - [ ] Both RX 9060 XT (`GarnetMetal`) and 610M (`AMDRadeonX6000MTLDriver`) present in `MTLCopyAllDevices()`.
  - [ ] Zero display theft by 610M in Mode 1; `gapugva=auto` yields GVA to Garnet VCN 5.0.
  - [ ] Trigger Garnet safe boot (`-garnetoff` or `GarnetRecover.efi`) and verify `gapumode=auto` automatically fails over to 610M Mode 2 (`vfb`) + `AppleGVA`.
  - [ ] Run 30-minute dual-GPU mixed load (Garnet rendering + 610M compute/media).
- [ ] **NullMoth v3.2 coexistence (relaxed SIP `0x0A43`):**
  - [ ] Desktop RTX + 610M (no `nmhybrid`): 610M runs Mode 1 (`headless`) + `AppleGVA` + AV1/VP9 `MediaExtension` alongside RTX.
  - [ ] Hybrid mode (`nmhybrid=1..4` without `-nmgopfboff`): verify `GarnetAPUStatus="yielded-to-nmgopfb"`, unspoofed PCI IDs, `NMGopFB` owns BAR0 cleanly, and watchdog stays healthy.
  - [ ] Hybrid mode (`nmhybrid=1..4 -nmgopfboff`): verify GarnetAPU owns 610M while `nvmtl-gpu-policy.txt` works.
  - [ ] Verify failover to 610M Mode 2 (`vfb`) when NullMoth is disabled (`-nvoff`, `nv_disable=1`, `nullmoth-remove`, or `nullmoth-nv-starts >= 2`).
- [ ] **Watchdog, Recovery, and rollback:**
  - [ ] Simulate a parked watchdog counter (`count = 2` in `47415055-6172-4E65-8061-707557646F67:GarnetAPUBootWatchdog`) and confirm `GarnetAPU.kext` parks fail-closed before hooking; confirm `-gapunowatchdog` overrides it.
  - [ ] Boot macOS Recovery and Safe Mode (`-x`) and confirm GarnetAPU remains completely inert.
  - [ ] Run `sudo bash tools/install.sh --restore --esp /Volumes/EFI` and confirm exact restoration of `config.plist.garnetapu-pre` with Garnet and NullMoth files untouched.
- [ ] **Secondary platforms (`UNTESTED / RELEASE-BLOCKING`):**
  - [ ] macOS 15 Sequoia boot and regression pass (Stages 0 through 5).
  - [ ] Mendocino (`1002:1506`, `GC 10.3.7`, `PSP 13.0.8`, `SMU 13.0.8`, `VCN 3.1.1`, `DCN 3.1.6`) bring-up pass (Stages 0 through 5).
