// SPDX-License-Identifier: MIT
#include "ih52_icm.hpp"

#include "gapu_dcn.h"
#include "gapu_ih52.h"
#include "gapu_ipdisc.h"
#include "gc_golden.hpp"

#include <Headers/kern_util.hpp>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <libkern/c++/OSObject.h>
#include <string.h>

// Lightweight OSObject owner passed to IOFilterInterruptEventSource.
class AMDGarnetAPUIh52Owner : public OSObject {
    OSDeclareDefaultStructors(AMDGarnetAPUIh52Owner)

public:
    size_t devIndex = 0;

    static AMDGarnetAPUIh52Owner *withIndex(size_t idx) {
        auto *obj = new AMDGarnetAPUIh52Owner;
        if (!obj) {
            return nullptr;
        }
        if (!obj->init()) {
            obj->release();
            return nullptr;
        }
        obj->devIndex = idx;
        return obj;
    }
};

OSDefineMetaClassAndStructors(AMDGarnetAPUIh52Owner, OSObject)

namespace {

constexpr uint32_t kRingBytes        = GAPU_IH52_RING_SIZE_DEFAULT;    // 64 KiB
constexpr uint32_t kRingMask         = kRingBytes - 1u;
constexpr uint32_t kWptrScratchOff   = kRingBytes;                     // +64 KiB
constexpr uint32_t kRingAllocBytes   = kRingBytes + 4096u;             // 68 KiB contiguous
constexpr uint32_t kMaxIvPerDrain    = GAPU_IH52_RING_ENTRIES_DEFAULT; // 2048 bounded cap
constexpr size_t   kMaxIcmSlots      = 128u;
constexpr size_t   kMaxDispatchBatch = 16u;
constexpr size_t   kMaxVblHeads      = 4u;
constexpr size_t   kMaxHpdPins       = GAPU_DCN_HPD_MAX_PINS;
constexpr int      kMaxIrqScanIndex  = 64;

// Indirect VRAM access registers (matching pci_owner.cpp for >BAR0 UMA IP Discovery TMR).
constexpr uint32_t kRegMmIndexByte      = 0x0000u;
constexpr uint32_t kRegMmDataByte       = 0x0004u;
constexpr uint32_t kRegMmIndexHiByte    = 0x0018u;
constexpr uint32_t kMmIndexVramMask     = 0x80000000u;
constexpr uint32_t kRegRccConfigMemsize = 0x0DE3u;
constexpr size_t   kIpDiscTmrTailOffset = 64u * 1024u;
constexpr size_t   kIpDiscTmrSize       = 10u * 1024u;

using AppleIcmCallbackFn = void (*)(void *context, void *refCon);

struct IcmSlot {
    bool               inUse;
    uint32_t           interruptId;
    uint32_t           subIndex;
    void              *aux;
    AppleIcmCallbackFn callback;
    void              *context;
};

struct DispatchItem {
    AppleIcmCallbackFn callback;
    void              *context;
};

struct VblListener {
    GapuIh52Icm::VblCb cb;
    void              *ctx;
};

struct HpdListener {
    GapuIh52Icm::HpdCb cb;
    void              *ctx;
};

struct DeviceIhState {
    GapuDeviceRecord               *rec;
    uint32_t                        osssysSeg0Base;
    IOBufferMemoryDescriptor       *ringDesc;
    uint8_t                        *ringVirt;
    uint64_t                        ringPhys;
    uint64_t                        wptrScratchPhys;
    uint32_t                        rptr;
    IOWorkLoop                     *workLoop;
    IOFilterInterruptEventSource   *irqSource;
    AMDGarnetAPUIh52Owner          *irqOwner;
    int                             msiIndex;
    bool                            hwActive;
    bool                            suspended;
    uint64_t                        ivCount;
    uint64_t                        overflowCount;
    GapuIh52Icm::TtlIcmCallbacks    callbacks;
    IcmSlot                         slots[kMaxIcmSlots];
};

IOLock                       *gStateLock       = nullptr;
IOLock                       *gSlotLock        = nullptr;
bool                          gInitialized     = false;
bool                          gStubMode        = false;
uint32_t                      gRegLogCount     = 0u;
uint32_t                      gStubDummyToken  = 0x47415055u;
DeviceIhState                 gDevStates[kGapuMaxDevices];
VblListener                   gVblListeners[kMaxVblHeads];
HpdListener                   gHpdListeners[kMaxHpdPins];
GapuIh52Icm::TtlIcmCallbacks  gFallbackCallbacks {};

bool ihRead32(DeviceIhState &st, uint32_t regDwordOff, uint32_t *outVal) {
    uint32_t byteOff = 0u;
    if (!st.rec || !gapu_ih52_reg_byte_offset(st.osssysSeg0Base, regDwordOff, &byteOff)) {
        return false;
    }
    return GapuPciOwner::readMmio32(*st.rec, byteOff, outVal);
}

bool ihWrite32(DeviceIhState &st, uint32_t regDwordOff, uint32_t val) {
    uint32_t byteOff = 0u;
    if (!st.rec || !gapu_ih52_reg_byte_offset(st.osssysSeg0Base, regDwordOff, &byteOff)) {
        return false;
    }
    return GapuPciOwner::writeMmio32(*st.rec, byteOff, val);
}

bool readVramViaMmIndex(GapuDeviceRecord &rec, uint64_t vramByteAddr, uint8_t *dst, size_t len) {
    if (!dst || (len & 3u) != 0u || (vramByteAddr & 3u) != 0u || !GapuPciOwner::ensureMmioMapped(rec)) {
        return false;
    }
    uint32_t savedIdx = 0u, savedHi = 0u;
    (void)GapuPciOwner::readMmio32(rec, kRegMmIndexByte, &savedIdx);
    (void)GapuPciOwner::readMmio32(rec, kRegMmIndexHiByte, &savedHi);

    uint32_t lastHi = 0xFFFFFFFFu;
    auto *out32 = reinterpret_cast<uint32_t *>(dst);
    const size_t dwords = len / 4u;
    bool ok = true;
    for (size_t i = 0; i < dwords; ++i) {
        const uint64_t pos = vramByteAddr + (static_cast<uint64_t>(i) * 4u);
        const uint32_t lo  = static_cast<uint32_t>(pos & 0x7FFFFFFFu) | kMmIndexVramMask;
        const uint32_t hi  = static_cast<uint32_t>(pos >> 31);
        if (hi != lastHi) {
            if (!GapuPciOwner::writeMmio32(rec, kRegMmIndexHiByte, hi)) {
                ok = false;
                break;
            }
            lastHi = hi;
        }
        if (!GapuPciOwner::writeMmio32(rec, kRegMmIndexByte, lo) ||
            !GapuPciOwner::readMmio32(rec, kRegMmDataByte, &out32[i])) {
            ok = false;
            break;
        }
    }

    (void)GapuPciOwner::writeMmio32(rec, kRegMmIndexHiByte, savedHi);
    (void)GapuPciOwner::writeMmio32(rec, kRegMmIndexByte, savedIdx);
    return ok;
}

uint32_t discoverOsssysSeg0Base(GapuDeviceRecord &rec) {
    if (!rec.pci) {
        return 0u;
    }

    IODeviceMemory *bar0 = rec.pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
    if (!bar0) {
        return 0u;
    }
    const uint64_t bar0Size = static_cast<uint64_t>(bar0->getLength());

    uint32_t memsizeMB = rec.configMemsizeMB;
    if (memsizeMB == 0u) {
        (void)GapuPciOwner::readMmio32(rec, kRegRccConfigMemsize * 4u, &memsizeMB);
    }

    uint64_t vramBytes = static_cast<uint64_t>(memsizeMB) << 20;
    if (vramBytes == 0u) {
        vramBytes = bar0Size;
    }
    if (vramBytes < kIpDiscTmrTailOffset) {
        return 0u;
    }

    auto *buf = static_cast<uint8_t *>(IOMalloc(kIpDiscTmrSize));
    if (!buf) {
        return 0u;
    }
    memset(buf, 0, kIpDiscTmrSize);

    const uint64_t tmrOff = vramBytes - kIpDiscTmrTailOffset;
    bool haveRaw = false;
    if (tmrOff + kIpDiscTmrSize <= bar0Size) {
        if (IOMemoryMap *tmrMap = bar0->createMappingInTask(
                kernel_task, 0, kIOMapAnywhere | kIOMapWriteCombineCache | kIOMapReadOnly,
                tmrOff, kIpDiscTmrSize)) {
            const auto *src = reinterpret_cast<const volatile uint8_t *>(tmrMap->getVirtualAddress());
            for (size_t i = 0; i < kIpDiscTmrSize; ++i) {
                buf[i] = src[i];
            }
            tmrMap->release();
            haveRaw = true;
        }
    } else {
        haveRaw = readVramViaMmIndex(rec, tmrOff, buf, kIpDiscTmrSize);
    }

    uint32_t osssysBase = 0u;
    if (haveRaw) {
        gapu_ipdisc_view_t view {};
        gapu_ip_entry_t ip {};
        if (gapu_ipdisc_parse(buf, kIpDiscTmrSize, &view) == GAPU_IPDISC_OK &&
            gapu_ipdisc_find_ip(buf, kIpDiscTmrSize, &view, GAPU_HWID_OSSSYS, 0u, &ip) == GAPU_IPDISC_OK &&
            ip.num_bases > 0u) {
            osssysBase = ip.bases[0];
        }
    }

    IOFree(buf, kIpDiscTmrSize);
    return osssysBase;
}

void flushRingBufferLines(const uint8_t *ringVirt) {
    if (!ringVirt) {
        return;
    }
    for (uint32_t off = 0u; off < kRingBytes; off += 64u) {
        GapuGcGolden::flushCacheLine(ringVirt + off);
    }
}

bool programIhHardwareRing(DeviceIhState &st, bool enable) {
    if (!st.rec || st.osssysSeg0Base == 0u || !st.ringVirt || st.ringPhys == 0u) {
        return false;
    }

    if (!enable) {
        uint32_t cntl = 0u;
        if (ihRead32(st, GAPU_REG_IH_RB_CNTL, &cntl)) {
            cntl &= ~(GAPU_IH_RB_CNTL_ENABLE | GAPU_IH_RB_CNTL_ENABLE_INTR);
            (void)ihWrite32(st, GAPU_REG_IH_RB_CNTL, cntl);
        }
        // Wait briefly for in-flight writes to settle, then clear pointers.
        IODelay(50u);
        (void)ihWrite32(st, GAPU_REG_IH_RB_RPTR, 0u);
        (void)ihWrite32(st, GAPU_REG_IH_RB_WPTR, 0u);
        st.rptr = 0u;
        return true;
    }

    uint32_t baseLo = 0u, baseHi = 0u;
    uint32_t cntlDisabled = 0u, cntlEnabled = 0u;
    if (!gapu_ih52_encode_ring_base(st.ringPhys, &baseLo, &baseHi) ||
        !gapu_ih52_build_rb_cntl(kRingBytes, false, false, false, &cntlDisabled) ||
        !gapu_ih52_build_rb_cntl(kRingBytes, true, true, false, &cntlEnabled)) {
        return false;
    }

    // Quiesce primary and secondary IH rings before reprogramming base/pointers.
    (void)ihWrite32(st, GAPU_REG_IH_RB_CNTL, cntlDisabled);
    (void)ihWrite32(st, GAPU_REG_IH_RB_CNTL_RING1, GAPU_IH_RB_CNTL_RING_DISABLED);
    (void)ihWrite32(st, GAPU_REG_IH_RB_CNTL_RING2, GAPU_IH_RB_CNTL_RING_DISABLED);

    memset(st.ringVirt, 0, kRingAllocBytes);
    flushRingBufferLines(st.ringVirt);
    GapuGcGolden::flushCacheLine(st.ringVirt + kWptrScratchOff);

    // Program 44-bit ring base and owned WPTR scratch address (even though we always read MMIO WPTR).
    if (!ihWrite32(st, GAPU_REG_IH_RB_BASE, baseLo) ||
        !ihWrite32(st, GAPU_REG_IH_RB_BASE_HI, baseHi) ||
        !ihWrite32(st, GAPU_REG_IH_RB_WPTR_ADDR_LO, static_cast<uint32_t>(st.wptrScratchPhys & 0xFFFFFFFFu)) ||
        !ihWrite32(st, GAPU_REG_IH_RB_WPTR_ADDR_HI, static_cast<uint32_t>(st.wptrScratchPhys >> 32)) ||
        !ihWrite32(st, GAPU_REG_IH_DOORBELL_RPTR, 0u) ||
        !ihWrite32(st, GAPU_REG_IH_RB_RPTR, 0u) ||
        !ihWrite32(st, GAPU_REG_IH_RB_WPTR, 0u)) {
        return false;
    }

    // Configure IH_CNTL high-water mark (matches Apple Navi 2 OSSSYS 5.x init).
    uint32_t ihCntl = 0u;
    if (ihRead32(st, GAPU_REG_IH_CNTL, &ihCntl)) {
        ihCntl = (ihCntl & 0xFE0FFFFFu) + 0x01000000u;
        (void)ihWrite32(st, GAPU_REG_IH_CNTL, ihCntl);
    }

    // Clear any stale overflow flag and enable RB + MSI interrupt delivery.
    st.rptr = 0u;
    if (!ihWrite32(st, GAPU_REG_IH_RB_CNTL, cntlEnabled | GAPU_IH_RB_CNTL_WPTR_OVERFLOW_CLEAR)) {
        return false;
    }
    return ihWrite32(st, GAPU_REG_IH_RB_CNTL, cntlEnabled);
}

int findPciMsiInterruptIndex(IOPCIDevice *pci) {
    if (!pci) {
        return -1;
    }
    int fallbackIndex = -1;
    for (int idx = 0; idx < kMaxIrqScanIndex; ++idx) {
        int intType = 0;
        IOReturn rc = pci->getInterruptType(idx, &intType);
        if (rc != kIOReturnSuccess) {
            break;
        }
        if ((intType & kIOInterruptTypePCIMessaged) != 0) {
            return idx;
        }
        if (fallbackIndex < 0) {
            fallbackIndex = idx;
        }
    }
    return fallbackIndex;
}

void dispatchDecodedIv(DeviceIhState &st, const gapu_ih52_iv_t &iv) {
    // 1. Dispatch DCN VBLANK to Track 3 Mode 3 listener (snapshot under lock, invoke unlocked).
    uint32_t vblHead = 0u;
    if (gapu_ih52_iv_to_vbl_head(&iv, &vblHead) && vblHead < kMaxVblHeads && gSlotLock) {
        GapuIh52Icm::VblCb vblCb = nullptr;
        void *vblCtx = nullptr;
        IOLockLock(gSlotLock);
        vblCb  = gVblListeners[vblHead].cb;
        vblCtx = gVblListeners[vblHead].ctx;
        IOLockUnlock(gSlotLock);
        if (vblCb != nullptr) {
            vblCb(vblHead, vblCtx);
        }
    }

    // 1b. Dispatch DCN 3.1.5 / 3.1.6 HPD to Track 3 Mode 3 listener (snapshot under lock, invoke unlocked).
    uint32_t hpdIdx = 0u;
    bool isRxPulse = false;
    if (gapu_dcn_hpd_decode_iv(iv.client_id, iv.src_id, iv.src_data[0], &hpdIdx, &isRxPulse) &&
        hpdIdx < kMaxHpdPins && gSlotLock) {
        GapuIh52Icm::HpdCb hpdCb = nullptr;
        void *hpdCtx = nullptr;
        IOLockLock(gSlotLock);
        hpdCb  = gHpdListeners[hpdIdx].cb;
        hpdCtx = gHpdListeners[hpdIdx].ctx;
        IOLockUnlock(gSlotLock);
        if (hpdCb != nullptr) {
            hpdCb(hpdIdx, isRxPulse, hpdCtx);
        }
    }

    // 2. Map IV to 0..2 Apple TTL interruptIds and snapshot matching callbacks.
    uint32_t appleIds[2] = { 0u, 0u };
    const size_t idCount = gapu_ih52_iv_to_apple_irqs(&iv, appleIds);
    if (idCount == 0u || !gSlotLock) {
        return;
    }

    DispatchItem batch[kMaxDispatchBatch];
    size_t batchCount = 0u;

    IOLockLock(gSlotLock);
    for (size_t s = 0u; s < kMaxIcmSlots && batchCount < kMaxDispatchBatch; ++s) {
        const IcmSlot &slot = st.slots[s];
        if (!slot.inUse || !slot.callback) {
            continue;
        }
        bool matched = false;
        for (size_t k = 0u; k < idCount; ++k) {
            if (slot.interruptId == appleIds[k]) {
                matched = true;
                break;
            }
        }
        if (matched) {
            batch[batchCount].callback = slot.callback;
            batch[batchCount].context  = slot.context;
            batchCount++;
        }
    }
    IOLockUnlock(gSlotLock);

    // Invoke Apple ICM callbacks outside all locks (verified ABI: callback(context, nullptr)).
    for (size_t i = 0u; i < batchCount; ++i) {
        batch[i].callback(batch[i].context, nullptr);
    }
}

bool ih52InterruptFilter(OSObject *owner, IOFilterInterruptEventSource * /*sender*/) {
    auto *ihOwner = OSDynamicCast(AMDGarnetAPUIh52Owner, owner);
    if (!ihOwner || ihOwner->devIndex >= kGapuMaxDevices) {
        return false;
    }
    DeviceIhState &st = gDevStates[ihOwner->devIndex];
    if (!__atomic_load_n(&st.hwActive, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&st.suspended, __ATOMIC_ACQUIRE)) {
        return false;
    }

    // Bare-metal APU coherency requirement: ALWAYS read MMIO IH_RB_WPTR directly.
    uint32_t wptr = 0u;
    if (!ihRead32(st, GAPU_REG_IH_RB_WPTR, &wptr) || wptr == 0xFFFFFFFFu) {
        return false;
    }
    if ((wptr & GAPU_IH_RB_WPTR_OVERFLOW_BIT) != 0u) {
        return true;
    }
    const uint32_t maskedWptr = (wptr & kRingMask) & ~(GAPU_IH52_IV_BYTES - 1u);
    const uint32_t curRptr = __atomic_load_n(&st.rptr, __ATOMIC_RELAXED);
    return maskedWptr != curRptr;
}

void ih52InterruptAction(OSObject *owner, IOInterruptEventSource * /*sender*/, int /*count*/) {
    auto *ihOwner = OSDynamicCast(AMDGarnetAPUIh52Owner, owner);
    if (!ihOwner || ihOwner->devIndex >= kGapuMaxDevices) {
        return;
    }
    DeviceIhState &st = gDevStates[ihOwner->devIndex];
    if (!__atomic_load_n(&st.hwActive, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&st.suspended, __ATOMIC_ACQUIRE) ||
        !st.ringVirt) {
        return;
    }

    uint32_t wptr = 0u;
    if (!ihRead32(st, GAPU_REG_IH_RB_WPTR, &wptr) || wptr == 0xFFFFFFFFu) {
        return;
    }

    if ((wptr & GAPU_IH_RB_WPTR_OVERFLOW_BIT) != 0u) {
        st.overflowCount++;
        uint32_t cntl = 0u;
        if (ihRead32(st, GAPU_REG_IH_RB_CNTL, &cntl)) {
            (void)ihWrite32(st, GAPU_REG_IH_RB_CNTL, cntl | GAPU_IH_RB_CNTL_WPTR_OVERFLOW_CLEAR);
            (void)ihWrite32(st, GAPU_REG_IH_RB_CNTL, cntl & ~GAPU_IH_RB_CNTL_WPTR_OVERFLOW_CLEAR);
        }
        // Re-sync rptr to current masked wptr after overflow to avoid parsing torn slots.
        const uint32_t synced = (wptr & kRingMask) & ~(GAPU_IH52_IV_BYTES - 1u);
        __atomic_store_n(&st.rptr, synced, __ATOMIC_RELEASE);
        (void)ihWrite32(st, GAPU_REG_IH_RB_RPTR, synced);
        return;
    }

    uint32_t targetWptr = (wptr & kRingMask) & ~(GAPU_IH52_IV_BYTES - 1u);
    uint32_t curRptr    = __atomic_load_n(&st.rptr, __ATOMIC_RELAXED);
    uint32_t drained    = 0u;

    while (curRptr != targetWptr && drained < kMaxIvPerDrain) {
        const uint8_t *entryPtr = st.ringVirt + curRptr;
        // Bare-metal APU coherency requirement: clflush each 32-byte IV cache line before read.
        GapuGcGolden::flushCacheLine(entryPtr);

        uint8_t localBytes[GAPU_IH52_IV_BYTES];
        memcpy(localBytes, entryPtr, sizeof(localBytes));

        curRptr = (curRptr + GAPU_IH52_IV_BYTES) & kRingMask;
        __atomic_store_n(&st.rptr, curRptr, __ATOMIC_RELEASE);
        (void)ihWrite32(st, GAPU_REG_IH_RB_RPTR, curRptr);
        st.ivCount++;
        drained++;

        gapu_ih52_iv_t iv {};
        if (gapu_ih52_decode_iv_bytes(localBytes, &iv)) {
            dispatchDecodedIv(st, iv);
        }

        if (curRptr == targetWptr) {
            uint32_t freshWptr = 0u;
            if (!ihRead32(st, GAPU_REG_IH_RB_WPTR, &freshWptr) ||
                freshWptr == 0xFFFFFFFFu ||
                (freshWptr & GAPU_IH_RB_WPTR_OVERFLOW_BIT) != 0u) {
                break;
            }
            targetWptr = (freshWptr & kRingMask) & ~(GAPU_IH52_IV_BYTES - 1u);
        }
    }
}

DeviceIhState *findOrAllocStateLocked(GapuDeviceRecord *rec, size_t *outIdx) {
    if (!rec) {
        return nullptr;
    }
    for (size_t i = 0u; i < kGapuMaxDevices; ++i) {
        if (gDevStates[i].rec == rec) {
            if (outIdx) {
                *outIdx = i;
            }
            return &gDevStates[i];
        }
    }
    for (size_t i = 0u; i < kGapuMaxDevices; ++i) {
        if (gDevStates[i].rec == nullptr) {
            gDevStates[i].rec      = rec;
            gDevStates[i].msiIndex = -1;
            if (outIdx) {
                *outIdx = i;
            }
            return &gDevStates[i];
        }
    }
    return nullptr;
}

IOReturn icmRegisterInterrupt(void *ctx, const void *in, void **out) {
    if (!in || !out) {
        return kIOReturnBadArgument;
    }

    const auto *req = static_cast<const GapuIh52Icm::IofbIcmRegisterInput *>(in);
    if (gRegLogCount < 16u) {
        gRegLogCount++;
        uint8_t client = 0u, src = 0u;
        const bool known = gapu_ih52_apple_irq_to_hw(req->interruptId, &client, &src);
        SYSLOG("gapu", "[ih52] icmRegisterInterrupt id=0x%08x sub=%u known=%d(c=0x%02x,s=0x%02x) stub=%d",
               req->interruptId, req->subIndex, known ? 1 : 0, client, src, gStubMode ? 1 : 0);
    }

    if (gStubMode || !ctx || ctx == &gStubDummyToken || !gSlotLock) {
        *out = &gStubDummyToken;
        return kIOReturnSuccess;
    }

    auto *st = static_cast<DeviceIhState *>(ctx);
    IOLockLock(gSlotLock);
    IcmSlot *freeSlot = nullptr;
    for (size_t i = 0u; i < kMaxIcmSlots; ++i) {
        if (!st->slots[i].inUse) {
            freeSlot = &st->slots[i];
            break;
        }
    }
    if (!freeSlot) {
        IOLockUnlock(gSlotLock);
        IOLog("GarnetAPU: [ih52] WARN: ICM slot table full (128 slots)\n");
        return kIOReturnNoResources;
    }

    freeSlot->inUse       = true;
    freeSlot->interruptId = req->interruptId;
    freeSlot->subIndex    = req->subIndex;
    freeSlot->aux         = req->aux;
    freeSlot->callback    = reinterpret_cast<AppleIcmCallbackFn>(req->callback);
    freeSlot->context     = req->context;
    IOLockUnlock(gSlotLock);

    *out = freeSlot;
    return kIOReturnSuccess;
}

IOReturn icmUnregisterInterrupt(void *ctx, void *const *in) {
    if (!in || !*in) {
        return kIOReturnBadArgument;
    }
    if (*in == &gStubDummyToken || gStubMode || !ctx || ctx == &gStubDummyToken || !gSlotLock) {
        return kIOReturnSuccess;
    }

    auto *st = static_cast<DeviceIhState *>(ctx);
    const uintptr_t ptr   = reinterpret_cast<uintptr_t>(*in);
    const uintptr_t begin = reinterpret_cast<uintptr_t>(&st->slots[0]);
    const uintptr_t end   = reinterpret_cast<uintptr_t>(&st->slots[kMaxIcmSlots]);
    if (ptr < begin || ptr >= end || ((ptr - begin) % sizeof(IcmSlot)) != 0u) {
        return kIOReturnBadArgument;
    }

    auto *slot = static_cast<IcmSlot *>(*in);
    IOLockLock(gSlotLock);
    memset(slot, 0, sizeof(*slot));
    IOLockUnlock(gSlotLock);
    return kIOReturnSuccess;
}

void initCallbackStructs() {
    gFallbackCallbacks.ctx                 = &gStubDummyToken;
    gFallbackCallbacks.registerInterrupt   = icmRegisterInterrupt;
    gFallbackCallbacks.unregisterInterrupt = icmUnregisterInterrupt;

    for (size_t i = 0u; i < kGapuMaxDevices; ++i) {
        gDevStates[i].callbacks.ctx                 = &gDevStates[i];
        gDevStates[i].callbacks.registerInterrupt   = icmRegisterInterrupt;
        gDevStates[i].callbacks.unregisterInterrupt = icmUnregisterInterrupt;
        gDevStates[i].msiIndex                      = -1;
    }
}

void teardownDeviceHwLocked(DeviceIhState &st) {
    __atomic_store_n(&st.hwActive, false, __ATOMIC_RELEASE);
    if (st.irqSource) {
        st.irqSource->disable();
        if (st.workLoop) {
            st.workLoop->removeEventSource(st.irqSource);
        }
        st.irqSource->release();
        st.irqSource = nullptr;
    }
    if (st.workLoop) {
        st.workLoop->release();
        st.workLoop = nullptr;
    }
    if (st.irqOwner) {
        st.irqOwner->release();
        st.irqOwner = nullptr;
    }
    if (st.ringDesc) {
        (void)programIhHardwareRing(st, false);
        st.ringDesc->complete(kIODirectionInOut);
        st.ringDesc->release();
        st.ringDesc = nullptr;
    }
    st.ringVirt        = nullptr;
    st.ringPhys        = 0u;
    st.wptrScratchPhys = 0u;
    st.rptr            = 0u;
    st.msiIndex        = -1;
}

} // namespace

namespace GapuIh52Icm {

bool init() {
    if (gInitialized) {
        return true;
    }
    gStateLock = IOLockAlloc();
    gSlotLock  = IOLockAlloc();
    if (!gStateLock || !gSlotLock) {
        return false;
    }
    memset(gDevStates, 0, sizeof(gDevStates));
    memset(gVblListeners, 0, sizeof(gVblListeners));
    memset(gHpdListeners, 0, sizeof(gHpdListeners));
    initCallbackStructs();

    gStubMode = checkKernelArgument("-gapunoih");
    gInitialized = true;
    if (gStubMode) {
        IOLog("GarnetAPU: [ih52] -gapunoih active — running in safe stub ICM mode\n");
    }
    return true;
}

bool isStubMode() {
    if (!gInitialized) {
        (void)init();
    }
    return gStubMode;
}

bool startForDevice(GapuDeviceRecord &rec) {
    if (!gInitialized && !init()) {
        return false;
    }
    if (rec.coreFailed || GapuPciOwner::isGlobalCoreFailed()) {
        return false;
    }
    if (gStubMode) {
        return true;
    }
    if (!rec.pci || !GapuPciOwner::ensureMmioMapped(rec)) {
        return false;
    }

    IOLockLock(gStateLock);
    size_t devIdx = 0u;
    DeviceIhState *st = findOrAllocStateLocked(&rec, &devIdx);
    if (!st) {
        IOLockUnlock(gStateLock);
        return false;
    }
    if (st->hwActive) {
        IOLockUnlock(gStateLock);
        return true;
    }

    if (st->osssysSeg0Base == 0u) {
        st->osssysSeg0Base = discoverOsssysSeg0Base(rec);
    }
    if (st->osssysSeg0Base == 0u) {
        IOLockUnlock(gStateLock);
        IOLog("GarnetAPU: [ih52] WARN: OSSSYS seg0 base unavailable — falling back to stub ICM\n");
        return false;
    }

    // Allocate physically contiguous 64 KiB IH ring + 4 KiB WPTR scratch page below 44-bit DMA limit.
    IOBufferMemoryDescriptor *desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task,
        kIODirectionInOut | kIOMemoryPhysicallyContiguous,
        kRingAllocBytes,
        GAPU_IH52_DMA_ADDR_MASK);
    if (!desc) {
        IOLockUnlock(gStateLock);
        IOLog("GarnetAPU: [ih52] ERROR: 44-bit DMA IH ring allocation failed\n");
        return false;
    }
    if (desc->prepare(kIODirectionInOut) != kIOReturnSuccess) {
        desc->release();
        IOLockUnlock(gStateLock);
        return false;
    }

    IOByteCount segLen = 0u;
    const uint64_t phys = static_cast<uint64_t>(desc->getPhysicalSegment(0u, &segLen));
    auto *virt = static_cast<uint8_t *>(desc->getBytesNoCopy());
    if (!virt || phys == 0u || segLen < kRingAllocBytes ||
        (phys & 0xFFu) != 0u || (phys + kRingAllocBytes - 1u) > GAPU_IH52_DMA_ADDR_MASK) {
        desc->complete(kIODirectionInOut);
        desc->release();
        IOLockUnlock(gStateLock);
        IOLog("GarnetAPU: [ih52] ERROR: IH ring DMA segment invalid (phys=0x%llx len=%llu)\n",
              static_cast<unsigned long long>(phys), static_cast<unsigned long long>(segLen));
        return false;
    }

    const int msiIdx = findPciMsiInterruptIndex(rec.pci);
    if (msiIdx < 0) {
        desc->complete(kIODirectionInOut);
        desc->release();
        IOLockUnlock(gStateLock);
        IOLog("GarnetAPU: [ih52] WARN: no PCI MSI/interrupt source found — falling back to stub ICM\n");
        return false;
    }

    IOWorkLoop *wl = IOWorkLoop::workLoop();
    AMDGarnetAPUIh52Owner *owner = AMDGarnetAPUIh52Owner::withIndex(devIdx);
    if (!wl || !owner) {
        if (wl) wl->release();
        if (owner) owner->release();
        desc->complete(kIODirectionInOut);
        desc->release();
        IOLockUnlock(gStateLock);
        return false;
    }

    IOFilterInterruptEventSource *irqSrc = IOFilterInterruptEventSource::filterInterruptEventSource(
        owner, ih52InterruptAction, ih52InterruptFilter, rec.pci, msiIdx);
    if (!irqSrc) {
        owner->release();
        wl->release();
        desc->complete(kIODirectionInOut);
        desc->release();
        IOLockUnlock(gStateLock);
        IOLog("GarnetAPU: [ih52] ERROR: IOFilterInterruptEventSource creation failed (idx=%d)\n", msiIdx);
        return false;
    }

    if (wl->addEventSource(irqSrc) != kIOReturnSuccess) {
        irqSrc->release();
        owner->release();
        wl->release();
        desc->complete(kIODirectionInOut);
        desc->release();
        IOLockUnlock(gStateLock);
        return false;
    }

    st->ringDesc        = desc;
    st->ringVirt        = virt;
    st->ringPhys        = phys;
    st->wptrScratchPhys = phys + kWptrScratchOff;
    st->workLoop        = wl;
    st->irqOwner        = owner;
    st->irqSource       = irqSrc;
    st->msiIndex        = msiIdx;
    st->suspended       = false;

    if (!programIhHardwareRing(*st, true)) {
        teardownDeviceHwLocked(*st);
        IOLockUnlock(gStateLock);
        IOLog("GarnetAPU: [ih52] ERROR: failed to program OSSSYS IH 5.2 registers\n");
        return false;
    }

    __atomic_store_n(&st->hwActive, true, __ATOMIC_RELEASE);
    irqSrc->enable();
    IOLockUnlock(gStateLock);

    IOLog("GarnetAPU: [ih52] started HW ICM osssys0=0x%x ring=0x%llx msiIdx=%d\n",
          st->osssysSeg0Base, static_cast<unsigned long long>(phys), msiIdx);
    SYSLOG("gapu", "[ih52] started HW ICM osssys0=0x%x ringPhys=0x%llx msiIdx=%d",
           st->osssysSeg0Base, static_cast<unsigned long long>(phys), msiIdx);
    return true;
}

void suspend(GapuDeviceRecord *rec) {
    if (!gInitialized || gStubMode || !gStateLock) {
        return;
    }
    IOLockLock(gStateLock);
    for (size_t i = 0u; i < kGapuMaxDevices; ++i) {
        DeviceIhState &st = gDevStates[i];
        if (!st.rec || !st.hwActive || st.suspended) {
            continue;
        }
        if (rec != nullptr && st.rec != rec) {
            continue;
        }
        __atomic_store_n(&st.suspended, true, __ATOMIC_RELEASE);
        if (st.irqSource) {
            st.irqSource->disable();
        }
        (void)programIhHardwareRing(st, false);
        SYSLOG("gapu", "[ih52] suspended HW ring (dev=%zu ivs=%llu ovf=%llu)",
               i, static_cast<unsigned long long>(st.ivCount),
               static_cast<unsigned long long>(st.overflowCount));
    }
    IOLockUnlock(gStateLock);
}

void resume(GapuDeviceRecord *rec) {
    if (!gInitialized || gStubMode || !gStateLock) {
        return;
    }
    IOLockLock(gStateLock);
    for (size_t i = 0u; i < kGapuMaxDevices; ++i) {
        DeviceIhState &st = gDevStates[i];
        if (!st.rec || !st.hwActive || !st.suspended) {
            continue;
        }
        if (rec != nullptr && st.rec != rec) {
            continue;
        }
        if (programIhHardwareRing(st, true)) {
            __atomic_store_n(&st.suspended, false, __ATOMIC_RELEASE);
            if (st.irqSource) {
                st.irqSource->enable();
            }
            SYSLOG("gapu", "[ih52] resumed HW ring (dev=%zu osssys0=0x%x)", i, st.osssysSeg0Base);
        } else {
            IOLog("GarnetAPU: [ih52] WARN: resume reprogram failed (dev=%zu)\n", i);
        }
    }
    IOLockUnlock(gStateLock);
}

TtlIcmCallbacks *getIcmCallbacks(GapuDeviceRecord *rec) {
    if (!gInitialized && !init()) {
        return &gFallbackCallbacks;
    }
    if (gStubMode || !rec || !gStateLock) {
        return &gFallbackCallbacks;
    }
    IOLockLock(gStateLock);
    DeviceIhState *st = findOrAllocStateLocked(rec, nullptr);
    IOLockUnlock(gStateLock);
    return st ? &st->callbacks : &gFallbackCallbacks;
}

bool registerVblListener(uint32_t headIdx, VblCb cb, void *ctx) {
    if (!gInitialized && !init()) {
        return false;
    }
    if (headIdx >= kMaxVblHeads || !cb || !gSlotLock) {
        return false;
    }
    IOLockLock(gSlotLock);
    gVblListeners[headIdx].cb  = cb;
    gVblListeners[headIdx].ctx = ctx;
    IOLockUnlock(gSlotLock);
    return true;
}

void unregisterVblListener(uint32_t headIdx) {
    if (!gInitialized || headIdx >= kMaxVblHeads || !gSlotLock) {
        return;
    }
    IOLockLock(gSlotLock);
    gVblListeners[headIdx].cb  = nullptr;
    gVblListeners[headIdx].ctx = nullptr;
    IOLockUnlock(gSlotLock);
}

bool registerHpdListener(uint32_t hpdIdx, HpdCb cb, void *ctx) {
    if (!gInitialized && !init()) {
        return false;
    }
    if (hpdIdx >= kMaxHpdPins || !cb || !gSlotLock) {
        return false;
    }
    IOLockLock(gSlotLock);
    gHpdListeners[hpdIdx].cb  = cb;
    gHpdListeners[hpdIdx].ctx = ctx;
    IOLockUnlock(gSlotLock);
    return true;
}

void unregisterHpdListener(uint32_t hpdIdx) {
    if (!gInitialized || hpdIdx >= kMaxHpdPins || !gSlotLock) {
        return;
    }
    IOLockLock(gSlotLock);
    gHpdListeners[hpdIdx].cb  = nullptr;
    gHpdListeners[hpdIdx].ctx = nullptr;
    IOLockUnlock(gSlotLock);
}

static IOReturn noopBarrierAction(OSObject *, void *, void *, void *, void *) {
    return kIOReturnSuccess;
}

void syncWorkLoopBarrier() {
    if (!gInitialized || gStubMode || !gStateLock) {
        return;
    }
    IOWorkLoop *loops[kGapuMaxDevices] {};
    size_t count = 0u;
    IOLockLock(gStateLock);
    for (size_t i = 0u; i < kGapuMaxDevices; ++i) {
        if (gDevStates[i].hwActive && gDevStates[i].workLoop) {
            gDevStates[i].workLoop->retain();
            loops[count++] = gDevStates[i].workLoop;
        }
    }
    IOLockUnlock(gStateLock);

    for (size_t i = 0u; i < count; ++i) {
        if (!loops[i]->inGate()) {
            (void)loops[i]->runAction(noopBarrierAction, nullptr, nullptr, nullptr, nullptr, nullptr);
        }
        loops[i]->release();
    }
}

} // namespace GapuIh52Icm
