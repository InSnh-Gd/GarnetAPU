// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_UMD_CS_PATCH_HPP
#define GARNETAPU_UMD_CS_PATCH_HPP

#include <Headers/kern_patcher.hpp>

namespace GapuCsPatch {

// Install stock-AMFI-safe _cs_validate_range / _cs_validate_page hook (Optional tier).
// Disabled cleanly by -gapunoumd or when an Apple-native Navi 2x dGPU coexists.
bool installKernelHooks(KernelPatcher &patcher);

// Number of userspace code pages patched since boot.
uint64_t getPatchedPageCount();

} // namespace GapuCsPatch

#endif // GARNETAPU_UMD_CS_PATCH_HPP
