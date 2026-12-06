// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_DISPLAY_CONTROLLER_HPP
#define GARNETAPU_DISPLAY_CONTROLLER_HPP

#include <IOKit/IOService.h>
#include <IOKit/pci/IOPCIDevice.h>

#include "agdc.hpp"

/*
 * BootKC Full-SIP 1-hop display controller living directly inside GarnetAPU.kext
 * (zero IOGraphicsFamily or IONDRVSupport static imports).
 *
 * Distinct OSMetaClass name (AMDGarnetAPUBootDisplayController) avoids collision if
 * legacy /L/E AMDGarnetAPUFramebuffer.kext is staged for dev A/B comparison.
 * Spawns runtime late-bound AMDGarnetAPUFramebuffer[0..N] children (name starts with
 * "AMD" -> CoreDisplay vendor 0x04 / IOPresentment active).
 */
class AMDGarnetAPUBootDisplayController : public IOService {
    OSDeclareDefaultStructors(AMDGarnetAPUBootDisplayController);

public:
    IOService *probe(IOService *provider, SInt32 *score) APPLE_KEXT_OVERRIDE;
    bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
    void free() APPLE_KEXT_OVERRIDE;

    IOReturn callPlatformFunction(const OSSymbol *functionName,
                                  bool            waitForFunction,
                                  void           *param1,
                                  void           *param2,
                                  void           *param3,
                                  void           *param4) APPLE_KEXT_OVERRIDE;

    IOPCIDevice *getPciDevice() const { return pciDevice_; }
    IODeviceMemory *getBar0Memory() const { return bar0Mem_; }
    uint32_t getVramTotalMB() const { return vramTotalMB_; }
    const char *getModelName() const { return modelName_; }
    const char *getModeString() const { return modeStr_; }
    GapuDisplayHead *getHead(uint32_t headIndex);

private:
    IOPCIDevice       *pciDevice_    = nullptr;
    IODeviceMemory    *bar0Mem_      = nullptr;
    uint32_t           vramTotalMB_  = 512;
    uint32_t           realDeviceId_ = 0x164eu;
    uint32_t           headCount_    = 0;
    char               modelName_[64];
    char               modeStr_[16];
    GapuDisplayHead    heads_[kGapuMaxDisplayHeads];
    IOService         *framebuffers_[kGapuMaxDisplayHeads];
    GapuAgdcResponder  agdc_;
};

#endif // GARNETAPU_DISPLAY_CONTROLLER_HPP
