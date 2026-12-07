// SPDX-License-Identifier: MIT
#include "shared_ram.hpp"

#include "gapu_abi_probe.h"
#include "gapu_mem_policy.h"
#include "hw_ip/ip_discovery.hpp"
#include "mem/vtrim.hpp"
#include "mode_policy.hpp"
#include "pci_owner.hpp"
#include "resolver.hpp"

#include <Headers/kern_util.hpp>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/thread.h>
#include <mach/vm_param.h>
#include <pexpert/pexpert.h>
#include <string.h>

namespace {

constexpr size_t kHashBuckets     = 256;
constexpr size_t kMaxAllocThreads = 32;

struct ThreadAllocState {
    thread_t tid;
    bool     scanout;
    uint32_t scanoutDepth;
    uint32_t allocDepth;
};

struct HwMemState {
    void           *hwMemObj;
    void           *accelObj;
    uint64_t        mcBase;
    gapu_mem_plan_t plan;
};

struct SysmemBackingNode {
    void                     *vidMemObj;
    void                     *accelObj;
    IOBufferMemoryDescriptor *buf;
    IODMACommand             *dmaCmd;
    uint64_t                  allocSize;
    uint32_t                  inFlightSegs;
    bool                      dying;
    SysmemBackingNode        *next;
};

IOLock            *gMemLock = nullptr;
HwMemState         gHwMems[kGapuMaxDevices];
size_t             gHwMemCount = 0;
SysmemBackingNode *gBuckets[kHashBuckets];
ThreadAllocState   gThreadStates[kMaxAllocThreads];
uint64_t           gWiredBytes = 0;
size_t             gWiredCount = 0;
bool               gDccEnabled = true;

// Verified Tahoe 25G332 AMDRadeonX6000_AMDHWMemory & AMDAccelVidMemory constants:
// - _gAMDHWMemoryAllocationTypeNames[0] = "Visible" (lower real UMA)
// - _gAMDHWMemoryAllocationTypeNames[1] = "Non-Visible" (upper Mechanism B pool)
// - AMDAccelVidMemory stores allocFlags at (hw_mem_off + 0x18), originator at (hw_mem_off + 0x1c),
//   and isDisplayable flag at (hw_mem_off + 0x28); display/scanout paths set bits 17/18 (0x60000),
//   isDisplayable bit 0, or _eOP_ORIGINATOR == 4.
constexpr uint32_t kAmdMemAllocTypeVisible    = 0u;
constexpr uint32_t kAmdMemAllocTypeNonVisible = 1u;
constexpr uint32_t kAmdOpOriginatorDisplay    = 4u;
constexpr uint32_t kVidMemFlagScanoutMask     = 0x00060000u;
constexpr size_t   kVidMemFlagsDelta          = 0x18u;
constexpr size_t   kVidMemOriginatorDelta     = 0x1cu;
constexpr size_t   kVidMemDisplayableDelta    = 0x28u;
// Verified Tahoe 25G332 IOAccelResource2::accelerator pointer offset (+0x18).
constexpr size_t   kResourceAccelOffset       = 0x18u;

using InitVramInfoFn           = bool (*)(void *hwMem);
using AllocPhysicalFn          = bool (*)(void *vidMem);
using DeallocPhysicalFn        = void (*)(void *vidMem);
using VidMemFreeFn             = void (*)(void *vidMem);
using GetPhysSegFn             = uint64_t (*)(void *vidMem, uint64_t offset, uint64_t *outLen);
using AdjustVramAddrFn         = uint64_t (*)(void *hwMem, uint64_t addr);
using GetPteValueFn            = uint64_t (*)(void *vmm, int level, uint64_t phys, uint32_t flags, uint32_t frag);
using AllocNonContigRangeFn    = bool (*)(void *hwMem, void *elem,
                                          uint64_t size, uint64_t align,
                                          uint64_t rangeStart, uint64_t rangeSize,
                                          bool reserve, bool contiguous,
                                          uint64_t blockSize,
                                          uint32_t originator, uint32_t opType);
using AllocNonContigTypeFn     = bool (*)(void *hwMem, void *elem,
                                          uint64_t size, uint64_t align,
                                          uint32_t allocType,
                                          bool reserve, bool contiguous,
                                          uint64_t blockSize,
                                          uint32_t originator, uint32_t opType);
using AllocLargeBlocksFn       = bool (*)(void *hwMem, void *elem,
                                          uint64_t size, uint64_t align,
                                          uint64_t minBlockSize,
                                          uint32_t originator, uint32_t opType,
                                          bool strictUpperOnly);
using ShouldAllocDccFn         = bool (*)(const void *resAddr, uint32_t a, uint32_t b, uint32_t c, uint32_t d);
using DetermineDccAllocBytesFn = uint32_t (*)(void *resAddr, uint32_t inSize,
                                              uint32_t *outSize, const void *params);

mach_vm_address_t gOrgInitVramInfo       = 0;
mach_vm_address_t gOrgAllocPhysical      = 0;
mach_vm_address_t gOrgDeallocPhys        = 0;
mach_vm_address_t gOrgVidMemFree         = 0;
mach_vm_address_t gOrgGetPhysSeg         = 0;
mach_vm_address_t gOrgAdjustVramAddr     = 0;
mach_vm_address_t gOrgGetPteValue        = 0;
mach_vm_address_t gOrgAllocNonContigRng  = 0;
mach_vm_address_t gOrgAllocNonContigType = 0;
mach_vm_address_t gOrgAllocLargeBlocks   = 0;
mach_vm_address_t gOrgShouldAllocDcc     = 0;
mach_vm_address_t gOrgDetermineDcc       = 0;

gapu_hwmem_vram_layout_t gHwMemLayout  {};
gapu_vidmem_layout_t     gVidMemLayout {};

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

SysmemBackingNode *removeBackingLocked(void *vidMemObj);

bool insertBackingLocked(void *vidMemObj,
                         void *accelObj,
                         IOBufferMemoryDescriptor *buf,
                         IODMACommand *dmaCmd,
                         uint64_t allocSize,
                         SysmemBackingNode **outReplaced) {
    if (outReplaced) {
        *outReplaced = nullptr;
    }
    auto *node = static_cast<SysmemBackingNode *>(IOMalloc(sizeof(SysmemBackingNode)));
    if (!node) {
        return false;
    }
    // If vidMemObj already has a stale entry (re-alloc without dealloc), unlink it cleanly.
    if (SysmemBackingNode *old = removeBackingLocked(vidMemObj)) {
        old->dying = true;
        if (old->inFlightSegs == 0u && outReplaced) {
            *outReplaced = old;
        }
    }
    node->vidMemObj    = vidMemObj;
    node->accelObj     = accelObj;
    node->buf          = buf;
    node->dmaCmd       = dmaCmd;
    node->allocSize    = allocSize;
    node->inFlightSegs = 0u;
    node->dying        = false;
    size_t idx         = hashPtr(vidMemObj);
    node->next         = gBuckets[idx];
    gBuckets[idx]      = node;
    gWiredBytes       += allocSize;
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

// Per-thread allocator context tracking scanout intent (captured from AMDAccelVidMemory::allocPhysical)
// and nesting depth across AMDHWMemory::{allocateLargeBlocks, allocateNonContiguous} so inner
// calls (whose unused stack originator/opType slots are uninitialized in Apple's codegen) pass
// straight through to orig without misclassifying or double-retrying.
struct ThreadScanoutScope {
    thread_t tid;
    bool     prevScanout;
    bool     active;

    explicit ThreadScanoutScope(bool isScanout)
        : tid(current_thread()), prevScanout(false), active(false) {
        if (!gMemLock || !tid) {
            return;
        }
        IOLockLock(gMemLock);
        ThreadAllocState *freeSlot = nullptr;
        for (size_t i = 0; i < kMaxAllocThreads; ++i) {
            if (gThreadStates[i].tid == tid) {
                prevScanout              = gThreadStates[i].scanout;
                gThreadStates[i].scanout = isScanout;
                gThreadStates[i].scanoutDepth++;
                active                   = true;
                IOLockUnlock(gMemLock);
                return;
            }
            if (!freeSlot && gThreadStates[i].tid == nullptr) {
                freeSlot = &gThreadStates[i];
            }
        }
        if (freeSlot) {
            freeSlot->tid          = tid;
            freeSlot->scanout      = isScanout;
            freeSlot->scanoutDepth = 1u;
            freeSlot->allocDepth   = 0u;
            active                 = true;
        }
        IOLockUnlock(gMemLock);
    }

    ~ThreadScanoutScope() {
        if (!active || !gMemLock || !tid) {
            return;
        }
        IOLockLock(gMemLock);
        for (size_t i = 0; i < kMaxAllocThreads; ++i) {
            if (gThreadStates[i].tid == tid) {
                if (gThreadStates[i].scanoutDepth > 0u) {
                    gThreadStates[i].scanoutDepth--;
                }
                gThreadStates[i].scanout = prevScanout;
                if (gThreadStates[i].scanoutDepth == 0u && gThreadStates[i].allocDepth == 0u) {
                    gThreadStates[i].tid     = nullptr;
                    gThreadStates[i].scanout = false;
                }
                break;
            }
        }
        IOLockUnlock(gMemLock);
    }
};

struct ThreadAllocNestScope {
    thread_t tid;
    bool     nested;
    bool     scanout;
    bool     active;

    ThreadAllocNestScope()
        : tid(current_thread()), nested(false), scanout(false), active(false) {
        if (!gMemLock || !tid) {
            return;
        }
        IOLockLock(gMemLock);
        ThreadAllocState *freeSlot = nullptr;
        for (size_t i = 0; i < kMaxAllocThreads; ++i) {
            if (gThreadStates[i].tid == tid) {
                nested  = (gThreadStates[i].allocDepth > 0u);
                scanout = gThreadStates[i].scanout;
                gThreadStates[i].allocDepth++;
                active = true;
                IOLockUnlock(gMemLock);
                return;
            }
            if (!freeSlot && gThreadStates[i].tid == nullptr) {
                freeSlot = &gThreadStates[i];
            }
        }
        if (freeSlot) {
            freeSlot->tid          = tid;
            freeSlot->scanout      = false;
            freeSlot->scanoutDepth = 0u;
            freeSlot->allocDepth   = 1u;
            nested                 = false;
            scanout                = false;
            active                 = true;
        }
        IOLockUnlock(gMemLock);
    }

    ~ThreadAllocNestScope() {
        if (!active || !gMemLock || !tid) {
            return;
        }
        IOLockLock(gMemLock);
        for (size_t i = 0; i < kMaxAllocThreads; ++i) {
            if (gThreadStates[i].tid == tid) {
                if (gThreadStates[i].allocDepth > 0u) {
                    gThreadStates[i].allocDepth--;
                }
                if (gThreadStates[i].scanoutDepth == 0u && gThreadStates[i].allocDepth == 0u) {
                    gThreadStates[i].tid     = nullptr;
                    gThreadStates[i].scanout = false;
                }
                break;
            }
        }
        IOLockUnlock(gMemLock);
    }
};

bool hookInitVramInfo(void *hwMem) {
    auto orig = reinterpret_cast<InitVramInfoFn>(gOrgInitVramInfo);
    const bool ok = orig(hwMem);
    if (!ok || !hwMem || !gMemLock || gHwMemLayout.total_off == 0u) {
        return ok;
    }

    auto *bytes = static_cast<uint8_t *>(hwMem);
    GapuDeviceRecord *rec = nullptr;
    void *hwIface = nullptr;
    if (gHwMemLayout.hw_iface_off != 0u) {
        hwIface = *reinterpret_cast<void **>(bytes + gHwMemLayout.hw_iface_off);
        if (hwIface) {
            rec = GapuPciOwner::findByHw(hwIface);
        }
    }
    // Fall back to thread-local IP-discovery owner ONLY if hwIface is unbound (initial boot),
    // never hijacking a companion discrete AMD GPU's already-distinct hwIface.
    if (!rec) {
        GapuDeviceRecord *tlsRec = GapuIpDiscovery::currentOwnedDevice();
        if (tlsRec && (!tlsRec->hwObj || !hwIface || tlsRec->hwObj == hwIface)) {
            rec = tlsRec;
        }
    }
    if (!rec || rec->coreFailed || GapuPciOwner::isGlobalCoreFailed()) {
        return ok;
    }
    GapuPciOwner::bindHwMem(rec, hwMem);

    // Dynamically probed AMDRadeonX6000_AMDHWMemory offsets (+0x40/+0x48/+0x50 on Tahoe 25G332).
    uint64_t *totalPtr   = reinterpret_cast<uint64_t *>(bytes + gHwMemLayout.total_off);
    uint64_t *visiblePtr = reinterpret_cast<uint64_t *>(bytes + gHwMemLayout.visible_off);
    uint64_t  mcBase     = *reinterpret_cast<uint64_t *>(bytes + gHwMemLayout.mc_base_off);

    const uint64_t origTotal   = *totalPtr;
    const uint64_t origVisible = *visiblePtr;
    // Prefer total_size (full BIOS UMA) over cpu_visible_size (PCI BAR0) so BAR0 < UMA
    // (e.g. 256MB BAR0 / 512MB UMA) never misclassifies upper real UMA/TMR as Mechanism B.
    uint64_t realUma = (origTotal != 0u) ? origTotal : origVisible;
    uint64_t hostRam = max_mem;

    gapu_mem_plan_t plan {};
    gapu_plan_shared_ram(realUma, hostRam, GapuModePolicy::config().noGtt, &plan);

    if (plan.mech_b_enabled) {
        *totalPtr = plan.virtual_vram_bytes;
        // Never inflate CPU-visible VRAM beyond the actual PCI BAR0 window.
        if (origVisible == 0u || origVisible > plan.real_uma_bytes) {
            *visiblePtr = plan.real_uma_bytes;
        }
    }

    IOLockLock(gMemLock);
    HwMemState *st = findHwMemStateLocked(hwMem);
    if (!st && gHwMemCount < kGapuMaxDevices) {
        st = &gHwMems[gHwMemCount++];
    }
    if (st) {
        st->hwMemObj = hwMem;
        st->accelObj = rec->accelObj;
        st->mcBase   = mcBase;
        st->plan     = plan;
    }
    IOLockUnlock(gMemLock);

    IOLog("GarnetAPU: initVRAMInfo mechB=%d uma=%lluMB vis=%lluMB virt=%lluMB mcBase=0x%llx\n",
          plan.mech_b_enabled ? 1 : 0,
          static_cast<unsigned long long>(plan.real_uma_bytes >> 20),
          static_cast<unsigned long long>((*visiblePtr) >> 20),
          static_cast<unsigned long long>(plan.virtual_vram_bytes >> 20),
          static_cast<unsigned long long>(mcBase));
    SYSLOG("gapu", "[mem] initVRAMInfo mechB=%d uma=%lluMB vis=%lluMB virtual=%lluMB mcBase=0x%llx",
           plan.mech_b_enabled ? 1 : 0,
           plan.real_uma_bytes >> 20,
           (*visiblePtr) >> 20,
           plan.virtual_vram_bytes >> 20,
           mcBase);
    return ok;
}

bool hookAllocPhysical(void *vidMem) {
    auto origAlloc = reinterpret_cast<AllocPhysicalFn>(gOrgAllocPhysical);

    bool isScanout = false;
    if (vidMem && gMemLock && gVidMemLayout.hw_mem_off != 0u) {
        const auto *bytes = static_cast<const uint8_t *>(vidMem);
        void *hwMem = *reinterpret_cast<void *const *>(bytes + gVidMemLayout.hw_mem_off);
        if (hwMem) {
            bool ownedMechB = false;
            IOLockLock(gMemLock);
            if (HwMemState *st = findHwMemStateLocked(hwMem)) {
                ownedMechB = st->plan.mech_b_enabled;
            }
            IOLockUnlock(gMemLock);
            if (ownedMechB) {
                const uint32_t allocFlags = *reinterpret_cast<const uint32_t *>(
                    bytes + gVidMemLayout.hw_mem_off + kVidMemFlagsDelta);
                const uint32_t originator = *reinterpret_cast<const uint32_t *>(
                    bytes + gVidMemLayout.hw_mem_off + kVidMemOriginatorDelta);
                const uint8_t displayable = *(bytes + gVidMemLayout.hw_mem_off + kVidMemDisplayableDelta);
                isScanout = ((allocFlags & kVidMemFlagScanoutMask) != 0u) ||
                            ((displayable & 1u) != 0u) ||
                            (originator == kAmdOpOriginatorDisplay);
            }
        }
    }

    bool allocOk = false;
    {
        ThreadScanoutScope scanoutGuard(isScanout);
        allocOk = origAlloc(vidMem);
    }
    if (!allocOk) {
        return false;
    }
    if (!vidMem || !gMemLock || gVidMemLayout.size_off == 0u || gVidMemLayout.hw_mem_off == 0u) {
        return true;
    }

    // Dynamically probed AMDAccelVidMemory offsets (+0x40 allocSize, +0x110 hwMem on Tahoe 25G332).
    auto *bytes    = static_cast<uint8_t *>(vidMem);
    uint64_t size  = *reinterpret_cast<uint64_t *>(bytes + gVidMemLayout.size_off);
    void    *hwMem = *reinterpret_cast<void **>(bytes + gVidMemLayout.hw_mem_off);
    if (!hwMem || size == 0) {
        return true;
    }

    gapu_mem_plan_t plan {};
    uint64_t mcBase = 0;
    void *accelObj = nullptr;
    bool mechB = false;

    IOLockLock(gMemLock);
    if (HwMemState *st = findHwMemStateLocked(hwMem)) {
        plan     = st->plan;
        mcBase   = st->mcBase;
        accelObj = st->accelObj;
        mechB    = st->plan.mech_b_enabled;
    }
    IOLockUnlock(gMemLock);

    if (!mechB) {
        return true;
    }
    if (!accelObj) {
        if (GapuDeviceRecord *rec = GapuPciOwner::findByHwMem(hwMem)) {
            accelObj = rec->accelObj;
        }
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

    SysmemBackingNode *replaced = nullptr;
    IOLockLock(gMemLock);
    bool inserted = insertBackingLocked(vidMem, accelObj, buf, dmaCmd, size, &replaced);
    IOLockUnlock(gMemLock);

    if (replaced) {
        releaseBackingNode(replaced);
    }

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

void markBackingDying(void *vidMem) {
    if (!vidMem || !gMemLock) {
        return;
    }
    IOLockLock(gMemLock);
    if (SysmemBackingNode *node = findBackingLocked(vidMem)) {
        node->dying = true;
    }
    IOLockUnlock(gMemLock);
}

void finishDetachBacking(void *vidMem) {
    if (!vidMem || !gMemLock) {
        return;
    }
    SysmemBackingNode *toRelease = nullptr;
    IOLockLock(gMemLock);
    if (SysmemBackingNode *node = removeBackingLocked(vidMem)) {
        node->dying = true;
        if (node->inFlightSegs == 0u) {
            toRelease = node;
        }
        // If inFlightSegs > 0, the last exiting hookGetPhysicalSegment() releases node.
    }
    IOLockUnlock(gMemLock);

    if (toRelease) {
        releaseBackingNode(toRelease);
    }
}

void hookDeallocPhysical(void *vidMem) {
    // Prevent new vtrim / getPhysicalSegment lookups immediately, then run Apple's
    // deallocPhysical FIRST so IOAccelMemory::finishAllEvent() drains GPU DMA
    // before we unwire and free any Mechanism B DDR5 pages.
    markBackingDying(vidMem);
    reinterpret_cast<DeallocPhysicalFn>(gOrgDeallocPhys)(vidMem);
    finishDetachBacking(vidMem);
}

void hookVidMemFree(void *vidMem) {
    // Verified Tahoe 25G332 AMDRadeonX6000_AMDAccelVidMemory::free() bypasses
    // deallocPhysical() and calls [memMgr+0x1a0] directly when [this+0x139]&1 is set.
    // Intercepting free() ensures Mechanism B backing is always unwired and never leaked.
    markBackingDying(vidMem);
    reinterpret_cast<VidMemFreeFn>(gOrgVidMemFree)(vidMem);
    finishDetachBacking(vidMem);
}

uint64_t hookGetPhysicalSegment(void *vidMem, uint64_t offset, uint64_t *outLen) {
    if (vidMem && gMemLock) {
        SysmemBackingNode *node = nullptr;
        IODMACommand *dmaCmd    = nullptr;
        uint64_t allocSize      = 0;

        IOLockLock(gMemLock);
        node = findBackingLocked(vidMem);
        if (node && !node->dying && node->dmaCmd) {
            node->inFlightSegs++;
            dmaCmd    = node->dmaCmd;
            allocSize = node->allocSize;
        } else {
            node = nullptr;
        }
        IOLockUnlock(gMemLock);

        if (node) {
            uint64_t result = 0;
            uint64_t outSegLen = 0;
            if (offset < allocSize) {
                IODMACommand::Segment64 seg {};
                UInt32 numSegs = 1;
                UInt64 off = offset;
                IOReturn rc = dmaCmd->gen64IOVMSegments(&off, &seg, &numSegs);
                if (rc == kIOReturnSuccess && numSegs == 1) {
                    uint64_t tagged = 0;
                    if (gapu_tag_sysmem_dma_pa(seg.fIOVMAddr, &tagged)) {
                        uint64_t remain = allocSize - offset;
                        outSegLen = seg.fLength < remain ? seg.fLength : remain;
                        result    = tagged;
                    }
                }
            }

            SysmemBackingNode *toRelease = nullptr;
            IOLockLock(gMemLock);
            if (node->inFlightSegs > 0u) {
                node->inFlightSegs--;
            }
            // If finishDetachBacking() already unlinked node while we were in-flight,
            // release it now that no DMA segment lookup remains active.
            if (node->dying && node->inFlightSegs == 0u && findBackingLocked(vidMem) != node) {
                toRelease = node;
            }
            IOLockUnlock(gMemLock);

            if (toRelease) {
                releaseBackingNode(toRelease);
            }
            if (outLen) {
                *outLen = outSegLen;
            }
            return result;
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

bool lookupOwnedHwMem(void *hwMem, uint64_t *outMcBase, gapu_mem_plan_t *outPlan) {
    if (!hwMem || !gMemLock) {
        return false;
    }
    bool found = false;
    IOLockLock(gMemLock);
    if (HwMemState *st = findHwMemStateLocked(hwMem)) {
        if (outMcBase) {
            *outMcBase = st->mcBase;
        }
        if (outPlan) {
            *outPlan = st->plan;
        }
        found = true;
    }
    IOLockUnlock(gMemLock);
    return found;
}

bool isResourceOwnedByGapu(const void *resAddr) {
    if (!resAddr || GapuPciOwner::isGlobalCoreFailed()) {
        return false;
    }
    void *accel = *reinterpret_cast<void *const *>(
        static_cast<const uint8_t *>(resAddr) + kResourceAccelOffset);
    GapuDeviceRecord *rec = GapuPciOwner::findByAccel(accel);
    return rec != nullptr && !rec->coreFailed;
}

bool hookAllocNonContigRange(void *hwMem, void *elem,
                             uint64_t size, uint64_t align,
                             uint64_t rangeStart, uint64_t rangeSize,
                             bool reserve, bool contiguous,
                             uint64_t blockSize,
                             uint32_t originator, uint32_t opType) {
    auto orig = reinterpret_cast<AllocNonContigRangeFn>(gOrgAllocNonContigRng);
    ThreadAllocNestScope nest;
    // When called internally from allocateNonContiguous(type) or allocateLargeBlocks,
    // Apple's codegen leaves unused stack originator/opType slots uninitialized and the
    // outer hook already owns scanout routing + single dual-pool fallback + triggerSoon().
    if (nest.nested) {
        return orig(hwMem, elem, size, align, rangeStart, rangeSize,
                    reserve, contiguous, blockSize, originator, opType);
    }

    uint64_t mcBase = 0;
    gapu_mem_plan_t plan {};
    if (!lookupOwnedHwMem(hwMem, &mcBase, &plan) || !plan.mech_b_enabled ||
        plan.real_uma_bytes == 0u) {
        return orig(hwMem, elem, size, align, rangeStart, rangeSize,
                    reserve, contiguous, blockSize, originator, opType);
    }

    const uint64_t lowerEnd = mcBase + plan.real_uma_bytes;
    if (lowerEnd < mcBase) {
        return orig(hwMem, elem, size, align, rangeStart, rangeSize,
                    reserve, contiguous, blockSize, originator, opType);
    }

    // Use thread scanout context captured from AMDAccelVidMemory::allocPhysical (never read
    // stack originator here since AMDHWMemory::allocate(range) omits forwarding stack args).
    const bool isScanout = nest.scanout;
    if (isScanout) {
        // Keep all display/scanout allocations strictly inside lower real UMA (+0x68)
        // respecting hwMem's reserved start (+0x38) via kAmdMemAllocTypeVisible.
        bool ok = false;
        if (rangeStart >= lowerEnd || rangeStart < mcBase) {
            if (gOrgAllocNonContigType) {
                auto origType = reinterpret_cast<AllocNonContigTypeFn>(gOrgAllocNonContigType);
                ok = origType(hwMem, elem, size, align, kAmdMemAllocTypeVisible,
                              reserve, contiguous, blockSize, 0u, 0u);
            } else {
                ok = orig(hwMem, elem, size, align, mcBase, plan.real_uma_bytes,
                          reserve, contiguous, blockSize, originator, opType);
            }
        } else {
            if (rangeSize > (lowerEnd - rangeStart)) {
                rangeSize = lowerEnd - rangeStart;
            }
            ok = orig(hwMem, elem, size, align, rangeStart, rangeSize,
                      reserve, contiguous, blockSize, originator, opType);
        }
        if (!ok) {
            GapuVtrim::triggerSoon();
        }
        return ok;
    }

    bool ok = orig(hwMem, elem, size, align, rangeStart, rangeSize,
                   reserve, contiguous, blockSize, originator, opType);
    if (!ok) {
        GapuVtrim::triggerSoon();
        // Dual-pool fallback: if an upper Mechanism B allocation failed, retry lower real UMA
        // via kAmdMemAllocTypeVisible (preserving hwMem+0x38 reserved start).
        if (rangeStart >= lowerEnd && gOrgAllocNonContigType) {
            auto origType = reinterpret_cast<AllocNonContigTypeFn>(gOrgAllocNonContigType);
            ok = origType(hwMem, elem, size, align, kAmdMemAllocTypeVisible,
                          reserve, contiguous, blockSize, 0u, 0u);
        }
    }
    return ok;
}

bool hookAllocNonContigType(void *hwMem, void *elem,
                            uint64_t size, uint64_t align,
                            uint32_t allocType,
                            bool reserve, bool contiguous,
                            uint64_t blockSize,
                            uint32_t originator, uint32_t opType) {
    auto orig = reinterpret_cast<AllocNonContigTypeFn>(gOrgAllocNonContigType);
    ThreadAllocNestScope nest;
    if (nest.nested) {
        return orig(hwMem, elem, size, align, allocType,
                    reserve, contiguous, blockSize, originator, opType);
    }

    uint64_t mcBase = 0;
    gapu_mem_plan_t plan {};
    if (!lookupOwnedHwMem(hwMem, &mcBase, &plan) || !plan.mech_b_enabled ||
        plan.real_uma_bytes == 0u) {
        return orig(hwMem, elem, size, align, allocType,
                    reserve, contiguous, blockSize, originator, opType);
    }

    // Use thread scanout context captured from allocPhysical (AMDHWMemory::allocate(type)
    // omits forwarding stack originator/opType slots).
    const bool isScanout = nest.scanout;
    if (isScanout && allocType != kAmdMemAllocTypeVisible) {
        allocType = kAmdMemAllocTypeVisible;
    }

    bool ok = orig(hwMem, elem, size, align, allocType,
                   reserve, contiguous, blockSize, originator, opType);
    if (!ok) {
        GapuVtrim::triggerSoon();
        // Non-scanout upper-pool failure -> safe fallback to CPU-visible lower real UMA.
        if (!isScanout && allocType == kAmdMemAllocTypeNonVisible) {
            ok = orig(hwMem, elem, size, align, kAmdMemAllocTypeVisible,
                      reserve, contiguous, blockSize, originator, opType);
        }
    }
    return ok;
}

bool hookAllocLargeBlocks(void *hwMem, void *elem,
                          uint64_t size, uint64_t align,
                          uint64_t minBlockSize,
                          uint32_t originator, uint32_t opType,
                          bool strictUpperOnly) {
    auto orig = reinterpret_cast<AllocLargeBlocksFn>(gOrgAllocLargeBlocks);
    ThreadAllocNestScope nest;
    if (nest.nested) {
        return orig(hwMem, elem, size, align, minBlockSize, originator, opType, strictUpperOnly);
    }

    uint64_t mcBase = 0;
    gapu_mem_plan_t plan {};
    if (!lookupOwnedHwMem(hwMem, &mcBase, &plan) || !plan.mech_b_enabled ||
        plan.real_uma_bytes == 0u) {
        return orig(hwMem, elem, size, align, minBlockSize, originator, opType, strictUpperOnly);
    }

    // originator is passed in register r9d to allocateLargeBlocks (always initialized).
    const bool isScanout = nest.scanout || (originator == kAmdOpOriginatorDisplay);
    if (isScanout) {
        // allocateLargeBlocks targets allocType=1 (upper pool); redirect scanout to lower real UMA.
        if (gOrgAllocNonContigType) {
            auto origType = reinterpret_cast<AllocNonContigTypeFn>(gOrgAllocNonContigType);
            bool ok = origType(hwMem, elem, size, align, kAmdMemAllocTypeVisible,
                               false, true, 0u, originator, opType);
            if (!ok && minBlockSize > 0u) {
                ok = origType(hwMem, elem, size, align, kAmdMemAllocTypeVisible,
                              false, false, minBlockSize, originator, opType);
            }
            if (!ok) {
                GapuVtrim::triggerSoon();
            }
            return ok;
        }
    }

    bool ok = orig(hwMem, elem, size, align, minBlockSize, originator, opType, strictUpperOnly);
    if (!ok) {
        GapuVtrim::triggerSoon();
        // Dual-pool fallback: if strictUpperOnly suppressed lower fallback, retry allowing lower pool.
        if (!isScanout && strictUpperOnly) {
            ok = orig(hwMem, elem, size, align, minBlockSize, originator, opType, false);
        }
        // Final non-contiguous fallback in lower real UMA if upper fragmented pools are full.
        if (!ok && !isScanout && gOrgAllocNonContigType && minBlockSize > 0u) {
            auto origType = reinterpret_cast<AllocNonContigTypeFn>(gOrgAllocNonContigType);
            ok = origType(hwMem, elem, size, align, kAmdMemAllocTypeVisible,
                          false, false, minBlockSize, originator, opType);
        }
    }
    return ok;
}

bool hookShouldAllocScanoutDcc(const void *resAddr, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    if (!GapuModePolicy::config().noGtt && isResourceOwnedByGapu(resAddr)) {
        return false;
    }
    return reinterpret_cast<ShouldAllocDccFn>(gOrgShouldAllocDcc)(resAddr, a, b, c, d);
}

uint32_t hookDetermineDccAllocBytes(void *resAddr, uint32_t inSize,
                                    uint32_t *outSize, const void *params) {
    if (!gDccEnabled && isResourceOwnedByGapu(resAddr)) {
        if (outSize) {
            *outSize = inSize;
        }
        return 0u;
    }
    return reinterpret_cast<DetermineDccAllocBytesFn>(gOrgDetermineDcc)(
        resAddr, inSize, outSize, params);
}

} // namespace

namespace GapuSharedRam {

bool init() {
    gMemLock = IOLockAlloc();
    memset(gHwMems, 0, sizeof(gHwMems));
    memset(gBuckets, 0, sizeof(gBuckets));
    memset(gThreadStates, 0, sizeof(gThreadStates));
    gHwMemCount = 0;
    gWiredBytes = 0;
    gWiredCount = 0;
    gDccEnabled = true;

    uint32_t dccArg = 1u;
    if (PE_parse_boot_argn("gapudcc", &dccArg, sizeof(dccArg))) {
        gDccEnabled = (dccArg != 0u);
    }
    return gMemLock != nullptr;
}

bool installX6000Hooks(KernelPatcher &patcher, size_t x6000Index) {
    // Always install DCC guards independently of Mechanism B ABI probing so gapudcc=0
    // works even in pure UMA mode.
    const GapuHookSpec dccSpecs[] = {
        {
            "__ZNK36AMDRadeonX6000_AMDAccelResourceAddr221shouldAllocScanoutDccEjjjj",
            reinterpret_cast<mach_vm_address_t>(hookShouldAllocScanoutDcc),
            &gOrgShouldAllocDcc, nullptr, nullptr, 0, GapuHookTier::Optional, "shared-ram"
        },
        {
            "__ZN36AMDRadeonX6000_AMDAccelResourceAddr240determineMaskMemoryAllocBytesForDccAddr2EjRjPK31_AMD_MASK_SURFACE_BUFFER_PARAMS",
            reinterpret_cast<mach_vm_address_t>(hookDetermineDccAllocBytes),
            &gOrgDetermineDcc, nullptr, nullptr, 0, GapuHookTier::Optional, "shared-ram"
        },
    };
    GapuResolveSummary dccSummary {};
    (void)GapuResolver::applyHooks(patcher, x6000Index, dccSpecs, arrsize(dccSpecs), &dccSummary);
    if (!gDccEnabled) {
        SYSLOG("gapu", "[mem] gapudcc=0 active (dcc_hook=%u)",
               gOrgDetermineDcc ? 1u : 0u);
    }

    // Dynamically probe AMDHWMemory and AMDAccelVidMemory layouts before routing.
    // On unrecognized macOS versions, gracefully degrade to pure UMA instead of panicking.
    mach_vm_address_t initVramAddr = patcher.solveSymbol(
        x6000Index, "__ZN26AMDRadeonX6000_AMDHWMemory12initVRAMInfoEv");
    mach_vm_address_t getSegAddr = patcher.solveSymbol(
        x6000Index, "__ZN32AMDRadeonX6000_AMDAccelVidMemory18getPhysicalSegmentEyPy");
    patcher.clearError();

    if (!initVramAddr || !getSegAddr ||
        !gapu_probe_hwmem_vram_layout(reinterpret_cast<const uint8_t *>(initVramAddr), 160u,
                                      &gHwMemLayout) ||
        !gapu_probe_vidmem_layout(reinterpret_cast<const uint8_t *>(getSegAddr), 96u,
                                  &gVidMemLayout)) {
        memset(&gHwMemLayout, 0, sizeof(gHwMemLayout));
        memset(&gVidMemLayout, 0, sizeof(gVidMemLayout));
        IOLog("GarnetAPU: [mem] shared-ram ABI probe failed — Mechanism B disabled (pure UMA)\n");
        return true;
    }
    SYSLOG("gapu", "[mem] probed ABI: hwMem=(hw:+0x%x tot:+0x%x vis:+0x%x mc:+0x%x) vidMem=(sz:+0x%x hwMem:+0x%x)",
           gHwMemLayout.hw_iface_off, gHwMemLayout.total_off, gHwMemLayout.visible_off,
           gHwMemLayout.mc_base_off, gVidMemLayout.size_off, gVidMemLayout.hw_mem_off);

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
            "__ZN32AMDRadeonX6000_AMDAccelVidMemory4freeEv",
            reinterpret_cast<mach_vm_address_t>(hookVidMemFree),
            &gOrgVidMemFree, nullptr, nullptr, 0, GapuHookTier::Optional, "shared-ram"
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
            "__ZN26AMDRadeonX6000_AMDHWMemory21allocateNonContiguousEP16AMDMemoryElementyyyybby15_eOP_ORIGINATOR9_eOP_TYPE",
            reinterpret_cast<mach_vm_address_t>(hookAllocNonContigRange),
            &gOrgAllocNonContigRng, nullptr, nullptr, 0, GapuHookTier::Optional, "shared-ram"
        },
        {
            "__ZN26AMDRadeonX6000_AMDHWMemory21allocateNonContiguousEP16AMDMemoryElementyy28_eAMD_MEMORY_ALLOCATION_TYPEbby15_eOP_ORIGINATOR9_eOP_TYPE",
            reinterpret_cast<mach_vm_address_t>(hookAllocNonContigType),
            &gOrgAllocNonContigType, nullptr, nullptr, 0, GapuHookTier::Optional, "shared-ram"
        },
        {
            "__ZN26AMDRadeonX6000_AMDHWMemory19allocateLargeBlocksEP16AMDMemoryElementyyy15_eOP_ORIGINATOR9_eOP_TYPEb",
            reinterpret_cast<mach_vm_address_t>(hookAllocLargeBlocks),
            &gOrgAllocLargeBlocks, nullptr, nullptr, 0, GapuHookTier::Optional, "shared-ram"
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

size_t snapshotBackedVidMemoriesForAccel(void *accelObj, void **outPtrs, size_t maxOut) {
    if (!accelObj || !outPtrs || maxOut == 0 || !gMemLock) {
        return 0;
    }
    size_t copied = 0;
    IOLockLock(gMemLock);
    for (size_t b = 0; b < kHashBuckets && copied < maxOut; ++b) {
        for (SysmemBackingNode *n = gBuckets[b]; n && copied < maxOut; n = n->next) {
            // Caller holds IOGraphicsAccelerator2::acceleratorLock() for accelObj; never call
            // OSObject::retain() on raw vidMemObj (avoids XNU refcount-0 resurrection panic).
            if (!n->dying && n->vidMemObj && (!n->accelObj || n->accelObj == accelObj)) {
                outPtrs[copied++] = n->vidMemObj;
            }
        }
    }
    IOLockUnlock(gMemLock);
    return copied;
}

bool isBackedVidMemoryAlive(void *vidMemObj) {
    if (!vidMemObj || !gMemLock) {
        return false;
    }
    IOLockLock(gMemLock);
    SysmemBackingNode *node = findBackingLocked(vidMemObj);
    const bool alive = (node != nullptr && !node->dying);
    IOLockUnlock(gMemLock);
    return alive;
}

bool isLowerUmaAddress(void *hwMem, uint64_t mcAddr) {
    if (!hwMem || gapu_is_tagged_sysmem_pa(mcAddr)) {
        return false;
    }
    uint64_t mcBase = 0;
    gapu_mem_plan_t plan {};
    if (!lookupOwnedHwMem(hwMem, &mcBase, &plan) || plan.real_uma_bytes == 0u) {
        return false;
    }
    const uint64_t umaEnd = mcBase + plan.real_uma_bytes;
    if (umaEnd < mcBase) {
        return false;
    }
    return mcAddr >= mcBase && mcAddr < umaEnd;
}

bool getUmaBounds(GapuDeviceRecord *rec, uint64_t *outMcBase, uint64_t *outRealUmaBytes) {
    if (!rec || !rec->hwMemObj) {
        return false;
    }
    uint64_t mcBase = 0;
    gapu_mem_plan_t plan {};
    if (!lookupOwnedHwMem(rec->hwMemObj, &mcBase, &plan) || plan.real_uma_bytes == 0u) {
        return false;
    }
    if (outMcBase) {
        *outMcBase = mcBase;
    }
    if (outRealUmaBytes) {
        *outRealUmaBytes = plan.real_uma_bytes;
    }
    return true;
}

} // namespace GapuSharedRam
