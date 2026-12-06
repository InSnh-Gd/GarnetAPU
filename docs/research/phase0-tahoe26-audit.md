# Phase 0 Binary Audit — macOS 26 Tahoe (`25G332`) Kernel & Architecture Findings

- **Date:** 2026-12-07
- **Target Build Audited (Kernel & Userspace):** x86_64 macOS 26.7.2 Tahoe (`25G332`) `SystemKernelExtensions.kc`, `BootKernelExtensions.kc`, `dyld_shared_cache_x86_64h`, `AMDRadeonX6000GLDriver.bundle`, and `SPDisplaysReporter.spreporter`
- **Status:** Kernel audit **COMPLETE** and Userspace audit **COMPLETE** (strictly read-only inspection; zero kext installs, zero ESP edits, zero reboots). Settled `D9` Mechanism B + scanout lower-UMA isolation, `D10` 1-hop BootKC single-kext hierarchy & AGDC selectors, `D8` kernel + `SPDisplaysReporter` + `AppleGVA` semantics, and verified identical `HwlComputePipeBankXor` 35-byte prologue across `AMDRadeonX6000GLDriver`, `AMDRadeonX6000MTLDriver`, and `AMDRadeonVADriver2`.

---

## 1. Executive Rulings Settled by Disassembly

### 1.1 Shared-RAM Architecture (`D9`): **Mechanism B Selected Over Mechanism A**

Direct disassembly of `com.apple.kext.AMDRadeonX6000` and `com.apple.iokit.IOAcceleratorFamily2` proves **Mechanism B (Lazy System-RAM-Backed Invisible Upper VRAM)** is decisively cleaner, smaller, and safer than Mechanism A (`AMDAccelSysMemory` class redirection):

1. **Native Split-VRAM Dual Allocator Already Built Into `AMDRadeonX6000_AMDHWMemory`:**
   - `AMDHWMemory::initVRAMInfo()` stores:
     - `+0x40`: `vram_total_size`
     - `+0x48`: `vram_cpu_visible_size` (BAR0 CPU-visible window)
     - `+0x50`: `vram_mc_base` (`fb_start`)
     - `+0x60`: `vram_mc_base - info[3]`
   - `AMDHWMemory::enableAllocations()` checks `if (vram_total_size != vram_cpu_visible_size)` and natively initializes **two `IOAccelMemoryAllocator2` pools**:
     - `+0x68`: **CPU-visible lower VRAM** `[fb_start, fb_start + vram_cpu_visible_size)` — real BIOS UMA carveout (`512 MiB`). Scanout (`ATY,fb_offset`), GPUVM page tables (`allocVMBlock`), firmware metadata, and CPU-mappable allocations stay strictly here.
     - `+0x70`: **GPU-only invisible upper VRAM** `[fb_start + vram_cpu_visible_size, fb_start + vram_total_size)` — e.g., `512 MiB .. 4 GiB+` (scaled to host DDR5 RAM). Apple's existing Small-BAR discrete Navi codepath never dereferences BAR0 CPU pointers into `+0x70`.
   - `AMDGraphicsAccelerator::populateAccelConfig(IOAccelConfig*)` reads `hwMem->getTotalVRAM()` into `IOAccelConfig+0x20`, automatically raising Metal's working-set budget when `+0x40` reflects the virtual upper VRAM total.

2. **Even Kernel SDMA Paging Uses GPUVM Page Tables (`AMDHWVMContext`), Not Flat VMID 0 Physical Addresses:**
   - `AMDAccelResource::getPagingTask()` returns the resource's `IOAccelTask` (when GPUVM-enabled) or the accelerator's dedicated paging `AMDAccelTask` (`accel+0x1fc0`).
   - `AMDAccelResource::zeroVidMemory()` submits SDMA operations against `IOAccelMemoryMap::getGPUAddress()` (`vtable +0x128`) mapped via `AMDAccelMemoryMap::commitIntoGPUPageTable()` → `AMDHWVMContext::mapVA()` → `AMDHWVMContext::mapVMPTE()`.

3. **Minimal 4-Hook Surface for Mechanism B:**
   - `AMDRadeonX6000_AMDHWMemory::initVRAMInfo()`: preserve `+0x48` = real BIOS UMA (`512 MiB`), set `+0x40` = configured virtual VRAM budget (disabled cleanly by `-gapunogtt`).
   - `AMDRadeonX6000_AMDAccelVidMemory::{allocPhysical, deallocPhysical}`: when an allocated `AMDMemoryElement` lies in the upper invisible range (`>= fb_start + real_uma_size`), lazily wire DDR5 pages via `IOBufferMemoryDescriptor` + 44-bit `IODMACommand` (`< 16 TiB`); release & unwire on `deallocPhysical()`.
   - `AMDRadeonX6000_AMDAccelVidMemory::getPhysicalSegment(offset, &segLen)`: for Mechanism-B-backed objects, return the wired DDR5 DMA physical segment with a private non-PA high-bit tag (bit 62, outside the 48-bit `0x0000FFFFFFFFF000ULL` PA field).
   - `AMDRadeonX6000_AMDHWMemory::adjustVRAMAddress(addr)` + `AMDRadeonX6000_AMDGFX10VMM::getPTEValue(level, phys, flags, frag)`:
     - `adjustVRAMAddress` passes bit-62-tagged addresses through untouched (skipping UMA `vram_base_offset` translation).
     - `getPTEValue` (only 137 bytes; `flags` bits verified below) clears bit 62 and forces `VmMapFlags::SYSTEM (0x8) | VmMapFlags::SNOOPED (0x20)`, producing `PTE_VALID | PTE_SYSTEM | PTE_SNOOPED` (`0x7`) with the real 44-bit DDR5 physical address.
   - **Verified `AMDGFX10VMM::getPTEValue` bit encoding (`25G332`):**
     - `flags & 0x03` → PTE bits `[6:5]` (`READABLE | WRITEABLE`)
     - `flags & 0x04` → PTE bit `4` (`EXECUTABLE`)
     - `flags & 0x08` → PTE bit `1` (`PTE_SYSTEM`)
     - `flags & 0x10` → `0` selects `MTYPE_UC (3 << 48)`, `1` selects `MTYPE_NC (0)`
     - `flags & 0x20` → PTE bit `2` (`PTE_SNOOPED`)
     - `flags & 0x100` → PTE bit `58` (`TMZ`)
     - `frag & 0x1f` → PTE bits `[11:7]`
   - **Verified `AMDGFX10HWGart::getEntryValue` (`25G332`):** `(phys & 0x0000FFFFFFFFF000ULL) | 0x3000000000077ULL`.
   - **SNOOPED DCC Controls:**
     - `AMDAccelResourceAddr2::shouldAllocScanoutDcc()` checks `accel + 0x1f24` bit 0 (returning `false` suppresses scanout DCC).
     - `AMDAccelResourceAddr2::determineMaskMemoryAllocBytesForDccAddr2()` provides a single clean kill-switch if non-scanout system-RAM textures exhibit DCC compression artifacts during Phase 1A.
   - **Tier-1 `vtrim` Safety Net Confirmed Present:** `IOAccelMemory::testAllEvent()` and `IOAccelMemory::pruneOrphanedMappings()` are exported in `com.apple.iokit.IOAcceleratorFamily2`.

---

### 1.2 Multi-Head Display Hierarchy (`D10`): **Must Use 1-Hop Controller → Framebuffer Topology**

Disassembly of **both** `IOAccelDisplayMachine::init(IOGraphicsAccelerator2*)` (`IOAcceleratorFamily2`) and `AMDRadeonX6000_AMDHWDisplay::detectBuiltIn()` (`AMDRadeonX6000`) proves Apple's framebuffer discovery stops at **1 intermediate hop** below `IOPCIDevice`:

- **Pass 1:** Iterates `IOPCIDevice->getChildIterator(gIOServicePlane)` and checks `child->copyClientWithCategory("IOFramebuffer")` (`vtable +0x420`) → `OSDynamicCast(IOFramebuffer, ...)`.
- **Pass 2:** Iterates `IOPCIDevice->getClientIterator()`. If a client is not itself an `IOFramebuffer`, it walks **one** level of `client->getClientIterator()` and casts grandchildren to `IOFramebuffer` → calls `found_framebuffer(fb)`.
- **Consequence:** A 2-hop IORegistry chain (`IOPCIDevice -> DisplayController -> DisplayHead -> IOFramebuffer`) would **fail discovery** in both `IOAccelDisplayMachine::init` and `AMDHWDisplay::detectBuiltIn`.
- **Adopted 1-Hop Multi-Head Topology:**
  - `AMDGarnetAPUDisplayController` attaches directly to `IOPCIDevice` with `IOMatchCategory = IOFramebuffer`, `IOProbeScore = 30000`, `IOPropertyMatch = { "GarnetAPUOwner": true }` (displacing `IONDRVFramebuffer` at `20000` cleanly and hosting AGDC).
  - For each active head (`0` in Mode 2; `0..N` in Phase 1B Mode 3), `AMDGarnetAPUDisplayController` instantiates an internal C++ `GapuDisplayHead` state object and attaches **`AMDGarnetAPUFramebuffer` directly as its client/child** (`IOPCIDevice -> AMDGarnetAPUDisplayController -> AMDGarnetAPUFramebuffer[0..N]`).
  - Pass 2 of both `IOAccelDisplayMachine::init` and `AMDHWDisplay::detectBuiltIn` discovers every head natively with zero extra IORegistry hop.

#### Verified `AMDHWDisplay::getDisplayInfo()` Handshake Contract
- Queries `iofb->getAttribute('wsaa' = 0x77736161, &val)` (optional).
- Queries `iofb->getAttribute('amtr' = 0x616d7472, &val)`: returning `kIOReturnSuccess (0)` or `kIOReturnBadArgument (0xe00002d8)` sets the atomic-flip capability bit `0x100`.
- Reads `ATY,fb_offset` (`OSData`, 8-byte `uint64_t`, must be non-zero inside minimal UMA floor) and `ATY,fb_size` (`OSData`, 4-byte `uint32_t`).
- Queries `iofb->getAttributeForConnection(fbIndex, 'enab' = 0x656e6162, &val)`.

#### Verified `AmdAgdcServices::vendor_doDeviceAttribute` Command Selectors
Decoded directly from `AMDRadeonX6000Framebuffer` jump tables:
- **Framebuffer / EDID (`0x0701..0x0707`):**
  - `0x0701` `setFbOnline`
  - `0x0704` `injectFbEvent`
  - `0x0706` `setDPLinkConfigForFB`
  - `0x0707` `setFbEdid`
- **Link & Port (`0x0920..0x0928`):**
  - `0x0920` `setMultiLinkConfig`
  - `0x0921` `getLinkConfig` *(required minimal selector for CoreDisplay / SkyLight)*
  - `0x0923` `registerLinkControl`
  - `0x0925` `getPortStatus`
  - `0x0926` `setAudioAssociation`
  - `0x0927` `getCallbackCapabilities`
  - `0x0928` `setDpSleepValue`
- **Capabilities & Streams (`0x0975..0x0991`):**
  - `0x0975` / `0x0976` `getAGDCDiagnoseInfoSize` / `getAGDCDiagnoseInfo`
  - `0x0977` / `0x0978` `getScanoutResourceConfig`
  - `0x0979` `getVrrCapability`
  - `0x0980` `getGpuCapability` *(required minimal selector)*
  - `0x0981` / `0x0985` `setStreamAssociation`, `0x0982` `getStreamRequest`, `0x0983` `i2cStreamAccess`, `0x0984` `getI2cCapabilities`, `0x0986` `getEdidFromStream`, `0x0987` `setStreamState`, `0x0988` `setDPLinkConfigForStream`, `0x0989` `releaseMultiLinkConfig`, `0x0991` `getDscCapability`.

---

### 1.3 Kernel iGPU Semantics (`D8`) & `populateAccelConfig`

Disassembly of `AMDRadeonX6000_AMDGraphicsAccelerator::populateAccelConfig(IOAccelConfig*)` verified:
- Reads `"CFG_USE_DPT"` from `IOPCIDevice` and publishes `IOAccelDisplayPipeCapabilities` (`DisplayPipeSupported`, `TransactionsSupported`).
- **Native `"headless"` property support:** Reads `OSBoolean` `"headless"` from `IOPCIDevice`; when true, sets bit **`0x800`** (`isHeadless`) in `config->configBits` (`+0x8`) **without any binary patch**.
- **Low-power bit:** ORs `0x30804200` into `config->configBits` (`+0x8`); setting bit `0x400` (`0x30804600`) in a post-hook on `populateAccelConfig` exposes `MTLDevice.isLowPower = YES` cleanly for our owned 610M instance only.
- **Working-set / VRAM budget:** Writes `hwMem->getTotalVRAM()` to `config+0x20` and `0xc00000000` (48 GiB VA cap) to `config+0x58`.

---

## 2. Verified macOS 26 Tahoe (`25G332`) Kernel Symbol Corrections

All Phase 0/1A symbols were verified directly against Mach-O `LC_FILESET_ENTRY` + `LC_SYMTAB` in `SystemKernelExtensions.kc` and `BootKernelExtensions.kc`:

| Module | Key Verified Symbols | Notable Tahoe `25G332` Findings |
|---|---|---|
| **`BootKernelExtensions.kc` (XNU / IOPCIFamily)** | `_cs_validate_page`, `_cs_validate_range`, `IOPCIDevice::extendedConfigRead{8,16,32}`, `IODTNVRAM`, `AppleACPIPlatformExpert` | All present for stock-AMFI-safe UMD patching, per-device PCI hooks, and ACPI `VFCT` extraction. |
| **`AMDRadeonX6000HWServices`** | `AMDRadeonX6000_AMDRadeonHWServicesNavi::getMatchProperty()`, `AMDRadeonX6000_AMDRadeonHWServicesSWIP::{start,createTtlInterface}` | Exact HWLibs plugin selection hook point. |
| **`AMDRadeonX6000HWLibs`** | `_ttl_initialize`, `_ttlSetDeviceCapabilityEntry`, `_IpiGetDiscoveryInfo`, `_gc_get_hw_version`, `_psp_asic_type_init`, `_psp_cmd_km_submit`, `_smu_{sw,hw}_{init,exit}`, `_Phw_SwSmu_PowerGateVcn`, `_Phw_CommonDynamicState_ApplyClocksAdjustRules`, `_PEM_ExcuteEventChain`, `_pcie_ip_sw_init`, `_vm_10_3_3_hw_init`, `_vm_10_1_get_uma_physical_fb_offset`, `_gc_10_3_1_initialize_utcl2_bypass_groups`, `_gc_10_1_cp_dma_copy`, `_mmhub_2_3_0_initialize_registers`, `_sdma_5_2_3_ucode`, `_gc_10_3_4_*` (17 syms), `AmdTtlServices::getFirmware` | **23/23** target symbols confirmed present. |
| **`AMDRadeonX6000`** | `AMDGraphicsAccelerator::{populateAccelConfig,createHWInterface,fillGartParameters}`, `AMDRTHardware::getHWChannel`, `AMDHardware::getHWChannel`, `AMDHWDisplay::{init,getDisplayInfo,detectBuiltIn,getDisplayPipeTransactionFlip}`, `AMDHWMemory::{init,initVRAMInfo,enableAllocations,allocateLargeBlocks,allocateNonContiguous,adjustVRAMAddress}`, `AMDAccelVidMemory::{allocPhysical,deallocPhysical,getPhysicalSegment}`, `AMDGFX10VMM::{getPDEValue,getPTEValue}`, `AMDGFX10HWGart::getEntryValue`, **`AMDMMHub_2_1_1::fillVMRegisters`** (+ `2_1_0`, `2_0_0`), `AMDNavi23Hardware::collect_stb`, `AMDAccelEventMachine::waitForStamp`, `AMDAccelResourceAddr2::shouldAllocScanoutDcc` | **Important correction:** Navi 23 (`0x73FF`) instantiates **`AMDMMHub_2_1_1`** (not `AMDMMHub_2_0_0`); Phase 1A MMHUB 2.3/2.4 remap must hook `AMDMMHub_2_1_1::fillVMRegisters` (and guard `2_0_0`/`2_1_0` if reached). |
| **`AMDRadeonX6000Framebuffer`** | `AMDRadeonX6000_AmdGpuWrangler`, `AMDRadeonX6000_AmdRadeonFramebuffer::start(IOService*)`, `AMDRadeonX6000_AmdAgdcServices::vendor_doDeviceAttribute` | Selective decline on `GarnetAPUOwner` devices leaves coexisting GPUs untouched. |
| **`IOAcceleratorFamily2`** | `IOAccelMemory::{testAllEvent,pruneOrphanedMappings}`, `IOAccelDisplayMachine::{init,found_framebuffer}`, `IOGraphicsAccelerator2::initializeConfigStructure` | Confirmed 1-hop display discovery and `vtrim` reclamation symbols. |

### 2.1 Verified `AMD_GFX10_VM_REGS_PER_HUB` (214 Slots) & MMHUB 2.3/2.4 Remap

Cross-disassembly of `AMDRadeonX6000_AMDMMHub_2_1_1::fillVMRegisters` and `AMDRadeonX6000HWLibs::_mmhub_2_3_0_initialize_registers` verified the exact 214-dword struct layout (`0x358` bytes) and MMHUB 2.3/2.4 remap (anchored at **MMHUB IP Discovery segment 1**, unlike MMHUB 2.0/2.1 segment 0):
- **Header (12 dwords, `+0x00..+0x2c`):** `MMMC_VM_MX_L1_TLB_CNTL` (`seg1 + 0x8f3`, bit 6 = `ENABLE_ADVANCED_DRIVER_MODEL`), `VM_L2_CNTL{1,2,3,4}` (`seg1 + 0x700/0x701/0x702/0x718`), and fault status/addr registers (`seg1 + 0x708..0x70e`, exact `+0x80` shift from MMHUB 2.1.1).
- **16 VMIDs (`+0x30..+0x1ec`, 7 dwords = 28 bytes/VMID):** `BASE_LO/HI` (`seg1 + 0x940/0x941 + 8*i`), `START_LO/HI` (`seg1 + 0x942/0x943 + 8*i`), `END_LO/HI` (`seg1 + 0x944/0x945 + 8*i`), `CNTL` (`seg1 + 0x740 + i`).
- **18 Invalidation Engines (`+0x1f0..+0x354`, 5 dwords = 20 bytes/engine):** `ADDR_RANGE_LO/HI` (`seg1 + 0xa03/0xa04 + 8*e`), `REQ` (`seg1 + 0xa01 + 8*e`), `ACK` (`seg1 + 0xa02 + 8*e`), `SEM` (`seg1 + 0xa00 + 8*e`).
- **Additional Verified `25G332` Offsets:** `_vm_10_1_get_uma_physical_fb_offset` checks `vm+0xc & 0x18` (storing `fb_offset << 24` at `vm+0x210`); `AMDAccelEventMachine::waitForStamp` reads hw event pointer at `+0xd38` and accelerator at `+0x10`; `AMDGFX10Hardware::updateHWInfoClocks` writes clock field at `+0x198`.

### 2.2 Verified IP Discovery, SMU 13, Firmware Autoload, UTCL2 & Swizzle Details (`25G332`)

Direct disassembly of `AMDRadeonX6000HWLibs` and `AMDRadeonX6000` plus MIT Linux `amdgpu` reference headers (`soc15_hw_ip.h`, `mp_13_0_5_offset.h`, `smu_v13_0_5_ppsmc.h`, `smu_v13_0_1_ppsmc.h`) verified the following real-silicon invariants:
- **IP Discovery Normalization at `_create_discovery_tbl` (`0xc4af0d4`):** Rather than patching `_IpiGetDiscoveryInfo` (which returns a `0xe44`-byte SWIP table), post-hooking `_create_discovery_tbl(void *ipConfig)` normalizes all v1/v2/v3 tables once at the source (`+0x1c`: `numSlots`, `+0x20 + s*0x260`: `{appleBlockType, numInst, inst[10]}` with `0x3c`-byte per-instance records storing `uint32_t major/minor/rev` at `+0x00/+0x04/+0x08`). Verified `_get_hw_block_type` inverse map: `4=MP1(1)`, `6=THM(3)`, `7=SMUIO(4)`, `11=GC(11)`, `12=VCN(12)`, `16=DMU(271)`, `27=MMHUB(34)`, `28=ATHUB(35)`, `33=OSSSYS(40)`, `34=HDP(41)`, `35=SDMA0(42)`, `66=NBIF(108)`, `70=UMC(150)`, `75=MP0(255)`.
- **SMU 13.0.5 (`gc_10_3_6`) vs SMU 13.0.8 (`gc_10_3_7`) Mailboxes & PPSMC:**
  - SMU 13.0.5 SMN: `C2PMSG_2 = 0x03B10508`, `C2PMSG_33 (RESP) = 0x03B10984`, `C2PMSG_34 (ARG) = 0x03B10988`; PPSMC IDs `PowerDownVcn=0x05`, `PowerUpVcn=0x06`, `SetHardMinVcn=0x07`, `PowerDownJpeg=0x12`, `PowerUpJpeg=0x13`, `DisallowGfxOff=0x17`.
  - SMU 13.0.8 SMN: `C2PMSG_66 = 0x03B10A08`, `C2PMSG_90 (RESP) = 0x03B10A68`, `C2PMSG_82 (ARG) = 0x03B10A48`; PPSMC IDs `PowerDownVcn=0x06`, `PowerUpVcn=0x07`, `SetHardMinVcn=0x08`, `PowerDownJpeg=0x21`, `PowerUpJpeg=0x22`, `DisallowGfxOff=0x1A`, `DisallowZstates=0x26`.
  - `SetHardMinVcn` packs `(VCLK_MHz << 16) | DCLK_MHz` (`0` clears the floor); VCN boost defaults to `auto` (`1`) with a 3-second `thread_call` idle decay so display-awake SMU clamping at 400 MHz does not bottleneck decode throughput.
- **VCN Firmware Format & Fail-Closed `IOGVA*` Suppression:** `AMDRadeonX6000HWLibs` expects `ativvaxy_vcn3_1.dat` without the 256-byte `amdgpu` common header (`findPayload`, not `findRaw`). When `-gapunovcn`, `gapugva=off`, or runtime `vcnHealthy == false`, stripping `IOGVACodec` / `IOGVAHEVC*` / `IOGVAH264*` / `IOGVAScaler` / `IOGVAXDecode` prevents VideoToolbox from submitting work to an unpowered VCN engine.
- **APU PSP Autoload & UTCL2 / STB / Swizzle Guards:**
  - `_gc_fw_autoload_is_completed` (`0xc2816d9`), `_sdma_5_2_1_fw_autoload_is_completed` (`0xc2ce8ae`), and `_sdma_5_2_fw_autoload_is_completed` (`0xc2cdb3c`) poll discrete-only `RLC_RLCS_BOOTLOAD_STATUS` bit 31 and must return completed (`1`) on owned 610M devices.
  - `_gc_10_3_1_initialize_utcl2_bypass_groups` (`0xc2a5586`, writing GC reg `0x67`) must be skipped on GC 10.3.6/10.3.7.
  - `AMDNavi23Hardware::collect_stb` (`0xbe5d8ca`) returns `bool` (`false` on owned 610M via runtime `hwObj` lookup) to prevent 40-second WindowServer hang-recovery deadlocks.
  - `AMDHWAlignManager2::init` (`0xbe2054e`) stores `IAMDHWInterface*` (`AMDHardware*`, returned by `createHWInterface`) at `this+0x10`; `getPreferredSwizzleMode2` (`0xbe2078a`) remaps GFX10 `_X` XOR modes (`21→5`, `22→6`, `25→9`, `26→10`, `27→9/10`) using Tahoe's verified `0xbed6200` swizzle table (leaving `24` `64KB_Z_X` untouched since index `8` is unmapped).
- **Standalone `AMDRadeonX6000GLDriver`:** Unlike `AMDRadeonX6000MTLDriver` (inside `dyld_shared_cache_x86_64h`), `AMDRadeonX6000GLDriver.bundle` ships on disk with its own AddrLib swizzle path (`glrAMD_GFX10_DetermineSwizzleMode`) and is now inspected separately by `tools/audit-userspace-macos.sh`.

---

## 3. Verified Userspace Binary Audit (Tahoe 26.7.2 `25G332` — **COMPLETE**)

Strictly read-only inspection of `dyld_shared_cache_x86_64h`, `AMDRadeonX6000GLDriver.bundle`, `SPDisplaysReporter.spreporter`, and `AppleGVA.framework` on Tahoe `25G332` closed all three userspace items:

1. **`AMDRadeonVADriver2`, `AMDRadeonX6000MTLDriver` & `AMDRadeonX6000GLDriver` (`HwlComputePipeBankXor`):**
   - `AMDRadeonVADriver2` (in `dyld_shared_cache_x86_64h`, `__TEXT` unslid `0x7ffb10b00000`, `vmsize=0xb7850`) exports `_AVD_CreateAVDAccelerator` (`+0x9E0`), `_Addr2ComputePipeBankXor` (`+0x607D0`), and `_ZNK4Addr2V28Gfx10Lib21HwlComputePipeBankXor...` (`+0x81F20`, unslid `0x7ffb10b81f20`).
   - All three UMDs — on-disk `AMDRadeonX6000GLDriver` (`+0x8bab0`), DSC `AMDRadeonX6000MTLDriver` (`__TEXT` unslid `0x7ffb110d4000`, `vmsize=0x4e8570`, `+0x188e50`), and DSC `AMDRadeonVADriver2` (`+0x81f20`) — share a **unique 1/1 identical 35-byte `HwlComputePipeBankXor` prologue**, enabling a single verified pattern across GL, Metal, and VideoToolbox in both Backend 1 (`_cs_validate_range`) and dynamic Backend 2 (`TASK_DYLD_INFO` + 64-bit Mach-O `__TEXT` scanner in `src/common/gapu_macho_scan.c` + `src/plugin/umd/cs_patch.cpp`, with zero hardcoded virtual addresses).
2. **`SPDisplaysReporter.spreporter` (Pure-IORegistry Constraints):**
   - `spdisplays_builtin` (`Bus: Built-In`) and `spdisplays_vram_shared` (`VRAM (Dynamic, Max)`) are hardcoded to PCI `vendor-id == 0x8086` (`+0x8959`) or Apple `device_type == "sgx"` (`+0xa013..+0xa17e`). No pure IORegistry property flips AMD `0x1002` into those branches (and per `D8`, GarnetAPU never spoofs `vendor-id = 0x8086` or binary-patches `SPDisplaysReporter`).
   - `SPDisplaysReporter` reads `AAPL,slot-name` directly (`+0xa1ef` `objectForKey:` -> `sppci_slot_name`), alongside `VRAM,totalMB` / `VRAM,totalsize`, `model`, `gpu-core-count`, `MetalPluginName`, and `IOPCITunnelled`. `pci_owner.cpp` publishes `AAPL,slot-name = "Built In"` cleanly via pure IORegistry.
3. **`AppleGVA.framework` (Defaults, Board-IDs & IORegistry Keys):**
   - Domain: `com.apple.AppleGVA`.
   - Verified defaults keys: `gvaForceAMDAVCDecode`, `gvaForceAMDHEVCDecode`, `gvaForceAMDAVCEncode`, `gvaForceAMDKE`, `gvaAMDPerformanceMode`, `forceOfflineRenderer`, `enableGVALB`. `tools/install.sh --apply-gva-defaults` exposes a Full-SIP userspace helper configuring the four verified AMD decode/encode/performance defaults (`gvaForceAMDAVCDecode`, `gvaForceAMDHEVCDecode`, `gvaForceAMDAVCEncode`, `gvaAMDPerformanceMode`).
   - `hasOfflineRenderer` checks `board-id` against `Mac-27AD2F918AE68F61`, `Mac-7BA5B2D9E42DDD94`, and `Mac-F60DEB81FF30ACF6`.
   - IORegistry keys read by `AppleGVA`: `IOGVACodec`, `IOGVAHEVCDecode`, `IOGVAHEVCDecodeCapabilities`, `IOGVAVP9Decode`, `IOGVAVP9DecodeCapabilities`, and `IOGVAScaler` (all stripped fail-closed by `pci_owner.cpp` when `-gapunovcn`, `gapugva=off`, or `!vcnHealthy`).
