// SPDX-License-Identifier: MIT
#include "display/display_controller.hpp"
#include "display/dcn31.hpp"
#include "display/dcn31_adv.hpp"
#include "display/fb_latebind.hpp"
#include "hw_ip/ih52_icm.hpp"

#include "gapu_contract.h"
#include "gapu_mem_policy.h"
#include "mode_policy.hpp"
#include "pci_owner.hpp"

#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/IOPMpowerState.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <string.h>

#define super IOService
OSDefineMetaClassAndStructors(AMDGarnetAPUBootDisplayController, IOService);

namespace {

constexpr uint32_t kLateBindWaitMs = 15000u;

enum GapuDisplayPowerOrdinal : unsigned long {
    kGapuDisplayPowerOff = 0ul,
    kGapuDisplayPowerOn  = 1ul,
    kGapuDisplayPowerCnt = 2ul,
};

IOPMPowerState gDisplayPowerStates[kGapuDisplayPowerCnt] = {
    { kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { kIOPMPowerStateVersion1, kIOPMDeviceUsable | kIOPMPowerOn, kIOPMPowerOn, kIOPMPowerOn,
      0, 0, 0, 0, 0, 0, 0, 0 },
};

AMDGarnetAPUBootDisplayController::UserClientFactoryFn gUserClientFactory = nullptr;

bool readModeString(IOService *provider, char *outBuf, size_t outCap) {
    if (!provider || !outBuf || outCap < 2) {
        return false;
    }
    OSObject *obj = provider->copyProperty(GAPU_PROP_MODE);
    if (!obj) {
        return false;
    }
    OSString *str = OSDynamicCast(OSString, obj);
    bool ok = false;
    if (str && str->getCStringNoCopy()) {
        snprintf(outBuf, outCap, "%s", str->getCStringNoCopy());
        ok = true;
    }
    obj->release();
    return ok;
}

} // namespace

void AMDGarnetAPUBootDisplayController::registerUserClientFactory(UserClientFactoryFn fn) {
    __atomic_store_n(&gUserClientFactory, fn, __ATOMIC_RELEASE);
}

IOService *AMDGarnetAPUBootDisplayController::probe(IOService *provider, SInt32 *score) {
    if (GapuModePolicy::config().noBootKcFb || GapuModePolicy::config().bootArgOff ||
        GapuModePolicy::config().recoveryOrInstaller) {
        return nullptr;
    }

    IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) {
        return nullptr;
    }

    OSObject *ownerObj = pci->copyProperty(GAPU_PROP_OWNER);
    const bool owned = (ownerObj == kOSBooleanTrue);
    if (ownerObj) {
        ownerObj->release();
    }
    if (!owned) {
        return nullptr;
    }

    char mode[16] {};
    if (!readModeString(pci, mode, sizeof(mode))) {
        return nullptr;
    }
    if (strcmp(mode, GAPU_MODE_STR_HEADLESS) != 0 &&
        strcmp(mode, GAPU_MODE_STR_VFB) != 0 &&
        strcmp(mode, GAPU_MODE_STR_DISPLAY) != 0) {
        return nullptr;
    }

    if (score) {
        *score = 31000;
    }
    return this;
}

void AMDGarnetAPUBootDisplayController::initPowerManagement(IOService *provider) {
    if (pmRegistered_ || checkKernelArgument("-gapunopm") || !provider) {
        return;
    }
    PMinit();
    provider->joinPMtree(this);
    if (registerPowerDriver(this, gDisplayPowerStates, kGapuDisplayPowerCnt) == kIOReturnSuccess) {
        pmRegistered_  = true;
        curPowerState_ = kGapuDisplayPowerOn;
    } else {
        PMstop();
    }
}

void AMDGarnetAPUBootDisplayController::initVirtualHeadFallback(uint64_t fbOffset, uint32_t fbSize) {
    memset(heads_, 0, sizeof(heads_));
    physicalMode_ = false;
    headCount_    = 1u;

    size_t modeCount = 0;
    const gapu_vfb_mode_t *modes = gapu_vfb_get_modes(&modeCount);
    const gapu_vfb_mode_t *defMode = (modes && modeCount > 0) ? &modes[0] : nullptr;

    GapuDisplayHead &h = heads_[0];
    h.headIndex      = 0u;
    h.active         = true;
    h.online         = true;
    h.virtualHead    = true;
    h.currentModeId  = defMode ? defMode->id : 1u;
    h.currentDepth   = 0;
    h.width          = defMode ? defMode->width : 1920u;
    h.height         = defMode ? defMode->height : 1080u;
    h.refreshHz      = defMode ? defMode->refresh_hz : 60u;
    h.fbOffset       = fbOffset;
    h.fbSize         = fbSize;
    h.edidBlockCount = 1u;
    h.portType       = kGapuPortVirtual;
    h.linkRateCode   = 0x14u;
    h.laneCount      = 4u;
    h.bpc            = 8u;
    h.imageWidthMm   = 600u;
    h.imageHeightMm  = 340u;
    gapu_edid_build_vfb(h.edid, 0u);
}

bool AMDGarnetAPUBootDisplayController::start(IOService *provider) {
    memset(modelName_, 0, sizeof(modelName_));
    memset(modeStr_, 0, sizeof(modeStr_));
    memset(heads_, 0, sizeof(heads_));
    memset(framebuffers_, 0, sizeof(framebuffers_));
    physicalMode_  = false;
    pmRegistered_  = false;
    curPowerState_ = kGapuDisplayPowerOn;

    if (!super::start(provider)) {
        return false;
    }

    pciDevice_ = OSDynamicCast(IOPCIDevice, provider);
    if (!pciDevice_) {
        return false;
    }
    devRec_ = GapuPciOwner::findByPci(pciDevice_);

    if (!readModeString(pciDevice_, modeStr_, sizeof(modeStr_))) {
        snprintf(modeStr_, sizeof(modeStr_), "%s", GAPU_MODE_STR_VFB);
    }

    if (OSObject *devObj = pciDevice_->copyProperty(GAPU_PROP_REAL_DEV_ID)) {
        if (OSNumber *n = OSDynamicCast(OSNumber, devObj)) {
            realDeviceId_ = n->unsigned32BitValue();
        }
        devObj->release();
    }

    // Mode 1 (headless): register immediately as the IOMatchCategory=IOFramebuffer peer
    // required by AMDRadeonX6000_AMDGraphicsAccelerator::initLinkToPeer(), with 0 heads.
    if (strcmp(modeStr_, GAPU_MODE_STR_HEADLESS) == 0) {
        headCount_ = 0u;
        agdc_.init(heads_, 0u, realDeviceId_);
        setProperty(GAPU_PROP_MODE, modeStr_);
        setProperty("GarnetAPUHeads", headCount_, 32);
        setProperty("GarnetAPUBootKCLateBind", kOSBooleanTrue);
        initPowerManagement(provider);
        registerService();
        IOLog("GarnetAPU: BootDisplayController started mode=headless heads=0\n");
        SYSLOG("gapu", "[bootkc-fb] started Full-SIP headless peer (0 display heads)");
        return true;
    }

    // Wait for SysKC IOGraphicsFamily late-binding to finish registering AMDGarnetAPUFramebuffer.
    if (!GapuFbLateBind::waitUntilReady(kLateBindWaitMs)) {
        SYSLOG("gapu", "[bootkc-fb] IOGraphicsFamily late-bind not ready within %ums — declining",
               kLateBindWaitMs);
        return false;
    }

    snprintf(modelName_, sizeof(modelName_), "%s", GAPU_MODEL_DEFAULT);
    if (OSObject *modelObj = pciDevice_->copyProperty("model")) {
        if (OSData *d = OSDynamicCast(OSData, modelObj)) {
            if (d->getBytesNoCopy() && d->getLength() > 0) {
                size_t n = d->getLength() < sizeof(modelName_) - 1 ? d->getLength() : sizeof(modelName_) - 1;
                memcpy(modelName_, d->getBytesNoCopy(), n);
                modelName_[n] = '\0';
            }
        } else if (OSString *s = OSDynamicCast(OSString, modelObj)) {
            if (s->getCStringNoCopy()) {
                snprintf(modelName_, sizeof(modelName_), "%s", s->getCStringNoCopy());
            }
        }
        modelObj->release();
    }

    bar0Mem_ = pciDevice_->getDeviceMemoryWithIndex(0);
    if (bar0Mem_) {
        bar0Mem_->retain();
    }

    uint64_t bar0Len = bar0Mem_ ? static_cast<uint64_t>(bar0Mem_->getLength()) : (512ULL * 1024ULL * 1024ULL);
    vramTotalMB_ = static_cast<uint32_t>(bar0Len >> 20);
    if (vramTotalMB_ == 0u) {
        vramTotalMB_ = 512u;
    }

    gapu_mem_plan_t memPlan {};
    gapu_plan_shared_ram(bar0Len, 0u, true, &memPlan);
    uint64_t fbOffset = memPlan.fb_offset_bytes ? memPlan.fb_offset_bytes : GAPU_FB_OFFSET_ALIGN_BYTES;
    uint32_t fbSize   = memPlan.fb_size_bytes ? memPlan.fb_size_bytes : (4u * 1024u * 1024u);
    if (bar0Len <= fbOffset + fbSize) {
        if (bar0Len > fbOffset) {
            uint64_t avail = (bar0Len - fbOffset) & ~static_cast<uint64_t>(GAPU_FB_OFFSET_ALIGN_BYTES - 1u);
            fbSize = avail > 0 ? static_cast<uint32_t>(avail) : (4u * 1024u * 1024u);
        } else {
            fbOffset = 0u;
            fbSize = static_cast<uint32_t>(bar0Len < (4u * 1024u * 1024u) ? bar0Len : (4u * 1024u * 1024u));
        }
    }

    const bool reqDisplay = (strcmp(modeStr_, GAPU_MODE_STR_DISPLAY) == 0);
    if (reqDisplay && devRec_ != nullptr) {
        uint32_t physCount = 0u;
        if (GapuDcn31::probeHeads(*devRec_, heads_, &physCount) && physCount > 0u) {
            physicalMode_ = true;
            headCount_    = physCount > GAPU_DCN_MAX_HEADS ? GAPU_DCN_MAX_HEADS : physCount;
            // Carve per-head lower-UMA scanout aperture ranges inside BAR0.
            const uint32_t perHeadSz = (headCount_ > 1u && bar0Len <= fbOffset + static_cast<uint64_t>(fbSize) * headCount_)
                ? ((fbSize / headCount_) & ~(GAPU_FB_OFFSET_ALIGN_BYTES - 1u))
                : fbSize;
            const uint32_t effectiveSz = perHeadSz ? perHeadSz : fbSize;
            for (uint32_t i = 0u; i < headCount_; ++i) {
                heads_[i].fbOffset = fbOffset + static_cast<uint64_t>(i) * effectiveSz;
                heads_[i].fbSize   = effectiveSz;
            }
        } else {
            // S4 fail-closed: 0 active physical DCN sinks -> drop cleanly to Mode 2 vfb.
            SYSLOG("gapu", "[bootkc-fb] Mode 3 display found 0 active physical heads — failing closed to Mode 2 vfb");
            snprintf(modeStr_, sizeof(modeStr_), "%s", GAPU_MODE_STR_VFB);
            initVirtualHeadFallback(fbOffset, fbSize);
        }
    } else {
        if (reqDisplay) {
            SYSLOG("gapu", "[bootkc-fb] Mode 3 display missing owned GapuDeviceRecord — failing closed to Mode 2 vfb");
            snprintf(modeStr_, sizeof(modeStr_), "%s", GAPU_MODE_STR_VFB);
        }
        initVirtualHeadFallback(fbOffset, fbSize);
    }

    agdc_.init(heads_, headCount_, realDeviceId_);
    setProperty(GAPU_PROP_MODE, modeStr_);
    setProperty("GarnetAPUHeads", headCount_, 32);
    setProperty("GarnetAPUBootKCLateBind", kOSBooleanTrue);
    setProperty("GarnetAPUPhysicalDisplay", physicalMode_ ? kOSBooleanTrue : kOSBooleanFalse);
    if (physicalMode_) {
        setProperty("GarnetAPUDcnAdv", GapuDcn31Adv::isEnabled() ? kOSBooleanTrue : kOSBooleanFalse);
    }

    uint32_t startedHeads = 0u;
    for (uint32_t i = 0u; i < headCount_; ++i) {
        IOService *fb = GapuFbLateBind::createFramebufferForHead(this, i);
        if (!fb) {
            continue;
        }
        if (!fb->attach(this)) {
            fb->release();
            continue;
        }
        if (!fb->start(this)) {
            fb->detach(this);
            fb->release();
            continue;
        }
        fb->registerService();
        framebuffers_[i] = fb;
        startedHeads++;
    }

    if (startedHeads == 0u) {
        if (physicalMode_ && devRec_) {
            GapuDcn31::shutdownForDevice(*devRec_);
            physicalMode_ = false;
        }
        // Fail closed to headless peer if framebuffer head bring-up failed so AMDRadeonX6000 is unblocked.
        SYSLOG("gapu", "[bootkc-fb] 0 framebuffer heads started — failing closed to headless peer");
        headCount_ = 0u;
        snprintf(modeStr_, sizeof(modeStr_), "%s", GAPU_MODE_STR_HEADLESS);
        agdc_.init(heads_, 0u, realDeviceId_);
        setProperty(GAPU_PROP_MODE, modeStr_);
        setProperty("GarnetAPUHeads", headCount_, 32);
        setProperty("GarnetAPUPhysicalDisplay", kOSBooleanFalse);
    } else if (physicalMode_ && devRec_ != nullptr) {
        // Wire IH 5.2 HPD hotplug strictly for boot-probed physical heads (0..headCount_-1).
        GapuDcn31::setHpdRegistrar(GapuIh52Icm::registerHpdListener,
                                   GapuIh52Icm::unregisterHpdListener);
        for (uint32_t i = 0u; i < headCount_; ++i) {
            if (framebuffers_[i] != nullptr) {
                GapuDcn31::setFbHpdSink(i, &heads_[i], &GapuFbLateBind::deliverHwHpd, framebuffers_[i]);
                (void)GapuDcn31::enableHwHpd(*devRec_, i, true);
            }
        }
    }

    initPowerManagement(provider);
    registerService();
    SYSLOG("gapu", "[bootkc-fb] started Full-SIP mode=%s phys=%d heads=%u bar0=%uMB fbOffset=0x%llx fbSize=0x%x pm=%d",
           modeStr_, physicalMode_ ? 1 : 0, startedHeads, vramTotalMB_,
           static_cast<unsigned long long>(fbOffset), fbSize, pmRegistered_ ? 1 : 0);
    return true;
}

void AMDGarnetAPUBootDisplayController::stop(IOService *provider) {
    if (pmRegistered_) {
        PMstop();
        pmRegistered_ = false;
    }
    if (physicalMode_ && devRec_) {
        for (uint32_t i = 0u; i < kGapuMaxDisplayHeads; ++i) {
            (void)GapuDcn31::enableHwHpd(*devRec_, i, false);
            GapuDcn31::setFbHpdSink(i, nullptr, nullptr, nullptr);
        }
    }
    for (uint32_t i = 0u; i < kGapuMaxDisplayHeads; ++i) {
        if (framebuffers_[i]) {
            framebuffers_[i]->terminate(kIOServiceRequired);
            framebuffers_[i]->detach(this);
            framebuffers_[i]->release();
            framebuffers_[i] = nullptr;
        }
    }
    if (physicalMode_ && devRec_) {
        GapuDcn31::shutdownForDevice(*devRec_);
        physicalMode_ = false;
    }
    if (bar0Mem_) {
        bar0Mem_->release();
        bar0Mem_ = nullptr;
    }
    devRec_    = nullptr;
    pciDevice_ = nullptr;
    super::stop(provider);
}

void AMDGarnetAPUBootDisplayController::free() {
    if (physicalMode_ && devRec_) {
        GapuDcn31::shutdownForDevice(*devRec_);
        physicalMode_ = false;
        devRec_       = nullptr;
    }
    if (bar0Mem_) {
        bar0Mem_->release();
        bar0Mem_ = nullptr;
    }
    super::free();
}

IOReturn AMDGarnetAPUBootDisplayController::setPowerState(unsigned long powerStateOrdinal,
                                                          IOService * /*whatDevice*/) {
    if (powerStateOrdinal >= kGapuDisplayPowerCnt) {
        return kIOPMNoSuchState;
    }
    if (powerStateOrdinal == curPowerState_) {
        return kIOPMAckImplied;
    }

    // S12: strictly scoped to Mode 3 display OTG/HUBP/PWM save/restore; NEVER touches IH 5.2!
    if (physicalMode_ && devRec_) {
        if (powerStateOrdinal == kGapuDisplayPowerOff) {
            GapuDcn31::saveDisplayState(*devRec_);
            SYSLOG("gapu", "[bootkc-pm] saved Mode 3 DCN OTG/HUBP state for display sleep");
        } else {
            GapuDcn31::restoreDisplayState(*devRec_);
            SYSLOG("gapu", "[bootkc-pm] restored Mode 3 DCN OTG/HUBP state on display wake");
        }
    }

    curPowerState_ = powerStateOrdinal;
    return kIOPMAckImplied;
}

IOReturn AMDGarnetAPUBootDisplayController::newUserClient(task_t        owningTask,
                                                          void         *securityID,
                                                          UInt32        type,
                                                          OSDictionary *properties,
                                                          IOUserClient **handler) {
    auto factory = __atomic_load_n(&gUserClientFactory, __ATOMIC_ACQUIRE);
    if (factory != nullptr) {
        IOReturn rc = factory(this, owningTask, securityID, type, properties, handler);
        if (rc != kIOReturnUnsupported) {
            return rc;
        }
    }
    return super::newUserClient(owningTask, securityID, type, properties, handler);
}

GapuDisplayHead *AMDGarnetAPUBootDisplayController::getHead(uint32_t headIndex) {
    if (headIndex >= headCount_) {
        return nullptr;
    }
    return &heads_[headIndex];
}

IOReturn AMDGarnetAPUBootDisplayController::callPlatformFunction(const OSSymbol *functionName,
                                                                  bool            waitForFunction,
                                                                  void           *param1,
                                                                  void           *param2,
                                                                  void           *param3,
                                                                  void           *param4) {
    if (functionName && functionName->isEqualTo("SpecialAMDKey")) {
        if (!param1) {
            return kIOReturnBadArgument;
        }
        // Verified Tahoe 25G332 AMDRadeonX6000_AMDGraphicsAccelerator peer contract:
        // req 0 = start handshake, 11 = stop teardown, 12/13 = wrangler reg, 23 = reset notify, 26 = scanout DCC.
        const uint32_t reqType = *reinterpret_cast<const uint32_t *>(param1);
        switch (reqType) {
        case 0u:
        case 11u:
        case 12u:
        case 13u:
        case 23u:
            return kIOReturnSuccess;
        case 26u:
            if (param3) {
                *(static_cast<uint8_t *>(param3) + 4) = 0u;
            }
            return kIOReturnSuccess;
        default:
            return kIOReturnUnsupported;
        }
    }
    if (functionName && functionName->isEqualTo("AGDCVendorDoDeviceAttribute")) {
        uint32_t selector = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(param1));
        const void *inBuf = param2;
        void *outBuf      = param3;
        size_t *ioLens    = reinterpret_cast<size_t *>(param4);
        size_t inLen      = ioLens ? ioLens[0] : 0;
        size_t outLen     = ioLens ? ioLens[1] : 0;
        IOReturn rc = agdc_.handleDeviceAttribute(selector, inBuf, inLen, outBuf,
                                                  ioLens ? &outLen : nullptr);
        if (ioLens) {
            ioLens[1] = outLen;
        }
        return rc;
    }
    return super::callPlatformFunction(functionName, waitForFunction, param1, param2, param3, param4);
}
