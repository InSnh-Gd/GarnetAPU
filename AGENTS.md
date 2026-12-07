# Agent guidelines

GarnetAPU is an MIT-licensed BootKC macOS 26 Tahoe (`x86_64`) graphics, display, and media driver for integrated AMD Radeon 610M RDNA 2 GPUs (`1002:164E`, `1002:13C0`, `1002:1506`).

## Where to read before editing

- Full documentation index: [docs/README.md](docs/README.md).
- Architecture, hardware invariants, lock order, and subsystem ownership: read [docs/architecture.md](docs/architecture.md).
- Boot-args, sysctls, installer, and NVRAM watchdog behavior: read [docs/configuration.md](docs/configuration.md).
- Garnet RDNA 4, NullMoth v3.2 (`nmhybrid`/`NMGopFB`), or discrete AMD GPU interactions: read [docs/coexistence.md](docs/coexistence.md).
- Build targets, firmware lockfile workflow, Linux/NixOS cross-compilation, and offline kext audits: read [docs/building.md](docs/building.md).
- Offline verification gates and the deferred bare-metal test plan: read [docs/testing.md](docs/testing.md).
- Verified Tahoe `25G332` kernel/userspace symbols, struct layouts, PSP/SMU/MMHUB/VCN wire formats: read [docs/tahoe-abi-notes.md](docs/tahoe-abi-notes.md).

## Engineering invariants

- Route every Lilu hook with `routeMultipleLong` (never `routeMultiple` or `routeFunction`), keep Lilu `tempExecutableMemory` below 3072 bytes, and verify 6-byte `MediumJump` prologue safety with `tools/audit-kext.py`.
- Keep `GarnetAPU.kext` strictly BootKC-safe with zero static imports from `IOGraphicsFamily` or `IONDRVSupport`.
- Scope every kernel, memory, VCN, and framebuffer hook to owned `GapuDeviceRecord` instances so companion GPUs execute unmodified code.
- Pass only valid GPU MC addresses (never raw untranslated host physical addresses) to MMHUB VMID 0 engines (`MP0` PSP 13 and VCN 3.1.x).
- Preserve live UEFI GOP `DMCUB` firmware: always skip `DMCUB` in PSP 13 load paths.
- Serialize all VCN ring, MMHUB, SMU VCN power/clock, and `AMDGarnetAPUVcnUserClient` operations behind `GapuVcn3::lockVcn()`.
- Keep Shared-RAM `vtrim` and `shared_ram` memory lifecycles synchronized with `IOGraphicsAccelerator2::acceleratorLock()`, `IOAccelMemory::getPrepareCount() == 0`, and `AMDAccelVidMemory::free()`.
- Keep bare-metal testing strictly opt-in: never SSH into, deploy to, or reboot a remote test machine unless the user explicitly asks for it.
- Keep `GarnetAPU` MIT-clean and public-safe: never commit proprietary firmware blobs, Apple binaries, GPL/PolyForm-NC code, private IPs, local home directory paths, or host UUIDs.
- Write plain, factual comments; cite upstream Linux or Mesa headers directly without redundant license or internal-milestone tags.

## Required verification before finishing changes

Run all applicable offline checks and confirm zero regressions:

```bash
make CC=gcc test
make CC=clang test
make CC=clang fuzz
python3 tools/kc-audit.py --check-lock
bash tools/check-hygiene.sh
! grep -rn "routeMultiple(" src/plugin/
```

When modifying kernel code under `src/common/` or `src/plugin/` and a Darwin cross-toolchain plus macOS kernel caches are available, also rebuild `GarnetAPU.kext` with `EMBED_FW=1` and run `make audit-kext KC_DIR=...` and `python3 tools/kc-audit.py --scan-binary .../SystemKernelExtensions.kc`.
