# macOS 26 Tahoe (`25G332`) ABI and register notes

Reference notes from static inspection of x86_64 macOS 26.7.2 Tahoe (`25G332`) `BootKernelExtensions.kc`, `SystemKernelExtensions.kc`, `dyld_shared_cache_x86_64h`, `AMDRadeonX6000GLDriver.bundle`, `SPDisplaysReporter.spreporter`, and `AppleGVA.framework`, cross-checked against Linux `amdgpu` and Mesa headers.

Runtime code resolves symbols dynamically and verifies prologues rather than hardcoding single-build RVAs. Addresses below are recorded strictly for auditing and cross-build diffing.

## Kernel modules and hook targets (`25G332`)

| Module | Key verified symbols | Notes |
|---|---|---|
| `BootKernelExtensions.kc` (XNU / IOPCIFamily) | `_cs_validate_page`, `_cs_validate_range`, `IOPCIDevice::extendedConfigRead{8,16,32}`, `IODTNVRAM`, `AppleACPIPlatformExpert` | Direct virtual `IODTNVRAM::sync()` shifted on Tahoe; access NVRAM strictly via `IOService::copyProperty`/`setProperty` and `IONVRAM-SYNCNOW-PROPERTY`. |
| `AMDRadeonX6000HWServices` | `AMDRadeonHWServicesNavi::getMatchProperty`, `AMDRadeonHWServicesSWIP::{start,createTtlInterface}` | HWLibs plugin selection boundary. |
| `AMDRadeonX6000HWLibs` | `_ttl_initialize`, `_ttlSetDeviceCapabilityEntry`, `_create_discovery_tbl`, `_IpiGetDiscoveryInfo`, `_gc_get_hw_version`, `_psp_{sw,hw}_{init,exit}`, `_smu_{sw,hw}_{init,exit}`, `_vm_10_1_get_uma_physical_fb_offset`, `_gc_10_3_1_initialize_utcl2_bypass_groups`, `_mmhub_2_3_0_initialize_registers`, `_gc_fw_autoload_is_completed`, `_sdma_5_2*_fw_autoload_is_completed`, `AmdTtlServices::getFirmware` | `_psp_sw_exit` (`0xc2bd199`) has a 6-byte PIC hazard (`48 85 ff 74 16 55`, short `je` at `+3`) and is left unhooked; `hookPspSwInit` allocates `pspCtx` through Apple's `cosSvcs` so unmodified `_psp_sw_exit` releases it cleanly. |
| `AMDRadeonX6000` | `AMDGraphicsAccelerator::{populateAccelConfig,createHWInterface,fillGartParameters}`, `AMDHardware::getHWChannel`, `AMDHWDisplay::{init,getDisplayInfo,detectBuiltIn,getDisplayPipeTransactionFlip}`, `AMDHWMemory::{init,initVRAMInfo,enableAllocations,adjustVRAMAddress}`, `AMDAccelVidMemory::{allocPhysical,deallocPhysical,getPhysicalSegment,free}`, `AMDGFX10VMM::getPTEValue`, `AMDGFX10HWGart::getEntryValue`, `AMDMMHub_2_1_1::fillVMRegisters`, `AMDNavi23Hardware::collect_stb`, `AMDAccelEventMachine::waitForStamp`, `AMDAccelResourceAddr2::{shouldAllocScanoutDcc,determineMaskMemoryAllocBytesForDccAddr2}`, `AMDHWAlignManager2::{init,getPreferredSwizzleMode2}` | Navi 23 (`0x73FF`) instantiates `AMDMMHub_2_1_1` (not `AMDMMHub_2_0_0`). `AMDAccelVidMemory::free()` (`0xbdfab16`) is 6-byte PIC-safe and hooks object teardown for `shared_ram` and `vtrim`. |
| `AMDRadeonX6000Framebuffer` | `AmdGpuWrangler`, `AmdRadeonFramebuffer::start`, `AmdAgdcServices::vendor_doDeviceAttribute` | Declined only when provider matches an owned 610M `IOPCIDevice`. |
| `IOAcceleratorFamily2` | `IOGraphicsAccelerator2::{acceleratorLock,acceleratorUnlock}`, `IOAccelMemory::{getPrepareCount,testAllEvent,pruneOrphanedMappings}`, `IOAccelDisplayMachine::{init,found_framebuffer}` | `vtrim` takes `acceleratorLock()` and checks `getPrepareCount() == 0` before calling `testAllEvent()` / `pruneOrphanedMappings()`. |

## Shared-RAM Mechanism B (`AMDHWMemory`, `AMDGFX10VMM`)

- `AMDRadeonX6000_AMDHWMemory` fields populated by `initVRAMInfo()`:
  - `+0x40`: `vram_total_size`
  - `+0x48`: `vram_cpu_visible_size` (BAR0 CPU-visible window, kept at real BIOS UMA size)
  - `+0x50`: `vram_mc_base` (`fb_start`)
  - `+0x68`: CPU-visible lower `IOAccelMemoryAllocator2` pool (`[fb_start, fb_start + vram_cpu_visible_size)`), used for scanout, page tables, and firmware metadata
  - `+0x70`: GPU-only invisible upper `IOAccelMemoryAllocator2` pool (`[fb_start + vram_cpu_visible_size, fb_start + vram_total_size)`), initialized natively when `+0x40 != +0x48`
- `AMDGFX10VMM::getPTEValue(level, phys, flags, frag)` encoding (`25G332`):
  - `flags & 0x03` -> PTE bits `[6:5]` (`READABLE | WRITEABLE`)
  - `flags & 0x04` -> PTE bit `4` (`EXECUTABLE`)
  - `flags & 0x08` -> PTE bit `1` (`PTE_SYSTEM`)
  - `flags & 0x10` -> `0` selects `MTYPE_UC (3 << 48)`, `1` selects `MTYPE_NC (0)`
  - `flags & 0x20` -> PTE bit `2` (`PTE_SNOOPED`)
  - `flags & 0x100` -> PTE bit `58` (`TMZ`)
  - `frag & 0x1f` -> PTE bits `[11:7]`
- `AMDGFX10HWGart::getEntryValue`: `(phys & 0x0000FFFFFFFFF000ULL) | 0x3000000000077ULL`.
- Mechanism B tags DDR5 system-RAM segments with bit 62 (outside the 48-bit physical address mask) in `getPhysicalSegment`, passes bit-62 addresses through `adjustVRAMAddress` without adding `vram_base_offset`, and clears bit 62 in `getPTEValue` while forcing `PTE_SYSTEM | PTE_SNOOPED`.
- `AMDAccelResourceAddr2::shouldAllocScanoutDcc()` reads `accel + 0x1f24` bit 0.

## MMHUB 2.3/2.4 VM registers (`AMD_GFX10_VM_REGS_PER_HUB`)

Cross-disassembly of `AMDMMHub_2_1_1::fillVMRegisters` and `_mmhub_2_3_0_initialize_registers` (`0xc2a5620`) confirms a 214-dword (`0x358`-byte) table anchored at MMHUB IP Discovery segment 1 (unlike MMHUB 2.0/2.1 segment 0):

- Header (12 dwords, `+0x00..+0x2c`): `MMMC_VM_MX_L1_TLB_CNTL` (`seg1 + 0x8f3`, bit 6 = `ENABLE_ADVANCED_DRIVER_MODEL`), `VM_L2_CNTL{1,2,3,4}` (`seg1 + 0x700/0x701/0x702/0x718`), and fault registers (`seg1 + 0x708..0x70e`, shifted `+0x80` relative to MMHUB 2.1.1).
- 16 VMIDs (`+0x30..+0x1ec`, 7 dwords each): `BASE_LO/HI` (`seg1 + 0x940/0x941 + 8*i`), `START_LO/HI` (`seg1 + 0x942/0x943 + 8*i`), `END_LO/HI` (`seg1 + 0x944/0x945 + 8*i`), `CNTL` (`seg1 + 0x740 + i`).
- 18 invalidation engines (`+0x1f0..+0x354`, 5 dwords each): `ADDR_RANGE_LO/HI` (`seg1 + 0xa03/0xa04 + 8*e`), `REQ` (`seg1 + 0xa01 + 8*e`), `ACK` (`seg1 + 0xa02 + 8*e`), `SEM` (`seg1 + 0xa00 + 8*e`).
- `_vm_10_3_configure_memory` (`0xc2a7f2f`) disables MMHUB AGP in default `ZfbMode == 0` (`AGP_BASE = 0`, `AGP_BOT = 0x00FFFFFF`, `AGP_TOP = 0`); VMID 0 system-memory mappings use `AMDHWGart` (`AMDHardware + 0x378`, `vtable + 0x2e0`).
- `_vm_10_1_get_uma_physical_fb_offset` checks `vm + 0xc & 0x18` and writes `fb_offset << 24` to `vm + 0x210`.

## IP Discovery, PSP 13, and SMU 13 (`25G332`)

### IP Discovery (`_create_discovery_tbl`, `0xc4af0d4`)

Normalizing in a post-hook on `_create_discovery_tbl(void *ipConfig)` covers v1, v2, and v3 tables once at the source:

- `+0x1c`: `numSlots`
- `+0x20 + s * 0x260`: `{ appleBlockType, numInst, inst[10] }`, each instance `0x3c` bytes with `uint32_t major/minor/rev` at `+0x00/+0x04/+0x08`
- `_get_hw_block_type` inverse map: `4=MP1(1)`, `6=THM(3)`, `7=SMUIO(4)`, `11=GC(11)`, `12=VCN(12)`, `16=DMU(271)`, `27=MMHUB(34)`, `28=ATHUB(35)`, `33=OSSSYS(40)`, `34=HDP(41)`, `35=SDMA0(42)`, `66=NBIF(108)`, `70=UMC(150)`, `75=MP0(255)`

### `_ttlIsApuDevice` callers (`0xc31a78e`)

1. `_ttl_sw_init` (`0xc3038f1`): sets internal device attr `3`.
2. `_TtlRtsQueryGpuInfo` (`0xc3075b2`): query 5 (`ASIC_TYPE`) sets bit 0; leaving `0` keeps Navi 23 accelerator paths intact.
3. `_ipi_gvm_hw_init` (`0xc310cba`): sets `vmHwIn + 0x04` bit 3, consumed only by `_vm_10_1_get_uma_physical_fb_offset` (overridden by `gc_golden.cpp`).
4. `_ipi_psp_hw_init` (`0xc316248`): stores `isApu` at `hwIn + 0x38` (handled by `psp13.cpp`).
5. `_ipi_smu_sw_init` (`0xc31732b`): stores `isApu << 6` in `smuInitIn + 0x264` bit 6 (handled by `smu13.cpp`).

### PSP 13 ABI (`_psp_sw_init` `0xc2bb9c0`, `_psp_hw_init` `0xc2bbfe2`, `_psp_hw_exit` `0xc2bcf50`)

- `cosSvcs` allocator (`cosSvcs->+0x10`) prepends an 8-byte handle at `rawPtr` and returns `rawPtr + 8` (matching `_psp_cos_alloc_memory` at `0xc2be960`), allocating `0x7e50` bytes with `cgsSvcs` at `+0x08` and `cosSvcs` at `+0x10`.
- `cgsSvcs` GPU-MC allocator (`_psp_cgs_alloc_memory` `0xc2beef4`): invokes `cgsSvcs->+0x10(cgsSvcs->+0x08, &in[32B], &out[40B])` (`memType`: `1` = visible VRAM, `2` = invisible VRAM, `3` = GART; `flags`: `0` for type 1, `1` for type 2/3), returning `gpuMcAddr (+0x00)`, `cpuPtr (+0x08)`, and `memHandle (+0x20)`. Release invokes `cgsSvcs->+0x20(cgsSvcs->+0x08, &freeIn[40B])` with `memType - 1` at `+0x00`.
- `hwIn` (`0x40` B) and `hwOut` (`0x138` B) callback table spans `+0x08..+0x120`: `+0x08` `_psp_load_firmware`, `+0x10` `_psp_get_firmware_load_status`, `+0x20` `_psp_event_notification`, `+0x28` `_psp_update_vcn_sram`, `+0xa8` `_psp_full_asic_reset`, `+0xb0` `_psp_security_feature_caps_query`, `+0xe8` `_psp_program_register`, `+0xf0` `_psp_collect_diag_info`, `+0x108` `_psp_query_hw_context`.
- Hardware MP0 GPCOM commands: `LOAD_TOC=0x20`, `SETUP_TMR=0x05`, `LOAD_ASD=0x04`, `LOAD_IP_FW=0x06`, `DESTROY_TMR=0x07`, `AUTOLOAD_RLC=0x21`. `C2PMSG_67` is dword-indexed (`+16` dwords per 64-byte `psp_gfx_rb_frame`). `DMCUB` (`0x23` / `GFX_FW_TYPE_DMUB=51`) is always skipped.
- Autoload and guard offsets: `_gc_fw_autoload_is_completed` (`0xc2816d9`), `_sdma_5_2_1_fw_autoload_is_completed` (`0xc2ce8ae`), `_sdma_5_2_fw_autoload_is_completed` (`0xc2cdb3c`), `_gc_10_3_1_initialize_utcl2_bypass_groups` (`0xc2a5586`), `AMDNavi23Hardware::collect_stb` (`0xbe5d8ca`).

### SMU 13 ABI (`_smu_sw_init` `0xc2dd1c3`)

- Validates `initInSize == 0x2c0`, `initOutSize == 0x50`, `version == 1`, allocates `0x7b0`-byte `smuCtx` with `cgsSvcs` (`initIn + 0x2b0`) at `+0x08` and `cosSvcs` (`initIn + 0x2b8`) at `+0x10`.
- Mailboxes:
  - SMU 13.0.5 (`gc_10_3_6`): `C2PMSG_2 = 0x03B10508`, `C2PMSG_33 (RESP) = 0x03B10984`, `C2PMSG_34 (ARG) = 0x03B10988`; `PowerDownVcn=0x05`, `PowerUpVcn=0x06`, `SetHardMinVcn=0x07`, `SetDriverDramAddrHigh/Low=0x0B/0x0C`, `TransferTableSmu2Dram=0x0D`, `PowerDownJpeg=0x12`, `PowerUpJpeg=0x13`, `DisallowGfxOff=0x17`.
  - SMU 13.0.8 (`gc_10_3_7`): `C2PMSG_66 = 0x03B10A08`, `C2PMSG_90 (RESP) = 0x03B10A68`, `C2PMSG_82 (ARG) = 0x03B10A48`; `PowerDownVcn=0x06`, `PowerUpVcn=0x07`, `SetHardMinVcn=0x08`, `SetDriverDramAddrHigh/Low=0x0D/0x0E`, `TransferTableSmu2Dram=0x0F`, `PowerDownJpeg=0x21`, `PowerUpJpeg=0x22`, `DisallowGfxOff=0x1A`, `DisallowZstates=0x26`.
- `fnTableOut` implements 21 callback slots (`+0x08..+0xa8`): `+0x08` event notify, `+0x10` full ASIC reset (Mode 2 APU reset only; discrete BACO returns `4`), `+0x38` thermal control, `+0x48` DPM control (20-entry table `0..19`), `+0x50` power control (VCN0/JPEG PG), `+0x70` GFXOFF control (`cmd == 0` -> `AllowGfxOff`, `cmd == 1` -> `DisallowGfxOff`), `+0x78` system features (`PrepareMp1ForUnload`), `+0x88` power feature caps, `+0x90` PM log (metrics table 7 via `TransferTableSmu2Dram`), plus APU no-ops and unsupported (`4`) stubs for fan/overdrive/I2C/STB.
- `SetHardMinVcn` packs `(VCLK_MHz << 16) | DCLK_MHz` (`0` clears the floor).

## VCN 3.0 / 3.1.x RBC wire protocol

Cross-checked against Linux `vcn_v3_0.c`, `vcn_v2_0.c`, `soc15d.h`, and Mesa `ac_vcn_dec.h`:

- `PACKET0` ring/IB header format (`soc15d.h`): `(0 << 30) | (n << 16) | (reg & 0xFFFF)`.
- VCN 3.0 ring/IB `PACKET0` register arguments use 16-bit VCN-internal offsets (not full SOC15 `vcnSeg0Base + offset`):
  - `mmUVD_GPCOM_VCPU_DATA0` = `0x0265`, `DATA1` = `0x0266`, `CMD` = `0x0267` (`VCN_DEC_KMD_CMD = 0x80000000`)
  - `mmUVD_ENGINE_CNTL` = `0x026D`, `mmUVD_NO_OP` = `0x0029`
  - `mmUVD_LMI_RBC_IB_VMID` = `0x038C`, `IB_64BIT_BAR_LOW` = `0x03B4`, `IB_64BIT_BAR_HIGH` = `0x03B5`, `IB_SIZE` = `0x03B6`
  - `mmUVD_GP_SCRATCH8` = `0x03C8` (private fence target), `mmUVD_GP_SCRATCH9` = `0x03C9` (Apple's ring fence, preserved across RBC switches)
- Ring sequence wraps IB execution with `VCN_DEC_KMD_CMD` `PACKET_START` (`0x00000004`) and `PACKET_END` (`0x00000008`), followed by `VCN_DEC_CMD_FENCE` (`0x00000000`) and internal `NO_OP` (`0x0029`) padding to 8-dword alignment.
- Mesa `ac_vcn_dec.h` IB/message IDs: `RDECODE_CMD_BITSTREAM_BUFFER = 0x100`, `RDECODE_CMD_IT_SCALING_TABLE_BUFFER = 0x204`, `RDECODE_CMD_CONTEXT_BUFFER = 0x206`, `RDECODE_CODEC_H265 = 0x10`, `RDECODE_CODEC_VP9 = 0x11`, `RDECODE_CODEC_AV1 = 0x13`, `RDECODE_MESSAGE_VP9 = 0x0E`.
- `AMDRadeonX6000HWLibs` expects `ativvaxy_vcn3_1.dat` without the 256-byte `amdgpu` firmware common header (stripped payload).

## Display handshake, AGDC, and iGPU identity (`25G332`)

- **1-hop framebuffer discovery:** `IOAccelDisplayMachine::init` and `AMDHWDisplay::detectBuiltIn` check direct `IOPCIDevice` children and one level of clients below them.
- **`AMDHWDisplay::getDisplayInfo()` contract:** queries `'wsaa'` (`0x77736161`), `'amtr'` (`0x616d7472`, returning `0` or `kIOReturnBadArgument` sets atomic-flip capability `0x100`), `ATY,fb_offset` (8-byte `OSData`, non-zero inside lower real UMA), `ATY,fb_size` (4-byte `OSData`), and `'enab'` (`0x656e6162`).
- **Verified `AmdAgdcServices::vendor_doDeviceAttribute` selectors:**
  - Framebuffer/EDID: `0x0701` `setFbOnline`, `0x0704` `injectFbEvent`, `0x0706` `setDPLinkConfigForFB`, `0x0707` `setFbEdid`
  - Link/port: `0x0920` `setMultiLinkConfig`, `0x0921` `getLinkConfig`, `0x0923` `registerLinkControl`, `0x0925` `getPortStatus`, `0x0926` `setAudioAssociation`, `0x0927` `getCallbackCapabilities`, `0x0928` `setDpSleepValue`
  - Capabilities/streams: `0x0975`/`0x0976` diagnose info, `0x0977`/`0x0978` scanout resource config, `0x0979` `getVrrCapability`, `0x0980` `getGpuCapability`, `0x0981..0x0989` stream/I2C/EDID/DP-link controls, `0x0991` `getDscCapability`
- **`populateAccelConfig(IOAccelConfig*)`:** reads `OSBoolean` `"headless"` from `IOPCIDevice` to set `configBits` (`+0x8`) bit `0x800`; setting bit `0x400` in a post-hook exposes `MTLDevice.isLowPower = YES`. Writes `hwMem->getTotalVRAM()` to `config + 0x20` and `0xc00000000` (48 GiB VA cap) to `config + 0x58`.
- **`AMDHWAlignManager2` (`init` `0xbe2054e`, `getPreferredSwizzleMode2` `0xbe2078a`):** stores `IAMDHWInterface*` at `this + 0x10`; remaps GFX10 `_X` XOR modes (`21->5`, `22->6`, `25->9`, `26->10`, `27->9/10`, leaving `24` untouched).

## Userspace audit (`25G332`)

- **Identical `HwlComputePipeBankXor` prologue across all three UMDs:** on-disk `AMDRadeonX6000GLDriver` (`+0x8bab0`), DSC `AMDRadeonX6000MTLDriver` (`__TEXT` unslid `0x7ffb110d4000`, `+0x188e50`), and DSC `AMDRadeonVADriver2` (`__TEXT` unslid `0x7ffb10b00000`, `+0x81f20`) share a unique 35-byte `Gfx10Lib::HwlComputePipeBankXor` prologue, allowing one verified pattern in both `_cs_validate_range` and dynamic Mach-O scanning (`gapuumd=vm`).
- **`SPDisplaysReporter.spreporter`:** `spdisplays_builtin` and `spdisplays_vram_shared` are hardcoded to `vendor-id == 0x8086` (`+0x8959`) or `device_type == "sgx"`. `SPDisplaysReporter` reads `AAPL,slot-name` (`+0xa1ef`), `VRAM,totalMB`/`VRAM,totalsize`, `model`, `gpu-core-count`, and `MetalPluginName` directly from IORegistry. GarnetAPU never spoofs `vendor-id = 0x8086` and never binary-patches `SPDisplaysReporter`.
- **`AppleGVA.framework` (`com.apple.AppleGVA`):** verified defaults keys are `gvaForceAMDAVCDecode`, `gvaForceAMDHEVCDecode`, `gvaForceAMDAVCEncode`, `gvaForceAMDKE`, `gvaAMDPerformanceMode`, `forceOfflineRenderer`, and `enableGVALB`. `hasOfflineRenderer` checks board IDs `Mac-27AD2F918AE68F61`, `Mac-7BA5B2D9E42DDD94`, and `Mac-F60DEB81FF30ACF6`. `AppleGVA` reads `IOGVACodec`, `IOGVAHEVCDecode`, `IOGVAHEVCDecodeCapabilities`, `IOGVAVP9Decode`, `IOGVAVP9DecodeCapabilities`, and `IOGVAScaler`.
