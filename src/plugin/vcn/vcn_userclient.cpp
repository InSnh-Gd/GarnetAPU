// SPDX-License-Identifier: MIT
#include "vcn_userclient.hpp"

#include "gapu_ipdisc.h"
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
constexpr size_t   kRingBufBytes        = 16u * 1024u;
constexpr size_t   kBsStagingBufBytes   = 2u * 1024u * 1024u;
constexpr uint32_t kRingSizeDwords      = static_cast<uint32_t>(kRingBufBytes / sizeof(uint32_t));
constexpr uint32_t kMaxDmaSegments      = 64u;

constexpr size_t   kIpDiscTmrTailOffset = 64u * 1024u;
constexpr size_t   kIpDiscTmrSize       = 10u * 1024u;
constexpr uint32_t kRegMmIndexByte      = 0x0000u;
constexpr uint32_t kRegMmDataByte       = 0x0004u;
constexpr uint32_t kRegMmIndexHiByte    = 0x0018u;
constexpr uint32_t kMmIndexVramMask     = 0x80000000u;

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

GapuDeviceRecord *resolveOwnedDevice(IOService *provider) {
    if (provider) {
        if (auto *pci = OSDynamicCast(IOPCIDevice, provider)) {
            if (GapuDeviceRecord *rec = GapuPciOwner::findByPci(pci)) {
                return rec;
            }
        }
        if (IORegistryEntry *parent = provider->getParentEntry(gIOServicePlane)) {
            if (auto *pci = OSDynamicCast(IOPCIDevice, parent)) {
                if (GapuDeviceRecord *rec = GapuPciOwner::findByPci(pci)) {
                    return rec;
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
        !allocKernelDmaBuffer(kRingBufBytes, &ringBuf_) ||
        !allocKernelDmaBuffer(kBsStagingBufBytes, &bsStagingBuf_)) {
        SYSLOG("gapu", "[vcn-uc] failed to allocate 44-bit DMA command buffers");
        teardownAllResources();
        return false;
    }

    vcnSeg0Ready_ = discoverVcnSeg0Base();
    ringReady_    = false;
    if (vcnSeg0Ready_ && rec_) {
        GapuVcn3::lockVcn();
        ringReady_ = verifyHardwareRingOwnedLocked();
        if (ringReady_) {
            uint32_t wptr = 0u;
            const uint32_t wptrOff = (vcnSeg0Base_ + GAPU_VCN3_MMUVD_RBC_RB_WPTR) * 4u;
            if (GapuPciOwner::readMmio32(*rec_, wptrOff, &wptr) && wptr < kRingSizeDwords) {
                ringWptrDw_ = wptr;
            }
        }
        GapuVcn3::unlockVcn();
    }

    SYSLOG("gapu", "[vcn-uc] started (vcnSeg0=0x%x ringReady=%u)",
           vcnSeg0Base_, ringReady_ ? 1u : 0u);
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
    buf->dmaAddr  = 0u;
    buf->cpuPtr   = nullptr;
    buf->byteSize = 0u;
}

void AMDGarnetAPUVcnUserClient::releaseBufferSlotLocked(ClientBufferSlot &slot) {
    if (!slot.active) {
        return;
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
        if (gapu_ipdisc_parse(tmrBuf, kIpDiscTmrSize, &view) == GAPU_IPDISC_OK &&
            gapu_ipdisc_find_ip(tmrBuf, kIpDiscTmrSize, &view, GAPU_HWID_VCN, 0u, &vcnIp) == GAPU_IPDISC_OK &&
            vcnIp.num_bases > 0u) {
            vcnSeg0Base_ = vcnIp.bases[0];
            found        = true;
        }
    }

    IOFree(tmrBuf, kIpDiscTmrSize);
    return found;
}

bool AMDGarnetAPUVcnUserClient::verifyHardwareRingOwnedLocked() {
    // Caller must hold GapuVcn3::lockVcn().
    // Never advance hardware MMUVD_RBC_RB_WPTR unless hardware LMI_RBC_64BIT_BAR
    // actually matches our private 44-bit ringBuf_.dmaAddr and RB_NO_FETCH is clear.
    if (!rec_ || !vcnSeg0Ready_ || ringBuf_.dmaAddr == 0u || !GapuPciOwner::ensureMmioMapped(*rec_)) {
        return false;
    }

    const uint32_t cntlOff   = (vcnSeg0Base_ + GAPU_VCN3_MMUVD_RBC_RB_CNTL) * 4u;
    const uint32_t baseLoOff = (vcnSeg0Base_ + GAPU_VCN3_MMUVD_LMI_RBC_64BIT_BAR_LO) * 4u;
    const uint32_t baseHiOff = (vcnSeg0Base_ + GAPU_VCN3_MMUVD_LMI_RBC_64BIT_BAR_HI) * 4u;

    uint32_t cntl = 0u, baseLo = 0u, baseHi = 0u;
    if (!GapuPciOwner::readMmio32(*rec_, cntlOff, &cntl) ||
        !GapuPciOwner::readMmio32(*rec_, baseLoOff, &baseLo) ||
        !GapuPciOwner::readMmio32(*rec_, baseHiOff, &baseHi)) {
        return false;
    }
    if (cntl == 0xFFFFFFFFu || baseLo == 0xFFFFFFFFu || baseHi == 0xFFFFFFFFu) {
        return false;
    }
    if ((cntl & 1u) != 0u) {
        // Bit 0 (RB_NO_FETCH) set -> RBC ring is halted/disabled.
        return false;
    }

    const uint64_t hwRingBase = (static_cast<uint64_t>(baseHi) << 32) | static_cast<uint64_t>(baseLo);
    return hwRingBase == ringBuf_.dmaAddr;
}

bool AMDGarnetAPUVcnUserClient::submitIbLocked(uint32_t ibDwords, uint32_t fenceVal) {
    // Caller must hold clientLock_ and GapuVcn3::lockVcn().
    if (!rec_ || !vcnSeg0Ready_ || !ringReady_ || !ringBuf_.cpuPtr || ibDwords == 0u) {
        return false;
    }
    if (!verifyHardwareRingOwnedLocked()) {
        ringReady_ = false;
        return false;
    }

    uint32_t rbPkt[24];
    size_t pktDw = gapu_vcn_build_rb_submit(
        rbPkt, arrsize(rbPkt), ibBuf_.dmaAddr, ibDwords, feedbackBuf_.dmaAddr, fenceVal);
    if (pktDw == 0u || pktDw >= kRingSizeDwords) {
        return false;
    }

    const uint32_t rptrOff = (vcnSeg0Base_ + GAPU_VCN3_MMUVD_RBC_RB_RPTR) * 4u;
    const uint32_t wptrOff = (vcnSeg0Base_ + GAPU_VCN3_MMUVD_RBC_RB_WPTR) * 4u;

    uint32_t rptr = 0u;
    if (!GapuPciOwner::readMmio32(*rec_, rptrOff, &rptr)) {
        return false;
    }
    rptr %= kRingSizeDwords;
    uint32_t freeDw = (rptr > ringWptrDw_) ? (rptr - ringWptrDw_ - 1u)
                                           : (kRingSizeDwords - (ringWptrDw_ - rptr) - 1u);
    if (freeDw < static_cast<uint32_t>(pktDw)) {
        return false;
    }

    auto *ringDw = reinterpret_cast<volatile uint32_t *>(ringBuf_.cpuPtr);
    for (size_t i = 0u; i < pktDw; ++i) {
        ringDw[ringWptrDw_] = rbPkt[i];
        ringWptrDw_         = (ringWptrDw_ + 1u) % kRingSizeDwords;
    }

    __sync_synchronize();
    if (!GapuPciOwner::writeMmio32(*rec_, wptrOff, ringWptrDw_)) {
        return false;
    }
    return true;
}

bool AMDGarnetAPUVcnUserClient::readHwFenceValueLocked(uint32_t *outFence) {
    if (!outFence || closed_ || !rec_ || !vcnSeg0Ready_ || !GapuPciOwner::ensureMmioMapped(*rec_)) {
        return false;
    }
    const uint32_t scratch9Off = (vcnSeg0Base_ + GAPU_VCN3_MMUVD_SCRATCH9) * 4u;
    uint32_t val = 0u;
    if (!GapuPciOwner::readMmio32(*rec_, scratch9Off, &val) || val == 0xFFFFFFFFu) {
        return false;
    }
    *outFence = val;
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
        out->codec_mask = GAPU_VCN_CAP_CODEC_AV1 | GAPU_VCN_CAP_CODEC_VP9;
        out->flags      = GAPU_VCN_CAP_FLAG_DYNAMIC_DPB_T2 |
                          GAPU_VCN_CAP_FLAG_10BIT_P010 |
                          GAPU_VCN_CAP_FLAG_FILM_GRAIN;
        if (ringReady_) {
            out->flags |= GAPU_VCN_CAP_FLAG_RING_READY;
        }
        out->hw_ready = ringReady_ ? 1u : 0u;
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
                addrs.msg_buffer_addr      = msgBuf_.dmaAddr;
                addrs.session_context_addr = sessionCtxBuf_.dmaAddr;
                addrs.feedback_buffer_addr = feedbackBuf_.dmaAddr;

                size_t ibDw = gapu_vcn_build_decode_ib(
                    reinterpret_cast<uint32_t *>(ibBuf_.cpuPtr),
                    ibBuf_.byteSize / sizeof(uint32_t), &addrs);
                if (ibDw > 0u) {
                    (void)submitIbLocked(static_cast<uint32_t>(ibDw),
                                         static_cast<uint32_t>(nextFenceVal_++));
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
                addrs.msg_buffer_addr      = msgBuf_.dmaAddr;
                addrs.session_context_addr = sessionCtxBuf_.dmaAddr;
                addrs.feedback_buffer_addr = feedbackBuf_.dmaAddr;
                size_t ibDw = gapu_vcn_build_decode_ib(
                    reinterpret_cast<uint32_t *>(ibBuf_.cpuPtr),
                    ibBuf_.byteSize / sizeof(uint32_t), &addrs);
                if (ibDw > 0u) {
                    (void)submitIbLocked(static_cast<uint32_t>(ibDw),
                                         static_cast<uint32_t>(nextFenceVal_++));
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

    // OUTPUT and DPB targets are programmed into VCN as flat contiguous physical addresses;
    // reject scatter-gather discontiguous buffers so hardware never corrupts adjacent RAM.
    const bool needContiguous = (in->kind == GAPU_VCN_BUF_OUTPUT || in->kind == GAPU_VCN_BUF_DPB);
    if (!dmaValid || totalSegs == 0u || baseDma == 0u || mappedBytes < in->byte_size ||
        (needContiguous && (totalSegs != 1u || firstSegLen < in->byte_size))) {
        dma->clearMemoryDescriptor(true);
        dma->release();
        md->complete(dir);
        md->release();
        return kIOReturnDMAError;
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
    slot->direction      = dir;
    slot->memDesc        = md;
    slot->dmaCmd         = dma;

    if (slot->kind == GAPU_VCN_BUF_DPB) {
        if (!gapu_vcn_dpb_bind_surface(&sess->dpb,
                                       static_cast<uint8_t>(in->dpb_slot),
                                       handle,
                                       baseDma,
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
    if (outBuf->mappedSegments != 1u || !isValid44BitRange(outBuf->dmaAddr, outBuf->byteSize)) {
        IOLockUnlock(clientLock_);
        return kIOReturnDMAError;
    }

    const bool useStaging = (bsStagingBuf_.cpuPtr != nullptr &&
                             in->bitstream_size <= bsStagingBuf_.byteSize);
    if (!useStaging && bsBuf->mappedSegments != 1u) {
        // Oversized (> 2 MiB) discontiguous bitstream cannot be staged into bsStagingBuf_.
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
        if (!sess || !bsBuf || !outBuf || !scratch_ ||
            bsBuf->kind != GAPU_VCN_BUF_BITSTREAM ||
            (outBuf->kind != GAPU_VCN_BUF_OUTPUT && outBuf->kind != GAPU_VCN_BUF_DPB) ||
            static_cast<uint64_t>(in->bitstream_offset) > bsBuf->byteSize ||
            static_cast<uint64_t>(in->bitstream_size) > (bsBuf->byteSize - in->bitstream_offset) ||
            in->codec != static_cast<uint32_t>(sess->codec) ||
            bsBuf->mappedSegments != 1u ||
            outBuf->mappedSegments != 1u ||
            !isValid44BitRange(outBuf->dmaAddr, outBuf->byteSize)) {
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
        decParams.output_dma_addr      = outBuf->dmaAddr;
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
            uint64_t bsDma = 0u;
            if (useStaging) {
                // Already copied into contiguous 44-bit bsStagingBuf_.
                bsDma = bsStagingBuf_.dmaAddr;
            } else {
                bsDma = bsBuf->dmaAddr + static_cast<uint64_t>(in->bitstream_offset);
                if (!isValid44BitRange(bsDma, in->bitstream_size)) {
                    result = kIOReturnDMAError;
                }
            }
            if (result == kIOReturnSuccess) {
                gapu_vcn_ib_addrs_t addrs {};
                addrs.valid_mask            = RDECODE_CMDBUF_FLAGS_MSG_BUFFER |
                                              RDECODE_CMDBUF_FLAGS_BITSTREAM_BUFFER |
                                              RDECODE_CMDBUF_FLAGS_DECODING_TARGET |
                                              RDECODE_CMDBUF_FLAGS_FEEDBACK_BUFFER |
                                              RDECODE_CMDBUF_FLAGS_SESSION_CONTEXT;
                addrs.msg_buffer_addr       = msgBuf_.dmaAddr;
                addrs.bitstream_buffer_addr = bsDma;
                addrs.target_buffer_addr    = outBuf->dmaAddr;
                addrs.feedback_buffer_addr  = feedbackBuf_.dmaAddr;
                addrs.session_context_addr  = sessionCtxBuf_.dmaAddr;

                size_t ibDw = gapu_vcn_build_decode_ib(
                    reinterpret_cast<uint32_t *>(ibBuf_.cpuPtr),
                    ibBuf_.byteSize / sizeof(uint32_t), &addrs);
                if (ibDw == 0u) {
                    result = kIOReturnDMAError;
                } else {
                    GapuVcn3::lockVcn();
                    if (!GapuVcn3::prepareHardwareForDecode(*rec_)) {
                        needSyncGva = !rec_->vcnHealthy;
                        result      = kIOReturnNotReady;
                    } else {
                        uint64_t fence = nextFenceVal_++;
                        if (submitIbLocked(static_cast<uint32_t>(ibDw), static_cast<uint32_t>(fence))) {
                            sess->lastSubmittedFence = fence;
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
                            // Fail closed cleanly if VCN RBC ring is unavailable at runtime.
                            result = kIOReturnNotReady;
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
        bool reached = readHwFenceValueLocked(&hwFence) &&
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
