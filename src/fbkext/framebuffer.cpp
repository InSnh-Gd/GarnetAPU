/* SPDX-License-Identifier: MIT */
#include "framebuffer.hpp"
#include "display_controller.hpp"

#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <string.h>

#include "gapu_contract.h"

#define super IOFramebuffer
OSDefineMetaClassAndStructors(AMDGarnetAPUFramebuffer, IOFramebuffer);

namespace {

static constexpr IOSelect kGapuAttrWSAA = 'wsaa'; /* 0x77736161 */
static constexpr IOSelect kGapuAttrAMTR = 'amtr'; /* 0x616d7472 */

static constexpr uint32_t kGapuRowAlign = 256u;

uint32_t alignRowBytes(uint32_t width) {
    uint32_t raw = width * 4u;
    return (raw + (kGapuRowAlign - 1u)) & ~(kGapuRowAlign - 1u);
}

uint64_t framePeriodNs(uint32_t refreshHz) {
    uint32_t hz = refreshHz >= 24u && refreshHz <= 240u ? refreshHz : 60u;
    return 1000000000ULL / static_cast<uint64_t>(hz);
}

} /* namespace */

bool AMDGarnetAPUFramebuffer::initWithController(AMDGarnetAPUDisplayController *controller,
                                                 uint32_t                       headIndex) {
    if (!controller || !super::init()) {
        return false;
    }
    controller_ = controller;
    headIndex_  = headIndex;
    head_       = controller->getHead(headIndex);
    if (!head_) {
        return false;
    }

    memset(&vblSlot_, 0, sizeof(vblSlot_));
    memset(&connectSlot_, 0, sizeof(connectSlot_));
    vblSlot_.type     = kIOFBVBLInterruptType;
    connectSlot_.type = kIOFBConnectInterruptType;
    stopping_         = false;
    wsaaState_        = kIOWSAA_Unaccelerated;
    powerState_       = 1;

    vblLock_ = IOLockAlloc();
    if (!vblLock_) {
        return false;
    }
    vblTimer_ = thread_call_allocate(&AMDGarnetAPUFramebuffer::vblTimerCallback, this);
    if (!vblTimer_) {
        IOLockFree(vblLock_);
        vblLock_ = nullptr;
        return false;
    }

    char nameBuf[32];
    snprintf(nameBuf, sizeof(nameBuf), "AMDGarnetAPUFramebuffer@%u", headIndex_);
    setName(nameBuf);
    return true;
}

bool AMDGarnetAPUFramebuffer::start(IOService *provider) {
    if (!controller_ || !head_) {
        return false;
    }
    publishHandshakeProperties();
    return super::start(provider);
}

void AMDGarnetAPUFramebuffer::stop(IOService *provider) {
    if (vblLock_) {
        IOLockLock(vblLock_);
        stopping_        = true;
        vblSlot_.enabled = false;
        IOLockUnlock(vblLock_);
    }
    if (vblTimer_) {
        thread_call_cancel_wait(vblTimer_);
    }
    super::stop(provider);
}

void AMDGarnetAPUFramebuffer::free() {
    if (vblTimer_) {
        thread_call_cancel_wait(vblTimer_);
        thread_call_free(vblTimer_);
        vblTimer_ = nullptr;
    }
    if (vblLock_) {
        IOLockFree(vblLock_);
        vblLock_ = nullptr;
    }
    if (fallbackBuf_) {
        fallbackBuf_->release();
        fallbackBuf_ = nullptr;
    }
    super::free();
}

void AMDGarnetAPUFramebuffer::publishHandshakeProperties() {
    if (!controller_ || !head_) {
        return;
    }

    /* Verified Tahoe 26 AMDHWDisplay::getDisplayInfo expects 8B OSData offset + 4B OSData size. */
    uint64_t fbOff = head_->fbOffset;
    uint32_t fbSz  = head_->fbSize;
    if (OSData *offData = OSData::withBytes(&fbOff, sizeof(fbOff))) {
        setProperty(GAPU_PROP_ATY_FB_OFFSET, offData);
        offData->release();
    }
    if (OSData *szData = OSData::withBytes(&fbSz, sizeof(fbSz))) {
        setProperty(GAPU_PROP_ATY_FB_SIZE, szData);
        szData->release();
    }
    if (OSData *edidData = OSData::withBytes(head_->edid, sizeof(head_->edid))) {
        setProperty(kIODisplayEDIDKey, edidData);
        edidData->release();
    }

    const char *model = controller_->getModelName();
    if (model && model[0] != '\0') {
        if (OSData *modelData = OSData::withBytes(model, static_cast<unsigned int>(strlen(model) + 1u))) {
            setProperty("model", modelData);
            modelData->release();
        }
    }

    setProperty("VRAM,totalMB", controller_->getVramTotalMB(), 32);
    setProperty(kIOFBGammaCountKey, 256u, 32);
    setProperty(kIOFBGammaWidthKey, 10u, 32);
    setProperty("IOFBGammaHeaderSize", static_cast<uint64_t>(0), 32);
    setProperty("GarnetAPUHeadIndex", headIndex_, 32);
    setProperty(GAPU_PROP_MODE, controller_->getModeString());
}

IOReturn AMDGarnetAPUFramebuffer::enableController() {
    if (!head_) {
        return kIOReturnNotReady;
    }

    uint64_t deltaAbs = 0;
    nanoseconds_to_absolutetime(framePeriodNs(head_->refreshHz), &deltaAbs);
    uint64_t nowAbs = 0;
    clock_get_uptime(&nowAbs);

    if (vblLock_) {
        IOLockLock(vblLock_);
        lastVblAbs_  = nowAbs;
        vblDeltaAbs_ = deltaAbs;
        IOLockUnlock(vblLock_);
    }

    publishHandshakeProperties();
    return kIOReturnSuccess;
}

IODeviceMemory *AMDGarnetAPUFramebuffer::getApertureRange(IOPixelAperture aperture) {
    if (aperture != kIOFBSystemAperture || !controller_ || !head_) {
        return nullptr;
    }

    if (IODeviceMemory *bar0 = controller_->getBar0Memory()) {
        if (head_->fbOffset + head_->fbSize <= static_cast<uint64_t>(bar0->getLength())) {
            IODeviceMemory *sub = IODeviceMemory::withSubRange(bar0, head_->fbOffset, head_->fbSize);
            if (sub) {
                return sub;
            }
        }
    }

    /* Fallback system-memory backing if BAR0 is unexpectedly unavailable. */
    if (!fallbackBuf_) {
        fallbackBuf_ = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task,
            kIODirectionInOut | kIOMemoryPhysicallyContiguous,
            head_->fbSize,
            0x00000FFFFFFFFFFFULL);
    }
    if (fallbackBuf_) {
        IOPhysicalAddress phys = fallbackBuf_->getPhysicalAddress();
        if (phys != 0) {
            return IODeviceMemory::withRange(phys, head_->fbSize);
        }
    }
    return nullptr;
}

IODeviceMemory *AMDGarnetAPUFramebuffer::getVRAMRange() {
    if (!controller_) {
        return nullptr;
    }
    IODeviceMemory *bar0 = controller_->getBar0Memory();
    if (bar0) {
        bar0->retain();
    }
    return bar0;
}

const char *AMDGarnetAPUFramebuffer::getPixelFormats() {
    static const char kFormats[] = IO32BitDirectPixels "\0";
    return kFormats;
}

const gapu_vfb_mode_t *AMDGarnetAPUFramebuffer::findMode(IODisplayModeID modeId) const {
    size_t count = 0;
    const gapu_vfb_mode_t *modes = gapu_vfb_get_modes(&count);
    for (size_t i = 0; i < count; ++i) {
        if (static_cast<IODisplayModeID>(modes[i].id) == modeId) {
            return &modes[i];
        }
    }
    return nullptr;
}

IOItemCount AMDGarnetAPUFramebuffer::getDisplayModeCount() {
    size_t count = 0;
    (void)gapu_vfb_get_modes(&count);
    return static_cast<IOItemCount>(count);
}

IOReturn AMDGarnetAPUFramebuffer::getDisplayModes(IODisplayModeID *allDisplayModes) {
    if (!allDisplayModes) {
        return kIOReturnBadArgument;
    }
    size_t count = 0;
    const gapu_vfb_mode_t *modes = gapu_vfb_get_modes(&count);
    for (size_t i = 0; i < count; ++i) {
        allDisplayModes[i] = static_cast<IODisplayModeID>(modes[i].id);
    }
    return kIOReturnSuccess;
}

IOReturn AMDGarnetAPUFramebuffer::getInformationForDisplayMode(IODisplayModeID           displayMode,
                                                               IODisplayModeInformation *info) {
    if (!info) {
        return kIOReturnBadArgument;
    }
    const gapu_vfb_mode_t *m = findMode(displayMode);
    if (!m) {
        return kIOReturnUnsupportedMode;
    }

    memset(info, 0, sizeof(*info));
    info->nominalWidth  = m->nominal_width;
    info->nominalHeight = m->nominal_height;
    info->refreshRate   = static_cast<IOFixed1616>(m->refresh_hz << 16);
    info->maxDepthIndex = 0;
    info->flags         = kDisplayModeValidFlag | kDisplayModeSafeFlag |
                          kDisplayModeAlwaysShowFlag | kDisplayModeAcceleratorBackedFlag;
    if (m->id == 1u) {
        info->flags |= kDisplayModeDefaultFlag | kDisplayModeNativeFlag;
    }
    if (m->hidpi) {
        info->flags |= kDisplayModeValidForHiResFlag;
    }
    info->imageWidth  = 600;
    info->imageHeight = 340;
    return kIOReturnSuccess;
}

UInt64 AMDGarnetAPUFramebuffer::getPixelFormatsForDisplayMode(IODisplayModeID displayMode,
                                                              IOIndex         depth) {
    (void)displayMode;
    (void)depth;
    return 0;
}

IOReturn AMDGarnetAPUFramebuffer::getPixelInformation(IODisplayModeID     displayMode,
                                                      IOIndex             depth,
                                                      IOPixelAperture     aperture,
                                                      IOPixelInformation *pixelInfo) {
    if (!pixelInfo || aperture != kIOFBSystemAperture || depth != 0) {
        return kIOReturnBadArgument;
    }
    const gapu_vfb_mode_t *m = findMode(displayMode);
    if (!m) {
        return kIOReturnUnsupportedMode;
    }

    memset(pixelInfo, 0, sizeof(*pixelInfo));
    pixelInfo->activeWidth      = m->width;
    pixelInfo->activeHeight     = m->height;
    pixelInfo->bytesPerRow      = alignRowBytes(m->width);
    pixelInfo->bytesPerPlane    = 0;
    pixelInfo->bitsPerPixel     = 32;
    pixelInfo->pixelType        = kIORGBDirectPixels;
    pixelInfo->componentCount   = 3;
    pixelInfo->bitsPerComponent = 8;
    pixelInfo->componentMasks[0] = 0x00FF0000u;
    pixelInfo->componentMasks[1] = 0x0000FF00u;
    pixelInfo->componentMasks[2] = 0x000000FFu;
    snprintf(pixelInfo->pixelFormat, sizeof(pixelInfo->pixelFormat), "%s", IO32BitDirectPixels);
    return kIOReturnSuccess;
}

IOReturn AMDGarnetAPUFramebuffer::getCurrentDisplayMode(IODisplayModeID *displayMode,
                                                        IOIndex         *depth) {
    if (!displayMode || !depth || !head_) {
        return kIOReturnBadArgument;
    }
    *displayMode = static_cast<IODisplayModeID>(head_->currentModeId);
    *depth       = static_cast<IOIndex>(head_->currentDepth);
    return kIOReturnSuccess;
}

IOReturn AMDGarnetAPUFramebuffer::setDisplayMode(IODisplayModeID displayMode, IOIndex depth) {
    if (depth != 0 || !head_) {
        return kIOReturnBadArgument;
    }
    const gapu_vfb_mode_t *m = findMode(displayMode);
    if (!m) {
        return kIOReturnUnsupportedMode;
    }

    uint64_t deltaAbs = 0;
    nanoseconds_to_absolutetime(framePeriodNs(m->refresh_hz), &deltaAbs);

    IOLockLock(vblLock_);
    head_->currentModeId = m->id;
    head_->currentDepth  = depth;
    head_->width         = m->width;
    head_->height        = m->height;
    head_->refreshHz     = m->refresh_hz;
    vblDeltaAbs_         = deltaAbs;
    IOLockUnlock(vblLock_);
    return kIOReturnSuccess;
}

IOReturn AMDGarnetAPUFramebuffer::getStartupDisplayMode(IODisplayModeID *displayMode,
                                                        IOIndex         *depth) {
    return getCurrentDisplayMode(displayMode, depth);
}

IOReturn AMDGarnetAPUFramebuffer::setStartupDisplayMode(IODisplayModeID displayMode,
                                                        IOIndex         depth) {
    return setDisplayMode(displayMode, depth);
}

IOReturn AMDGarnetAPUFramebuffer::getTimingInfoForDisplayMode(IODisplayModeID      displayMode,
                                                              IOTimingInformation *info) {
    if (!info) {
        return kIOReturnBadArgument;
    }
    const gapu_vfb_mode_t *m = findMode(displayMode);
    if (!m) {
        return kIOReturnUnsupportedMode;
    }

    memset(info, 0, sizeof(*info));
    info->appleTimingID = kIOTimingIDInvalid;
    info->flags         = kIODetailedTimingValid;

    IODetailedTimingInformationV2 &t = info->detailedInfo.v2;
    const uint32_t hBlank = 160u;
    const uint32_t vBlank = 45u;
    const uint64_t pclk   = static_cast<uint64_t>(m->width + hBlank) *
                            static_cast<uint64_t>(m->height + vBlank) *
                            static_cast<uint64_t>(m->refresh_hz);

    t.signalConfig             = kIODigitalSignal;
    t.pixelClock               = pclk;
    t.minPixelClock            = pclk;
    t.maxPixelClock            = pclk;
    t.horizontalActive         = m->width;
    t.horizontalBlanking       = hBlank;
    t.horizontalSyncOffset     = 48u;
    t.horizontalSyncPulseWidth = 32u;
    t.verticalActive           = m->height;
    t.verticalBlanking         = vBlank;
    t.verticalSyncOffset       = 3u;
    t.verticalSyncPulseWidth   = 5u;
    t.horizontalSyncConfig     = kIOSyncPositivePolarity;
    t.verticalSyncConfig       = kIOSyncPositivePolarity;
    t.numLinks                 = 1u;
    t.pixelEncoding            = kIOPixelEncodingRGB444;
    t.bitsPerColorComponent    = kIOBitsPerColorComponent8;
    t.colorimetry              = kIOColorimetrysRGB;
    t.dynamicRange             = kIODynamicRangeSDR;

    if (m->hidpi) {
        info->flags       |= kIOScalingInfoValid;
        t.horizontalScaled = m->nominal_width;
        t.verticalScaled   = m->nominal_height;
    }
    return kIOReturnSuccess;
}

IOItemCount AMDGarnetAPUFramebuffer::getConnectionCount() {
    return 1;
}

IOReturn AMDGarnetAPUFramebuffer::getAttribute(IOSelect attribute, uintptr_t *value) {
    if (!value) {
        return kIOReturnBadArgument;
    }
    switch (attribute) {
    case kGapuAttrWSAA:
    case kIOWindowServerActiveAttribute:
        *value = wsaaState_;
        return kIOReturnSuccess;
    case kGapuAttrAMTR:
        /* Signals atomic flip support (bit 0x100 in AMDHWDisplay::getDisplayInfo). */
        *value = 1;
        return kIOReturnSuccess;
    case kIOHardwareCursorAttribute:
        *value = 0;
        return kIOReturnSuccess;
    case kIOPowerAttribute:
    case kIOPowerStateAttribute:
    case kIODriverPowerAttribute:
        *value = powerState_;
        return kIOReturnSuccess;
    case kIOFBDisplayState:
        *value = kIOFBDisplayState_AlreadyActive;
        return kIOReturnSuccess;
    default:
        return super::getAttribute(attribute, value);
    }
}

IOReturn AMDGarnetAPUFramebuffer::setAttribute(IOSelect attribute, uintptr_t value) {
    switch (attribute) {
    case kGapuAttrWSAA:
    case kIOWindowServerActiveAttribute:
        wsaaState_ = value;
        return kIOReturnSuccess;
    case kGapuAttrAMTR:
        /* Lock-free virtual atomic flip acknowledgement in Mode 2 vfb. */
        return kIOReturnSuccess;
    case kIOPowerAttribute:
    case kIODriverPowerAttribute:
        if (value == 0 && powerState_ != 0) {
            handleEvent(kIOFBNotifyWillPowerOff);
            powerState_ = 0;
            handleEvent(kIOFBNotifyDidPowerOff);
        } else if (value != 0 && powerState_ == 0) {
            handleEvent(kIOFBNotifyWillPowerOn);
            powerState_ = value;
            handleEvent(kIOFBNotifyDidPowerOn);
        } else {
            powerState_ = value;
        }
        return kIOReturnSuccess;
    default:
        return super::setAttribute(attribute, value);
    }
}

IOReturn AMDGarnetAPUFramebuffer::getAttributeForConnection(IOIndex    connectIndex,
                                                            IOSelect   attribute,
                                                            uintptr_t *value) {
    if (connectIndex != 0 || !head_) {
        return kIOReturnBadArgument;
    }
    switch (attribute) {
    case kConnectionEnable:
    case kConnectionCheckEnable:
        if (value) {
            *value = head_->online ? 1u : 0u;
        }
        return kIOReturnSuccess;
    case kConnectionSupportsHLDDCSense:
        if (value) {
            *value = 1u;
        }
        return kIOReturnSuccess;
    case kConnectionFlags:
    case kConnectionSyncEnable:
        if (value) {
            *value = 0u;
        }
        return kIOReturnSuccess;
    case kConnectionColorModesSupported:
        if (value) {
            *value = kIOPixelEncodingRGB444;
        }
        return kIOReturnSuccess;
    case kConnectionColorDepthsSupported:
        if (value) {
            *value = kIODisplayRGBColorComponentBits8 | kIODisplayRGBColorComponentBits10;
        }
        return kIOReturnSuccess;
    default:
        return super::getAttributeForConnection(connectIndex, attribute, value);
    }
}

IOReturn AMDGarnetAPUFramebuffer::setAttributeForConnection(IOIndex   connectIndex,
                                                            IOSelect  attribute,
                                                            uintptr_t value) {
    if (connectIndex != 0 || !head_) {
        return kIOReturnBadArgument;
    }
    switch (attribute) {
    case kConnectionEnable:
        head_->online = (value != 0);
        return kIOReturnSuccess;
    case kConnectionSyncEnable:
    case kConnectionPower:
        return kIOReturnSuccess;
    default:
        return super::setAttributeForConnection(connectIndex, attribute, value);
    }
}

bool AMDGarnetAPUFramebuffer::hasDDCConnect(IOIndex connectIndex) {
    return connectIndex == 0 && head_ && head_->active;
}

IOReturn AMDGarnetAPUFramebuffer::getDDCBlock(IOIndex      connectIndex,
                                              UInt32       blockNumber,
                                              IOSelect     blockType,
                                              IOOptionBits options,
                                              UInt8       *data,
                                              IOByteCount *length) {
    (void)options;
    if (connectIndex != 0 || !head_ || !data || !length) {
        return kIOReturnBadArgument;
    }
    if (blockType != kIODDCBlockTypeEDID || blockNumber != 1u) {
        return kIOReturnUnsupported;
    }
    if (*length < GAPU_EDID_BLOCK_SIZE) {
        return kIOReturnNoSpace;
    }
    memcpy(data, head_->edid, GAPU_EDID_BLOCK_SIZE);
    *length = GAPU_EDID_BLOCK_SIZE;
    return kIOReturnSuccess;
}

IOReturn AMDGarnetAPUFramebuffer::setGammaTable(UInt32 channelCount,
                                                UInt32 dataCount,
                                                UInt32 dataWidth,
                                                void  *data) {
    return setGammaTable(channelCount, dataCount, dataWidth, data, false);
}

IOReturn AMDGarnetAPUFramebuffer::setGammaTable(UInt32 channelCount,
                                                UInt32 dataCount,
                                                UInt32 dataWidth,
                                                void  *data,
                                                bool   syncToVBL) {
    (void)channelCount;
    (void)dataCount;
    (void)dataWidth;
    (void)data;
    (void)syncToVBL;
    return kIOReturnSuccess;
}

IOReturn AMDGarnetAPUFramebuffer::registerForInterruptType(IOSelect          interruptType,
                                                           IOFBInterruptProc proc,
                                                           OSObject         *target,
                                                           void             *ref,
                                                           void            **interruptRef) {
    if (!proc || !interruptRef || !vblLock_) {
        return kIOReturnBadArgument;
    }

    IrqSlot *slot = nullptr;
    if (interruptType == kIOFBVBLInterruptType) {
        slot = &vblSlot_;
    } else if (interruptType == kIOFBConnectInterruptType) {
        slot = &connectSlot_;
    } else {
        return kIOReturnUnsupported;
    }

    IOLockLock(vblLock_);
    slot->proc       = proc;
    slot->target     = target;
    slot->ref        = ref;
    slot->registered = true;
    slot->enabled    = true;
    *interruptRef    = slot;
    if (slot == &vblSlot_ && !stopping_) {
        scheduleNextVblLocked();
    }
    IOLockUnlock(vblLock_);
    return kIOReturnSuccess;
}

IOReturn AMDGarnetAPUFramebuffer::unregisterInterrupt(void *interruptRef) {
    if (!interruptRef || !vblLock_) {
        return kIOReturnBadArgument;
    }
    IrqSlot *slot = static_cast<IrqSlot *>(interruptRef);
    if (slot != &vblSlot_ && slot != &connectSlot_) {
        return kIOReturnBadArgument;
    }

    IOLockLock(vblLock_);
    slot->enabled    = false;
    slot->registered = false;
    slot->proc       = nullptr;
    slot->target     = nullptr;
    slot->ref        = nullptr;
    IOLockUnlock(vblLock_);

    if (slot == &vblSlot_ && vblTimer_) {
        thread_call_cancel(vblTimer_);
    }
    return kIOReturnSuccess;
}

IOReturn AMDGarnetAPUFramebuffer::setInterruptState(void *interruptRef, UInt32 state) {
    if (!interruptRef || !vblLock_) {
        return kIOReturnBadArgument;
    }
    IrqSlot *slot = static_cast<IrqSlot *>(interruptRef);
    if (slot != &vblSlot_ && slot != &connectSlot_) {
        return kIOReturnBadArgument;
    }

    bool enable = (state != kDisabledInterruptState);
    IOLockLock(vblLock_);
    slot->enabled = enable && slot->registered && !stopping_;
    if (slot == &vblSlot_ && slot->enabled) {
        scheduleNextVblLocked();
    }
    IOLockUnlock(vblLock_);

    if (slot == &vblSlot_ && !enable && vblTimer_) {
        thread_call_cancel(vblTimer_);
    }
    return kIOReturnSuccess;
}

void AMDGarnetAPUFramebuffer::getVBLTime(AbsoluteTime *time, AbsoluteTime *delta) {
    if (!vblLock_) {
        return;
    }
    IOLockLock(vblLock_);
    uint64_t last = lastVblAbs_;
    uint64_t step = vblDeltaAbs_;
    IOLockUnlock(vblLock_);

    if (time) {
        *time = *reinterpret_cast<AbsoluteTime *>(&last);
    }
    if (delta) {
        *delta = *reinterpret_cast<AbsoluteTime *>(&step);
    }
}

void AMDGarnetAPUFramebuffer::vblTimerCallback(thread_call_param_t param0,
                                               thread_call_param_t param1) {
    (void)param1;
    AMDGarnetAPUFramebuffer *self = static_cast<AMDGarnetAPUFramebuffer *>(param0);
    if (self) {
        self->onVblTick();
    }
}

void AMDGarnetAPUFramebuffer::scheduleNextVblLocked() {
    if (!vblTimer_ || stopping_) {
        return;
    }
    uint64_t nowAbs = 0;
    clock_get_uptime(&nowAbs);
    if (vblDeltaAbs_ == 0) {
        nanoseconds_to_absolutetime(framePeriodNs(head_ ? head_->refreshHz : 60u), &vblDeltaAbs_);
    }
    thread_call_enter_delayed(vblTimer_, nowAbs + vblDeltaAbs_);
}

void AMDGarnetAPUFramebuffer::onVblTick() {
    IOFBInterruptProc proc   = nullptr;
    OSObject         *target = nullptr;
    void             *ref    = nullptr;
    bool              rearm  = false;

    uint64_t nowAbs = 0;
    clock_get_uptime(&nowAbs);

    IOLockLock(vblLock_);
    lastVblAbs_ = nowAbs;
    if (!stopping_ && vblSlot_.registered && vblSlot_.enabled && vblSlot_.proc) {
        proc   = vblSlot_.proc;
        target = vblSlot_.target;
        ref    = vblSlot_.ref;
        rearm  = true;
    }
    IOLockUnlock(vblLock_);

    if (proc) {
        proc(target, ref);
    }

    if (rearm) {
        IOLockLock(vblLock_);
        if (!stopping_ && vblSlot_.registered && vblSlot_.enabled) {
            scheduleNextVblLocked();
        }
        IOLockUnlock(vblLock_);
    }
}
