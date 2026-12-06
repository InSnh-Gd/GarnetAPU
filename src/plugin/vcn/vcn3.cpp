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

namespace {

constexpr uint32_t kVcnBoostMinMHz   = 800u;
constexpr uint32_t kVcnDefaultMinMHz = 0u;

IOLock *gVcnLock  = nullptr;
bool    gVcnBoost = false;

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
    bool ok = GapuSmu13::powerGateVcn(*rec, bgate != 0u);
    if (ok && bgate == 0u && gVcnBoost) {
        (void)GapuSmu13::setVcnMinClockMHz(*rec, kVcnBoostMinMHz);
    }
    if (!ok) {
        rec->vcnHealthy = false;
        SYSLOG("gapu", "[vcn3] SMU PowerGateVcn(gate=%u) failed — marking VCN unhealthy (fail-closed)",
               bgate);
    }
    IOLockUnlock(gVcnLock);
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
    gVcnLock = IOLockAlloc();
    gVcnBoost = false;
    return gVcnLock != nullptr;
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

bool setVcnBoost(bool enable) {
    if (!gVcnLock) {
        return false;
    }
    IOLockLock(gVcnLock);
    gVcnBoost = enable;
    GapuDeviceRecord *rec = GapuPciOwner::getPrimaryDevice();
    bool ok = true;
    if (rec && rec->vcnHealthy) {
        rec->vcnBoost = enable;
        ok = GapuSmu13::setVcnMinClockMHz(*rec, enable ? kVcnBoostMinMHz : kVcnDefaultMinMHz);
    }
    IOLockUnlock(gVcnLock);
    return ok;
}

bool getVcnBoost() {
    return gVcnBoost;
}

} // namespace GapuVcn3
