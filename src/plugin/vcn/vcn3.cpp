// SPDX-License-Identifier: MIT
#include "vcn3.hpp"

#include "gapu_ip_norm.h"
#include "gapu_vcn_rdecode.h"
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
using VcnCommitIbFn  = uint32_t (*)(void *channel, void *submitInfo);
using HwGartAddFn    = bool (*)(void               *gart,
                                IOMemoryDescriptor *desc,
                                uint64_t           *outMcAddr,
                                uint32_t            align,
                                uint32_t            orig,
                                uint32_t            opType,
                                bool                snoop,
                                bool                readOnly);
using HwGartRemoveFn = void (*)(void *gart, IOMemoryDescriptor *desc, uint64_t mcAddr);

// Verified Tahoe 25G332 offsets:
//   AMDHWChannel::init stores IAMDHWInterface* at +0x20, accelerator at +0x38;
//   AMDVCN2DecChannel/AMDVCN3UnifiedChannel::init store AmdTtlServices* at +0x140;
//   AMDHardware::init stores AMDHWGart* at +0x378.
constexpr size_t kHwChannelHwObjOff  = 0x20u;
constexpr size_t kHwChannelAccelOff  = 0x38u;
constexpr size_t kVcnChannelTtlOff   = 0x140u;
constexpr size_t kHwObjGartPtrOff    = 0x378u;

mach_vm_address_t gOrgPowerGateVcn     = 0;
mach_vm_address_t gOrgFillVmMmhub211   = 0;
mach_vm_address_t gOrgFillVmMmhub210   = 0;
mach_vm_address_t gOrgFillVmMmhub200   = 0;
mach_vm_address_t gOrgWaitForStamp     = 0;
mach_vm_address_t gOrgVcn2DecCommitIb  = 0;
mach_vm_address_t gOrgVcn3UniCommitIb  = 0;
HwGartAddFn       gFnHwGartAdd         = nullptr;
HwGartRemoveFn    gFnHwGartRemove      = nullptr;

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

bool isOwnedVcnChannel(void *channel) {
    if (!channel || GapuPciOwner::isGlobalCoreFailed()) {
        return false;
    }
    auto *base = static_cast<uint8_t *>(channel);
    void *hwObj = *reinterpret_cast<void **>(base + kHwChannelHwObjOff);
    if (hwObj) {
        if (GapuDeviceRecord *rec = GapuPciOwner::findByHw(hwObj)) {
            return !rec->coreFailed;
        }
    }
    void *accelObj = *reinterpret_cast<void **>(base + kHwChannelAccelOff);
    if (accelObj) {
        if (GapuDeviceRecord *rec = GapuPciOwner::findByAccel(accelObj)) {
            return !rec->coreFailed;
        }
    }
    void *ttlObj = *reinterpret_cast<void **>(base + kVcnChannelTtlOff);
    if (ttlObj) {
        if (GapuDeviceRecord *rec = GapuPciOwner::findByTtlServices(ttlObj)) {
            return !rec->coreFailed;
        }
    }
    return false;
}

uint32_t commitVcnIbSerialized(void *channel, void *submitInfo, mach_vm_address_t origAddr) {
    auto orig = reinterpret_cast<VcnCommitIbFn>(origAddr);
    if (!gVcnLock || !isOwnedVcnChannel(channel)) {
        return orig(channel, submitInfo);
    }
    // Serialize Apple AMDRadeonVADriver2 (H.264/HEVC) VCN ring submission with
    // AMDGarnetAPUVcnUserClient (AV1/VP9) RBC save/switch/restore under gVcnLock.
    // Verified in 25G332 disassembly: commitIndirectCommandBuffer calls only TTL
    // query/build/submitFrame (ring memcpy + WPTR/doorbell), never PowerGateVcn.
    IOLockLock(gVcnLock);
    uint32_t rc = orig(channel, submitInfo);
    IOLockUnlock(gVcnLock);
    return rc;
}

uint32_t hookVcn2DecCommitIb(void *channel, void *submitInfo) {
    return commitVcnIbSerialized(channel, submitInfo, gOrgVcn2DecCommitIb);
}

uint32_t hookVcn3UnifiedCommitIb(void *channel, void *submitInfo) {
    return commitVcnIbSerialized(channel, submitInfo, gOrgVcn3UniCommitIb);
}

void *resolveHwGart(const GapuDeviceRecord &rec) {
    if (!rec.hwObj) {
        return nullptr;
    }
    return *reinterpret_cast<void **>(static_cast<uint8_t *>(rec.hwObj) + kHwObjGartPtrOff);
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
        {
            "__ZN32AMDRadeonX6000_AMDVCN2DecChannel27commitIndirectCommandBufferEP30AMD_SUBMIT_COMMAND_BUFFER_INFO",
            reinterpret_cast<mach_vm_address_t>(hookVcn2DecCommitIb),
            &gOrgVcn2DecCommitIb, nullptr, nullptr, 0, GapuHookTier::Optional, "vcn3-submit"
        },
        {
            "__ZN36AMDRadeonX6000_AMDVCN3UnifiedChannel27commitIndirectCommandBufferEP30AMD_SUBMIT_COMMAND_BUFFER_INFO",
            reinterpret_cast<mach_vm_address_t>(hookVcn3UnifiedCommitIb),
            &gOrgVcn3UniCommitIb, nullptr, nullptr, 0, GapuHookTier::Optional, "vcn3-submit"
        },
    };
    GapuResolveSummary summary {};
    bool ok = GapuResolver::applyHooks(patcher, x6000Index, specs, arrsize(specs), &summary);

    // Resolve AMDRadeonX6000_AMDHWGart::{add,remove} (symbol lookup only, 0 trampoline bytes)
    // for MMHUB VMID 0 GART fallback when MMMC_VM_AGP is disabled.
    patcher.clearError();
    mach_vm_address_t addSym = patcher.solveSymbol(
        x6000Index,
        "__ZN24AMDRadeonX6000_AMDHWGart3addEP18IOMemoryDescriptorPyj15_eOP_ORIGINATOR9_eOP_TYPEbb");
    patcher.clearError();
    mach_vm_address_t remSym = patcher.solveSymbol(
        x6000Index,
        "__ZN24AMDRadeonX6000_AMDHWGart6removeEP18IOMemoryDescriptory");
    patcher.clearError();

    if (addSym && remSym) {
        gFnHwGartAdd    = reinterpret_cast<HwGartAddFn>(addSym);
        gFnHwGartRemove = reinterpret_cast<HwGartRemoveFn>(remSym);
        SYSLOG("gapu", "[vcn3] resolved AMDHWGart::{add,remove} for VMID 0 GART fallback");
    } else {
        gFnHwGartAdd    = nullptr;
        gFnHwGartRemove = nullptr;
        SYSLOG("gapu", "[vcn3] AMDHWGart::{add,remove} unavailable (will require active MMMC_VM_AGP)");
    }

    return ok;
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

    __atomic_add_fetch(&gMediaExtActiveRefs, 1u, __ATOMIC_RELEASE);
    return true;
}

void releaseHardwareAfterDecode(GapuDeviceRecord &rec) {
    // Caller must hold lockVcn().
    if (!gVcnLock) {
        return;
    }
    uint32_t cur = __atomic_load_n(&gMediaExtActiveRefs, __ATOMIC_ACQUIRE);
    if (cur > 0u) {
        __atomic_sub_fetch(&gMediaExtActiveRefs, 1u, __ATOMIC_RELEASE);
    }
    if (__atomic_load_n(&gMediaExtActiveRefs, __ATOMIC_ACQUIRE) == 0u && !gAppleGvaUngated) {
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

bool isMediaExtActive() {
    return __atomic_load_n(&gMediaExtActiveRefs, __ATOMIC_ACQUIRE) > 0u;
}

bool mapBufferToVmid0Gart(GapuDeviceRecord   &rec,
                          IOMemoryDescriptor *desc,
                          bool                readOnly,
                          uint64_t           *outGpuMcAddr) {
    if (outGpuMcAddr) {
        *outGpuMcAddr = 0u;
    }
    if (!desc || !outGpuMcAddr || !gFnHwGartAdd || !gFnHwGartRemove) {
        return false;
    }
    void *gart = resolveHwGart(rec);
    if (!gart) {
        return false;
    }

    uint64_t mcAddr = 0u;
    // Verified 25G332 AMDHWGart::add arg8: false -> flags=3 (R/W), true -> flags=1 (R/O).
    bool ok = gFnHwGartAdd(gart, desc, &mcAddr, 4096u, 0u, 0u, true, readOnly);
    if (!ok || mcAddr == 0u || (mcAddr & ~GAPU_VCN_GPU_MC_ADDR_MASK) != 0u) {
        if (ok && mcAddr != 0u) {
            gFnHwGartRemove(gart, desc, mcAddr);
        }
        return false;
    }

    *outGpuMcAddr = mcAddr;
    return true;
}

void unmapBufferFromVmid0Gart(GapuDeviceRecord   &rec,
                              IOMemoryDescriptor *desc,
                              uint64_t            gpuMcAddr) {
    if (!desc || gpuMcAddr == 0u || !gFnHwGartRemove) {
        return;
    }
    void *gart = resolveHwGart(rec);
    if (!gart) {
        return;
    }
    gFnHwGartRemove(gart, desc, gpuMcAddr);
}

} // namespace GapuVcn3
