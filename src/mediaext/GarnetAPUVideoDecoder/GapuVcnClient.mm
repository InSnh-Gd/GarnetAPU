// SPDX-License-Identifier: MIT
#import "GapuVcnClient.h"

#import <CoreFoundation/CoreFoundation.h>
#include <string.h>

namespace GapuMediaExt {

VcnClient::VcnClient() = default;

VcnClient::~VcnClient() {
    close();
}

void VcnClient::close() {
    if (connect_ != IO_OBJECT_NULL) {
        IOServiceClose(connect_);
        connect_ = IO_OBJECT_NULL;
    }
}

bool VcnClient::openAndVerify(gapu_vcn_caps_out_t *outCaps) {
    close();

    CFMutableDictionaryRef matching = IOServiceMatching(GAPU_VCN_PROVIDER_CLASS);
    if (!matching) {
        return false;
    }

    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, matching);
    if (service == IO_OBJECT_NULL) {
        return false;
    }

    kern_return_t kr = IOServiceOpen(service, mach_task_self(), GAPU_VCN_USERCLIENT_TYPE, &connect_);
    IOObjectRelease(service);
    if (kr != KERN_SUCCESS || connect_ == IO_OBJECT_NULL) {
        connect_ = IO_OBJECT_NULL;
        return false;
    }

    gapu_vcn_caps_out_t caps {};
    size_t outSize = sizeof(caps);
    kr = IOConnectCallStructMethod(connect_, GAPU_VCN_SEL_GET_CAPS,
                                   nullptr, 0, &caps, &outSize);
    if (kr != KERN_SUCCESS || outSize != sizeof(caps) ||
        caps.uapi_version != GAPU_VCN_UAPI_VERSION || caps.hw_ready == 0u) {
        close();
        return false;
    }

    if (outCaps) {
        *outCaps = caps;
    }
    return true;
}

bool VcnClient::createSession(gapu_vcn_codec_t  codec,
                              uint32_t          width,
                              uint32_t          height,
                              uint32_t          bitDepth,
                              gapu_vcn_pixfmt_t pixfmt,
                              uint32_t         *outSessionId) {
    if (connect_ == IO_OBJECT_NULL || !outSessionId) {
        return false;
    }

    gapu_vcn_create_session_in_t in {};
    in.uapi_version = GAPU_VCN_UAPI_VERSION;
    in.codec        = static_cast<uint32_t>(codec);
    in.width        = width;
    in.height       = height;
    in.bit_depth    = bitDepth;
    in.pixfmt       = static_cast<uint32_t>(pixfmt);

    gapu_vcn_create_session_out_t out {};
    size_t outSize = sizeof(out);
    kern_return_t kr = IOConnectCallStructMethod(
        connect_, GAPU_VCN_SEL_CREATE_SESSION, &in, sizeof(in), &out, &outSize);
    if (kr != KERN_SUCCESS || outSize != sizeof(out) || out.session_id == 0u) {
        return false;
    }

    *outSessionId = out.session_id;
    return true;
}

void VcnClient::destroySession(uint32_t sessionId) {
    if (connect_ == IO_OBJECT_NULL || sessionId == 0u) {
        return;
    }
    gapu_vcn_destroy_session_in_t in {};
    in.session_id = sessionId;
    (void)IOConnectCallStructMethod(
        connect_, GAPU_VCN_SEL_DESTROY_SESSION, &in, sizeof(in), nullptr, nullptr);
}

bool VcnClient::registerSharedBuffer(uint32_t            sessionId,
                                     gapu_vcn_buf_kind_t kind,
                                     uint32_t            dpbSlot,
                                     const void         *baseAddr,
                                     size_t              byteSize,
                                     uint32_t            strideBytes,
                                     uint32_t            chromaOffset,
                                     uint32_t            iosurfaceId,
                                     uint32_t            flags,
                                     uint32_t           *outHandle) {
    if (connect_ == IO_OBJECT_NULL || !baseAddr || byteSize == 0u || !outHandle) {
        return false;
    }

    gapu_vcn_register_buffer_in_t in {};
    in.session_id    = sessionId;
    in.kind          = static_cast<uint32_t>(kind);
    in.dpb_slot      = dpbSlot;
    in.flags         = flags;
    in.user_addr     = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(baseAddr));
    in.byte_size     = static_cast<uint64_t>(byteSize);
    in.iosurface_id  = iosurfaceId;
    in.stride_bytes  = strideBytes;
    in.chroma_offset = chromaOffset;

    gapu_vcn_register_buffer_out_t out {};
    size_t outSize = sizeof(out);
    kern_return_t kr = IOConnectCallStructMethod(
        connect_, GAPU_VCN_SEL_REGISTER_BUFFER, &in, sizeof(in), &out, &outSize);
    if (kr != KERN_SUCCESS || outSize != sizeof(out) || out.buffer_handle == 0u) {
        return false;
    }

    *outHandle = out.buffer_handle;
    return true;
}

bool VcnClient::unregisterBuffer(uint32_t sessionId, uint32_t bufferHandle) {
    if (connect_ == IO_OBJECT_NULL || sessionId == 0u || bufferHandle == 0u) {
        return false;
    }
    gapu_vcn_unregister_buffer_in_t in {};
    in.session_id    = sessionId;
    in.buffer_handle = bufferHandle;
    kern_return_t kr = IOConnectCallStructMethod(
        connect_, GAPU_VCN_SEL_UNREGISTER_BUFFER, &in, sizeof(in), nullptr, nullptr);
    return kr == KERN_SUCCESS;
}

bool VcnClient::submitDecodeFrame(const gapu_vcn_submit_frame_in_t *in,
                                  gapu_vcn_submit_frame_out_t      *out) {
    if (connect_ == IO_OBJECT_NULL || !in || !out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    size_t outSize = sizeof(*out);
    kern_return_t kr = IOConnectCallStructMethod(
        connect_, GAPU_VCN_SEL_SUBMIT_FRAME, in, sizeof(*in), out, &outSize);
    return kr == KERN_SUCCESS && outSize == sizeof(*out);
}

bool VcnClient::waitFence(uint32_t sessionId,
                          uint64_t fenceValue,
                          uint32_t timeoutMs,
                          bool    *outCompleted) {
    if (connect_ == IO_OBJECT_NULL || sessionId == 0u) {
        return false;
    }
    gapu_vcn_wait_fence_in_t in {};
    in.session_id  = sessionId;
    in.timeout_ms  = timeoutMs;
    in.fence_value = fenceValue;

    gapu_vcn_wait_fence_out_t out {};
    size_t outSize = sizeof(out);
    kern_return_t kr = IOConnectCallStructMethod(
        connect_, GAPU_VCN_SEL_WAIT_FENCE, &in, sizeof(in), &out, &outSize);
    if (kr != KERN_SUCCESS || outSize != sizeof(out)) {
        return false;
    }
    if (outCompleted) {
        *outCompleted = (out.completed != 0u);
    }
    return true;
}

} // namespace GapuMediaExt
