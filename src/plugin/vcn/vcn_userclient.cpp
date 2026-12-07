// SPDX-License-Identifier: MIT
#include "vcn_userclient.hpp"

#include "gapu_ipdisc.h"
#include "hw_ip/gc_golden.hpp"
#include "mode_policy.hpp"
#include "vcn3.hpp"

#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <string.h>

#define super IOUserClient
OSDefineMetaClassAndStructors(AMDGarnetAPUVcnUserClient, IOUserClient);

namespace {

constexpr size_t   kMsgBufBytes         = 16u * 1024u;
constexpr size_t   kIbBufBytes          = 4u * 1024u;
constexpr size_t   kFeedbackBufBytes    = 4u * 1024u;
constexpr size_t   kSessionCtxBufBytes  = 128u * 1024u;
constexpr size_t   kRingBufRingBytes    = 16u * 1024u; // 16 KiB power-of-two RBC ring
constexpr size_t   kRingBufFenceBytes   = 4u * 1024u;  // Dedicated 4 KiB private fence slot
constexpr size_t   kRingBufTotalBytes   = kRingBufRingBytes + kRingBufFenceBytes;
constexpr size_t   kBsStagingBufBytes   = 2u * 1024u * 1024u;
constexpr uint32_t kRingSizeDwords      = static_cast<uint32_t>(kRingBufRingBytes / sizeof(uint32_t));
constexpr uint32_t kMaxDmaSegments      = 64u;
constexpr uint32_t kCtrlSubmitTimeoutMs = 50u;
constexpr uint32_t kFrameSubmitTimeoutMs = 100u;

constexpr size_t   kIpDiscTmrTailOffset = 64u * 1024u;
constexpr size_t   kIpDiscTmrSize       = 10u * 1024u;
constexpr uint32_t kRegMmIndexByte      = 0x0000u;
constexpr uint32_t kRegMmDataByte       = 0x0004u;
constexpr uint32_t kRegMmIndexHiByte    = 0x0018u;
constexpr uint32_t kMmIndexVramMask     = 0x80000000u;

bool vcnMmioRead32(void *ctx, uint32_t regDwordOff, uint32_t *outVal) {
    auto *rec = static_cast<GapuDeviceRecord *>(ctx);
    if (!rec || !outVal || regDwordOff > (UINT32_MAX / 4u)) {
        return false;
    }
    return GapuPciOwner::readMmio32(*rec, regDwordOff * 4u, outVal);
}

bool vcnMmioWrite32(void *ctx, uint32_t regDwordOff, uint32_t val) {
    auto *rec = static_cast<GapuDeviceRecord *>(ctx);
    if (!rec || regDwordOff > (UINT32_MAX / 4u)) {
        return false;
    }
    return GapuPciOwner::writeMmio32(*rec, regDwordOff * 4u, val);
}

void vcnMmioDelayUs(void * /*ctx*/, uint32_t us) {
    if (us > 0u) {
        IODelay(us);
    }
}

bool readMmhubAgpAperture(GapuDeviceRecord        &rec,
                          uint32_t                 mmhubSeg1Base,
                          gapu_vcn_agp_aperture_t *outAgp) {
    if (!outAgp || mmhubSeg1Base == 0u || !GapuPciOwner::ensureMmioMapped(rec)) {
        return false;
    }
    memset(outAgp, 0, sizeof(*outAgp));
    return GapuPciOwner::readMmio32(rec, (mmhubSeg1Base + GAPU_MMHUB23_MMMC_VM_AGP_BASE) * 4u,
                                    &outAgp->agp_base) &&
           GapuPciOwner::readMmio32(rec, (mmhubSeg1Base + GAPU_MMHUB23_MMMC_VM_AGP_BOT) * 4u,
                                    &outAgp->agp_bot) &&
           GapuPciOwner::readMmio32(rec, (mmhubSeg1Base + GAPU_MMHUB23_MMMC_VM_AGP_TOP) * 4u,
                                    &outAgp->agp_top);
}

bool isValid44BitRange(uint64_t addr, uint64_t len) {
    if (addr == 0u || len == 0u) {
        return false;
    }
    if (addr > GAPU_VCN_DMA_ADDR_MASK) {
        return false;
    }
    if (len > (GAPU_VCN_DMA_ADDR_MASK - addr) + 1ULL) {
        return false;
    }
    return true;
}

void flushCpuRange(const void *ptr, size_t bytes) {
    if (!ptr || bytes == 0u) {
        return;
    }
    const auto *p = static_cast<const uint8_t *>(ptr);
    for (size_t off = 0u; off < bytes; off += 64u) {
        GapuGcGolden::flushCacheLine(p + off);
    }
    __asm__ __volatile__("sfence" : : : "memory");
}

void invalidateCpuLine(const void *ptr) {
    if (!ptr) {
        return;
    }
    GapuGcGolden::flushCacheLine(ptr);
    __asm__ __volatile__("lfence" : : : "memory");
}

GapuDeviceRecord *resolveOwnedDevice(IOService *provider) {
    if (GapuPciOwner::isGlobalCoreFailed()) {
        return nullptr;
    }
    if (provider) {
        if (auto *pci = OSDynamicCast(IOPCIDevice, provider)) {
            if (GapuDeviceRecord *rec = GapuPciOwner::findByPci(pci)) {
                return rec->coreFailed ? nullptr : rec;
            }
        }
        if (IORegistryEntry *parent = provider->getParentEntry(gIOServicePlane)) {
            if (auto *pci = OSDynamicCast(IOPCIDevice, parent)) {
                if (GapuDeviceRecord *rec = GapuPciOwner::findByPci(pci)) {
                    return rec->coreFailed ? nullptr : rec;
                }
            }
        }
    }
    return GapuPciOwner::getPrimaryDevice();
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

uint32_t packVcnIpVersion(const GapuDeviceRecord *rec) {
    if (!rec || !rec->profile) {
        return 0x00030102u;
    }
    return (static_cast<uint32_t>(rec->profile->vcn.major) << 16) |
           (static_cast<uint32_t>(rec->profile->vcn.minor) << 8) |
           static_cast<uint32_t>(rec->profile->vcn.rev);
}

} // namespace

/* ===================== Static Dispatch Table ===================== */

const IOExternalMethodDispatch AMDGarnetAPUVcnUserClient::sMethods[GAPU_VCN_SEL_COUNT] = {
    /* 0: GetCaps */
    {
        &AMDGarnetAPUVcnUserClient::sGetCaps,
        0u,
        0u,
        0u,
        sizeof(gapu_vcn_caps_out_t),
    },
    /* 1: CreateSession */
    {
        &AMDGarnetAPUVcnUserClient::sCreateSession,
        0u,
        sizeof(gapu_vcn_create_session_in_t),
        0u,
        sizeof(gapu_vcn_create_session_out_t),
    },
    /* 2: DestroySession */
    {
        &AMDGarnetAPUVcnUserClient::sDestroySession,
        0u,
        sizeof(gapu_vcn_destroy_session_in_t),
        0u,
        0u,
    },
    /* 3: RegisterBuffer */
    {
        &AMDGarnetAPUVcnUserClient::sRegisterBuffer,
        0u,
        sizeof(gapu_vcn_register_buffer_in_t),
        0u,
        sizeof(gapu_vcn_register_buffer_out_t),
    },
    /* 4: UnregisterBuffer */
    {
        &AMDGarnetAPUVcnUserClient::sUnregisterBuffer,
        0u,
        sizeof(gapu_vcn_unregister_buffer_in_t),
        0u,
        0u,
    },
    /* 5: SubmitDecodeFrame */
    {
        &AMDGarnetAPUVcnUserClient::sSubmitFrame,
        0u,
        sizeof(gapu_vcn_submit_frame_in_t),
        0u,
        sizeof(gapu_vcn_submit_frame_out_t),
    },
    /* 6: WaitFence */
    {
        &AMDGarnetAPUVcnUserClient::sWaitFence,
        0u,
        sizeof(gapu_vcn_wait_fence_in_t),
        0u,
        sizeof(gapu_vcn_wait_fence_out_t),
    },
};

/* ===================== Static Enablement & Factory ===================== */

bool AMDGarnetAPUVcnUserClient::isMediaExtEnabled(const GapuDeviceRecord *rec) {
    if (checkKernelArgument("-gapunomediaext") || checkKernelArgument("-gapunovcn")) {
        return false;
    }
    if (GapuModePolicy::config().bootArgOff || GapuModePolicy::config().noVcn ||
        GapuModePolicy::config().recoveryOrInstaller) {
        return false;
    }
    if (!rec || !rec->vcnHealthy || rec->coreFailed || GapuPciOwner::isGlobalCoreFailed()) {
        return false;
    }
    return true;
}

IOReturn AMDGarnetAPUVcnUserClient::createUserClient(IOService     *provider,
                                                     task_t         owningTask,
                                                     void          *securityID,
                                                     UInt32         type,
                                                     OSDictionary  *properties,
                                                     IOUserClient **handler) {
    if (type != GAPU_VCN_USERCLIENT_TYPE) {
        return kIOReturnUnsupported;
    }
    if (!provider || !handler) {
        return kIOReturnBadArgument;
    }

    GapuDeviceRecord *rec = resolveOwnedDevice(provider);
    if (!isMediaExtEnabled(rec)) {
        SYSLOG("gapu", "[vcn-uc] MediaExt userclient refused (disabled or VCN unhealthy)");
        return kIOReturnUnsupported;
    }

    AMDGarnetAPUVcnUserClient *client = OSTypeAlloc(AMDGarnetAPUVcnUserClient);
    if (!client) {
        return kIOReturnNoMemory;
    }
    if (!client->initWithTask(owningTask, securityID, type, properties)) {
        client->release();
        return kIOReturnBadArgument;
    }
    if (!client->attach(provider)) {
        client->release();
        return kIOReturnError;
    }
    if (!client->start(provider)) {
        client->detach(provider);
        client->release();
        return kIOReturnNotReady;
    }

    *handler = client;
    return kIOReturnSuccess;
}

/* ===================== Lifecycle ===================== */

bool AMDGarnetAPUVcnUserClient::initWithTask(task_t        owningTask,
                                             void         *securityToken,
                                             UInt32        type,
                                             OSDictionary *properties) {
    if (type != GAPU_VCN_USERCLIENT_TYPE || !owningTask) {
        return false;
    }
    if (!super::initWithTask(owningTask, securityToken, type, properties)) {
        return false;
    }
    owningTask_ = owningTask;
    closed_     = false;
    return true;
}

bool AMDGarnetAPUVcnUserClient::start(IOService *provider) {
    if (!super::start(provider)) {
        return false;
    }

    provider_ = provider;
    rec_      = resolveOwnedDevice(provider);
    if (!isMediaExtEnabled(rec_)) {
        return false;
    }

    clientLock_ = IOLockAlloc();
    sessions_   = static_cast<DecodeSession *>(IOMalloc(sizeof(DecodeSession) * GAPU_VCN_MAX_SESSIONS));
    buffers_    = static_cast<ClientBufferSlot *>(IOMalloc(sizeof(ClientBufferSlot) * GAPU_VCN_MAX_BUFFERS));
    scratch_    = static_cast<ParseScratch *>(IOMalloc(sizeof(ParseScratch)));

    if (!clientLock_ || !sessions_ || !buffers_ || !scratch_) {
        teardownAllResources();
        return false;
    }
    memset(sessions_, 0, sizeof(DecodeSession) * GAPU_VCN_MAX_SESSIONS);
    memset(buffers_, 0, sizeof(ClientBufferSlot) * GAPU_VCN_MAX_BUFFERS);
    memset(scratch_, 0, sizeof(ParseScratch));

    if (!allocKernelDmaBuffer(kMsgBufBytes, &msgBuf_) ||
        !allocKernelDmaBuffer(kIbBufBytes, &ibBuf_) ||
        !allocKernelDmaBuffer(kFeedbackBufBytes, &feedbackBuf_) ||
        !allocKernelDmaBuffer(kSessionCtxBufBytes, &sessionCtxBuf_) ||
        !allocKernelDmaBuffer(kRingBufTotalBytes, &ringBuf_) ||
        !allocKernelDmaBuffer(kBsStagingBufBytes, &bsStagingBuf_)) {
        SYSLOG("gapu", "[vcn-uc] failed to allocate 44-bit DMA command buffers");
        teardownAllResources();
        return false;
    }

    vcnSeg0Ready_ = discoverVcnSeg0Base();
    ringReady_    = false;
    if (vcnSeg0Ready_ && rec_) {
        IOLockLock(clientLock_);
        (void)ensureKernelBuffersMappedLocked();
        IOLockUnlock(clientLock_);
    }

    SYSLOG("gapu", "[vcn-uc] started (vcnSeg=0x%x mmhubSeg1=0x%x ringMc=0x%llx gart=%u ringReady=%u)",
           vcnSeg0Base_, mmhubSeg1Base_,
           static_cast<unsigned long long>(ringBuf_.gpuMcAddr),
           ringBuf_.mappedViaGart ? 1u : 0u,
           ringReady_ ? 1u : 0u);
    return true;
}

void AMDGarnetAPUVcnUserClient::stop(IOService *provider) {
    teardownAllResources();
    if (clientLock_) {
        IOLockLock(clientLock_);
        provider_ = nullptr;
        rec_      = nullptr;
        IOLockUnlock(clientLock_);
    } else {
        provider_ = nullptr;
        rec_      = nullptr;
    }
    super::stop(provider);
}

void AMDGarnetAPUVcnUserClient::free() {
    teardownAllResources();
    if (clientLock_) {
        IOLockFree(clientLock_);
        clientLock_ = nullptr;
    }
    super::free();
}

IOReturn AMDGarnetAPUVcnUserClient::clientClose() {
    teardownAllResources();
    terminate();
    return kIOReturnSuccess;
}

IOReturn AMDGarnetAPUVcnUserClient::clientDied() {
    return clientClose();
}

/* ===================== 44-Bit Kernel DMA Buffer Management ===================== */

bool AMDGarnetAPUVcnUserClient::allocKernelDmaBuffer(size_t byteSize, KernelDmaBuffer *outBuf) {
    if (!outBuf || byteSize == 0u) {
        return false;
    }
    memset(outBuf, 0, sizeof(*outBuf));

    IOBufferMemoryDescriptor *mem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task,
        kIODirectionInOut | kIOMemoryPhysicallyContiguous,
        static_cast<mach_vm_size_t>(byteSize),
        static_cast<mach_vm_address_t>(GAPU_VCN_DMA_ADDR_MASK));
    if (!mem) {
        return false;
    }
    if (mem->prepare(kIODirectionInOut) != kIOReturnSuccess) {
        mem->release();
        return false;
    }

    IODMACommand *dma = IODMACommand::withSpecification(
        kIODMACommandOutputHost64,
        GAPU_VCN_DMA_ADDR_BITS,
        static_cast<UInt64>(byteSize),
        IODMACommand::kMapped,
        static_cast<UInt64>(byteSize),
        256u);
    if (!dma) {
        mem->complete(kIODirectionInOut);
        mem->release();
        return false;
    }
    if (dma->setMemoryDescriptor(mem, true) != kIOReturnSuccess) {
        dma->release();
        mem->complete(kIODirectionInOut);
        mem->release();
        return false;
    }

    IODMACommand::Segment64 seg {};
    UInt64 offset  = 0u;
    UInt32 numSegs = 1u;
    IOReturn rc    = dma->gen64IOVMSegments(&offset, &seg, &numSegs);
    if (rc != kIOReturnSuccess || numSegs != 1u ||
        seg.fLength < byteSize || !isValid44BitRange(seg.fIOVMAddr, byteSize)) {
        dma->clearMemoryDescriptor(true);
        dma->release();
        mem->complete(kIODirectionInOut);
        mem->release();
        return false;
    }

    auto *cpu = static_cast<uint8_t *>(mem->getBytesNoCopy());
    if (!cpu) {
        dma->clearMemoryDescriptor(true);
        dma->release();
        mem->complete(kIODirectionInOut);
        mem->release();
        return false;
    }
    memset(cpu, 0, byteSize);

    outBuf->mem      = mem;
    outBuf->dmaCmd   = dma;
    outBuf->dmaAddr  = seg.fIOVMAddr;
    outBuf->cpuPtr   = cpu;
    outBuf->byteSize = byteSize;
    return true;
}

void AMDGarnetAPUVcnUserClient::freeKernelDmaBuffer(KernelDmaBuffer *buf) {
    if (!buf) {
        return;
    }
    if (buf->mappedViaGart && rec_ && buf->mem && buf->gpuMcAddr != 0u) {
        GapuVcn3::unmapBufferFromVmid0Gart(*rec_, buf->mem, buf->gpuMcAddr);
    }
    if (buf->dmaCmd) {
        buf->dmaCmd->clearMemoryDescriptor(true);
        buf->dmaCmd->release();
        buf->dmaCmd = nullptr;
    }
    if (buf->mem) {
        buf->mem->complete(kIODirectionInOut);
        buf->mem->release();
        buf->mem = nullptr;
    }
    buf->dmaAddr       = 0u;
    buf->gpuMcAddr     = 0u;
    buf->mappedViaGart = false;
    buf->cpuPtr        = nullptr;
    buf->byteSize      = 0u;
}

bool AMDGarnetAPUVcnUserClient::mapBufferToGpuMc(IOMemoryDescriptor *desc,
                                                 uint64_t            hostPhysAddr,
                                                 uint64_t            byteSize,
                                                 bool                readOnly,
                                                 uint64_t           *outGpuMcAddr,
                                                 bool               *outMappedViaGart) {
    if (outGpuMcAddr) {
        *outGpuMcAddr = 0u;
    }
    if (outMappedViaGart) {
        *outMappedViaGart = false;
    }
    if (!rec_ || !outGpuMcAddr || !outMappedViaGart || byteSize == 0u) {
        return false;
    }

    // 1. Prefer validated MMHUB MMMC_VM_AGP_BASE/BOT/TOP translation when active.
    const uint32_t mmhubSeg1 = (rec_->ipDiscReady && rec_->mmhubSeg1Base != 0u)
                                   ? rec_->mmhubSeg1Base
                                   : mmhubSeg1Base_;
    gapu_vcn_agp_aperture_t agp {};
    if (hostPhysAddr != 0u &&
        mmhubSeg1 != 0u &&
        readMmhubAgpAperture(*rec_, mmhubSeg1, &agp)) {
        uint64_t mcAddr = 0u;
        if (gapu_vcn_agp_translate(&agp, hostPhysAddr, byteSize, &mcAddr)) {
            *outGpuMcAddr     = mcAddr;
            *outMappedViaGart = false;
            return true;
        }
    }

    // 2. Fallback when AGP is unconfigured/disabled (e.g. Tahoe 25G332 default BOT=0xFFFFFF, TOP=0):
    //    map into Apple's live MMHUB VMID 0 GART via AMDRadeonX6000_AMDHWGart::add.
    if (desc) {
        uint64_t mcAddr = 0u;
        if (GapuVcn3::mapBufferToVmid0Gart(*rec_, desc, readOnly, &mcAddr)) {
            *outGpuMcAddr     = mcAddr;
            *outMappedViaGart = true;
            return true;
        }
    }

    // Fail closed: NEVER program raw untranslated host PAs into MMHUB VMID 0 engines.
    return false;
}

bool AMDGarnetAPUVcnUserClient::ensureKernelBuffersMappedLocked() {
    // Caller must hold clientLock_ and MUST NOT hold GapuVcn3::lockVcn().
    if (closed_ || !rec_ || !vcnSeg0Ready_ || !rec_->vcnHealthy) {
        ringReady_ = false;
        return false;
    }

    KernelDmaBuffer *bufs[] = {
        &msgBuf_, &ibBuf_, &feedbackBuf_, &sessionCtxBuf_, &ringBuf_, &bsStagingBuf_,
    };
    for (size_t i = 0; i < arrsize(bufs); ++i) {
        KernelDmaBuffer *b = bufs[i];
        if (!b->mem || b->dmaAddr == 0u || b->byteSize == 0u) {
            ringReady_ = false;
            return false;
        }
        if (b->gpuMcAddr == 0u) {
            uint64_t mcAddr = 0u;
            bool     viaGart = false;
            if (!mapBufferToGpuMc(b->mem, b->dmaAddr, b->byteSize, false, &mcAddr, &viaGart)) {
                ringReady_ = false;
                return false;
            }
            b->gpuMcAddr     = mcAddr;
            b->mappedViaGart = viaGart;
        }
    }

    ringReady_ = (vcnSeg0Ready_ && rec_->vcnHealthy && ringBuf_.gpuMcAddr != 0u);
    return ringReady_;
}

void AMDGarnetAPUVcnUserClient::releaseBufferSlotLocked(ClientBufferSlot &slot) {
    if (!slot.active) {
        return;
    }
    if (slot.mappedViaGart && rec_ && slot.memDesc && slot.gpuMcAddr != 0u) {
        GapuVcn3::unmapBufferFromVmid0Gart(*rec_, slot.memDesc, slot.gpuMcAddr);
    }
    if (slot.dmaCmd) {
        slot.dmaCmd->clearMemoryDescriptor(true);
        slot.dmaCmd->release();
        slot.dmaCmd = nullptr;
    }
    if (slot.memDesc) {
        slot.memDesc->complete(slot.direction);
        slot.memDesc->release();
        slot.memDesc = nullptr;
    }
    memset(&slot, 0, sizeof(slot));
}

void AMDGarnetAPUVcnUserClient::teardownResourcesLocked() {
    closed_ = true;
    if (buffers_) {
        for (uint32_t i = 0u; i < GAPU_VCN_MAX_BUFFERS; ++i) {
            releaseBufferSlotLocked(buffers_[i]);
        }
        IOFree(buffers_, sizeof(ClientBufferSlot) * GAPU_VCN_MAX_BUFFERS);
        buffers_ = nullptr;
    }
    if (sessions_) {
        IOFree(sessions_, sizeof(DecodeSession) * GAPU_VCN_MAX_SESSIONS);
        sessions_ = nullptr;
    }
    if (scratch_) {
        IOFree(scratch_, sizeof(ParseScratch));
        scratch_ = nullptr;
    }

    freeKernelDmaBuffer(&bsStagingBuf_);
    freeKernelDmaBuffer(&ringBuf_);
    freeKernelDmaBuffer(&sessionCtxBuf_);
    freeKernelDmaBuffer(&feedbackBuf_);
    freeKernelDmaBuffer(&ibBuf_);
    freeKernelDmaBuffer(&msgBuf_);
    ringReady_ = false;
}

void AMDGarnetAPUVcnUserClient::teardownAllResources() {
    if (clientLock_) {
        IOLockLock(clientLock_);
        teardownResourcesLocked();
        IOLockUnlock(clientLock_);
    } else {
        teardownResourcesLocked();
    }
}

/* ===================== VCN 3.1.x Hardware Discovery & Ring Submission ===================== */

bool AMDGarnetAPUVcnUserClient::discoverVcnSeg0Base() {
    if (!rec_ || !rec_->pci) {
        return false;
    }

    IODeviceMemory *bar0 = rec_->pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
    if (!bar0) {
        return false;
    }
    uint64_t vramBytes = static_cast<uint64_t>(rec_->configMemsizeMB) << 20;
    if (vramBytes == 0u) {
        vramBytes = rec_->bar0Size ? rec_->bar0Size : static_cast<uint64_t>(bar0->getLength());
    }
    if (vramBytes < kIpDiscTmrTailOffset) {
        return false;
    }

    auto *tmrBuf = static_cast<uint8_t *>(IOMalloc(kIpDiscTmrSize));
    if (!tmrBuf) {
        return false;
    }
    memset(tmrBuf, 0, kIpDiscTmrSize);

    const uint64_t tmrOff = vramBytes - kIpDiscTmrTailOffset;
    bool haveRaw = false;
    if (tmrOff + kIpDiscTmrSize <= static_cast<uint64_t>(bar0->getLength())) {
        if (IOMemoryMap *tmrMap = bar0->createMappingInTask(
                kernel_task, 0, kIOMapAnywhere | kIOMapWriteCombineCache | kIOMapReadOnly,
                tmrOff, kIpDiscTmrSize)) {
            const auto *src = reinterpret_cast<const volatile uint8_t *>(tmrMap->getVirtualAddress());
            for (size_t i = 0; i < kIpDiscTmrSize; ++i) {
                tmrBuf[i] = src[i];
            }
            tmrMap->release();
            haveRaw = true;
        }
    } else {
        haveRaw = readVramViaMmIndex(*rec_, tmrOff, tmrBuf, kIpDiscTmrSize);
    }

    bool found = false;
    if (haveRaw) {
        gapu_ipdisc_view_t view {};
        gapu_ip_entry_t    vcnIp {};
        if (gapu_ipdisc_parse(tmrBuf, kIpDiscTmrSize, &view) == GAPU_IPDISC_OK) {
            if (gapu_ipdisc_find_ip(tmrBuf, kIpDiscTmrSize, &view, GAPU_HWID_VCN, 0u, &vcnIp) == GAPU_IPDISC_OK &&
                vcnIp.num_bases > 0u) {
                // VCN 3.0 / 3.1.x mmUVD_RBC_* registers live in IP Discovery segment 1 (BASE_IDX = 1);
                // fall back to bases[0] only if a single segment is reported.
                vcnSeg0Base_ = (vcnIp.num_bases >= 2u && vcnIp.bases[1] != 0u)
                                   ? vcnIp.bases[1]
                                   : vcnIp.bases[0];
                found        = (vcnSeg0Base_ <= GAPU_VCN3_MAX_SEG_BASE);
            }
            gapu_ip_entry_t mmhubIp {};
            if (gapu_ipdisc_find_ip(tmrBuf, kIpDiscTmrSize, &view, GAPU_HWID_MMHUB, 0u, &mmhubIp) == GAPU_IPDISC_OK &&
                mmhubIp.num_bases >= 2u && mmhubIp.bases[1] != 0u) {
                mmhubSeg1Base_ = mmhubIp.bases[1];
            }
        }
    }

    IOFree(tmrBuf, kIpDiscTmrSize);
    return found;
}

IOReturn AMDGarnetAPUVcnUserClient::submitIbLocked(uint32_t ibDwords,
                                                   uint32_t fenceVal,
                                                   uint32_t pollTimeoutMs) {
    // Caller must hold clientLock_ and GapuVcn3::lockVcn(), with VCN ungated via
    // GapuVcn3::prepareHardwareForDecode(*rec_).
    if (!rec_ || !vcnSeg0Ready_ || !ringReady_ || !ringBuf_.cpuPtr ||
        ringBuf_.gpuMcAddr == 0u || ibBuf_.gpuMcAddr == 0u || ibDwords == 0u ||
        !GapuPciOwner::ensureMmioMapped(*rec_)) {
        return kIOReturnNotReady;
    }

    const uint64_t fenceMcAddr = ringBuf_.gpuMcAddr + static_cast<uint64_t>(kRingBufRingBytes);
    auto *fenceCpuPtr = reinterpret_cast<volatile uint32_t *>(ringBuf_.cpuPtr + kRingBufRingBytes);

    uint32_t rbPkt[32];
    size_t pktDw = gapu_vcn_build_rb_submit(
        rbPkt, arrsize(rbPkt), vcnSeg0Base_, ibBuf_.gpuMcAddr, ibDwords, fenceMcAddr, fenceVal);
    if (pktDw == 0u || pktDw >= kRingSizeDwords) {
        return kIOReturnDMAError;
    }

    gapu_vcn_mmio_ops_t mmioOps {};
    mmioOps.read32   = vcnMmioRead32;
    mmioOps.write32  = vcnMmioWrite32;
    mmioOps.delay_us = vcnMmioDelayUs;
    mmioOps.ctx      = rec_;

    gapu_vcn_rbc_plan_t plan {};
    plan.vcn_seg0_base    = vcnSeg0Base_;
    plan.ring_mc_addr     = ringBuf_.gpuMcAddr;
    plan.ring_size_bytes  = static_cast<uint32_t>(kRingBufRingBytes);
    plan.idle_timeout_ms  = GAPU_VCN3_RBC_IDLE_TIMEOUT_MAX_MS;
    plan.rptr_addr_hi_off = 0u;

    gapu_vcn_rbc_snapshot_t saved {};
    gapu_vcn_rbc_status_t st = gapu_vcn_rbc_begin_switch(&mmioOps, &plan, &saved);
    if (st == GAPU_VCN_RBC_ERR_VCPU_HALTED) {
        return kIOReturnNotReady;
    }
    if (st == GAPU_VCN_RBC_ERR_BUSY) {
        return kIOReturnBusy;
    }
    if (st != GAPU_VCN_RBC_OK) {
        return kIOReturnIOError;
    }

    // Pre-initialize private fence slot below target fenceVal and flush APU cache lines
    // so stale CPU caches never false-trigger or hide VCN DMA writes.
    *fenceCpuPtr = fenceVal - 1u;
    flushCpuRange(const_cast<const uint32_t *>(fenceCpuPtr), sizeof(uint32_t));

    // Write MIT vcn_v3_0 PACKET0 IB + VCN_DEC_CMD_FENCE starting at dword 0 (RPTR = WPTR = 0).
    auto *ringDw = reinterpret_cast<volatile uint32_t *>(ringBuf_.cpuPtr);
    for (size_t i = 0u; i < pktDw; ++i) {
        ringDw[i] = rbPkt[i];
    }
    flushCpuRange(ringBuf_.cpuPtr, pktDw * sizeof(uint32_t));
    if (ibBuf_.cpuPtr) {
        flushCpuRange(ibBuf_.cpuPtr, static_cast<size_t>(ibDwords) * sizeof(uint32_t));
    }
    if (msgBuf_.cpuPtr) {
        flushCpuRange(msgBuf_.cpuPtr, msgBuf_.byteSize);
    }

    const uint32_t wptrOff = (vcnSeg0Base_ + GAPU_VCN3_MMUVD_RBC_RB_WPTR) * 4u;
    IOReturn rc = kIOReturnTimeout;
    if (!GapuPciOwner::writeMmio32(*rec_, wptrOff, static_cast<uint32_t>(pktDw))) {
        rc = kIOReturnIOError;
    } else {
        uint32_t limitMs = (pollTimeoutMs == 0u) ? 1u : pollTimeoutMs;
        if (limitMs > kFrameSubmitTimeoutMs) {
            limitMs = kFrameSubmitTimeoutMs;
        }
        const uint32_t maxPolls = limitMs * 10u; // 100 us steps
        for (uint32_t p = 0u; p <= maxPolls; ++p) {
            invalidateCpuLine(const_cast<const uint32_t *>(fenceCpuPtr));
            uint32_t observed = *fenceCpuPtr;
            if (static_cast<int32_t>(observed - fenceVal) >= 0) {
                rc = kIOReturnSuccess;
                break;
            }
            if (p < maxPolls) {
                IODelay(100u);
            }
        }
    }

    // Always halt fetch and restore Apple's saved RBC registers verbatim before releasing lockVcn().
    gapu_vcn_rbc_status_t restoreSt = gapu_vcn_rbc_end_switch(&mmioOps, &plan, &saved);
    if (restoreSt != GAPU_VCN_RBC_OK) {
        SYSLOG("gapu", "[vcn-uc] failed to restore Apple RBC registers (st=%d)",
               static_cast<int>(restoreSt));
        if (rc == kIOReturnSuccess) {
            rc = kIOReturnIOError;
        }
    }

    return rc;
}

bool AMDGarnetAPUVcnUserClient::readPrivateFenceValueLocked(uint32_t *outFence) {
    if (!outFence || closed_ || !ringBuf_.cpuPtr || ringBuf_.byteSize < kRingBufTotalBytes) {
        return false;
    }
    const auto *fenceCpuPtr =
        reinterpret_cast<const volatile uint32_t *>(ringBuf_.cpuPtr + kRingBufRingBytes);
    invalidateCpuLine(const_cast<const uint32_t *>(fenceCpuPtr));
    *outFence = *fenceCpuPtr;
    return true;
}

/* ===================== Lookup Helpers ===================== */

AMDGarnetAPUVcnUserClient::DecodeSession *
AMDGarnetAPUVcnUserClient::findSessionLocked(uint32_t sessionId) {
    if (!sessions_ || sessionId == 0u) {
        return nullptr;
    }
    for (uint32_t i = 0u; i < GAPU_VCN_MAX_SESSIONS; ++i) {
        if (sessions_[i].active && sessions_[i].sessionId == sessionId) {
            return &sessions_[i];
        }
    }
    return nullptr;
}

AMDGarnetAPUVcnUserClient::ClientBufferSlot *
AMDGarnetAPUVcnUserClient::findBufferLocked(uint32_t sessionId, uint32_t handle) {
    if (!buffers_ || sessionId == 0u || handle == 0u) {
        return nullptr;
    }
    for (uint32_t i = 0u; i < GAPU_VCN_MAX_BUFFERS; ++i) {
        if (buffers_[i].active && buffers_[i].handle == handle && buffers_[i].sessionId == sessionId) {
            return &buffers_[i];
        }
    }
    return nullptr;
}

/* ===================== externalMethod Dispatch ===================== */

IOReturn AMDGarnetAPUVcnUserClient::externalMethod(uint32_t                   selector,
                                                   IOExternalMethodArguments *arguments,
                                                   IOExternalMethodDispatch  *dispatch,
                                                   OSObject                  *target,
                                                   void                      *reference) {
    if (selector >= GAPU_VCN_SEL_COUNT) {
        return kIOReturnUnsupported;
    }
    dispatch = const_cast<IOExternalMethodDispatch *>(&sMethods[selector]);
    target   = this;
    return super::externalMethod(selector, arguments, dispatch, target, reference);
}

IOReturn AMDGarnetAPUVcnUserClient::sGetCaps(OSObject *target, void * /*ref*/,
                                             IOExternalMethodArguments *args) {
    auto *self = OSDynamicCast(AMDGarnetAPUVcnUserClient, target);
    if (!self || !args || !args->structureOutput ||
        args->structureOutputSize != sizeof(gapu_vcn_caps_out_t)) {
        return kIOReturnBadArgument;
    }
    return self->handleGetCaps(static_cast<gapu_vcn_caps_out_t *>(args->structureOutput));
}

IOReturn AMDGarnetAPUVcnUserClient::sCreateSession(OSObject *target, void * /*ref*/,
                                                   IOExternalMethodArguments *args) {
    auto *self = OSDynamicCast(AMDGarnetAPUVcnUserClient, target);
    if (!self || !args || !args->structureInput || !args->structureOutput ||
        args->structureInputSize != sizeof(gapu_vcn_create_session_in_t) ||
        args->structureOutputSize != sizeof(gapu_vcn_create_session_out_t)) {
        return kIOReturnBadArgument;
    }
    return self->handleCreateSession(
        static_cast<const gapu_vcn_create_session_in_t *>(args->structureInput),
        static_cast<gapu_vcn_create_session_out_t *>(args->structureOutput));
}

IOReturn AMDGarnetAPUVcnUserClient::sDestroySession(OSObject *target, void * /*ref*/,
                                                    IOExternalMethodArguments *args) {
    auto *self = OSDynamicCast(AMDGarnetAPUVcnUserClient, target);
    if (!self || !args || !args->structureInput ||
        args->structureInputSize != sizeof(gapu_vcn_destroy_session_in_t)) {
        return kIOReturnBadArgument;
    }
    return self->handleDestroySession(
        static_cast<const gapu_vcn_destroy_session_in_t *>(args->structureInput));
}

IOReturn AMDGarnetAPUVcnUserClient::sRegisterBuffer(OSObject *target, void * /*ref*/,
                                                    IOExternalMethodArguments *args) {
    auto *self = OSDynamicCast(AMDGarnetAPUVcnUserClient, target);
    if (!self || !args || !args->structureInput || !args->structureOutput ||
        args->structureInputSize != sizeof(gapu_vcn_register_buffer_in_t) ||
        args->structureOutputSize != sizeof(gapu_vcn_register_buffer_out_t)) {
        return kIOReturnBadArgument;
    }
    return self->handleRegisterBuffer(
        static_cast<const gapu_vcn_register_buffer_in_t *>(args->structureInput),
        static_cast<gapu_vcn_register_buffer_out_t *>(args->structureOutput));
}

IOReturn AMDGarnetAPUVcnUserClient::sUnregisterBuffer(OSObject *target, void * /*ref*/,
                                                      IOExternalMethodArguments *args) {
    auto *self = OSDynamicCast(AMDGarnetAPUVcnUserClient, target);
    if (!self || !args || !args->structureInput ||
        args->structureInputSize != sizeof(gapu_vcn_unregister_buffer_in_t)) {
        return kIOReturnBadArgument;
    }
    return self->handleUnregisterBuffer(
        static_cast<const gapu_vcn_unregister_buffer_in_t *>(args->structureInput));
}

IOReturn AMDGarnetAPUVcnUserClient::sSubmitFrame(OSObject *target, void * /*ref*/,
                                                 IOExternalMethodArguments *args) {
    auto *self = OSDynamicCast(AMDGarnetAPUVcnUserClient, target);
    if (!self || !args || !args->structureInput || !args->structureOutput ||
        args->structureInputSize != sizeof(gapu_vcn_submit_frame_in_t) ||
        args->structureOutputSize != sizeof(gapu_vcn_submit_frame_out_t)) {
        return kIOReturnBadArgument;
    }
    return self->handleSubmitFrame(
        static_cast<const gapu_vcn_submit_frame_in_t *>(args->structureInput),
        static_cast<gapu_vcn_submit_frame_out_t *>(args->structureOutput));
}

IOReturn AMDGarnetAPUVcnUserClient::sWaitFence(OSObject *target, void * /*ref*/,
                                               IOExternalMethodArguments *args) {
    auto *self = OSDynamicCast(AMDGarnetAPUVcnUserClient, target);
    if (!self || !args || !args->structureInput || !args->structureOutput ||
        args->structureInputSize != sizeof(gapu_vcn_wait_fence_in_t) ||
        args->structureOutputSize != sizeof(gapu_vcn_wait_fence_out_t)) {
        return kIOReturnBadArgument;
    }
    return self->handleWaitFence(
        static_cast<const gapu_vcn_wait_fence_in_t *>(args->structureInput),
        static_cast<gapu_vcn_wait_fence_out_t *>(args->structureOutput));
}

/* ===================== Selector Implementations ===================== */

IOReturn AMDGarnetAPUVcnUserClient::handleGetCaps(gapu_vcn_caps_out_t *out) {
    memset(out, 0, sizeof(*out));
    out->uapi_version  = GAPU_VCN_UAPI_VERSION;
    out->vcn_ip_ver    = packVcnIpVersion(rec_);
    out->max_width     = GAPU_VCN_MAX_WIDTH;
    out->max_height    = GAPU_VCN_MAX_HEIGHT;
    out->max_bit_depth = 10u;
    out->max_dpb_slots = GAPU_VCN_MAX_DPB_SLOTS;
    out->dma_addr_bits = GAPU_VCN_DMA_ADDR_BITS;

    if (isMediaExtEnabled(rec_) && !closed_) {
        bool ready = false;
        if (clientLock_) {
            IOLockLock(clientLock_);
            if (!closed_) {
                if (!ringReady_ && vcnSeg0Ready_) {
                    (void)ensureKernelBuffersMappedLocked();
                }
                ready = (vcnSeg0Ready_ && rec_ && rec_->vcnHealthy &&
                         ringBuf_.gpuMcAddr != 0u && ringReady_);
            }
            IOLockUnlock(clientLock_);
        }
        out->codec_mask = GAPU_VCN_CAP_CODEC_AV1 | GAPU_VCN_CAP_CODEC_VP9;
        out->flags      = GAPU_VCN_CAP_FLAG_DYNAMIC_DPB_T2 |
                          GAPU_VCN_CAP_FLAG_10BIT_P010 |
                          GAPU_VCN_CAP_FLAG_FILM_GRAIN;
        if (ready) {
            out->flags |= GAPU_VCN_CAP_FLAG_RING_READY;
        }
        out->hw_ready = ready ? 1u : 0u;
    } else {
        out->hw_ready   = 0u;
        out->codec_mask = 0u;
    }
    return kIOReturnSuccess;
}

IOReturn AMDGarnetAPUVcnUserClient::handleCreateSession(const gapu_vcn_create_session_in_t *in,
                                                        gapu_vcn_create_session_out_t      *out) {
    memset(out, 0, sizeof(*out));
    if (!isMediaExtEnabled(rec_) || !clientLock_ || closed_) {
        return kIOReturnUnsupported;
    }
    if (in->uapi_version != GAPU_VCN_UAPI_VERSION) {
        return kIOReturnUnsupported;
    }
    if (in->codec != GAPU_VCN_CODEC_AV1 && in->codec != GAPU_VCN_CODEC_VP9) {
        return kIOReturnBadArgument;
    }
    if (in->width < GAPU_VCN_MIN_WIDTH || in->width > GAPU_VCN_MAX_WIDTH ||
        in->height < GAPU_VCN_MIN_HEIGHT || in->height > GAPU_VCN_MAX_HEIGHT) {
        return kIOReturnBadArgument;
    }
    if (in->bit_depth != 8u && in->bit_depth != 10u) {
        return kIOReturnBadArgument;
    }
    if (in->pixfmt != GAPU_VCN_PIXFMT_NV12 && in->pixfmt != GAPU_VCN_PIXFMT_P010) {
        return kIOReturnBadArgument;
    }

    IOLockLock(clientLock_);
    if (closed_ || !sessions_) {
        IOLockUnlock(clientLock_);
        return kIOReturnNotOpen;
    }

    DecodeSession *slot = nullptr;
    for (uint32_t i = 0u; i < GAPU_VCN_MAX_SESSIONS; ++i) {
        if (!sessions_[i].active) {
            slot = &sessions_[i];
            break;
        }
    }
    if (!slot) {
        IOLockUnlock(clientLock_);
        return kIOReturnNoResources;
    }

    memset(slot, 0, sizeof(*slot));
    slot->active       = true;
    slot->sessionId    = nextSessionId_++;
    if (nextSessionId_ == 0u) nextSessionId_ = 1u;
    slot->streamHandle = 0x47410000u | (slot->sessionId & 0xFFFFu);
    slot->codec        = static_cast<gapu_vcn_codec_t>(in->codec);
    slot->width        = in->width;
    slot->height       = in->height;
    slot->bitDepth     = in->bit_depth;
    slot->pixfmt       = static_cast<gapu_vcn_pixfmt_t>(in->pixfmt);
    slot->feedbackSeq  = 1u;
    gapu_vcn_dpb_init(&slot->dpb);

    // Prepare RDECODE_MSG_CREATE command if hardware ring is live.
    bool needSyncGva = false;
    if (!ringReady_ && vcnSeg0Ready_) {
        (void)ensureKernelBuffersMappedLocked();
    }
    if (ringReady_) {
        GapuVcn3::lockVcn();
        if (GapuVcn3::prepareHardwareForDecode(*rec_)) {
            size_t msgBytes = gapu_vcn_build_create_msg(
                msgBuf_.cpuPtr, msgBuf_.byteSize,
                slot->streamHandle, slot->feedbackSeq++,
                slot->codec, slot->width, slot->height);
            if (msgBytes > 0u) {
                gapu_vcn_ib_addrs_t addrs {};
                addrs.valid_mask           = RDECODE_CMDBUF_FLAGS_MSG_BUFFER |
                                             RDECODE_CMDBUF_FLAGS_SESSION_CONTEXT |
                                             RDECODE_CMDBUF_FLAGS_FEEDBACK_BUFFER;
                addrs.msg_buffer_addr      = msgBuf_.gpuMcAddr;
                addrs.session_context_addr = sessionCtxBuf_.gpuMcAddr;
                addrs.feedback_buffer_addr = feedbackBuf_.gpuMcAddr;

                size_t ibDw = gapu_vcn_build_decode_ib(
                    reinterpret_cast<uint32_t *>(ibBuf_.cpuPtr),
                    ibBuf_.byteSize / sizeof(uint32_t), vcnSeg0Base_, &addrs);
                if (ibDw > 0u) {
                    const uint64_t fence = nextFenceVal_++;
                    if (submitIbLocked(static_cast<uint32_t>(ibDw),
                                       static_cast<uint32_t>(fence),
                                       kCtrlSubmitTimeoutMs) == kIOReturnSuccess &&
                        fence > completedFence_) {
                        completedFence_ = fence;
                    }
                }
            }
            GapuVcn3::releaseHardwareAfterDecode(*rec_);
        } else {
            needSyncGva = !rec_->vcnHealthy;
        }
        GapuVcn3::unlockVcn();
    }

    out->session_id       = slot->sessionId;
    out->dpb_slot_count   = GAPU_VCN_MAX_DPB_SLOTS;
    out->luma_pitch_align = GAPU_VCN_PITCH_ALIGN_BYTES;
    out->status           = 0u;
    IOLockUnlock(clientLock_);

    if (needSyncGva && rec_) {
        GapuPciOwner::syncGvaProperties(*rec_);
    }
    return kIOReturnSuccess;
}

IOReturn AMDGarnetAPUVcnUserClient::handleDestroySession(const gapu_vcn_destroy_session_in_t *in) {
    if (!clientLock_) {
        return kIOReturnNotOpen;
    }

    bool needSyncGva = false;
    IOLockLock(clientLock_);
    DecodeSession *sess = findSessionLocked(in->session_id);
    if (!sess) {
        IOLockUnlock(clientLock_);
        return kIOReturnNotFound;
    }

    if (ringReady_ && rec_ && rec_->vcnHealthy) {
        GapuVcn3::lockVcn();
        if (GapuVcn3::prepareHardwareForDecode(*rec_)) {
            size_t msgBytes = gapu_vcn_build_destroy_msg(
                msgBuf_.cpuPtr, msgBuf_.byteSize,
                sess->streamHandle, sess->feedbackSeq++);
            if (msgBytes > 0u) {
                gapu_vcn_ib_addrs_t addrs {};
                addrs.valid_mask           = RDECODE_CMDBUF_FLAGS_MSG_BUFFER |
                                             RDECODE_CMDBUF_FLAGS_SESSION_CONTEXT |
                                             RDECODE_CMDBUF_FLAGS_FEEDBACK_BUFFER;
                addrs.msg_buffer_addr      = msgBuf_.gpuMcAddr;
                addrs.session_context_addr = sessionCtxBuf_.gpuMcAddr;
                addrs.feedback_buffer_addr = feedbackBuf_.gpuMcAddr;
                size_t ibDw = gapu_vcn_build_decode_ib(
                    reinterpret_cast<uint32_t *>(ibBuf_.cpuPtr),
                    ibBuf_.byteSize / sizeof(uint32_t), vcnSeg0Base_, &addrs);
                if (ibDw > 0u) {
                    const uint64_t fence = nextFenceVal_++;
                    if (submitIbLocked(static_cast<uint32_t>(ibDw),
                                       static_cast<uint32_t>(fence),
                                       kCtrlSubmitTimeoutMs) == kIOReturnSuccess &&
                        fence > completedFence_) {
                        completedFence_ = fence;
                    }
                }
            }
            GapuVcn3::releaseHardwareAfterDecode(*rec_);
        } else {
            needSyncGva = !rec_->vcnHealthy;
        }
        GapuVcn3::unlockVcn();
    }

    if (buffers_) {
        for (uint32_t i = 0u; i < GAPU_VCN_MAX_BUFFERS; ++i) {
            if (buffers_[i].active && buffers_[i].sessionId == in->session_id) {
                releaseBufferSlotLocked(buffers_[i]);
            }
        }
    }
    memset(sess, 0, sizeof(*sess));
    IOLockUnlock(clientLock_);

    if (needSyncGva && rec_) {
        GapuPciOwner::syncGvaProperties(*rec_);
    }
    return kIOReturnSuccess;
}

IOReturn AMDGarnetAPUVcnUserClient::handleRegisterBuffer(const gapu_vcn_register_buffer_in_t *in,
                                                         gapu_vcn_register_buffer_out_t      *out) {
    memset(out, 0, sizeof(*out));
    if (!isMediaExtEnabled(rec_) || !clientLock_ || !owningTask_ || closed_) {
        return kIOReturnUnsupported;
    }
    if (in->session_id == 0u || in->user_addr == 0u ||
        in->byte_size == 0u || in->byte_size > GAPU_VCN_MAX_BUFFER_BYTES ||
        in->user_addr > (UINT64_MAX - in->byte_size)) {
        return kIOReturnBadArgument;
    }
    if (in->kind != GAPU_VCN_BUF_BITSTREAM &&
        in->kind != GAPU_VCN_BUF_DPB &&
        in->kind != GAPU_VCN_BUF_OUTPUT) {
        return kIOReturnBadArgument;
    }
    if (in->kind == GAPU_VCN_BUF_DPB && in->dpb_slot >= GAPU_VCN_DPB_MAX_SURFACES) {
        return kIOReturnBadArgument;
    }
    if ((in->kind == GAPU_VCN_BUF_DPB || in->kind == GAPU_VCN_BUF_OUTPUT) &&
        (in->stride_bytes == 0u || static_cast<uint64_t>(in->chroma_offset) >= in->byte_size)) {
        return kIOReturnBadArgument;
    }

    IODirection dir = kIODirectionInOut;
    if (in->kind == GAPU_VCN_BUF_BITSTREAM || (in->flags & GAPU_VCN_BUF_FLAG_READ_ONLY) != 0u) {
        dir = kIODirectionOut;
    } else if ((in->flags & GAPU_VCN_BUF_FLAG_WRITE_ONLY) != 0u) {
        dir = kIODirectionIn;
    }

    // Prepare caller descriptor and 44-bit IODMACommand outside clientLock_ (may block).
    IOMemoryDescriptor *md = IOMemoryDescriptor::withAddressRange(
        static_cast<mach_vm_address_t>(in->user_addr),
        static_cast<mach_vm_size_t>(in->byte_size),
        dir,
        owningTask_);
    if (!md) {
        return kIOReturnNoMemory;
    }
    IOReturn prepRc = md->prepare(dir);
    if (prepRc != kIOReturnSuccess) {
        md->release();
        return prepRc;
    }

    IODMACommand *dma = IODMACommand::withSpecification(
        kIODMACommandOutputHost64,
        GAPU_VCN_DMA_ADDR_BITS,
        in->byte_size,
        IODMACommand::kMapped,
        in->byte_size,
        256u);
    if (!dma) {
        md->complete(dir);
        md->release();
        return kIOReturnNoMemory;
    }
    IOReturn setRc = dma->setMemoryDescriptor(md, true);
    if (setRc != kIOReturnSuccess) {
        dma->release();
        md->complete(dir);
        md->release();
        return setRc;
    }

    // Verify all DMA segments fit strictly below the 44-bit (16 TiB) hardware address ceiling.
    IODMACommand::Segment64 segs[kMaxDmaSegments];
    UInt64   segOffset     = 0u;
    uint32_t totalSegs     = 0u;
    uint64_t baseDma       = 0u;
    uint64_t firstSegLen   = 0u;
    uint64_t mappedBytes   = 0u;
    bool     dmaValid      = true;

    while (segOffset < in->byte_size) {
        UInt32 count = kMaxDmaSegments;
        IOReturn gRc = dma->gen64IOVMSegments(&segOffset, segs, &count);
        if (gRc != kIOReturnSuccess || count == 0u) {
            dmaValid = false;
            break;
        }
        for (UInt32 i = 0u; i < count; ++i) {
            if (!isValid44BitRange(segs[i].fIOVMAddr, segs[i].fLength)) {
                dmaValid = false;
                break;
            }
            if (totalSegs == 0u) {
                baseDma     = segs[i].fIOVMAddr;
                firstSegLen = segs[i].fLength;
            }
            mappedBytes += segs[i].fLength;
            totalSegs++;
        }
        if (!dmaValid) {
            break;
        }
    }

    if (!dmaValid || totalSegs == 0u || baseDma == 0u || mappedBytes < in->byte_size) {
        dma->clearMemoryDescriptor(true);
        dma->release();
        md->complete(dir);
        md->release();
        return kIOReturnDMAError;
    }

    // Translate into MMHUB VMID 0 GPU MC space via validated AGP (contiguous only) or
    // Apple's live AMDHWGart (supports contiguous or scatter-gather pages). Never bind
    // raw untranslated host PAs to VCN hardware.
    uint64_t gpuMcAddr     = 0u;
    bool     mappedViaGart = false;
    const bool isContiguous = (totalSegs == 1u && firstSegLen >= in->byte_size);
    const bool isReadOnly   = (dir == kIODirectionOut);
    const bool needGpuMc    = (in->kind == GAPU_VCN_BUF_OUTPUT || in->kind == GAPU_VCN_BUF_DPB ||
                               in->byte_size > kBsStagingBufBytes);
    if (needGpuMc) {
        if (!mapBufferToGpuMc(md, isContiguous ? baseDma : 0u, in->byte_size,
                              isReadOnly, &gpuMcAddr, &mappedViaGart) ||
            gpuMcAddr == 0u) {
            dma->clearMemoryDescriptor(true);
            dma->release();
            md->complete(dir);
            md->release();
            return kIOReturnDMAError;
        }
    }

    IOLockLock(clientLock_);
    DecodeSession *sess = (!closed_) ? findSessionLocked(in->session_id) : nullptr;
    ClientBufferSlot *slot = nullptr;
    if (sess && buffers_) {
        for (uint32_t i = 0u; i < GAPU_VCN_MAX_BUFFERS; ++i) {
            if (!buffers_[i].active) {
                slot = &buffers_[i];
                break;
            }
        }
    }
    if (!sess || !slot) {
        IOLockUnlock(clientLock_);
        if (mappedViaGart && rec_ && gpuMcAddr != 0u) {
            GapuVcn3::unmapBufferFromVmid0Gart(*rec_, md, gpuMcAddr);
        }
        dma->clearMemoryDescriptor(true);
        dma->release();
        md->complete(dir);
        md->release();
        return sess ? kIOReturnNoResources : kIOReturnNotFound;
    }

    uint32_t handle = nextBufHandle_++;
    if (nextBufHandle_ == 0u) nextBufHandle_ = 1u;

    slot->active         = true;
    slot->handle         = handle;
    slot->sessionId      = in->session_id;
    slot->kind           = static_cast<gapu_vcn_buf_kind_t>(in->kind);
    slot->dpbSlot        = in->dpb_slot;
    slot->flags          = in->flags;
    slot->iosurfaceId    = in->iosurface_id;
    slot->strideBytes    = in->stride_bytes;
    slot->chromaOffset   = in->chroma_offset;
    slot->mappedSegments = totalSegs;
    slot->byteSize       = in->byte_size;
    slot->dmaAddr        = baseDma;
    slot->gpuMcAddr      = gpuMcAddr;
    slot->mappedViaGart  = mappedViaGart;
    slot->direction      = dir;
    slot->memDesc        = md;
    slot->dmaCmd         = dma;

    if (slot->kind == GAPU_VCN_BUF_DPB) {
        if (!gapu_vcn_dpb_bind_surface(&sess->dpb,
                                       static_cast<uint8_t>(in->dpb_slot),
                                       handle,
                                       gpuMcAddr,
                                       in->stride_bytes,
                                       in->chroma_offset,
                                       static_cast<uint32_t>(in->byte_size))) {
            releaseBufferSlotLocked(*slot);
            IOLockUnlock(clientLock_);
            return kIOReturnBadArgument;
        }
    }

    out->buffer_handle   = handle;
    out->mapped_segments = totalSegs;
    out->dpb_slot        = in->dpb_slot;
    out->status          = 0u;
    IOLockUnlock(clientLock_);
    return kIOReturnSuccess;
}

IOReturn AMDGarnetAPUVcnUserClient::handleUnregisterBuffer(const gapu_vcn_unregister_buffer_in_t *in) {
    if (!clientLock_) {
        return kIOReturnNotOpen;
    }
    IOLockLock(clientLock_);
    ClientBufferSlot *slot = findBufferLocked(in->session_id, in->buffer_handle);
    if (!slot) {
        IOLockUnlock(clientLock_);
        return kIOReturnNotFound;
    }
    if (DecodeSession *sess = findSessionLocked(in->session_id)) {
        gapu_vcn_dpb_unbind_handle(&sess->dpb, in->buffer_handle);
    }
    releaseBufferSlotLocked(*slot);
    IOLockUnlock(clientLock_);
    return kIOReturnSuccess;
}

IOReturn AMDGarnetAPUVcnUserClient::handleSubmitFrame(const gapu_vcn_submit_frame_in_t *in,
                                                      gapu_vcn_submit_frame_out_t      *out) {
    memset(out, 0, sizeof(*out));
    if (!isMediaExtEnabled(rec_) || !clientLock_ || closed_) {
        return kIOReturnUnsupported;
    }
    if (in->bitstream_size == 0u || in->bitstream_size > GAPU_VCN_MAX_BITSTREAM_BYTES) {
        return kIOReturnBadArgument;
    }
    if (in->frame_width < GAPU_VCN_MIN_WIDTH || in->frame_width > GAPU_VCN_MAX_WIDTH ||
        in->frame_height < GAPU_VCN_MIN_HEIGHT || in->frame_height > GAPU_VCN_MAX_HEIGHT) {
        return kIOReturnBadArgument;
    }

    // Validate session, handles, contiguity, and bitstream bounds BEFORE any dynamic allocation.
    IOLockLock(clientLock_);
    DecodeSession    *sess   = (!closed_) ? findSessionLocked(in->session_id) : nullptr;
    ClientBufferSlot *bsBuf  = sess ? findBufferLocked(in->session_id, in->bitstream_handle) : nullptr;
    ClientBufferSlot *outBuf = sess ? findBufferLocked(in->session_id, in->output_handle) : nullptr;

    if (!sess || !bsBuf || !outBuf || !scratch_) {
        IOLockUnlock(clientLock_);
        return kIOReturnNotFound;
    }
    if (bsBuf->kind != GAPU_VCN_BUF_BITSTREAM ||
        (outBuf->kind != GAPU_VCN_BUF_OUTPUT && outBuf->kind != GAPU_VCN_BUF_DPB)) {
        IOLockUnlock(clientLock_);
        return kIOReturnBadArgument;
    }
    if (static_cast<uint64_t>(in->bitstream_offset) > bsBuf->byteSize ||
        static_cast<uint64_t>(in->bitstream_size) > (bsBuf->byteSize - in->bitstream_offset)) {
        IOLockUnlock(clientLock_);
        return kIOReturnBadArgument;
    }
    if (in->codec != static_cast<uint32_t>(sess->codec)) {
        IOLockUnlock(clientLock_);
        return kIOReturnBadArgument;
    }
    if (outBuf->gpuMcAddr == 0u ||
        (outBuf->gpuMcAddr & ~GAPU_VCN_GPU_MC_ADDR_MASK) != 0u) {
        IOLockUnlock(clientLock_);
        return kIOReturnDMAError;
    }

    if (!ringReady_ && vcnSeg0Ready_) {
        (void)ensureKernelBuffersMappedLocked();
    }
    if (!ringReady_) {
        IOLockUnlock(clientLock_);
        return kIOReturnNotReady;
    }

    const bool useStaging = (bsStagingBuf_.cpuPtr != nullptr &&
                             bsStagingBuf_.gpuMcAddr != 0u &&
                             in->bitstream_size <= bsStagingBuf_.byteSize);
    if (!useStaging && (bsBuf->gpuMcAddr == 0u ||
                        (bsBuf->gpuMcAddr & ~GAPU_VCN_GPU_MC_ADDR_MASK) != 0u)) {
        // Oversized (> 2 MiB) bitstream without GPU-MC mapping cannot be submitted safely.
        IOLockUnlock(clientLock_);
        return kIOReturnDMAError;
    }

    uint8_t *bsAlloc = nullptr;
    uint8_t *bsCopy  = nullptr;

    if (useStaging) {
        bsCopy = bsStagingBuf_.cpuPtr;
    } else {
        // Allocate temporary parse copy outside clientLock_, then re-validate handles under lock.
        IOLockUnlock(clientLock_);
        bsAlloc = static_cast<uint8_t *>(IOMalloc(in->bitstream_size));
        if (!bsAlloc) {
            return kIOReturnNoMemory;
        }
        IOLockLock(clientLock_);
        sess   = (!closed_) ? findSessionLocked(in->session_id) : nullptr;
        bsBuf  = sess ? findBufferLocked(in->session_id, in->bitstream_handle) : nullptr;
        outBuf = sess ? findBufferLocked(in->session_id, in->output_handle) : nullptr;
        if (!sess || !bsBuf || !outBuf || !scratch_ || !ringReady_ ||
            bsBuf->kind != GAPU_VCN_BUF_BITSTREAM ||
            (outBuf->kind != GAPU_VCN_BUF_OUTPUT && outBuf->kind != GAPU_VCN_BUF_DPB) ||
            static_cast<uint64_t>(in->bitstream_offset) > bsBuf->byteSize ||
            static_cast<uint64_t>(in->bitstream_size) > (bsBuf->byteSize - in->bitstream_offset) ||
            in->codec != static_cast<uint32_t>(sess->codec) ||
            bsBuf->gpuMcAddr == 0u ||
            outBuf->gpuMcAddr == 0u ||
            (bsBuf->gpuMcAddr & ~GAPU_VCN_GPU_MC_ADDR_MASK) != 0u ||
            (outBuf->gpuMcAddr & ~GAPU_VCN_GPU_MC_ADDR_MASK) != 0u) {
            IOLockUnlock(clientLock_);
            IOFree(bsAlloc, in->bitstream_size);
            return kIOReturnBadArgument;
        }
        bsCopy = bsAlloc;
    }

    bool     needSyncGva = false;
    IOReturn result      = kIOReturnSuccess;

    IOByteCount copied = bsBuf->memDesc->readBytes(in->bitstream_offset, bsCopy, in->bitstream_size);
    if (copied != in->bitstream_size) {
        result = kIOReturnIOError;
    }

    if (result == kIOReturnSuccess) {
        gapu_vcn_dpb_export_ref_info(&sess->dpb, scratch_->refInfo);

        uint8_t targetSurfIdx = (in->target_dpb_slot < GAPU_VCN_DPB_MAX_SURFACES)
                                    ? static_cast<uint8_t>(in->target_dpb_slot)
                                    : GAPU_VCN_DPB_INVALID_IDX;
        if (targetSurfIdx == GAPU_VCN_DPB_INVALID_IDX) {
            (void)gapu_vcn_dpb_alloc_surface(&sess->dpb, in->frame_number, &targetSurfIdx);
        }

        gapu_vcn_decode_params_t decParams {};
        decParams.stream_handle        = sess->streamHandle;
        decParams.feedback_number      = sess->feedbackSeq++;
        decParams.bitstream_size       = in->bitstream_size;
        decParams.output_width         = in->frame_width;
        decParams.output_height        = in->frame_height;
        decParams.output_luma_pitch    = in->output_stride ? in->output_stride : outBuf->strideBytes;
        decParams.output_chroma_offset = in->output_chroma_offset ? in->output_chroma_offset : outBuf->chromaOffset;
        decParams.output_total_size    = static_cast<uint32_t>(outBuf->byteSize);
        decParams.output_dma_addr      = outBuf->gpuMcAddr;
        decParams.curr_pic_idx         = (targetSurfIdx < GAPU_VCN_DPB_MAX_SURFACES) ? targetSurfIdx : 0u;
        decParams.output_p010          = (sess->pixfmt == GAPU_VCN_PIXFMT_P010);

        uint8_t parsedRefreshFlags = static_cast<uint8_t>(in->refresh_frame_flags & 0xFFu);
        uint8_t parsedOrderHint    = 0u;
        size_t  msgBytes           = 0u;

        if (sess->codec == GAPU_VCN_CODEC_AV1) {
            gapu_codec_status_t pst = gapu_av1_parse_packet(
                bsCopy, in->bitstream_size, &sess->av1Seq, scratch_->refInfo, &scratch_->av1Frame);
            if (pst != GAPU_CODEC_OK) {
                result = kIOReturnBadArgument;
            } else {
                parsedRefreshFlags = scratch_->av1Frame.refresh_frame_flags;
                parsedOrderHint    = scratch_->av1Frame.order_hint;
                msgBytes = gapu_vcn_build_av1_decode_msg(
                    msgBuf_.cpuPtr, msgBuf_.byteSize,
                    &sess->av1Seq, &scratch_->av1Frame, &sess->dpb, &decParams);
                if (msgBytes == 0u) {
                    result = kIOReturnBadArgument;
                }
            }
        } else {
            gapu_codec_status_t sfSt = gapu_vp9_parse_superframe(
                bsCopy, in->bitstream_size, &scratch_->vp9Superframe);
            if (sfSt != GAPU_CODEC_OK || scratch_->vp9Superframe.num_frames == 0u) {
                result = kIOReturnBadArgument;
            } else {
                const uint32_t fOff = scratch_->vp9Superframe.frame_offsets[0];
                const uint32_t fSz  = scratch_->vp9Superframe.frame_sizes[0];
                gapu_codec_status_t pst = gapu_vp9_parse_frame_header(
                    bsCopy + fOff, fSz, scratch_->refInfo, &scratch_->vp9Frame);
                if (pst != GAPU_CODEC_OK) {
                    result = kIOReturnBadArgument;
                } else {
                    parsedRefreshFlags = scratch_->vp9Frame.refresh_frame_flags;
                    msgBytes = gapu_vcn_build_vp9_decode_msg(
                        msgBuf_.cpuPtr, msgBuf_.byteSize,
                        &scratch_->vp9Frame, &sess->dpb, &decParams);
                    if (msgBytes == 0u) {
                        result = kIOReturnBadArgument;
                    }
                }
            }
        }

        if (result == kIOReturnSuccess) {
            uint64_t bsMc = 0u;
            if (useStaging) {
                // Already copied into contiguous GPU-MC-mapped bsStagingBuf_; flush APU caches for VCN DMA.
                flushCpuRange(bsStagingBuf_.cpuPtr, in->bitstream_size);
                bsMc = bsStagingBuf_.gpuMcAddr;
            } else {
                const uint64_t off64 = static_cast<uint64_t>(in->bitstream_offset);
                if (off64 > (GAPU_VCN_GPU_MC_ADDR_MASK - bsBuf->gpuMcAddr)) {
                    result = kIOReturnDMAError;
                } else {
                    bsMc = bsBuf->gpuMcAddr + off64;
                    if (in->bitstream_size > (GAPU_VCN_GPU_MC_ADDR_MASK - bsMc) + 1ULL) {
                        result = kIOReturnDMAError;
                    }
                }
            }
            if (result == kIOReturnSuccess) {
                gapu_vcn_ib_addrs_t addrs {};
                addrs.valid_mask            = RDECODE_CMDBUF_FLAGS_MSG_BUFFER |
                                              RDECODE_CMDBUF_FLAGS_BITSTREAM_BUFFER |
                                              RDECODE_CMDBUF_FLAGS_DECODING_TARGET |
                                              RDECODE_CMDBUF_FLAGS_FEEDBACK_BUFFER |
                                              RDECODE_CMDBUF_FLAGS_SESSION_CONTEXT;
                addrs.msg_buffer_addr       = msgBuf_.gpuMcAddr;
                addrs.bitstream_buffer_addr = bsMc;
                addrs.target_buffer_addr    = outBuf->gpuMcAddr;
                addrs.feedback_buffer_addr  = feedbackBuf_.gpuMcAddr;
                addrs.session_context_addr  = sessionCtxBuf_.gpuMcAddr;

                size_t ibDw = gapu_vcn_build_decode_ib(
                    reinterpret_cast<uint32_t *>(ibBuf_.cpuPtr),
                    ibBuf_.byteSize / sizeof(uint32_t), vcnSeg0Base_, &addrs);
                if (ibDw == 0u) {
                    result = kIOReturnDMAError;
                } else {
                    GapuVcn3::lockVcn();
                    if (!GapuVcn3::prepareHardwareForDecode(*rec_)) {
                        needSyncGva = !rec_->vcnHealthy;
                        result      = kIOReturnNotReady;
                    } else {
                        uint64_t fence = nextFenceVal_++;
                        IOReturn subRc = submitIbLocked(static_cast<uint32_t>(ibDw),
                                                        static_cast<uint32_t>(fence),
                                                        kFrameSubmitTimeoutMs);
                        if (subRc == kIOReturnSuccess) {
                            sess->lastSubmittedFence = fence;
                            if (fence > completedFence_) {
                                completedFence_ = fence;
                            }
                            if (targetSurfIdx < GAPU_VCN_DPB_MAX_SURFACES) {
                                gapu_vcn_dpb_apply_refresh(&sess->dpb,
                                                           targetSurfIdx,
                                                           parsedRefreshFlags,
                                                           in->frame_width,
                                                           in->frame_height,
                                                           parsedOrderHint,
                                                           in->frame_number);
                            }
                            out->fence_value   = fence;
                            out->dpb_slot_used = targetSurfIdx;
                            out->status        = 0u;
                        } else {
                            // Fail closed cleanly (kIOReturnNotReady / kIOReturnBusy / kIOReturnTimeout).
                            result = subRc;
                        }
                        GapuVcn3::releaseHardwareAfterDecode(*rec_);
                    }
                    GapuVcn3::unlockVcn();
                }
            }
        }
    }

    IOLockUnlock(clientLock_);
    if (bsAlloc) {
        IOFree(bsAlloc, in->bitstream_size);
    }

    if (needSyncGva && rec_) {
        GapuPciOwner::syncGvaProperties(*rec_);
    }
    return result;
}

IOReturn AMDGarnetAPUVcnUserClient::handleWaitFence(const gapu_vcn_wait_fence_in_t *in,
                                                    gapu_vcn_wait_fence_out_t      *out) {
    memset(out, 0, sizeof(*out));
    if (!clientLock_ || closed_) {
        return kIOReturnNotOpen;
    }

    IOLockLock(clientLock_);
    DecodeSession *sess = findSessionLocked(in->session_id);
    if (!sess) {
        IOLockUnlock(clientLock_);
        return kIOReturnNotFound;
    }
    uint64_t lastCompleted = completedFence_;
    IOLockUnlock(clientLock_);

    if (in->fence_value == 0u || lastCompleted >= in->fence_value) {
        out->completed_fence = lastCompleted;
        out->completed       = 1u;
        out->status          = 0u;
        return kIOReturnSuccess;
    }

    uint32_t timeoutMs = in->timeout_ms;
    if (timeoutMs > GAPU_VCN_MAX_WAIT_MS) {
        timeoutMs = GAPU_VCN_MAX_WAIT_MS;
    }

    const uint32_t targetLo = static_cast<uint32_t>(in->fence_value & 0xFFFFFFFFULL);
    for (uint32_t elapsed = 0u; elapsed <= timeoutMs; ++elapsed) {
        IOLockLock(clientLock_);
        if (closed_ || !rec_ || !rec_->vcnHealthy) {
            IOLockUnlock(clientLock_);
            return kIOReturnAborted;
        }
        uint32_t hwFence = 0u;
        bool reached = readPrivateFenceValueLocked(&hwFence) &&
                       (static_cast<int32_t>(hwFence - targetLo) >= 0);
        if (reached) {
            if (in->fence_value > completedFence_) {
                completedFence_ = in->fence_value;
            }
            out->completed_fence = completedFence_;
            IOLockUnlock(clientLock_);
            out->completed = 1u;
            out->status    = 0u;
            return kIOReturnSuccess;
        }
        out->completed_fence = completedFence_;
        IOLockUnlock(clientLock_);
        if (elapsed < timeoutMs) {
            IOSleep(1u);
        }
    }

    out->completed = 0u;
    out->status    = 1u;
    return kIOReturnTimeout;
}
