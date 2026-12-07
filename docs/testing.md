# Testing and hardware verification plan

## Current verification status

| Layer | Status | Scope |
| --- | --- | --- |
| Host unit tests, mock-HW bring-up sim, fuzzing (`gcc` + `clang`, ASan/UBSan) | Passing offline | `tests/test_common.c`, `tests/test_sim_bringup.c`, `tests/fuzz_parsers.c` (20,000 iterations) |
| Darwin `GarnetAPU.kext` build (`EMBED_FW=1`, `-Werror`, `-Wframe-larger-than=3072`) | Passing offline | Single-kext build with embedded `gc_10_3_6` and `gc_10_3_7` microcode |
| Offline kernel cache and hook audit (`tools/audit-kext.py`, `tools/kc-audit.py`) | Passing offline | Checked against macOS 26.7.2 (`25G332`) BootKC + SysKC: 74 hook sites (68 unique), 0 unguarded 6-byte PIC hazards, 0 SysKC static imports, Lilu trampoline pool 1503 B (< 3072 B) |
| Repository hygiene (`tools/check-hygiene.sh`) | Passing offline | No binaries, local paths, IPs, or bench UUIDs tracked |
| Bare-metal AM5 Radeon 610M verification | Untested on hardware (blocks stable release) | Deferred; run all stages below before cutting a non-prerelease |
| Secondary platforms (Mendocino `1002:1506`, macOS 15 Sequoia) | Untested on hardware | Deferred until primary AM5 Tahoe testing finishes |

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

## Deferred bare-metal hardware test plan

Bare-metal testing on the AM5 host is postponed. When hardware testing resumes, run the stages below in order without skipping Stage 0 or Stage 1, and keep a tested OpenCore `-gapuoff` rescue entry on the ESP before every reboot.

### Pre-flight checklist

- [ ] Confirm `GarnetAPU.kext` built from the exact current commit (`EMBED_FW=1`) passes `make audit-kext` with 0 failures.
- [ ] Run `tools/install.sh --verify-full-sip` on the target macOS host and record the baseline (`csrutil status`, `csrutil authenticated-root status`, `SecureBootModel`, companion GPU).
- [ ] Confirm an unmodified ESP backup exists (`EFI/OC/config.plist.garnetapu-pre` once staged; do not touch Garnet's `config.plist.garnet-pre-garnet`, `GarnetRecover.efi`, or `/Library/NullMoth`).
- [ ] Confirm an OpenCore boot entry or picker shortcut with `-gapuoff` works.
- [ ] Record the BIOS UMA frame buffer size (default test target 512 MiB).

### Stage 0: read-only hardware probe (`-gapuprobe`)

Collect real silicon registers, ACPI `VFCT`, IP Discovery, and GOP state without Apple kext hooks or MMIO/NVRAM writes:

- [ ] Stage `GarnetAPU.kext` with `--boot-args "-gapuprobe"` using `tools/install.sh --install-efi`.
- [ ] Reboot and confirm a clean boot into macOS desktop or SSH with zero panics.
- [ ] Run `bash tools/probe-collect.sh` and archive the output outside the git repo.
- [ ] Check published `GapuProbe,*` IORegistry properties:
  - [ ] `GapuProbe,VendorID` = `0x1002`, `GapuProbe,DeviceID` = `0x164E` or `0x13C0` (or `0x1506` on Mendocino), real `RevisionID`.
  - [ ] `GapuProbe,BAR0Phys/Size`, `BAR2Phys/Size`, `BAR5Phys/Size`, `ConfigMemsizeMB`, `GcmcVmFbOffset`, `GcmcVmFbLocBase/Top`.
  - [ ] `GapuProbe,IpDiscoverySig` valid and non-empty `IpDiscoveryRaw` matching expected GC/PSP/SMU/SDMA/VCN/DCN/MMHUB/IH versions.
  - [ ] `GapuProbe,VFCTStatus` valid and `VFCTRomLength > 0` (confirms ACPI `VFCT` extraction without a manual VBIOS dump).
  - [ ] `GapuProbe,DcnGopActiveMask` recorded (confirms whether BIOS lit UEFI GOP on 610M).
- [ ] Run `bash tools/audit-userspace-macos.sh` if the macOS build differs from `25G332`, and check that `HwlComputePipeBankXor` matches across `AMDRadeonX6000MTLDriver`, `AMDRadeonX6000GLDriver`, and `AMDRadeonVADriver2`.

### Stage 1: minimal headless bring-up and IP triage

Bring up the 610M core (`AMDRadeonX6000`, PSP 13, SMU 13, IH 5.2, GC/SDMA) in Mode 1 (`headless`) with conservative flags first, then remove flags one by one:

- [ ] Boot with `gapumode=headless -gapunogtt -gapunovcn -gapunopm gapunogfxoff=1`.
- [ ] Confirm the 60-second watchdog clears without interactive login (`tools/watchdog.sh --status` reports healthy standby).
- [ ] Inspect `sysctl debug.gapu_status` and `log show` for `GarnetAPU`:
  - [ ] `owned=1`, `failed=0`, `mode=1`, `hwlibs=1`, `hw=1`, `ttl=0x0`.
  - [ ] Native PSP 13 (`psp=native`) completed `LOAD_TOC`, `SETUP_TMR`, `LOAD_ASD`, `LOAD_IP_FW`, and `AUTOLOAD_RLC`, and skipped `DMCUB`.
  - [ ] Native SMU 13 completed all 21 callbacks and `TransferTableSmu2Dram` with no mailbox timeout.
  - [ ] IH 5.2 hardware ICM active (no IRQ storm, no `0xFFFFFFFF` disconnect).
- [ ] A/B test fallbacks if Stage 1 hits an issue:
  - [ ] `gapupsp=apple` vs default `psp=native`.
  - [ ] `-gapunoih` vs default IH 5.2 hardware ICM.
- [ ] Remove `gapunogfxoff=1` and check live `AllowGfxOff` (`gfxoff=allow`) across idle and active load (no freeze on wake from GFXOFF).

### Stage 2: graphics, compute, shared RAM, `vtrim`, and iGPU identity

- [ ] Remove `-gapunogtt` (keep `gapumode=headless`) and reboot.
- [ ] Check Full SIP status with `tools/install.sh --verify-full-sip`:
  - [ ] `csrutil status` = enabled (`00000000`), `csrutil authenticated-root` = enabled, stock AMFI (`AMFIAnchor` or native), `SecureBootModel=Default`.
- [ ] Build and run `make probes`:
  - [ ] `build/probes/mtl_probe`: 610M appears in `MTLCopyAllDevices()` with `isLowPower=YES`, `isHeadless=YES`, `recommendedMaxWorkingSetSize` > 512 MiB, and bit-exact compute/render readback.
  - [ ] `build/probes/gl_probe`: OpenGL context creation, texture swizzle readback (confirms `HwlComputePipeBankXor = 0` in `AMDRadeonX6000GLDriver`), and zero visual corruption.
  - [ ] CoreImage, MPS, and OpenCL readback checks on 610M.
- [ ] Check System Information (`SPDisplaysReporter`): 610M reports `AAPL,slot-name = "Built In"`, model name, and VRAM total.
- [ ] Check `umd_pages > 0` in `debug.gapu_status`, and compare `gapudcc=0` vs default `gapudcc=1` for compression artifacts on system-RAM textures.
- [ ] Stress-test Shared-RAM Mechanism B and `vtrim` on a 512 MiB BIOS UMA board:
  - [ ] Allocate and thrash a multi-GB GPU working set (> `gapuvtrim` threshold) while watching `wired_mb` and `objs` in `debug.gapu_status`.
  - [ ] Confirm `vtrim` reclaims idle allocations with 0 panics, 0 UAFs, 0 GPU resets, and bit-exact readback.
  - [ ] Check `-gapunogtt`, `-gapunovtrim`, and opt-in `gapuumd=vm` toggles.

### Stage 3: VCN 3.1.2 video and AV1/VP9 MediaExtension

- [ ] Remove `-gapunovcn` (optionally run `tools/install.sh --apply-gva-defaults` on standalone/NullMoth setups; pass `gapugva=prefer` when testing alongside Garnet).
- [ ] Check `vcn=1` in `debug.gapu_status`, `IOGVA*` keys in IORegistry, and `debug.gapu_vcnboost` modes (`0`, `1` auto 3 s decay, `2` always).
- [ ] Run `build/probes/vcn_probe` and test Safari, QuickLook, Preview HEIC, and VideoToolbox:
  - [ ] H.264 8-bit hardware decode (1080p and 4K60) with zero Seatbelt hooks and clean frames.
  - [ ] HEVC 8-bit and 10-bit hardware decode plus HEIC decoding.
  - [ ] H.264 and HEVC hardware encode under concurrent stress. If `VCN0EncLLQ` stalls on hardware, verify `gapuvcnenc=0` disables encode cleanly while keeping decode working.
- [ ] Build and register `src/mediaext/` (`make -C src/mediaext register`):
  - [ ] Decode AV1 (8-bit and 10-bit) and VP9 through `GarnetAPUVideoDecoder.appex` over `AMDGarnetAPUVcnUserClient`.
  - [ ] Run concurrent AV1/VP9 decode (`MediaExtension`) and H.264/HEVC decode (`AMDRadeonVADriver2`) together to verify `GapuVcn3::lockVcn()` and RBC Save/Switch/Restore do not corrupt Apple's VCN ring or hang `MMUVD_SCRATCH9`.
- [ ] Check disable flags: `-gapunovcn` (strips `IOGVA*` without VideoToolbox hangs), `-gapunomediaext`, and `-gapunostamppoll`.

### Stage 4: Mode 2 virtual display (`vfb`) and Mode 3 physical display (`display`)

#### Mode 2 (`vfb`)

- [ ] Boot standalone (or with `-garnetoff` / `-nvoff` on a multi-GPU bench) using `gapumode=auto` (confirm auto picks `vfb`) and `gapumode=vfb`.
- [ ] Confirm unattended pre-login Metal 3 `WindowServer` startup and 60-second watchdog clearance without interactive login.
- [ ] Connect over VNC / Screen Sharing and switch resolutions (`1920x1080`, `2560x1440`, `3840x2160` HiDPI and LoDPI at 60/120 Hz).
- [ ] Confirm zero DCN MMIO writes in Mode 2 and non-zero lower-UMA `ATY,fb_offset`.

#### Mode 3 (`display`, opt-in `gapumode=display`)

- [ ] First boot with `gapumode=display` and no monitor attached; confirm clean fallback to Mode 2 `vfb` without a black-screen hang.
- [ ] Connect an HDMI 2.0 or DisplayPort 1.4 monitor to the AM5 motherboard video output and boot with `gapumode=display`:
  - [ ] Smooth 60/120 Hz Metal 3 compositing and `'amtr'` flips inside lower real-UMA.
  - [ ] Mode switching via DMCUB Inbox1 (`SET_PIXEL_CLOCK`) or fallback to HUBP/DPP scaling if DMCUB is inactive.
  - [ ] EDID parsing (native timing, HiDPI scaling, dual-head if two outputs are wired).
  - [ ] IH 5.2 hardware VBL interrupts and physical cable unplug/replug HPD hotplug (`deliverHwHpd`) without panic or deadlock.
  - [ ] Night Shift / 10-bit gamma LUT updates.
  - [ ] On hybrid laptops with eDP: PWM backlight control via `AppleBacklightDisplay`.
  - [ ] Opt-in `gapudcnadv=1`: DSC 1.2a, HDMI 2.1 FRL, DP 1.4 cold link training, and HDAU audio output.

### Stage 5: S3 sleep/wake, GPU reset recovery, and soak testing

- [ ] Remove `-gapunopm` and test S3 sleep and wake across Mode 1, Mode 2, and Mode 3:
  - [ ] Clean suspend after `AMDRadeonX6000` queue drain and IH 5.2 suspend.
  - [ ] Clean wake with golden registers (`GB_ADDR_CONFIG`, `GL2C_ADDR_MATCH_MASK`, MMHUB ADM), IH 5.2, SMU clocks, and display pipes restored.
  - [ ] Display-only sleep in Mode 1 leaves running headless Metal compute jobs alive.
- [ ] Trigger a deliberate GPU reset / hang recovery and confirm golden register replay and recovery without a 40-second STB hang.
- [ ] Run a 30-minute mixed soak workload (Metal + OpenGL + VCN decode + `vtrim` churn) with 0 panics, 0 unrecovered resets, and normal thermal telemetry.

### Stage 6: coexistence, watchdog fault injection, rollback, and secondary targets

#### Garnet RDNA 4 coexistence (Full SIP)

- [ ] Both RX 9060 XT (`GarnetMetal`) and 610M (`AMDRadeonX6000MTLDriver`) appear in `MTLCopyAllDevices()`.
- [ ] 610M takes no displays in Mode 1 and `gapugva=auto` yields GVA to Garnet VCN 5.0.
- [ ] Disable Garnet (`-garnetoff` or `GarnetRecover.efi`) and confirm `gapumode=auto` switches 610M to Mode 2 (`vfb`) with `AppleGVA`.
- [ ] 30-minute dual-GPU mixed load (Garnet rendering + 610M compute/media).

#### NullMoth v3.2 coexistence (relaxed SIP `0x0A43`)

- [ ] Desktop RTX + 610M (no `nmhybrid`): 610M runs Mode 1 (`headless`) + `AppleGVA` + AV1/VP9 `MediaExtension` alongside RTX.
- [ ] Hybrid mode (`nmhybrid=1..4` without `-nmgopfboff`): `GarnetAPUStatus="yielded-to-nmgopfb"`, unspoofed PCI IDs, `NMGopFB` owns BAR0, and watchdog stays healthy.
- [ ] Hybrid mode (`nmhybrid=1..4 -nmgopfboff`): GarnetAPU owns 610M while `nvmtl-gpu-policy.txt` works.
- [ ] Failover to 610M Mode 2 (`vfb`) when NullMoth is disabled (`-nvoff`, `nv_disable=1`, `nullmoth-remove`, or `nullmoth-nv-starts >= 2`).

#### Watchdog, Recovery, and rollback

- [ ] Set `count = 2` in `47415055-6172-4E65-8061-707557646F67:GarnetAPUBootWatchdog` and confirm `GarnetAPU.kext` parks before hooking; confirm `-gapunowatchdog` overrides it.
- [ ] Boot macOS Recovery and Safe Mode (`-x`) and confirm GarnetAPU stays inert.
- [ ] Run `sudo bash tools/install.sh --restore --esp /Volumes/EFI` and confirm exact restoration of `config.plist.garnetapu-pre` with Garnet and NullMoth files untouched.

#### Secondary platforms (untested on hardware)

- [ ] macOS 15 Sequoia full pass (Stages 0 through 5).
- [ ] Mendocino (`1002:1506`, `GC 10.3.7`, `PSP 13.0.8`, `SMU 13.0.8`, `VCN 3.1.1`, `DCN 3.1.6`) full pass (Stages 0 through 5).
