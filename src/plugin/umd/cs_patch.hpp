// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_UMD_CS_PATCH_HPP
#define GARNETAPU_UMD_CS_PATCH_HPP

#include <Headers/kern_patcher.hpp>

namespace GapuCsPatch {

// Install stock-AMFI-safe dual-backend UMD patch hooks (Optional tier):
//   Backend 1: _cs_validate_range / _cs_validate_page (with MachInfo::setKernelWriting)
//   Backend 2: _vm_shared_region_slide + _task_set_main_thread_qos + vm_protect/vm_map_write_user
// Disabled cleanly by -gapunoumd or when an Apple-native Navi 2x dGPU coexists.
bool installKernelHooks(KernelPatcher &patcher);

// Telemetry counters & runtime status.
uint64_t getPatchedPageCount();
uint32_t getSharedCacheSlide();
bool     isVmBackendReady();

} // namespace GapuCsPatch

#endif // GARNETAPU_UMD_CS_PATCH_HPP
