// SPDX-License-Identifier: MIT
#include "pci_owner.hpp"

#include "gapu_contract.h"
#include "gapu_ipdisc.h"
#include "mode_policy.hpp"
#include "resolver.hpp"
#include "vbios_vfct.hpp"

#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <IOKit/IORegistryEntry.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <string.h>

namespace {

constexpr uint32_t kRegMmIndexByte      = 0x0000u;
constexpr uint32_t kRegMmDataByte       = 0x0004u;
constexpr uint32_t kRegMmIndexHiByte    = 0x0018u;
constexpr uint32_t kMmIndexVramMask     = 0x80000000u;
constexpr uint32_t kRegRccConfigMemsize = 0x0DE3u;
constexpr uint32_t kRegPcieIndex2Byte   = 0x0038u;
constexpr uint32_t kRegPcieData2Byte    = 0x003Cu;
constexpr size_t   kIpDiscTmrTailOffset = 64u * 1024u;
constexpr size_t   kIpDiscTmrSize       = 10u * 1024u;

IOLock          *gLock = nullptr;
IOLock          *gSmnLock = nullptr;
IONotifier      *gPciNotifier = nullptr;
thread_call_t    gSettleCall = nullptr;
bool             gSettleScheduled = false;
GapuDeviceRecord gDevices[kGapuMaxDevices];
size_t           gDeviceCount = 0;
size_t           gActiveOwnedCount = 0;

bool             gGlobalCoreFailed  = false;
bool             gHasGarnetRdna4    = false;
bool             gHasNvidiaGpu      = false;
bool             gHasAppleNavi2x    = false;
bool             gHasOtherDisplay   = false;

using ExtRead8Fn  = uint8_t  (*)(IOPCIDevice *, IOByteCount);
using ExtRead16Fn = uint16_t (*)(IOPCIDevice *, IOByteCount);
using ExtRead32Fn = uint32_t (*)(IOPCIDevice *, IOByteCount);
using CfgRead8Fn  = uint8_t  (*)(IOPCIDevice *, uint8_t);
using CfgRead16Fn = uint16_t (*)(IOPCIDevice *, uint8_t);
using CfgRead32Fn = uint32_t (*)(IOPCIDevice *, uint8_t);

mach_vm_address_t gOrgExtRead8  = 0;
mach_vm_address_t gOrgExtRead16 = 0;
mach_vm_address_t gOrgExtRead32 = 0;
mach_vm_address_t gOrgCfgRead8  = 0;
mach_vm_address_t gOrgCfgRead16 = 0;
mach_vm_address_t gOrgCfgRead32 = 0;

bool readVramViaMmIndex(GapuDeviceRecord &rec, uint64_t vramByteAddr, uint8_t *dst, size_t len) {
    if (!dst || (len & 3u) != 0u || (vramByteAddr & 3u) != 0u || !GapuPciOwner::ensureMmioMapped(rec)) {
        return false;
    }
    uint32_t savedIdx = 0, savedHi = 0;
    (void)GapuPciOwner::readMmio32(rec, kRegMmIndexByte, &savedIdx);
    (void)GapuPciOwner::readMmio32(rec, kRegMmIndexHiByte, &savedHi);

    uint32_t lastHi = 0xFFFFFFFFu;
    auto *out32 = reinterpret_cast<uint32_t *>(dst);
    const size_t dwords = len / 4u;
    bool ok = true;
    for (size_t i = 0; i < dwords; ++i) {
        const uint64_t pos = vramByteAddr + (static_cast<uint64_t>(i) * 4u);
        const uint32_t lo  = static_cast<uint32_t>(pos & 0x7FFFFFFFu) | kMmIndexVramMask;
        const uint32_t hi  = static_cast<uint32_t>(pos >> 31);
        if (hi != lastHi) {
            if (!GapuPciOwner::writeMmio32(rec, kRegMmIndexHiByte, hi)) {
                ok = false;
                break;
            }
            lastHi = hi;
        }
        if (!GapuPciOwner::writeMmio32(rec, kRegMmIndexByte, lo) ||
            !GapuPciOwner::readMmio32(rec, kRegMmDataByte, &out32[i])) {
            ok = false;
            break;
        }
    }

    (void)GapuPciOwner::writeMmio32(rec, kRegMmIndexHiByte, savedHi);
    (void)GapuPciOwner::writeMmio32(rec, kRegMmIndexByte, savedIdx);
    return ok;
}

void readIpDiscoveryFromBar0(GapuDeviceRecord &rec) {
    if (rec.ipDiscReady || !rec.pci) {
        return;
    }

    IODeviceMemory *bar0 = rec.pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
    if (!bar0) {
        return;
    }
    rec.bar0Phys = static_cast<uint64_t>(bar0->getPhysicalAddress());
    rec.bar0Size = static_cast<uint64_t>(bar0->getLength());

    uint32_t memsizeMB = 0;
    if (GapuPciOwner::readMmio32(rec, kRegRccConfigMemsize * 4u, &memsizeMB)) {
        rec.configMemsizeMB = memsizeMB;
    }

    uint64_t vramBytes = static_cast<uint64_t>(memsizeMB) << 20;
    if (vramBytes == 0) {
        vramBytes = rec.bar0Size;
    }
    if (vramBytes < kIpDiscTmrTailOffset) {
        return;
    }

    auto *buf = static_cast<uint8_t *>(IOMalloc(kIpDiscTmrSize));
    if (!buf) {
        return;
    }
    memset(buf, 0, kIpDiscTmrSize);

    const uint64_t tmrOff = vramBytes - kIpDiscTmrTailOffset;
    bool haveRaw = false;

    // If full UMA fits inside BAR0, map directly; otherwise (e.g. 512 MiB UMA on 256 MiB BAR0)
    // read via MM_INDEX/MM_INDEX_HI/MM_DATA indirect VRAM access (Linux amdgpu_device_vram_access).
    if (tmrOff + kIpDiscTmrSize <= rec.bar0Size) {
        if (IOMemoryMap *tmrMap = bar0->createMappingInTask(
                kernel_task, 0, kIOMapAnywhere | kIOMapWriteCombineCache | kIOMapReadOnly,
                tmrOff, kIpDiscTmrSize)) {
            const auto *src = reinterpret_cast<const volatile uint8_t *>(tmrMap->getVirtualAddress());
            for (size_t i = 0; i < kIpDiscTmrSize; ++i) {
                buf[i] = src[i];
            }
            tmrMap->release();
            haveRaw = true;
        }
    } else {
        haveRaw = readVramViaMmIndex(rec, tmrOff, buf, kIpDiscTmrSize);
    }

    if (haveRaw) {
        gapu_ipdisc_view_t view {};
        if (gapu_ipdisc_parse(buf, kIpDiscTmrSize, &view) == GAPU_IPDISC_OK) {
            gapu_ip_entry_t ip {};
            if (gapu_ipdisc_find_ip(buf, kIpDiscTmrSize, &view, GAPU_HWID_GC, 0, &ip) == GAPU_IPDISC_OK &&
                ip.num_bases > 0) {
                rec.gcSeg0Base = ip.bases[0];
            }
            if (gapu_ipdisc_find_ip(buf, kIpDiscTmrSize, &view, GAPU_HWID_MMHUB, 0, &ip) == GAPU_IPDISC_OK &&
                ip.num_bases > 1) {
                rec.mmhubSeg1Base = ip.bases[1];
            }
            if (gapu_ipdisc_find_ip(buf, kIpDiscTmrSize, &view, GAPU_HWID_SDMA0, 0, &ip) == GAPU_IPDISC_OK &&
                ip.num_bases > 0) {
                rec.sdma0Seg0Base = ip.bases[0];
            }
            if (gapu_ipdisc_find_ip(buf, kIpDiscTmrSize, &view, GAPU_HWID_DMU, 0, &ip) == GAPU_IPDISC_OK &&
                ip.num_bases > 2) {
                rec.dmuSeg2Base = ip.bases[2];
            }
            rec.ipDiscReady = true;
            SYSLOG("gapu", "[pci] IP Discovery cached (off=0x%llx): gc0=0x%x mmhub1=0x%x sdma0=0x%x dmu2=0x%x",
                   static_cast<unsigned long long>(tmrOff),
                   rec.gcSeg0Base, rec.mmhubSeg1Base, rec.sdma0Seg0Base, rec.dmuSeg2Base);
        }
    }
    IOFree(buf, kIpDiscTmrSize);
}

GapuDeviceRecord *inspectOrRegisterPci(IOPCIDevice *pci) {
    if (!pci || !gOrgExtRead32) {
        return nullptr;
    }

    // Fast path: check existing table under lock.
    IOLockLock(gLock);
    for (size_t i = 0; i < gDeviceCount; ++i) {
        if (gDevices[i].pci == pci) {
            GapuDeviceRecord *hit = &gDevices[i];
            IOLockUnlock(gLock);
            return hit;
        }
    }
    IOLockUnlock(gLock);

    // Read real hardware IDs through the original unhooked function.
    auto orig32 = reinterpret_cast<ExtRead32Fn>(gOrgExtRead32);
    const uint32_t idReg    = orig32(pci, kIOPCIConfigVendorID);
    const uint16_t vendorId = static_cast<uint16_t>(idReg & 0xFFFFu);
    const uint16_t deviceId = static_cast<uint16_t>(idReg >> 16);
    if (vendorId == 0xFFFFu || vendorId == 0u) {
        return nullptr;
    }

    const uint32_t classRev  = orig32(pci, kIOPCIConfigRevisionID);
    const uint8_t  revId     = static_cast<uint8_t>(classRev & 0xFFu);
    const uint32_t classCode = classRev >> 8;

    // Classify companion GPUs without ever modifying them.
    if (gapu_is_garnet_rdna4_pci(vendorId, deviceId)) {
        gHasGarnetRdna4 = true;
        return nullptr;
    }
    if (gapu_is_nullmoth_nvidia_pci(vendorId, classCode)) {
        gHasNvidiaGpu = true;
        return nullptr;
    }
    if (gapu_is_apple_navi2x_dgpu_pci(vendorId, deviceId)) {
        gHasAppleNavi2x = true;
        gHasOtherDisplay = true;
        return nullptr;
    }

    const gapu_asic_profile_t *prof = gapu_match_pci_device(vendorId, deviceId, classCode);
    if (!prof) {
        if (((classCode >> 16) & 0xFFu) == GAPU_PCI_CLASS_DISPLAY) {
            gHasOtherDisplay = true;
        }
        return nullptr;
    }

    IOLockLock(gLock);
    for (size_t i = 0; i < gDeviceCount; ++i) {
        if (gDevices[i].pci == pci) {
            GapuDeviceRecord *hit = &gDevices[i];
            IOLockUnlock(gLock);
            return hit;
        }
    }
    if (gDeviceCount >= kGapuMaxDevices) {
        IOLockUnlock(gLock);
        return nullptr;
    }

    GapuDeviceRecord &rec = gDevices[gDeviceCount++];
    memset(&rec, 0, sizeof(rec));
    rec.pci          = pci;
    rec.profile      = prof;
    rec.realVendorId = vendorId;
    rec.realDeviceId = deviceId;
    rec.realRevId    = revId;
    rec.classCode    = classCode;
    rec.bus          = static_cast<uint8_t>(pci->getBusNumber());
    rec.dev          = static_cast<uint8_t>(pci->getDeviceNumber());
    rec.func         = static_cast<uint8_t>(pci->getFunctionNumber());
    rec.spoofArmed   = !GapuModePolicy::shouldDeferEarlyPciSpoof();
    rec.vcnHealthy   = !GapuModePolicy::config().noVcn;
    size_t active = 0;
    for (size_t i = 0; i < gDeviceCount; ++i) {
        if (!gDevices[i].coreFailed) {
            ++active;
        }
    }
    __atomic_store_n(&gActiveOwnedCount, active, __ATOMIC_RELEASE);
    IOLockUnlock(gLock);

    if (rec.spoofArmed) {
        SYSLOG("gapu", "[pci] claimed %s (%04x:%04x rev=%02x @ %02x:%02x.%u) -> spoof %04x rev %02x",
               prof->name, vendorId, deviceId, revId, rec.bus, rec.dev, rec.func,
               prof->spoof_device_id, prof->spoof_rev_id);
    } else {
        SYSLOG("gapu", "[pci] discovered %s (%04x:%04x rev=%02x @ %02x:%02x.%u) — spoof deferred (nmhybrid=%d)",
               prof->name, vendorId, deviceId, revId, rec.bus, rec.dev, rec.func,
               static_cast<int>(GapuModePolicy::config().nmHybridLevel));
    }
    return &rec;
}

uint8_t hookExtRead8(IOPCIDevice *self, IOByteCount offset) {
    auto orig8 = reinterpret_cast<ExtRead8Fn>(gOrgExtRead8);
    uint8_t val = orig8(self, offset);
    if (gGlobalCoreFailed) {
        return val;
    }
    if (offset == kIOPCIConfigRevisionID) {
        if (GapuDeviceRecord *rec = inspectOrRegisterPci(self)) {
            if (!rec->coreFailed && rec->spoofArmed && rec->profile) {
                return rec->profile->spoof_rev_id;
            }
        }
    }
    return val;
}

uint16_t hookExtRead16(IOPCIDevice *self, IOByteCount offset) {
    auto orig16 = reinterpret_cast<ExtRead16Fn>(gOrgExtRead16);
    uint16_t val = orig16(self, offset);
    if (gGlobalCoreFailed) {
        return val;
    }
    if (offset == kIOPCIConfigDeviceID) {
        if (GapuDeviceRecord *rec = inspectOrRegisterPci(self)) {
            if (!rec->coreFailed && rec->spoofArmed && rec->profile) {
                return rec->profile->spoof_device_id;
            }
        }
    }
    return val;
}

uint32_t hookExtRead32(IOPCIDevice *self, IOByteCount offset) {
    auto orig32 = reinterpret_cast<ExtRead32Fn>(gOrgExtRead32);
    uint32_t val = orig32(self, offset);
    if (gGlobalCoreFailed) {
        return val;
    }
    if (offset == kIOPCIConfigVendorID || offset == kIOPCIConfigRevisionID) {
        if (GapuDeviceRecord *rec = inspectOrRegisterPci(self)) {
            if (!rec->coreFailed && rec->spoofArmed && rec->profile) {
                if (offset == kIOPCIConfigVendorID) {
                    return (static_cast<uint32_t>(rec->profile->spoof_device_id) << 16) |
                           static_cast<uint32_t>(rec->realVendorId);
                }
                if (offset == kIOPCIConfigRevisionID) {
                    return (val & 0xFFFFFF00u) | static_cast<uint32_t>(rec->profile->spoof_rev_id);
                }
            }
        }
    }
    return val;
}

uint8_t hookCfgRead8(IOPCIDevice *self, uint8_t offset) {
    auto orig8 = reinterpret_cast<CfgRead8Fn>(gOrgCfgRead8);
    uint8_t val = orig8(self, offset);
    if (gGlobalCoreFailed) {
        return val;
    }
    if (offset == kIOPCIConfigRevisionID) {
        if (GapuDeviceRecord *rec = inspectOrRegisterPci(self)) {
            if (!rec->coreFailed && rec->spoofArmed && rec->profile) {
                return rec->profile->spoof_rev_id;
            }
        }
    }
    return val;
}

uint16_t hookCfgRead16(IOPCIDevice *self, uint8_t offset) {
    auto orig16 = reinterpret_cast<CfgRead16Fn>(gOrgCfgRead16);
    uint16_t val = orig16(self, offset);
    if (gGlobalCoreFailed) {
        return val;
    }
    if (offset == kIOPCIConfigDeviceID) {
        if (GapuDeviceRecord *rec = inspectOrRegisterPci(self)) {
            if (!rec->coreFailed && rec->spoofArmed && rec->profile) {
                return rec->profile->spoof_device_id;
            }
        }
    }
    return val;
}

uint32_t hookCfgRead32(IOPCIDevice *self, uint8_t offset) {
    auto orig32 = reinterpret_cast<CfgRead32Fn>(gOrgCfgRead32);
    uint32_t val = orig32(self, offset);
    if (gGlobalCoreFailed) {
        return val;
    }
    if (offset == kIOPCIConfigVendorID || offset == kIOPCIConfigRevisionID) {
        if (GapuDeviceRecord *rec = inspectOrRegisterPci(self)) {
            if (!rec->coreFailed && rec->spoofArmed && rec->profile) {
                if (offset == kIOPCIConfigVendorID) {
                    return (static_cast<uint32_t>(rec->profile->spoof_device_id) << 16) |
                           static_cast<uint32_t>(rec->realVendorId);
                }
                if (offset == kIOPCIConfigRevisionID) {
                    return (val & 0xFFFFFF00u) | static_cast<uint32_t>(rec->profile->spoof_rev_id);
                }
            }
        }
    }
    return val;
}

const char *modeToString(gapu_mode_t m) {
    switch (m) {
    case GAPU_MODE_HEADLESS: return GAPU_MODE_STR_HEADLESS;
    case GAPU_MODE_VFB:      return GAPU_MODE_STR_VFB;
    case GAPU_MODE_DISPLAY:  return GAPU_MODE_STR_DISPLAY;
    default:                 return GAPU_MODE_STR_OFF;
    }
}

bool readPropLe32(IORegistryEntry *entry, const char *key, uint32_t *outVal) {
    if (!entry || !key || !outVal) {
        return false;
    }
    OSObject *obj = entry->copyProperty(key);
    if (!obj) {
        return false;
    }
    bool ok = false;
    if (OSData *data = OSDynamicCast(OSData, obj)) {
        if (data->getLength() >= 4u && data->getBytesNoCopy()) {
            memcpy(outVal, data->getBytesNoCopy(), 4u);
            ok = true;
        }
    } else if (OSNumber *num = OSDynamicCast(OSNumber, obj)) {
        *outVal = num->unsigned32BitValue();
        ok = true;
    }
    obj->release();
    return ok;
}

bool hasAnyCompanionDisplay() {
    return gHasGarnetRdna4 || gHasNvidiaGpu || gHasAppleNavi2x || gHasOtherDisplay;
}

void classifyCompanionEntry(IOPCIDevice *pci) {
    if (!pci || GapuPciOwner::findByPci(pci) != nullptr) {
        return;
    }
    uint32_t v32 = 0, d32 = 0, c32 = 0;
    bool haveProps = readPropLe32(pci, "vendor-id", &v32) &&
                     readPropLe32(pci, "device-id", &d32) &&
                     readPropLe32(pci, "class-code", &c32);
    uint16_t vendorId = static_cast<uint16_t>(v32 & 0xFFFFu);
    uint16_t deviceId = static_cast<uint16_t>(d32 & 0xFFFFu);
    uint32_t classCode = c32 & 0xFFFFFFu;

    if (!haveProps) {
        if (!gOrgExtRead32) {
            return;
        }
        auto orig32 = reinterpret_cast<ExtRead32Fn>(gOrgExtRead32);
        const uint32_t idReg = orig32(pci, kIOPCIConfigVendorID);
        vendorId = static_cast<uint16_t>(idReg & 0xFFFFu);
        deviceId = static_cast<uint16_t>(idReg >> 16);
        if (vendorId == 0xFFFFu || vendorId == 0u) {
            return;
        }
        classCode = orig32(pci, kIOPCIConfigRevisionID) >> 8;
    }

    if (gapu_is_garnet_rdna4_pci(vendorId, deviceId)) {
        gHasGarnetRdna4 = true;
        return;
    }
    if (gapu_is_nullmoth_nvidia_pci(vendorId, classCode)) {
        gHasNvidiaGpu = true;
        return;
    }
    if (gapu_is_apple_navi2x_dgpu_pci(vendorId, deviceId)) {
        gHasAppleNavi2x = true;
        gHasOtherDisplay = true;
        return;
    }
    if (!gapu_match_pci_device(vendorId, deviceId, classCode) &&
        ((classCode >> 16) & 0xFFu) == GAPU_PCI_CLASS_DISPLAY) {
        gHasOtherDisplay = true;
    }
}

void scanCompanionPciDevices() {
    // Walk the full IOService plane recursively so IOPCIDevices behind deeper PCIe bridges
    // are seen even before they finish registering, without issuing live config cycles on dGPUs.
    if (IORegistryIterator *it = IORegistryIterator::iterateOver(
            gIOServicePlane, kIORegistryIterateRecursively)) {
        while (IORegistryEntry *entry = it->getNextObject()) {
            if (auto *pci = OSDynamicCast(IOPCIDevice, entry)) {
                classifyCompanionEntry(pci);
            }
        }
        it->release();
    }
}

void settleFinalizeCallback(thread_call_param_t /*param0*/, thread_call_param_t /*param1*/) {
    GapuDeviceRecord *rec = GapuPciOwner::getPrimaryDevice();
    if (!rec || gGlobalCoreFailed || rec->coreFailed || rec->propertiesPublished) {
        return;
    }
    GapuPciOwner::finalizeMatchedDevice(*rec);
}

bool onPciDevicePublished(void * /*target*/, void * /*refCon*/,
                          IOService *newService, IONotifier * /*notifier*/) {
    if (gGlobalCoreFailed) {
        return true;
    }
    auto *pci = OSDynamicCast(IOPCIDevice, newService);
    if (!pci) {
        return true;
    }
    GapuDeviceRecord *rec = inspectOrRegisterPci(pci);
    if (!rec) {
        // Always classify late-published companion GPUs (Garnet RDNA 4, NullMoth NVIDIA RTX,
        // or discrete AMD RX 5000/6000/7000) so multi-GPU ownership isolation never goes stale.
        classifyCompanionEntry(pci);
        if (hasAnyCompanionDisplay()) {
            GapuDeviceRecord *pending = GapuPciOwner::getPrimaryDevice();
            if (pending && !pending->propertiesPublished && !pending->coreFailed) {
                GapuPciOwner::finalizeMatchedDevice(*pending);
            }
        }
        return true;
    }
    if (!rec->propertiesPublished && !rec->coreFailed) {
        scanCompanionPciDevices();
        // When auto-mode or nmhybrid yield hasn't seen a dGPU yet (e.g. VGA@0 behind 1 bridge
        // published ahead of a dGPU behind 2+ PCIe bridges), let PCI enumeration settle.
        if ((GapuModePolicy::config().reqMode == GAPU_REQ_MODE_AUTO ||
             GapuModePolicy::shouldDeferEarlyPciSpoof()) &&
            !hasAnyCompanionDisplay() && gSettleCall &&
            !__atomic_exchange_n(&gSettleScheduled, true, __ATOMIC_ACQ_REL)) {
            const uint32_t settleMs = GapuModePolicy::shouldDeferEarlyPciSpoof() ? 600u : 400u;
            uint64_t deadline = 0;
            clock_interval_to_deadline(settleMs, kMillisecondScale, &deadline);
            thread_call_enter_delayed(gSettleCall, deadline);
            return true;
        }
        GapuPciOwner::finalizeMatchedDevice(*rec);
    }
    return true;
}

} // namespace

namespace GapuPciOwner {

bool init() {
    gLock       = IOLockAlloc();
    gSmnLock    = IOLockAlloc();
    gSettleCall = thread_call_allocate(&settleFinalizeCallback, nullptr);
    memset(gDevices, 0, sizeof(gDevices));
    gDeviceCount = 0;
    __atomic_store_n(&gActiveOwnedCount, 0u, __ATOMIC_RELEASE);
    return gLock != nullptr && gSmnLock != nullptr && gSettleCall != nullptr;
}

bool installPciHooks(KernelPatcher &patcher, size_t pciKextIndex) {
    const GapuHookSpec specs[] = {
        {
            "__ZN11IOPCIDevice19extendedConfigRead8Ey",
            reinterpret_cast<mach_vm_address_t>(hookExtRead8),
            &gOrgExtRead8, nullptr, nullptr, 0, GapuHookTier::Core, "pci"
        },
        {
            "__ZN11IOPCIDevice20extendedConfigRead16Ey",
            reinterpret_cast<mach_vm_address_t>(hookExtRead16),
            &gOrgExtRead16, nullptr, nullptr, 0, GapuHookTier::Core, "pci"
        },
        {
            "__ZN11IOPCIDevice20extendedConfigRead32Ey",
            reinterpret_cast<mach_vm_address_t>(hookExtRead32),
            &gOrgExtRead32, nullptr, nullptr, 0, GapuHookTier::Core, "pci"
        },
        {
            "__ZN11IOPCIDevice11configRead8Eh",
            reinterpret_cast<mach_vm_address_t>(hookCfgRead8),
            &gOrgCfgRead8, nullptr, nullptr, 0, GapuHookTier::Core, "pci"
        },
        {
            "__ZN11IOPCIDevice12configRead16Eh",
            reinterpret_cast<mach_vm_address_t>(hookCfgRead16),
            &gOrgCfgRead16, nullptr, nullptr, 0, GapuHookTier::Core, "pci"
        },
        {
            "__ZN11IOPCIDevice12configRead32Eh",
            reinterpret_cast<mach_vm_address_t>(hookCfgRead32),
            &gOrgCfgRead32, nullptr, nullptr, 0, GapuHookTier::Core, "pci"
        },
    };
    GapuResolveSummary summary {};
    if (!GapuResolver::applyHooks(patcher, pciKextIndex, specs, arrsize(specs), &summary)) {
        setGlobalCoreFailed();
        return false;
    }
    return true;
}

void startDeviceObserver() {
    if (gGlobalCoreFailed || gPciNotifier || !gOrgExtRead32) {
        return;
    }
    // Observe published IOPCIDevice instances so late BootKC startup discovers 610M,
    // classifies companion GPUs (Garnet RDNA 4 / NullMoth RTX), updates IORegistry device-id,
    // attaches VFCT VBIOS, and sets LoadAccelerator/LoadHWServices for AMDRadeonX6000* matching.
    if (OSDictionary *match = IOService::serviceMatching("IOPCIDevice")) {
        gPciNotifier = IOService::addMatchingNotification(
            gIOPublishNotification, match, onPciDevicePublished, nullptr, nullptr, 0);
        match->release();
    }
}

void setGlobalCoreFailed() {
    __atomic_store_n(&gGlobalCoreFailed, true, __ATOMIC_RELEASE);
}

bool isGlobalCoreFailed() {
    return __atomic_load_n(&gGlobalCoreFailed, __ATOMIC_ACQUIRE);
}

void markDeviceCoreFailed(GapuDeviceRecord &rec) {
    if (!gLock) {
        rec.coreFailed = true;
        return;
    }
    IOLockLock(gLock);
    rec.coreFailed = true;
    size_t active = 0;
    for (size_t i = 0; i < gDeviceCount; ++i) {
        if (!gDevices[i].coreFailed) {
            ++active;
        }
    }
    __atomic_store_n(&gActiveOwnedCount, active, __ATOMIC_RELEASE);
    IOLockUnlock(gLock);
}

GapuDeviceRecord *findByPci(IOPCIDevice *pci) {
    if (!pci || !gLock) {
        return nullptr;
    }
    IOLockLock(gLock);
    for (size_t i = 0; i < gDeviceCount; ++i) {
        if (gDevices[i].pci == pci) {
            GapuDeviceRecord *hit = &gDevices[i];
            IOLockUnlock(gLock);
            return hit;
        }
    }
    IOLockUnlock(gLock);
    return nullptr;
}

GapuDeviceRecord *findByAccel(void *accelObj) {
    if (!accelObj || !gLock) {
        return nullptr;
    }
    IOLockLock(gLock);
    for (size_t i = 0; i < gDeviceCount; ++i) {
        if (gDevices[i].accelObj == accelObj) {
            GapuDeviceRecord *hit = &gDevices[i];
            IOLockUnlock(gLock);
            return hit;
        }
    }
    IOLockUnlock(gLock);
    return nullptr;
}

GapuDeviceRecord *findByHw(void *hwObj) {
    if (!hwObj || !gLock) {
        return nullptr;
    }
    IOLockLock(gLock);
    for (size_t i = 0; i < gDeviceCount; ++i) {
        if (gDevices[i].hwObj == hwObj) {
            GapuDeviceRecord *hit = &gDevices[i];
            IOLockUnlock(gLock);
            return hit;
        }
    }
    IOLockUnlock(gLock);
    return nullptr;
}

GapuDeviceRecord *findByHwMem(void *hwMemObj) {
    if (!hwMemObj || !gLock) {
        return nullptr;
    }
    IOLockLock(gLock);
    for (size_t i = 0; i < gDeviceCount; ++i) {
        if (gDevices[i].hwMemObj == hwMemObj) {
            GapuDeviceRecord *hit = &gDevices[i];
            IOLockUnlock(gLock);
            return hit;
        }
    }
    IOLockUnlock(gLock);
    return nullptr;
}

GapuDeviceRecord *findByTtlServices(void *ttlServicesObj) {
    if (!ttlServicesObj || !gLock) {
        return nullptr;
    }
    IOLockLock(gLock);
    for (size_t i = 0; i < gDeviceCount; ++i) {
        if (gDevices[i].ttlServicesObj == ttlServicesObj) {
            GapuDeviceRecord *hit = &gDevices[i];
            IOLockUnlock(gLock);
            return hit;
        }
    }
    IOLockUnlock(gLock);
    return nullptr;
}

GapuDeviceRecord *findBySmuCtx(void *smuCtx) {
    if (!smuCtx || !gLock || gGlobalCoreFailed) {
        return nullptr;
    }
    IOLockLock(gLock);
    for (size_t i = 0; i < gDeviceCount; ++i) {
        if (!gDevices[i].coreFailed && gDevices[i].smuCtx == smuCtx) {
            GapuDeviceRecord *hit = &gDevices[i];
            IOLockUnlock(gLock);
            return hit;
        }
    }
    IOLockUnlock(gLock);
    return nullptr;
}

GapuDeviceRecord *findByPspCtx(void *pspCtx) {
    if (!pspCtx || !gLock || gGlobalCoreFailed) {
        return nullptr;
    }
    IOLockLock(gLock);
    for (size_t i = 0; i < gDeviceCount; ++i) {
        if (!gDevices[i].coreFailed && gDevices[i].pspCtx == pspCtx) {
            GapuDeviceRecord *hit = &gDevices[i];
            IOLockUnlock(gLock);
            return hit;
        }
    }
    IOLockUnlock(gLock);
    return nullptr;
}

GapuDeviceRecord *getPrimaryDevice() {
    if (!gLock || gGlobalCoreFailed) {
        return nullptr;
    }
    IOLockLock(gLock);
    GapuDeviceRecord *hit = nullptr;
    for (size_t i = 0; i < gDeviceCount; ++i) {
        if (!gDevices[i].coreFailed) {
            hit = &gDevices[i];
            break;
        }
    }
    IOLockUnlock(gLock);
    return hit;
}

OSObject *copyPrimaryAccel() {
    if (!gLock || gGlobalCoreFailed) {
        return nullptr;
    }
    OSObject *accel = nullptr;
    IOLockLock(gLock);
    for (size_t i = 0; i < gDeviceCount; ++i) {
        if (!gDevices[i].coreFailed && gDevices[i].accelObj != nullptr) {
            accel = static_cast<OSObject *>(gDevices[i].accelObj);
            accel->retain();
            break;
        }
    }
    IOLockUnlock(gLock);
    return accel;
}

size_t getOwnedDeviceCount() {
    // Lock-free: called on every _cs_validate_range page fault across the OS.
    return __atomic_load_n(&gActiveOwnedCount, __ATOMIC_ACQUIRE);
}

void bindAccel(IOPCIDevice *pci, void *accelObj) {
    if (GapuDeviceRecord *rec = findByPci(pci)) {
        rec->accelObj = accelObj;
    }
}

void bindHw(GapuDeviceRecord *rec, void *hwObj) {
    if (rec) {
        rec->hwObj = hwObj;
    }
}

void bindHwMem(GapuDeviceRecord *rec, void *hwMemObj) {
    if (rec) {
        rec->hwMemObj = hwMemObj;
    }
}

void bindTtlServices(GapuDeviceRecord *rec, void *ttlServicesObj) {
    if (rec) {
        rec->ttlServicesObj = ttlServicesObj;
    }
}

void bindPspCtx(GapuDeviceRecord *rec, void *pspCtx) {
    if (!rec || !gLock) {
        return;
    }
    IOLockLock(gLock);
    rec->pspCtx = pspCtx;
    IOLockUnlock(gLock);
}

void syncGvaProperties(GapuDeviceRecord &rec) {
    const bool hideAll = (rec.gvaState == GAPU_GVA_OFF) || !rec.vcnHealthy ||
                         GapuModePolicy::config().noVcn;
    const bool hideEnc = hideAll || !GapuModePolicy::config().vcnEncodeEnabled;

    if (rec.pci) {
        rec.pci->setProperty(GAPU_PROP_GVA_STATE, hideAll ? "off" : "active");
    }
    if (!hideAll && !hideEnc) {
        return;
    }

    static const char *const kEncodeKeys[] = {
        "IOGVAHEVCEncode", "IOGVAHEVCEncodeCapabilities",
        "IOGVAH264EncodeCapabilities", "IOGVABGRAEnc",
    };
    static const char *const kAllGvaKeys[] = {
        "IOGVACodec", "IOGVAHEVCDecode", "IOGVAHEVCDecodeCapabilities",
        "IOGVAVP9Decode", "IOGVAVP9DecodeCapabilities",
        "IOGVAScaler", "IOGVAXDecode",
    };

    IOService *targets[2] = { rec.pci, static_cast<IOService *>(rec.accelObj) };
    for (IOService *t : targets) {
        if (!t) {
            continue;
        }
        if (hideEnc) {
            for (const char *k : kEncodeKeys) {
                t->removeProperty(k);
            }
        }
        if (hideAll) {
            for (const char *k : kAllGvaKeys) {
                t->removeProperty(k);
            }
        }
    }
}

bool hasGarnetRdna4()     { return gHasGarnetRdna4; }
bool hasNvidiaGpu()       { return gHasNvidiaGpu; }
bool hasAppleNavi2xDgpu() { return gHasAppleNavi2x; }
bool hasOtherDisplayGpu() { return gHasOtherDisplay; }

bool ensureMmioMapped(GapuDeviceRecord &rec) {
    if (rec.mmioBase != nullptr) {
        return true;
    }
    if (!rec.pci) {
        return false;
    }
    IODeviceMemory *bar5 = rec.pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress5);
    if (!bar5) {
        return false;
    }
    rec.bar5Phys = static_cast<uint64_t>(bar5->getPhysicalAddress());
    rec.bar5Size = static_cast<uint64_t>(bar5->getLength());
    IOMemoryMap *map = bar5->map(kIOMapInhibitCache);
    if (!map) {
        return false;
    }
    rec.mmioMap  = map;
    rec.mmioBase = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
    rec.mmioLen  = static_cast<size_t>(map->getLength());
    return rec.mmioBase != nullptr;
}

bool readMmio32(GapuDeviceRecord &rec, uint32_t byteOffset, uint32_t *outVal) {
    if (!outVal || (byteOffset & 3u) != 0u || !ensureMmioMapped(rec)) {
        return false;
    }
    if (byteOffset > rec.mmioLen || (rec.mmioLen - byteOffset) < 4u) {
        return false;
    }
    const auto *reg = reinterpret_cast<const volatile uint32_t *>(rec.mmioBase + byteOffset);
    *outVal = *reg;
    return true;
}

bool writeMmio32(GapuDeviceRecord &rec, uint32_t byteOffset, uint32_t val) {
    if ((byteOffset & 3u) != 0u || !ensureMmioMapped(rec)) {
        return false;
    }
    if (byteOffset > rec.mmioLen || (rec.mmioLen - byteOffset) < 4u) {
        return false;
    }
    auto *reg = reinterpret_cast<volatile uint32_t *>(rec.mmioBase + byteOffset);
    *reg = val;
    return true;
}

bool readSmn32(GapuDeviceRecord &rec, uint32_t smnAddr, uint32_t *outVal) {
    if (!gSmnLock || !outVal) {
        return false;
    }
    IOLockLock(gSmnLock);
    bool ok = writeMmio32(rec, kRegPcieIndex2Byte, smnAddr) &&
              readMmio32(rec, kRegPcieData2Byte, outVal);
    IOLockUnlock(gSmnLock);
    return ok;
}

bool writeSmn32(GapuDeviceRecord &rec, uint32_t smnAddr, uint32_t val) {
    if (!gSmnLock) {
        return false;
    }
    IOLockLock(gSmnLock);
    bool ok = writeMmio32(rec, kRegPcieIndex2Byte, smnAddr) &&
              writeMmio32(rec, kRegPcieData2Byte, val);
    IOLockUnlock(gSmnLock);
    return ok;
}

void finalizeMatchedDevice(GapuDeviceRecord &rec) {
    if (!rec.pci || gGlobalCoreFailed || !gLock) {
        return;
    }
    IOLockLock(gLock);
    if (rec.propertiesPublished) {
        IOLockUnlock(gLock);
        return;
    }
    rec.propertiesPublished = true;
    IOLockUnlock(gLock);

    scanCompanionPciDevices();

    gapu_mode_t mode = GapuModePolicy::resolveForDevice(rec);
    gapu_gva_state_t gva = GapuModePolicy::resolveGvaForDevice(rec, mode);
    rec.mode     = mode;
    rec.gvaState = gva;

    if (mode == GAPU_MODE_OFF) {
        rec.spoofArmed = false;
        markDeviceCoreFailed(rec);
        rec.pci->setProperty(GAPU_PROP_MODE, GAPU_MODE_STR_OFF);
        if (GapuModePolicy::shouldYieldToNullMothGopFb(rec)) {
            rec.pci->setProperty(GAPU_PROP_STATUS, GAPU_STATUS_YIELDED_NMGOPFB);
            IOLog("GarnetAPU: yielding %04x:%04x to NullMoth NMGopFB (nmhybrid=%d; pass -nmgopfboff to reclaim 610M)\n",
                  rec.realVendorId, rec.realDeviceId,
                  static_cast<int>(GapuModePolicy::config().nmHybridLevel));
            SYSLOG("gapu", "[pci] yielded %04x:%04x to NullMoth NMGopFB (nmhybrid=%d, unspoofed)",
                   rec.realVendorId, rec.realDeviceId,
                   static_cast<int>(GapuModePolicy::config().nmHybridLevel));
        } else {
            rec.pci->setProperty(GAPU_PROP_STATUS, "disabled-by-policy");
        }
        return;
    }

    rec.spoofArmed = true;
    ensureMmioMapped(rec);
    readIpDiscoveryFromBar0(rec);

    // Update IOPCIDevice::savedConfig[0]/[2] (read directly by IOPCIBridge::matchKeys for
    // IOPCIMatch=0x73FF1002) plus IORegistry device-id/revision-id/compatible so stock
    // AMDRadeonX6000HWServices and AMDRadeonX6000 match cleanly after registerService().
    bool savedCfgPatched = false;
    if (rec.profile) {
        const uint32_t spoofDev = static_cast<uint32_t>(rec.profile->spoof_device_id);
        const uint32_t spoofRev = static_cast<uint32_t>(rec.profile->spoof_rev_id);
        if (rec.pci->savedConfig != nullptr) {
            const uint32_t expectedId =
                (static_cast<uint32_t>(rec.realDeviceId) << 16) |
                static_cast<uint32_t>(rec.realVendorId);
            if (rec.pci->savedConfig[0] == expectedId) {
                rec.pci->savedConfig[0] = (spoofDev << 16) | static_cast<uint32_t>(rec.realVendorId);
                rec.pci->savedConfig[2] = (rec.pci->savedConfig[2] & 0xFFFFFF00u) | spoofRev;
                savedCfgPatched = true;
            }
        }
        if (auto *d = OSData::withBytes(&spoofDev, sizeof(spoofDev))) {
            rec.pci->setProperty("device-id", d);
            d->release();
        }
        if (auto *d = OSData::withBytes(&spoofRev, sizeof(spoofRev))) {
            rec.pci->setProperty("revision-id", d);
            d->release();
        }
        char compatHead[24];
        int headLen = snprintf(compatHead, sizeof(compatHead), "pci%04x,%04x",
                               static_cast<unsigned>(rec.realVendorId),
                               static_cast<unsigned>(rec.profile->spoof_device_id));
        if (headLen > 0) {
            size_t headBytes = static_cast<size_t>(headLen) + 1u;
            OSObject *oldObj = rec.pci->copyProperty("compatible");
            OSData *oldData = OSDynamicCast(OSData, oldObj);
            if (OSData *newCompat = OSData::withBytes(compatHead, static_cast<unsigned int>(headBytes))) {
                if (oldData && oldData->getBytesNoCopy() && oldData->getLength() > 0) {
                    newCompat->appendBytes(oldData->getBytesNoCopy(), oldData->getLength());
                }
                rec.pci->setProperty("compatible", newCompat);
                newCompat->release();
            }
            if (oldObj) {
                oldObj->release();
            }
        }
    }

    // Attach ACPI VFCT VBIOS if no explicit OpenCore override exists.
    GapuVbiosVfct::attachToDevice(rec);

    // Mode 1 (headless): quiesce dangling UEFI GOP OTG unless NullMoth NMGopFB owns the panel.
    if (mode == GAPU_MODE_HEADLESS) {
        if (GapuModePolicy::shouldQuiesceGop(rec, mode)) {
            GapuModePolicy::quiesceUefiGopIfNeeded(rec);
        } else {
            SYSLOG("gapu", "[pci] preserving UEFI GOP scanout (NullMoth NMGopFB active)");
        }
        rec.pci->setProperty("headless", kOSBooleanTrue);
    }

    // Publish ownership, matching, and iGPU identity properties.
    rec.pci->setProperty(GAPU_PROP_OWNER, kOSBooleanTrue);
    rec.pci->setProperty(GAPU_PROP_MODE, modeToString(mode));
    rec.pci->setProperty(GAPU_PROP_GVA_STATE, gva == GAPU_GVA_ACTIVE ? "active" : "off");
    rec.pci->setProperty(GAPU_PROP_STATUS, "active");

    if (auto *num = OSNumber::withNumber(rec.realDeviceId, 32)) {
        rec.pci->setProperty(GAPU_PROP_REAL_DEV_ID, num);
        num->release();
    }
    if (auto *num = OSNumber::withNumber(rec.realRevId, 32)) {
        rec.pci->setProperty(GAPU_PROP_REAL_REV_ID, num);
        num->release();
    }

    rec.pci->setProperty("LoadAccelerator", kOSBooleanTrue);
    rec.pci->setProperty("LoadHWServices", kOSBooleanTrue);

    const uint32_t ignoreNdrv = 1u;
    if (auto *d = OSData::withBytes(&ignoreNdrv, sizeof(ignoreNdrv))) {
        rec.pci->setProperty(GAPU_PROP_IGNORE_NDRV, d);
        d->release();
    }
    const uint8_t builtIn = 0u;
    if (auto *d = OSData::withBytes(&builtIn, sizeof(builtIn))) {
        rec.pci->setProperty("built-in", d);
        d->release();
    }

    // Verified Tahoe 25G332 SPDisplaysReporter reads AAPL,slot-name directly into sppci_slot_name.
    rec.pci->setProperty("AAPL,slot-name", "Built In");

    if (!rec.pci->getProperty("model")) {
        const char *m = GAPU_MODEL_DEFAULT;
        if (auto *d = OSData::withBytes(m, static_cast<unsigned int>(strlen(m) + 1u))) {
            rec.pci->setProperty("model", d);
            d->release();
        }
    }

    syncGvaProperties(rec);
    // Re-trigger asynchronous IOKit matching so AMDRadeonX6000HWServices (LoadHWServices=true),
    // AMDRadeonX6000 (LoadAccelerator=true), and Mode 2/3 BootKC display controller match now.
    rec.pci->registerService();
    IOLog("GarnetAPU: finalized %s mode=%s gva=%s mem=%uMB savedCfg=%d garnet=%d nv=%d\n",
          rec.profile ? rec.profile->name : "610M",
          modeToString(mode),
          gva == GAPU_GVA_ACTIVE ? "active" : "off",
          rec.configMemsizeMB,
          savedCfgPatched ? 1 : 0,
          gHasGarnetRdna4 ? 1 : 0,
          gHasNvidiaGpu ? 1 : 0);
    SYSLOG("gapu", "[pci] finalized %s mode=%s gva=%s mem=%uMB savedCfg=%d (garnet=%d nv=%d)",
           rec.profile ? rec.profile->name : "610M",
           modeToString(mode),
           gva == GAPU_GVA_ACTIVE ? "active" : "off",
           rec.configMemsizeMB,
           savedCfgPatched ? 1 : 0,
           gHasGarnetRdna4 ? 1 : 0,
           gHasNvidiaGpu ? 1 : 0);
}

} // namespace GapuPciOwner
