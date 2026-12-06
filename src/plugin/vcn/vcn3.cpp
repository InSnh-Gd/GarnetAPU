// SPDX-License-Identifier: MIT
#include "vcn3.hpp"

#include "gapu_ip_norm.h"
#include "hw_ip/ip_discovery.hpp"
#include "hw_ip/smu13.hpp"
#include "mode_policy.hpp"
#include "pci_owner.hpp"
#include "resolver.hpp"

#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
#include <kern/thread_call.h>

namespace {

constexpr uint32_t kVcnBoostMinMHz    = 800u;
constexpr uint32_t kVcnDefaultMinMHz  = 0u;
constexpr uint32_t kVcnIdleDecayMs    = 3000u;

IOLock       *gVcnLock            = nullptr;
thread_call_t gVcnDecayTimer      = nullptr;
int           gVcnBoostMode       = 1; // 0=off, 1=auto (boost on ungate + 3s idle decay), 2=always
bool          gVcnBoostActive     = false;
bool          gVcnUngated         = false;
bool          gAppleGvaUngated    = false;
uint32_t      gMediaExtActiveRefs = 0u;

void vcnIdleDecayCallback(thread_call_param_t /*p0*/, thread_call_param_t /*p1*/) {
    if (!gVcnLock) {
        return;
    }
    IOLockLock(gVcnLock);
    if (gVcnBoostMode == 1 && gVcnBoostActive && !gVcnUngated && gMediaExtActiveRefs == 0u) {
        GapuDeviceRecord *rec = GapuPciOwner::getPrimaryDevice();
        if (rec && rec->vcnHealthy) {
            (void)GapuSmu13::setVcnMinClockMHz(*rec, kVcnDefaultMinMHz);
            rec->vcnBoost = false;
        }
        gVcnBoostActive = false;
    }
    IOLockUnlock(gVcnLock);
}

void armIdleDecayLocked() {
    if (!gVcnDecayTimer) {
        return;
    }
    uint64_t deadline = 0;
    clock_interval_to_deadline(kVcnIdleDecayMs, kMillisecondScale, &deadline);
    thread_call_enter_delayed(gVcnDecayTimer, deadline);
}

using PowerGateVcnFn = uint32_t (*)(void *hwmgr, uint32_t bgate, uint32_t instance);
using FillVmRegsFn   = void (*)(void *hub, gapu_gfx10_vm_hub_regs_t *outRegs);
using WaitForStampFn = int (*)(void *eventMachine, int ring, uint32_t stamp, uint32_t *out);

mach_vm_address_t gOrgPowerGateVcn   = 0;
mach_vm_address_t gOrgFillVmMmhub211 = 0;
mach_vm_address_t gOrgFillVmMmhub210 = 0;
mach_vm_address_t gOrgFillVmMmhub200 = 0;
mach_vm_address_t gOrgWaitForStamp   = 0;

uint32_t hookPowerGateVcn(void *hwmgr, uint32_t bgate, uint32_t instance) {
    GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice();
    if (!rec) {
        return reinterpret_cast<PowerGateVcnFn>(gOrgPowerGateVcn)(hwmgr, bgate, instance);
    }

    if (GapuModePolicy::config().noVcn) {
        return 0u;
    }

    // 610M has a single VCN 3.1.x instance (index 0); ignore discrete Navi 23 second instance.
    if (instance > 0u) {
        return 0u;
    }

    if (!gVcnLock) {
        return 0u;
    }

    IOLockLock(gVcnLock);
    const bool gate = (bgate != 0u);
    gAppleGvaUngated = !gate;
    bool ok = true;
    if (!gate) {
        if (!gVcnUngated) {
            ok = GapuSmu13::powerGateVcn(*rec, false);
            if (ok) {
                gVcnUngated = true;
            }
        }
        if (ok && gVcnBoostMode >= 1) {
            if (gVcnDecayTimer) {
                (void)thread_call_cancel(gVcnDecayTimer);
            }
            if (!gVcnBoostActive) {
                (void)GapuSmu13::setVcnMinClockMHz(*rec, kVcnBoostMinMHz);
                gVcnBoostActive = true;
                rec->vcnBoost   = true;
            }
        }
    } else if (gMediaExtActiveRefs == 0u) {
        if (gVcnUngated) {
            ok = GapuSmu13::powerGateVcn(*rec, true);
            if (ok) {
                gVcnUngated = false;
            }
        }
        if (ok && gVcnBoostMode == 1 && gVcnBoostActive) {
            armIdleDecayLocked();
        }
    }
    if (!ok) {
        rec->vcnHealthy = false;
        SYSLOG("gapu", "[vcn3] SMU PowerGateVcn(gate=%u) failed — marking VCN unhealthy (fail-closed)",
               bgate);
    }
    IOLockUnlock(gVcnLock);
    if (!ok) {
        GapuPciOwner::syncGvaProperties(*rec);
    }
    return ok ? 0u : 1u;
}

void remapMmhubIfOwned(void *hub, gapu_gfx10_vm_hub_regs_t *outRegs, mach_vm_address_t origAddr) {
    reinterpret_cast<FillVmRegsFn>(origAddr)(hub, outRegs);
    if (!outRegs) {
        return;
    }
    GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice();
    if (!rec || !rec->ipDiscReady || rec->mmhubSeg1Base == 0) {
        return;
    }

    // Remap all 214 MMHUB VM registers to verified MMHUB 2.3/2.4 segment 1 offsets.
    gapu_fill_mmhub23_vm_regs(rec->mmhubSeg1Base, outRegs);
    SYSLOG("gapu", "[vcn3] remapped MMHUB 2.3/2.4 VM regs (seg1=0x%x l1_tlb=0x%x)",
           rec->mmhubSeg1Base, outRegs->l1_tlb_cntl);
}

void hookFillVmMmhub211(void *hub, gapu_gfx10_vm_hub_regs_t *outRegs) {
    remapMmhubIfOwned(hub, outRegs, gOrgFillVmMmhub211);
}

void hookFillVmMmhub210(void *hub, gapu_gfx10_vm_hub_regs_t *outRegs) {
    remapMmhubIfOwned(hub, outRegs, gOrgFillVmMmhub210);
}

void hookFillVmMmhub200(void *hub, gapu_gfx10_vm_hub_regs_t *outRegs) {
    remapMmhubIfOwned(hub, outRegs, gOrgFillVmMmhub200);
}

int hookWaitForStamp(void *eventMachine, int ring, uint32_t stamp, uint32_t *out) {
    auto orig = reinterpret_cast<WaitForStampFn>(gOrgWaitForStamp);
    int rc = orig(eventMachine, ring, stamp, out);
    if (rc != 0 && !GapuModePolicy::config().noStampPoll && eventMachine != nullptr) {
        // Bounded single retry after 1 ms pause when bare-metal IH delivery lags on VCN/GFX rings.
        auto *accel = *reinterpret_cast<void **>(static_cast<uint8_t *>(eventMachine) + 0x10);
        if (GapuPciOwner::findByAccel(accel) != nullptr) {
            IOSleep(1);
            rc = orig(eventMachine, ring, stamp, out);
        }
    }
    return rc;
}

} // namespace

namespace GapuVcn3 {

bool init() {
    gVcnLock            = IOLockAlloc();
    gVcnDecayTimer      = thread_call_allocate(vcnIdleDecayCallback, nullptr);
    gVcnBoostMode       = 1;
    gVcnBoostActive     = false;
    gVcnUngated         = false;
    gAppleGvaUngated    = false;
    gMediaExtActiveRefs = 0u;
    return gVcnLock != nullptr && gVcnDecayTimer != nullptr;
}

bool installHWLibsHooks(KernelPatcher &patcher, size_t hwLibsIndex) {
    const GapuHookSpec specs[] = {
        {
            "_Phw_SwSmu_PowerGateVcn",
            reinterpret_cast<mach_vm_address_t>(hookPowerGateVcn),
            &gOrgPowerGateVcn, nullptr, nullptr, 0, GapuHookTier::Optional, "vcn3"
        },
    };
    GapuResolveSummary summary {};
    return GapuResolver::applyHooks(patcher, hwLibsIndex, specs, arrsize(specs), &summary);
}

bool installX6000Hooks(KernelPatcher &patcher, size_t x6000Index) {
    const GapuHookSpec specs[] = {
        {
            "__ZN29AMDRadeonX6000_AMDMMHub_2_1_115fillVMRegistersEP25AMD_GFX10_VM_REGS_PER_HUB",
            reinterpret_cast<mach_vm_address_t>(hookFillVmMmhub211),
            &gOrgFillVmMmhub211, nullptr, nullptr, 0, GapuHookTier::Optional, "vcn3-mmhub"
        },
        {
            "__ZN29AMDRadeonX6000_AMDMMHub_2_1_015fillVMRegistersEP25AMD_GFX10_VM_REGS_PER_HUB",
            reinterpret_cast<mach_vm_address_t>(hookFillVmMmhub210),
            &gOrgFillVmMmhub210, nullptr, nullptr, 0, GapuHookTier::Optional, "vcn3-mmhub"
        },
        {
            "__ZN29AMDRadeonX6000_AMDMMHub_2_0_015fillVMRegistersEP25AMD_GFX10_VM_REGS_PER_HUB",
            reinterpret_cast<mach_vm_address_t>(hookFillVmMmhub200),
            &gOrgFillVmMmhub200, nullptr, nullptr, 0, GapuHookTier::Optional, "vcn3-mmhub"
        },
        {
            "__ZN35AMDRadeonX6000_AMDAccelEventMachine12waitForStampEijPj",
            reinterpret_cast<mach_vm_address_t>(hookWaitForStamp),
            &gOrgWaitForStamp, nullptr, nullptr, 0, GapuHookTier::Optional, "vcn3-stamp"
        },
    };
    GapuResolveSummary summary {};
    return GapuResolver::applyHooks(patcher, x6000Index, specs, arrsize(specs), &summary);
}

bool setVcnBoostMode(int mode) {
    if (!gVcnLock) {
        return false;
    }
    if (mode < 0) mode = 0;
    if (mode > 2) mode = 2;

    IOLockLock(gVcnLock);
    gVcnBoostMode = mode;
    if (gVcnDecayTimer) {
        (void)thread_call_cancel(gVcnDecayTimer);
    }
    GapuDeviceRecord *rec = GapuPciOwner::getPrimaryDevice();
    bool ok = true;
    if (rec && rec->vcnHealthy) {
        const bool wantBoost = (mode == 2) || (mode == 1 && gVcnUngated);
        rec->vcnBoost = wantBoost;
        ok = GapuSmu13::setVcnMinClockMHz(*rec, wantBoost ? kVcnBoostMinMHz : kVcnDefaultMinMHz);
        gVcnBoostActive = wantBoost && ok;
    }
    IOLockUnlock(gVcnLock);
    return ok;
}

int getVcnBoostMode() {
    return gVcnBoostMode;
}

void lockVcn() {
    if (gVcnLock) {
        IOLockLock(gVcnLock);
    }
}

void unlockVcn() {
    if (gVcnLock) {
        IOLockUnlock(gVcnLock);
    }
}

bool prepareHardwareForDecode(GapuDeviceRecord &rec) {
    // Caller must hold lockVcn().
    if (!gVcnLock || GapuModePolicy::config().noVcn || !rec.vcnHealthy) {
        return false;
    }

    if (gVcnDecayTimer) {
        (void)thread_call_cancel(gVcnDecayTimer);
    }

    if (!gVcnUngated) {
        if (!GapuSmu13::powerGateVcn(rec, false)) {
            rec.vcnHealthy = false;
            SYSLOG("gapu", "[vcn3] MediaExt SMU PowerGateVcn(ungate) failed — marking VCN unhealthy");
            return false;
        }
        gVcnUngated = true;
    }

    if (gVcnBoostMode >= 1 && !gVcnBoostActive) {
        if (GapuSmu13::setVcnMinClockMHz(rec, kVcnBoostMinMHz)) {
            gVcnBoostActive = true;
            rec.vcnBoost    = true;
        }
    }

    gMediaExtActiveRefs++;
    return true;
}

void releaseHardwareAfterDecode(GapuDeviceRecord &rec) {
    // Caller must hold lockVcn().
    if (!gVcnLock) {
        return;
    }
    if (gMediaExtActiveRefs > 0u) {
        gMediaExtActiveRefs--;
    }
    if (gMediaExtActiveRefs == 0u && !gAppleGvaUngated) {
        if (gVcnUngated && rec.vcnHealthy && !GapuModePolicy::config().noVcn) {
            if (GapuSmu13::powerGateVcn(rec, true)) {
                gVcnUngated = false;
            } else {
                rec.vcnHealthy = false;
                SYSLOG("gapu", "[vcn3] MediaExt SMU PowerGateVcn(gate) failed — marking VCN unhealthy");
            }
        }
        if (gVcnBoostMode == 1 && gVcnBoostActive) {
            armIdleDecayLocked();
        }
    }
}

} // namespace GapuVcn3
