// SPDX-License-Identifier: MIT
#include "probe.hpp"

#include "gapu_asic.h"
#include "gapu_contract.h"
#include "gapu_ipdisc.h"
#include "gapu_vfct.h"
#include "vbios_vfct.hpp"

#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOService.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>

namespace {

// Verified GFX10.3 / NBIO / DCN 3.1.5 register offsets.
constexpr uint32_t kRegMmIndexByte           = 0x0000u;
constexpr uint32_t kRegMmDataByte            = 0x0004u;
constexpr uint32_t kRegMmIndexHiByte         = 0x0018u;
constexpr uint32_t kMmIndexVramMask          = 0x80000000u;
constexpr uint32_t kRegRccConfigMemsize      = 0x0DE3u; // Byte offset 0x378C
constexpr uint32_t kRegGcMcVmFbOffset        = 0x16E7u; // GC BASE_IDX 0
constexpr uint32_t kRegGcMcVmFbLocationBase  = 0x16FCu; // GC BASE_IDX 0
constexpr uint32_t kRegGcMcVmFbLocationTop   = 0x16FDu; // GC BASE_IDX 0
constexpr uint32_t kRegDcnOtg0Control        = 0x1B41u; // DMU/DCN BASE_IDX 2
constexpr uint32_t kRegDcnOtg1Control        = 0x1BC1u; // DMU/DCN BASE_IDX 2
constexpr size_t   kIpDiscTmrTailOffset      = 64u * 1024u;
constexpr size_t   kIpDiscTmrSize            = 10u * 1024u;

IONotifier *gPciNotifier = nullptr;

inline bool mmioRead32(const volatile uint8_t *base, size_t mapLen,
                       uint32_t byteOffset, uint32_t *outVal) {
    if (!base || !outVal || (byteOffset & 3u) != 0u ||
        byteOffset > mapLen || (mapLen - byteOffset) < 4u) {
        return false;
    }
    const auto *reg = reinterpret_cast<const volatile uint32_t *>(base + byteOffset);
    *outVal = *reg;
    return true;
}

inline bool mmioWrite32(volatile uint8_t *base, size_t mapLen,
                        uint32_t byteOffset, uint32_t val) {
    if (!base || (byteOffset & 3u) != 0u ||
        byteOffset > mapLen || (mapLen - byteOffset) < 4u) {
        return false;
    }
    auto *reg = reinterpret_cast<volatile uint32_t *>(base + byteOffset);
    *reg = val;
    return true;
}

bool probeReadVramViaMmIndex(volatile uint8_t *mmio, size_t mmioLen,
                             uint64_t vramByteAddr, uint8_t *dst, size_t len) {
    if (!mmio || !dst || (len & 3u) != 0u || (vramByteAddr & 3u) != 0u) {
        return false;
    }
    uint32_t savedIdx = 0, savedHi = 0;
    (void)mmioRead32(mmio, mmioLen, kRegMmIndexByte, &savedIdx);
    (void)mmioRead32(mmio, mmioLen, kRegMmIndexHiByte, &savedHi);

    uint32_t lastHi = 0xFFFFFFFFu;
    auto *out32 = reinterpret_cast<uint32_t *>(dst);
    const size_t dwords = len / 4u;
    bool ok = true;
    for (size_t i = 0; i < dwords; ++i) {
        const uint64_t pos = vramByteAddr + (static_cast<uint64_t>(i) * 4u);
        const uint32_t lo  = static_cast<uint32_t>(pos & 0x7FFFFFFFu) | kMmIndexVramMask;
        const uint32_t hi  = static_cast<uint32_t>(pos >> 31);
        if (hi != lastHi) {
            if (!mmioWrite32(mmio, mmioLen, kRegMmIndexHiByte, hi)) {
                ok = false;
                break;
            }
            lastHi = hi;
        }
        if (!mmioWrite32(mmio, mmioLen, kRegMmIndexByte, lo) ||
            !mmioRead32(mmio, mmioLen, kRegMmDataByte, &out32[i])) {
            ok = false;
            break;
        }
    }

    (void)mmioWrite32(mmio, mmioLen, kRegMmIndexHiByte, savedHi);
    (void)mmioWrite32(mmio, mmioLen, kRegMmIndexByte, savedIdx);
    return ok;
}

void setU64Prop(IOPCIDevice *pci, const char *key, uint64_t val) {
    if (auto *num = OSNumber::withNumber(val, 64)) {
        pci->setProperty(key, num);
        num->release();
    }
}

void setU32Prop(IOPCIDevice *pci, const char *key, uint32_t val) {
    if (auto *num = OSNumber::withNumber(val, 32)) {
        pci->setProperty(key, num);
        num->release();
    }
}

void probeAcpiVfctReadOnly(IOPCIDevice *pci, uint16_t vendorId, uint16_t deviceId) {
    OSData *vfct = GapuVbiosVfct::copyAcpiTable("VFCT");
    if (!vfct || !vfct->getBytesNoCopy() || vfct->getLength() == 0) {
        pci->setProperty(GAPU_PROBE_PROP_VFCT_STATUS, "vfct-absent");
        if (vfct) {
            vfct->release();
        }
        return;
    }

    const auto *bytes = static_cast<const uint8_t *>(vfct->getBytesNoCopy());
    const size_t len  = static_cast<size_t>(vfct->getLength());
    gapu_vfct_image_t img {};
    gapu_vfct_status_t st = gapu_vfct_extract_vbios(bytes, len, vendorId, deviceId, &img);

    if (st == GAPU_VFCT_OK) {
        pci->setProperty(GAPU_PROBE_PROP_VFCT_STATUS, "ok");
        setU32Prop(pci, GAPU_PROBE_PROP_VFCT_LEN, static_cast<uint32_t>(img.rom_length));
        if (auto *romData = OSData::withBytes(bytes + img.rom_offset,
                                              static_cast<unsigned int>(img.rom_length))) {
            pci->setProperty(GAPU_PROBE_PROP_VFCT_RAW, romData);
            romData->release();
        }
        SYSLOG("gapu", "[probe] VFCT OK: rom=%zu bytes (bus=%u dev=%u fn=%u)",
               img.rom_length, img.pci_bus, img.pci_dev, img.pci_func);
    } else {
        char buf[32];
        snprintf(buf, sizeof(buf), "err-%d", static_cast<int>(st));
        pci->setProperty(GAPU_PROBE_PROP_VFCT_STATUS, buf);
        setU32Prop(pci, GAPU_PROBE_PROP_VFCT_LEN, static_cast<uint32_t>(len));
        const unsigned int dumpLen = static_cast<unsigned int>(len < 128u ? len : 128u);
        if (auto *hdrData = OSData::withBytes(bytes, dumpLen)) {
            pci->setProperty(GAPU_PROBE_PROP_VFCT_RAW, hdrData);
            hdrData->release();
        }
        SYSLOG("gapu", "[probe] VFCT parse status=%d (table=%zu bytes)",
               static_cast<int>(st), len);
    }

    vfct->release();
}

void probeNvramReadOnly(IOPCIDevice *pci) {
    OSDictionary *match = IOService::serviceMatching("IODTNVRAM");
    if (!match) {
        pci->setProperty(GAPU_PROBE_PROP_NVRAM_INFO, "no-matching-dict");
        return;
    }
    IOService *nvram = IOService::waitForMatchingService(match, 0);
    match->release();
    if (!nvram) {
        pci->setProperty(GAPU_PROBE_PROP_NVRAM_INFO, "iodtnvram-absent");
        return;
    }

    // Strictly read-only inspection: never writes any NVRAM variable in kernel.
    bool hasProxy = nvram->getProperty("nvram-proxy-data") != nullptr;
    bool hasBootArgs = nvram->getProperty("boot-args") != nullptr;
    char summary[96];
    snprintf(summary, sizeof(summary), "present=1,proxy_data=%d,boot_args=%d",
             hasProxy ? 1 : 0, hasBootArgs ? 1 : 0);
    pci->setProperty(GAPU_PROBE_PROP_NVRAM_INFO, summary);
    nvram->release();
}

void inspectMatched610M(IOPCIDevice *pci, const gapu_asic_profile_t *prof) {
    // Avoid double-probing the same IOPCIDevice instance.
    if (pci->getProperty(GAPU_PROBE_PROP_ACTIVE) != nullptr) {
        return;
    }

    const uint16_t vendorId  = pci->configRead16(kIOPCIConfigVendorID);
    const uint16_t deviceId  = pci->configRead16(kIOPCIConfigDeviceID);
    const uint8_t  revId     = pci->configRead8(kIOPCIConfigRevisionID);
    const uint32_t classCode = pci->configRead32(kIOPCIConfigRevisionID) >> 8;
    const uint32_t bdf       = (static_cast<uint32_t>(pci->getBusNumber()) << 8) |
                               (static_cast<uint32_t>(pci->getDeviceNumber()) << 3) |
                               static_cast<uint32_t>(pci->getFunctionNumber());

    pci->setProperty(GAPU_PROBE_PROP_ACTIVE, kOSBooleanTrue);
    setU32Prop(pci, GAPU_PROBE_PROP_BDF, bdf);
    setU32Prop(pci, GAPU_PROBE_PROP_VENDOR_ID, vendorId);
    setU32Prop(pci, GAPU_PROBE_PROP_DEVICE_ID, deviceId);
    setU32Prop(pci, GAPU_PROBE_PROP_REV_ID, revId);
    setU32Prop(pci, GAPU_PROBE_PROP_CLASS_CODE, classCode);
    pci->setProperty(GAPU_PROBE_PROP_FAMILY, prof->name);

    IODeviceMemory *bar0 = pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
    IODeviceMemory *bar2 = pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress2);
    IODeviceMemory *bar5 = pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress5);

    const uint64_t bar0Phys = bar0 ? static_cast<uint64_t>(bar0->getPhysicalAddress()) : 0;
    const uint64_t bar0Size = bar0 ? static_cast<uint64_t>(bar0->getLength()) : 0;
    const uint64_t bar2Phys = bar2 ? static_cast<uint64_t>(bar2->getPhysicalAddress()) : 0;
    const uint64_t bar2Size = bar2 ? static_cast<uint64_t>(bar2->getLength()) : 0;
    const uint64_t bar5Phys = bar5 ? static_cast<uint64_t>(bar5->getPhysicalAddress()) : 0;
    const uint64_t bar5Size = bar5 ? static_cast<uint64_t>(bar5->getLength()) : 0;

    setU64Prop(pci, GAPU_PROBE_PROP_BAR0_PHYS, bar0Phys);
    setU64Prop(pci, GAPU_PROBE_PROP_BAR0_SIZE, bar0Size);
    setU64Prop(pci, GAPU_PROBE_PROP_BAR2_PHYS, bar2Phys);
    setU64Prop(pci, GAPU_PROBE_PROP_BAR2_SIZE, bar2Size);
    setU64Prop(pci, GAPU_PROBE_PROP_BAR5_PHYS, bar5Phys);
    setU64Prop(pci, GAPU_PROBE_PROP_BAR5_SIZE, bar5Size);

    SYSLOG("gapu", "[probe] matched %s (%04x:%04x rev=%02x bdf=%02x:%02x.%u) BAR0=%lluMB BAR5=%lluKB",
           prof->name, vendorId, deviceId, revId,
           pci->getBusNumber(), pci->getDeviceNumber(), pci->getFunctionNumber(),
           bar0Size >> 20, bar5Size >> 10);

    // Map BAR5 uncached (needed for status reads + MM_INDEX/MM_INDEX_HI selector when UMA > BAR0).
    IOMemoryMap *mmioMap = bar5 ? bar5->map(kIOMapInhibitCache) : nullptr;
    auto *mmio = mmioMap ? reinterpret_cast<volatile uint8_t *>(mmioMap->getVirtualAddress()) : nullptr;
    const size_t mmioLen = mmioMap ? static_cast<size_t>(mmioMap->getLength()) : 0;

    uint32_t memsizeMB = 0;
    if (mmioRead32(mmio, mmioLen, kRegRccConfigMemsize * 4u, &memsizeMB)) {
        setU32Prop(pci, GAPU_PROBE_PROP_MEMSIZE_MB, memsizeMB);
    }

    // Read IP Discovery TMR from VRAM tail (vram_size - 64 KiB): direct BAR0 map when
    // UMA fits inside BAR0, or MM_INDEX/MM_INDEX_HI/MM_DATA when UMA > BAR0 (e.g. 512MB / 256MB).
    gapu_ipdisc_view_t ipView {};
    bool ipDiscValid = false;
    uint8_t *ipBuf = nullptr;

    uint64_t vramBytes = static_cast<uint64_t>(memsizeMB) << 20;
    if (vramBytes == 0) {
        vramBytes = bar0Size;
    }
    if (vramBytes >= kIpDiscTmrTailOffset) {
        const uint64_t tmrOff = vramBytes - kIpDiscTmrTailOffset;
        ipBuf = static_cast<uint8_t *>(IOMalloc(kIpDiscTmrSize));
        if (ipBuf) {
            memset(ipBuf, 0, kIpDiscTmrSize);
            bool haveRaw = false;
            if (bar0 && tmrOff + kIpDiscTmrSize <= bar0Size) {
                if (IOMemoryMap *tmrMap = bar0->createMappingInTask(
                        kernel_task, 0, kIOMapAnywhere | kIOMapWriteCombineCache | kIOMapReadOnly,
                        tmrOff, kIpDiscTmrSize)) {
                    const auto *src = reinterpret_cast<const volatile uint8_t *>(tmrMap->getVirtualAddress());
                    for (size_t i = 0; i < kIpDiscTmrSize; ++i) {
                        ipBuf[i] = src[i];
                    }
                    tmrMap->release();
                    haveRaw = true;
                }
            } else if (mmio) {
                haveRaw = probeReadVramViaMmIndex(mmio, mmioLen, tmrOff, ipBuf, kIpDiscTmrSize);
            }

            if (haveRaw && gapu_ipdisc_parse(ipBuf, kIpDiscTmrSize, &ipView) == GAPU_IPDISC_OK) {
                ipDiscValid = true;
                setU32Prop(pci, GAPU_PROBE_PROP_IPDISC_SIG, GAPU_IPDISC_BINARY_SIG);
                if (auto *raw = OSData::withBytes(ipBuf, static_cast<unsigned int>(ipView.binary_size))) {
                    pci->setProperty(GAPU_PROBE_PROP_IPDISC_RAW, raw);
                    raw->release();
                }
                SYSLOG("gapu", "[probe] IP Discovery OK (off=0x%llx): bin=%uB ipds=v%u die0_ips=%u",
                       static_cast<unsigned long long>(tmrOff),
                       ipView.binary_size, ipView.ipds_ver, ipView.die0_ip_count);
            } else {
                setU32Prop(pci, GAPU_PROBE_PROP_IPDISC_SIG, 0);
                SYSLOG("gapu", "[probe] IP Discovery invalid/absent at VRAM+0x%llx (haveRaw=%d)",
                       static_cast<unsigned long long>(tmrOff), haveRaw ? 1 : 0);
            }
        }
    }

    // Use dynamic IP Discovery segment bases for GCMC_VM_FB_* and DCN OTG0/1 read-only checks.
    if (ipDiscValid && ipBuf && mmio) {
        uint32_t offBytes = 0;
        uint32_t val = 0;
        if (gapu_ipdisc_reg_byte_offset(ipBuf, kIpDiscTmrSize, &ipView,
                                        GAPU_HWID_GC, 0, 0, kRegGcMcVmFbOffset, &offBytes) &&
            mmioRead32(mmio, mmioLen, offBytes, &val)) {
            setU32Prop(pci, GAPU_PROBE_PROP_FB_OFFSET, val);
        }
        if (gapu_ipdisc_reg_byte_offset(ipBuf, kIpDiscTmrSize, &ipView,
                                        GAPU_HWID_GC, 0, 0, kRegGcMcVmFbLocationBase, &offBytes) &&
            mmioRead32(mmio, mmioLen, offBytes, &val)) {
            setU32Prop(pci, GAPU_PROBE_PROP_FB_LOC_BASE, val);
        }
        if (gapu_ipdisc_reg_byte_offset(ipBuf, kIpDiscTmrSize, &ipView,
                                        GAPU_HWID_GC, 0, 0, kRegGcMcVmFbLocationTop, &offBytes) &&
            mmioRead32(mmio, mmioLen, offBytes, &val)) {
            setU32Prop(pci, GAPU_PROBE_PROP_FB_LOC_TOP, val);
        }

        uint32_t gopMask = 0;
        if (gapu_ipdisc_reg_byte_offset(ipBuf, kIpDiscTmrSize, &ipView,
                                        GAPU_HWID_DMU, 0, 2, kRegDcnOtg0Control, &offBytes) &&
            mmioRead32(mmio, mmioLen, offBytes, &val) && (val & 1u) != 0u) {
            gopMask |= 1u;
        }
        if (gapu_ipdisc_reg_byte_offset(ipBuf, kIpDiscTmrSize, &ipView,
                                        GAPU_HWID_DMU, 0, 2, kRegDcnOtg1Control, &offBytes) &&
            mmioRead32(mmio, mmioLen, offBytes, &val) && (val & 1u) != 0u) {
            gopMask |= 2u;
        }
        setU32Prop(pci, GAPU_PROBE_PROP_GOP_ACTIVE, gopMask);
        SYSLOG("gapu", "[probe] memsize=%uMB gop_otg_mask=0x%x", memsizeMB, gopMask);
    }

    if (ipBuf) {
        IOFree(ipBuf, kIpDiscTmrSize);
    }
    if (mmioMap) {
        mmioMap->release();
    }

    probeAcpiVfctReadOnly(pci, vendorId, deviceId);
    probeNvramReadOnly(pci);
}

bool onPciDevicePublished(void * /*target*/, void * /*refCon*/,
                          IOService *newService, IONotifier * /*notifier*/) {
    auto *pci = OSDynamicCast(IOPCIDevice, newService);
    if (!pci) {
        return true;
    }

    const uint16_t vendorId  = pci->configRead16(kIOPCIConfigVendorID);
    const uint16_t deviceId  = pci->configRead16(kIOPCIConfigDeviceID);
    const uint32_t classCode = pci->configRead32(kIOPCIConfigRevisionID) >> 8;

    const gapu_asic_profile_t *prof = gapu_match_pci_device(vendorId, deviceId, classCode);
    if (prof != nullptr) {
        inspectMatched610M(pci, prof);
    }
    return true;
}

} // namespace

namespace GapuProbe {

void start() {
    OSDictionary *match = IOService::serviceMatching("IOPCIDevice");
    if (!match) {
        SYSLOG("gapu", "[probe] failed to build IOPCIDevice matching dict");
        return;
    }

    gPciNotifier = IOService::addMatchingNotification(
        gIOPublishNotification, match, onPciDevicePublished, nullptr, nullptr, 0);
    match->release();

    if (gPciNotifier) {
        SYSLOG("gapu", "[probe] read-only Phase 0 hardware probe armed (zero hooks, zero writes)");
    } else {
        SYSLOG("gapu", "[probe] failed to register IOPCIDevice publish observer");
    }
}

} // namespace GapuProbe
