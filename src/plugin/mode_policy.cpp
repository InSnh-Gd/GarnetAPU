// SPDX-License-Identifier: MIT
#include "mode_policy.hpp"

#include "gapu_contract.h"

#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <libkern/c++/OSSymbol.h>
#include <string.h>

namespace {

constexpr uint32_t kRegDcnOtg0Control = 0x1B41u;
constexpr uint32_t kRegDcnOtg1Control = 0x1BC1u;

GapuBootConfig gCfg {};
IOLock        *gBarrierLock   = nullptr;
bool           gHWLibsDone    = false;
bool           gHWLibsSuccess = false;
int            gBarrierEvent  = 0;

bool parseStringArg(const char *key, char *buf, size_t cap) {
    if (!key || !buf || cap < 2) {
        return false;
    }
    buf[0] = '\0';
    return PE_parse_boot_argn(key, buf, static_cast<int>(cap)) != 0;
}

bool isAuxKcFramebufferAvailable() {
    // Check whether AMDGarnetAPUFramebuffer.kext is registered in the kernel catalog.
    const OSSymbol *sym = OSSymbol::withCStringNoCopy("AMDGarnetAPUDisplayController");
    if (!sym) {
        return false;
    }
    bool found = OSMetaClass::getMetaClassWithName(sym) != nullptr;
    sym->release();
    return found;
}

} // namespace

namespace GapuModePolicy {

bool init() {
    memset(&gCfg, 0, sizeof(gCfg));
    gCfg.reqMode          = GAPU_REQ_MODE_AUTO;
    gCfg.reqGva           = GAPU_REQ_GVA_AUTO;
    gCfg.vcnEncodeEnabled = true;
    gCfg.vtrimThresholdMB = 3072u;

    gCfg.bootArgOff          = checkKernelArgument(GAPU_ARG_OFF);
    gCfg.probeMode           = checkKernelArgument(GAPU_ARG_PROBE);
    gCfg.noVcn               = checkKernelArgument(GAPU_ARG_NOVCN);
    gCfg.noStampPoll         = checkKernelArgument(GAPU_ARG_NOSTAMPPOLL);
    gCfg.noGtt               = checkKernelArgument(GAPU_ARG_NOGTT);
    gCfg.noVtrim             = checkKernelArgument(GAPU_ARG_NOVTRIM);
    gCfg.noUmd               = checkKernelArgument(GAPU_ARG_NOUMD);
    gCfg.garnetOff           = checkKernelArgument(GAPU_ARG_GARNET_OFF);
    gCfg.nvOff               = checkKernelArgument(GAPU_ARG_NV_OFF);
    gCfg.recoveryOrInstaller = checkKernelArgument("-x") ||
                               checkKernelArgument("root-dmg");

    char val[32];
    if (parseStringArg(GAPU_ARG_MODE, val, sizeof(val))) {
        if (strcmp(val, GAPU_MODE_STR_HEADLESS) == 0 || strcmp(val, "1") == 0) {
            gCfg.reqMode = GAPU_REQ_MODE_HEADLESS;
        } else if (strcmp(val, GAPU_MODE_STR_VFB) == 0 || strcmp(val, "2") == 0) {
            gCfg.reqMode = GAPU_REQ_MODE_VFB;
        } else if (strcmp(val, GAPU_MODE_STR_DISPLAY) == 0 || strcmp(val, "3") == 0) {
            gCfg.reqMode = GAPU_REQ_MODE_DISPLAY;
        }
    }

    if (parseStringArg(GAPU_ARG_GVA, val, sizeof(val))) {
        if (strcmp(val, "prefer") == 0 || strcmp(val, "1") == 0) {
            gCfg.reqGva = GAPU_REQ_GVA_PREFER;
        } else if (strcmp(val, "off") == 0 || strcmp(val, "0") == 0) {
            gCfg.reqGva = GAPU_REQ_GVA_OFF;
        }
    }

    uint32_t u32 = 0;
    if (PE_parse_boot_argn(GAPU_ARG_VCN_ENC, &u32, sizeof(u32))) {
        gCfg.vcnEncodeEnabled = (u32 != 0u);
    }
    if (PE_parse_boot_argn(GAPU_ARG_VTRIM_MB, &u32, sizeof(u32)) && u32 >= 256u) {
        gCfg.vtrimThresholdMB = u32;
    }
    if (parseStringArg(GAPU_ARG_GARNET_GVA, val, sizeof(val))) {
        if (strcmp(val, "0") == 0 || strcmp(val, "off") == 0) {
            gCfg.garnetGvaOff = true;
        }
    }

    gBarrierLock = IOLockAlloc();
    return gBarrierLock != nullptr;
}

const GapuBootConfig &config() {
    return gCfg;
}

gapu_mode_t resolveForDevice(const GapuDeviceRecord &rec) {
    gapu_boot_env_t env {};
    env.recovery_or_installer    = gCfg.recoveryOrInstaller;
    env.boot_arg_off             = gCfg.bootArgOff;
    env.watchdog_disarmed        = false;
    env.requested_mode           = gCfg.reqMode;
    env.requested_gva            = gCfg.reqGva;
    env.auxkc_fb_present         = isAuxKcFramebufferAvailable();
    env.phase1b_display_enabled  = false; // Phase 1A: Mode 3 DCN deferred to Phase 1B
    env.physical_sink_present    = false;
    env.garnet_pci_present       = GapuPciOwner::hasGarnetRdna4();
    env.boot_arg_garnet_off      = gCfg.garnetOff;
    env.boot_arg_garnet_gva_off  = gCfg.garnetGvaOff;
    env.nvidia_pci_present       = GapuPciOwner::hasNvidiaGpu();
    env.boot_arg_nv_off          = gCfg.nvOff;
    env.other_display_gpu_active = GapuPciOwner::hasOtherDisplayGpu();
    env.vcn_healthy              = rec.vcnHealthy;
    env.boot_arg_novcn           = gCfg.noVcn;
    return gapu_resolve_mode(&env);
}

gapu_gva_state_t resolveGvaForDevice(const GapuDeviceRecord &rec, gapu_mode_t resolvedMode) {
    gapu_boot_env_t env {};
    env.recovery_or_installer    = gCfg.recoveryOrInstaller;
    env.boot_arg_off             = gCfg.bootArgOff;
    env.requested_mode           = gCfg.reqMode;
    env.requested_gva            = gCfg.reqGva;
    env.garnet_pci_present       = GapuPciOwner::hasGarnetRdna4();
    env.boot_arg_garnet_off      = gCfg.garnetOff;
    env.boot_arg_garnet_gva_off  = gCfg.garnetGvaOff;
    env.nvidia_pci_present       = GapuPciOwner::hasNvidiaGpu();
    env.boot_arg_nv_off          = gCfg.nvOff;
    env.other_display_gpu_active = GapuPciOwner::hasOtherDisplayGpu();
    env.vcn_healthy              = rec.vcnHealthy;
    env.boot_arg_novcn           = gCfg.noVcn;
    return gapu_resolve_gva(&env, resolvedMode);
}

void quiesceUefiGopIfNeeded(GapuDeviceRecord &rec) {
    if (!rec.ipDiscReady || rec.dmuSeg2Base == 0) {
        return;
    }
    const uint32_t otgOffsets[2] = {
        (rec.dmuSeg2Base + kRegDcnOtg0Control) * 4u,
        (rec.dmuSeg2Base + kRegDcnOtg1Control) * 4u,
    };
    for (uint32_t i = 0; i < 2u; ++i) {
        uint32_t val = 0;
        if (GapuPciOwner::readMmio32(rec, otgOffsets[i], &val) && (val & 1u) != 0u) {
            // Clear OTG_MASTER_EN (bit 0) cleanly so dangling GOP DMA stops in headless mode.
            GapuPciOwner::writeMmio32(rec, otgOffsets[i], val & ~1u);
            SYSLOG("gapu", "[mode] quiesced dangling UEFI GOP OTG%u (0x%x -> 0x%x)",
                   i, val, val & ~1u);
        }
    }
}

void signalHWLibsReady(bool succeeded) {
    if (!gBarrierLock) {
        return;
    }
    IOLockLock(gBarrierLock);
    gHWLibsDone    = true;
    gHWLibsSuccess = succeeded;
    IOLockWakeup(gBarrierLock, &gBarrierEvent, false);
    IOLockUnlock(gBarrierLock);
}

bool waitForHWLibsReady(uint32_t timeoutMs) {
    if (!gBarrierLock) {
        return false;
    }
    uint64_t deadline = 0;
    clock_interval_to_deadline(timeoutMs, kMillisecondScale, &deadline);

    IOLockLock(gBarrierLock);
    while (!gHWLibsDone) {
        int res = IOLockSleepDeadline(gBarrierLock, &gBarrierEvent, deadline, THREAD_UNINT);
        if (res == THREAD_TIMED_OUT) {
            break;
        }
    }
    bool ok = gHWLibsDone && gHWLibsSuccess;
    IOLockUnlock(gBarrierLock);

    if (!ok) {
        SYSLOG("gapu", "[mode] HWLibs barrier failed/timed out (done=%d ok=%d)",
               gHWLibsDone ? 1 : 0, gHWLibsSuccess ? 1 : 0);
    }
    return ok;
}

} // namespace GapuModePolicy
