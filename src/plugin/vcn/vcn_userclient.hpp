// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_VCN_VCN_USERCLIENT_HPP
#define GARNETAPU_VCN_VCN_USERCLIENT_HPP

#include "gapu_vcn_rdecode.h"
#include "gapu_vcn_uapi.h"
#include "pci_owner.hpp"

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>

/*
 * Kernel IOUserClient bridge for Phase 2 AV1/VP9 MediaExtension hardware decode
 * on AMD Radeon 610M (VCN 3.1.2 / 3.1.1).
 *
 * - Default ON; cleanly disabled/refused when "-gapunomediaext", "-gapunovcn",
 *   or !rec->vcnHealthy.
 * - Serializes all VCN hardware operations via GapuVcn3::lockVcn() (D17) and
 *   shares GapuVcn3's SMU power-gate + vcnboost state machine with AppleGVA.
 * - Enforces 44-bit DMA mapping (< 16 TiB) via IODMACommand on all caller
 *   bitstream, DPB, and output buffers.
 * - Zero IOGraphicsFamily / IONDRVSupport static imports (100% BootKC safe).
 */
class AMDGarnetAPUVcnUserClient : public IOUserClient {
    OSDeclareDefaultStructors(AMDGarnetAPUVcnUserClient);

public:
    // Static factory matching AMDGarnetAPUBootDisplayController::UserClientFactoryFn.
    static IOReturn createUserClient(IOService     *provider,
                                     task_t         owningTask,
                                     void          *securityID,
                                     UInt32         type,
                                     OSDictionary  *properties,
                                     IOUserClient **handler);

    static bool isMediaExtEnabled(const GapuDeviceRecord *rec);

    bool initWithTask(task_t        owningTask,
                      void         *securityToken,
                      UInt32        type,
                      OSDictionary *properties) APPLE_KEXT_OVERRIDE;
    bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
    void free() APPLE_KEXT_OVERRIDE;

    IOReturn clientClose() APPLE_KEXT_OVERRIDE;
    IOReturn clientDied() APPLE_KEXT_OVERRIDE;

    IOReturn externalMethod(uint32_t                   selector,
                            IOExternalMethodArguments *arguments,
                            IOExternalMethodDispatch  *dispatch,
                            OSObject                  *target,
                            void                      *reference) APPLE_KEXT_OVERRIDE;

private:
    struct KernelDmaBuffer {
        IOBufferMemoryDescriptor *mem;
        IODMACommand             *dmaCmd;
        uint64_t                  dmaAddr;       // 44-bit host physical DMA address
        uint64_t                  gpuMcAddr;     // MMHUB VMID 0 GPU MC address (AGP or GART)
        bool                      mappedViaGart;
        uint8_t                  *cpuPtr;
        size_t                    byteSize;
    };

    struct ClientBufferSlot {
        bool                active;
        uint32_t            handle;
        uint32_t            sessionId;
        gapu_vcn_buf_kind_t kind;
        uint32_t            dpbSlot;
        uint32_t            flags;
        uint32_t            iosurfaceId;
        uint32_t            strideBytes;
        uint32_t            chromaOffset;
        uint32_t            mappedSegments;
        uint64_t            byteSize;
        uint64_t            dmaAddr;       // 44-bit host physical DMA address
        uint64_t            gpuMcAddr;     // MMHUB VMID 0 GPU MC address (AGP or GART)
        bool                mappedViaGart;
        IODirection         direction;
        IOMemoryDescriptor *memDesc;
        IODMACommand       *dmaCmd;
    };

    struct DecodeSession {
        bool               active;
        uint32_t           sessionId;
        uint32_t           streamHandle;
        gapu_vcn_codec_t   codec;
        uint32_t           width;
        uint32_t           height;
        uint32_t           bitDepth;
        gapu_vcn_pixfmt_t  pixfmt;
        uint32_t           feedbackSeq;
        uint64_t           lastSubmittedFence;
        gapu_av1_seq_hdr_t av1Seq;
        gapu_vcn_dpb_t     dpb;
    };

    struct ParseScratch {
        gapu_av1_frame_hdr_t  av1Frame;
        gapu_vp9_frame_hdr_t  vp9Frame;
        gapu_vp9_superframe_t vp9Superframe;
        gapu_ref_frame_info_t refInfo[GAPU_VCN_MAX_DPB_SLOTS];
    };

    static const IOExternalMethodDispatch sMethods[GAPU_VCN_SEL_COUNT];

    static IOReturn sGetCaps(OSObject *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sCreateSession(OSObject *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sDestroySession(OSObject *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sRegisterBuffer(OSObject *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sUnregisterBuffer(OSObject *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sSubmitFrame(OSObject *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sWaitFence(OSObject *target, void *ref, IOExternalMethodArguments *args);

    IOReturn handleGetCaps(gapu_vcn_caps_out_t *out);
    IOReturn handleCreateSession(const gapu_vcn_create_session_in_t *in,
                                 gapu_vcn_create_session_out_t      *out);
    IOReturn handleDestroySession(const gapu_vcn_destroy_session_in_t *in);
    IOReturn handleRegisterBuffer(const gapu_vcn_register_buffer_in_t *in,
                                  gapu_vcn_register_buffer_out_t      *out);
    IOReturn handleUnregisterBuffer(const gapu_vcn_unregister_buffer_in_t *in);
    IOReturn handleSubmitFrame(const gapu_vcn_submit_frame_in_t *in,
                               gapu_vcn_submit_frame_out_t      *out);
    IOReturn handleWaitFence(const gapu_vcn_wait_fence_in_t *in,
                             gapu_vcn_wait_fence_out_t      *out);

    bool allocKernelDmaBuffer(size_t byteSize, KernelDmaBuffer *outBuf);
    void freeKernelDmaBuffer(KernelDmaBuffer *buf);
    bool mapBufferToGpuMc(IOMemoryDescriptor *desc,
                          uint64_t            hostPhysAddr,
                          uint64_t            byteSize,
                          bool                readOnly,
                          uint64_t           *outGpuMcAddr,
                          bool               *outMappedViaGart);
    bool ensureKernelBuffersMappedLocked();
    void releaseBufferSlotLocked(ClientBufferSlot &slot);
    void teardownResourcesLocked();
    void teardownAllResources();

    bool     discoverVcnSeg0Base();
    IOReturn submitIbLocked(uint32_t ibDwords, uint32_t fenceVal, uint32_t pollTimeoutMs);
    bool     readPrivateFenceValueLocked(uint32_t *outFence);

    DecodeSession    *findSessionLocked(uint32_t sessionId);
    ClientBufferSlot *findBufferLocked(uint32_t sessionId, uint32_t handle);

    task_t            owningTask_     = nullptr;
    IOService        *provider_       = nullptr;
    GapuDeviceRecord *rec_            = nullptr;
    IOLock           *clientLock_     = nullptr;
    bool              closed_         = false;
    bool              vcnSeg0Ready_   = false;
    bool              ringReady_      = false;
    uint32_t          vcnSeg0Base_    = 0u;
    uint32_t          mmhubSeg1Base_  = 0u;
    uint32_t          nextSessionId_  = 1u;
    uint32_t          nextBufHandle_  = 1u;
    uint64_t          nextFenceVal_   = 1u;
    uint64_t          completedFence_ = 0u;

    DecodeSession    *sessions_       = nullptr; // GAPU_VCN_MAX_SESSIONS
    ClientBufferSlot *buffers_        = nullptr; // GAPU_VCN_MAX_BUFFERS
    ParseScratch     *scratch_        = nullptr;

    KernelDmaBuffer   msgBuf_         {};
    KernelDmaBuffer   ibBuf_          {};
    KernelDmaBuffer   feedbackBuf_    {};
    KernelDmaBuffer   sessionCtxBuf_  {};
    KernelDmaBuffer   ringBuf_        {};
    KernelDmaBuffer   bsStagingBuf_   {};
};

#endif // GARNETAPU_VCN_VCN_USERCLIENT_HPP
