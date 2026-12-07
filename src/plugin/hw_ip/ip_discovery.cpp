// SPDX-License-Identifier: MIT
#include "ip_discovery.hpp"

#include "gapu_abi_probe.h"
#include "gapu_contract.h"
#include "gapu_ip_norm.h"
#include "gapu_ipdisc.h"
#include "ih52_icm.hpp"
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

using GcGetHwVersionFn         = uint32_t (*)(const uint32_t *ver3);
using CreateDiscTblFn          = uint32_t (*)(void *ipConfig);
using TtlInitializeFn          = IOReturn (*)(void *ttlServices, void *input);
using TtlSetRevIdFn            = bool (*)(void *ttl, uint32_t revId);
using TtlSetDeviceCapabilityFn = bool (*)(void *ttl, uint64_t devId, uint64_t intRev, uint64_t extRev);
using CreateTtlIfaceFn         = void *(*)(void *self, IOPCIDevice *pci);
using WranglerProbeFn          = IOService *(*)(IOService *self, IOService *provider, SInt32 *score);
using AppleFbStartFn           = bool (*)(IOService *self, IOService *provider);

mach_vm_address_t gOrgGcGetHwVersion         = 0;
mach_vm_address_t gOrgCreateDiscTbl          = 0;
mach_vm_address_t gOrgTtlInitialize          = 0;
mach_vm_address_t gOrgTtlSetIntRevId         = 0;
mach_vm_address_t gOrgTtlSetExtRevId         = 0;
mach_vm_address_t gOrgTtlSetDeviceCapability = 0;
mach_vm_address_t gOrgCreateTtlIface         = 0;
mach_vm_address_t gOrgWranglerProbe          = 0;
mach_vm_address_t gOrgAppleFbStart           = 0;

// Verified Tahoe 25G332 AMDRadeonX6000HWLibs AmdTtlServices::icmRegisterInterrupt /
// icmUnregisterInterrupt callback table at AmdTtlServices + probed offset (+0x578 on 25G332).
// Wired to GapuIh52Icm (real MIT IH 5.2 hardware ICM, or stub fallback on -gapunoih).
uint32_t               gTtlIcmOffset = 0u;
gapu_ipconfig_layout_t gIpCfgLayout {};

bool isProviderOwnedByGarnetApu(IOService *provider) {
    if (!provider || GapuPciOwner::isGlobalCoreFailed()) {
        return false;
    }
    if (auto *pci = OSDynamicCast(IOPCIDevice, provider)) {
        if (GapuDeviceRecord *rec = GapuPciOwner::findByPci(pci)) {
            if (!rec->coreFailed) {
                return true;
            }
            return false;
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

uint32_t hookCreateDiscoveryTbl(void *ipConfig) {
    auto orig = reinterpret_cast<CreateDiscTblFn>(gOrgCreateDiscTbl);
    uint32_t rc = orig(ipConfig);
    GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice();
    if (!rec) {
        return rc;
    }
    if (rc != 0u || !ipConfig) {
        IOLog("GarnetAPU: ipdisc orig failed rc=%u\n", rc);
        return rc;
    }

    // Layout dynamically extracted from _ipconfig_get_ip_discovery_info at HWLibs load time
    // (on Tahoe 25G332: +0x1c numSlots, +0x20 + s*0x260, inst stride 0x3c).
    if (gIpCfgLayout.slot_stride == 0u) {
        return rc;
    }
    auto *base = static_cast<uint8_t *>(ipConfig);
    uint32_t numSlots = *reinterpret_cast<const uint32_t *>(base + gIpCfgLayout.num_slots_off);
    if (numSlots > 24u) {
        numSlots = 24u;
    }

    uint32_t rewritten = 0u;
    for (uint32_t s = 0u; s < numSlots; ++s) {
        uint8_t *slot = base + gIpCfgLayout.array_start_off +
                        static_cast<size_t>(s) * gIpCfgLayout.slot_stride;
        uint32_t appleBlock = *reinterpret_cast<const uint32_t *>(slot + 0x00);
        uint16_t amdHwid = gapu_apple_hwblock_to_hwid(appleBlock);
        if (amdHwid == 0u) {
            continue;
        }
        uint32_t numInst = *reinterpret_cast<const uint32_t *>(slot + 0x04);
        const uint32_t maxInst = (gIpCfgLayout.slot_stride > 0x08u)
                                     ? static_cast<uint32_t>((gIpCfgLayout.slot_stride - 0x08u) / 0x3cu)
                                     : 0u;
        if (numInst > maxInst) {
            numInst = maxInst;
        }
        for (uint32_t i = 0u; i < numInst; ++i) {
            auto *ver = reinterpret_cast<uint32_t *>(slot + 0x08 + static_cast<size_t>(i) * 0x3cu);
            uint8_t maj = static_cast<uint8_t>(ver[0] & 0xFFu);
            uint8_t min = static_cast<uint8_t>(ver[1] & 0xFFu);
            uint8_t rev = static_cast<uint8_t>(ver[2] & 0xFFu);
            if (gapu_normalize_ip_version(amdHwid, &maj, &min, &rev)) {
                ver[0] = maj;
                ver[1] = min;
                ver[2] = rev;
                rewritten++;
            }
        }
    }

    IOLog("GarnetAPU: ipdisc normalized=%u slots=%u\n", rewritten, numSlots);
    SYSLOG("gapu", "[ipdisc] normalized %u APU IP Discovery entries across %u slots",
           rewritten, numSlots);
    return rc;
}

bool hookTtlSetInternalRevisionId(void *ttl, uint32_t intRev) {
    auto orig = reinterpret_cast<TtlSetRevIdFn>(gOrgTtlSetIntRevId);
    if (GapuIpDiscovery::currentOwnedDevice() != nullptr) {
        // Navi 23 _DeviceCapabilityTbl requires internal revision ID 0 (A0 silicon).
        return orig(ttl, 0u);
    }
    return orig(ttl, intRev);
}

bool hookTtlSetExternalRevisionId(void *ttl, uint32_t extRev) {
    auto orig = reinterpret_cast<TtlSetRevIdFn>(gOrgTtlSetExtRevId);
    if (GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice()) {
        if (rec->profile) {
            return orig(ttl, rec->profile->spoof_rev_id);
        }
    }
    return orig(ttl, extRev);
}

bool hookTtlSetDeviceCapabilityEntry(void *ttl, uint64_t devId, uint64_t intRev, uint64_t extRev) {
    auto orig = reinterpret_cast<TtlSetDeviceCapabilityFn>(gOrgTtlSetDeviceCapability);
    if (GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice()) {
        if (rec->profile) {
            IOLog("GarnetAPU: ttlSetDeviceCapabilityEntry raw=(0x%llx,0x%llx,0x%llx) -> (0x%x,0x0,0x%x)\n",
                  static_cast<unsigned long long>(devId),
                  static_cast<unsigned long long>(intRev),
                  static_cast<unsigned long long>(extRev),
                  static_cast<unsigned>(rec->profile->spoof_device_id),
                  static_cast<unsigned>(rec->profile->spoof_rev_id));
            return orig(ttl,
                        static_cast<uint64_t>(rec->profile->spoof_device_id),
                        0ULL,
                        static_cast<uint64_t>(rec->profile->spoof_rev_id));
        }
    }
    return orig(ttl, devId, intRev, extRev);
}

IOReturn hookTtlInitialize(void *ttlServices, void *input) {
    auto orig = reinterpret_cast<TtlInitializeFn>(gOrgTtlInitialize);
    GapuDeviceRecord *rec = GapuPciOwner::findByTtlServices(ttlServices);
    if (!rec) {
        rec = GapuIpDiscovery::currentOwnedDevice();
    }
    if (!rec) {
        return orig(ttlServices, input);
    }

    if (ttlServices != nullptr && input != nullptr && gTtlIcmOffset != 0u) {
        // Start real MIT IH 5.2 hardware ICM (or stub fallback under -gapunoih) before TTL registers IRQs.
        (void)GapuIh52Icm::startForDevice(*rec);
        // input+0x10 is icmCallbacks (NULL from Accel); ttlServices+gTtlIcmOffset must be non-NULL.
        auto *inIcm = *reinterpret_cast<void *const *>(static_cast<const uint8_t *>(input) + 0x10);
        auto **svcIcm = reinterpret_cast<void **>(static_cast<uint8_t *>(ttlServices) + gTtlIcmOffset);
        if (inIcm == nullptr && *svcIcm == nullptr) {
            *svcIcm = GapuIh52Icm::getIcmCallbacks(rec);
        }
    }

    GapuIpDiscovery::enterOwnedScope(rec);
    IOReturn rc = orig(ttlServices, input);
    GapuIpDiscovery::leaveOwnedScope();
    rec->ttlInitRc = static_cast<uint32_t>(rc);
    IOLog("GarnetAPU: ttl initialize rc=0x%x\n", static_cast<unsigned>(rc));
    return rc;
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
    if (res != nullptr) {
        GapuPciOwner::bindTtlServices(rec, res);
    }
    return res;
}

IOService *hookWranglerProbe(IOService *self, IOService *provider, SInt32 *score) {
    auto orig = reinterpret_cast<WranglerProbeFn>(gOrgWranglerProbe);
    if (auto *pci = OSDynamicCast(IOPCIDevice, provider)) {
        if (GapuDeviceRecord *rec = GapuPciOwner::findByPci(pci)) {
            // Ensure LoadAccelerator / LoadHWServices / AAPL,iokit-ignore-ndrv are published
            // before declining Apple's AmdGpuWrangler, preventing matching deadlock.
            if (!rec->propertiesPublished) {
                GapuPciOwner::finalizeMatchedDevice(*rec);
            }
            if (rec->coreFailed) {
                return orig(self, provider, score);
            }
            SYSLOG("gapu", "[fb-decline] declining Apple AmdGpuWrangler on owned 610M device");
            return nullptr;
        }
    }
    if (isProviderOwnedByGarnetApu(provider)) {
        SYSLOG("gapu", "[fb-decline] declining Apple AmdGpuWrangler on owned 610M device");
        return nullptr;
    }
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
    return gScopeLock != nullptr && GapuIh52Icm::init();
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
    // Dynamically probe struct offsets from live HWLibs instructions before routing any hook.
    mach_vm_address_t icmRegAddr = patcher.solveSymbol(
        hwLibsIndex,
        "__ZN14AmdTtlServices20icmRegisterInterruptEPvP29_TtlIcmRegisterInterruptInputP30_TtlIcmRegisterInterruptOutput");
    mach_vm_address_t icmUnregAddr = patcher.solveSymbol(
        hwLibsIndex,
        "__ZN14AmdTtlServices22icmUnregisterInterruptEPvP31_TtlIcmUnregisterInterruptInput");
    mach_vm_address_t ipInfoAddr = patcher.solveSymbol(hwLibsIndex, "_ipconfig_get_ip_discovery_info");
    patcher.clearError();

    if (!icmRegAddr || !icmUnregAddr ||
        !gapu_probe_ttl_icm_offset(reinterpret_cast<const uint8_t *>(icmRegAddr), 96u,
                                   reinterpret_cast<const uint8_t *>(icmUnregAddr), 64u,
                                   &gTtlIcmOffset)) {
        IOLog("GarnetAPU: [ipdisc] failed to probe AmdTtlServices icmCallbacks offset — fail-closed\n");
        return false;
    }
    if (!ipInfoAddr ||
        !gapu_probe_ipconfig_layout(reinterpret_cast<const uint8_t *>(ipInfoAddr), 48u, &gIpCfgLayout)) {
        IOLog("GarnetAPU: [ipdisc] failed to probe ipConfig layout — fail-closed\n");
        return false;
    }
    SYSLOG("gapu", "[ipdisc] probed ABI: ttlIcm=+0x%x ipCfg=(+0x%x,+0x%x,stride=0x%x)",
           gTtlIcmOffset, gIpCfgLayout.num_slots_off, gIpCfgLayout.array_start_off,
           gIpCfgLayout.slot_stride);

    const GapuHookSpec specs[] = {
        {
            "_gc_get_hw_version",
            reinterpret_cast<mach_vm_address_t>(hookGcGetHwVersion),
            &gOrgGcGetHwVersion, nullptr, nullptr, 0, GapuHookTier::Core, "ipdisc"
        },
        {
            "_create_discovery_tbl",
            reinterpret_cast<mach_vm_address_t>(hookCreateDiscoveryTbl),
            &gOrgCreateDiscTbl, nullptr, nullptr, 0, GapuHookTier::Core, "ipdisc"
        },
        {
            "__ZN14AmdTtlServices10initializeEP30_TtlLibraryInitializationInput",
            reinterpret_cast<mach_vm_address_t>(hookTtlInitialize),
            &gOrgTtlInitialize, nullptr, nullptr, 0, GapuHookTier::Core, "ttl-icm"
        },
        {
            "_ttlSetInternalRevisionId",
            reinterpret_cast<mach_vm_address_t>(hookTtlSetInternalRevisionId),
            &gOrgTtlSetIntRevId, nullptr, nullptr, 0, GapuHookTier::Core, "ttl-dev"
        },
        {
            "_ttlSetExternalRevisionId",
            reinterpret_cast<mach_vm_address_t>(hookTtlSetExternalRevisionId),
            &gOrgTtlSetExtRevId, nullptr, nullptr, 0, GapuHookTier::Core, "ttl-dev"
        },
        {
            "_ttlSetDeviceCapabilityEntry",
            reinterpret_cast<mach_vm_address_t>(hookTtlSetDeviceCapabilityEntry),
            &gOrgTtlSetDeviceCapability, nullptr, nullptr, 0, GapuHookTier::Core, "ttl-dev"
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
