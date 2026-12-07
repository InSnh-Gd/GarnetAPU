// SPDX-License-Identifier: MIT
#include "igpu_identity.hpp"

#include "display/fb_latebind.hpp"
#include "gapu_contract.h"
#include "hw_ip/ip_discovery.hpp"
#include "hw_ip/psp13.hpp"
#include "mem/shared_ram.hpp"
#include "mem/vtrim.hpp"
#include "mode_policy.hpp"
#include "pci_owner.hpp"
#include "resolver.hpp"
#include "umd/cs_patch.hpp"
#include "vcn/vcn3.hpp"

#include <Headers/kern_util.hpp>
#include <IOKit/pci/IOPCIDevice.h>
#include <sys/sysctl.h>

namespace {

constexpr uint32_t kAccelConfigLowPowerBit = 0x400u;

// Verified Tahoe 25G332 AMDRadeonX6000_AMDGraphicsAccelerator::createHWInterface returns IAMDHWInterface*.
using CreateHwIfaceFn       = void *(*)(void *accel, IOPCIDevice *pci);
using PopulateAccelConfigFn = void (*)(void *accel, void *ioAccelConfig);

mach_vm_address_t gOrgCreateHwIface       = 0;
mach_vm_address_t gOrgPopulateAccelConfig = 0;
bool              gSysctlsRegistered      = false;

void *hookCreateHwInterface(void *accel, IOPCIDevice *pci) {
    auto orig = reinterpret_cast<CreateHwIfaceFn>(gOrgCreateHwIface);
    GapuDeviceRecord *rec = GapuPciOwner::findByPci(pci);
    if (!rec) {
        return orig(accel, pci);
    }

    if (!rec->propertiesPublished) {
        GapuPciOwner::finalizeMatchedDevice(*rec);
    }
    if (rec->coreFailed || GapuPciOwner::isGlobalCoreFailed()) {
        SYSLOG("gapu", "[accel] fail-closed: skipping createHWInterface on disabled 610M");
        return nullptr;
    }

    // Bounded 2-second barrier ensuring AMDRadeonX6000HWLibs hooks finished routing first.
    if (!GapuModePolicy::waitForHWLibsReady(2000u)) {
        GapuPciOwner::markDeviceCoreFailed(*rec);
        if (rec->pci) {
            rec->pci->setProperty(GAPU_PROP_STATUS, "hwlibs-barrier-failed");
        }
        IOLog("GarnetAPU: createHWInterface aborted (hwlibs barrier timeout)\n");
        return nullptr;
    }

    GapuPciOwner::bindAccel(pci, accel);
    GapuIpDiscovery::enterOwnedScope(rec);
    void *hwIface = orig(accel, pci);
    GapuIpDiscovery::leaveOwnedScope();

    IOLog("GarnetAPU: createHWInterface hw=%d\n", hwIface ? 1 : 0);
    if (hwIface != nullptr) {
        GapuPciOwner::bindHw(rec, hwIface);
        GapuPciOwner::syncGvaProperties(*rec);
        GapuVtrim::startBackgroundTimer();
    }
    return hwIface;
}

void hookPopulateAccelConfig(void *accel, void *ioAccelConfig) {
    // Verified Tahoe 25G332 populateAccelConfig prologue begins with `test %rsi,%rsi; je ret`.
    // Lilu copies that relative je verbatim into its trampoline without relocation; guard NULL
    // here so the broken trampoline branch is never taken (matches original `ret` behavior).
    if (!ioAccelConfig) {
        return;
    }
    auto orig = reinterpret_cast<PopulateAccelConfigFn>(gOrgPopulateAccelConfig);
    orig(accel, ioAccelConfig);

    GapuDeviceRecord *rec = GapuPciOwner::findByAccel(accel);
    if (!rec || rec->coreFailed || GapuPciOwner::isGlobalCoreFailed()) {
        return;
    }

    // Verified Tahoe 25G332 populateAccelConfig writes configBits at +0x08.
    // Bit 0x400 exposes MTLDevice.isLowPower = YES (while Mode 1 "headless" natively sets 0x800).
    auto *bytes = static_cast<uint8_t *>(ioAccelConfig);
    auto *configBits = reinterpret_cast<uint32_t *>(bytes + 0x08);
    *configBits |= kAccelConfigLowPowerBit;
    GapuPciOwner::syncGvaProperties(*rec);
}

int sysctlVcnBoostHandler(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req) {
    (void)oidp;
    (void)arg1;
    (void)arg2;
    int val = GapuVcn3::getVcnBoostMode();
    int err = sysctl_handle_int(oidp, &val, 0, req);
    if (err == 0 && req->newptr != USER_ADDR_NULL) {
        (void)GapuVcn3::setVcnBoostMode(val);
    }
    return err;
}

int sysctlStatusHandler(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req) {
    (void)oidp;
    (void)arg1;
    (void)arg2;
    char buf[320];
    char pspDiag[96];
    GapuPsp13::formatDiag(pspDiag, sizeof(pspDiag));
    GapuDeviceRecord *rec = GapuPciOwner::getPrimaryDevice();
    snprintf(buf, sizeof(buf),
             "owned=%zu failed=%d mode=%d psp=%s gfxoff=%s hwlibs=%d fblb=%d hw=%d ttl=0x%x vcn=%d boost=%d wired_mb=%llu objs=%zu umd_pages=%llu %s",
             GapuPciOwner::getOwnedDeviceCount(),
             GapuPciOwner::isGlobalCoreFailed() ? 1 : 0,
             rec ? static_cast<int>(rec->mode) : 0,
             GapuModePolicy::config().pspAppleFallback ? "apple" : "native",
             GapuModePolicy::config().noGfxOff ? "clamp" : "allow",
             GapuModePolicy::getHWLibsState(),
             GapuFbLateBind::getDiagState(),
             (rec && rec->hwObj != nullptr) ? 1 : 0,
             rec ? rec->ttlInitRc : 0u,
             rec ? (rec->vcnHealthy ? 1 : 0) : 0,
             GapuVcn3::getVcnBoostMode(),
             static_cast<unsigned long long>(GapuSharedRam::getWiredSysmemBytes() >> 20),
             GapuSharedRam::getWiredObjectCount(),
             static_cast<unsigned long long>(GapuCsPatch::getPatchedPageCount()),
             pspDiag);
    return sysctl_handle_string(oidp, buf, sizeof(buf), req);
}

SYSCTL_PROC(_debug, OID_AUTO, gapu_vcnboost,
            CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
            nullptr, 0, sysctlVcnBoostHandler, "I",
            "GarnetAPU VCN clock boost mode (0=off, 1=auto 3s decay, 2=always)");

SYSCTL_PROC(_debug, OID_AUTO, gapu_status,
            CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            nullptr, 0, sysctlStatusHandler, "A",
            "GarnetAPU runtime status summary");

} // namespace

namespace GapuIgpuIdentity {

bool installX6000Hooks(KernelPatcher &patcher, size_t x6000Index) {
    const GapuHookSpec specs[] = {
        {
            "__ZN37AMDRadeonX6000_AMDGraphicsAccelerator17createHWInterfaceEP11IOPCIDevice",
            reinterpret_cast<mach_vm_address_t>(hookCreateHwInterface),
            &gOrgCreateHwIface, nullptr, nullptr, 0, GapuHookTier::Core, "accel"
        },
        {
            "__ZN37AMDRadeonX6000_AMDGraphicsAccelerator19populateAccelConfigEP13IOAccelConfig",
            reinterpret_cast<mach_vm_address_t>(hookPopulateAccelConfig),
            &gOrgPopulateAccelConfig, nullptr, nullptr, 0, GapuHookTier::Optional, "igpu"
        },
    };
    GapuResolveSummary summary {};
    return GapuResolver::applyHooks(patcher, x6000Index, specs, arrsize(specs), &summary);
}

void registerSysctls() {
    if (gSysctlsRegistered) {
        return;
    }
    sysctl_register_oid(&sysctl__debug_gapu_vcnboost);
    sysctl_register_oid(&sysctl__debug_gapu_status);
    gSysctlsRegistered = true;
}

} // namespace GapuIgpuIdentity
