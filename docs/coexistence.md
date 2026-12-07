# Multi-GPU coexistence

GarnetAPU matches only real unspoofed Radeon 610M PCI devices (`1002:164E`, `1002:13C0`, `1002:1506`) and scopes every kernel and display hook to its own `GapuDeviceRecord` table. Non-610M GPUs run their original code paths.

## Garnet RDNA 4 (for example, RX 9060 XT `1002:7590`)

Both drivers run together under full SIP (`csr-active-config = 00000000`), sealed SSV, stock AMFI (`AMFIAnchor`), and `SecureBootModel = Default`.

- **No shared files or patches:** GarnetAPU installs no Seatbelt hooks and writes nothing to `/Library/Extensions`, `Garnet.kext`, `GarnetAccel.kext`, `EFI/OC/config.plist.garnet-pre-garnet`, or `GarnetRecover.efi`.
- **Load order in OpenCore `Kernel -> Add`:** `Lilu.kext` -> `AMFIAnchor.kext` -> `GarnetAnchorInjector.kext` -> (`GarnetPCIBarCompat.kext` if used) -> `Garnet.kext` -> `GarnetAccel.kext` -> `GarnetAPU.kext`.
- **Disjoint ownership and watchdogs:** Garnet claims RDNA 4 (`7550`/`7551`/`7590`) with `GarnetMetal` and `6E727447-6172-4E65-9452-65636F766572:GarnetBootWatchdog`. GarnetAPU claims 610M (`164E`/`13C0`/`1506`) with `AMDRadeonX6000MTLDriver` and `47415055-6172-4E65-8061-707557646F67:GarnetAPUBootWatchdog`.
- **Automatic failover:** When Garnet is active, `gapumode=auto` puts the 610M in Mode 1 (`headless`) and `gapugva=auto` defers `AppleGVA` to Garnet VCN 5.0. If Garnet is disabled (`garnet=0`, `-garnetoff`, `GarnetRecover.efi` Safe Boot Once, or Garnet's watchdog is parked at `>= 2`), GarnetAPU detects it read-only and switches the 610M to Mode 2 (`vfb`) with `AppleGVA` enabled.
- **Explicit GVA override:** Pass `gapugva=prefer` if you want the 610M `AMDRadeonVADriver2` active alongside an enabled Garnet GPU, or disable Garnet GVA with `garnet-gva=0` / `garnet-vcn=0` / `garnet-vt=0`.

## NullMoth v3.2 (NVIDIA RTX, `0x10DE`)

NullMoth requires a relaxed SIP posture (`csr-active-config = 430A0000`, `amfi=0x80`, `AMFIPass`, `SecureBootModel = Disabled`, `Block: IONDRVSupport`, and `/Library/Extensions` driver bundles). Because `GarnetAPU.kext` lives solely in `EFI/OC/Kexts/` and does not import `IONDRVSupport`, NullMoth installs, uninstalls, and `kmutil` rebuilds leave GarnetAPU intact.

- **Load order:** `Lilu.kext` -> `AMFIPass.kext` -> `GarnetAPU.kext` in `Kernel -> Add`. Do not add `gfxrst=4` (that flag belongs to WhateverGreen).
- **Orthogonal kexts:** `NMSMN.kext` (host bridge SMN), `NMDRM.kext`, `NMXAudio.kext`, `NVPrimarySelector.kext`, `NVRMAGDC.kext`, and `nvrtd3=1` do not conflict with GarnetAPU.
- **Mutual exclusion:** Do not install NullMoth's experimental AMD driver (`NMXGPU.kext`) alongside `GarnetAPU.kext`. `tools/install.sh --verify-full-sip` flags this conflict.
- **Desktop RTX + 610M (without `nmhybrid`):** `gapumode=auto` runs the 610M in Mode 1 (`headless`) with `AppleGVA` active and `GarnetAPUVideoDecoder.appex` available for AV1/VP9 decode. Both GPUs appear in `MTLCopyAllDevices()` (610M reports `isLowPower=YES`, RTX reports `isLowPower=NO`).
- **Hybrid laptops (`nmhybrid=1..4`):**
  - By default (when `-nmgopfboff` is not set and an RTX GPU is active), GarnetAPU defers early PCI ID spoofing and yields the 610M completely (`GAPU_MODE_OFF`, `GarnetAPUStatus = "yielded-to-nmgopfb"`, unspoofed PCI IDs, no BAR0/MMIO/OTG touches). That lets NullMoth's `NMGopFB` (`IOProbeScore = 60000`) probe and own the UEFI GOP framebuffer cleanly. `tools/watchdog.sh` treats `yielded-to-nmgopfb` as healthy.
  - Pass `-nmgopfboff` if you want GarnetAPU to own the 610M (Mode 1 or Mode 3 `gapumode=display`) while keeping `debug.nmhybrid > 0` active for `nvmtl-gpu-policy.txt` (`mode apple` / `igpu <App>`) and `NVAccel` headless detection.
- **Disable and boot-guard failover:** GarnetAPU checks `-nvoff`, `nv_disable=1`, `-wegnoegpu`, `nvfb=0`, NVRAM `nullmoth-remove` (presence check), the registry-root latch `nullmoth-guard-off-this-boot`, and raw 1-byte NVRAM `nullmoth-nv-starts >= 2` (all read-only). When NullMoth is inactive, `gapumode=auto` switches the 610M to Mode 2 (`vfb`).

## Apple-native discrete AMD GPUs (RX 5000 / RX 6000)

Kernel, memory, VCN, and framebuffer hooks are strictly filtered to owned 610M `GapuDeviceRecord` instances, so an Apple-native discrete AMD GPU keeps its own kernel paths.

There is one important userspace constraint: `_cs_validate_range` / `_cs_validate_page` patches `Gfx10Lib::HwlComputePipeBankXor = 0` inside shared-cache UMD pages (`AMDRadeonX6000MTLDriver`, `AMDRadeonX6000GLDriver`, `AMDRadeonVADriver2`). Because a real discrete Navi 21/23 card shares those same UMD binaries and requires non-zero pipe/bank XOR swizzling, GarnetAPU detects coexisting native Navi 21/23 PCI IDs (`73A*`/`73B*`/`73E*`/`73F*`) and refuses UMD patching with a warning. Running a real Navi 21/23 dGPU simultaneously with an accelerated 610M requires `gapuumd=vm` or `-gapunoumd` and has not been tested on hardware.
