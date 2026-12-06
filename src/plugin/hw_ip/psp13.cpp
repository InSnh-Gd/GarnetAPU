// SPDX-License-Identifier: MIT
#include "psp13.hpp"

#include "fw_store.hpp"
#include "gapu_abi_probe.h"
#include "ip_discovery.hpp"
#include "pci_owner.hpp"
#include "resolver.hpp"

#include <Headers/kern_util.hpp>
#include <string.h>

namespace {

// Verified Tahoe 25G332 AmdTtlServices::getFirmware output descriptor layout.
struct GapuTtlFwInfo {
    void    *dstBuf;     // +0x00
    uint32_t dstCap;     // +0x08
    uint32_t actualSize; // +0x0c
};

using PspAsicTypeInitFn    = uint32_t (*)(void *pspCtx, const void *asicInfo);
using PspCmdKmSubmitFn     = uint32_t (*)(void *pspCtx, void *cmdBuf, void *respOut, uint32_t *asyncSlot);
using GcCosAllocMemHandleFn = void *(*)(void *gcCtx, uint32_t fwSlot, const void *data, uint64_t size);
using TtlGetFirmwareFn     = bool (*)(void *ttlServices, const char *fwName, GapuTtlFwInfo *outInfo);
using GcAutoloadDoneFn     = bool (*)(void *gcCtx);
using SdmaAutoloadDoneFn   = uint32_t (*)(void *sdmaCtx);

mach_vm_address_t gOrgPspAsicTypeInit      = 0;
mach_vm_address_t gOrgPspCmdKmSubmit       = 0;
mach_vm_address_t gOrgGcCosAllocMemHandle  = 0;
mach_vm_address_t gOrgTtlGetFirmware       = 0;
mach_vm_address_t gOrgGcAutoloadDone       = 0;
mach_vm_address_t gOrgSdma521AutoloadDone  = 0;
mach_vm_address_t gOrgSdma52AutoloadDone   = 0;
uint32_t          gPspAsicTypeOffset       = 0;

uint32_t hookPspAsicTypeInit(void *pspCtx, const void *asicInfo) {
    auto orig = reinterpret_cast<PspAsicTypeInitFn>(gOrgPspAsicTypeInit);
    uint32_t rc = orig(pspCtx, asicInfo);
    if (rc != 0u && GapuIpDiscovery::currentOwnedDevice() != nullptr &&
        pspCtx != nullptr && gPspAsicTypeOffset != 0u) {
        // Dynamically probed from _psp_asic_type_init (0x7d94 on Tahoe 25G332).
        // Force Navi 23 PSP ASIC enum (0x10) when APU IP version wasn't in Apple's table.
        auto *bytes = static_cast<uint8_t *>(pspCtx);
        *reinterpret_cast<uint32_t *>(bytes + gPspAsicTypeOffset) = 0x10u;
        IOLog("GarnetAPU: psp13 mapped ASIC enum at +0x%x -> 0x10\n", gPspAsicTypeOffset);
        SYSLOG("gapu", "[psp13] mapped APU PSP ASIC type to Navi 23 compatibility flow");
        return 0u;
    }
    return rc;
}

uint32_t hookPspCmdKmSubmit(void *pspCtx, void *cmdBuf, void *respOut, uint32_t *asyncSlot) {
    auto orig = reinterpret_cast<PspCmdKmSubmitFn>(gOrgPspCmdKmSubmit);
    GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice();
    if (!rec || !cmdBuf) {
        return orig(pspCtx, cmdBuf, respOut, asyncSlot);
    }

    uint32_t cmdId = *static_cast<const uint32_t *>(cmdBuf);
    uint32_t rc = orig(pspCtx, cmdBuf, respOut, asyncSlot);
    if (rc != 0u) {
        IOLog("GarnetAPU: psp13 cmd=0x%x rc=0x%x\n", cmdId, rc);
        SYSLOG("gapu", "[psp13] cmd=0x%x returned status=0x%x", cmdId, rc);
    }
    return rc;
}

void *hookGcCosAllocMemHandle(void *gcCtx, uint32_t fwSlot, const void *data, uint64_t size) {
    auto orig = reinterpret_cast<GcCosAllocMemHandleFn>(gOrgGcCosAllocMemHandle);
    GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice();
    if (rec && rec->profile && GapuFwStore::isEmbeddedBuild()) {
        GapuFwStore::BlobView sub {};
        if (GapuFwStore::findGcSlotPayload(rec->profile->fw_profile, fwSlot, &sub)) {
            DBGLOG("gapu", "[psp13] substituted GC slot %u (%s: %zuB <- %lluB)",
                   fwSlot, rec->profile->fw_profile, sub.size,
                   static_cast<unsigned long long>(size));
            return orig(gcCtx, fwSlot, sub.data, static_cast<uint64_t>(sub.size));
        }
    }
    return orig(gcCtx, fwSlot, data, size);
}

bool hookGcAutoloadDone(void *gcCtx) {
    // APU firmware is loaded by PSP without discrete Navi 23 backdoor RLC_RLCS_BOOTLOAD_STATUS bit 31.
    if (GapuIpDiscovery::currentOwnedDevice() != nullptr) {
        return true;
    }
    return reinterpret_cast<GcAutoloadDoneFn>(gOrgGcAutoloadDone)(gcCtx);
}

uint32_t hookSdma521AutoloadDone(void *sdmaCtx) {
    if (GapuIpDiscovery::currentOwnedDevice() != nullptr) {
        return 1u;
    }
    return reinterpret_cast<SdmaAutoloadDoneFn>(gOrgSdma521AutoloadDone)(sdmaCtx);
}

uint32_t hookSdma52AutoloadDone(void *sdmaCtx) {
    if (GapuIpDiscovery::currentOwnedDevice() != nullptr) {
        return 1u;
    }
    return reinterpret_cast<SdmaAutoloadDoneFn>(gOrgSdma52AutoloadDone)(sdmaCtx);
}

bool hookTtlGetFirmware(void *ttlServices, const char *fwName, GapuTtlFwInfo *outInfo) {
    auto orig = reinterpret_cast<TtlGetFirmwareFn>(gOrgTtlGetFirmware);
    GapuDeviceRecord *rec = GapuPciOwner::findByTtlServices(ttlServices);
    if (!rec) {
        rec = GapuIpDiscovery::currentOwnedDevice();
    }
    if (rec && rec->profile && fwName && outInfo && GapuFwStore::isEmbeddedBuild()) {
        GapuFwStore::BlobView sub {};
        if (GapuFwStore::findByTtlName(rec->profile->fw_profile, fwName, &sub)) {
            if (outInfo->dstBuf && outInfo->dstCap >= sub.size) {
                memcpy(outInfo->dstBuf, sub.data, sub.size);
                outInfo->actualSize = static_cast<uint32_t>(sub.size);
                IOLog("GarnetAPU: psp13 fw '%s' served (%zuB)\n", fwName, sub.size);
                SYSLOG("gapu", "[psp13] served TTL firmware '%s' from %s (%zuB)",
                       fwName, rec->profile->fw_profile, sub.size);
                return true;
            }
            IOLog("GarnetAPU: psp13 fw '%s' buf small (cap=%u need=%zu)\n",
                  fwName, outInfo->dstCap, sub.size);
            SYSLOG("gapu", "[psp13] TTL firmware '%s' buffer too small (cap=%u need=%zu)",
                   fwName, outInfo->dstCap, sub.size);
            return false;
        }
        IOLog("GarnetAPU: psp13 fw '%s' passthrough\n", fwName);
        SYSLOG("gapu", "[psp13] TTL firmware '%s' passed through to Apple default", fwName);
    }
    return orig(ttlServices, fwName, outInfo);
}

} // namespace

namespace GapuPsp13 {

bool installHWLibsHooks(KernelPatcher &patcher, size_t hwLibsIndex) {
    // Probe pspCtx::asicType store offset from pristine _psp_asic_type_init before routing.
    mach_vm_address_t pspInitAddr = patcher.solveSymbol(hwLibsIndex, "_psp_asic_type_init");
    patcher.clearError();
    if (!pspInitAddr ||
        !gapu_probe_psp_asic_offset(reinterpret_cast<const uint8_t *>(pspInitAddr), 256u,
                                    &gPspAsicTypeOffset)) {
        IOLog("GarnetAPU: [psp13] failed to probe _psp_asic_type_init offset — fail-closed\n");
        return false;
    }
    SYSLOG("gapu", "[psp13] probed ABI: pspAsicType=+0x%x", gPspAsicTypeOffset);

    const GapuHookSpec specs[] = {
        {
            "_psp_asic_type_init",
            reinterpret_cast<mach_vm_address_t>(hookPspAsicTypeInit),
            &gOrgPspAsicTypeInit, nullptr, nullptr, 0, GapuHookTier::Core, "psp13"
        },
        {
            "_psp_cmd_km_submit",
            reinterpret_cast<mach_vm_address_t>(hookPspCmdKmSubmit),
            &gOrgPspCmdKmSubmit, nullptr, nullptr, 0, GapuHookTier::Core, "psp13"
        },
        {
            "_gc_cos_alloc_mem_handle",
            reinterpret_cast<mach_vm_address_t>(hookGcCosAllocMemHandle),
            &gOrgGcCosAllocMemHandle, nullptr, nullptr, 0, GapuHookTier::Core, "psp13"
        },
        {
            "__ZN14AmdTtlServices11getFirmwareEPKcP10_TtlFwInfo",
            reinterpret_cast<mach_vm_address_t>(hookTtlGetFirmware),
            &gOrgTtlGetFirmware, nullptr, nullptr, 0, GapuHookTier::Core, "psp13"
        },
        {
            "_gc_fw_autoload_is_completed",
            reinterpret_cast<mach_vm_address_t>(hookGcAutoloadDone),
            &gOrgGcAutoloadDone, nullptr, nullptr, 0, GapuHookTier::Core, "psp13-autoload"
        },
        {
            "_sdma_5_2_1_fw_autoload_is_completed",
            reinterpret_cast<mach_vm_address_t>(hookSdma521AutoloadDone),
            &gOrgSdma521AutoloadDone, nullptr, nullptr, 0, GapuHookTier::Core, "psp13-autoload"
        },
        {
            "_sdma_5_2_fw_autoload_is_completed",
            reinterpret_cast<mach_vm_address_t>(hookSdma52AutoloadDone),
            &gOrgSdma52AutoloadDone, nullptr, nullptr, 0, GapuHookTier::Core, "psp13-autoload"
        },
    };
    GapuResolveSummary summary {};
    return GapuResolver::applyHooks(patcher, hwLibsIndex, specs, arrsize(specs), &summary);
}

} // namespace GapuPsp13
