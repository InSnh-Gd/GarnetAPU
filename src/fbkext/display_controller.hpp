/* SPDX-License-Identifier: MIT */
#ifndef GARNETAPU_FBKEXT_DISPLAY_CONTROLLER_HPP
#define GARNETAPU_FBKEXT_DISPLAY_CONTROLLER_HPP

#include <IOKit/IOService.h>
#include <IOKit/pci/IOPCIDevice.h>

#include "agdc.hpp"

class AMDGarnetAPUFramebuffer;

/*
 * 1-hop display controller attached directly to IOPCIDevice
 * (IOMatchCategory=IOFramebuffer, IOProbeScore=30000).
 *
 * Keeps GapuDisplayHead state internally and attaches AMDGarnetAPUFramebuffer[0..N]
 * directly as 1-hop clients/children so both IOAccelDisplayMachine::init and
 * AMDHWDisplay::detectBuiltIn discover every head natively.
 */
class AMDGarnetAPUDisplayController : public IOService {
    OSDeclareDefaultStructors(AMDGarnetAPUDisplayController);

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
    IOPCIDevice             *pciDevice_    = nullptr;
    IODeviceMemory          *bar0Mem_      = nullptr;
    uint32_t                 vramTotalMB_  = 512;
    uint32_t                 realDeviceId_ = 0x164eu;
    uint32_t                 headCount_    = 0;
    char                     modelName_[64];
    char                     modeStr_[16];
    GapuDisplayHead          heads_[kGapuMaxDisplayHeads];
    AMDGarnetAPUFramebuffer *framebuffers_[kGapuMaxDisplayHeads];
    GapuAgdcResponder        agdc_;
};

#endif /* GARNETAPU_FBKEXT_DISPLAY_CONTROLLER_HPP */
