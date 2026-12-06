/* SPDX-License-Identifier: MIT */
#include "display_controller.hpp"
#include "framebuffer.hpp"

#include <IOKit/IOLib.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <string.h>

#include "gapu_contract.h"

#define super IOService
OSDefineMetaClassAndStructors(AMDGarnetAPUDisplayController, IOService);

namespace {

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

} /* namespace */

IOService *AMDGarnetAPUDisplayController::probe(IOService *provider, SInt32 *score) {
    IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) {
        return nullptr;
    }

    OSObject *ownerObj = pci->copyProperty(GAPU_PROP_OWNER);
    bool owned = (ownerObj == kOSBooleanTrue);
    if (ownerObj) {
        ownerObj->release();
    }
    if (!owned) {
        return nullptr;
    }

    char mode[16];
    mode[0] = '\0';
    if (!readModeString(pci, mode, sizeof(mode))) {
        /* Default Mode 1 is headless — never attach a framebuffer. */
        return nullptr;
    }

    if (strcmp(mode, GAPU_MODE_STR_VFB) != 0 && strcmp(mode, GAPU_MODE_STR_DISPLAY) != 0) {
        IOLog("GarnetAPUFB: mode=%s — declining IOFramebuffer attachment (pure headless)\n", mode);
        return nullptr;
    }

    if (score) {
        *score = 30000;
    }
    return this;
}

bool AMDGarnetAPUDisplayController::start(IOService *provider) {
    memset(modelName_, 0, sizeof(modelName_));
    memset(modeStr_, 0, sizeof(modeStr_));
    memset(heads_, 0, sizeof(heads_));
    memset(framebuffers_, 0, sizeof(framebuffers_));

    if (!super::start(provider)) {
        return false;
    }

    pciDevice_ = OSDynamicCast(IOPCIDevice, provider);
    if (!pciDevice_) {
        return false;
    }

    if (!readModeString(pciDevice_, modeStr_, sizeof(modeStr_))) {
        snprintf(modeStr_, sizeof(modeStr_), "%s", GAPU_MODE_STR_VFB);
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

    if (OSObject *devObj = pciDevice_->copyProperty(GAPU_PROP_REAL_DEV_ID)) {
        if (OSNumber *n = OSDynamicCast(OSNumber, devObj)) {
            realDeviceId_ = n->unsigned32BitValue();
        }
        devObj->release();
    }

    bar0Mem_ = pciDevice_->getDeviceMemoryWithIndex(0);
    if (bar0Mem_) {
        bar0Mem_->retain();
    }

    uint64_t bar0Len = bar0Mem_ ? static_cast<uint64_t>(bar0Mem_->getLength()) : (512ULL * 1024ULL * 1024ULL);
    vramTotalMB_ = static_cast<uint32_t>(bar0Len >> 20);
    if (vramTotalMB_ == 0) {
        vramTotalMB_ = 512u;
    }

    /* Non-zero scanout slice inside lower CPU-visible UMA floor (2 MiB aligned). */
    uint64_t fbOffset = GAPU_FB_OFFSET_ALIGN_BYTES;
    uint32_t fbSize   = 32u * 1024u * 1024u;
    if (bar0Len <= fbOffset + fbSize) {
        fbOffset = GAPU_FB_OFFSET_ALIGN_BYTES;
        if (bar0Len > fbOffset) {
            uint64_t avail = (bar0Len - fbOffset) & ~(uint64_t)(GAPU_FB_OFFSET_ALIGN_BYTES - 1u);
            fbSize = avail > 0 ? static_cast<uint32_t>(avail) : (4u * 1024u * 1024u);
        } else {
            fbSize = 4u * 1024u * 1024u;
        }
    }

    /* Phase 1A Mode 2 exposes 1 virtual head; multi-head array is ready for Phase 1B. */
    headCount_ = 1u;
    size_t modeCount = 0;
    const gapu_vfb_mode_t *modes = gapu_vfb_get_modes(&modeCount);
    const gapu_vfb_mode_t *defMode = (modes && modeCount > 0) ? &modes[0] : nullptr;

    for (uint32_t i = 0; i < headCount_; ++i) {
        GapuDisplayHead &h = heads_[i];
        h.headIndex     = i;
        h.active        = true;
        h.online        = true;
        h.virtualHead   = (strcmp(modeStr_, GAPU_MODE_STR_VFB) == 0);
        h.currentModeId = defMode ? defMode->id : 1u;
        h.currentDepth  = 0;
        h.width         = defMode ? defMode->width : 1920u;
        h.height        = defMode ? defMode->height : 1080u;
        h.refreshHz     = defMode ? defMode->refresh_hz : 60u;
        h.fbOffset      = fbOffset + static_cast<uint64_t>(i) * fbSize;
        h.fbSize        = fbSize;
        gapu_edid_build_vfb(h.edid, static_cast<uint8_t>(i));
    }

    agdc_.init(heads_, headCount_, realDeviceId_);

    setProperty(GAPU_PROP_MODE, modeStr_);
    setProperty("GarnetAPUHeads", headCount_, 32);

    /* Attach AMDGarnetAPUFramebuffer[0..N] directly as 1-hop clients/children. */
    uint32_t startedHeads = 0;
    for (uint32_t i = 0; i < headCount_; ++i) {
        AMDGarnetAPUFramebuffer *fb = OSTypeAlloc(AMDGarnetAPUFramebuffer);
        if (!fb) {
            continue;
        }
        if (!fb->initWithController(this, i)) {
            fb->release();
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

    if (startedHeads == 0) {
        IOLog("GarnetAPUFB: failed to start any framebuffer head\n");
        stop(provider);
        return false;
    }

    registerService();
    IOLog("GarnetAPUFB: started mode=%s heads=%u bar0=%uMB fbOffset=0x%llx fbSize=0x%x\n",
          modeStr_, startedHeads, vramTotalMB_,
          static_cast<unsigned long long>(fbOffset), fbSize);
    return true;
}

void AMDGarnetAPUDisplayController::stop(IOService *provider) {
    for (uint32_t i = 0; i < kGapuMaxDisplayHeads; ++i) {
        if (framebuffers_[i]) {
            framebuffers_[i]->terminate(kIOServiceRequired);
            framebuffers_[i]->detach(this);
            framebuffers_[i]->release();
            framebuffers_[i] = nullptr;
        }
    }
    if (bar0Mem_) {
        bar0Mem_->release();
        bar0Mem_ = nullptr;
    }
    pciDevice_ = nullptr;
    super::stop(provider);
}

void AMDGarnetAPUDisplayController::free() {
    if (bar0Mem_) {
        bar0Mem_->release();
        bar0Mem_ = nullptr;
    }
    super::free();
}

GapuDisplayHead *AMDGarnetAPUDisplayController::getHead(uint32_t headIndex) {
    if (headIndex >= headCount_) {
        return nullptr;
    }
    return &heads_[headIndex];
}

IOReturn AMDGarnetAPUDisplayController::callPlatformFunction(const OSSymbol *functionName,
                                                             bool            waitForFunction,
                                                             void           *param1,
                                                             void           *param2,
                                                             void           *param3,
                                                             void           *param4) {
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
