// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_UMD_CS_PATCH_HPP
#define GARNETAPU_UMD_CS_PATCH_HPP

#include <Headers/kern_patcher.hpp>
#include <stddef.h>
#include <stdint.h>

namespace GapuCsPatch {

// Install stock-AMFI-safe dual-backend UMD patch hooks (Optional tier):
//   Backend 1 (default): _cs_validate_range / _cs_validate_page (with MachInfo::setKernelWriting)
//   Backend 2 (gapuumd=vm): dynamic TASK_DYLD_INFO / dyld_all_image_infos + 64-bit Mach-O __TEXT
//                           scanner triggered via IOGraphicsAccelerator2::newUserClient
// Disabled cleanly by -gapunoumd or when an Apple-native Navi 2x dGPU coexists.
bool installKernelHooks(KernelPatcher &patcher);

// Install Optional IOGraphicsAccelerator2::newUserClient hook in IOAcceleratorFamily2
// when Backend 2 (gapuumd=vm or CS fallback) is selected. Filtered strictly by
// GapuPciOwner::findByAccel(this).
bool installIOAccel2Hooks(KernelPatcher &patcher, size_t ioAccelIndex);

// Telemetry counters & runtime status.
uint64_t getPatchedPageCount();
uint32_t getSharedCacheSlide();
bool     isVmBackendReady();

} // namespace GapuCsPatch

#endif // GARNETAPU_UMD_CS_PATCH_HPP
