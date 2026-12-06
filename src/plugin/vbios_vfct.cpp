// SPDX-License-Identifier: MIT
#include "vbios_vfct.hpp"

#include "gapu_atom.h"
#include "gapu_contract.h"
#include "gapu_vfct.h"

#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>

namespace {

using GetAcpiTableDataFn = OSData *(*)(IOService *acpiExpert, const char *tableName, uint32_t tableIndex);
GetAcpiTableDataFn gGetAcpiTableData = nullptr;

} // namespace

namespace GapuVbiosVfct {

bool resolveAcpiSymbols(KernelPatcher &patcher, size_t acpiKextIndex) {
    mach_vm_address_t addr = patcher.solveSymbol(
        acpiKextIndex, "__ZN23AppleACPIPlatformExpert16getACPITableDataEPKcj");
    patcher.clearError();
    if (addr != 0) {
        gGetAcpiTableData = reinterpret_cast<GetAcpiTableDataFn>(addr);
        SYSLOG("gapu", "[vbios] resolved AppleACPIPlatformExpert::getACPITableData");
        return true;
    }
    SYSLOG("gapu", "[vbios] getACPITableData not resolved — using ACPI Tables property fallback");
    return false;
}

OSData *copyAcpiTable(const char *tableName) {
    if (!tableName) {
        return nullptr;
    }
    OSDictionary *match = IOService::serviceMatching("AppleACPIPlatformExpert");
    if (!match) {
        return nullptr;
    }
    IOService *acpi = IOService::waitForMatchingService(match, 0);
    match->release();
    if (!acpi) {
        return nullptr;
    }

    OSData *tbl = nullptr;
    // Primary on macOS 26 Tahoe: read directly from AppleACPIPlatformExpert::fACPITables.
    if (gGetAcpiTableData) {
        tbl = gGetAcpiTableData(acpi, tableName, 0u);
    }
    // Fallback for macOS 15 Sequoia and earlier where "ACPI Tables" is published in IORegistry.
    if (!tbl) {
        auto *tables = OSDynamicCast(OSDictionary, acpi->getProperty("ACPI Tables"));
        tbl = tables ? OSDynamicCast(OSData, tables->getObject(tableName)) : nullptr;
    }
    if (tbl) {
        tbl->retain();
    }
    acpi->release();
    return tbl;
}

bool attachToDevice(GapuDeviceRecord &rec) {
    if (!rec.pci) {
        return false;
    }

    // Preserve explicit OpenCore DeviceProperties ATY,bin_image override.
    if (rec.pci->getProperty(GAPU_PROP_ATY_BIN_IMAGE) != nullptr) {
        rec.pci->setProperty(GAPU_PROP_VBIOS_SOURCE, "override");
        SYSLOG("gapu", "[vbios] preserving existing ATY,bin_image override");
        return true;
    }

    OSData *vfct = copyAcpiTable("VFCT");
    if (!vfct || !vfct->getBytesNoCopy() || vfct->getLength() == 0) {
        rec.pci->setProperty(GAPU_PROP_VBIOS_SOURCE, "vfct-absent");
        if (vfct) {
            vfct->release();
        }
        return false;
    }

    const auto *tableBytes = static_cast<const uint8_t *>(vfct->getBytesNoCopy());
    const size_t tableLen  = static_cast<size_t>(vfct->getLength());

    gapu_vfct_image_t img {};
    if (gapu_vfct_extract_vbios(tableBytes, tableLen,
                                rec.realVendorId, rec.realDeviceId, &img) != GAPU_VFCT_OK) {
        rec.pci->setProperty(GAPU_PROP_VBIOS_SOURCE, "vfct-parse-failed");
        vfct->release();
        return false;
    }

    const uint8_t *rawRom = tableBytes + img.rom_offset;
    const size_t   rawLen = img.rom_length;
    gapu_atom_info_t info {};
    gapu_atom_status_t ast = gapu_atom_inspect(rawRom, rawLen, &info);

    bool ok = false;
    if (ast == GAPU_ATOM_OK && info.checksum_valid) {
        if (auto *romData = OSData::withBytes(rawRom, static_cast<unsigned int>(rawLen))) {
            rec.pci->setProperty(GAPU_PROP_ATY_BIN_IMAGE, romData);
            romData->release();
            rec.pci->setProperty(GAPU_PROP_VBIOS_SOURCE, "vfct");
            ok = true;
        }
    } else if (ast == GAPU_ATOM_OK) {
        // Augment into a 512-byte aligned buffer with updated block count & valid checksum.
        const size_t outCap = ((rawLen + 511u) & ~static_cast<size_t>(511u)) + 512u;
        auto *outBuf = static_cast<uint8_t *>(IOMalloc(outCap));
        if (outBuf) {
            size_t outLen = 0;
            if (gapu_atom_augment_vbios(rawRom, rawLen, outBuf, outCap, &outLen) == GAPU_ATOM_OK &&
                outLen > 0) {
                if (auto *romData = OSData::withBytes(outBuf, static_cast<unsigned int>(outLen))) {
                    rec.pci->setProperty(GAPU_PROP_ATY_BIN_IMAGE, romData);
                    romData->release();
                    rec.pci->setProperty(GAPU_PROP_VBIOS_SOURCE, "vfct-augmented");
                    ok = true;
                }
            }
            IOFree(outBuf, outCap);
        }
    }

    vfct->release();
    SYSLOG("gapu", "[vbios] VFCT attach=%d raw=%zuB atom_status=%d cksum=%d",
           ok ? 1 : 0, rawLen, static_cast<int>(ast), info.checksum_valid ? 1 : 0);
    return ok;
}

} // namespace GapuVbiosVfct
