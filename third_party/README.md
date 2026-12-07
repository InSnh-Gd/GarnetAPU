# Third-party dependencies and firmware redistribution

GarnetAPU keeps external kernel SDKs, Lilu headers, and AMD microcode images out of git.

## Kernel build SDKs

Place the following upstream repositories under `third_party/` (gitignored) when building `GarnetAPU.kext` on macOS or cross-compiling on Linux, or pass `MKSDK=...` and `LILU_DIR=...` to `make -C src/plugin`:

1. Acidanthera MacKernelSDK (`third_party/MacKernelSDK`, BSD-3-Clause): https://github.com/acidanthera/MacKernelSDK
2. Acidanthera Lilu (`third_party/Lilu`, BSD-3-Clause): https://github.com/acidanthera/Lilu

## AMD microcode blobs (`linux-firmware`)

AMD RDNA 2 APU firmware images listed in [`deps/firmware.lock.json`](../deps/firmware.lock.json) are downloaded at build time into `build/fw/`, verified against their pinned SHA-256 digests, and embedded as opaque byte arrays sliced at runtime.

- No AMD firmware binary is disassembled, modified, or committed to this repository.
- Built `GarnetAPU.kext` bundles (`EMBED_FW=1`) copy upstream `LICENSE.amdgpu` verbatim into `Contents/Resources/LICENSE.amdgpu` to satisfy AMD's binary redistribution terms.
