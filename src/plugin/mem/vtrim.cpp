// SPDX-License-Identifier: MIT
#include "vtrim.hpp"

#include "mode_policy.hpp"
#include "pci_owner.hpp"
#include "shared_ram.hpp"

#include <Headers/kern_util.hpp>
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <libkern/c++/OSObject.h>

namespace {

constexpr uint32_t kVtrimIntervalMs = 2000u;
constexpr size_t   kVtrimBatchMax   = 64u;

using AccelLockFn       = void (*)(void *accel);
using AccelUnlockFn     = void (*)(void *accel);
using GetPrepareCountFn = uint32_t (*)(const void *accelMem);
using TestAllEventFn    = bool (*)(void *accelMem);
using PruneMappingsFn   = void (*)(void *accelMem);

AccelLockFn       gAccelLock       = nullptr;
AccelUnlockFn     gAccelUnlock     = nullptr;
GetPrepareCountFn gGetPrepareCount = nullptr;
TestAllEventFn    gTestAllEvent    = nullptr;
PruneMappingsFn   gPruneMappings   = nullptr;
thread_call_t     gTrimTimer       = nullptr;
bool              gTimerArmed      = false;
bool              gUrgentPending   = false;

bool vtrimSymbolsReady() {
    return gAccelLock && gAccelUnlock && gGetPrepareCount && gTestAllEvent && gPruneMappings;
}

void scheduleNextTick() {
    if (!gTrimTimer || !gTimerArmed) {
        return;
    }
    uint64_t deadline = 0;
    clock_interval_to_deadline(kVtrimIntervalMs, kMillisecondScale, &deadline);
    thread_call_enter_delayed(gTrimTimer, deadline);
}

void vtrimCallback(thread_call_param_t /*p0*/, thread_call_param_t /*p1*/) {
    const bool urgent = __atomic_exchange_n(&gUrgentPending, false, __ATOMIC_ACQ_REL);
    if ((!gTimerArmed && !urgent) || !vtrimSymbolsReady()) {
        return;
    }

    const uint64_t thresholdBytes =
        static_cast<uint64_t>(GapuModePolicy::config().vtrimThresholdMB) << 20;
    const uint64_t wired = GapuSharedRam::getWiredSysmemBytes();

    if (urgent || wired > thresholdBytes) {
        if (OSObject *accel = GapuPciOwner::copyPrimaryAccel()) {
            void *candidates[kVtrimBatchMax];
            size_t n = 0;
            size_t pruned = 0;

            // Verified Tahoe 25G332 IOAccelMemory::{getPrepareCount,testAllEvent,pruneOrphanedMappings}
            // have zero internal locking and require IOGraphicsAccelerator2::acceleratorLock()
            // (matches Apple's IOGraphicsAccelerator2::purgeAllVidMemory lock order: accel -> gMemLock).
            gAccelLock(accel);
            n = GapuSharedRam::snapshotBackedVidMemoriesForAccel(accel, candidates, kVtrimBatchMax);
            for (size_t i = 0; i < n; ++i) {
                void *vidMem = candidates[i];
                if (!vidMem || !GapuSharedRam::isBackedVidMemoryAlive(vidMem)) {
                    continue;
                }
                if (gGetPrepareCount(vidMem) == 0u && gTestAllEvent(vidMem)) {
                    gPruneMappings(vidMem);
                    pruned++;
                }
            }
            gAccelUnlock(accel);
            accel->release();

            if (pruned > 0) {
                SYSLOG("gapu", "[vtrim] urgent=%d wired=%lluMB thr=%uMB: scanned=%zu pruned=%zu",
                       urgent ? 1 : 0, wired >> 20, GapuModePolicy::config().vtrimThresholdMB,
                       n, pruned);
            }
        }
    }

    scheduleNextTick();
}

} // namespace

namespace GapuVtrim {

bool init() {
    gTrimTimer = thread_call_allocate(vtrimCallback, nullptr);
    return gTrimTimer != nullptr;
}

bool resolveAccelFamilySymbols(KernelPatcher &patcher, size_t ioAccelIndex) {
    if (GapuModePolicy::config().noVtrim || GapuModePolicy::config().noGtt) {
        return true;
    }

    mach_vm_address_t lockAddr = patcher.solveSymbol(
        ioAccelIndex, "__ZN22IOGraphicsAccelerator215acceleratorLockEv");
    mach_vm_address_t unlockAddr = patcher.solveSymbol(
        ioAccelIndex, "__ZN22IOGraphicsAccelerator217acceleratorUnlockEv");
    mach_vm_address_t prepAddr = patcher.solveSymbol(
        ioAccelIndex, "__ZNK13IOAccelMemory15getPrepareCountEv");
    mach_vm_address_t testAddr = patcher.solveSymbol(
        ioAccelIndex, "__ZN13IOAccelMemory12testAllEventEv");
    mach_vm_address_t pruneAddr = patcher.solveSymbol(
        ioAccelIndex, "__ZN13IOAccelMemory21pruneOrphanedMappingsEv");
    patcher.clearError();

    if (lockAddr == 0 || unlockAddr == 0 || prepAddr == 0 || testAddr == 0 || pruneAddr == 0) {
        SYSLOG("gapu", "[vtrim] IOAccelMemory/acceleratorLock symbols unavailable — Tier-1 vtrim disabled");
        return false;
    }

    gAccelLock       = reinterpret_cast<AccelLockFn>(lockAddr);
    gAccelUnlock     = reinterpret_cast<AccelUnlockFn>(unlockAddr);
    gGetPrepareCount = reinterpret_cast<GetPrepareCountFn>(prepAddr);
    gTestAllEvent    = reinterpret_cast<TestAllEventFn>(testAddr);
    gPruneMappings   = reinterpret_cast<PruneMappingsFn>(pruneAddr);
    SYSLOG("gapu", "[vtrim] Tier-1 vtrim ready (locked, threshold=%uMB)",
           GapuModePolicy::config().vtrimThresholdMB);
    return true;
}

void startBackgroundTimer() {
    if (!gTrimTimer || !vtrimSymbolsReady() ||
        GapuModePolicy::config().noVtrim || GapuModePolicy::config().noGtt) {
        return;
    }
    if (!gTimerArmed) {
        gTimerArmed = true;
        scheduleNextTick();
    }
}

void triggerSoon() {
    if (!gTrimTimer || !vtrimSymbolsReady() ||
        GapuModePolicy::config().noVtrim || GapuModePolicy::config().noGtt) {
        return;
    }
    if (!__atomic_exchange_n(&gUrgentPending, true, __ATOMIC_ACQ_REL)) {
        (void)thread_call_enter(gTrimTimer);
    }
}

} // namespace GapuVtrim
