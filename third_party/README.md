# Third-Party Dependencies & Firmware Redistribution Policy

GarnetAPU keeps external kernel SDKs, Lilu headers, and AMD binary microcode images out of git.

## Kernel Build SDKs (macOS Kext Builds Only)

Place the following upstream repositories under `third_party/` (gitignored) when building kexts on macOS:

1. **Acidanthera MacKernelSDK** (`third_party/MacKernelSDK`) — BSD-3-Clause  
   `https://github.com/acidanthera/MacKernelSDK`
2. **Acidanthera Lilu** (`third_party/Lilu`) — BSD-3-Clause  
   `https://github.com/acidanthera/Lilu`

## AMD Microcode Blobs (`linux-firmware`)

AMD RDNA 2 APU firmware images listed in [`deps/firmware.lock.json`](../deps/firmware.lock.json) are downloaded at build time into `build/fw/`, verified against their pinned SHA-256 digests, and embedded verbatim as opaque byte arrays sliced at runtime.

- No AMD firmware binary is disassembled, modified, or committed to this repository.
- Built release kext bundles copy upstream `LICENSE.amdgpu` verbatim into `Contents/Resources/LICENSE.amdgpu` to satisfy AMD's binary redistribution license terms.
