# GarnetAPU

MIT-licensed macOS graphics driver suite for **AMD Radeon 610M** integrated RDNA 2 GPUs (`1002:164E` Raphael / Dragon Range, `1002:13C0` Granite Ridge / Fire Range, and `1002:1506` Mendocino), targeting **macOS 26 Tahoe** (x86_64) first with macOS 15 Sequoia planned later.

## Architecture Overview (Route A+)

GarnetAPU bridges Radeon 610M onto Apple's native x86_64 `AMDRadeonX6000*` and `AMDRadeonVADriver2` stack while completely replacing Apple's `AMDRadeonX6000Framebuffer` for 610M with a unified, zero-`IONDRVSupport` custom display driver:

- **`GarnetAPU.kext`** (OpenCore EFI Lilu plugin):
  - Strictly per-device PCI ownership (`1002:164E` / `13C0` / `1506` only) — never touches coexisting Garnet (`RX 9060 XT`), NullMoth (`NVIDIA RTX`), or other GPUs.
  - Runtime ACPI `VFCT` VBIOS extraction (no manual Linux Live-USB ROM dump required).
  - Native Apple Metal 3, OpenGL, OpenCL, MPS, and Apple-signed `AMDRadeonVADriver2` (H.264 & HEVC 8/10-bit) without Seatbelt `_mac_file_check_mmap` hooks.
  - Shared-RAM-Primary memory subsystem targeting 512 MiB BIOS UMA resilience (`vtrim` + Phase 0/1A system-RAM virtual upper VRAM / GTT spillover).
  - Built-in iGPU semantics (`Bus: Built-In`, `MTLDevice.isLowPower = YES`, `BuiltIn`, dynamic `recommendedMaxWorkingSetSize`, automatic `AppleGVA` routing via `gapugva`).
  - **EFI-only Mode 1 (`headless`)** capable under stock AMFI (zero AuxKC required).
- **`AMDGarnetAPUFramebuffer.kext`** (`/Library/Extensions` AuxKC, zero `IONDRVSupport` dependency):
  - Multi-head-ready `AMDGarnetAPUDisplayController` + `AMDGarnetAPUFramebuffer` hierarchy (`IOMatchCategory = IOFramebuffer`, displacing `IONDRVFramebuffer` cleanly and enabling `IOPresentment`).
  - **Mode 2 (`vfb`)**: Pre-login Metal 3 Virtual Display (1080p/1440p/4K HiDPI @ 60/120 Hz, zero DCN writes) for monitorless Screen Sharing / Parsec / Sunshine workstations.
  - **Mode 3 (`display`, Phase 1B)**: Physical DCN 3.1.5 / 3.1.6 output (GOP-inherited link + HUBP/DPP scaling + uncompressed DP 1.4 / HDMI 2.0 / eDP up to 120 Hz + eDP PWM backlight + hardware gamma).

## Documentation

- Approved Design Specification: [`docs/design/garnetapu-610m-design.md`](docs/design/garnetapu-610m-design.md)
- Hardware & Linux `amdgpu` Research: [`docs/research/amd-610m-headless-driver.md`](docs/research/amd-610m-headless-driver.md)
- Apple `AMDRadeonX6000*` & Ecosystem Analysis: [`docs/research/amd-610m-apple-native-rdna2-analysis.md`](docs/research/amd-610m-apple-native-rdna2-analysis.md)

## Host Unit Tests (Linux & macOS)

On Linux or macOS (ASan + UBSan):

```sh
make test
```

On NixOS (where `clang`, `make`, and `python3` are not on global `$PATH`):

```sh
nix-shell -p clang gnumake python3 llvm --run "set -euo pipefail; make test"
```

## Phase 0 Binary Audit (macOS 26 Tahoe)

```sh
python3 tools/kc-audit.py --checklist
```

## License

Code in this repository is licensed under the **MIT License** ([`LICENSE`](LICENSE)). Third-party SDKs (`Lilu`, `MacKernelSDK`) and AMD binary microcode blobs from `linux-firmware` are fetched separately at build time and remain under their respective licenses; see [`third_party/README.md`](third_party/README.md).
