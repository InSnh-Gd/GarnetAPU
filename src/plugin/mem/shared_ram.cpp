// SPDX-License-Identifier: MIT
#include "shared_ram.hpp"

#include "gapu_mem_policy.h"
#include "hw_ip/ip_discovery.hpp"
#include "mode_policy.hpp"
#include "pci_owner.hpp"
#include "resolver.hpp"

#include <Headers/kern_util.hpp>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <mach/vm_param.h>
#include <string.h>

namespace {

constexpr size_t kHashBuckets = 256;

struct HwMemState {
    void           *hwMemObj;
    uint64_t        mcBase;
    gapu_mem_plan_t plan;
};

struct SysmemBackingNode {
    void                     *vidMemObj;
    IOBufferMemoryDescriptor *buf;
    IODMACommand             *dmaCmd;
    uint64_t                  allocSize;
    SysmemBackingNode        *next;
};

IOLock            *gMemLock = nullptr;
HwMemState         gHwMems[kGapuMaxDevices];
size_t             gHwMemCount = 0;
SysmemBackingNode *gBuckets[kHashBuckets];
uint64_t           gWiredBytes = 0;
size_t             gWiredCount = 0;

using InitVramInfoFn       = bool (*)(void *hwMem);
using AllocPhysicalFn      = bool (*)(void *vidMem);
using DeallocPhysicalFn    = void (*)(void *vidMem);
using GetPhysSegFn         = uint64_t (*)(void *vidMem, uint64_t offset, uint64_t *outLen);
using AdjustVramAddrFn     = uint64_t (*)(void *hwMem, uint64_t addr);
using GetPteValueFn        = uint64_t (*)(void *vmm, int level, uint64_t phys, uint32_t flags, uint32_t frag);
using ShouldAllocDccFn     = bool (*)(const void *resAddr, uint32_t a, uint32_t b, uint32_t c, uint32_t d);

mach_vm_address_t gOrgInitVramInfo   = 0;
mach_vm_address_t gOrgAllocPhysical  = 0;
mach_vm_address_t gOrgDeallocPhys    = 0;
mach_vm_address_t gOrgGetPhysSeg     = 0;
mach_vm_address_t gOrgAdjustVramAddr = 0;
mach_vm_address_t gOrgGetPteValue    = 0;
mach_vm_address_t gOrgShouldAllocDcc = 0;

size_t hashPtr(void *p) {
    uintptr_t v = reinterpret_cast<uintptr_t>(p);
    v ^= (v >> 16);
    v *= 0x45d9f3bu;
    v ^= (v >> 16);
    return static_cast<size_t>(v) & (kHashBuckets - 1u);
}

HwMemState *findHwMemStateLocked(void *hwMemObj) {
    for (size_t i = 0; i < gHwMemCount; ++i) {
        if (gHwMems[i].hwMemObj == hwMemObj) {
            return &gHwMems[i];
        }
    }
    return nullptr;
}

SysmemBackingNode *findBackingLocked(void *vidMemObj) {
    SysmemBackingNode *cur = gBuckets[hashPtr(vidMemObj)];
    while (cur) {
        if (cur->vidMemObj == vidMemObj) {
            return cur;
        }
        cur = cur->next;
    }
    return nullptr;
}

bool insertBackingLocked(void *vidMemObj,
                         IOBufferMemoryDescriptor *buf,
                         IODMACommand *dmaCmd,
                         uint64_t allocSize) {
    auto *node = static_cast<SysmemBackingNode *>(IOMalloc(sizeof(SysmemBackingNode)));
    if (!node) {
        return false;
    }
    node->vidMemObj = vidMemObj;
    node->buf       = buf;
    node->dmaCmd    = dmaCmd;
    node->allocSize = allocSize;
    size_t idx      = hashPtr(vidMemObj);
    node->next      = gBuckets[idx];
    gBuckets[idx]   = node;
    gWiredBytes    += allocSize;
    gWiredCount++;
    return true;
}

SysmemBackingNode *removeBackingLocked(void *vidMemObj) {
    size_t idx = hashPtr(vidMemObj);
    SysmemBackingNode **pp = &gBuckets[idx];
    while (*pp) {
        if ((*pp)->vidMemObj == vidMemObj) {
            SysmemBackingNode *node = *pp;
            *pp = node->next;
            node->next = nullptr;
            if (gWiredBytes >= node->allocSize) {
                gWiredBytes -= node->allocSize;
            } else {
                gWiredBytes = 0;
            }
            if (gWiredCount > 0) {
                gWiredCount--;
            }
            return node;
        }
        pp = &(*pp)->next;
    }
    return nullptr;
}

void releaseBackingNode(SysmemBackingNode *node) {
    if (!node) {
        return;
    }
    if (node->dmaCmd) {
        node->dmaCmd->clearMemoryDescriptor();
        node->dmaCmd->release();
    }
    if (node->buf) {
        node->buf->complete(kIODirectionInOut);
        node->buf->release();
    }
    IOFree(node, sizeof(SysmemBackingNode));
}

bool hookInitVramInfo(void *hwMem) {
    auto orig = reinterpret_cast<InitVramInfoFn>(gOrgInitVramInfo);
    const bool ok = orig(hwMem);
    if (!ok) {
        return false;
    }

    GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice();
    if (!rec || !hwMem || !gMemLock) {
        return ok;
    }
    GapuPciOwner::bindHwMem(rec, hwMem);

    // Verified Tahoe 25G332 AMDRadeonX6000_AMDHWMemory offsets:
    // +0x40 total_size, +0x48 cpu_visible_size, +0x50 mc_base.
    auto *bytes = static_cast<uint8_t *>(hwMem);
    uint64_t *totalPtr   = reinterpret_cast<uint64_t *>(bytes + 0x40);
    uint64_t *visiblePtr = reinterpret_cast<uint64_t *>(bytes + 0x48);
    uint64_t  mcBase     = *reinterpret_cast<uint64_t *>(bytes + 0x50);

    uint64_t realUma = *visiblePtr;
    if (realUma == 0) {
        realUma = *totalPtr;
    }
    uint64_t hostRam = max_mem;

    gapu_mem_plan_t plan {};
    gapu_plan_shared_ram(realUma, hostRam, GapuModePolicy::config().noGtt, &plan);

    if (plan.mech_b_enabled) {
        *totalPtr   = plan.virtual_vram_bytes;
        *visiblePtr = plan.real_uma_bytes;
    }

    IOLockLock(gMemLock);
    HwMemState *st = findHwMemStateLocked(hwMem);
    if (!st && gHwMemCount < kGapuMaxDevices) {
        st = &gHwMems[gHwMemCount++];
    }
    if (st) {
        st->hwMemObj = hwMem;
        st->mcBase   = mcBase;
        st->plan     = plan;
    }
    IOLockUnlock(gMemLock);

    IOLog("GarnetAPU: initVRAMInfo mechB=%d uma=%lluMB virt=%lluMB mcBase=0x%llx\n",
          plan.mech_b_enabled ? 1 : 0,
          static_cast<unsigned long long>(plan.real_uma_bytes >> 20),
          static_cast<unsigned long long>(plan.virtual_vram_bytes >> 20),
          static_cast<unsigned long long>(mcBase));
    SYSLOG("gapu", "[mem] initVRAMInfo mechB=%d uma=%lluMB virtual=%lluMB mcBase=0x%llx",
           plan.mech_b_enabled ? 1 : 0,
           plan.real_uma_bytes >> 20,
           plan.virtual_vram_bytes >> 20,
           mcBase);
    return ok;
}

bool hookAllocPhysical(void *vidMem) {
    auto origAlloc = reinterpret_cast<AllocPhysicalFn>(gOrgAllocPhysical);
    if (!origAlloc(vidMem)) {
        return false;
    }
    if (!vidMem || !gMemLock) {
        return true;
    }

    // Verified Tahoe 25G332 AMDAccelVidMemory offsets: +0x40 allocSize, +0x110 hwMem.
    auto *bytes      = static_cast<uint8_t *>(vidMem);
    uint64_t size    = *reinterpret_cast<uint64_t *>(bytes + 0x40);
    void    *hwMem   = *reinterpret_cast<void **>(bytes + 0x110);
    if (!hwMem || size == 0) {
        return true;
    }

    gapu_mem_plan_t plan {};
    uint64_t mcBase = 0;
    bool mechB = false;

    IOLockLock(gMemLock);
    if (HwMemState *st = findHwMemStateLocked(hwMem)) {
        plan   = st->plan;
        mcBase = st->mcBase;
        mechB  = st->plan.mech_b_enabled;
    }
    IOLockUnlock(gMemLock);

    if (!mechB) {
        return true;
    }

    // Check whether the allocated virtual MC range lies in the upper invisible pool (+0x70).
    uint64_t segLen = 0;
    uint64_t vramAddr = reinterpret_cast<GetPhysSegFn>(gOrgGetPhysSeg)(vidMem, 0, &segLen);
    if (!gapu_is_upper_vram_addr(mcBase, plan.real_uma_bytes, plan.virtual_vram_bytes, vramAddr)) {
        return true;
    }

    // Lazily wire non-contiguous scatter-gather DDR5 pages (avoids contiguous-RAM OOM on
    // fragmented hosts); IODMACommand with 44-bit addressBits enforces the APU DMA limit.
    IOBufferMemoryDescriptor *buf = IOBufferMemoryDescriptor::inTaskWithOptions(
        kernel_task, kIODirectionInOut, size, PAGE_SIZE);
    if (!buf) {
        SYSLOG("gapu", "[mem] OOM wiring %lluB DDR5 backing for upper VRAM", size);
        reinterpret_cast<DeallocPhysicalFn>(gOrgDeallocPhys)(vidMem);
        return false;
    }
    if (buf->prepare(kIODirectionInOut) != kIOReturnSuccess) {
        buf->release();
        reinterpret_cast<DeallocPhysicalFn>(gOrgDeallocPhys)(vidMem);
        return false;
    }

    IODMACommand *dmaCmd = IODMACommand::withSpecification(
        kIODMACommandOutputHost64,
        44,
        0,
        IODMACommand::kMapped,
        0,
        1);
    if (!dmaCmd || dmaCmd->setMemoryDescriptor(buf, true) != kIOReturnSuccess) {
        if (dmaCmd) {
            dmaCmd->release();
        }
        buf->complete(kIODirectionInOut);
        buf->release();
        reinterpret_cast<DeallocPhysicalFn>(gOrgDeallocPhys)(vidMem);
        return false;
    }

    IOLockLock(gMemLock);
    bool inserted = insertBackingLocked(vidMem, buf, dmaCmd, size);
    IOLockUnlock(gMemLock);

    if (!inserted) {
        dmaCmd->clearMemoryDescriptor();
        dmaCmd->release();
        buf->complete(kIODirectionInOut);
        buf->release();
        reinterpret_cast<DeallocPhysicalFn>(gOrgDeallocPhys)(vidMem);
        return false;
    }

    return true;
}

void hookDeallocPhysical(void *vidMem) {
    // Run Apple's deallocPhysical FIRST so IOAccelMemory::finishAllEvent() drains GPU DMA
    // before we unwire and free any Mechanism B DDR5 pages.
    reinterpret_cast<DeallocPhysicalFn>(gOrgDeallocPhys)(vidMem);

    if (!vidMem || !gMemLock) {
        return;
    }

    IOLockLock(gMemLock);
    SysmemBackingNode *node = removeBackingLocked(vidMem);
    IOLockUnlock(gMemLock);

    if (node) {
        releaseBackingNode(node);
    }
}

uint64_t hookGetPhysicalSegment(void *vidMem, uint64_t offset, uint64_t *outLen) {
    if (vidMem && gMemLock) {
        IODMACommand *dmaCmd = nullptr;
        uint64_t allocSize = 0;

        IOLockLock(gMemLock);
        if (SysmemBackingNode *node = findBackingLocked(vidMem)) {
            dmaCmd    = node->dmaCmd;
            allocSize = node->allocSize;
            if (dmaCmd) {
                dmaCmd->retain();
            }
        }
        IOLockUnlock(gMemLock);

        if (dmaCmd) {
            if (offset >= allocSize) {
                dmaCmd->release();
                if (outLen) {
                    *outLen = 0;
                }
                return 0;
            }
            IODMACommand::Segment64 seg {};
            UInt32 numSegs = 1;
            UInt64 off = offset;
            IOReturn rc = dmaCmd->gen64IOVMSegments(&off, &seg, &numSegs);
            dmaCmd->release();
            if (rc == kIOReturnSuccess && numSegs == 1) {
                uint64_t tagged = 0;
                if (gapu_tag_sysmem_dma_pa(seg.fIOVMAddr, &tagged)) {
                    uint64_t remain = allocSize - offset;
                    uint64_t segLen = seg.fLength < remain ? seg.fLength : remain;
                    if (outLen) {
                        *outLen = segLen;
                    }
                    return tagged;
                }
            }
            if (outLen) {
                *outLen = 0;
            }
            return 0;
        }
    }
    return reinterpret_cast<GetPhysSegFn>(gOrgGetPhysSeg)(vidMem, offset, outLen);
}

uint64_t hookAdjustVramAddress(void *hwMem, uint64_t addr) {
    if (gapu_is_tagged_sysmem_pa(addr)) {
        // Bypass UMA vram_base_offset translation for Mechanism B system-RAM segments.
        return addr;
    }
    return reinterpret_cast<AdjustVramAddrFn>(gOrgAdjustVramAddr)(hwMem, addr);
}

uint64_t hookGetPteValue(void *vmm, int level, uint64_t phys, uint32_t flags, uint32_t frag) {
    if (gapu_is_tagged_sysmem_pa(phys)) {
        phys = gapu_strip_sysmem_pa_tag(phys);
        flags |= (GAPU_VM_FLAG_SYSTEM | GAPU_VM_FLAG_SNOOPED);
    }
    return reinterpret_cast<GetPteValueFn>(gOrgGetPteValue)(vmm, level, phys, flags, frag);
}

bool hookShouldAllocScanoutDcc(const void *resAddr, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    if (GapuPciOwner::getOwnedDeviceCount() > 0 && !GapuPciOwner::hasAppleNavi2xDgpu() &&
        !GapuModePolicy::config().noGtt) {
        return false;
    }
    return reinterpret_cast<ShouldAllocDccFn>(gOrgShouldAllocDcc)(resAddr, a, b, c, d);
}

} // namespace

namespace GapuSharedRam {

bool init() {
    gMemLock = IOLockAlloc();
    memset(gHwMems, 0, sizeof(gHwMems));
    memset(gBuckets, 0, sizeof(gBuckets));
    gHwMemCount = 0;
    gWiredBytes = 0;
    gWiredCount = 0;
    return gMemLock != nullptr;
}

bool installX6000Hooks(KernelPatcher &patcher, size_t x6000Index) {
    const GapuHookSpec specs[] = {
        {
            "__ZN26AMDRadeonX6000_AMDHWMemory12initVRAMInfoEv",
            reinterpret_cast<mach_vm_address_t>(hookInitVramInfo),
            &gOrgInitVramInfo, nullptr, nullptr, 0, GapuHookTier::Optional, "shared-ram"
        },
        {
            "__ZN32AMDRadeonX6000_AMDAccelVidMemory13allocPhysicalEv",
            reinterpret_cast<mach_vm_address_t>(hookAllocPhysical),
            &gOrgAllocPhysical, nullptr, nullptr, 0, GapuHookTier::Optional, "shared-ram"
        },
        {
            "__ZN32AMDRadeonX6000_AMDAccelVidMemory15deallocPhysicalEv",
            reinterpret_cast<mach_vm_address_t>(hookDeallocPhysical),
            &gOrgDeallocPhys, nullptr, nullptr, 0, GapuHookTier::Optional, "shared-ram"
        },
        {
            "__ZN32AMDRadeonX6000_AMDAccelVidMemory18getPhysicalSegmentEyPy",
            reinterpret_cast<mach_vm_address_t>(hookGetPhysicalSegment),
            &gOrgGetPhysSeg, nullptr, nullptr, 0, GapuHookTier::Optional, "shared-ram"
        },
        {
            "__ZN26AMDRadeonX6000_AMDHWMemory17adjustVRAMAddressEy",
            reinterpret_cast<mach_vm_address_t>(hookAdjustVramAddress),
            &gOrgAdjustVramAddr, nullptr, nullptr, 0, GapuHookTier::Optional, "shared-ram"
        },
        {
            "__ZN26AMDRadeonX6000_AMDGFX10VMM11getPTEValueE15eAMD_VMPT_LEVELyN24AMDRadeonX6000_IAMDHWVMM10VmMapFlagsEj",
            reinterpret_cast<mach_vm_address_t>(hookGetPteValue),
            &gOrgGetPteValue, nullptr, nullptr, 0, GapuHookTier::Optional, "shared-ram"
        },
        {
            "__ZNK36AMDRadeonX6000_AMDAccelResourceAddr221shouldAllocScanoutDccEjjjj",
            reinterpret_cast<mach_vm_address_t>(hookShouldAllocScanoutDcc),
            &gOrgShouldAllocDcc, nullptr, nullptr, 0, GapuHookTier::Optional, "shared-ram"
        },
    };
    GapuResolveSummary summary {};
    return GapuResolver::applyHooks(patcher, x6000Index, specs, arrsize(specs), &summary);
}

uint64_t getWiredSysmemBytes() {
    if (!gMemLock) {
        return 0;
    }
    IOLockLock(gMemLock);
    uint64_t bytes = gWiredBytes;
    IOLockUnlock(gMemLock);
    return bytes;
}

size_t getWiredObjectCount() {
    if (!gMemLock) {
        return 0;
    }
    IOLockLock(gMemLock);
    size_t cnt = gWiredCount;
    IOLockUnlock(gMemLock);
    return cnt;
}

size_t snapshotBackedVidMemories(void **outPtrs, size_t maxOut) {
    if (!outPtrs || maxOut == 0 || !gMemLock) {
        return 0;
    }
    size_t copied = 0;
    IOLockLock(gMemLock);
    for (size_t b = 0; b < kHashBuckets && copied < maxOut; ++b) {
        for (SysmemBackingNode *n = gBuckets[b]; n && copied < maxOut; n = n->next) {
            if (auto *obj = static_cast<OSObject *>(n->vidMemObj)) {
                // Retain under gMemLock so concurrent deallocPhysical() cannot cause UAF in vtrim.
                obj->retain();
                outPtrs[copied++] = obj;
            }
        }
    }
    IOLockUnlock(gMemLock);
    return copied;
}

} // namespace GapuSharedRam
