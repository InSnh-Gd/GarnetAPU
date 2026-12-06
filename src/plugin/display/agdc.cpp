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

struct __attribute__((packed)) GapuAgdcStreamConfig {
    uint32_t portIndex;
    uint32_t width;
    uint32_t height;
    uint32_t refreshHz;
    uint32_t pixelClockKhz;
    uint32_t bitsPerComponent;
    uint32_t flags; /* bit 0=online, bit 1=physical, bit 2=DSC, bit 3=FRL, bit 4=audio */
    uint32_t reserved;
};

struct __attribute__((packed)) GapuAgdcPortCapabilities {
    uint32_t portIndex;
    uint32_t portType;     /* 1=DP/virtual, 2=HDMI, 3=eDP */
    uint32_t maxLinkRate;  /* DPCD code or FRL rate */
    uint32_t maxLaneCount;
    uint32_t flags;        /* bit 0=physical, bit 1=eDP, bit 2=DSC, bit 3=FRL, bit 4=audio */
    uint32_t edidBlocks;
};

struct __attribute__((packed)) GapuAgdcPortStatus {
    uint32_t portIndex;
    uint32_t status;    /* bit 0 = connected, bit 1 = online, bit 2 = physical */
    uint32_t portType;  /* 1 = virtual/DP, 2 = HDMI, 3 = eDP */
    uint32_t reserved;
};

uint32_t agdcPortTypeCode(const GapuDisplayHead &h) {
    if (h.virtualHead) {
        return 1u; /* Preserve exact Mode 2 virtual/DP reporting */
    }
    switch (h.portType) {
    case kGapuPortHDMI:
        return 2u;
    case kGapuPortEDP:
        return 3u;
    case kGapuPortDP:
    default:
        return h.isEdp ? 3u : 1u;
    }
}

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
    if (!heads_ || headCount_ == 0u) {
        return kIOReturnNotReady;
    }

    switch (selector) {
    case kGapuAgdcGetBasicInfo: {
        if (!outBuf || !outLen || *outLen < sizeof(GapuAgdcBasicInfo)) {
            return kIOReturnBadArgument;
        }
        bool anyPhysical = false;
        for (uint32_t i = 0u; i < headCount_; ++i) {
            if (!heads_[i].virtualHead && heads_[i].active) {
                anyPhysical = true;
                break;
            }
        }
        GapuAgdcBasicInfo info;
        memset(&info, 0, sizeof(info));
        info.version    = 2u;
        info.vendorId   = 0x1002u;
        info.deviceId   = realDeviceId_;
        info.fbCount    = headCount_;
        info.portCount  = headCount_;
        info.flags      = anyPhysical ? 1u : 0u;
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
        const GapuDisplayHead &h = heads_[port];
        GapuAgdcLinkConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.portIndex = port;
        if (h.virtualHead) {
            cfg.linkRate         = 0x14u; /* HBR2 nominal for Mode 2 vfb */
            cfg.laneCount        = 4u;
            cfg.bitsPerComponent = 8u;
            cfg.pixelEncoding    = 1u; /* RGB444 */
            cfg.flags            = h.online ? 1u : 0u;
        } else {
            cfg.linkRate         = h.linkRateCode ? h.linkRateCode : 0x14u;
            cfg.laneCount        = (h.laneCount >= 1u && h.laneCount <= 4u) ? h.laneCount : 4u;
            cfg.bitsPerComponent = (h.bpc == 10u || h.bpc == 12u) ? h.bpc : 8u;
            cfg.pixelEncoding    = 1u; /* RGB444 */
            cfg.flags            = (h.online ? 1u : 0u) |
                                   (h.dscActive ? 2u : 0u) |
                                   (h.frlActive ? 4u : 0u) |
                                   (h.isEdp ? 8u : 0u);
        }
        memcpy(outBuf, &cfg, sizeof(cfg));
        *outLen = sizeof(cfg);
        return kIOReturnSuccess;
    }

    case kGapuAgdcGetStreamConfig: {
        if (!outBuf || !outLen || *outLen < sizeof(GapuAgdcStreamConfig)) {
            return kIOReturnBadArgument;
        }
        uint32_t port = 0u;
        if (inBuf && inLen >= sizeof(uint32_t)) {
            memcpy(&port, inBuf, sizeof(port));
        }
        if (port >= headCount_) {
            return kIOReturnBadArgument;
        }
        const GapuDisplayHead &h = heads_[port];
        GapuAgdcStreamConfig st;
        memset(&st, 0, sizeof(st));
        st.portIndex        = port;
        st.width            = h.width;
        st.height           = h.height;
        st.refreshHz        = h.refreshHz;
        st.pixelClockKhz    = h.pixelClockKhz;
        st.bitsPerComponent = (h.bpc == 10u || h.bpc == 12u) ? h.bpc : 8u;
        st.flags            = (h.online ? 1u : 0u) |
                              (!h.virtualHead ? 2u : 0u) |
                              (h.dscActive ? 4u : 0u) |
                              (h.frlActive ? 8u : 0u) |
                              (h.audioCapable ? 16u : 0u);
        memcpy(outBuf, &st, sizeof(st));
        *outLen = sizeof(st);
        return kIOReturnSuccess;
    }

    case kGapuAgdcGetEdidBlock: {
        if (!outBuf || !outLen || *outLen < GAPU_EDID_BLOCK_SIZE) {
            return kIOReturnBadArgument;
        }
        uint32_t port     = 0u;
        uint32_t blockIdx = 0u;
        if (inBuf && inLen >= sizeof(uint32_t)) {
            memcpy(&port, inBuf, sizeof(port));
        }
        if (inBuf && inLen >= sizeof(uint32_t) * 2u) {
            memcpy(&blockIdx, static_cast<const uint8_t *>(inBuf) + sizeof(uint32_t), sizeof(blockIdx));
        }
        if (port >= headCount_) {
            return kIOReturnBadArgument;
        }
        const GapuDisplayHead &h = heads_[port];
        const uint32_t totalBlocks = h.edidBlockCount > 0u ? h.edidBlockCount : 1u;
        if (blockIdx >= totalBlocks || blockIdx >= 2u) {
            return kIOReturnUnsupported;
        }
        const uint8_t *src = (blockIdx == 0u) ? h.edid : h.edidExt;
        memcpy(outBuf, src, GAPU_EDID_BLOCK_SIZE);
        *outLen = GAPU_EDID_BLOCK_SIZE;
        return kIOReturnSuccess;
    }

    case kGapuAgdcGetPortCapabilities: {
        if (!outBuf || !outLen || *outLen < sizeof(GapuAgdcPortCapabilities)) {
            return kIOReturnBadArgument;
        }
        uint32_t port = 0u;
        if (inBuf && inLen >= sizeof(uint32_t)) {
            memcpy(&port, inBuf, sizeof(port));
        }
        if (port >= headCount_) {
            return kIOReturnBadArgument;
        }
        const GapuDisplayHead &h = heads_[port];
        GapuAgdcPortCapabilities caps;
        memset(&caps, 0, sizeof(caps));
        caps.portIndex    = port;
        caps.portType     = agdcPortTypeCode(h);
        caps.maxLinkRate  = h.virtualHead ? 0x14u : (h.linkRateCode ? h.linkRateCode : 0x1Eu);
        caps.maxLaneCount = (h.laneCount >= 1u && h.laneCount <= 4u) ? h.laneCount : 4u;
        caps.flags        = (!h.virtualHead ? 1u : 0u) |
                            (h.isEdp ? 2u : 0u) |
                            (h.dscActive ? 4u : 0u) |
                            (h.maxFrlRate > 0u ? 8u : 0u) |
                            (h.audioCapable ? 16u : 0u);
        caps.edidBlocks   = h.edidBlockCount > 0u ? h.edidBlockCount : 1u;
        memcpy(outBuf, &caps, sizeof(caps));
        *outLen = sizeof(caps);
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
        const GapuDisplayHead &h = heads_[port];
        GapuAgdcPortStatus st;
        memset(&st, 0, sizeof(st));
        st.portIndex = port;
        st.status    = (h.active ? 1u : 0u) |
                       (h.online ? 2u : 0u) |
                       (!h.virtualHead ? 4u : 0u);
        st.portType  = agdcPortTypeCode(h);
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
        uint32_t physHeads = 0u;
        for (uint32_t i = 0u; i < headCount_; ++i) {
            if (!heads_[i].virtualHead && heads_[i].active) {
                physHeads++;
            }
        }
        char text[64];
        memset(text, 0, sizeof(text));
        snprintf(text, sizeof(text), "GarnetAPU heads=%u phys=%u dev=0x%04x",
                 headCount_, physHeads, realDeviceId_);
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
