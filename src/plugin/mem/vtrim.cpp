// SPDX-License-Identifier: MIT
#include "vtrim.hpp"

#include "mode_policy.hpp"
#include "shared_ram.hpp"

#include <Headers/kern_util.hpp>
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <libkern/c++/OSObject.h>

namespace {

constexpr uint32_t kVtrimIntervalMs = 2000u;
constexpr size_t   kVtrimBatchMax   = 64u;

using TestAllEventFn  = bool (*)(void *accelMem);
using PruneMappingsFn = void (*)(void *accelMem);

TestAllEventFn  gTestAllEvent  = nullptr;
PruneMappingsFn gPruneMappings = nullptr;
thread_call_t   gTrimTimer     = nullptr;
bool            gTimerArmed    = false;
bool            gUrgentPending = false;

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
    if ((!gTimerArmed && !urgent) || !gTestAllEvent || !gPruneMappings) {
        return;
    }

    const uint64_t thresholdBytes =
        static_cast<uint64_t>(GapuModePolicy::config().vtrimThresholdMB) << 20;
    const uint64_t wired = GapuSharedRam::getWiredSysmemBytes();

    if (urgent || wired > thresholdBytes) {
        void *candidates[kVtrimBatchMax];
        size_t n = GapuSharedRam::snapshotBackedVidMemories(candidates, kVtrimBatchMax);
        size_t pruned = 0;
        for (size_t i = 0; i < n; ++i) {
            auto *obj = static_cast<OSObject *>(candidates[i]);
            if (obj) {
                if (gTestAllEvent(obj)) {
                    gPruneMappings(obj);
                    pruned++;
                }
                obj->release();
            }
        }
        if (pruned > 0) {
            SYSLOG("gapu", "[vtrim] urgent=%d wired=%lluMB thr=%uMB: scanned=%zu pruned=%zu",
                   urgent ? 1 : 0, wired >> 20, GapuModePolicy::config().vtrimThresholdMB,
                   n, pruned);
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

    mach_vm_address_t testAddr = patcher.solveSymbol(
        ioAccelIndex, "__ZN13IOAccelMemory12testAllEventEv");
    mach_vm_address_t pruneAddr = patcher.solveSymbol(
        ioAccelIndex, "__ZN13IOAccelMemory21pruneOrphanedMappingsEv");
    patcher.clearError();

    if (testAddr == 0 || pruneAddr == 0) {
        SYSLOG("gapu", "[vtrim] IOAccelMemory reclaim symbols unavailable — Tier-1 vtrim disabled");
        return false;
    }

    gTestAllEvent  = reinterpret_cast<TestAllEventFn>(testAddr);
    gPruneMappings = reinterpret_cast<PruneMappingsFn>(pruneAddr);
    SYSLOG("gapu", "[vtrim] Tier-1 vtrim ready (threshold=%uMB)",
           GapuModePolicy::config().vtrimThresholdMB);
    return true;
}

void startBackgroundTimer() {
    if (!gTrimTimer || !gTestAllEvent || !gPruneMappings ||
        GapuModePolicy::config().noVtrim || GapuModePolicy::config().noGtt) {
        return;
    }
    if (!gTimerArmed) {
        gTimerArmed = true;
        scheduleNextTick();
    }
}

void triggerSoon() {
    if (!gTrimTimer || !gTestAllEvent || !gPruneMappings ||
        GapuModePolicy::config().noVtrim || GapuModePolicy::config().noGtt) {
        return;
    }
    if (!__atomic_exchange_n(&gUrgentPending, true, __ATOMIC_ACQ_REL)) {
        (void)thread_call_enter(gTrimTimer);
    }
}

} // namespace GapuVtrim
