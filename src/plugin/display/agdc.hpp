/* SPDX-License-Identifier: MIT */
#ifndef GARNETAPU_DISPLAY_AGDC_HPP
#define GARNETAPU_DISPLAY_AGDC_HPP

#include <IOKit/IOReturn.h>
#include <stddef.h>
#include <stdint.h>

#include "gapu_edid.h"

static constexpr uint32_t kGapuMaxDisplayHeads = 4;

/* Port types reported by AGDC / Mode 3 display heads. */
enum GapuDisplayPortType : uint8_t {
    kGapuPortVirtual = 0u,
    kGapuPortDP      = 1u,
    kGapuPortHDMI    = 2u,
    kGapuPortEDP     = 3u,
};

/* Verified Tahoe 26 AGDC vendor_doDeviceAttribute selectors + Mode 3 extensions. */
enum GapuAgdcSelector : uint32_t {
    kGapuAgdcGetBasicInfo        = 0x0001u,
    kGapuAgdcSetFbOnline         = 0x0701u,
    kGapuAgdcGetLinkConfig       = 0x0921u,
    kGapuAgdcGetStreamConfig     = 0x0922u,
    kGapuAgdcGetEdidBlock        = 0x0923u,
    kGapuAgdcGetPortCapabilities = 0x0924u,
    kGapuAgdcGetPortStatus       = 0x0925u,
    kGapuAgdcGetCallbackCaps     = 0x0927u,
    kGapuAgdcGetDiagInfoSize     = 0x0975u,
    kGapuAgdcGetDiagInfo         = 0x0976u,
    kGapuAgdcGetGpuCap           = 0x0980u,
};

struct GapuDisplayHead {
    uint32_t headIndex;
    bool     active;
    bool     online;
    bool     virtualHead;
    uint32_t currentModeId;
    int32_t  currentDepth;
    uint32_t width;
    uint32_t height;
    uint32_t refreshHz;
    uint64_t fbOffset;
    uint32_t fbSize;
    uint8_t  edid[GAPU_EDID_BLOCK_SIZE];

    /* Mode 3 physical DCN 3.1.5 / 3.1.6 hardware state (zero-initialized in Mode 2). */
    uint8_t  edidExt[GAPU_EDID_BLOCK_SIZE];
    uint32_t edidBlockCount;
    uint8_t  otgIndex;
    uint8_t  hubpIndex;
    uint8_t  auxIndex;
    uint8_t  portType;       /* GapuDisplayPortType */
    uint8_t  linkRateCode;   /* DPCD BW code (0x06/0x0A/0x14/0x1E) or FRL code */
    uint8_t  laneCount;      /* 1, 2, 3, or 4 */
    uint8_t  bpc;            /* 8 or 10 */
    uint8_t  maxFrlRate;     /* 0 if non-FRL, 1..6 for HDMI 2.1 FRL */
    bool     isEdp;
    bool     dscActive;
    bool     frlActive;
    bool     audioCapable;
    uint32_t nativeWidth;
    uint32_t nativeHeight;
    uint32_t nativeRefreshHz;
    uint32_t pixelClockKhz;
    uint32_t imageWidthMm;
    uint32_t imageHeightMm;
    uint32_t backlightLevel; /* 0..1024 normalized eDP PWM brightness */
    uint64_t activeScanoutMcAddr;
};

class GapuAgdcResponder {
public:
    void init(GapuDisplayHead *heads, uint32_t headCount, uint32_t realDeviceId);

    IOReturn handleDeviceAttribute(uint32_t    selector,
                                   const void *inBuf,
                                   size_t      inLen,
                                   void       *outBuf,
                                   size_t     *outLen);

private:
    GapuDisplayHead *heads_        = nullptr;
    uint32_t         headCount_    = 0;
    uint32_t         realDeviceId_ = 0;
};

#endif /* GARNETAPU_DISPLAY_AGDC_HPP */
