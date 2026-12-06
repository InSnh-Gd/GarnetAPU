// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_DISPLAY_CONTROLLER_HPP
#define GARNETAPU_DISPLAY_CONTROLLER_HPP

#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/pci/IOPCIDevice.h>

#include "display/agdc.hpp"

struct GapuDeviceRecord;

/*
 * 100% BootKC Full-SIP 1-hop display controller living directly inside GarnetAPU.kext
 * (zero IOGraphicsFamily or IONDRVSupport static imports).
 *
 * Supports:
 *   - Mode 1 (headless): 0 heads, registers as AMDRadeonX6000 peer.
 *   - Mode 2 (vfb):      1 virtual head (zero DCN MMIO writes).
 *   - Mode 3 (display):  1..2 real DCN 3.1.5/3.1.6 physical heads (opt-in gapumode=display;
 *                        fails closed to Mode 2 vfb / Mode 1 headless if 0 physical heads).
 *   - S3 Display PM:     PMinit/registerPowerDriver/setPowerState scoped strictly to DCN OTG/HUBP.
 *   - VCN UserClient:    pluggable registerUserClientFactory() for Track 4 MediaExtension.
 */
class AMDGarnetAPUBootDisplayController : public IOService {
    OSDeclareDefaultStructors(AMDGarnetAPUBootDisplayController);

public:
    using UserClientFactoryFn = IOReturn (*)(IOService    *provider,
                                             task_t        owningTask,
                                             void         *securityID,
                                             UInt32        type,
                                             OSDictionary *properties,
                                             IOUserClient **handler);

    static void registerUserClientFactory(UserClientFactoryFn fn);

    IOService *probe(IOService *provider, SInt32 *score) APPLE_KEXT_OVERRIDE;
    bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
    void free() APPLE_KEXT_OVERRIDE;

    IOReturn setPowerState(unsigned long powerStateOrdinal,
                           IOService    *whatDevice) APPLE_KEXT_OVERRIDE;

    IOReturn newUserClient(task_t        owningTask,
                           void         *securityID,
                           UInt32        type,
                           OSDictionary *properties,
                           IOUserClient **handler) APPLE_KEXT_OVERRIDE;

    IOReturn callPlatformFunction(const OSSymbol *functionName,
                                  bool            waitForFunction,
                                  void           *param1,
                                  void           *param2,
                                  void           *param3,
                                  void           *param4) APPLE_KEXT_OVERRIDE;

    IOPCIDevice *getPciDevice() const { return pciDevice_; }
    GapuDeviceRecord *getDeviceRecord() const { return devRec_; }
    IODeviceMemory *getBar0Memory() const { return bar0Mem_; }
    uint32_t getVramTotalMB() const { return vramTotalMB_; }
    const char *getModelName() const { return modelName_; }
    const char *getModeString() const { return modeStr_; }
    bool isPhysicalDisplayMode() const { return physicalMode_; }
    GapuDisplayHead *getHead(uint32_t headIndex);

private:
    void initPowerManagement(IOService *provider);
    void initVirtualHeadFallback(uint64_t fbOffset, uint32_t fbSize);

    IOPCIDevice       *pciDevice_      = nullptr;
    GapuDeviceRecord  *devRec_         = nullptr;
    IODeviceMemory    *bar0Mem_        = nullptr;
    uint32_t           vramTotalMB_    = 512;
    uint32_t           realDeviceId_   = 0x164eu;
    uint32_t           headCount_      = 0;
    bool               physicalMode_   = false;
    bool               pmRegistered_   = false;
    unsigned long      curPowerState_  = 1ul;
    char               modelName_[64];
    char               modeStr_[16];
    GapuDisplayHead    heads_[kGapuMaxDisplayHeads];
    IOService         *framebuffers_[kGapuMaxDisplayHeads];
    GapuAgdcResponder  agdc_;
};

#endif // GARNETAPU_DISPLAY_CONTROLLER_HPP
