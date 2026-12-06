// SPDX-License-Identifier: MIT
#include "ip_discovery.hpp"

#include "gapu_contract.h"
#include "gapu_ip_norm.h"
#include "gapu_ipdisc.h"
#include "mode_policy.hpp"
#include "resolver.hpp"

#include <Headers/kern_util.hpp>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <kern/thread.h>
#include <libkern/c++/OSBoolean.h>
#include <string.h>

namespace {

struct ThreadScopeSlot {
    thread_t          tid;
    GapuDeviceRecord *rec;
    uint32_t          depth;
};

constexpr size_t kMaxScopeSlots = 8;
IOLock          *gScopeLock = nullptr;
ThreadScopeSlot  gScopes[kMaxScopeSlots];

using GcGetHwVersionFn    = uint32_t (*)(const uint32_t *ver3);
using IpiGetDiscInfoFn    = void *(*)(void *ipiCtx, uint32_t hwId);
using CreateTtlIfaceFn    = void *(*)(void *self, IOPCIDevice *pci);
using GetMatchPropertyFn  = const char *(*)(void *self);
using WranglerProbeFn     = IOService *(*)(IOService *self, IOService *provider, SInt32 *score);
using AppleFbStartFn      = bool (*)(IOService *self, IOService *provider);

mach_vm_address_t gOrgGcGetHwVersion   = 0;
mach_vm_address_t gOrgIpiGetDiscInfo   = 0;
mach_vm_address_t gOrgCreateTtlIface   = 0;
mach_vm_address_t gOrgGetMatchProperty = 0;
mach_vm_address_t gOrgWranglerProbe    = 0;
mach_vm_address_t gOrgAppleFbStart     = 0;

bool isProviderOwnedByGarnetApu(IOService *provider) {
    if (!provider) {
        return false;
    }
    if (auto *pci = OSDynamicCast(IOPCIDevice, provider)) {
        if (GapuPciOwner::findByPci(pci) != nullptr) {
            return true;
        }
    }
    if (OSObject *prop = provider->copyProperty(GAPU_PROP_OWNER)) {
        bool owned = (prop == kOSBooleanTrue);
        prop->release();
        if (owned) {
            return true;
        }
    }
    // Check parent in case AmdRadeonFramebuffer attaches to an intermediate child.
    if (IORegistryEntry *parent = provider->getParentEntry(gIOServicePlane)) {
        if (OSObject *prop = parent->copyProperty(GAPU_PROP_OWNER)) {
            bool owned = (prop == kOSBooleanTrue);
            prop->release();
            if (owned) {
                return true;
            }
        }
    }
    return false;
}

uint32_t hookGcGetHwVersion(const uint32_t *ver3) {
    auto orig = reinterpret_cast<GcGetHwVersionFn>(gOrgGcGetHwVersion);
    uint32_t raw = orig(ver3);
    if (GapuIpDiscovery::currentOwnedDevice() != nullptr) {
        return gapu_normalize_gc_hw_version(raw);
    }
    return raw;
}

void *hookIpiGetDiscoveryInfo(void *ipiCtx, uint32_t hwId) {
    auto orig = reinterpret_cast<IpiGetDiscInfoFn>(gOrgIpiGetDiscInfo);
    void *entry = orig(ipiCtx, hwId);
    if (!entry) {
        return nullptr;
    }

    GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice();
    if (!rec) {
        return entry;
    }

    // Normalize GC/SDMA/MMHUB/VCN version fields in-place when Apple reads HWLibs IP entry.
    // Layout starts with (hw_id, instance, ..., major, minor, rev) — rewrite only known 610M tuples.
    auto *u32 = static_cast<uint32_t *>(entry);
    uint8_t maj = static_cast<uint8_t>(u32[0] & 0xFFu);
    uint8_t min = static_cast<uint8_t>(u32[1] & 0xFFu);
    uint8_t rev = static_cast<uint8_t>(u32[2] & 0xFFu);
    if (gapu_normalize_ip_version(static_cast<uint16_t>(hwId), &maj, &min, &rev)) {
        u32[0] = maj;
        u32[1] = min;
        u32[2] = rev;
    }
    return entry;
}

void *hookCreateTtlInterface(void *self, IOPCIDevice *pci) {
    auto orig = reinterpret_cast<CreateTtlIfaceFn>(gOrgCreateTtlIface);
    GapuDeviceRecord *rec = GapuPciOwner::findByPci(pci);
    if (!rec) {
        return orig(self, pci);
    }
    if (!rec->propertiesPublished) {
        GapuPciOwner::finalizeMatchedDevice(*rec);
    }
    if (rec->coreFailed || GapuPciOwner::isGlobalCoreFailed()) {
        return nullptr;
    }
    GapuIpDiscovery::enterOwnedScope(rec);
    void *res = orig(self, pci);
    GapuIpDiscovery::leaveOwnedScope();
    return res;
}

const char *hookGetMatchProperty(void *self) {
    auto orig = reinterpret_cast<GetMatchPropertyFn>(gOrgGetMatchProperty);
    return orig(self);
}

IOService *hookWranglerProbe(IOService *self, IOService *provider, SInt32 *score) {
    if (isProviderOwnedByGarnetApu(provider)) {
        SYSLOG("gapu", "[fb-decline] declining Apple AmdGpuWrangler on owned 610M device");
        return nullptr;
    }
    auto orig = reinterpret_cast<WranglerProbeFn>(gOrgWranglerProbe);
    return orig(self, provider, score);
}

bool hookAppleFbStart(IOService *self, IOService *provider) {
    if (isProviderOwnedByGarnetApu(provider)) {
        SYSLOG("gapu", "[fb-decline] declining Apple AmdRadeonFramebuffer on owned 610M device");
        return false;
    }
    auto orig = reinterpret_cast<AppleFbStartFn>(gOrgAppleFbStart);
    return orig(self, provider);
}

} // namespace

namespace GapuIpDiscovery {

bool init() {
    gScopeLock = IOLockAlloc();
    memset(gScopes, 0, sizeof(gScopes));
    return gScopeLock != nullptr;
}

void enterOwnedScope(GapuDeviceRecord *rec) {
    if (!gScopeLock || !rec) {
        return;
    }
    thread_t cur = current_thread();
    IOLockLock(gScopeLock);
    for (size_t i = 0; i < kMaxScopeSlots; ++i) {
        if (gScopes[i].tid == cur) {
            gScopes[i].rec = rec;
            gScopes[i].depth++;
            IOLockUnlock(gScopeLock);
            return;
        }
    }
    for (size_t i = 0; i < kMaxScopeSlots; ++i) {
        if (gScopes[i].depth == 0) {
            gScopes[i].tid   = cur;
            gScopes[i].rec   = rec;
            gScopes[i].depth = 1;
            break;
        }
    }
    IOLockUnlock(gScopeLock);
}

void leaveOwnedScope() {
    if (!gScopeLock) {
        return;
    }
    thread_t cur = current_thread();
    IOLockLock(gScopeLock);
    for (size_t i = 0; i < kMaxScopeSlots; ++i) {
        if (gScopes[i].tid == cur && gScopes[i].depth > 0) {
            gScopes[i].depth--;
            if (gScopes[i].depth == 0) {
                gScopes[i].tid = nullptr;
                gScopes[i].rec = nullptr;
            }
            break;
        }
    }
    IOLockUnlock(gScopeLock);
}

GapuDeviceRecord *currentOwnedDevice() {
    if (!gScopeLock) {
        return nullptr;
    }
    thread_t cur = current_thread();
    IOLockLock(gScopeLock);
    for (size_t i = 0; i < kMaxScopeSlots; ++i) {
        if (gScopes[i].tid == cur && gScopes[i].depth > 0) {
            GapuDeviceRecord *hit = gScopes[i].rec;
            IOLockUnlock(gScopeLock);
            return hit;
        }
    }
    IOLockUnlock(gScopeLock);

    // Safe single-AMD-GPU fallback for deferred HWLibs callbacks when no Apple Navi 2x dGPU coexists.
    if (!GapuPciOwner::hasAppleNavi2xDgpu() && GapuPciOwner::getOwnedDeviceCount() == 1) {
        return GapuPciOwner::getPrimaryDevice();
    }
    return nullptr;
}

bool installHWLibsHooks(KernelPatcher &patcher, size_t hwLibsIndex) {
    const GapuHookSpec specs[] = {
        {
            "_gc_get_hw_version",
            reinterpret_cast<mach_vm_address_t>(hookGcGetHwVersion),
            &gOrgGcGetHwVersion, nullptr, nullptr, 0, GapuHookTier::Core, "ipdisc"
        },
        {
            "_IpiGetDiscoveryInfo",
            reinterpret_cast<mach_vm_address_t>(hookIpiGetDiscoveryInfo),
            &gOrgIpiGetDiscInfo, nullptr, nullptr, 0, GapuHookTier::Core, "ipdisc"
        },
    };
    GapuResolveSummary summary {};
    return GapuResolver::applyHooks(patcher, hwLibsIndex, specs, arrsize(specs), &summary);
}

bool installHWServicesHooks(KernelPatcher &patcher, size_t hwServicesIndex) {
    const GapuHookSpec specs[] = {
        {
            "__ZN38AMDRadeonX6000_AMDRadeonHWServicesSWIP18createTtlInterfaceEP11IOPCIDevice",
            reinterpret_cast<mach_vm_address_t>(hookCreateTtlInterface),
            &gOrgCreateTtlIface, nullptr, nullptr, 0, GapuHookTier::Core, "hwservices"
        },
        {
            "__ZN38AMDRadeonX6000_AMDRadeonHWServicesNavi16getMatchPropertyEv",
            reinterpret_cast<mach_vm_address_t>(hookGetMatchProperty),
            &gOrgGetMatchProperty, nullptr, nullptr, 0, GapuHookTier::Optional, "hwservices"
        },
    };
    GapuResolveSummary summary {};
    return GapuResolver::applyHooks(patcher, hwServicesIndex, specs, arrsize(specs), &summary);
}

bool installAppleFramebufferDeclineHooks(KernelPatcher &patcher, size_t appleFbIndex) {
    const GapuHookSpec specs[] = {
        {
            "__ZN29AMDRadeonX6000_AmdGpuWrangler5probeEP9IOServicePi",
            reinterpret_cast<mach_vm_address_t>(hookWranglerProbe),
            &gOrgWranglerProbe, nullptr, nullptr, 0, GapuHookTier::Core, "fb-decline"
        },
        {
            "__ZN35AMDRadeonX6000_AmdRadeonFramebuffer5startEP9IOService",
            reinterpret_cast<mach_vm_address_t>(hookAppleFbStart),
            &gOrgAppleFbStart, nullptr, nullptr, 0, GapuHookTier::Core, "fb-decline"
        },
    };
    GapuResolveSummary summary {};
    return GapuResolver::applyHooks(patcher, appleFbIndex, specs, arrsize(specs), &summary);
}

} // namespace GapuIpDiscovery
