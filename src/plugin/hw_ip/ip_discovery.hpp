// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_HW_IP_DISCOVERY_HPP
#define GARNETAPU_HW_IP_DISCOVERY_HPP

#include "pci_owner.hpp"

#include <Headers/kern_patcher.hpp>

namespace GapuIpDiscovery {

bool init();

// Install HWLibs IP Discovery / GC version hooks (Core tier).
bool installHWLibsHooks(KernelPatcher &patcher, size_t hwLibsIndex);

// Install HWServices matching & init-scope hooks (Core tier).
bool installHWServicesHooks(KernelPatcher &patcher, size_t hwServicesIndex);

// Install selective decline hooks in AMDRadeonX6000Framebuffer (Core tier).
bool installAppleFramebufferDeclineHooks(KernelPatcher &patcher, size_t appleFbIndex);

// Thread-scoped ownership context for C callbacks inside HWLibs.
void              enterOwnedScope(GapuDeviceRecord *rec);
void              leaveOwnedScope();
GapuDeviceRecord *currentOwnedDevice();

} // namespace GapuIpDiscovery

#endif // GARNETAPU_HW_IP_DISCOVERY_HPP
