/* SPDX-License-Identifier: MIT */
#include "agdc.hpp"

#include <libkern/libkern.h>
#include <string.h>

namespace {

struct __attribute__((packed)) GapuAgdcBasicInfo {
    uint32_t version;
    uint32_t vendorId;
    uint32_t deviceId;
    uint32_t fbCount;
    uint32_t portCount;
    uint32_t flags;
    uint32_t reserved[4];
    uint32_t policyKind; /* offset 0x28 checked by AGDC::start */
};
static_assert(sizeof(GapuAgdcBasicInfo) == 0x2cu, "AGDC basic info must be 0x2c bytes");

struct __attribute__((packed)) GapuAgdcGpuCap {
    uint32_t version;
    uint32_t fbCount;
    uint32_t portCount;
    uint32_t maxStreams;
    uint32_t maxLinks;
    uint32_t reserved[50];
};
static_assert(sizeof(GapuAgdcGpuCap) == 0xdcu, "AGDC GPU cap must be 0xdc bytes");

struct __attribute__((packed)) GapuAgdcLinkConfig {
    uint32_t portIndex;
    uint32_t linkRate;
    uint32_t laneCount;
    uint32_t bitsPerComponent;
    uint32_t pixelEncoding;
    uint32_t flags;
};

struct __attribute__((packed)) GapuAgdcPortStatus {
    uint32_t portIndex;
    uint32_t status;    /* bit 0 = connected, bit 1 = online */
    uint32_t portType;  /* 1 = virtual/DP */
    uint32_t reserved;
};

} /* namespace */

void GapuAgdcResponder::init(GapuDisplayHead *heads,
                             uint32_t         headCount,
                             uint32_t         realDeviceId) {
    heads_        = heads;
    headCount_    = headCount > kGapuMaxDisplayHeads ? kGapuMaxDisplayHeads : headCount;
    realDeviceId_ = realDeviceId;
}

IOReturn GapuAgdcResponder::handleDeviceAttribute(uint32_t    selector,
                                                  const void *inBuf,
                                                  size_t      inLen,
                                                  void       *outBuf,
                                                  size_t     *outLen) {
    if (!heads_ || headCount_ == 0) {
        return kIOReturnNotReady;
    }

    switch (selector) {
    case kGapuAgdcGetBasicInfo: {
        if (!outBuf || !outLen || *outLen < sizeof(GapuAgdcBasicInfo)) {
            return kIOReturnBadArgument;
        }
        GapuAgdcBasicInfo info;
        memset(&info, 0, sizeof(info));
        info.version    = 2u;
        info.vendorId   = 0x1002u;
        info.deviceId   = realDeviceId_;
        info.fbCount    = headCount_;
        info.portCount  = headCount_;
        info.policyKind = 2u;
        memcpy(outBuf, &info, sizeof(info));
        *outLen = sizeof(info);
        return kIOReturnSuccess;
    }

    case kGapuAgdcSetFbOnline: {
        if (!inBuf || inLen < sizeof(uint32_t) * 2u) {
            return kIOReturnBadArgument;
        }
        uint32_t req[2];
        memcpy(req, inBuf, sizeof(req));
        if (req[0] >= headCount_) {
            return kIOReturnBadArgument;
        }
        heads_[req[0]].online = (req[1] != 0u);
        return kIOReturnSuccess;
    }

    case kGapuAgdcGetLinkConfig: {
        if (!outBuf || !outLen || *outLen < sizeof(GapuAgdcLinkConfig)) {
            return kIOReturnBadArgument;
        }
        uint32_t port = 0u;
        if (inBuf && inLen >= sizeof(uint32_t)) {
            memcpy(&port, inBuf, sizeof(port));
        }
        if (port >= headCount_) {
            return kIOReturnBadArgument;
        }
        GapuAgdcLinkConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.portIndex        = port;
        cfg.linkRate         = 0x14u; /* HBR2 nominal for Mode 2 vfb */
        cfg.laneCount        = 4u;
        cfg.bitsPerComponent = 8u;
        cfg.pixelEncoding    = 1u; /* RGB444 */
        cfg.flags            = heads_[port].online ? 1u : 0u;
        memcpy(outBuf, &cfg, sizeof(cfg));
        *outLen = sizeof(cfg);
        return kIOReturnSuccess;
    }

    case kGapuAgdcGetPortStatus: {
        if (!outBuf || !outLen || *outLen < sizeof(GapuAgdcPortStatus)) {
            return kIOReturnBadArgument;
        }
        uint32_t port = 0u;
        if (inBuf && inLen >= sizeof(uint32_t)) {
            memcpy(&port, inBuf, sizeof(port));
        }
        if (port >= headCount_) {
            return kIOReturnBadArgument;
        }
        GapuAgdcPortStatus st;
        memset(&st, 0, sizeof(st));
        st.portIndex = port;
        st.status    = (heads_[port].active ? 1u : 0u) | (heads_[port].online ? 2u : 0u);
        st.portType  = 1u;
        memcpy(outBuf, &st, sizeof(st));
        *outLen = sizeof(st);
        return kIOReturnSuccess;
    }

    case kGapuAgdcGetCallbackCaps: {
        if (!outBuf || !outLen || *outLen < sizeof(uint32_t)) {
            return kIOReturnBadArgument;
        }
        uint32_t caps = 0u;
        memcpy(outBuf, &caps, sizeof(caps));
        *outLen = sizeof(caps);
        return kIOReturnSuccess;
    }

    case kGapuAgdcGetDiagInfoSize: {
        if (!outBuf || !outLen || *outLen < sizeof(uint32_t)) {
            return kIOReturnBadArgument;
        }
        uint32_t diagSize = 64u;
        memcpy(outBuf, &diagSize, sizeof(diagSize));
        *outLen = sizeof(diagSize);
        return kIOReturnSuccess;
    }

    case kGapuAgdcGetDiagInfo: {
        if (!outBuf || !outLen || *outLen == 0u) {
            return kIOReturnBadArgument;
        }
        char text[64];
        memset(text, 0, sizeof(text));
        snprintf(text, sizeof(text), "GarnetAPU heads=%u dev=0x%04x",
                 headCount_, realDeviceId_);
        size_t copyLen = *outLen < sizeof(text) ? *outLen : sizeof(text);
        memcpy(outBuf, text, copyLen);
        *outLen = copyLen;
        return kIOReturnSuccess;
    }

    case kGapuAgdcGetGpuCap: {
        if (!outBuf || !outLen || *outLen < sizeof(GapuAgdcGpuCap)) {
            return kIOReturnBadArgument;
        }
        GapuAgdcGpuCap cap;
        memset(&cap, 0, sizeof(cap));
        cap.version    = 2u;
        cap.fbCount    = headCount_;
        cap.portCount  = headCount_;
        cap.maxStreams = headCount_;
        cap.maxLinks   = headCount_;
        memcpy(outBuf, &cap, sizeof(cap));
        *outLen = sizeof(cap);
        return kIOReturnSuccess;
    }

    default:
        return kIOReturnUnsupported;
    }
}
