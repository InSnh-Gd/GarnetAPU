// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_UMD_IGPU_IDENTITY_HPP
#define GARNETAPU_UMD_IGPU_IDENTITY_HPP

#include <Headers/kern_patcher.hpp>

namespace GapuIgpuIdentity {

// Install AMDGraphicsAccelerator::{createHWInterface, populateAccelConfig} hooks in AMDRadeonX6000.
bool installX6000Hooks(KernelPatcher &patcher, size_t x6000Index);

// Register minimal debug.gapu_vcnboost and debug.gapu_status BSD sysctls.
void registerSysctls();

} // namespace GapuIgpuIdentity

#endif // GARNETAPU_UMD_IGPU_IDENTITY_HPP
