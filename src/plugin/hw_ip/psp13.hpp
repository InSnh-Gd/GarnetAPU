// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_HW_IP_PSP13_HPP
#define GARNETAPU_HW_IP_PSP13_HPP

#include <Headers/kern_patcher.hpp>
#include <stddef.h>

namespace GapuPsp13 {

// Install PSP 13.0.5/13.0.8 & firmware substitution hooks in AMDRadeonX6000HWLibs (Core tier).
bool installHWLibsHooks(KernelPatcher &patcher, size_t hwLibsIndex);

// Format compact PSP/FW substitution diagnostics for debug.gapu_status.
void formatDiag(char *buf, size_t cap);

} // namespace GapuPsp13

#endif // GARNETAPU_HW_IP_PSP13_HPP
