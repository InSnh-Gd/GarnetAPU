# Multi-GPU coexistence

GarnetAPU matches only real unspoofed Radeon 610M PCI devices (`1002:164E`, `1002:13C0`, `1002:1506`) and filters every kernel and display hook to its own `GapuDeviceRecord` entries. Other GPUs stay on their original driver paths.

## Garnet RDNA 4 (for example, RX 9060 XT `1002:7590`)

Both drivers run together under Full SIP (`csr-active-config = 00000000`), sealed SSV, stock AMFI (`AMFIAnchor`), and `SecureBootModel = Default`. GarnetAPU adds no Seatbelt hooks and never touches `Garnet.kext`, `GarnetAccel.kext`, `EFI/OC/config.plist.garnet-pre-garnet`, or `GarnetRecover.efi`.

In OpenCore `Kernel -> Add`, load GarnetAPU last: `Lilu.kext` -> `AMFIAnchor.kext` -> `GarnetAnchorInjector.kext` -> (`GarnetPCIBarCompat.kext` if used) -> `Garnet.kext` -> `GarnetAccel.kext` -> `GarnetAPU.kext`.

The two drivers stay disjoint across PCI IDs (`7550`/`7551`/`7590` vs `164E`/`13C0`/`1506`), Metal plugins (`GarnetMetal` vs `AMDRadeonX6000MTLDriver`), and NVRAM watchdogs (`6E727447-6172-4E65-9452-65636F766572:GarnetBootWatchdog` vs `47415055-6172-4E65-8061-707557646F67:GarnetAPUBootWatchdog`).

When Garnet is active, `gapumode=auto` puts the 610M in Mode 1 (`headless`) and `gapugva=auto` defers `AppleGVA` to Garnet VCN 5.0. If Garnet is disabled (`garnet=0`, `-garnetoff`, `GarnetRecover.efi` Safe Boot Once, or Garnet's watchdog is parked at `>= 2`), GarnetAPU detects that state read-only and switches the 610M to Mode 2 (`vfb`) with `AppleGVA` enabled. Pass `gapugva=prefer` to expose 610M `AMDRadeonVADriver2` alongside an active Garnet GPU, or disable Garnet GVA with `garnet-gva=0` / `garnet-vcn=0` / `garnet-vt=0`.

## NullMoth v3.2 (NVIDIA RTX, `0x10DE`)

NullMoth requires relaxed SIP (`csr-active-config = 430A0000`, `amfi=0x80`, `AMFIPass`, `SecureBootModel = Disabled`, `Block: IONDRVSupport`, and `/Library/Extensions` driver bundles). Because `GarnetAPU.kext` runs from `EFI/OC/Kexts/` without importing `IONDRVSupport`, NullMoth installs, uninstalls, and `kmutil` rebuilds leave GarnetAPU intact.

In `Kernel -> Add`, order `Lilu.kext` -> `AMFIPass.kext` -> `GarnetAPU.kext`. Do not add `gfxrst=4` (that flag belongs to WhateverGreen). NullMoth companion kexts (`NMSMN.kext`, `NMDRM.kext`, `NMXAudio.kext`, `NVPrimarySelector.kext`, `NVRMAGDC.kext`, and `nvrtd3=1`) do not conflict with GarnetAPU, but do not install NullMoth's experimental AMD driver (`NMXGPU.kext`) alongside `GarnetAPU.kext` (`tools/install.sh --verify-full-sip` warns if it is present).

On desktop RTX + 610M setups without `nmhybrid`, `gapumode=auto` runs the 610M in Mode 1 (`headless`) with `AppleGVA` active and `GarnetAPUVideoDecoder.appex` available for AV1/VP9 decode. Both GPUs appear in `MTLCopyAllDevices()` (610M reports `isLowPower=YES`, RTX reports `isLowPower=NO`).

On hybrid laptops using `nmhybrid=1..4`:

- When `-nmgopfboff` is not set and an RTX GPU is active, GarnetAPU skips early PCI ID spoofing and yields the 610M completely (`GAPU_MODE_OFF`, `GarnetAPUStatus = "yielded-to-nmgopfb"`, unspoofed PCI IDs, no BAR0/MMIO/OTG touches) so NullMoth's `NMGopFB` (`IOProbeScore = 60000`) can own the UEFI GOP framebuffer. `tools/watchdog.sh` treats `yielded-to-nmgopfb` as healthy.
- Pass `-nmgopfboff` if you want GarnetAPU to own the 610M (Mode 1 or Mode 3 `gapumode=display`) while keeping `debug.nmhybrid > 0` active for `nvmtl-gpu-policy.txt` (`mode apple` / `igpu <App>`) and `NVAccel` headless detection.

GarnetAPU checks `-nvoff`, `nv_disable=1`, `-wegnoegpu`, `nvfb=0`, NVRAM `nullmoth-remove` (presence check), the registry-root latch `nullmoth-guard-off-this-boot`, and raw 1-byte NVRAM `nullmoth-nv-starts >= 2` read-only. When NullMoth is inactive, `gapumode=auto` switches the 610M to Mode 2 (`vfb`).

## Apple-native discrete AMD GPUs (RX 5000 / RX 6000)

Kernel, memory, VCN, and framebuffer hooks apply only to owned 610M records, so a discrete Apple-native AMD GPU keeps its own kernel paths.

In userspace, `_cs_validate_range` / `_cs_validate_page` patches `Gfx10Lib::HwlComputePipeBankXor = 0` inside shared-cache UMD pages (`AMDRadeonX6000MTLDriver`, `AMDRadeonX6000GLDriver`, `AMDRadeonVADriver2`). Because a real discrete Navi 21/23 card shares those binaries and needs non-zero pipe/bank XOR swizzling, GarnetAPU detects native Navi 21/23 PCI IDs (`73A*`/`73B*`/`73E*`/`73F*`) and skips global UMD patching with a warning. Running a real Navi 21/23 dGPU alongside an accelerated 610M requires `gapuumd=vm` or `-gapunoumd` and has not been tested on hardware.
