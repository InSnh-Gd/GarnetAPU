// SPDX-License-Identifier: MIT
#include "psp13.hpp"

#include "fw_store.hpp"
#include "gapu_abi_probe.h"
#include "gapu_psp13.h"
#include "gc_golden.hpp"
#include "ip_discovery.hpp"
#include "mem/shared_ram.hpp"
#include "mode_policy.hpp"
#include "pci_owner.hpp"
#include "resolver.hpp"

#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <string.h>

namespace {

// Verified Tahoe 25G332 AmdTtlServices::getFirmware output descriptor layout.
struct GapuTtlFwInfo {
    void    *dstBuf;     // +0x00
    uint32_t dstCap;     // +0x08
    uint32_t actualSize; // +0x0c
};

// Verified Tahoe 25G332 _IpiSetFwEntry input descriptor (0x28 bytes, 5 qwords).
struct GapuIpiFwEntry {
    uint32_t    cgsFwType;  // +0x00 (0..0x2c)
    uint32_t    reserved04; // +0x04
    const void *data;       // +0x08
    uint32_t    size;       // +0x10
    uint32_t    jtOffset;   // +0x14
    void       *memHandle;  // +0x18
    uint32_t    version;    // +0x20
    uint32_t    featureVer; // +0x24
};
static_assert(sizeof(GapuIpiFwEntry) == 0x28u, "GapuIpiFwEntry must be 0x28 bytes");

// Verified Tahoe 25G332 _psp_cmd_km_buf_prep software PSP command header (Apple-compat fallback).
struct GapuPspSwCmd {
    uint32_t cmdId;      // +0x00 (1=LOAD_TA, 4=LOAD_ASD, 5=SETUP_TMR, 6=LOAD_IP_FW, 0xc=LOAD_TOC, 0xd=AUTOLOAD)
    uint32_t bufAddrLo;  // +0x04
    uint32_t bufAddrHi;  // +0x08
    uint32_t bufSize;    // +0x0c
    uint32_t arg10;      // +0x10 (fwType for cmdId==6)
};

// Verified Tahoe 25G332 _psp_cos_alloc_memory descriptor layouts.
struct AppleCosAllocIn {
    uint32_t nonPaged;   // +0x00 (1)
    uint32_t pad04;      // +0x04 (0)
    uint32_t tag;        // +0x08 (6)
    uint32_t pad0c;      // +0x0c (0)
    uint64_t size;       // +0x10 (reqSize + 8)
};
static_assert(sizeof(AppleCosAllocIn) == 0x18u, "AppleCosAllocIn must be 0x18 bytes");

struct AppleCosAllocOut {
    void *rawPtr;        // +0x00
    void *handle;        // +0x08
};
static_assert(sizeof(AppleCosAllocOut) == 0x10u, "AppleCosAllocOut must be 0x10 bytes");

// Verified Tahoe 25G332 _psp_cgs_alloc_memory / _psp_cgs_release_memory descriptor layouts.
struct AppleCgsAllocIn {
    uint32_t memType;    // +0x00 (1=vis VRAM, 2=invis VRAM, 3=GART)
    uint32_t pad04;      // +0x04
    uint64_t size;       // +0x08
    uint32_t align;      // +0x10
    uint32_t flags;      // +0x14 (0 for type 1, 1 for type 2/3)
    uint64_t pad18;      // +0x18
};
static_assert(sizeof(AppleCgsAllocIn) == 0x20u, "AppleCgsAllocIn must be 0x20 bytes");

struct AppleCgsAllocOut {
    uint64_t gpuMcAddr;  // +0x00
    void    *cpuPtr;     // +0x08
    uint64_t rsvd10[2];  // +0x10
    void    *memHandle;  // +0x20
};
static_assert(sizeof(AppleCgsAllocOut) == 0x28u, "AppleCgsAllocOut must be 0x28 bytes");

struct AppleCgsFreeIn {
    uint32_t memTypeMinus1; // +0x00 (memType - 1)
    uint32_t pad04;         // +0x04
    uint64_t gpuMcAddr;     // +0x08
    uint64_t size;          // +0x10
    void    *cpuPtr;        // +0x18
    void    *memHandle;     // +0x20
};
static_assert(sizeof(AppleCgsFreeIn) == 0x28u, "AppleCgsFreeIn must be 0x28 bytes");

// Verified Tahoe 25G332 _psp_hw_init input descriptor (0x40 bytes) & FW array entry (0x28 bytes).
struct ApplePspHwFwEntry {
    uint32_t    entrySize;   // +0x00 (0x28)
    uint32_t    appleFwType; // +0x04
    uint32_t    flags;       // +0x08
    uint32_t    pad0c;       // +0x0c
    const void *data;        // +0x10
    uint32_t    size;        // +0x18
    uint32_t    jtOffset;    // +0x1c
    void       *memHandle;   // +0x20
};
static_assert(sizeof(ApplePspHwFwEntry) == 0x28u, "ApplePspHwFwEntry must be 0x28 bytes");

struct ApplePspHwIn {
    uint32_t                 structSize;     // +0x00 (0x40)
    uint32_t                 fwCount;        // +0x04
    const ApplePspHwFwEntry *fwArray;        // +0x08
    uint64_t                 reservedVramMc; // +0x10
    uint32_t                 eccMode;        // +0x18
    uint8_t                  sriovVf;        // +0x1c
    uint8_t                  sriovPf;        // +0x1d
    uint8_t                  pad1e[2];       // +0x1e
    uint64_t                 tocSize;        // +0x20
    const void              *tocData;        // +0x28
    uint64_t                 tocSlot;        // +0x30
    uint8_t                  isApu;          // +0x38
    uint8_t                  pad39[7];       // +0x39
};
static_assert(sizeof(ApplePspHwIn) == 0x40u, "ApplePspHwIn must be 0x40 bytes");

// Verified Tahoe 25G332 _psp_load_firmware / _psp_get_firmware_load_status / _psp_update_vcn_sram / _psp_event_notification structs.
struct ApplePspLoadFwReq {
    uint32_t    appleFwType; // +0x00
    uint32_t    pad04;       // +0x04
    const void *data;        // +0x08
    uint32_t    size;        // +0x10
    uint32_t    pad14;       // +0x14
};

struct ApplePspFwStatusOut {
    uint32_t header00;   // +0x00
    uint8_t  loaded;     // +0x04
    uint8_t  pad05[3];   // +0x05
    uint64_t fwTmrAddr;  // +0x08
};

struct ApplePspVcnSramReq {
    uint32_t    appleFwType; // +0x00 (0x1c=VCN0_RAM, 0x1d=VCN1_RAM)
    uint32_t    size;        // +0x04
    const void *data;        // +0x08
};

struct ApplePspEventIn {
    uint32_t structSize; // +0x00 (0x10)
    uint32_t eventId;    // +0x04 (0=power_up, 1=power_down, 2=pre_reset, 3=post_reset, 4=diag)
    void    *argPtr;     // +0x08
};

struct ApplePspProgRegReq {
    uint32_t regId;      // +0x00
    uint32_t regValue;   // +0x04
};

using CosAllocFn = int (*)(void *cosCtx, const AppleCosAllocIn *in, AppleCosAllocOut *out);
using CgsAllocFn = int (*)(void *cgsCtx, const AppleCgsAllocIn *in, AppleCgsAllocOut *out);
using CgsFreeFn  = int (*)(void *cgsCtx, const AppleCgsFreeIn *in);

constexpr size_t   kPspPrivateStagingCap  = 0x100000u; // 1 MiB
constexpr uint64_t kNativePspMagic        = 0x4741505550535031ULL; // "GAPUPSP1"
constexpr size_t   kNativePspStateOffset  = 0x40u;     // Inside Apple's 0x7e50-byte pspCtx (after +0x08 cgsSvcs / +0x10 cosSvcs)
constexpr size_t   kMaxCachedFwEntries    = 24u;

struct CachedFwDesc {
    uint32_t       appleFwType;
    const uint8_t *data;
    size_t         size;
};

struct CarveoutMapping {
    IOMemoryDescriptor *desc;
    IOMemoryMap        *map;
};

// Stored inline inside the cosSvcs-allocated pspCtx (>= 0x7e50 bytes), so Apple's unmodified
// _psp_sw_exit frees pspCtx cleanly via cosSvcs without needing a DANGER_6B hook on _psp_sw_exit.
struct NativePspState {
    uint64_t          magic;
    GapuDeviceRecord *rec;
    void             *cgsSvcs;
    void             *cosSvcs;
    uint32_t          mp0Seg0Dw;
    uint64_t          carveoutNextOff;
    uint64_t          carveoutEndOff;
    uint64_t          carveoutMcBase;
    bool              carveoutReady;
    const uint8_t    *tocData;
    size_t            tocSize;
    const uint8_t    *asdData;
    size_t            asdSize;
    uint32_t          cachedFwCount;
    CachedFwDesc      cachedFw[kMaxCachedFwEntries];
    gapu_psp13_ctx_t  core;
};

using PspSwInitFn          = uint32_t (*)(const void *initIn, void *initOut);
using PspHwInitFn          = uint32_t (*)(void *pspCtx, const void *hwIn, void *hwOut);
using PspHwExitFn          = uint32_t (*)(void *pspCtx);
using PspAsicTypeInitFn    = uint32_t (*)(void *pspCtx, const void *asicInfo);
using PspCmdKmSubmitFn     = uint32_t (*)(void *pspCtx, void *cmdBuf, void *respOut, uint32_t *asyncSlot);
using IpiSetFwEntryFn      = bool (*)(void *ipiCtx, const GapuIpiFwEntry *entry);
using GcCosAllocMemHandleFn = void *(*)(void *gcCtx, uint32_t fwSlot, const void *data, uint64_t size);
using TtlGetFirmwareFn     = bool (*)(void *ttlServices, const char *fwName, GapuTtlFwInfo *outInfo);
using GcAutoloadDoneFn     = bool (*)(void *gcCtx);
using SdmaAutoloadDoneFn   = uint32_t (*)(void *sdmaCtx);

mach_vm_address_t gOrgPspSwInit            = 0;
mach_vm_address_t gOrgPspHwInit            = 0;
mach_vm_address_t gOrgPspHwExit            = 0;
mach_vm_address_t gOrgPspAsicTypeInit      = 0;
mach_vm_address_t gOrgPspCmdKmSubmit       = 0;
mach_vm_address_t gOrgIpiSetFwEntry        = 0;
mach_vm_address_t gOrgGcCosAllocMemHandle  = 0;
mach_vm_address_t gOrgTtlGetFirmware       = 0;
mach_vm_address_t gOrgGcAutoloadDone       = 0;
mach_vm_address_t gOrgSdma521AutoloadDone  = 0;
mach_vm_address_t gOrgSdma52AutoloadDone   = 0;

gapu_psp_sw_layout_t gPspSwLayout {};
uint32_t             gPspHwMinOff          = 0;
uint32_t             gPspHwMaxOff          = 0;
uint32_t             gPspHwCount           = 0;
uint32_t             gPspAsicTypeOffset    = 0;
uint32_t             gPspStagingMcOffset   = 0;
uint32_t             gPspStagingCpuOffset  = 0;
bool                 gNativeModeActive     = false;
IOLock              *gPspLock              = nullptr;

// Compact runtime diagnostic counters (survive dmesg rollover via debug.gapu_status).
uint32_t gFwSubCount    = 0;
uint32_t gFwDropCount   = 0;
uint32_t gTaSubCount    = 0;
uint32_t gPspOkCount    = 0;
uint32_t gPspErrCount   = 0;
uint32_t gLastErrCmd    = 0;
uint32_t gLastErrFw     = 0;
uint32_t gLastErrStatus = 0;
uint32_t gLastTmrSize   = 0;

NativePspState *getNativeState(void *pspCtx) {
    if (!pspCtx || !gNativeModeActive || GapuPciOwner::findByPspCtx(pspCtx) == nullptr) {
        return nullptr;
    }
    auto *st = reinterpret_cast<NativePspState *>(static_cast<uint8_t *>(pspCtx) + kNativePspStateOffset);
    return (st->magic == kNativePspMagic) ? st : nullptr;
}

void *appleCosAllocMemory(void *cosSvcs, size_t reqSize) {
    if (!cosSvcs || reqSize == 0u) {
        return nullptr;
    }
    auto *vtbl    = static_cast<uint8_t *>(cosSvcs);
    void *cosCtx  = *reinterpret_cast<void **>(vtbl + 0x08);
    auto  allocFn = *reinterpret_cast<CosAllocFn *>(vtbl + 0x10);
    if (!allocFn) {
        return nullptr;
    }
    AppleCosAllocIn in {};
    in.nonPaged = 1u;
    in.tag      = 6u;
    in.size     = static_cast<uint64_t>(reqSize) + 8ULL;

    AppleCosAllocOut out {};
    if (allocFn(cosCtx, &in, &out) != 0 || !out.rawPtr) {
        return nullptr;
    }
    *reinterpret_cast<void **>(out.rawPtr) = out.handle;
    return static_cast<uint8_t *>(out.rawPtr) + 8u;
}

bool appleCgsAllocMemory(void                   *cgsSvcs,
                         size_t                  size,
                         uint32_t                align,
                         gapu_psp13_mem_domain_t domain,
                         gapu_psp13_mc_buf_t    *outBuf) {
    if (!cgsSvcs || !outBuf || size == 0u) {
        return false;
    }
    memset(outBuf, 0, sizeof(*outBuf));
    auto *vtbl    = static_cast<uint8_t *>(cgsSvcs);
    void *cgsCtx  = *reinterpret_cast<void **>(vtbl + 0x08);
    auto  allocFn = *reinterpret_cast<CgsAllocFn *>(vtbl + 0x10);
    if (!allocFn) {
        return false;
    }

    AppleCgsAllocIn in {};
    in.memType = static_cast<uint32_t>(domain);
    in.size    = static_cast<uint64_t>(size);
    in.align   = (align != 0u) ? align : 4096u;
    in.flags   = (domain == GAPU_PSP13_MEM_VISIBLE_VRAM) ? 0u : 1u;

    AppleCgsAllocOut out {};
    if (allocFn(cgsCtx, &in, &out) != 0 || out.gpuMcAddr == 0u) {
        return false;
    }
    if (domain == GAPU_PSP13_MEM_VISIBLE_VRAM && !out.cpuPtr) {
        return false;
    }

    outBuf->gpu_mc_addr = out.gpuMcAddr;
    outBuf->cpu_ptr     = out.cpuPtr;
    outBuf->mem_handle  = out.memHandle;
    outBuf->size        = size;
    outBuf->domain      = static_cast<uint32_t>(domain);
    outBuf->is_carveout = false;
    return true;
}

void appleCgsFreeMemory(void *cgsSvcs, const gapu_psp13_mc_buf_t *buf) {
    if (!cgsSvcs || !buf || buf->gpu_mc_addr == 0u || buf->domain == 0u) {
        return;
    }
    auto *vtbl   = static_cast<uint8_t *>(cgsSvcs);
    void *cgsCtx = *reinterpret_cast<void **>(vtbl + 0x08);
    auto  freeFn = *reinterpret_cast<CgsFreeFn *>(vtbl + 0x20);
    if (!freeFn) {
        return;
    }
    AppleCgsFreeIn in {};
    in.memTypeMinus1 = buf->domain - 1u;
    in.gpuMcAddr     = buf->gpu_mc_addr;
    in.size          = static_cast<uint64_t>(buf->size);
    in.cpuPtr        = buf->cpu_ptr;
    in.memHandle     = buf->mem_handle;
    (void)freeFn(cgsCtx, &in);
}

void initCarveoutBounds(NativePspState &st) {
    st.carveoutReady = false;
    if (!st.rec || st.rec->bar0Phys == 0u || st.rec->bar0Size < 0x01000000ULL) {
        return;
    }
    uint64_t mcBase = 0u;
    uint64_t umaBytes = 0u;
    if (!GapuSharedRam::getUmaBounds(st.rec, &mcBase, &umaBytes) || umaBytes < 0x02000000ULL) {
        // Fallback: read MMMC_VM_FB_LOCATION_BASE (mmhubSeg1Base + 0x8ec) << 24.
        if (st.rec->ipDiscReady && st.rec->mmhubSeg1Base != 0u && st.rec->configMemsizeMB >= 64u) {
            uint32_t fbLocBase = 0u;
            if (GapuPciOwner::readMmio32(*st.rec, (st.rec->mmhubSeg1Base + 0x8ecu) * 4u, &fbLocBase)) {
                mcBase   = static_cast<uint64_t>(fbLocBase & 0xFFFFFFu) << 24;
                umaBytes = static_cast<uint64_t>(st.rec->configMemsizeMB) * 1024ULL * 1024ULL;
            }
        }
    }
    const uint64_t usableBytes = (umaBytes < st.rec->bar0Size) ? umaBytes : st.rec->bar0Size;
    // Require >= 32 MiB usable lower UMA so the top-8 MiB scratch window never overlaps low-UMA scanout.
    if (mcBase == 0u || usableBytes < 0x02000000ULL) {
        return;
    }
    // Reserve an 8 MiB scratch window strictly inside lower BAR0-visible UMA, ending 2 MiB below
    // the top of usable UMA so IP Discovery / VBIOS TMR in the top 1 MiB is never touched.
    const uint64_t windowEnd   = (usableBytes - 0x00200000ULL) & ~0x000FFFFFULL;
    const uint64_t windowStart = (windowEnd >= 0x00800000ULL) ? (windowEnd - 0x00800000ULL) : 0u;
    if (windowEnd <= windowStart) {
        return;
    }
    st.carveoutMcBase  = mcBase;
    st.carveoutNextOff = windowStart;
    st.carveoutEndOff  = windowEnd;
    st.carveoutReady   = true;
}

bool carveoutAllocMemory(NativePspState          &st,
                         size_t                   size,
                         uint32_t                 align,
                         gapu_psp13_mem_domain_t  domain,
                         gapu_psp13_mc_buf_t     *outBuf) {
    if (!st.carveoutReady) {
        initCarveoutBounds(st);
    }
    if (!st.carveoutReady || !st.rec || size == 0u) {
        return false;
    }
    const uint64_t a       = (align >= 4096u) ? static_cast<uint64_t>(align) : 4096ULL;
    const uint64_t aligned = (st.carveoutNextOff + a - 1ULL) & ~(a - 1ULL);
    if (aligned + size > st.carveoutEndOff || aligned + size > st.rec->bar0Size) {
        return false;
    }

    auto *desc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(st.rec->bar0Phys + aligned),
        static_cast<IOByteCount>(size),
        kIODirectionInOut);
    if (!desc) {
        return false;
    }
    IOMemoryMap *map = desc->map();
    if (!map) {
        desc->release();
        return false;
    }
    auto *handle = static_cast<CarveoutMapping *>(IOMalloc(sizeof(CarveoutMapping)));
    if (!handle) {
        map->release();
        desc->release();
        return false;
    }
    handle->desc = desc;
    handle->map  = map;

    outBuf->gpu_mc_addr = st.carveoutMcBase + aligned;
    outBuf->cpu_ptr     = reinterpret_cast<void *>(map->getVirtualAddress());
    outBuf->mem_handle  = handle;
    outBuf->size        = size;
    outBuf->domain      = static_cast<uint32_t>(domain);
    outBuf->is_carveout = true;
    st.carveoutNextOff  = aligned + size;
    return true;
}

void carveoutFreeMemory(gapu_psp13_mc_buf_t *buf) {
    if (!buf || !buf->mem_handle) {
        return;
    }
    auto *handle = static_cast<CarveoutMapping *>(buf->mem_handle);
    if (handle->map) {
        handle->map->release();
    }
    if (handle->desc) {
        handle->desc->release();
    }
    IOFree(handle, sizeof(CarveoutMapping));
}

bool halMp0Read32(void *ctx, uint32_t regDwOff, uint32_t *outVal) {
    auto *st = static_cast<NativePspState *>(ctx);
    if (!st || !st->rec || !outVal) {
        return false;
    }
    const uint32_t byteOff = (st->mp0Seg0Dw + regDwOff) * 4u;
    return GapuPciOwner::readMmio32(*st->rec, byteOff, outVal);
}

bool halMp0Write32(void *ctx, uint32_t regDwOff, uint32_t val) {
    auto *st = static_cast<NativePspState *>(ctx);
    if (!st || !st->rec) {
        return false;
    }
    const uint32_t byteOff = (st->mp0Seg0Dw + regDwOff) * 4u;
    return GapuPciOwner::writeMmio32(*st->rec, byteOff, val);
}

bool halAllocMc(void                   *ctx,
                size_t                  size,
                uint32_t                align,
                gapu_psp13_mem_domain_t domain,
                gapu_psp13_mc_buf_t    *outBuf) {
    auto *st = static_cast<NativePspState *>(ctx);
    if (!st || !outBuf) {
        return false;
    }
    if (appleCgsAllocMemory(st->cgsSvcs, size, align, domain, outBuf)) {
        return true;
    }
    // Fallback strictly inside validated lower-UMA BAR0 carveout (NEVER raw untranslated host PA).
    return carveoutAllocMemory(*st, size, align, domain, outBuf);
}

void halFreeMc(void *ctx, gapu_psp13_mc_buf_t *buf) {
    auto *st = static_cast<NativePspState *>(ctx);
    if (!st || !buf) {
        return;
    }
    if (buf->is_carveout) {
        carveoutFreeMemory(buf);
    } else {
        appleCgsFreeMemory(st->cgsSvcs, buf);
    }
}

void halFlushMem(void * /*ctx*/, const void *addr, size_t size) {
    if (!addr || size == 0u) {
        return;
    }
    const auto *p = static_cast<const uint8_t *>(addr);
    for (size_t off = 0u; off < size; off += 64u) {
        GapuGcGolden::flushCacheLine(p + off);
    }
    __asm__ __volatile__("sfence" : : : "memory");
}

void halInvalidateMem(void * /*ctx*/, const void *addr, size_t size) {
    if (!addr || size == 0u) {
        return;
    }
    const auto *p = static_cast<const uint8_t *>(addr);
    for (size_t off = 0u; off < size; off += 64u) {
        GapuGcGolden::flushCacheLine(p + off);
    }
    __asm__ __volatile__("lfence" : : : "memory");
}

void halDelayUs(void * /*ctx*/, uint32_t us) {
    IODelay(us);
}

// Resolve embedded $PS1-sliced APU firmware payload for an Apple HWLibs PSP FW type.
bool resolveEmbeddedAppleFw(const GapuDeviceRecord &rec,
                            uint32_t                appleFwType,
                            GapuFwStore::BlobView  *outView) {
    if (!rec.profile || !outView || !GapuFwStore::isEmbeddedBuild()) {
        return false;
    }
    const char *prof = rec.profile->fw_profile;
    switch (appleFwType) {
    case GAPU_APPLE_PSP_FW_CE:          return GapuFwStore::findPayload(prof, "gc_ce", outView);
    case GAPU_APPLE_PSP_FW_PFP:         return GapuFwStore::findPayload(prof, "gc_pfp", outView);
    case GAPU_APPLE_PSP_FW_ME:          return GapuFwStore::findPayload(prof, "gc_me", outView);
    case GAPU_APPLE_PSP_FW_MEC1_JT:     return GapuFwStore::findGfxJt(prof, "gc_mec", outView);
    case GAPU_APPLE_PSP_FW_MEC2_JT:     return GapuFwStore::findGfxJt(prof, "gc_mec2", outView);
    case GAPU_APPLE_PSP_FW_MEC1:        return GapuFwStore::findGfxCode(prof, "gc_mec", outView);
    case GAPU_APPLE_PSP_FW_MEC2:        return GapuFwStore::findGfxCode(prof, "gc_mec2", outView);
    case GAPU_APPLE_PSP_FW_RLC:         return GapuFwStore::findGcSlotPayload(prof, 3u, outView);
    case GAPU_APPLE_PSP_FW_SDMA0:       return GapuFwStore::findPayload(prof, "sdma", outView);
    case GAPU_APPLE_PSP_FW_VCN0:        return GapuFwStore::findPayload(prof, "vcn", outView);
    case GAPU_APPLE_PSP_FW_RLC_SR_CNTL: return GapuFwStore::findGcSlotPayload(prof, 0u, outView);
    case GAPU_APPLE_PSP_FW_RLC_SR_GPM:  return GapuFwStore::findGcSlotPayload(prof, 1u, outView);
    case GAPU_APPLE_PSP_FW_RLC_SR_SRM:  return GapuFwStore::findGcSlotPayload(prof, 2u, outView);
    case GAPU_APPLE_PSP_FW_RLC_IRAM:    return GapuFwStore::findGcSlotPayload(prof, 13u, outView);
    case GAPU_APPLE_PSP_FW_RLC_DRAM:    return GapuFwStore::findGcSlotPayload(prof, 14u, outView);
    case GAPU_APPLE_PSP_FW_TOC:         return GapuFwStore::findPayload(prof, "psp_toc", outView);
    default:                            return false;
    }
}

void syncDiagFromCore(const gapu_psp13_ctx_t &core) {
    gPspOkCount  = core.ok_count;
    gPspErrCount = core.err_count;
    gLastTmrSize = core.tmr_size;
    if (core.err_count != 0u) {
        gLastErrCmd    = core.last_cmd_id;
        gLastErrFw     = core.last_fw_type;
        gLastErrStatus = core.last_tos_status;
    }
}

bool isGfxAutoloadTriggerFw(uint32_t appleFwType) {
    switch (appleFwType) {
    case GAPU_APPLE_PSP_FW_CE:
    case GAPU_APPLE_PSP_FW_PFP:
    case GAPU_APPLE_PSP_FW_ME:
    case GAPU_APPLE_PSP_FW_MEC1:
    case GAPU_APPLE_PSP_FW_MEC2:
    case GAPU_APPLE_PSP_FW_RLC:
    case GAPU_APPLE_PSP_FW_SDMA0:
        return true;
    default:
        return false;
    }
}

void recordCachedFw(NativePspState &st, uint32_t appleFwType, const uint8_t *data, size_t size) {
    for (uint32_t i = 0u; i < st.cachedFwCount; ++i) {
        if (st.cachedFw[i].appleFwType == appleFwType) {
            st.cachedFw[i].data = data;
            st.cachedFw[i].size = size;
            return;
        }
    }
    if (st.cachedFwCount < kMaxCachedFwEntries) {
        st.cachedFw[st.cachedFwCount].appleFwType = appleFwType;
        st.cachedFw[st.cachedFwCount].data        = data;
        st.cachedFw[st.cachedFwCount].size        = size;
        st.cachedFwCount++;
    }
}

uint32_t loadSingleAppleFw(NativePspState &st,
                           uint32_t        appleFwType,
                           const uint8_t  *callerData,
                           size_t          callerSize,
                           bool            cacheForReload) {
    // Hard skip for DMCUB, VCN under -gapunovcn, and discrete-only IPs before any blob lookup.
    gapu_psp_hw_fw_type_t hwType = GAPU_PSP_HW_FW_NONE;
    bool                  skip   = false;
    if (gapu_psp13_map_apple_fw_type(appleFwType, st.core.cfg.no_vcn, &hwType, &skip) && skip) {
        gFwDropCount++;
        (void)gapu_psp13_load_apple_fw(&st.core, appleFwType, nullptr, 0u, nullptr);
        return 0u;
    }

    const uint8_t *blobData = callerData;
    size_t         blobSize = callerSize;
    GapuFwStore::BlobView sub {};
    if (st.rec && resolveEmbeddedAppleFw(*st.rec, appleFwType, &sub) &&
        sub.data != nullptr && sub.size != 0u) {
        blobData = sub.data;
        blobSize = sub.size;
        gFwSubCount++;
    }

    if (!blobData || blobSize == 0u) {
        return 0u;
    }

    if (cacheForReload) {
        recordCachedFw(st, appleFwType, blobData, blobSize);
    }

    uint64_t            tmrAddr = 0u;
    gapu_psp13_status_t res     = gapu_psp13_load_apple_fw(&st.core, appleFwType,
                                                           blobData, blobSize, &tmrAddr);
    syncDiagFromCore(st.core);
    if (res == GAPU_PSP13_OK || res == GAPU_PSP13_SKIPPED) {
        return 0u;
    }
    IOLog("GarnetAPU: [psp13] native LOAD_IP_FW apple=0x%x rc=%u tos=0x%x\n",
          appleFwType, static_cast<unsigned>(res), st.core.last_tos_status);
    return 2u;
}

uint32_t nativeReloadAll(NativePspState &st) {
    st.carveoutReady = false;
    gapu_psp13_status_t res = gapu_psp13_hw_init(&st.core,
                                                 st.tocData, st.tocSize,
                                                 st.asdData, st.asdSize);
    syncDiagFromCore(st.core);
    if (res != GAPU_PSP13_OK) {
        IOLog("GarnetAPU: [psp13] native hw_init failed rc=%u tos=0x%x\n",
              static_cast<unsigned>(res), st.core.last_tos_status);
        return 2u;
    }
    if (st.core.asd_loaded) {
        gTaSubCount++;
    }

    bool loadedGfx = false;
    for (uint32_t i = 0u; i < st.cachedFwCount; ++i) {
        const CachedFwDesc &e = st.cachedFw[i];
        uint32_t rc = loadSingleAppleFw(st, e.appleFwType, e.data, e.size, false);
        if (rc != 0u) {
            return rc;
        }
        if (isGfxAutoloadTriggerFw(e.appleFwType)) {
            loadedGfx = true;
        }
    }
    if (loadedGfx && st.core.fw_records[GAPU_APPLE_PSP_FW_RLC].loaded) {
        res = gapu_psp13_autoload_rlc(&st.core);
        syncDiagFromCore(st.core);
        if (res != GAPU_PSP13_OK) {
            IOLog("GarnetAPU: [psp13] native AUTOLOAD_RLC failed rc=%u tos=0x%x\n",
                  static_cast<unsigned>(res), st.core.last_tos_status);
            return 2u;
        }
    }
    return 0u;
}

// ---------- Native hwOut callback implementations (+0x08..+0x120) ----------

uint32_t nativePspStubOk(...) {
    return 0u;
}

bool isReadyForRlcAutoload(const gapu_psp13_ctx_t &core) {
    if (!core.tmr_ready || core.rlc_autoloaded) {
        return false;
    }
    // Never fire AUTOLOAD_RLC prematurely on the first GFX blob (e.g., CE alone); require RLC
    // itself plus core GC front-end/shader microcode (CE/PFP/ME/MEC1) to be loaded first.
    return core.fw_records[GAPU_APPLE_PSP_FW_RLC].loaded &&
           core.fw_records[GAPU_APPLE_PSP_FW_CE].loaded &&
           core.fw_records[GAPU_APPLE_PSP_FW_PFP].loaded &&
           core.fw_records[GAPU_APPLE_PSP_FW_ME].loaded &&
           core.fw_records[GAPU_APPLE_PSP_FW_MEC1].loaded;
}

void ensureRlcAutoloadedIfReady(GapuDeviceRecord *rec) {
    if (!rec || !gNativeModeActive || !rec->pspCtx) {
        return;
    }
    NativePspState *st = getNativeState(rec->pspCtx);
    if (!st) {
        return;
    }
    if (gPspLock) IOLockLock(gPspLock);
    if (st->core.tmr_ready && !st->core.rlc_autoloaded &&
        st->core.fw_records[GAPU_APPLE_PSP_FW_RLC].loaded) {
        gapu_psp13_status_t res = gapu_psp13_autoload_rlc(&st->core);
        syncDiagFromCore(st->core);
        if (res != GAPU_PSP13_OK) {
            IOLog("GarnetAPU: [psp13] deferred AUTOLOAD_RLC rc=%u tos=0x%x\n",
                  static_cast<unsigned>(res), st->core.last_tos_status);
        }
    }
    if (gPspLock) IOLockUnlock(gPspLock);
}

uint32_t nativePspLoadFirmware(void *pspCtx, const ApplePspLoadFwReq *req) {
    NativePspState *st = getNativeState(pspCtx);
    if (!st || !req) {
        return 1u;
    }
    if (gPspLock) IOLockLock(gPspLock);
    uint32_t rc = loadSingleAppleFw(*st, req->appleFwType,
                                    static_cast<const uint8_t *>(req->data),
                                    static_cast<size_t>(req->size),
                                    true);
    if (rc == 0u && isReadyForRlcAutoload(st->core)) {
        (void)gapu_psp13_autoload_rlc(&st->core);
        syncDiagFromCore(st->core);
    }
    if (gPspLock) IOLockUnlock(gPspLock);
    return rc;
}

uint32_t nativePspGetFirmwareLoadStatus(void *pspCtx, uint32_t appleFwType, ApplePspFwStatusOut *out) {
    NativePspState *st = getNativeState(pspCtx);
    if (!st || !out) {
        return 1u;
    }
    if (appleFwType >= 0x37u) {
        return 1u;
    }
    bool     loaded  = false;
    uint64_t tmrAddr = 0u;
    if (gPspLock) IOLockLock(gPspLock);
    (void)gapu_psp13_query_apple_fw_status(&st->core, appleFwType, &loaded, &tmrAddr);
    if (gPspLock) IOLockUnlock(gPspLock);

    // Skipped/non-applicable IPs (e.g. DMCUB, discrete-only) report ready cleanly so callers do not stall.
    gapu_psp_hw_fw_type_t hwType = GAPU_PSP_HW_FW_NONE;
    bool                  skip   = false;
    if (!loaded && gapu_psp13_map_apple_fw_type(appleFwType, st->core.cfg.no_vcn, &hwType, &skip) && skip) {
        loaded = true;
    }
    out->loaded    = loaded ? 1u : 0u;
    out->fwTmrAddr = tmrAddr;
    return loaded ? 0u : 2u;
}

uint32_t nativePspEventNotification(void *pspCtx, const ApplePspEventIn *in) {
    NativePspState *st = getNativeState(pspCtx);
    if (!st || !in || in->structSize != 0x10u) {
        return 1u;
    }
    uint32_t rc = 0u;
    if (gPspLock) IOLockLock(gPspLock);
    switch (in->eventId) {
    case 0u: // power_up
    case 3u: // post_reset
        rc = nativeReloadAll(*st);
        break;
    case 1u: // power_down
    case 2u: // pre_reset
        (void)gapu_psp13_hw_exit(&st->core);
        syncDiagFromCore(st->core);
        rc = 0u;
        break;
    case 4u: // collect_diag
    default:
        rc = 0u;
        break;
    }
    if (gPspLock) IOLockUnlock(gPspLock);
    return rc;
}

uint32_t nativePspUpdateVcnSram(void *pspCtx, const ApplePspVcnSramReq *req) {
    NativePspState *st = getNativeState(pspCtx);
    if (!st || !req) {
        return 1u;
    }
    if (req->appleFwType != GAPU_APPLE_PSP_FW_VCN0_RAM &&
        req->appleFwType != GAPU_APPLE_PSP_FW_VCN1_RAM) {
        return 4u;
    }
    if (gPspLock) IOLockLock(gPspLock);
    uint32_t rc = loadSingleAppleFw(*st, req->appleFwType,
                                    static_cast<const uint8_t *>(req->data),
                                    static_cast<size_t>(req->size),
                                    false);
    if (gPspLock) IOLockUnlock(gPspLock);
    return rc;
}

uint32_t nativePspFullAsicReset(void *pspCtx, const uint32_t * /*mode*/) {
    NativePspState *st = getNativeState(pspCtx);
    if (!st) {
        return 1u;
    }
    if (st->rec) {
        GapuGcGolden::replayPostResetState(*st->rec);
    }
    return 0u;
}

uint32_t nativePspSecurityFeatureCapsQuery(void *pspCtx, uint32_t *capsOut) {
    if (!getNativeState(pspCtx) || !capsOut) {
        return 1u;
    }
    // Clear discrete HDCP/TMZ capability bits on APU bring-up.
    *capsOut &= ~3u;
    return 0u;
}

uint32_t nativePspProgramRegister(void *pspCtx, const ApplePspProgRegReq *req) {
    NativePspState *st = getNativeState(pspCtx);
    if (!st || !req) {
        return 1u;
    }
    if (gPspLock) IOLockLock(gPspLock);
    gapu_psp13_status_t res = gapu_psp13_prog_reg(&st->core, req->regId, req->regValue);
    syncDiagFromCore(st->core);
    if (gPspLock) IOLockUnlock(gPspLock);
    return (res == GAPU_PSP13_OK) ? 0u : 2u;
}

uint32_t nativePspCollectDiagInfo(void *pspCtx, uint32_t /*cap*/, void * /*buf*/, uint32_t *outLen) {
    if (!getNativeState(pspCtx)) {
        return 1u;
    }
    if (outLen) {
        *outLen = 0u;
    }
    return 0u;
}

uint32_t nativePspQueryHwContext(void *pspCtx, uint8_t *outFlags) {
    NativePspState *st = getNativeState(pspCtx);
    if (!st || !outFlags) {
        return 1u;
    }
    if (st->core.sos_alive) {
        *outFlags |= 1u;
    }
    return 0u;
}

// ---------- Native MIT PSP 13 hooks (_psp_sw_init / _psp_hw_init / _psp_hw_exit) ----------

uint32_t hookPspSwInit(const void *initIn, void *initOut) {
    GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice();
    if (!rec) {
        return reinterpret_cast<PspSwInitFn>(gOrgPspSwInit)(initIn, initOut);
    }
    if (!initIn || !initOut || gPspSwLayout.ctx_size < kNativePspStateOffset + sizeof(NativePspState) ||
        gPspSwLayout.init_out_size < 0x10u) {
        return 1u;
    }

    const auto *inBytes = static_cast<const uint8_t *>(initIn);
    const uint32_t inSz  = *reinterpret_cast<const uint32_t *>(inBytes + 0x00);
    const uint32_t outSz = *reinterpret_cast<const uint32_t *>(initOut);
    void *cgsSvcs        = *reinterpret_cast<void *const *>(inBytes + 0x268);
    void *cosSvcs        = *reinterpret_cast<void *const *>(inBytes + 0x270);

    if (inSz != gPspSwLayout.init_in_size || outSz != gPspSwLayout.init_out_size ||
        !cgsSvcs || !cosSvcs) {
        IOLog("GarnetAPU: [psp13] sw_init ABI mismatch in=%u/%u out=%u/%u cgs=%p cos=%p\n",
              inSz, gPspSwLayout.init_in_size, outSz, gPspSwLayout.init_out_size, cgsSvcs, cosSvcs);
        return 1u;
    }

    // Allocate pspCtx via Apple's own cosSvcs allocator so unmodified _psp_sw_exit releases it cleanly.
    void *pspCtx = appleCosAllocMemory(cosSvcs, gPspSwLayout.ctx_size);
    if (!pspCtx) {
        return 2u;
    }
    memset(pspCtx, 0, gPspSwLayout.ctx_size);

    auto *ctxBytes = static_cast<uint8_t *>(pspCtx);
    *reinterpret_cast<void **>(ctxBytes + 0x08) = cgsSvcs;
    *reinterpret_cast<void **>(ctxBytes + 0x10) = cosSvcs;

    auto *st      = reinterpret_cast<NativePspState *>(ctxBytes + kNativePspStateOffset);
    st->magic     = kNativePspMagic;
    st->rec       = rec;
    st->cgsSvcs   = cgsSvcs;
    st->cosSvcs   = cosSvcs;
    st->mp0Seg0Dw = GAPU_PSP13_MP0_SEG0_DEFAULT_DW;

    gapu_psp13_ops_t ops {};
    ops.ctx            = st;
    ops.mp0_read32     = halMp0Read32;
    ops.mp0_write32    = halMp0Write32;
    ops.alloc_mc       = halAllocMc;
    ops.free_mc        = halFreeMc;
    ops.flush_mem      = halFlushMem;
    ops.invalidate_mem = halInvalidateMem;
    ops.delay_us       = halDelayUs;

    gapu_psp13_config_t cfg {};
    cfg.no_vcn         = GapuModePolicy::config().noVcn;
    cfg.poll_step_us   = 200u;
    cfg.poll_max_iters = 5000u;

    (void)gapu_psp13_init(&st->core, &ops, &cfg);
    GapuPciOwner::bindPspCtx(rec, pspCtx);

    auto *outBytes = static_cast<uint8_t *>(initOut);
    *reinterpret_cast<uint32_t *>(outBytes + 0x00) = gPspSwLayout.init_out_size;
    *reinterpret_cast<uint32_t *>(outBytes + 0x04) = 0x200000u;
    *reinterpret_cast<void **>(outBytes + 0x08)    = pspCtx;

    SYSLOG("gapu", "[psp13] MIT native sw_init ready (ctx=0x%x noVcn=%u)",
           gPspSwLayout.ctx_size, cfg.no_vcn ? 1u : 0u);
    return 0u;
}

uint32_t hookPspHwInit(void *pspCtx, const void *hwInRaw, void *hwOutRaw) {
    NativePspState *st = getNativeState(pspCtx);
    if (!st) {
        return reinterpret_cast<PspHwInitFn>(gOrgPspHwInit)(pspCtx, hwInRaw, hwOutRaw);
    }
    if (!hwInRaw || !hwOutRaw || gPspHwCount == 0u || gPspHwMaxOff < gPspHwMinOff) {
        return 1u;
    }

    const auto *hwIn = static_cast<const ApplePspHwIn *>(hwInRaw);
    if (hwIn->structSize != sizeof(ApplePspHwIn)) {
        IOLog("GarnetAPU: [psp13] hw_init struct size mismatch (%u != %zu)\n",
              hwIn->structSize, sizeof(ApplePspHwIn));
        return 1u;
    }

    if (gPspLock) IOLockLock(gPspLock);

    // Resolve embedded TOC and ASD payloads (falling back to Apple hwIn TOC if non-embedded).
    st->tocData = static_cast<const uint8_t *>(hwIn->tocData);
    st->tocSize = static_cast<size_t>(hwIn->tocSize);
    st->asdData = nullptr;
    st->asdSize = 0u;
    if (st->rec && st->rec->profile && GapuFwStore::isEmbeddedBuild()) {
        GapuFwStore::BlobView v {};
        if (GapuFwStore::findPayload(st->rec->profile->fw_profile, "psp_toc", &v) && v.size > 0u) {
            st->tocData = v.data;
            st->tocSize = v.size;
        }
        if (GapuFwStore::findTaPayload(st->rec->profile->fw_profile, 1u, &v) && v.size > 0u) {
            st->asdData = v.data;
            st->asdSize = v.size;
        }
    }

    // Collect initial FW table entries from hwIn->fwArray (enforcing DMCUB/noVcn/discrete skips).
    st->cachedFwCount = 0u;
    if (hwIn->fwArray != nullptr && hwIn->fwCount > 0u) {
        const uint32_t n = (hwIn->fwCount <= 64u) ? hwIn->fwCount : 64u;
        for (uint32_t i = 0u; i < n; ++i) {
            const ApplePspHwFwEntry &e = hwIn->fwArray[i];
            if (e.entrySize != sizeof(ApplePspHwFwEntry)) {
                continue;
            }
            gapu_psp_hw_fw_type_t hwType = GAPU_PSP_HW_FW_NONE;
            bool                  skip   = false;
            if (!gapu_psp13_map_apple_fw_type(e.appleFwType, st->core.cfg.no_vcn, &hwType, &skip)) {
                continue;
            }
            if (skip) {
                gFwDropCount++;
                continue;
            }
            recordCachedFw(*st, e.appleFwType,
                           static_cast<const uint8_t *>(e.data),
                           static_cast<size_t>(e.size));
        }
    }

    const uint32_t rc = nativeReloadAll(*st);
    if (gPspLock) IOLockUnlock(gPspLock);
    if (rc != 0u) {
        return rc;
    }

    // Populate dynamically-probed hwOut callback range (+0x08..+0x120 on 25G332).
    auto *outBytes = static_cast<uint8_t *>(hwOutRaw);
    for (uint32_t off = gPspHwMinOff; off <= gPspHwMaxOff; off += sizeof(void *)) {
        *reinterpret_cast<void **>(outBytes + off) = reinterpret_cast<void *>(nativePspStubOk);
    }
    auto setSlot = [&](uint32_t off, void *fn) {
        if (off >= gPspHwMinOff && off <= gPspHwMaxOff) {
            *reinterpret_cast<void **>(outBytes + off) = fn;
        }
    };
    setSlot(0x008u, reinterpret_cast<void *>(nativePspLoadFirmware));
    setSlot(0x010u, reinterpret_cast<void *>(nativePspGetFirmwareLoadStatus));
    setSlot(0x018u, nullptr);
    setSlot(0x020u, reinterpret_cast<void *>(nativePspEventNotification));
    setSlot(0x028u, reinterpret_cast<void *>(nativePspUpdateVcnSram));
    setSlot(0x0a8u, reinterpret_cast<void *>(nativePspFullAsicReset));
    setSlot(0x0b0u, reinterpret_cast<void *>(nativePspSecurityFeatureCapsQuery));
    setSlot(0x0e8u, reinterpret_cast<void *>(nativePspProgramRegister));
    setSlot(0x0f0u, reinterpret_cast<void *>(nativePspCollectDiagInfo));
    setSlot(0x108u, reinterpret_cast<void *>(nativePspQueryHwContext));

    // Verified Tahoe 25G332 _ipi_psp_hw_init reads +0x128 (initialized flag) and +0x12c..+0x137 (3 fw vers).
    if (gPspHwMaxOff <= 0x120u) {
        *reinterpret_cast<uint32_t *>(outBytes + 0x128) = 1u;
        *reinterpret_cast<uint32_t *>(outBytes + 0x12c) = 0u;
        *reinterpret_cast<uint32_t *>(outBytes + 0x130) = 0u;
        *reinterpret_cast<uint32_t *>(outBytes + 0x134) = 0u;
    }

    IOLog("GarnetAPU: [psp13] MIT native hw_init OK (tmr=0x%x asd=%u fw=%u ok=%u skip=%u)\n",
          st->core.tmr_size, st->core.asd_loaded ? 1u : 0u,
          st->cachedFwCount, st->core.ok_count, st->core.skip_count);
    SYSLOG("gapu", "[psp13] MIT native hw_init complete (tmr=0x%x slots=+0x%x..+0x%x)",
           st->core.tmr_size, gPspHwMinOff, gPspHwMaxOff);
    return 0u;
}

uint32_t hookPspHwExit(void *pspCtx) {
    NativePspState *st = getNativeState(pspCtx);
    if (!st) {
        return reinterpret_cast<PspHwExitFn>(gOrgPspHwExit)(pspCtx);
    }
    if (gPspLock) IOLockLock(gPspLock);
    (void)gapu_psp13_hw_exit(&st->core);
    syncDiagFromCore(st->core);
    GapuDeviceRecord *rec = st->rec;
    st->magic = 0u;
    if (gPspLock) IOLockUnlock(gPspLock);
    if (rec && rec->pspCtx == pspCtx) {
        GapuPciOwner::bindPspCtx(rec, nullptr);
    }
    return 0u;
}

// ---------- Apple-compat fallback hooks (active only under gapupsp=apple) ----------

uint32_t hookPspAsicTypeInit(void *pspCtx, const void *asicInfo) {
    auto orig = reinterpret_cast<PspAsicTypeInitFn>(gOrgPspAsicTypeInit);
    uint32_t rc = orig(pspCtx, asicInfo);
    if (rc != 0u && GapuIpDiscovery::currentOwnedDevice() != nullptr &&
        pspCtx != nullptr && gPspAsicTypeOffset != 0u) {
        auto *bytes = static_cast<uint8_t *>(pspCtx);
        *reinterpret_cast<uint32_t *>(bytes + gPspAsicTypeOffset) = 0x0du;
        IOLog("GarnetAPU: psp13 mapped ASIC enum at +0x%x -> 0x0d\n", gPspAsicTypeOffset);
        SYSLOG("gapu", "[psp13] mapped APU PSP ASIC type to PSP 11.0.11 compatibility flow");
        return 0u;
    }
    return rc;
}

void maybeSubstituteStagingTa(const GapuDeviceRecord &rec, void *pspCtx, GapuPspSwCmd *cmd) {
    if (!rec.profile || !pspCtx || !cmd || !GapuFwStore::isEmbeddedBuild() ||
        gPspStagingMcOffset == 0u || gPspStagingCpuOffset == 0u) {
        return;
    }

    uint32_t taType = 0u;
    if (cmd->cmdId == 0x4u) {
        taType = 1u; // TA_FW_TYPE_PSP_ASD
    } else if (cmd->cmdId == 0x1u) {
        if (cmd->bufSize == 0x2100u) {
            taType = 5u; // TA_FW_TYPE_PSP_DTM
        } else if (cmd->bufSize == 0x6100u) {
            taType = 4u; // TA_FW_TYPE_PSP_HDCP
        }
    }
    if (taType == 0u) {
        return;
    }

    GapuFwStore::BlobView sub {};
    if (!GapuFwStore::findTaPayload(rec.profile->fw_profile, taType, &sub) ||
        sub.size == 0u || sub.size > kPspPrivateStagingCap) {
        return;
    }

    const auto *ctxBytes = static_cast<const uint8_t *>(pspCtx);
    const uint64_t stagingMc =
        *reinterpret_cast<const uint64_t *>(ctxBytes + gPspStagingMcOffset);
    void *stagingCpu =
        *reinterpret_cast<void *const *>(ctxBytes + gPspStagingCpuOffset);
    const uint64_t cmdMc =
        static_cast<uint64_t>(cmd->bufAddrLo) | (static_cast<uint64_t>(cmd->bufAddrHi) << 32);

    if (!stagingCpu || stagingMc == 0u || cmdMc != stagingMc) {
        return;
    }

    memcpy(stagingCpu, sub.data, sub.size);
    cmd->bufSize = static_cast<uint32_t>(sub.size);
    gTaSubCount++;
    DBGLOG("gapu", "[psp13] substituted TA type=%u (%zuB) for cmd=0x%x",
           taType, sub.size, cmd->cmdId);
}

uint32_t hookPspCmdKmSubmit(void *pspCtx, void *cmdBuf, void *respOut, uint32_t *asyncSlot) {
    auto orig = reinterpret_cast<PspCmdKmSubmitFn>(gOrgPspCmdKmSubmit);
    GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice();
    if (!rec || !cmdBuf) {
        return orig(pspCtx, cmdBuf, respOut, asyncSlot);
    }

    auto *cmd = static_cast<GapuPspSwCmd *>(cmdBuf);
    // Hard invariant even in Apple-compat fallback: never submit DMCUB to MP0.
    if (cmd->cmdId == 0x6u && cmd->arg10 == GAPU_APPLE_PSP_FW_DMCUB) {
        gFwDropCount++;
        if (respOut) {
            *static_cast<uint32_t *>(respOut) = 0u;
        }
        return 0u;
    }
    maybeSubstituteStagingTa(*rec, pspCtx, cmd);

    const uint32_t cmdId  = cmd->cmdId;
    const uint32_t fwType = (cmdId == 0x6u) ? cmd->arg10 : 0u;
    if (cmdId == 0x5u || cmdId == 0x9u) {
        gLastTmrSize = cmd->bufSize;
    }

    uint32_t rc = orig(pspCtx, cmdBuf, respOut, asyncSlot);
    const uint32_t tosStatus = (respOut && !asyncSlot) ? *static_cast<const uint32_t *>(respOut) : 0u;
    if (rc != 0u || tosStatus != 0u) {
        gPspErrCount++;
        gLastErrCmd    = cmdId;
        gLastErrFw     = fwType;
        gLastErrStatus = (tosStatus != 0u) ? tosStatus : rc;
        IOLog("GarnetAPU: psp13 cmd=0x%x fw=0x%x rc=0x%x tos=0x%x\n",
              cmdId, fwType, rc, tosStatus);
        SYSLOG("gapu", "[psp13] cmd=0x%x fw=0x%x rc=0x%x tos=0x%x",
               cmdId, fwType, rc, tosStatus);
    } else {
        gPspOkCount++;
    }
    return rc;
}

// ---------- Common firmware substitution & autoload hooks (active in both modes) ----------

bool hookIpiSetFwEntry(void *ipiCtx, const GapuIpiFwEntry *entry) {
    auto orig = reinterpret_cast<IpiSetFwEntryFn>(gOrgIpiSetFwEntry);
    GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice();
    if (!rec || !rec->profile || !entry) {
        return orig(ipiCtx, entry);
    }

    // HARD INVARIANT: drop DMCUB (cgsFwType == 0x25) and VCN0 (0x14) under -gapunovcn.
    if (entry->cgsFwType == 0x25u ||
        (entry->cgsFwType == 0x14u && GapuModePolicy::config().noVcn)) {
        gFwDropCount++;
        return true;
    }

    if (!GapuFwStore::isEmbeddedBuild()) {
        return orig(ipiCtx, entry);
    }

    GapuFwStore::BlobView sub {};
    bool shouldDrop = false;
    if (GapuFwStore::findCgsFwPayload(rec->profile->fw_profile, entry->cgsFwType, &sub, &shouldDrop)) {
        GapuIpiFwEntry copy = *entry;
        copy.data = sub.data;
        copy.size = static_cast<uint32_t>(sub.size);
        gFwSubCount++;
        DBGLOG("gapu", "[psp13] IpiSetFwEntry cgs=0x%x substituted (%zuB <- %uB)",
               entry->cgsFwType, sub.size, entry->size);
        return orig(ipiCtx, &copy);
    }
    if (shouldDrop) {
        gFwDropCount++;
        DBGLOG("gapu", "[psp13] IpiSetFwEntry cgs=0x%x dropped (absent on APU)", entry->cgsFwType);
        return true;
    }
    return orig(ipiCtx, entry);
}

void *hookGcCosAllocMemHandle(void *gcCtx, uint32_t fwSlot, const void *data, uint64_t size) {
    auto orig = reinterpret_cast<GcCosAllocMemHandleFn>(gOrgGcCosAllocMemHandle);
    GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice();
    if (rec && rec->profile && GapuFwStore::isEmbeddedBuild()) {
        GapuFwStore::BlobView sub {};
        if (GapuFwStore::findGcSlotPayload(rec->profile->fw_profile, fwSlot, &sub)) {
            DBGLOG("gapu", "[psp13] substituted GC slot %u (%s: %zuB <- %lluB)",
                   fwSlot, rec->profile->fw_profile, sub.size,
                   static_cast<unsigned long long>(size));
            return orig(gcCtx, fwSlot, sub.data, static_cast<uint64_t>(sub.size));
        }
    }
    return orig(gcCtx, fwSlot, data, size);
}

bool hookGcAutoloadDone(void *gcCtx) {
    if (GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice()) {
        ensureRlcAutoloadedIfReady(rec);
        return true;
    }
    return reinterpret_cast<GcAutoloadDoneFn>(gOrgGcAutoloadDone)(gcCtx);
}

uint32_t hookSdma521AutoloadDone(void *sdmaCtx) {
    if (GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice()) {
        ensureRlcAutoloadedIfReady(rec);
        return 1u;
    }
    return reinterpret_cast<SdmaAutoloadDoneFn>(gOrgSdma521AutoloadDone)(sdmaCtx);
}

uint32_t hookSdma52AutoloadDone(void *sdmaCtx) {
    if (GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice()) {
        ensureRlcAutoloadedIfReady(rec);
        return 1u;
    }
    return reinterpret_cast<SdmaAutoloadDoneFn>(gOrgSdma52AutoloadDone)(sdmaCtx);
}

bool hookTtlGetFirmware(void *ttlServices, const char *fwName, GapuTtlFwInfo *outInfo) {
    auto orig = reinterpret_cast<TtlGetFirmwareFn>(gOrgTtlGetFirmware);
    GapuDeviceRecord *rec = GapuPciOwner::findByTtlServices(ttlServices);
    if (!rec) {
        rec = GapuIpDiscovery::currentOwnedDevice();
    }
    if (rec && rec->profile && fwName && outInfo && GapuFwStore::isEmbeddedBuild()) {
        GapuFwStore::BlobView sub {};
        if (GapuFwStore::findByTtlName(rec->profile->fw_profile, fwName, &sub)) {
            if (outInfo->dstBuf && outInfo->dstCap >= sub.size) {
                memcpy(outInfo->dstBuf, sub.data, sub.size);
                outInfo->actualSize = static_cast<uint32_t>(sub.size);
                IOLog("GarnetAPU: psp13 fw '%s' served (%zuB)\n", fwName, sub.size);
                SYSLOG("gapu", "[psp13] served TTL firmware '%s' from %s (%zuB)",
                       fwName, rec->profile->fw_profile, sub.size);
                return true;
            }
            IOLog("GarnetAPU: psp13 fw '%s' buf small (cap=%u need=%zu)\n",
                  fwName, outInfo->dstCap, sub.size);
            SYSLOG("gapu", "[psp13] TTL firmware '%s' buffer too small (cap=%u need=%zu)",
                   fwName, outInfo->dstCap, sub.size);
            return false;
        }
        IOLog("GarnetAPU: psp13 fw '%s' passthrough\n", fwName);
        SYSLOG("gapu", "[psp13] TTL firmware '%s' passed through to Apple default", fwName);
    }
    return orig(ttlServices, fwName, outInfo);
}

} // namespace

namespace GapuPsp13 {

bool installHWLibsHooks(KernelPatcher &patcher, size_t hwLibsIndex) {
    if (!gPspLock) {
        gPspLock = IOLockAlloc();
        if (!gPspLock) {
            return false;
        }
    }

    const bool appleFallback = GapuModePolicy::config().pspAppleFallback;
    gNativeModeActive        = !appleFallback;

    if (gNativeModeActive) {
        mach_vm_address_t swInitAddr = patcher.solveSymbol(hwLibsIndex, "_psp_sw_init");
        mach_vm_address_t hwInitAddr = patcher.solveSymbol(hwLibsIndex, "_psp_hw_init");
        patcher.clearError();

        if (!swInitAddr ||
            !gapu_probe_psp_sw_layout(reinterpret_cast<const uint8_t *>(swInitAddr), 360u,
                                      &gPspSwLayout)) {
            IOLog("GarnetAPU: [psp13] failed to probe _psp_sw_init layout — fail-closed\n");
            return false;
        }
        if (!hwInitAddr ||
            !gapu_probe_psp_hw_table(reinterpret_cast<const uint8_t *>(hwInitAddr), 1200u,
                                     &gPspHwMinOff, &gPspHwMaxOff, &gPspHwCount)) {
            IOLog("GarnetAPU: [psp13] failed to probe _psp_hw_init table — fail-closed\n");
            return false;
        }
        SYSLOG("gapu", "[psp13] MIT native mode ABI: ctx=0x%x in=%u out=%u tbl=+0x%x..+0x%x (%u)",
               gPspSwLayout.ctx_size, gPspSwLayout.init_in_size, gPspSwLayout.init_out_size,
               gPspHwMinOff, gPspHwMaxOff, gPspHwCount);

        // NOTE: _psp_sw_exit is intentionally NOT hooked (short je at +3 is DANGER_6B on 25G332);
        // pspCtx is allocated via Apple's cosSvcs allocator so unmodified _psp_sw_exit frees it cleanly.
        const GapuHookSpec nativeSpecs[] = {
            {
                "_psp_sw_init",
                reinterpret_cast<mach_vm_address_t>(hookPspSwInit),
                &gOrgPspSwInit, nullptr, nullptr, 0, GapuHookTier::Core, "psp13-native"
            },
            {
                "_psp_hw_init",
                reinterpret_cast<mach_vm_address_t>(hookPspHwInit),
                &gOrgPspHwInit, nullptr, nullptr, 0, GapuHookTier::Core, "psp13-native"
            },
            {
                "_psp_hw_exit",
                reinterpret_cast<mach_vm_address_t>(hookPspHwExit),
                &gOrgPspHwExit, nullptr, nullptr, 0, GapuHookTier::Core, "psp13-native"
            },
            {
                "_IpiSetFwEntry",
                reinterpret_cast<mach_vm_address_t>(hookIpiSetFwEntry),
                &gOrgIpiSetFwEntry, nullptr, nullptr, 0, GapuHookTier::Core, "psp13"
            },
            {
                "_gc_cos_alloc_mem_handle",
                reinterpret_cast<mach_vm_address_t>(hookGcCosAllocMemHandle),
                &gOrgGcCosAllocMemHandle, nullptr, nullptr, 0, GapuHookTier::Core, "psp13"
            },
            {
                "__ZN14AmdTtlServices11getFirmwareEPKcP10_TtlFwInfo",
                reinterpret_cast<mach_vm_address_t>(hookTtlGetFirmware),
                &gOrgTtlGetFirmware, nullptr, nullptr, 0, GapuHookTier::Core, "psp13"
            },
            {
                "_gc_fw_autoload_is_completed",
                reinterpret_cast<mach_vm_address_t>(hookGcAutoloadDone),
                &gOrgGcAutoloadDone, nullptr, nullptr, 0, GapuHookTier::Core, "psp13-autoload"
            },
            {
                "_sdma_5_2_1_fw_autoload_is_completed",
                reinterpret_cast<mach_vm_address_t>(hookSdma521AutoloadDone),
                &gOrgSdma521AutoloadDone, nullptr, nullptr, 0, GapuHookTier::Core, "psp13-autoload"
            },
            {
                "_sdma_5_2_fw_autoload_is_completed",
                reinterpret_cast<mach_vm_address_t>(hookSdma52AutoloadDone),
                &gOrgSdma52AutoloadDone, nullptr, nullptr, 0, GapuHookTier::Core, "psp13-autoload"
            },
        };
        GapuResolveSummary summary {};
        return GapuResolver::applyHooks(patcher, hwLibsIndex, nativeSpecs, arrsize(nativeSpecs), &summary);
    }

    // Apple-compat fallback path (gapupsp=apple): probe pspCtx::asicType and staging buffer offsets.
    mach_vm_address_t pspInitAddr  = patcher.solveSymbol(hwLibsIndex, "_psp_asic_type_init");
    mach_vm_address_t pspAllocAddr = patcher.solveSymbol(hwLibsIndex, "_psp_allocate_private_mem");
    patcher.clearError();
    if (!pspInitAddr ||
        !gapu_probe_psp_asic_offset(reinterpret_cast<const uint8_t *>(pspInitAddr), 256u,
                                    &gPspAsicTypeOffset)) {
        IOLog("GarnetAPU: [psp13] failed to probe _psp_asic_type_init offset — fail-closed\n");
        return false;
    }
    if (!pspAllocAddr ||
        !gapu_probe_psp_staging_offsets(reinterpret_cast<const uint8_t *>(pspAllocAddr), 160u,
                                        &gPspStagingMcOffset, &gPspStagingCpuOffset)) {
        IOLog("GarnetAPU: [psp13] failed to probe _psp_allocate_private_mem offsets — fail-closed\n");
        return false;
    }
    SYSLOG("gapu", "[psp13] Apple-compat fallback ABI: pspAsicType=+0x%x staging=(mc=+0x%x,cpu=+0x%x)",
           gPspAsicTypeOffset, gPspStagingMcOffset, gPspStagingCpuOffset);

    const GapuHookSpec appleSpecs[] = {
        {
            "_psp_asic_type_init",
            reinterpret_cast<mach_vm_address_t>(hookPspAsicTypeInit),
            &gOrgPspAsicTypeInit, nullptr, nullptr, 0, GapuHookTier::Core, "psp13-apple"
        },
        {
            "_psp_cmd_km_submit",
            reinterpret_cast<mach_vm_address_t>(hookPspCmdKmSubmit),
            &gOrgPspCmdKmSubmit, nullptr, nullptr, 0, GapuHookTier::Core, "psp13-apple"
        },
        {
            "_IpiSetFwEntry",
            reinterpret_cast<mach_vm_address_t>(hookIpiSetFwEntry),
            &gOrgIpiSetFwEntry, nullptr, nullptr, 0, GapuHookTier::Core, "psp13"
        },
        {
            "_gc_cos_alloc_mem_handle",
            reinterpret_cast<mach_vm_address_t>(hookGcCosAllocMemHandle),
            &gOrgGcCosAllocMemHandle, nullptr, nullptr, 0, GapuHookTier::Core, "psp13"
        },
        {
            "__ZN14AmdTtlServices11getFirmwareEPKcP10_TtlFwInfo",
            reinterpret_cast<mach_vm_address_t>(hookTtlGetFirmware),
            &gOrgTtlGetFirmware, nullptr, nullptr, 0, GapuHookTier::Core, "psp13"
        },
        {
            "_gc_fw_autoload_is_completed",
            reinterpret_cast<mach_vm_address_t>(hookGcAutoloadDone),
            &gOrgGcAutoloadDone, nullptr, nullptr, 0, GapuHookTier::Core, "psp13-autoload"
        },
        {
            "_sdma_5_2_1_fw_autoload_is_completed",
            reinterpret_cast<mach_vm_address_t>(hookSdma521AutoloadDone),
            &gOrgSdma521AutoloadDone, nullptr, nullptr, 0, GapuHookTier::Core, "psp13-autoload"
        },
        {
            "_sdma_5_2_fw_autoload_is_completed",
            reinterpret_cast<mach_vm_address_t>(hookSdma52AutoloadDone),
            &gOrgSdma52AutoloadDone, nullptr, nullptr, 0, GapuHookTier::Core, "psp13-autoload"
        },
    };
    GapuResolveSummary summary {};
    return GapuResolver::applyHooks(patcher, hwLibsIndex, appleSpecs, arrsize(appleSpecs), &summary);
}

void formatDiag(char *buf, size_t cap) {
    if (!buf || cap == 0u) {
        return;
    }
    snprintf(buf, cap,
             "mode=%s fw=%u/-%u ta=%u psp=%u/%u err=%x:%x:%x tmr=%x",
             gNativeModeActive ? "native" : "apple",
             gFwSubCount, gFwDropCount, gTaSubCount, gPspOkCount, gPspErrCount,
             gLastErrCmd, gLastErrFw, gLastErrStatus, gLastTmrSize);
}

} // namespace GapuPsp13
