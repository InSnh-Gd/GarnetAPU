// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_HW_IP_PSP13_HPP
#define GARNETAPU_HW_IP_PSP13_HPP

#include <Headers/kern_patcher.hpp>

namespace GapuPsp13 {

// Install PSP 13.0.5/13.0.8 & firmware substitution hooks in AMDRadeonX6000HWLibs (Core tier).
bool installHWLibsHooks(KernelPatcher &patcher, size_t hwLibsIndex);

} // namespace GapuPsp13

#endif // GARNETAPU_HW_IP_PSP13_HPP
