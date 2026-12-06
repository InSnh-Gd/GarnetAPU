// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_VBIOS_VFCT_HPP
#define GARNETAPU_VBIOS_VFCT_HPP

#include "pci_owner.hpp"

#include <Headers/kern_patcher.hpp>
#include <libkern/c++/OSData.h>

namespace GapuVbiosVfct {

// Resolve AppleACPIPlatformExpert::getACPITableData from BootKC AppleACPIPlatform
// (read-only symbol lookup — macOS 26 Tahoe keeps ACPI tables private in fACPITables).
bool resolveAcpiSymbols(KernelPatcher &patcher, size_t acpiKextIndex);

// Copy an ACPI table by 4-char signature (caller must release returned OSData*).
// Uses getACPITableData(acpi, name, 0) on Tahoe 26 with "ACPI Tables" dict fallback.
OSData *copyAcpiTable(const char *tableName);

// Extract ACPI VFCT VBIOS, validate/augment Option ROM header & checksum, and
// publish ATY,bin_image on IOPCIDevice (never overwrites an explicit override).
bool attachToDevice(GapuDeviceRecord &rec);

} // namespace GapuVbiosVfct

#endif // GARNETAPU_VBIOS_VFCT_HPP
