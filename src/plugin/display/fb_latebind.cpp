// SPDX-License-Identifier: MIT
#include "display/fb_latebind.hpp"
#include "display/dcn31.hpp"
#include "display/display_controller.hpp"
#include "hw_ip/ih52_icm.hpp"

#include "gapu_contract.h"
#include "gapu_dcn.h"
#include "gapu_edid.h"
#include "mode_policy.hpp"
#include "pci_owner.hpp"
#include "resolver.hpp"

#include <Headers/kern_util.hpp>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/graphics/IOFramebuffer.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>
#include <string.h>

extern "C" {
void *gapu_osobject_new(size_t size) __asm__("__ZN8OSObjectnwEm");
void  gapu_osobject_delete(void *ptr, size_t size) __asm__("__ZN8OSObjectdlEPvm");
}

namespace {

constexpr uint32_t kMaxVtableSlots   = 400u;
constexpr uint32_t kMinFbVtableSlots = 120u;
constexpr uint32_t kVtableHdrPtrs    = 2u; // [offset_to_top, rtti]
constexpr uint32_t kGapuRowAlign     = 256u;

constexpr IOSelect kGapuAttrWSAA       = 'wsaa';
constexpr IOSelect kGapuAttrAMTR       = 'amtr';
constexpr IOSelect kGapuAttrBrightness = 'bklt';

struct GapuIrqSlot {
    IOSelect          type;
    IOFBInterruptProc proc;
    OSObject         *target;
    void             *ref;
    bool              registered;
    bool              enabled;
};

struct GapuLateFbExtra {
    AMDGarnetAPUBootDisplayController *controller;
    GapuDisplayHead                   *head;
    uint32_t                           headIndex;
    IOBufferMemoryDescriptor          *fallbackBuf;
    IOSimpleLock                      *vblSpinLock;
    thread_call_t                      vblTimer;
    bool                               stopping;
    bool                               hwVblActive;
    uint64_t                           lastVblAbs;
    uint64_t                           vblDeltaAbs;
    uintptr_t                          wsaaState;
    uintptr_t                          powerState;
    GapuIrqSlot                        vblSlot;
    GapuIrqSlot                        connectSlot;
};

class GapuLateMetaClass final : public OSMetaClass {
public:
    using AllocFn = OSObject *(*)(const OSMetaClass *meta);

    static void *operator new(size_t, void *p) noexcept { return p; }
    using OSMetaClass::operator delete;

    GapuLateMetaClass(const char *name, const OSMetaClass *superMeta,
                      unsigned int size, AllocFn allocFn)
        : OSMetaClass(name, superMeta, size), allocFn_(allocFn) {}

    OSObject *alloc() const override {
        return allocFn_ ? allocFn_(this) : nullptr;
    }

private:
    AllocFn allocFn_;
};

using ParentC2Fn        = void (*)(void *self, const OSMetaClass *meta);
using ParentD2Fn        = void (*)(void *self);
using HandleEventFn     = IOReturn (*)(void *self, int event, void *info);
using ParentStartFn     = bool (*)(void *self, IOService *provider);
using ParentStopFn      = void (*)(void *self, IOService *provider);
using ParentFreeFn      = void (*)(void *self);
using ParentGetAttrFn   = IOReturn (*)(void *self, IOSelect attr, uintptr_t *val);
using ParentSetAttrFn   = IOReturn (*)(void *self, IOSelect attr, uintptr_t val);
using ParentGetAttrCnFn = IOReturn (*)(void *self, IOIndex idx, IOSelect attr, uintptr_t *val);
using ParentSetAttrCnFn = IOReturn (*)(void *self, IOIndex idx, IOSelect attr, uintptr_t val);

using OsRuntimeInitCppFn = int (*)(void *osKext);

IOLock            *gWaitLock         = nullptr;
int                gWaitEvent        = 0;
bool               gSettled          = false;
bool               gArmed            = false;
bool               gPendingRegister  = false;
bool               gCppHookInstalled = false;
int                gDiagState        = 0; // 0=idle, 1=pending, 2=armed, -1=off/failed
mach_vm_address_t  gOrgOsRuntimeInit = 0;
uint32_t           gPendingSlots     = 0u;

const OSMetaClass *gFbParentMeta     = nullptr;
const uintptr_t   *gFbParentVt       = nullptr;
ParentC2Fn         gFbParentC2       = nullptr;
ParentD2Fn         gFbParentD2       = nullptr;
HandleEventFn      gFbHandleEvent    = nullptr;
uint32_t           gFbParentClassSz  = 0u;
uint32_t           gExtraOffset      = 0u;
uint32_t           gInstanceBytes    = 0u;

uint32_t           gSlotStart        = 0u;
uint32_t           gSlotStop         = 0u;
uint32_t           gSlotFree         = 0u;
uint32_t           gSlotGetAttr      = 0u;
uint32_t           gSlotSetAttr      = 0u;
uint32_t           gSlotGetAttrConn  = 0u;
uint32_t           gSlotSetAttrConn  = 0u;

uintptr_t          gFbLeafVt[kMaxVtableSlots + kVtableHdrPtrs + 1u] {};
alignas(GapuLateMetaClass) uint8_t gFbMetaStorage[sizeof(GapuLateMetaClass)] {};
GapuLateMetaClass *gFbLeafMeta       = nullptr;

template <typename MemFn>
uint32_t pmfSlot(MemFn pmf) {
    struct ItaniumPmf {
        uintptr_t ptr;
        ptrdiff_t adj;
    };
    static_assert(sizeof(MemFn) == sizeof(ItaniumPmf), "Itanium x86_64 PMF layout required");
    ItaniumPmf raw {};
    memcpy(&raw, &pmf, sizeof(raw));
    if ((raw.ptr & 1u) == 0u) {
        return 0xFFFFFFFFu;
    }
    return static_cast<uint32_t>((raw.ptr - 1u) / sizeof(uintptr_t));
}

GapuLateFbExtra *extraOf(void *self) {
    return reinterpret_cast<GapuLateFbExtra *>(static_cast<uint8_t *>(self) + gExtraOffset);
}

bool isPhysicalHead(const GapuLateFbExtra *ex) {
    return ex && ex->head && !ex->head->virtualHead &&
           ex->controller && ex->controller->isPhysicalDisplayMode() &&
           ex->controller->getDeviceRecord() != nullptr;
}

uint32_t alignRowBytes(uint32_t width) {
    uint32_t raw = width * 4u;
    return (raw + (kGapuRowAlign - 1u)) & ~(kGapuRowAlign - 1u);
}

uint64_t framePeriodNs(uint32_t refreshHz) {
    uint32_t hz = (refreshHz >= 24u && refreshHz <= 360u) ? refreshHz : 60u;
    return 1000000000ULL / static_cast<uint64_t>(hz);
}

const gapu_vfb_mode_t *findVfbModeById(IODisplayModeID modeId) {
    size_t count = 0;
    const gapu_vfb_mode_t *modes = gapu_vfb_get_modes(&count);
    for (size_t i = 0; i < count; ++i) {
        if (static_cast<IODisplayModeID>(modes[i].id) == modeId) {
            return &modes[i];
        }
    }
    return nullptr;
}

void scheduleNextVblTimer(GapuLateFbExtra *ex) {
    if (!ex || !ex->vblTimer || !ex->vblSpinLock) {
        return;
    }
    uint64_t nowAbs = 0;
    clock_get_uptime(&nowAbs);
    uint64_t deltaAbs = 0;
    bool shouldArm = false;

    IOSimpleLockLock(ex->vblSpinLock);
    if (!ex->stopping && !ex->hwVblActive && ex->vblSlot.registered && ex->vblSlot.enabled) {
        if (ex->vblDeltaAbs == 0) {
            nanoseconds_to_absolutetime(framePeriodNs(ex->head ? ex->head->refreshHz : 60u),
                                        &ex->vblDeltaAbs);
        }
        deltaAbs  = ex->vblDeltaAbs;
        shouldArm = true;
    }
    IOSimpleLockUnlock(ex->vblSpinLock);

    if (shouldArm) {
        thread_call_enter_delayed(ex->vblTimer, nowAbs + deltaAbs);
    }
}

void vblTimerCallback(thread_call_param_t param0, thread_call_param_t /*param1*/) {
    void *self = static_cast<void *>(param0);
    if (!self) {
        return;
    }
    GapuLateFbExtra *ex = extraOf(self);
    if (!ex || !ex->vblSpinLock) {
        return;
    }

    IOFBInterruptProc proc   = nullptr;
    OSObject         *target = nullptr;
    void             *ref    = nullptr;
    bool              rearm  = false;

    uint64_t nowAbs = 0;
    clock_get_uptime(&nowAbs);

    IOSimpleLockLock(ex->vblSpinLock);
    if (!ex->stopping && !ex->hwVblActive) {
        ex->lastVblAbs = nowAbs;
        if (ex->vblSlot.registered && ex->vblSlot.enabled && ex->vblSlot.proc) {
            proc   = ex->vblSlot.proc;
            target = ex->vblSlot.target;
            ref    = ex->vblSlot.ref;
            rearm  = true;
        }
    }
    IOSimpleLockUnlock(ex->vblSpinLock);

    if (proc) {
        proc(target, ref);
    }
    if (rearm) {
        scheduleNextVblTimer(ex);
    }
}

void publishHandshakeProperties(void *self) {
    auto *svc = static_cast<IOService *>(self);
    GapuLateFbExtra *ex = extraOf(self);
    if (!svc || !ex || !ex->controller || !ex->head) {
        return;
    }

    uint64_t fbOff = ex->head->fbOffset;
    uint32_t fbSz  = ex->head->fbSize;
    if (OSData *offData = OSData::withBytes(&fbOff, sizeof(fbOff))) {
        svc->setProperty(GAPU_PROP_ATY_FB_OFFSET, offData);
        offData->release();
    }
    if (OSData *szData = OSData::withBytes(&fbSz, sizeof(fbSz))) {
        svc->setProperty(GAPU_PROP_ATY_FB_SIZE, szData);
        szData->release();
    }
    if (OSData *edidData = OSData::withBytes(ex->head->edid, sizeof(ex->head->edid))) {
        svc->setProperty(kIODisplayEDIDKey, edidData);
        edidData->release();
    }

    const char *model = ex->controller->getModelName();
    if (model && model[0] != '\0') {
        if (OSData *modelData = OSData::withBytes(model, static_cast<unsigned int>(strlen(model) + 1u))) {
            svc->setProperty("model", modelData);
            modelData->release();
        }
    }

    svc->setProperty("VRAM,totalMB", ex->controller->getVramTotalMB(), 32);
    svc->setProperty(kIOFBGammaCountKey, GAPU_DCN_GAMMA_ENTRIES, 32);
    svc->setProperty(kIOFBGammaWidthKey, 10u, 32);
    svc->setProperty("IOFBGammaHeaderSize", static_cast<uint64_t>(0), 32);
    svc->setProperty("GarnetAPUHeadIndex", ex->headIndex, 32);
    svc->setProperty(GAPU_PROP_MODE, ex->controller->getModeString());

    // Expose standard macOS display brightness parameter range for Mode 3 eDP panels.
    if (ex->head->isEdp) {
        if (OSDictionary *params = OSDictionary::withCapacity(1)) {
            if (OSDictionary *bright = OSDictionary::withCapacity(3)) {
                if (OSNumber *nMin = OSNumber::withNumber(static_cast<uint64_t>(0u), 32)) {
                    bright->setObject("min", nMin);
                    nMin->release();
                }
                if (OSNumber *nMax = OSNumber::withNumber(static_cast<uint64_t>(GAPU_DCN_PWM_LEVEL_MAX), 32)) {
                    bright->setObject("max", nMax);
                    nMax->release();
                }
                if (OSNumber *nVal = OSNumber::withNumber(static_cast<uint64_t>(ex->head->backlightLevel), 32)) {
                    bright->setObject("value", nVal);
                    nVal->release();
                }
                params->setObject(kIODisplayBrightnessKey, bright);
                bright->release();
            }
            svc->setProperty(kIODisplayParametersKey, params);
            params->release();
        }
    }
}

// ---- Late-bound IOFramebuffer virtual method overrides ----

void lateFbD1(void *self) {
    if (gFbParentD2) {
        gFbParentD2(self);
    }
}

void lateFbD0(void *self) {
    lateFbD1(self);
    gapu_osobject_delete(self, gInstanceBytes);
}

const OSMetaClass *lateFbGetMetaClass(const void *) {
    return gFbLeafMeta;
}

bool lateFbStart(void *self, IOService *provider) {
    GapuLateFbExtra *ex = extraOf(self);
    if (!ex || !ex->controller || !ex->head) {
        return false;
    }
    publishHandshakeProperties(self);
    if (isPhysicalHead(ex)) {
        GapuDcn31::setFbVblSink(ex->headIndex, &GapuFbLateBind::deliverHwVbl, self);
    }
    auto parentStart = reinterpret_cast<ParentStartFn>(gFbParentVt[kVtableHdrPtrs + gSlotStart]);
    bool ok = parentStart ? parentStart(self, provider) : false;
    if (!ok && isPhysicalHead(ex)) {
        GapuDcn31::setFbVblSink(ex->headIndex, nullptr, nullptr);
    }
    return ok;
}

void lateFbStop(void *self, IOService *provider) {
    GapuLateFbExtra *ex = extraOf(self);
    if (ex && isPhysicalHead(ex)) {
        GapuDcn31::enableHwHpd(*ex->controller->getDeviceRecord(), ex->headIndex, false);
        GapuDcn31::setFbHpdSink(ex->headIndex, nullptr, nullptr, nullptr);
        GapuDcn31::enableHwVbl(*ex->controller->getDeviceRecord(), ex->headIndex, false);
        GapuDcn31::setFbVblSink(ex->headIndex, nullptr, nullptr);
        // Drain any in-flight IH 5.2 workloop VBL/HPD callback before tearing down FB state.
        GapuIh52Icm::syncWorkLoopBarrier();
    }
    if (ex && ex->vblSpinLock) {
        IOSimpleLockLock(ex->vblSpinLock);
        ex->stopping            = true;
        ex->hwVblActive         = false;
        ex->vblSlot.enabled     = false;
        ex->connectSlot.enabled = false;
        IOSimpleLockUnlock(ex->vblSpinLock);
    }
    if (ex && ex->vblTimer) {
        thread_call_cancel_wait(ex->vblTimer);
    }
    auto parentStop = reinterpret_cast<ParentStopFn>(gFbParentVt[kVtableHdrPtrs + gSlotStop]);
    if (parentStop) {
        parentStop(self, provider);
    }
}

void lateFbFree(void *self) {
    GapuLateFbExtra *ex = extraOf(self);
    if (ex) {
        if (ex->head && !ex->head->virtualHead) {
            GapuDcn31::setFbHpdSink(ex->headIndex, nullptr, nullptr, nullptr);
            GapuDcn31::setFbVblSink(ex->headIndex, nullptr, nullptr);
            GapuIh52Icm::syncWorkLoopBarrier();
        }
        if (ex->vblTimer) {
            thread_call_cancel_wait(ex->vblTimer);
            thread_call_free(ex->vblTimer);
            ex->vblTimer = nullptr;
        }
        if (ex->vblSpinLock) {
            IOSimpleLockFree(ex->vblSpinLock);
            ex->vblSpinLock = nullptr;
        }
        if (ex->fallbackBuf) {
            ex->fallbackBuf->complete(kIODirectionInOut);
            ex->fallbackBuf->release();
            ex->fallbackBuf = nullptr;
        }
    }
    auto parentFree = reinterpret_cast<ParentFreeFn>(gFbParentVt[kVtableHdrPtrs + gSlotFree]);
    if (parentFree) {
        parentFree(self);
    }
}

IOReturn lateFbEnableController(void *self) {
    GapuLateFbExtra *ex = extraOf(self);
    if (!ex || !ex->head) {
        return kIOReturnNotReady;
    }
    uint64_t deltaAbs = 0;
    nanoseconds_to_absolutetime(framePeriodNs(ex->head->refreshHz), &deltaAbs);
    uint64_t nowAbs = 0;
    clock_get_uptime(&nowAbs);
    if (ex->vblSpinLock) {
        IOSimpleLockLock(ex->vblSpinLock);
        ex->lastVblAbs  = nowAbs;
        ex->vblDeltaAbs = deltaAbs;
        IOSimpleLockUnlock(ex->vblSpinLock);
    }
    publishHandshakeProperties(self);
    return kIOReturnSuccess;
}

IODeviceMemory *lateFbGetApertureRange(void *self, IOPixelAperture aperture) {
    GapuLateFbExtra *ex = extraOf(self);
    if (aperture != kIOFBSystemAperture || !ex || !ex->controller || !ex->head) {
        return nullptr;
    }
    if (IODeviceMemory *bar0 = ex->controller->getBar0Memory()) {
        const uint64_t bar0Len = static_cast<uint64_t>(bar0->getLength());
        if (ex->head->fbOffset <= bar0Len && ex->head->fbSize <= bar0Len - ex->head->fbOffset) {
            if (IODeviceMemory *sub = IODeviceMemory::withSubRange(bar0, ex->head->fbOffset, ex->head->fbSize)) {
                return sub;
            }
        }
    }
    if (!ex->fallbackBuf) {
        IOBufferMemoryDescriptor *buf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, kIODirectionInOut | kIOMemoryPhysicallyContiguous,
            ex->head->fbSize, 0x00000FFFFFFFFFFFULL);
        if (buf) {
            if (buf->prepare(kIODirectionInOut) == kIOReturnSuccess) {
                ex->fallbackBuf = buf;
            } else {
                buf->release();
            }
        }
    }
    if (ex->fallbackBuf) {
        IOPhysicalAddress phys = ex->fallbackBuf->getPhysicalAddress();
        if (phys != 0) {
            return IODeviceMemory::withRange(phys, ex->head->fbSize);
        }
    }
    return nullptr;
}

IODeviceMemory *lateFbGetVRAMRange(void *self) {
    GapuLateFbExtra *ex = extraOf(self);
    if (!ex || !ex->controller) {
        return nullptr;
    }
    IODeviceMemory *bar0 = ex->controller->getBar0Memory();
    if (bar0) {
        bar0->retain();
    }
    return bar0;
}

const char *lateFbGetPixelFormats(void *) {
    static const char kFormats[] = IO32BitDirectPixels "\0";
    return kFormats;
}

IOItemCount lateFbGetDisplayModeCount(void *self) {
    GapuLateFbExtra *ex = extraOf(self);
    if (isPhysicalHead(ex)) {
        if (const gapu_dcn_edid_info_t *edid = GapuDcn31::getHeadEdidInfo(ex->headIndex)) {
            return static_cast<IOItemCount>(edid->mode_count);
        }
    }
    size_t count = 0;
    (void)gapu_vfb_get_modes(&count);
    return static_cast<IOItemCount>(count);
}

IOReturn lateFbGetDisplayModes(void *self, IODisplayModeID *allDisplayModes) {
    if (!allDisplayModes) {
        return kIOReturnBadArgument;
    }
    GapuLateFbExtra *ex = extraOf(self);
    if (isPhysicalHead(ex)) {
        if (const gapu_dcn_edid_info_t *edid = GapuDcn31::getHeadEdidInfo(ex->headIndex)) {
            for (uint32_t i = 0u; i < edid->mode_count; ++i) {
                allDisplayModes[i] = static_cast<IODisplayModeID>(edid->modes[i].mode_id);
            }
            return kIOReturnSuccess;
        }
    }
    size_t count = 0;
    const gapu_vfb_mode_t *modes = gapu_vfb_get_modes(&count);
    for (size_t i = 0; i < count; ++i) {
        allDisplayModes[i] = static_cast<IODisplayModeID>(modes[i].id);
    }
    return kIOReturnSuccess;
}

IOReturn lateFbGetInfoForMode(void *self, IODisplayModeID mode, IODisplayModeInformation *info) {
    if (!info) {
        return kIOReturnBadArgument;
    }
    GapuLateFbExtra *ex = extraOf(self);
    if (isPhysicalHead(ex)) {
        const gapu_dcn_mode_entry_t *m = GapuDcn31::findModeById(ex->headIndex, static_cast<uint32_t>(mode));
        if (!m) {
            return kIOReturnUnsupportedMode;
        }
        memset(info, 0, sizeof(*info));
        info->nominalWidth  = m->nominal_width;
        info->nominalHeight = m->nominal_height;
        info->refreshRate   = static_cast<IOFixed1616>(m->timing.refresh_hz << 16);
        info->maxDepthIndex = 0;
        info->flags         = kDisplayModeValidFlag | kDisplayModeSafeFlag |
                              kDisplayModeAlwaysShowFlag | kDisplayModeAcceleratorBackedFlag;
        if (m->is_native) {
            info->flags |= kDisplayModeDefaultFlag | kDisplayModeNativeFlag;
        }
        if (m->hidpi) {
            info->flags |= kDisplayModeValidForHiResFlag;
        }
        info->imageWidth  = ex->head->imageWidthMm ? ex->head->imageWidthMm : 600u;
        info->imageHeight = ex->head->imageHeightMm ? ex->head->imageHeightMm : 340u;
        return kIOReturnSuccess;
    }

    const gapu_vfb_mode_t *m = findVfbModeById(mode);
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

UInt64 lateFbGetPixelFmtsForMode(void *, IODisplayModeID, IOIndex) {
    return 0;
}

IOReturn lateFbGetPixelInfo(void *self, IODisplayModeID mode, IOIndex depth,
                            IOPixelAperture aperture, IOPixelInformation *pi) {
    if (!pi || aperture != kIOFBSystemAperture || depth != 0) {
        return kIOReturnBadArgument;
    }
    uint32_t w = 0u, h = 0u;
    GapuLateFbExtra *ex = extraOf(self);
    if (isPhysicalHead(ex)) {
        const gapu_dcn_mode_entry_t *m = GapuDcn31::findModeById(ex->headIndex, static_cast<uint32_t>(mode));
        if (!m) {
            return kIOReturnUnsupportedMode;
        }
        w = m->timing.h_active;
        h = m->timing.v_active;
    } else {
        const gapu_vfb_mode_t *m = findVfbModeById(mode);
        if (!m) {
            return kIOReturnUnsupportedMode;
        }
        w = m->width;
        h = m->height;
    }

    memset(pi, 0, sizeof(*pi));
    pi->activeWidth       = w;
    pi->activeHeight      = h;
    pi->bytesPerRow       = alignRowBytes(w);
    pi->bitsPerPixel      = 32;
    pi->pixelType         = kIORGBDirectPixels;
    pi->componentCount    = 3;
    pi->bitsPerComponent  = 8;
    pi->componentMasks[0] = 0x00FF0000u;
    pi->componentMasks[1] = 0x0000FF00u;
    pi->componentMasks[2] = 0x000000FFu;
    snprintf(pi->pixelFormat, sizeof(pi->pixelFormat), "%s", IO32BitDirectPixels);
    return kIOReturnSuccess;
}

IOReturn lateFbGetCurrentMode(void *self, IODisplayModeID *mode, IOIndex *depth) {
    GapuLateFbExtra *ex = extraOf(self);
    if (!mode || !depth || !ex || !ex->head) {
        return kIOReturnBadArgument;
    }
    *mode  = static_cast<IODisplayModeID>(ex->head->currentModeId);
    *depth = static_cast<IOIndex>(ex->head->currentDepth);
    return kIOReturnSuccess;
}

IOReturn lateFbSetDisplayMode(void *self, IODisplayModeID mode, IOIndex depth) {
    GapuLateFbExtra *ex = extraOf(self);
    if (depth != 0 || !ex || !ex->head || !ex->vblSpinLock) {
        return kIOReturnBadArgument;
    }

    if (isPhysicalHead(ex)) {
        const gapu_dcn_mode_entry_t *m = GapuDcn31::findModeById(ex->headIndex, static_cast<uint32_t>(mode));
        if (!m) {
            return kIOReturnUnsupportedMode;
        }
        IOReturn rc = GapuDcn31::setDisplayMode(*ex->controller->getDeviceRecord(),
                                                ex->headIndex, *ex->head, *m);
        if (rc != kIOReturnSuccess) {
            return rc;
        }
        uint64_t deltaAbs = 0;
        nanoseconds_to_absolutetime(framePeriodNs(m->timing.refresh_hz), &deltaAbs);
        IOSimpleLockLock(ex->vblSpinLock);
        ex->head->currentDepth = depth;
        ex->vblDeltaAbs        = deltaAbs;
        IOSimpleLockUnlock(ex->vblSpinLock);
        return kIOReturnSuccess;
    }

    const gapu_vfb_mode_t *m = findVfbModeById(mode);
    if (!m) {
        return kIOReturnUnsupportedMode;
    }
    uint64_t deltaAbs = 0;
    nanoseconds_to_absolutetime(framePeriodNs(m->refresh_hz), &deltaAbs);

    IOSimpleLockLock(ex->vblSpinLock);
    ex->head->currentModeId = m->id;
    ex->head->currentDepth  = depth;
    ex->head->width         = m->width;
    ex->head->height        = m->height;
    ex->head->refreshHz     = m->refresh_hz;
    ex->vblDeltaAbs         = deltaAbs;
    IOSimpleLockUnlock(ex->vblSpinLock);
    return kIOReturnSuccess;
}

IOReturn lateFbGetTimingInfo(void *self, IODisplayModeID mode, IOTimingInformation *info) {
    if (!info) {
        return kIOReturnBadArgument;
    }
    memset(info, 0, sizeof(*info));
    info->appleTimingID = kIOTimingIDInvalid;
    info->flags         = kIODetailedTimingValid;
    IODetailedTimingInformationV2 &t = info->detailedInfo.v2;

    GapuLateFbExtra *ex = extraOf(self);
    if (isPhysicalHead(ex)) {
        const gapu_dcn_mode_entry_t *m = GapuDcn31::findModeById(ex->headIndex, static_cast<uint32_t>(mode));
        if (!m) {
            return kIOReturnUnsupportedMode;
        }
        const uint64_t pclk = static_cast<uint64_t>(m->timing.pixel_clock_khz) * 1000ULL;
        t.signalConfig             = kIODigitalSignal;
        t.pixelClock               = pclk;
        t.minPixelClock            = pclk;
        t.maxPixelClock            = pclk;
        t.horizontalActive         = m->timing.h_active;
        t.horizontalBlanking       = m->timing.h_front_porch + m->timing.h_sync_width + m->timing.h_back_porch;
        t.horizontalSyncOffset     = m->timing.h_front_porch;
        t.horizontalSyncPulseWidth = m->timing.h_sync_width;
        t.verticalActive           = m->timing.v_active;
        t.verticalBlanking         = m->timing.v_front_porch + m->timing.v_sync_width + m->timing.v_back_porch;
        t.verticalSyncOffset       = m->timing.v_front_porch;
        t.verticalSyncPulseWidth   = m->timing.v_sync_width;
        t.horizontalSyncConfig     = m->timing.h_sync_positive ? kIOSyncPositivePolarity : 0u;
        t.verticalSyncConfig       = m->timing.v_sync_positive ? kIOSyncPositivePolarity : 0u;
        t.numLinks                 = 1u;
        t.pixelEncoding            = kIOPixelEncodingRGB444;
        t.bitsPerColorComponent    = (ex->head->bpc == 10u) ? kIOBitsPerColorComponent10
                                                            : kIOBitsPerColorComponent8;
        t.colorimetry              = kIOColorimetrysRGB;
        t.dynamicRange             = kIODynamicRangeSDR;
        if (m->hidpi) {
            info->flags       |= kIOScalingInfoValid;
            t.horizontalScaled = m->nominal_width;
            t.verticalScaled   = m->nominal_height;
        }
        return kIOReturnSuccess;
    }

    const gapu_vfb_mode_t *m = findVfbModeById(mode);
    if (!m) {
        return kIOReturnUnsupportedMode;
    }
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

IOItemCount lateFbGetConnectionCount(void *) {
    return 1;
}

IOReturn lateFbGetAttribute(void *self, IOSelect attribute, uintptr_t *value) {
    if (!value) {
        return kIOReturnBadArgument;
    }
    GapuLateFbExtra *ex = extraOf(self);
    switch (attribute) {
    case kGapuAttrWSAA:
    case kIOWindowServerActiveAttribute:
        *value = ex ? ex->wsaaState : 0u;
        return kIOReturnSuccess;
    case kGapuAttrAMTR:
        *value = 1u;
        return kIOReturnSuccess;
    case kGapuAttrBrightness:
        if (isPhysicalHead(ex) && ex->head->isEdp) {
            uint32_t lvl = ex->head->backlightLevel;
            (void)GapuDcn31::getBacklightLevel(*ex->controller->getDeviceRecord(), ex->headIndex, &lvl);
            ex->head->backlightLevel = lvl;
            *value = lvl;
            return kIOReturnSuccess;
        }
        return kIOReturnUnsupported;
    case kIOHardwareCursorAttribute:
        *value = 0u;
        return kIOReturnSuccess;
    case kIOPowerAttribute:
    case kIOPowerStateAttribute:
    case kIODriverPowerAttribute:
        *value = ex ? ex->powerState : 1u;
        return kIOReturnSuccess;
    case kIOFBDisplayState:
        *value = kIOFBDisplayState_AlreadyActive;
        return kIOReturnSuccess;
    default: {
        auto fn = reinterpret_cast<ParentGetAttrFn>(gFbParentVt[kVtableHdrPtrs + gSlotGetAttr]);
        return fn ? fn(self, attribute, value) : kIOReturnUnsupported;
    }
    }
}

IOReturn lateFbSetAttribute(void *self, IOSelect attribute, uintptr_t value) {
    GapuLateFbExtra *ex = extraOf(self);
    switch (attribute) {
    case kGapuAttrWSAA:
    case kIOWindowServerActiveAttribute:
        if (ex) ex->wsaaState = value;
        return kIOReturnSuccess;
    case kGapuAttrAMTR:
        if (isPhysicalHead(ex)) {
            GapuDeviceRecord *rec = ex->controller->getDeviceRecord();
            uint64_t targetMc = (value > 1u)
                ? static_cast<uint64_t>(value)
                : GapuDcn31::resolvePrimaryScanoutMcAddr(*rec, *ex->head);
            IOReturn rc = GapuDcn31::commitSurfaceFlip(
                *rec,
                ex->headIndex,
                targetMc,
                ex->head->width,
                ex->head->height,
                alignRowBytes(ex->head->width));
            if (rc == kIOReturnSuccess) {
                ex->head->activeScanoutMcAddr = targetMc;
            }
            return rc;
        }
        return kIOReturnSuccess;
    case kGapuAttrBrightness:
        if (isPhysicalHead(ex) && ex->head->isEdp) {
            uint32_t lvl = static_cast<uint32_t>(value > GAPU_DCN_PWM_LEVEL_MAX ? GAPU_DCN_PWM_LEVEL_MAX : value);
            IOReturn rc = GapuDcn31::setBacklightLevel(*ex->controller->getDeviceRecord(),
                                                       ex->headIndex, lvl);
            if (rc == kIOReturnSuccess) {
                ex->head->backlightLevel = lvl;
            }
            return rc;
        }
        return kIOReturnUnsupported;
    case kIOPowerAttribute:
    case kIODriverPowerAttribute:
        if (ex) {
            if (value == 0 && ex->powerState != 0) {
                if (gFbHandleEvent) gFbHandleEvent(self, kIOFBNotifyWillPowerOff, nullptr);
                ex->powerState = 0;
                if (gFbHandleEvent) gFbHandleEvent(self, kIOFBNotifyDidPowerOff, nullptr);
            } else if (value != 0 && ex->powerState == 0) {
                if (gFbHandleEvent) gFbHandleEvent(self, kIOFBNotifyWillPowerOn, nullptr);
                ex->powerState = value;
                if (gFbHandleEvent) gFbHandleEvent(self, kIOFBNotifyDidPowerOn, nullptr);
            } else {
                ex->powerState = value;
            }
        }
        return kIOReturnSuccess;
    default: {
        auto fn = reinterpret_cast<ParentSetAttrFn>(gFbParentVt[kVtableHdrPtrs + gSlotSetAttr]);
        return fn ? fn(self, attribute, value) : kIOReturnUnsupported;
    }
    }
}

IOReturn lateFbGetAttrConn(void *self, IOIndex idx, IOSelect attr, uintptr_t *value) {
    GapuLateFbExtra *ex = extraOf(self);
    if (idx != 0 || !ex || !ex->head) {
        return kIOReturnBadArgument;
    }
    switch (attr) {
    case kConnectionEnable:
    case kConnectionCheckEnable:
        if (value) *value = ex->head->online ? 1u : 0u;
        return kIOReturnSuccess;
    case kConnectionSupportsHLDDCSense:
        if (value) *value = 1u;
        return kIOReturnSuccess;
    case kConnectionFlags:
        if (value) *value = ex->head->isEdp ? kIOConnectionBuiltIn : 0u;
        return kIOReturnSuccess;
    case kConnectionSyncEnable:
        if (value) *value = 0u;
        return kIOReturnSuccess;
    case kConnectionColorModesSupported:
        if (value) *value = kIOPixelEncodingRGB444;
        return kIOReturnSuccess;
    case kConnectionColorDepthsSupported:
        if (value) *value = kIODisplayRGBColorComponentBits8 | kIODisplayRGBColorComponentBits10;
        return kIOReturnSuccess;
    case kConnectionEnableAudio:
    case kConnectionAudioStreaming:
        if (value) *value = ex->head->audioCapable ? 1u : 0u;
        return kIOReturnSuccess;
    case kGapuAttrBrightness:
        if (isPhysicalHead(ex) && ex->head->isEdp) {
            uint32_t lvl = ex->head->backlightLevel;
            (void)GapuDcn31::getBacklightLevel(*ex->controller->getDeviceRecord(), ex->headIndex, &lvl);
            ex->head->backlightLevel = lvl;
            if (value) *value = lvl;
            return kIOReturnSuccess;
        }
        return kIOReturnUnsupported;
    default: {
        auto fn = reinterpret_cast<ParentGetAttrCnFn>(gFbParentVt[kVtableHdrPtrs + gSlotGetAttrConn]);
        return fn ? fn(self, idx, attr, value) : kIOReturnUnsupported;
    }
    }
}

IOReturn lateFbSetAttrConn(void *self, IOIndex idx, IOSelect attr, uintptr_t value) {
    GapuLateFbExtra *ex = extraOf(self);
    if (idx != 0 || !ex || !ex->head) {
        return kIOReturnBadArgument;
    }
    switch (attr) {
    case kConnectionEnable:
        ex->head->online = (value != 0);
        return kIOReturnSuccess;
    case kConnectionSyncEnable:
    case kConnectionPower:
    case kConnectionEnableAudio:
        return kIOReturnSuccess;
    case kGapuAttrBrightness:
        if (isPhysicalHead(ex) && ex->head->isEdp) {
            uint32_t lvl = static_cast<uint32_t>(value > GAPU_DCN_PWM_LEVEL_MAX ? GAPU_DCN_PWM_LEVEL_MAX : value);
            IOReturn rc = GapuDcn31::setBacklightLevel(*ex->controller->getDeviceRecord(),
                                                       ex->headIndex, lvl);
            if (rc == kIOReturnSuccess) {
                ex->head->backlightLevel = lvl;
            }
            return rc;
        }
        return kIOReturnUnsupported;
    default: {
        auto fn = reinterpret_cast<ParentSetAttrCnFn>(gFbParentVt[kVtableHdrPtrs + gSlotSetAttrConn]);
        return fn ? fn(self, idx, attr, value) : kIOReturnUnsupported;
    }
    }
}

bool lateFbHasDDCConnect(void *self, IOIndex idx) {
    GapuLateFbExtra *ex = extraOf(self);
    return idx == 0 && ex && ex->head && ex->head->active && ex->head->online;
}

IOReturn lateFbGetDDCBlock(void *self, IOIndex idx, UInt32 blockNumber, IOSelect blockType,
                           IOOptionBits /*options*/, UInt8 *data, IOByteCount *length) {
    GapuLateFbExtra *ex = extraOf(self);
    if (idx != 0 || !ex || !ex->head || !data || !length) {
        return kIOReturnBadArgument;
    }
    if (blockType != kIODDCBlockTypeEDID) {
        return kIOReturnUnsupported;
    }
    const uint32_t maxBlocks = ex->head->edidBlockCount > 0u ? ex->head->edidBlockCount : 1u;
    if (blockNumber < 1u || blockNumber > maxBlocks || blockNumber > 2u) {
        return kIOReturnUnsupported;
    }
    if (*length < GAPU_EDID_BLOCK_SIZE) {
        return kIOReturnNoSpace;
    }
    const uint8_t *src = (blockNumber == 1u) ? ex->head->edid : ex->head->edidExt;
    memcpy(data, src, GAPU_EDID_BLOCK_SIZE);
    *length = GAPU_EDID_BLOCK_SIZE;
    return kIOReturnSuccess;
}

IOReturn lateFbSetGamma4(void *self, UInt32 channelCount, UInt32 dataCount,
                         UInt32 dataWidth, void *data) {
    GapuLateFbExtra *ex = extraOf(self);
    if (isPhysicalHead(ex)) {
        return GapuDcn31::setGammaTable(*ex->controller->getDeviceRecord(),
                                        ex->headIndex, channelCount, dataCount, dataWidth, data);
    }
    return kIOReturnSuccess;
}

IOReturn lateFbSetGamma5(void *self, UInt32 channelCount, UInt32 dataCount,
                         UInt32 dataWidth, void *data, bool /*syncToVBL*/) {
    return lateFbSetGamma4(self, channelCount, dataCount, dataWidth, data);
}

IOReturn lateFbRegisterIrq(void *self, IOSelect type, IOFBInterruptProc proc,
                           OSObject *target, void *ref, void **interruptRef) {
    GapuLateFbExtra *ex = extraOf(self);
    if (!proc || !interruptRef || !ex || !ex->vblSpinLock) {
        return kIOReturnBadArgument;
    }
    GapuIrqSlot *slot = nullptr;
    if (type == kIOFBVBLInterruptType) slot = &ex->vblSlot;
    else if (type == kIOFBConnectInterruptType) slot = &ex->connectSlot;
    else return kIOReturnUnsupported;

    bool useHwVbl = false;
    if (slot == &ex->vblSlot && isPhysicalHead(ex)) {
        useHwVbl = GapuDcn31::enableHwVbl(*ex->controller->getDeviceRecord(), ex->headIndex, true);
    }

    IOSimpleLockLock(ex->vblSpinLock);
    slot->proc       = proc;
    slot->target     = target;
    slot->ref        = ref;
    slot->registered = true;
    slot->enabled    = true;
    if (slot == &ex->vblSlot) {
        ex->hwVblActive = useHwVbl;
    }
    *interruptRef = slot;
    IOSimpleLockUnlock(ex->vblSpinLock);

    if (slot == &ex->vblSlot && !useHwVbl) {
        scheduleNextVblTimer(ex);
    }
    return kIOReturnSuccess;
}

IOReturn lateFbUnregisterIrq(void *self, void *interruptRef) {
    GapuLateFbExtra *ex = extraOf(self);
    if (!interruptRef || !ex || !ex->vblSpinLock) {
        return kIOReturnBadArgument;
    }
    auto *slot = static_cast<GapuIrqSlot *>(interruptRef);
    if (slot != &ex->vblSlot && slot != &ex->connectSlot) {
        return kIOReturnBadArgument;
    }
    if (slot == &ex->vblSlot && isPhysicalHead(ex)) {
        GapuDcn31::enableHwVbl(*ex->controller->getDeviceRecord(), ex->headIndex, false);
    }

    IOSimpleLockLock(ex->vblSpinLock);
    slot->enabled    = false;
    slot->registered = false;
    slot->proc       = nullptr;
    slot->target     = nullptr;
    slot->ref        = nullptr;
    if (slot == &ex->vblSlot) {
        ex->hwVblActive = false;
    }
    IOSimpleLockUnlock(ex->vblSpinLock);

    if (slot == &ex->vblSlot && ex->vblTimer) {
        thread_call_cancel(ex->vblTimer);
    }
    return kIOReturnSuccess;
}

IOReturn lateFbSetIrqState(void *self, void *interruptRef, UInt32 state) {
    GapuLateFbExtra *ex = extraOf(self);
    if (!interruptRef || !ex || !ex->vblSpinLock) {
        return kIOReturnBadArgument;
    }
    auto *slot = static_cast<GapuIrqSlot *>(interruptRef);
    if (slot != &ex->vblSlot && slot != &ex->connectSlot) {
        return kIOReturnBadArgument;
    }
    const bool enable = (state != kDisabledInterruptState);
    bool useHwVbl = false;
    if (slot == &ex->vblSlot && isPhysicalHead(ex)) {
        useHwVbl = GapuDcn31::enableHwVbl(*ex->controller->getDeviceRecord(), ex->headIndex, enable);
    }

    IOSimpleLockLock(ex->vblSpinLock);
    slot->enabled = enable && slot->registered && !ex->stopping;
    if (slot == &ex->vblSlot) {
        ex->hwVblActive = enable && useHwVbl;
    }
    IOSimpleLockUnlock(ex->vblSpinLock);

    if (slot == &ex->vblSlot) {
        if (enable && !useHwVbl) {
            scheduleNextVblTimer(ex);
        } else if (ex->vblTimer) {
            thread_call_cancel(ex->vblTimer);
        }
    }
    return kIOReturnSuccess;
}

void lateFbGetVBLTime(void *self, AbsoluteTime *time, AbsoluteTime *delta) {
    GapuLateFbExtra *ex = extraOf(self);
    if (!ex || !ex->vblSpinLock) {
        return;
    }
    IOSimpleLockLock(ex->vblSpinLock);
    uint64_t last = ex->lastVblAbs;
    uint64_t step = ex->vblDeltaAbs;
    IOSimpleLockUnlock(ex->vblSpinLock);
    if (time)  *time  = *reinterpret_cast<AbsoluteTime *>(&last);
    if (delta) *delta = *reinterpret_cast<AbsoluteTime *>(&step);
}

// Verified Tahoe 26 BootKC allocation sequence (matches Garnet 7c0f261 OSMetaClass accounting).
OSObject *lateFbAlloc(const OSMetaClass *meta) {
    if (!__atomic_load_n(&gArmed, __ATOMIC_ACQUIRE) ||
        !gFbParentC2 || !gFbParentVt || !meta || gInstanceBytes == 0u) {
        return nullptr;
    }
    void *mem = gapu_osobject_new(gInstanceBytes);
    if (!mem) {
        return nullptr;
    }
    memset(mem, 0, gInstanceBytes);
    gFbParentC2(mem, meta);
    if (*reinterpret_cast<const uintptr_t **>(mem) != (gFbParentVt + kVtableHdrPtrs)) {
        SYSLOG("gapu", "[fb-latebind] IOFramebuffer::C2 wrote unexpected vptr");
        if (gFbParentD2) {
            gFbParentD2(mem);
        }
        gapu_osobject_delete(mem, gInstanceBytes);
        return nullptr;
    }
    *reinterpret_cast<uintptr_t **>(mem) = gFbLeafVt + kVtableHdrPtrs;
    meta->instanceConstructed();
    return reinterpret_cast<OSObject *>(mem);
}

const OSMetaClass *lookupMetaClass(const char *name) {
    const OSSymbol *sym = OSSymbol::withCStringNoCopy(name);
    if (!sym) {
        return nullptr;
    }
    const OSMetaClass *mc = OSMetaClass::getMetaClassWithName(sym);
    sym->release();
    return mc;
}

void notifySettled(bool armed) {
    __atomic_store_n(&gDiagState, armed ? 2 : -1, __ATOMIC_RELEASE);
    if (!gWaitLock) {
        __atomic_store_n(&gArmed, armed, __ATOMIC_RELEASE);
        return;
    }
    IOLockLock(gWaitLock);
    __atomic_store_n(&gArmed, armed, __ATOMIC_RELEASE);
    gSettled = true;
    IOLockWakeup(gWaitLock, &gWaitEvent, false);
    IOLockUnlock(gWaitLock);
}

bool verifySlotAnchor(KernelPatcher &patcher, size_t ioGfxIdx, const char *sym,
                      uint32_t slot, const uintptr_t *vt, uint32_t nslots) {
    if (slot >= nslots) {
        SYSLOG("gapu", "[fb-latebind] slot %u out of range (%u) for %s", slot, nslots, sym);
        return false;
    }
    mach_vm_address_t addr = patcher.solveSymbol(ioGfxIdx, sym);
    patcher.clearError();
    if (addr == 0 || vt[kVtableHdrPtrs + slot] != static_cast<uintptr_t>(addr)) {
        SYSLOG("gapu", "[fb-latebind] ABI mismatch for %s at slot %u", sym, slot);
        return false;
    }
    return true;
}

// MUST only be invoked while current thread already holds OSKext::sKextLock and NOT
// OSMetaClass::loadLock (e.g. synchronously from _OSRuntimeInitializeCPP epilogue or
// OSKext::saveLoadedKextPanicList). This preserves XNU's exact sKextLock -> loadLock
// acquisition order and makes AB/BA deadlock with OSKext::load impossible.
void registerMetaClassUnderKextLock(const OSMetaClass *liveFbMeta) {
    if (!liveFbMeta || gFbLeafMeta) {
        return;
    }
    if (lookupMetaClass("AMDGarnetAPUFramebuffer") != nullptr) {
        SYSLOG("gapu", "[fb-latebind] AMDGarnetAPUFramebuffer already registered — standing down");
        notifySettled(false);
        return;
    }

    const uint32_t parentSz = liveFbMeta->getClassSize();
    if (parentSz < 0x100u || parentSz > 0x1000u) {
        SYSLOG("gapu", "[fb-latebind] unexpected IOFramebuffer class size 0x%x", parentSz);
        notifySettled(false);
        return;
    }

    gFbParentMeta    = liveFbMeta;
    gFbParentClassSz = parentSz;
    gExtraOffset     = (parentSz + 15u) & ~15u;
    gInstanceBytes   = gExtraOffset + static_cast<uint32_t>(sizeof(GapuLateFbExtra));

    void *modHandle = OSMetaClass::preModLoad(GAPU_PLUGIN_BUNDLE_ID);
    if (!modHandle) {
        SYSLOG("gapu", "[fb-latebind] OSMetaClass::preModLoad failed");
        notifySettled(false);
        return;
    }
    gFbLeafMeta = new (gFbMetaStorage) GapuLateMetaClass(
        "AMDGarnetAPUFramebuffer", gFbParentMeta, gInstanceBytes, &lateFbAlloc);
    const IOReturn kr = OSMetaClass::postModLoad(modHandle);
    if (kr != kIOReturnSuccess) {
        gFbLeafMeta = nullptr;
        SYSLOG("gapu", "[fb-latebind] OSMetaClass::postModLoad failed (0x%x)", kr);
        notifySettled(false);
        return;
    }

    IOLog("GarnetAPU: fb-latebind armed parent=0x%x total=0x%x slots=%u\n",
          gFbParentClassSz, gInstanceBytes, gPendingSlots);
    SYSLOG("gapu", "[fb-latebind] armed Full-SIP runtime AMDGarnetAPUFramebuffer (parent=0x%x total=0x%x slots=%u)",
           gFbParentClassSz, gInstanceBytes, gPendingSlots);
    notifySettled(true);
}

int hookOsRuntimeInitializeCpp(void *osKext) {
    auto orig = reinterpret_cast<OsRuntimeInitCppFn>(gOrgOsRuntimeInit);
    const int rc = orig(osKext);
    if (rc == 0 && __atomic_load_n(&gPendingRegister, __ATOMIC_ACQUIRE)) {
        // Called from OSKext::start(bool) right after kext's own preModLoad/postModLoad
        // completed: OSKext::sKextLock is held by this thread and OSMetaClass::loadLock is free.
        if (const OSMetaClass *liveFbMeta = lookupMetaClass("IOFramebuffer")) {
            if (__atomic_exchange_n(&gPendingRegister, false, __ATOMIC_ACQ_REL)) {
                registerMetaClassUnderKextLock(liveFbMeta);
            }
        }
    }
    return rc;
}

bool shouldSkipLateBindForHeadless() {
    if (GapuModePolicy::config().noBootKcFb ||
        GapuModePolicy::config().reqMode == GAPU_REQ_MODE_HEADLESS) {
        return true;
    }
    if (GapuDeviceRecord *rec = GapuPciOwner::getPrimaryDevice()) {
        if (rec->propertiesPublished &&
            (rec->mode == GAPU_MODE_HEADLESS || rec->mode == GAPU_MODE_OFF)) {
            return true;
        }
    }
    return false;
}

} // namespace

namespace GapuFbLateBind {

bool init() {
    gWaitLock = IOLockAlloc();
    __atomic_store_n(&gPendingRegister, false, __ATOMIC_RELEASE);
    __atomic_store_n(&gDiagState, 0, __ATOMIC_RELEASE);
    return gWaitLock != nullptr;
}

bool installKernelHooks(KernelPatcher &patcher) {
    if (GapuModePolicy::config().noBootKcFb ||
        GapuModePolicy::config().reqMode == GAPU_REQ_MODE_HEADLESS) {
        return true;
    }
    const GapuHookSpec specs[] = {
        {
            "_OSRuntimeInitializeCPP",
            reinterpret_cast<mach_vm_address_t>(hookOsRuntimeInitializeCpp),
            &gOrgOsRuntimeInit, nullptr, nullptr, 0, GapuHookTier::Optional, "fb-latebind"
        },
    };
    GapuResolveSummary summary {};
    (void)GapuResolver::applyHooks(patcher, KernelPatcher::KernelID, specs, arrsize(specs), &summary);
    gCppHookInstalled = (summary.applied == 1);
    if (!gCppHookInstalled) {
        SYSLOG("gapu", "[fb-latebind] failed to hook _OSRuntimeInitializeCPP — Mode 2/3 late-bind disabled fail-closed");
    }
    return gCppHookInstalled;
}

void signalUnavailable() {
    __atomic_store_n(&gPendingRegister, false, __ATOMIC_RELEASE);
    notifySettled(false);
}

bool onIOGraphicsLoaded(KernelPatcher &patcher, size_t ioGfxIndex) {
    if (shouldSkipLateBindForHeadless()) {
        SYSLOG("gapu", "[fb-latebind] skipped (headless/off or %s)", GAPU_ARG_NO_BOOTKC_FB);
        notifySettled(false);
        return false;
    }

    mach_vm_address_t ztvAddr = patcher.solveSymbol(ioGfxIndex, "__ZTV13IOFramebuffer");
    mach_vm_address_t c2Addr  = patcher.solveSymbol(ioGfxIndex, "__ZN13IOFramebufferC2EPK11OSMetaClass");
    mach_vm_address_t d2Addr  = patcher.solveSymbol(ioGfxIndex, "__ZN13IOFramebufferD2Ev");
    mach_vm_address_t heAddr  = patcher.solveSymbol(ioGfxIndex, "__ZN13IOFramebuffer11handleEventEiPv");
    patcher.clearError();
    if (!ztvAddr || !c2Addr || !d2Addr || !heAddr) {
        SYSLOG("gapu", "[fb-latebind] missing core IOFramebuffer symbols in IOGraphicsFamily");
        notifySettled(false);
        return false;
    }

    const auto *liveVt = reinterpret_cast<const uintptr_t *>(static_cast<uintptr_t>(ztvAddr));

    // Measure live vtable length safely (stops at zero/non-canonical pointer or cap).
    uint32_t nslots = 0u;
    while (nslots < kMaxVtableSlots) {
        const uintptr_t fn = liveVt[kVtableHdrPtrs + nslots];
        if ((fn >> 48) != 0xFFFFu) {
            break;
        }
        ++nslots;
    }
    if (nslots < kMinFbVtableSlots) {
        SYSLOG("gapu", "[fb-latebind] IOFramebuffer vtable too small (%u slots)", nslots);
        notifySettled(false);
        return false;
    }

    // Compute exact Itanium ABI virtual slots from SDK headers (zero static link refs).
    const uint32_t sGetMeta       = pmfSlot(&IOFramebuffer::getMetaClass);
    gSlotStart                    = pmfSlot(&IOFramebuffer::start);
    gSlotStop                     = pmfSlot(&IOFramebuffer::stop);
    gSlotFree                     = pmfSlot(&IOFramebuffer::free);
    const uint32_t sEnable        = pmfSlot(&IOFramebuffer::enableController);
    const uint32_t sGetAperture   = pmfSlot(&IOFramebuffer::getApertureRange);
    const uint32_t sGetVram       = pmfSlot(&IOFramebuffer::getVRAMRange);
    const uint32_t sGetPixFmts    = pmfSlot(&IOFramebuffer::getPixelFormats);
    const uint32_t sGetModeCnt    = pmfSlot(&IOFramebuffer::getDisplayModeCount);
    const uint32_t sGetModes      = pmfSlot(&IOFramebuffer::getDisplayModes);
    const uint32_t sGetModeInfo   = pmfSlot(&IOFramebuffer::getInformationForDisplayMode);
    const uint32_t sGetPixForMode = pmfSlot(&IOFramebuffer::getPixelFormatsForDisplayMode);
    const uint32_t sGetPixInfo    = pmfSlot(&IOFramebuffer::getPixelInformation);
    const uint32_t sGetCurMode    = pmfSlot(&IOFramebuffer::getCurrentDisplayMode);
    const uint32_t sSetMode       = pmfSlot(&IOFramebuffer::setDisplayMode);
    const uint32_t sGetStartMode  = pmfSlot(&IOFramebuffer::getStartupDisplayMode);
    const uint32_t sSetStartMode  = pmfSlot(&IOFramebuffer::setStartupDisplayMode);
    const uint32_t sGetTiming     = pmfSlot(&IOFramebuffer::getTimingInfoForDisplayMode);
    const uint32_t sGetConnCnt    = pmfSlot(&IOFramebuffer::getConnectionCount);
    gSlotGetAttr                  = pmfSlot(&IOFramebuffer::getAttribute);
    gSlotSetAttr                  = pmfSlot(&IOFramebuffer::setAttribute);
    gSlotGetAttrConn              = pmfSlot(&IOFramebuffer::getAttributeForConnection);
    gSlotSetAttrConn              = pmfSlot(&IOFramebuffer::setAttributeForConnection);
    const uint32_t sHasDdc        = pmfSlot(&IOFramebuffer::hasDDCConnect);
    const uint32_t sGetDdc        = pmfSlot(&IOFramebuffer::getDDCBlock);
    const uint32_t sGamma4        = pmfSlot(static_cast<IOReturn (IOFramebuffer::*)(UInt32, UInt32, UInt32, void *)>(&IOFramebuffer::setGammaTable));
    const uint32_t sGamma5        = pmfSlot(static_cast<IOReturn (IOFramebuffer::*)(UInt32, UInt32, UInt32, void *, bool)>(&IOFramebuffer::setGammaTable));
    const uint32_t sRegIrq        = pmfSlot(&IOFramebuffer::registerForInterruptType);
    const uint32_t sUnregIrq      = pmfSlot(&IOFramebuffer::unregisterInterrupt);
    const uint32_t sSetIrqSt      = pmfSlot(&IOFramebuffer::setInterruptState);
    const uint32_t sGetVbl        = pmfSlot(&IOFramebuffer::getVBLTime);

    // Cross-verify 10 runtime non-pure-virtual anchors against live Tahoe IOGraphicsFamily symbols.
    bool abiOk =
        verifySlotAnchor(patcher, ioGfxIndex, "__ZN13IOFramebuffer5startEP9IOService", gSlotStart, liveVt, nslots) &&
        verifySlotAnchor(patcher, ioGfxIndex, "__ZN13IOFramebuffer4stopEP9IOService", gSlotStop, liveVt, nslots) &&
        verifySlotAnchor(patcher, ioGfxIndex, "__ZN13IOFramebuffer4freeEv", gSlotFree, liveVt, nslots) &&
        verifySlotAnchor(patcher, ioGfxIndex, "__ZN13IOFramebuffer16enableControllerEv", sEnable, liveVt, nslots) &&
        verifySlotAnchor(patcher, ioGfxIndex, "__ZN13IOFramebuffer12getVRAMRangeEv", sGetVram, liveVt, nslots) &&
        verifySlotAnchor(patcher, ioGfxIndex, "__ZN13IOFramebuffer12getAttributeEjPm", gSlotGetAttr, liveVt, nslots) &&
        verifySlotAnchor(patcher, ioGfxIndex, "__ZN13IOFramebuffer12setAttributeEjm", gSlotSetAttr, liveVt, nslots) &&
        verifySlotAnchor(patcher, ioGfxIndex, "__ZN13IOFramebuffer25getAttributeForConnectionEijPm", gSlotGetAttrConn, liveVt, nslots) &&
        verifySlotAnchor(patcher, ioGfxIndex, "__ZN13IOFramebuffer25setAttributeForConnectionEijm", gSlotSetAttrConn, liveVt, nslots) &&
        verifySlotAnchor(patcher, ioGfxIndex, "__ZN13IOFramebuffer10getVBLTimeEPyS0_", sGetVbl, liveVt, nslots);

    // Also verify the 8 pure-virtual slots all point to the exact same __cxa_pure_virtual stub.
    const uint32_t pureSlots[8] = {
        sGetAperture, sGetPixFmts, sGetModeCnt, sGetModes,
        sGetModeInfo, sGetPixForMode, sGetPixInfo, sGetCurMode,
    };
    uintptr_t pureStub = (pureSlots[0] < nslots) ? liveVt[kVtableHdrPtrs + pureSlots[0]] : 0u;
    for (uint32_t ps : pureSlots) {
        if (ps >= nslots || liveVt[kVtableHdrPtrs + ps] != pureStub || pureStub == 0u) {
            abiOk = false;
        }
    }

    const uint32_t allSlots[] = {
        sGetMeta, sSetMode, sGetStartMode, sSetStartMode, sGetTiming,
        sGetConnCnt, sHasDdc, sGetDdc, sGamma4, sGamma5, sRegIrq, sUnregIrq, sSetIrqSt,
    };
    for (uint32_t sl : allSlots) {
        if (sl >= nslots) {
            abiOk = false;
        }
    }

    if (!abiOk) {
        SYSLOG("gapu", "[fb-latebind] fail-closed: IOFramebuffer ABI check failed");
        notifySettled(false);
        return false;
    }

    // Clone live IOFramebuffer vtable and patch only our verified override slots.
    memset(gFbLeafVt, 0, sizeof(gFbLeafVt));
    memcpy(gFbLeafVt, liveVt, (nslots + kVtableHdrPtrs) * sizeof(uintptr_t));

    auto patchSlot = [&](uint32_t slot, auto fnPtr) {
        gFbLeafVt[kVtableHdrPtrs + slot] = reinterpret_cast<uintptr_t>(fnPtr);
    };
    patchSlot(0u,               &lateFbD1);
    patchSlot(1u,               &lateFbD0);
    patchSlot(sGetMeta,         &lateFbGetMetaClass);
    patchSlot(gSlotStart,       &lateFbStart);
    patchSlot(gSlotStop,        &lateFbStop);
    patchSlot(gSlotFree,        &lateFbFree);
    patchSlot(sEnable,          &lateFbEnableController);
    patchSlot(sGetAperture,     &lateFbGetApertureRange);
    patchSlot(sGetVram,         &lateFbGetVRAMRange);
    patchSlot(sGetPixFmts,      &lateFbGetPixelFormats);
    patchSlot(sGetModeCnt,      &lateFbGetDisplayModeCount);
    patchSlot(sGetModes,        &lateFbGetDisplayModes);
    patchSlot(sGetModeInfo,     &lateFbGetInfoForMode);
    patchSlot(sGetPixForMode,   &lateFbGetPixelFmtsForMode);
    patchSlot(sGetPixInfo,      &lateFbGetPixelInfo);
    patchSlot(sGetCurMode,      &lateFbGetCurrentMode);
    patchSlot(sSetMode,         &lateFbSetDisplayMode);
    patchSlot(sGetStartMode,    &lateFbGetCurrentMode);
    patchSlot(sSetStartMode,    &lateFbSetDisplayMode);
    patchSlot(sGetTiming,       &lateFbGetTimingInfo);
    patchSlot(sGetConnCnt,      &lateFbGetConnectionCount);
    patchSlot(gSlotGetAttr,     &lateFbGetAttribute);
    patchSlot(gSlotSetAttr,     &lateFbSetAttribute);
    patchSlot(gSlotGetAttrConn, &lateFbGetAttrConn);
    patchSlot(gSlotSetAttrConn, &lateFbSetAttrConn);
    patchSlot(sHasDdc,          &lateFbHasDDCConnect);
    patchSlot(sGetDdc,          &lateFbGetDDCBlock);
    patchSlot(sGamma4,          &lateFbSetGamma4);
    patchSlot(sGamma5,          &lateFbSetGamma5);
    patchSlot(sRegIrq,          &lateFbRegisterIrq);
    patchSlot(sUnregIrq,        &lateFbUnregisterIrq);
    patchSlot(sSetIrqSt,        &lateFbSetIrqState);
    patchSlot(sGetVbl,          &lateFbGetVBLTime);

    gFbParentVt      = liveVt;
    gFbParentC2      = reinterpret_cast<ParentC2Fn>(static_cast<uintptr_t>(c2Addr));
    gFbParentD2      = reinterpret_cast<ParentD2Fn>(static_cast<uintptr_t>(d2Addr));
    gFbHandleEvent   = reinterpret_cast<HandleEventFn>(static_cast<uintptr_t>(heAddr));
    gPendingSlots    = nslots;

    // onKextLoad runs inside OSKext::saveLoadedKextPanicList with OSKext::sKextLock held
    // and OSMetaClass::loadLock free. If IOFramebuffer's metaclass already ran, register
    // immediately; otherwise let _OSRuntimeInitializeCPP's epilogue (same sKextLock!) do it.
    if (const OSMetaClass *liveFbMeta = lookupMetaClass("IOFramebuffer")) {
        registerMetaClassUnderKextLock(liveFbMeta);
        return isArmed();
    }
    if (!gCppHookInstalled) {
        SYSLOG("gapu", "[fb-latebind] _OSRuntimeInitializeCPP hook absent — failing closed");
        notifySettled(false);
        return false;
    }
    __atomic_store_n(&gDiagState, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&gPendingRegister, true, __ATOMIC_RELEASE);
    return true;
}

bool waitUntilReady(uint32_t timeoutMs) {
    if (!gWaitLock) {
        return false;
    }
    if (__atomic_load_n(&gArmed, __ATOMIC_ACQUIRE)) {
        return true;
    }
    uint64_t deadline = 0;
    clock_interval_to_deadline(timeoutMs, kMillisecondScale, &deadline);
    IOLockLock(gWaitLock);
    while (!gSettled) {
        if (IOLockSleepDeadline(gWaitLock, &gWaitEvent, deadline, THREAD_UNINT) == THREAD_TIMED_OUT) {
            break;
        }
    }
    const bool ok = __atomic_load_n(&gArmed, __ATOMIC_ACQUIRE);
    IOLockUnlock(gWaitLock);
    return ok;
}

bool isArmed() {
    return __atomic_load_n(&gArmed, __ATOMIC_ACQUIRE);
}

int getDiagState() {
    return __atomic_load_n(&gDiagState, __ATOMIC_ACQUIRE);
}

void deliverHwVbl(uint32_t /*headIndex*/, void *fbSelf) {
    if (!fbSelf) {
        return;
    }
    GapuLateFbExtra *ex = extraOf(fbSelf);
    if (!ex || !ex->vblSpinLock) {
        return;
    }

    IOFBInterruptProc proc   = nullptr;
    OSObject         *target = nullptr;
    void             *ref    = nullptr;

    uint64_t nowAbs = 0;
    clock_get_uptime(&nowAbs);

    IOSimpleLockLock(ex->vblSpinLock);
    ex->lastVblAbs = nowAbs;
    if (!ex->stopping && ex->vblSlot.registered && ex->vblSlot.enabled && ex->vblSlot.proc) {
        proc   = ex->vblSlot.proc;
        target = ex->vblSlot.target;
        ref    = ex->vblSlot.ref;
    }
    IOSimpleLockUnlock(ex->vblSpinLock);

    if (proc) {
        proc(target, ref);
    }
}

void deliverHwHpd(uint32_t headIndex, bool connected, void *fbSelf) {
    if (!fbSelf) {
        return;
    }
    GapuLateFbExtra *ex = extraOf(fbSelf);
    if (!ex || !ex->vblSpinLock) {
        return;
    }

    // Refresh IORegistry EDID property on reconnect outside spinlock before notifying WindowServer.
    if (connected && ex->head) {
        auto *svc = static_cast<IOService *>(fbSelf);
        if (OSData *edidData = OSData::withBytes(ex->head->edid, sizeof(ex->head->edid))) {
            svc->setProperty(kIODisplayEDIDKey, edidData);
            edidData->release();
        }
    }

    IOFBInterruptProc proc   = nullptr;
    OSObject         *target = nullptr;
    void             *ref    = nullptr;

    IOSimpleLockLock(ex->vblSpinLock);
    if (!ex->stopping && ex->connectSlot.registered && ex->connectSlot.enabled && ex->connectSlot.proc) {
        proc   = ex->connectSlot.proc;
        target = ex->connectSlot.target;
        ref    = ex->connectSlot.ref;
    }
    IOSimpleLockUnlock(ex->vblSpinLock);

    if (proc) {
        proc(target, ref);
    }

    SYSLOG("gapu", "[fb-latebind] head%u HPD %s delivered=%d",
           headIndex, connected ? "connect" : "disconnect", proc ? 1 : 0);
}

IOService *createFramebufferForHead(AMDGarnetAPUBootDisplayController *controller,
                                    uint32_t                           headIndex) {
    if (!controller || !isArmed() || !gFbLeafMeta) {
        return nullptr;
    }
    GapuDisplayHead *head = controller->getHead(headIndex);
    if (!head) {
        return nullptr;
    }

    OSObject *obj = gFbLeafMeta->alloc();
    if (!obj) {
        return nullptr;
    }
    auto *svc = static_cast<IOService *>(obj);
    if (!svc->init()) {
        svc->release();
        return nullptr;
    }

    GapuLateFbExtra *ex = extraOf(svc);
    ex->controller       = controller;
    ex->headIndex        = headIndex;
    ex->head             = head;
    ex->vblSlot.type     = kIOFBVBLInterruptType;
    ex->connectSlot.type = kIOFBConnectInterruptType;
    ex->wsaaState        = kIOWSAA_Unaccelerated;
    ex->powerState       = 1;
    ex->vblSpinLock      = IOSimpleLockAlloc();
    if (!ex->vblSpinLock) {
        svc->release();
        return nullptr;
    }
    ex->vblTimer = thread_call_allocate(&vblTimerCallback, svc);
    if (!ex->vblTimer) {
        IOSimpleLockFree(ex->vblSpinLock);
        ex->vblSpinLock = nullptr;
        svc->release();
        return nullptr;
    }

    char nameBuf[32];
    snprintf(nameBuf, sizeof(nameBuf), "AMDGarnetAPUFramebuffer@%u", headIndex);
    svc->setName(nameBuf);
    return svc;
}

} // namespace GapuFbLateBind
