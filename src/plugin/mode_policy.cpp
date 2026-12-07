// SPDX-License-Identifier: MIT
#include "mode_policy.hpp"

#include "gapu_contract.h"

#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <string.h>

namespace {

constexpr uint32_t kRegDcnOtg0Control = 0x1B41u;
constexpr uint32_t kRegDcnOtg1Control = 0x1BC1u;

GapuBootConfig gCfg {};
IOLock        *gBarrierLock      = nullptr;
bool           gHWLibsDone       = false;
bool           gHWLibsSuccess    = false;
int            gHWLibsDiagState  = 0;
int            gBarrierEvent     = 0;
bool           gWatchdogChecked  = false;
bool           gCoexNvramChecked = false;

bool parseStringArg(const char *key, char *buf, size_t cap) {
    if (!key || !buf || cap < 2) {
        return false;
    }
    buf[0] = '\0';
    return PE_parse_boot_argn(key, buf, static_cast<int>(cap)) != 0;
}

bool parseZeroOrOffArg(const char *key) {
    char val[16] {};
    if (!parseStringArg(key, val, sizeof(val))) {
        return false;
    }
    return strcmp(val, "0") == 0 || strcmp(val, "off") == 0;
}

// Always access IODTNVRAM via IOService properties — never direct virtual IODTNVRAM::sync(),
// whose vtable slot shifted on macOS 26 Tahoe.
IOService *openNvramService() {
    OSDictionary *match = IOService::serviceMatching("IODTNVRAM");
    if (!match) {
        return nullptr;
    }
    IOService *nvram = IOService::waitForMatchingService(match, 0);
    match->release();
    return nvram;
}

bool readNvramCount(IOService *nvram, const char *key, uint32_t *outCount) {
    if (!nvram || !key || !outCount) {
        return false;
    }
    *outCount = 0u;
    OSObject *prop = nvram->copyProperty(key);
    if (!prop) {
        return false;
    }
    bool found = false;
    if (OSData *data = OSDynamicCast(OSData, prop)) {
        *outCount = gapu_watchdog_parse_count(
            static_cast<const uint8_t *>(data->getBytesNoCopy()), data->getLength());
        found = true;
    } else if (OSString *str = OSDynamicCast(OSString, prop)) {
        *outCount = gapu_watchdog_parse_count(
            reinterpret_cast<const uint8_t *>(str->getCStringNoCopy()), str->getLength());
        found = true;
    }
    prop->release();
    return found;
}

bool writeWatchdogCount(IOService *nvram, uint32_t count) {
    if (!nvram) {
        return false;
    }
    char buf[8] {};
    const size_t len = gapu_watchdog_format_count(count, buf, sizeof(buf));
    if (len == 0u) {
        return false;
    }
    OSData *data = OSData::withBytes(buf, static_cast<unsigned int>(len));
    if (!data) {
        return false;
    }
    bool ok = nvram->setProperty(GAPU_WATCHDOG_NVRAM_KEY, data);
    data->release();
    if (ok) {
        ok = nvram->setProperty("IONVRAM-SYNCNOW-PROPERTY", GAPU_WATCHDOG_NVRAM_KEY);
    }
    return ok;
}

void refreshCoexistenceNvramSignals(IOService *nvram) {
    if (!nvram || gCoexNvramChecked) {
        return;
    }
    gCoexNvramChecked = true;

    // Read-only Garnet watchdog check (never mutates Garnet's NVRAM variable).
    uint32_t garnetWd = 0u;
    if (readNvramCount(nvram, GAPU_GARNET_WATCHDOG_KEY, &garnetWd) &&
        garnetWd >= GAPU_WATCHDOG_PARK_THRESHOLD) {
        gCfg.garnetOff = true;
        SYSLOG("gapu", "[mode] detected Garnet watchdog parked (%u) — treating Garnet as inactive",
               garnetWd);
    }

    // Read-only NullMoth v3.2 boot-picker removal flag check (presence alone disables NullMoth,
    // matching nvrm_off.h regardless of binary/ASCII payload; never mutates NullMoth NVRAM).
    if (OSObject *nmRemoveObj = nvram->copyProperty(GAPU_NM_REMOVE_NVRAM_KEY)) {
        nmRemoveObj->release();
        gCfg.nvOff = true;
        SYSLOG("gapu", "[mode] detected NullMoth %s — treating NullMoth as inactive",
               GAPU_NM_REMOVE_NVRAM_KEY);
    }

    // Read-only NullMoth v3.2 boot guard check: honor registry root latch first (prevents
    // misreading incremented nullmoth-nv-starts=2 during an active start 2), else check raw
    // 1-byte nullmoth-nv-starts >= 2. Never mutates registry root or NullMoth NVRAM.
    bool rootPropPresent = false;
    bool rootGuardOff    = false;
    if (IORegistryEntry *root = IORegistryEntry::getRegistryRoot()) {
        if (OSObject *latch = root->copyProperty(GAPU_NM_GUARD_BOOT_KEY)) {
            rootPropPresent = true;
            rootGuardOff    = (latch == kOSBooleanTrue);
            latch->release();
        }
    }
    OSObject *startsObj = rootPropPresent ? nullptr : nvram->copyProperty(GAPU_NM_STARTS_NVRAM_KEY);
    OSData *startsData  = OSDynamicCast(OSData, startsObj);
    const uint8_t *startsBytes = (startsData && startsData->getLength() >= 1u)
                                     ? static_cast<const uint8_t *>(startsData->getBytesNoCopy())
                                     : nullptr;
    const size_t startsLen     = startsData ? static_cast<size_t>(startsData->getLength()) : 0u;
    const bool guardTripped    = gapu_nm_parse_guard_tripped(
        rootPropPresent, rootGuardOff, startsBytes, startsLen);
    if (guardTripped) {
        gCfg.nvOff = true;
        SYSLOG("gapu", "[mode] detected NullMoth boot guard off (rootLatch=%d starts=%u) — treating NullMoth as inactive",
               rootPropPresent ? 1 : 0,
               (startsBytes && startsLen >= 1u) ? static_cast<unsigned>(startsBytes[0]) : 0u);
    }
    if (startsObj) {
        startsObj->release();
    }
}

gapu_boot_env_t buildBootEnv(const GapuDeviceRecord &rec) {
    gapu_boot_env_t env {};
    const bool reqDisplay        = (gCfg.reqMode == GAPU_REQ_MODE_DISPLAY);
    env.recovery_or_installer    = gCfg.recoveryOrInstaller;
    env.boot_arg_off             = gCfg.bootArgOff;
    env.watchdog_disarmed        = gCfg.watchdogParked;
    env.requested_mode           = gCfg.reqMode;
    env.requested_gva            = gCfg.reqGva;
    env.bootkc_fb_present        = !gCfg.noBootKcFb;
    // S4: gapumode=display opts into Mode 3 (actual DCN OTG/sink probing & fail-closed
    // fallback to Mode 2/1 happens in AMDGarnetAPUBootDisplayController::start);
    // gapumode=auto stays safely on Mode 1/2.
    env.phase1b_display_enabled  = reqDisplay;
    env.physical_sink_present    = reqDisplay;
    env.garnet_pci_present       = GapuPciOwner::hasGarnetRdna4();
    env.boot_arg_garnet_off      = gCfg.garnetOff;
    env.boot_arg_garnet_gva_off  = gCfg.garnetGvaOff;
    env.nvidia_pci_present       = GapuPciOwner::hasNvidiaGpu();
    bool liveNvOff               = gCfg.nvOff;
    // Live-check NullMoth v3.2 per-boot registry root latch even if NullMoth published it
    // after GarnetAPU's initial checkAndAdvanceWatchdogOnStart() pass.
    if (env.nvidia_pci_present) {
        if (IORegistryEntry *root = IORegistryEntry::getRegistryRoot()) {
            if (OSObject *latch = root->copyProperty(GAPU_NM_GUARD_BOOT_KEY)) {
                if (latch == kOSBooleanTrue) {
                    liveNvOff = true;
                }
                latch->release();
            }
        }
    }
    env.boot_arg_nv_off          = liveNvOff;
    env.nmhybrid_gopfb_active    = gCfg.nmHybridActive;
    env.other_display_gpu_active = GapuPciOwner::hasOtherDisplayGpu();
    env.vcn_healthy              = rec.vcnHealthy;
    env.boot_arg_novcn           = gCfg.noVcn;
    return env;
}

} // namespace

namespace GapuModePolicy {

bool init() {
    memset(&gCfg, 0, sizeof(gCfg));
    gCfg.reqMode          = GAPU_REQ_MODE_AUTO;
    gCfg.reqGva           = GAPU_REQ_GVA_AUTO;
    gCfg.vcnEncodeEnabled = true;
    gCfg.vtrimThresholdMB = 3072u;
    gCfg.umdBackend       = 0;
    gCfg.dccEnabled       = true;
    gCfg.dcnAdvEnabled    = false;
    gCfg.pspAppleFallback = false;
    gCfg.noGfxOff         = false;

    gCfg.bootArgOff          = checkKernelArgument(GAPU_ARG_OFF);
    gCfg.probeMode           = checkKernelArgument(GAPU_ARG_PROBE);
    gCfg.noVcn               = checkKernelArgument(GAPU_ARG_NOVCN);
    gCfg.noStampPoll         = checkKernelArgument(GAPU_ARG_NOSTAMPPOLL);
    gCfg.noGtt               = checkKernelArgument(GAPU_ARG_NOGTT);
    gCfg.noVtrim             = checkKernelArgument(GAPU_ARG_NOVTRIM);
    gCfg.noUmd               = checkKernelArgument(GAPU_ARG_NOUMD);
    gCfg.noBootKcFb          = checkKernelArgument(GAPU_ARG_NO_BOOTKC_FB);
    gCfg.noIh                = checkKernelArgument(GAPU_ARG_NOIH);
    gCfg.noPm                = checkKernelArgument(GAPU_ARG_NOPM);
    gCfg.noMediaExt          = checkKernelArgument(GAPU_ARG_NOMEDIAEXT);
    gCfg.noWatchdog          = checkKernelArgument(GAPU_ARG_NO_WATCHDOG);
    gCfg.garnetOff           = checkKernelArgument(GAPU_ARG_GARNET_OFF) ||
                               parseZeroOrOffArg(GAPU_ARG_GARNET_EQ);
    gCfg.nvOff               = checkKernelArgument(GAPU_ARG_NV_OFF) ||
                               checkKernelArgument(GAPU_ARG_WEG_NOEGPU) ||
                               parseZeroOrOffArg(GAPU_ARG_NV_FB);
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

    if (parseStringArg(GAPU_ARG_UMD_BACKEND, val, sizeof(val))) {
        if (strcmp(val, "cs") == 0) {
            gCfg.umdBackend = 1;
        } else if (strcmp(val, "vm") == 0) {
            gCfg.umdBackend = 2;
        }
    }

    uint32_t u32 = 0;
    if (PE_parse_boot_argn(GAPU_ARG_VCN_ENC, &u32, sizeof(u32))) {
        gCfg.vcnEncodeEnabled = (u32 != 0u);
    }
    if (PE_parse_boot_argn(GAPU_ARG_VTRIM_MB, &u32, sizeof(u32)) && u32 >= 256u) {
        gCfg.vtrimThresholdMB = u32;
    }
    if (PE_parse_boot_argn(GAPU_ARG_WATCHDOG_EAGER, &u32, sizeof(u32))) {
        gCfg.watchdogEager = (u32 != 0u);
    }
    if (PE_parse_boot_argn(GAPU_ARG_DCC, &u32, sizeof(u32))) {
        gCfg.dccEnabled = (u32 != 0u);
    }
    if (PE_parse_boot_argn(GAPU_ARG_DCN_ADV, &u32, sizeof(u32))) {
        gCfg.dcnAdvEnabled = (u32 != 0u);
    }
    if (parseStringArg(GAPU_ARG_PSP, val, sizeof(val))) {
        gCfg.pspAppleFallback = (strcmp(val, "apple") == 0);
    }
    if (PE_parse_boot_argn(GAPU_ARG_NOGFXOFF, &u32, sizeof(u32))) {
        gCfg.noGfxOff = (u32 != 0u);
    } else if (checkKernelArgument("-gapunogfxoff")) {
        gCfg.noGfxOff = true;
    }
    if (PE_parse_boot_argn(GAPU_ARG_NV_DISABLE, &u32, sizeof(u32)) && u32 != 0u) {
        gCfg.nvOff = true;
    }
    int32_t nmHybridLv = 0;
    const bool nmHybridPresent =
        PE_parse_boot_argn(GAPU_ARG_NM_HYBRID, &nmHybridLv, sizeof(nmHybridLv)) != 0;
    gCfg.nmHybridLevel  = nmHybridPresent ? nmHybridLv : 0;
    gCfg.nmHybridActive = gapu_nm_is_hybrid_level_active(
        nmHybridPresent, nmHybridLv, checkKernelArgument(GAPU_ARG_NM_GOPFB_OFF));

    if (parseZeroOrOffArg(GAPU_ARG_GARNET_GVA) ||
        parseZeroOrOffArg(GAPU_ARG_GARNET_VCN) ||
        parseZeroOrOffArg(GAPU_ARG_GARNET_VT)) {
        gCfg.garnetGvaOff = true;
    }

    gBarrierLock = IOLockAlloc();
    return gBarrierLock != nullptr;
}

const GapuBootConfig &config() {
    return gCfg;
}

bool checkAndAdvanceWatchdogOnStart() {
    if (gWatchdogChecked) {
        return gCfg.watchdogParked;
    }
    IOService *nvram = openNvramService();
    if (!nvram) {
        return false; // IODTNVRAM not yet published; will retry cleanly on device match.
    }

    refreshCoexistenceNvramSignals(nvram);

    uint32_t stored = 0u;
    (void)readNvramCount(nvram, GAPU_WATCHDOG_NVRAM_KEY, &stored);
    gWatchdogChecked = true;

    if (gapu_watchdog_is_parked(stored, gCfg.noWatchdog)) {
        gCfg.watchdogParked = true;
        nvram->release();
        SYSLOG("gapu", "[watchdog] %s=%u >= %u — parked fail-closed (override with %s)",
               GAPU_WATCHDOG_NVRAM_KEY, stored, GAPU_WATCHDOG_PARK_THRESHOLD, GAPU_ARG_NO_WATCHDOG);
        return true;
    }

    if (gapu_watchdog_should_write_on_start(stored, gCfg.watchdogEager, gCfg.noWatchdog)) {
        const uint32_t next = gapu_watchdog_next_count(stored);
        const bool synced = writeWatchdogCount(nvram, next);
        SYSLOG("gapu", "[watchdog] armed boot counter %u -> %u (sync=%d)",
               stored, next, synced ? 1 : 0);
    }

    nvram->release();
    return false;
}

bool shouldDeferEarlyPciSpoof() {
    return gCfg.nmHybridActive && !gCfg.nvOff;
}

gapu_mode_t resolveForDevice(const GapuDeviceRecord &rec) {
    (void)checkAndAdvanceWatchdogOnStart();
    gapu_boot_env_t env = buildBootEnv(rec);
    return gapu_resolve_mode(&env);
}

gapu_gva_state_t resolveGvaForDevice(const GapuDeviceRecord &rec, gapu_mode_t resolvedMode) {
    gapu_boot_env_t env = buildBootEnv(rec);
    return gapu_resolve_gva(&env, resolvedMode);
}

bool shouldYieldToNullMothGopFb(const GapuDeviceRecord &rec) {
    gapu_boot_env_t env = buildBootEnv(rec);
    return gapu_should_yield_to_nullmoth_gopfb(&env);
}

bool shouldQuiesceGop(const GapuDeviceRecord &rec, gapu_mode_t resolvedMode) {
    gapu_boot_env_t env = buildBootEnv(rec);
    return gapu_should_quiesce_gop(&env, resolvedMode);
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
    __atomic_store_n(&gHWLibsDiagState, succeeded ? 1 : -1, __ATOMIC_RELEASE);
    if (!gBarrierLock) {
        return;
    }
    IOLockLock(gBarrierLock);
    gHWLibsDone    = true;
    gHWLibsSuccess = succeeded;
    IOLockWakeup(gBarrierLock, &gBarrierEvent, false);
    IOLockUnlock(gBarrierLock);
}

int getHWLibsState() {
    return __atomic_load_n(&gHWLibsDiagState, __ATOMIC_ACQUIRE);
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
