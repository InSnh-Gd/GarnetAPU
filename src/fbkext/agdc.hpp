/* SPDX-License-Identifier: MIT */
#ifndef GARNETAPU_FBKEXT_AGDC_HPP
#define GARNETAPU_FBKEXT_AGDC_HPP

#include <IOKit/IOReturn.h>
#include <stddef.h>
#include <stdint.h>

#include "gapu_edid.h"

static constexpr uint32_t kGapuMaxDisplayHeads = 4;

/* Verified Tahoe 26 AGDC vendor_doDeviceAttribute selectors. */
enum GapuAgdcSelector : uint32_t {
    kGapuAgdcGetBasicInfo    = 0x0001u,
    kGapuAgdcSetFbOnline     = 0x0701u,
    kGapuAgdcGetLinkConfig   = 0x0921u,
    kGapuAgdcGetPortStatus   = 0x0925u,
    kGapuAgdcGetCallbackCaps = 0x0927u,
    kGapuAgdcGetDiagInfoSize = 0x0975u,
    kGapuAgdcGetDiagInfo     = 0x0976u,
    kGapuAgdcGetGpuCap       = 0x0980u,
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

#endif /* GARNETAPU_FBKEXT_AGDC_HPP */
