// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_MEDIAEXT_VCN_CLIENT_H
#define GARNETAPU_MEDIAEXT_VCN_CLIENT_H

#import <CoreVideo/CoreVideo.h>
#import <IOKit/IOKitLib.h>
#import <IOSurface/IOSurface.h>

#include "gapu_vcn_uapi.h"

#include <stdint.h>

namespace GapuMediaExt {

class VcnClient {
public:
    VcnClient();
    ~VcnClient();

    VcnClient(const VcnClient &) = delete;
    VcnClient &operator=(const VcnClient &) = delete;

    // Connect to AMDGarnetAPUBootDisplayController via GAPU_VCN_USERCLIENT_TYPE
    // and query hardware caps. Fails closed if unavailable or hw_ready == 0.
    bool openAndVerify(gapu_vcn_caps_out_t *outCaps);
    void close();
    bool isConnected() const { return connect_ != IO_OBJECT_NULL; }

    bool createSession(gapu_vcn_codec_t  codec,
                       uint32_t          width,
                       uint32_t          height,
                       uint32_t          bitDepth,
                       gapu_vcn_pixfmt_t pixfmt,
                       uint32_t         *outSessionId);

    void destroySession(uint32_t sessionId);

    bool registerSharedBuffer(uint32_t            sessionId,
                              gapu_vcn_buf_kind_t kind,
                              uint32_t            dpbSlot,
                              const void         *baseAddr,
                              size_t              byteSize,
                              uint32_t            strideBytes,
                              uint32_t            chromaOffset,
                              uint32_t            iosurfaceId,
                              uint32_t            flags,
                              uint32_t           *outHandle);

    bool unregisterBuffer(uint32_t sessionId, uint32_t bufferHandle);

    bool submitDecodeFrame(const gapu_vcn_submit_frame_in_t *in,
                           gapu_vcn_submit_frame_out_t      *out);

    bool waitFence(uint32_t sessionId,
                   uint64_t fenceValue,
                   uint32_t timeoutMs,
                   bool    *outCompleted);

private:
    io_connect_t connect_ = IO_OBJECT_NULL;
};

} // namespace GapuMediaExt

#endif // GARNETAPU_MEDIAEXT_VCN_CLIENT_H
