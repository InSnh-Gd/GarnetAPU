// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_VBIOS_VFCT_HPP
#define GARNETAPU_VBIOS_VFCT_HPP

#include "pci_owner.hpp"

namespace GapuVbiosVfct {

// Extract ACPI VFCT VBIOS, validate/augment Option ROM header & checksum, and
// publish ATY,bin_image on IOPCIDevice (never overwrites an explicit override).
bool attachToDevice(GapuDeviceRecord &rec);

} // namespace GapuVbiosVfct

#endif // GARNETAPU_VBIOS_VFCT_HPP
