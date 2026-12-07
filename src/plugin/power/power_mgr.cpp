// SPDX-License-Identifier: MIT
#include "power_mgr.hpp"

#include "hw_ip/gc_golden.hpp"
#include "hw_ip/ih52_icm.hpp"
#include "resolver.hpp"

#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <string.h>

namespace {

struct DevicePmState {
    const GapuDeviceRecord *rec;
    bool                    asleep;
    bool                    hwRestoredThisWake;
    bool                    displayWakeNotified;
};

using InternalDidSleepFn = void (*)(void *accel);
using InternalDidWakeFn  = void (*)(void *accel);
using HardwareWillWakeFn = bool (*)(void *hw);

mach_vm_address_t gOrgInternalDidSleep = 0;
mach_vm_address_t gOrgInternalDidWake  = 0;
mach_vm_address_t gOrgHardwareWillWake = 0;

IOLock                      *gPmLock        = nullptr;
bool                         gInitialized   = false;
bool                         gPmEnabled     = true;
DevicePmState                gDevPm[kGapuMaxDevices];
GapuPowerMgr::DisplayPowerCb gDisplaySleep  = nullptr;
GapuPowerMgr::DisplayPowerCb gDisplayWake   = nullptr;
void                        *gDisplayCtx    = nullptr;

DevicePmState *findOrAllocPmLocked(const GapuDeviceRecord *rec) {
    if (!rec) {
        return nullptr;
    }
    for (size_t i = 0u; i < kGapuMaxDevices; ++i) {
        if (gDevPm[i].rec == rec) {
            return &gDevPm[i];
        }
    }
    for (size_t i = 0u; i < kGapuMaxDevices; ++i) {
        if (gDevPm[i].rec == nullptr) {
            gDevPm[i].rec = rec;
            return &gDevPm[i];
        }
    }
    return nullptr;
}

void invokeDisplaySleep() {
    GapuPowerMgr::DisplayPowerCb cb = nullptr;
    void *ctx = nullptr;
    if (gPmLock) {
        IOLockLock(gPmLock);
        cb  = gDisplaySleep;
        ctx = gDisplayCtx;
        IOLockUnlock(gPmLock);
    }
    if (cb != nullptr) {
        cb(ctx);
    }
}

void invokeDisplayWakeOnce(const GapuDeviceRecord *rec) {
    GapuPowerMgr::DisplayPowerCb cb = nullptr;
    void *ctx = nullptr;
    bool shouldRun = false;
    if (gPmLock && rec) {
        IOLockLock(gPmLock);
        if (DevicePmState *st = findOrAllocPmLocked(rec)) {
            if (!st->displayWakeNotified) {
                st->displayWakeNotified = true;
                cb        = gDisplayWake;
                ctx       = gDisplayCtx;
                shouldRun = (cb != nullptr);
            }
        }
        IOLockUnlock(gPmLock);
    }
    if (shouldRun && cb != nullptr) {
        cb(ctx);
    }
}

void restoreBeforeGpuWork(GapuDeviceRecord &rec) {
    bool needRestore = false;
    if (gPmLock) {
        IOLockLock(gPmLock);
        if (DevicePmState *st = findOrAllocPmLocked(&rec)) {
            if (st->asleep && !st->hwRestoredThisWake) {
                st->hwRestoredThisWake = true;
                needRestore            = true;
            }
        }
        IOLockUnlock(gPmLock);
    }
    if (!needRestore) {
        return;
    }

    // Restart IH 5.2 ring and replay 610M golden registers + MMHUB ADM + SMU DisallowGfxOff
    // strictly BEFORE post-wake GPU command submission begins.
    GapuIh52Icm::resume(&rec);
    GapuGcGolden::replayPostResetState(rec);
    SYSLOG("gapu", "[pm] S3 pre-wake restore complete (IH 5.2 + golden regs + MMHUB ADM + DisallowGfxOff)");
}

void hookInternalDidSleep(void *accel) {
    // Run AMDRadeonX6000 internalDidSleep FIRST so X6000 drains all EOP/VCN queues
    // and quiesces the GPU before we suspend the IH 5.2 interrupt ring.
    reinterpret_cast<InternalDidSleepFn>(gOrgInternalDidSleep)(accel);

    GapuDeviceRecord *rec = GapuPciOwner::findByAccel(accel);
    if (!rec || rec->coreFailed || GapuPciOwner::isGlobalCoreFailed()) {
        return;
    }

    invokeDisplaySleep();
    GapuIh52Icm::suspend(rec);

    if (gPmLock) {
        IOLockLock(gPmLock);
        if (DevicePmState *st = findOrAllocPmLocked(rec)) {
            st->asleep              = true;
            st->hwRestoredThisWake  = false;
            st->displayWakeNotified = false;
        }
        IOLockUnlock(gPmLock);
    }

    IOLog("GarnetAPU: [pm] S3 sleep complete (IH 5.2 suspended after X6000 drain)\n");
    SYSLOG("gapu", "[pm] S3 sleep complete (IH 5.2 suspended after X6000 queue drain)");
}

bool hookHardwareWillWake(void *hw) {
    GapuDeviceRecord *rec = GapuPciOwner::findByHw(hw);
    if (rec && (rec->coreFailed || GapuPciOwner::isGlobalCoreFailed())) {
        rec = nullptr;
    }
    if (rec) {
        restoreBeforeGpuWork(*rec);
    }

    bool ok = reinterpret_cast<HardwareWillWakeFn>(gOrgHardwareWillWake)(hw);
    if (rec && ok) {
        // Re-assert golden registers + MMHUB ADM in case AMDHardware::willWake re-wrote defaults.
        GapuGcGolden::applyGoldenRegisters(*rec);
        GapuGcGolden::applyMmhubAdmBit(*rec);
    }
    return ok;
}

void hookInternalDidWake(void *accel) {
    GapuDeviceRecord *rec = GapuPciOwner::findByAccel(accel);
    if (rec && (rec->coreFailed || GapuPciOwner::isGlobalCoreFailed())) {
        rec = nullptr;
    }
    if (rec) {
        // Covers wake paths where willWake did not run prior to internalDidWake.
        restoreBeforeGpuWork(*rec);
    }

    reinterpret_cast<InternalDidWakeFn>(gOrgInternalDidWake)(accel);

    if (rec) {
        GapuGcGolden::applyGoldenRegisters(*rec);
        GapuGcGolden::applyMmhubAdmBit(*rec);
        invokeDisplayWakeOnce(rec);

        if (gPmLock) {
            IOLockLock(gPmLock);
            if (DevicePmState *st = findOrAllocPmLocked(rec)) {
                st->asleep              = false;
                st->hwRestoredThisWake  = false;
                st->displayWakeNotified = false;
            }
            IOLockUnlock(gPmLock);
        }

        IOLog("GarnetAPU: [pm] S3 wake complete\n");
        SYSLOG("gapu", "[pm] S3 wake complete");
    }
}

} // namespace

namespace GapuPowerMgr {

bool init() {
    if (gInitialized) {
        return true;
    }
    gPmLock = IOLockAlloc();
    if (!gPmLock) {
        return false;
    }
    memset(gDevPm, 0, sizeof(gDevPm));
    gDisplaySleep = nullptr;
    gDisplayWake  = nullptr;
    gDisplayCtx   = nullptr;
    gPmEnabled    = !checkKernelArgument("-gapunopm");
    gInitialized  = true;

    if (!gPmEnabled) {
        IOLog("GarnetAPU: [pm] -gapunopm active — S3 power hooks disabled\n");
    }
    return true;
}

bool isEnabled() {
    if (!gInitialized) {
        (void)init();
    }
    return gPmEnabled;
}

bool installX6000Hooks(KernelPatcher &patcher, size_t x6000Index) {
    if (!gInitialized && !init()) {
        return false;
    }
    if (!gPmEnabled) {
        SYSLOG("gapu", "[pm] S3 power hooks skipped (-gapunopm)");
        return true;
    }

    const GapuHookSpec specs[] = {
        {
            "__ZN37AMDRadeonX6000_AMDGraphicsAccelerator16internalDidSleepEv",
            reinterpret_cast<mach_vm_address_t>(hookInternalDidSleep),
            &gOrgInternalDidSleep, nullptr, nullptr, 0, GapuHookTier::Optional, "pm-sleep"
        },
        {
            "__ZN37AMDRadeonX6000_AMDGraphicsAccelerator15internalDidWakeEv",
            reinterpret_cast<mach_vm_address_t>(hookInternalDidWake),
            &gOrgInternalDidWake, nullptr, nullptr, 0, GapuHookTier::Optional, "pm-wake"
        },
        {
            "__ZN26AMDRadeonX6000_AMDHardware8willWakeEv",
            reinterpret_cast<mach_vm_address_t>(hookHardwareWillWake),
            &gOrgHardwareWillWake, nullptr, nullptr, 0, GapuHookTier::Optional, "pm-willwake"
        },
    };
    GapuResolveSummary summary {};
    return GapuResolver::applyHooks(patcher, x6000Index, specs, arrsize(specs), &summary);
}

void registerDisplayPowerHooks(DisplayPowerCb sleepCb, DisplayPowerCb wakeCb, void *ctx) {
    if (!gInitialized && !init()) {
        return;
    }
    if (!gPmLock) {
        return;
    }
    IOLockLock(gPmLock);
    gDisplaySleep = sleepCb;
    gDisplayWake  = wakeCb;
    gDisplayCtx   = ctx;
    IOLockUnlock(gPmLock);
}

void unregisterDisplayPowerHooks() {
    if (!gInitialized || !gPmLock) {
        return;
    }
    IOLockLock(gPmLock);
    gDisplaySleep = nullptr;
    gDisplayWake  = nullptr;
    gDisplayCtx   = nullptr;
    IOLockUnlock(gPmLock);
}

bool isDeviceAsleep(const GapuDeviceRecord *rec) {
    if (!gInitialized || !gPmLock || !rec) {
        return false;
    }
    bool asleep = false;
    IOLockLock(gPmLock);
    for (size_t i = 0u; i < kGapuMaxDevices; ++i) {
        if (gDevPm[i].rec == rec) {
            asleep = gDevPm[i].asleep;
            break;
        }
    }
    IOLockUnlock(gPmLock);
    return asleep;
}

} // namespace GapuPowerMgr
