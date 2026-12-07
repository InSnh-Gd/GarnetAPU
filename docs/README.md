# Documentation index

Documentation for GarnetAPU, the BootKC macOS 26 graphics, display, compute, and video driver for integrated AMD Radeon 610M (RDNA 2) GPUs.

## 1. Overview and contributing

| Document | Purpose |
| --- | --- |
| [README.md](../README.md) | Project overview, supported GPUs, features, installation, build quick start, and credits |
| [README.zh-CN.md](../README.zh-CN.md) | Simplified Chinese project README |
| [CHANGES.md](../CHANGES.md) | Release changelog and verification history |
| [CONTRIBUTING.md](../CONTRIBUTING.md) | Contribution workflow, license/hygiene rules, and required verification gates |
| [third_party/README.md](../third_party/README.md) | External SDK setup (`MacKernelSDK`, `Lilu`) and `linux-firmware` redistribution policy |
| [AGENTS.md](../AGENTS.md) | Agent workflow pointers, engineering invariants, and verification commands |

## 2. Architecture, configuration, and coexistence

| Document | Purpose |
| --- | --- |
| [architecture.md](architecture.md) | Single-kext BootKC design, silicon table, subsystem map, and concurrency invariants |
| [configuration.md](configuration.md) | Boot arguments, runtime sysctls, EFI installer (`tools/install.sh`), watchdog, and recovery |
| [coexistence.md](coexistence.md) | Coexistence rules for Garnet RDNA 4, NullMoth v3.2 (`nmhybrid`/`NMGopFB`), and discrete AMD GPUs |

## 3. Building, testing, and ABI reference

| Document | Purpose |
| --- | --- |
| [building.md](building.md) | Host tests/fuzzing, firmware lockfile fetch, macOS and Linux cross-compilation, MediaExtension, and offline audits |
| [testing.md](testing.md) | Offline gates and the staged AM5 bare-metal hardware verification checklist (`UNTESTED / RELEASE-BLOCKING`) |
| [tahoe-abi-notes.md](tahoe-abi-notes.md) | Verified macOS 26 Tahoe (`25G332`) kernel and userspace symbols, struct offsets, and wire protocols |
