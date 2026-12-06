/* SPDX-License-Identifier: MIT */
#ifndef GARNETAPU_FBKEXT_FRAMEBUFFER_HPP
#define GARNETAPU_FBKEXT_FRAMEBUFFER_HPP

#include <IOKit/IOLocks.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/graphics/IOFramebuffer.h>
#include <kern/thread_call.h>

#include "agdc.hpp"

class AMDGarnetAPUDisplayController;

/*
 * Standalone IOFramebuffer subclass for GarnetAPU (zero IONDRVSupport dependency).
 * In Phase 1A Mode 2 (vfb), drives a virtual display with synthetic EDID,
 * 1080p/1440p/4K HiDPI/LoDPI modes, non-zero ATY,fb_offset in lower UMA,
 * atomic-flip ('amtr') handshake, and timer-paced VBL delivery with zero DCN MMIO.
 */
class AMDGarnetAPUFramebuffer : public IOFramebuffer {
    OSDeclareDefaultStructors(AMDGarnetAPUFramebuffer);

public:
    bool initWithController(AMDGarnetAPUDisplayController *controller, uint32_t headIndex);

    bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
    void free() APPLE_KEXT_OVERRIDE;

    IOReturn enableController() APPLE_KEXT_OVERRIDE;

    IODeviceMemory *getApertureRange(IOPixelAperture aperture) APPLE_KEXT_OVERRIDE;
    IODeviceMemory *getVRAMRange() APPLE_KEXT_OVERRIDE;

    const char *getPixelFormats() APPLE_KEXT_OVERRIDE;
    IOItemCount getDisplayModeCount() APPLE_KEXT_OVERRIDE;
    IOReturn getDisplayModes(IODisplayModeID *allDisplayModes) APPLE_KEXT_OVERRIDE;
    IOReturn getInformationForDisplayMode(IODisplayModeID           displayMode,
                                          IODisplayModeInformation *info) APPLE_KEXT_OVERRIDE;
    UInt64 getPixelFormatsForDisplayMode(IODisplayModeID displayMode,
                                         IOIndex         depth) APPLE_KEXT_OVERRIDE;
    IOReturn getPixelInformation(IODisplayModeID     displayMode,
                                 IOIndex             depth,
                                 IOPixelAperture     aperture,
                                 IOPixelInformation *pixelInfo) APPLE_KEXT_OVERRIDE;
    IOReturn getCurrentDisplayMode(IODisplayModeID *displayMode,
                                   IOIndex         *depth) APPLE_KEXT_OVERRIDE;
    IOReturn setDisplayMode(IODisplayModeID displayMode,
                            IOIndex         depth) APPLE_KEXT_OVERRIDE;
    IOReturn getStartupDisplayMode(IODisplayModeID *displayMode,
                                   IOIndex         *depth) APPLE_KEXT_OVERRIDE;
    IOReturn setStartupDisplayMode(IODisplayModeID displayMode,
                                   IOIndex         depth) APPLE_KEXT_OVERRIDE;

    IOReturn getTimingInfoForDisplayMode(IODisplayModeID      displayMode,
                                         IOTimingInformation *info) APPLE_KEXT_OVERRIDE;

    IOItemCount getConnectionCount() APPLE_KEXT_OVERRIDE;
    IOReturn getAttribute(IOSelect attribute, uintptr_t *value) APPLE_KEXT_OVERRIDE;
    IOReturn setAttribute(IOSelect attribute, uintptr_t value) APPLE_KEXT_OVERRIDE;
    IOReturn getAttributeForConnection(IOIndex    connectIndex,
                                       IOSelect   attribute,
                                       uintptr_t *value) APPLE_KEXT_OVERRIDE;
    IOReturn setAttributeForConnection(IOIndex   connectIndex,
                                       IOSelect  attribute,
                                       uintptr_t value) APPLE_KEXT_OVERRIDE;

    bool hasDDCConnect(IOIndex connectIndex) APPLE_KEXT_OVERRIDE;
    IOReturn getDDCBlock(IOIndex      connectIndex,
                         UInt32       blockNumber,
                         IOSelect     blockType,
                         IOOptionBits options,
                         UInt8       *data,
                         IOByteCount *length) APPLE_KEXT_OVERRIDE;

    IOReturn setGammaTable(UInt32 channelCount,
                           UInt32 dataCount,
                           UInt32 dataWidth,
                           void  *data) APPLE_KEXT_OVERRIDE;
    IOReturn setGammaTable(UInt32 channelCount,
                           UInt32 dataCount,
                           UInt32 dataWidth,
                           void  *data,
                           bool   syncToVBL) APPLE_KEXT_OVERRIDE;

    IOReturn registerForInterruptType(IOSelect          interruptType,
                                      IOFBInterruptProc proc,
                                      OSObject         *target,
                                      void             *ref,
                                      void            **interruptRef) APPLE_KEXT_OVERRIDE;
    IOReturn unregisterInterrupt(void *interruptRef) APPLE_KEXT_OVERRIDE;
    IOReturn setInterruptState(void *interruptRef, UInt32 state) APPLE_KEXT_OVERRIDE;
    void getVBLTime(AbsoluteTime *time, AbsoluteTime *delta) APPLE_KEXT_OVERRIDE;

private:
    struct IrqSlot {
        IOSelect          type;
        IOFBInterruptProc proc;
        OSObject         *target;
        void             *ref;
        bool              registered;
        bool              enabled;
    };

    static void vblTimerCallback(thread_call_param_t param0, thread_call_param_t param1);
    void onVblTick();
    void scheduleNextVblLocked();
    const gapu_vfb_mode_t *findMode(IODisplayModeID modeId) const;
    void publishHandshakeProperties();

    AMDGarnetAPUDisplayController *controller_   = nullptr;
    GapuDisplayHead               *head_         = nullptr;
    uint32_t                       headIndex_    = 0;
    IOBufferMemoryDescriptor      *fallbackBuf_  = nullptr;

    IOLock                        *vblLock_      = nullptr;
    thread_call_t                  vblTimer_     = nullptr;
    bool                           stopping_     = false;
    uint64_t                       lastVblAbs_   = 0;
    uint64_t                       vblDeltaAbs_  = 0;
    uintptr_t                      wsaaState_    = 0;
    uintptr_t                      powerState_   = 1;

    IrqSlot                        vblSlot_;
    IrqSlot                        connectSlot_;
};

#endif /* GARNETAPU_FBKEXT_FRAMEBUFFER_HPP */
