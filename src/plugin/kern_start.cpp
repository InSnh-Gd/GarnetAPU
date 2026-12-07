// SPDX-License-Identifier: MIT
#include "display/dcn31.hpp"
#include "display/display_controller.hpp"
#include "display/fb_latebind.hpp"
#include "fw_store.hpp"
#include "gapu_contract.h"
#include "gapu_dcn.h"
#include "gapu_mem_policy.h"
#include "hw_ip/gc_golden.hpp"
#include "hw_ip/ih52_icm.hpp"
#include "hw_ip/ip_discovery.hpp"
#include "hw_ip/psp13.hpp"
#include "hw_ip/smu13.hpp"
#include "mem/shared_ram.hpp"
#include "mem/vtrim.hpp"
#include "mode_policy.hpp"
#include "pci_owner.hpp"
#include "power/power_mgr.hpp"
#include "probe/probe.hpp"
#include "umd/cs_patch.hpp"
#include "umd/igpu_identity.hpp"
#include "vbios_vfct.hpp"
#include "vcn/vcn3.hpp"
#include "vcn/vcn_userclient.hpp"

#include <Headers/kern_api.hpp>
#include <Headers/kern_patcher.hpp>
#include <Headers/kern_util.hpp>
#include <Headers/plugin_start.hpp>

static const char *bootargOff[]   = { GAPU_ARG_OFF };
static const char *bootargDebug[] = { "-gapudbg" };
static const char *bootargBeta[]  = { "-gapubeta" };

namespace {

static const char *kPathIOPCIFamily[] = {
    "/System/Library/Extensions/IOPCIFamily.kext/Contents/MacOS/IOPCIFamily"
};
static const char *kPathAcpiPlatform[] = {
    "/System/Library/Extensions/AppleACPIPlatform.kext/Contents/MacOS/AppleACPIPlatform"
};
static const char *kPathIOGraphics[] = {
    "/System/Library/Extensions/IOGraphicsFamily.kext/Contents/MacOS/IOGraphicsFamily"
};
static const char *kPathHWLibs[] = {
    "/System/Library/Extensions/AMDRadeonX6000HWServices.kext/Contents/PlugIns/AMDRadeonX6000HWLibs.kext/Contents/MacOS/AMDRadeonX6000HWLibs"
};
static const char *kPathHWServices[] = {
    "/System/Library/Extensions/AMDRadeonX6000HWServices.kext/Contents/MacOS/AMDRadeonX6000HWServices"
};
static const char *kPathX6000[] = {
    "/System/Library/Extensions/AMDRadeonX6000.kext/Contents/MacOS/AMDRadeonX6000"
};
static const char *kPathX6000Fb[] = {
    "/System/Library/Extensions/AMDRadeonX6000Framebuffer.kext/Contents/MacOS/AMDRadeonX6000Framebuffer"
};
static const char *kPathIOAccel2[] = {
    "/System/Library/Extensions/IOAcceleratorFamily2.kext/Contents/MacOS/IOAcceleratorFamily2"
};

enum TargetKextIdx : size_t {
    kIdxAcpi       = 0,
    kIdxPci        = 1,
    kIdxIOGraphics = 2,
    kIdxHWLibs     = 3,
    kIdxHWServices = 4,
    kIdxX6000      = 5,
    kIdxX6000Fb    = 6,
    kIdxIOAccel2   = 7,
    kIdxCount      = 8,
};

KernelPatcher::KextInfo gKexts[kIdxCount] = {
    { "com.apple.driver.AppleACPIPlatform",        kPathAcpiPlatform, 1, { true }, {}, KernelPatcher::KextInfo::Unloaded },
    { "com.apple.iokit.IOPCIFamily",               kPathIOPCIFamily,  1, { true }, {}, KernelPatcher::KextInfo::Unloaded },
    { "com.apple.iokit.IOGraphicsFamily",          kPathIOGraphics,   1, { true }, {}, KernelPatcher::KextInfo::Unloaded },
    { "com.apple.kext.AMDRadeonX6000HWLibs",       kPathHWLibs,       1, { true }, {}, KernelPatcher::KextInfo::Unloaded },
    { "com.apple.kext.AMDRadeonX6000HWServices",   kPathHWServices,   1, { true }, {}, KernelPatcher::KextInfo::Unloaded },
    { "com.apple.kext.AMDRadeonX6000",             kPathX6000,        1, { true }, {}, KernelPatcher::KextInfo::Unloaded },
    { "com.apple.kext.AMDRadeonX6000Framebuffer",  kPathX6000Fb,      1, { true }, {}, KernelPatcher::KextInfo::Unloaded },
    { "com.apple.iokit.IOAcceleratorFamily2",      kPathIOAccel2,     1, { true }, {}, KernelPatcher::KextInfo::Unloaded },
};

bool gPatched[kIdxCount] = {};
bool gProbeStarted       = false;

bool dcnUmaValidatorAdapter(GapuDeviceRecord *rec, uint64_t mcAddr, uint64_t sizeBytes) {
    if (!rec || gapu_is_tagged_sysmem_pa(mcAddr)) {
        return false;
    }
    uint64_t mcBase = 0;
    uint64_t realUmaBytes = 0;
    if (!GapuSharedRam::getUmaBounds(rec, &mcBase, &realUmaBytes)) {
        // Mechanism B is not bound yet (early boot before AMDRadeonX6000 initVRAMInfo or
        // -gapunogtt); GapuDcn31::validateLowerUma has already verified hardware UMA bounds.
        return true;
    }
    if (!GapuSharedRam::isLowerUmaAddress(rec->hwMemObj, mcAddr)) {
        return false;
    }
    return gapu_dcn_is_mc_addr_in_lower_uma(mcAddr, sizeBytes, mcBase, realUmaBytes);
}

void onProbeKextLoad(void * /*user*/, KernelPatcher &patcher, size_t index,
                     mach_vm_address_t /*address*/, size_t /*size*/) {
    if (index == gKexts[kIdxAcpi].loadIndex && !gPatched[kIdxAcpi]) {
        gPatched[kIdxAcpi] = true;
        // Strictly read-only symbol lookup (zero hooks, zero code patches).
        (void)GapuVbiosVfct::resolveAcpiSymbols(patcher, index);
        if (!gProbeStarted) {
            gProbeStarted = true;
            GapuProbe::start();
        }
    }
}

void onPatcherLoad(void * /*user*/, KernelPatcher &patcher) {
    (void)GapuFbLateBind::installKernelHooks(patcher);
    (void)GapuCsPatch::installKernelHooks(patcher);
}

void onKextLoad(void * /*user*/, KernelPatcher &patcher, size_t index,
                mach_vm_address_t address, size_t size) {
    (void)address;
    (void)size;

    if (index == gKexts[kIdxAcpi].loadIndex && !gPatched[kIdxAcpi]) {
        gPatched[kIdxAcpi] = true;
        if (GapuVbiosVfct::resolveAcpiSymbols(patcher, index)) {
            // If IOPCIFamily matched before AppleACPIPlatform, retry VFCT attachment now.
            if (GapuDeviceRecord *rec = GapuPciOwner::getPrimaryDevice()) {
                if (rec->propertiesPublished && !rec->coreFailed) {
                    (void)GapuVbiosVfct::attachToDevice(*rec);
                }
            }
        }
        return;
    }

    if (index == gKexts[kIdxPci].loadIndex && !gPatched[kIdxPci]) {
        gPatched[kIdxPci] = true;
        if (!GapuPciOwner::installPciHooks(patcher, index)) {
            GapuFbLateBind::signalUnavailable();
            SYSLOG("gapu", "CORE IOPCIFamily hook failed — GarnetAPU disarmed fail-closed");
        } else {
            // Start IOPCIDevice observer now that extendedConfigRead{8,16,32} trampolines are live.
            GapuPciOwner::startDeviceObserver();
        }
        return;
    }

    if (GapuPciOwner::isGlobalCoreFailed()) {
        return;
    }

    // Re-check NVRAM boot watchdog once IODTNVRAM comes up, BEFORE installing Apple GPU/FB hooks.
    if (GapuModePolicy::checkAndAdvanceWatchdogOnStart()) {
        GapuPciOwner::setGlobalCoreFailed();
        GapuFbLateBind::signalUnavailable();
        GapuModePolicy::signalHWLibsReady(false);
        SYSLOG("gapu", "Boot watchdog parked before GPU kext hooks — disarmed fail-closed");
        return;
    }

    if (index == gKexts[kIdxIOGraphics].loadIndex && !gPatched[kIdxIOGraphics]) {
        gPatched[kIdxIOGraphics] = true;
        if (GapuModePolicy::config().noBootKcFb) {
            GapuFbLateBind::signalUnavailable();
        } else {
            (void)GapuFbLateBind::onIOGraphicsLoaded(patcher, index);
        }
        return;
    }

    if (index == gKexts[kIdxHWLibs].loadIndex && !gPatched[kIdxHWLibs]) {
        gPatched[kIdxHWLibs] = true;
        bool ok = GapuIpDiscovery::installHWLibsHooks(patcher, index) &&
                  GapuSmu13::installHWLibsHooks(patcher, index) &&
                  GapuPsp13::installHWLibsHooks(patcher, index) &&
                  GapuGcGolden::installHWLibsHooks(patcher, index);
        if (ok) {
            (void)GapuVcn3::installHWLibsHooks(patcher, index);
            IOLog("GarnetAPU: hooked AMDRadeonX6000HWLibs\n");
        } else {
            GapuPciOwner::setGlobalCoreFailed();
            GapuFbLateBind::signalUnavailable();
            IOLog("GarnetAPU: CORE AMDRadeonX6000HWLibs hook failed — disarming fail-closed\n");
            SYSLOG("gapu", "CORE AMDRadeonX6000HWLibs hook failed — disarming fail-closed");
        }
        GapuModePolicy::signalHWLibsReady(ok);
        return;
    }

    if (index == gKexts[kIdxHWServices].loadIndex && !gPatched[kIdxHWServices]) {
        gPatched[kIdxHWServices] = true;
        if (!GapuIpDiscovery::installHWServicesHooks(patcher, index)) {
            GapuPciOwner::setGlobalCoreFailed();
            GapuFbLateBind::signalUnavailable();
            IOLog("GarnetAPU: CORE AMDRadeonX6000HWServices hook failed — disarming fail-closed\n");
            SYSLOG("gapu", "CORE AMDRadeonX6000HWServices hook failed — disarming fail-closed");
        } else {
            IOLog("GarnetAPU: hooked AMDRadeonX6000HWServices\n");
        }
        return;
    }

    if (index == gKexts[kIdxX6000Fb].loadIndex && !gPatched[kIdxX6000Fb]) {
        gPatched[kIdxX6000Fb] = true;
        if (!GapuIpDiscovery::installAppleFramebufferDeclineHooks(patcher, index)) {
            GapuPciOwner::setGlobalCoreFailed();
            GapuFbLateBind::signalUnavailable();
            IOLog("GarnetAPU: CORE AMDRadeonX6000Framebuffer decline hook failed — disarming fail-closed\n");
            SYSLOG("gapu", "CORE AMDRadeonX6000Framebuffer decline hook failed — disarming fail-closed");
        } else {
            IOLog("GarnetAPU: hooked AMDRadeonX6000Framebuffer decline\n");
        }
        return;
    }

    if (index == gKexts[kIdxX6000].loadIndex && !gPatched[kIdxX6000]) {
        gPatched[kIdxX6000] = true;
        if (!GapuIgpuIdentity::installX6000Hooks(patcher, index)) {
            GapuPciOwner::setGlobalCoreFailed();
            GapuFbLateBind::signalUnavailable();
            IOLog("GarnetAPU: CORE AMDRadeonX6000 hook failed — disarming fail-closed\n");
            SYSLOG("gapu", "CORE AMDRadeonX6000 hook failed — disarming fail-closed");
            return;
        }
        (void)GapuGcGolden::installX6000Hooks(patcher, index);
        (void)GapuSharedRam::installX6000Hooks(patcher, index);
        (void)GapuVcn3::installX6000Hooks(patcher, index);
        (void)GapuPowerMgr::installX6000Hooks(patcher, index);
        IOLog("GarnetAPU: hooked AMDRadeonX6000\n");
        return;
    }

    if (index == gKexts[kIdxIOAccel2].loadIndex && !gPatched[kIdxIOAccel2]) {
        gPatched[kIdxIOAccel2] = true;
        (void)GapuVtrim::resolveAccelFamilySymbols(patcher, index);
        (void)GapuCsPatch::installIOAccel2Hooks(patcher, index);
    }
}

} // namespace

static void gapuPluginStart() {
    // Phase 0 strictly read-only probe path: zero PCI spoofing, zero Apple hooks, zero MMIO/NVRAM writes.
    if (checkKernelArgument(GAPU_ARG_PROBE)) {
        SYSLOG("gapu", "starting in Phase 0 strictly read-only probe mode (%s)", GAPU_ARG_PROBE);
        lilu.onKextLoadForce(&gKexts[kIdxAcpi], 1, onProbeKextLoad);
        return;
    }

    if (!GapuModePolicy::init() || !GapuPciOwner::init() || !GapuIpDiscovery::init() ||
        !GapuIh52Icm::init() || !GapuPowerMgr::init() || !GapuSmu13::init() ||
        !GapuSharedRam::init() || !GapuVtrim::init() || !GapuVcn3::init() ||
        !GapuFbLateBind::init()) {
        SYSLOG("gapu", "failed to initialize core locks/state — aborting fail-closed");
        return;
    }

    if (GapuModePolicy::config().recoveryOrInstaller) {
        GapuFbLateBind::signalUnavailable();
        SYSLOG("gapu", "Recovery/Installer/Safe boot detected — remaining inert");
        return;
    }

    if (GapuModePolicy::checkAndAdvanceWatchdogOnStart()) {
        GapuFbLateBind::signalUnavailable();
        SYSLOG("gapu", "Boot watchdog parked — remaining inert fail-closed");
        return;
    }

    if (GapuModePolicy::config().noBootKcFb) {
        GapuFbLateBind::signalUnavailable();
    }

    // Wire cross-module callbacks before any target kext attaches.
    GapuDcn31::setVblRegistrar(GapuIh52Icm::registerVblListener,
                               GapuIh52Icm::unregisterVblListener);
    GapuDcn31::setUmaValidator(dcnUmaValidatorAdapter);
    AMDGarnetAPUBootDisplayController::registerUserClientFactory(
        AMDGarnetAPUVcnUserClient::createUserClient);

    GapuIgpuIdentity::registerSysctls();

    lilu.onPatcherLoadForce(onPatcherLoad);
    lilu.onKextLoadForce(gKexts, kIdxCount, onKextLoad);

    SYSLOG("gapu",
           "Full-SIP BootKC armed (embed_fw=%d req_mode=%d psp=%s gfxoff=%s bootkc_fb=%d ih=%d pm=%d mediaext=%d dcc=%d dcnadv=%d no_vcn=%d no_gtt=%d)",
           GapuFwStore::isEmbeddedBuild() ? 1 : 0,
           static_cast<int>(GapuModePolicy::config().reqMode),
           GapuModePolicy::config().pspAppleFallback ? "apple" : "mit",
           GapuModePolicy::config().noGfxOff ? "clamp" : "allow",
           GapuModePolicy::config().noBootKcFb ? 0 : 1,
           GapuModePolicy::config().noIh ? 0 : 1,
           GapuModePolicy::config().noPm ? 0 : 1,
           GapuModePolicy::config().noMediaExt ? 0 : 1,
           GapuModePolicy::config().dccEnabled ? 1 : 0,
           GapuModePolicy::config().dcnAdvEnabled ? 1 : 0,
           GapuModePolicy::config().noVcn ? 1 : 0,
           GapuModePolicy::config().noGtt ? 1 : 0);
}

PluginConfiguration ADDPR(config) {
    xStringify(PRODUCT_NAME),
    parseModuleVersion(xStringify(MODULE_VERSION)),
    LiluAPI::AllowNormal,
    bootargOff,
    arrsize(bootargOff),
    bootargDebug,
    arrsize(bootargDebug),
    bootargBeta,
    arrsize(bootargBeta),
    KernelVersion::Sequoia,
    KernelVersion::Tahoe,
    gapuPluginStart,
};
