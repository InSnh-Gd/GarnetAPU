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

// Verified Tahoe 25G332 _IpiSetFwEntry input descriptor (0x28 bytes, 5 qwords).
struct GapuIpiFwEntry {
    uint32_t    cgsFwType;  // +0x00 (0..0x2c)
    uint32_t    reserved04; // +0x04
    const void *data;       // +0x08
    uint32_t    size;       // +0x10
    uint32_t    jtOffset;   // +0x14
    void       *memHandle;  // +0x18
    uint32_t    version;    // +0x20
    uint32_t    featureVer; // +0x24
};
static_assert(sizeof(GapuIpiFwEntry) == 0x28u, "GapuIpiFwEntry must be 0x28 bytes");

// Verified Tahoe 25G332 _psp_cmd_km_buf_prep software PSP command header.
struct GapuPspSwCmd {
    uint32_t cmdId;      // +0x00 (1=LOAD_TA, 4=LOAD_ASD, 5=SETUP_TMR, 6=LOAD_IP_FW, 0xc=LOAD_TOC, 0xd=AUTOLOAD)
    uint32_t bufAddrLo;  // +0x04
    uint32_t bufAddrHi;  // +0x08
    uint32_t bufSize;    // +0x0c
    uint32_t arg10;      // +0x10 (fwType for cmdId==6)
};

constexpr size_t kPspPrivateStagingCap = 0x100000u; // 1 MiB from _psp_allocate_private_mem

using PspAsicTypeInitFn    = uint32_t (*)(void *pspCtx, const void *asicInfo);
using PspCmdKmSubmitFn     = uint32_t (*)(void *pspCtx, void *cmdBuf, void *respOut, uint32_t *asyncSlot);
using IpiSetFwEntryFn      = bool (*)(void *ipiCtx, const GapuIpiFwEntry *entry);
using GcCosAllocMemHandleFn = void *(*)(void *gcCtx, uint32_t fwSlot, const void *data, uint64_t size);
using TtlGetFirmwareFn     = bool (*)(void *ttlServices, const char *fwName, GapuTtlFwInfo *outInfo);
using GcAutoloadDoneFn     = bool (*)(void *gcCtx);
using SdmaAutoloadDoneFn   = uint32_t (*)(void *sdmaCtx);

mach_vm_address_t gOrgPspAsicTypeInit      = 0;
mach_vm_address_t gOrgPspCmdKmSubmit       = 0;
mach_vm_address_t gOrgIpiSetFwEntry        = 0;
mach_vm_address_t gOrgGcCosAllocMemHandle  = 0;
mach_vm_address_t gOrgTtlGetFirmware       = 0;
mach_vm_address_t gOrgGcAutoloadDone       = 0;
mach_vm_address_t gOrgSdma521AutoloadDone  = 0;
mach_vm_address_t gOrgSdma52AutoloadDone   = 0;
uint32_t          gPspAsicTypeOffset       = 0;
uint32_t          gPspStagingMcOffset      = 0;
uint32_t          gPspStagingCpuOffset     = 0;

// Compact runtime diagnostic counters (survive dmesg rollover via debug.gapu_status).
uint32_t gFwSubCount    = 0;
uint32_t gFwDropCount   = 0;
uint32_t gTaSubCount    = 0;
uint32_t gPspOkCount    = 0;
uint32_t gPspErrCount   = 0;
uint32_t gLastErrCmd    = 0;
uint32_t gLastErrFw     = 0;
uint32_t gLastErrStatus = 0;
uint32_t gLastTmrSize   = 0;

uint32_t hookPspAsicTypeInit(void *pspCtx, const void *asicInfo) {
    auto orig = reinterpret_cast<PspAsicTypeInitFn>(gOrgPspAsicTypeInit);
    uint32_t rc = orig(pspCtx, asicInfo);
    if (rc != 0u && GapuIpDiscovery::currentOwnedDevice() != nullptr &&
        pspCtx != nullptr && gPspAsicTypeOffset != 0u) {
        // Dynamically probed from _psp_asic_type_init (0x7d94 on Tahoe 25G332).
        // Use 0x0d (PSP 11.0.11 enum, accepted by _psp_init_pfn_ptr <= 0x0f).
        auto *bytes = static_cast<uint8_t *>(pspCtx);
        *reinterpret_cast<uint32_t *>(bytes + gPspAsicTypeOffset) = 0x0du;
        IOLog("GarnetAPU: psp13 mapped ASIC enum at +0x%x -> 0x0d\n", gPspAsicTypeOffset);
        SYSLOG("gapu", "[psp13] mapped APU PSP ASIC type to PSP 11.0.11 compatibility flow");
        return 0u;
    }
    return rc;
}

bool hookIpiSetFwEntry(void *ipiCtx, const GapuIpiFwEntry *entry) {
    auto orig = reinterpret_cast<IpiSetFwEntryFn>(gOrgIpiSetFwEntry);
    GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice();
    if (!rec || !rec->profile || !entry || !GapuFwStore::isEmbeddedBuild()) {
        return orig(ipiCtx, entry);
    }

    GapuFwStore::BlobView sub {};
    bool shouldDrop = false;
    if (GapuFwStore::findCgsFwPayload(rec->profile->fw_profile, entry->cgsFwType, &sub, &shouldDrop)) {
        GapuIpiFwEntry copy = *entry;
        copy.data = sub.data;
        copy.size = static_cast<uint32_t>(sub.size);
        gFwSubCount++;
        DBGLOG("gapu", "[psp13] IpiSetFwEntry cgs=0x%x substituted (%zuB <- %uB)",
               entry->cgsFwType, sub.size, entry->size);
        return orig(ipiCtx, &copy);
    }
    if (shouldDrop) {
        gFwDropCount++;
        DBGLOG("gapu", "[psp13] IpiSetFwEntry cgs=0x%x dropped (absent on APU)", entry->cgsFwType);
        return true;
    }
    return orig(ipiCtx, entry);
}

void maybeSubstituteStagingTa(const GapuDeviceRecord &rec, void *pspCtx, GapuPspSwCmd *cmd) {
    if (!rec.profile || !pspCtx || !cmd || !GapuFwStore::isEmbeddedBuild() ||
        gPspStagingMcOffset == 0u || gPspStagingCpuOffset == 0u) {
        return;
    }

    uint32_t taType = 0u;
    if (cmd->cmdId == 0x4u) {
        taType = 1u; // TA_FW_TYPE_PSP_ASD
    } else if (cmd->cmdId == 0x1u) {
        // Apple _psp_dtm_load uses 0x2100, _psp_hdcp_load uses 0x6100.
        if (cmd->bufSize == 0x2100u) {
            taType = 5u; // TA_FW_TYPE_PSP_DTM
        } else if (cmd->bufSize == 0x6100u) {
            taType = 4u; // TA_FW_TYPE_PSP_HDCP
        }
    }
    if (taType == 0u) {
        return;
    }

    GapuFwStore::BlobView sub {};
    if (!GapuFwStore::findTaPayload(rec.profile->fw_profile, taType, &sub) ||
        sub.size == 0u || sub.size > kPspPrivateStagingCap) {
        return;
    }

    const auto *ctxBytes = static_cast<const uint8_t *>(pspCtx);
    const uint64_t stagingMc =
        *reinterpret_cast<const uint64_t *>(ctxBytes + gPspStagingMcOffset);
    void *stagingCpu =
        *reinterpret_cast<void *const *>(ctxBytes + gPspStagingCpuOffset);
    const uint64_t cmdMc =
        static_cast<uint64_t>(cmd->bufAddrLo) | (static_cast<uint64_t>(cmd->bufAddrHi) << 32);

    if (!stagingCpu || stagingMc == 0u || cmdMc != stagingMc) {
        return;
    }

    memcpy(stagingCpu, sub.data, sub.size);
    cmd->bufSize = static_cast<uint32_t>(sub.size);
    gTaSubCount++;
    DBGLOG("gapu", "[psp13] substituted TA type=%u (%zuB) for cmd=0x%x",
           taType, sub.size, cmd->cmdId);
}

uint32_t hookPspCmdKmSubmit(void *pspCtx, void *cmdBuf, void *respOut, uint32_t *asyncSlot) {
    auto orig = reinterpret_cast<PspCmdKmSubmitFn>(gOrgPspCmdKmSubmit);
    GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice();
    if (!rec || !cmdBuf) {
        return orig(pspCtx, cmdBuf, respOut, asyncSlot);
    }

    auto *cmd = static_cast<GapuPspSwCmd *>(cmdBuf);
    maybeSubstituteStagingTa(*rec, pspCtx, cmd);

    const uint32_t cmdId  = cmd->cmdId;
    const uint32_t fwType = (cmdId == 0x6u) ? cmd->arg10 : 0u;
    if (cmdId == 0x5u || cmdId == 0x9u) {
        gLastTmrSize = cmd->bufSize;
    }

    uint32_t rc = orig(pspCtx, cmdBuf, respOut, asyncSlot);
    // In async mode (asyncSlot != nullptr), respOut still holds Apple's pre-filled sentinel (2)
    // until completion; only inspect TOS status for synchronous submissions.
    const uint32_t tosStatus = (respOut && !asyncSlot) ? *static_cast<const uint32_t *>(respOut) : 0u;
    if (rc != 0u || tosStatus != 0u) {
        gPspErrCount++;
        gLastErrCmd    = cmdId;
        gLastErrFw     = fwType;
        gLastErrStatus = (tosStatus != 0u) ? tosStatus : rc;
        IOLog("GarnetAPU: psp13 cmd=0x%x fw=0x%x rc=0x%x tos=0x%x\n",
              cmdId, fwType, rc, tosStatus);
        SYSLOG("gapu", "[psp13] cmd=0x%x fw=0x%x rc=0x%x tos=0x%x",
               cmdId, fwType, rc, tosStatus);
    } else {
        gPspOkCount++;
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
    // Probe pspCtx::asicType and staging buffer offsets from pristine functions before routing.
    mach_vm_address_t pspInitAddr  = patcher.solveSymbol(hwLibsIndex, "_psp_asic_type_init");
    mach_vm_address_t pspAllocAddr = patcher.solveSymbol(hwLibsIndex, "_psp_allocate_private_mem");
    patcher.clearError();
    if (!pspInitAddr ||
        !gapu_probe_psp_asic_offset(reinterpret_cast<const uint8_t *>(pspInitAddr), 256u,
                                    &gPspAsicTypeOffset)) {
        IOLog("GarnetAPU: [psp13] failed to probe _psp_asic_type_init offset — fail-closed\n");
        return false;
    }
    if (!pspAllocAddr ||
        !gapu_probe_psp_staging_offsets(reinterpret_cast<const uint8_t *>(pspAllocAddr), 160u,
                                        &gPspStagingMcOffset, &gPspStagingCpuOffset)) {
        IOLog("GarnetAPU: [psp13] failed to probe _psp_allocate_private_mem offsets — fail-closed\n");
        return false;
    }
    SYSLOG("gapu", "[psp13] probed ABI: pspAsicType=+0x%x staging=(mc=+0x%x,cpu=+0x%x)",
           gPspAsicTypeOffset, gPspStagingMcOffset, gPspStagingCpuOffset);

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
            "_IpiSetFwEntry",
            reinterpret_cast<mach_vm_address_t>(hookIpiSetFwEntry),
            &gOrgIpiSetFwEntry, nullptr, nullptr, 0, GapuHookTier::Core, "psp13"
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

void formatDiag(char *buf, size_t cap) {
    if (!buf || cap == 0u) {
        return;
    }
    snprintf(buf, cap,
             "fw=%u/-%u ta=%u psp=%u/%u err=%x:%x:%x tmr=%x",
             gFwSubCount, gFwDropCount, gTaSubCount, gPspOkCount, gPspErrCount,
             gLastErrCmd, gLastErrFw, gLastErrStatus, gLastTmrSize);
}

} // namespace GapuPsp13
