// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_VCN_VCN3_HPP
#define GARNETAPU_VCN_VCN3_HPP

#include <Headers/kern_patcher.hpp>
#include <stdint.h>

namespace GapuVcn3 {

bool init();

// Install _Phw_SwSmu_PowerGateVcn hook in AMDRadeonX6000HWLibs (Optional tier).
bool installHWLibsHooks(KernelPatcher &patcher, size_t hwLibsIndex);

// Install MMHUB 2.3/2.4 VM remap + waitForStamp poller in AMDRadeonX6000 (Optional tier).
bool installX6000Hooks(KernelPatcher &patcher, size_t x6000Index);

// Runtime VCN clock boost mode (debug.gapu_vcnboost: 0=off, 1=auto 3s idle decay, 2=always).
bool setVcnBoostMode(int mode);
int  getVcnBoostMode();

} // namespace GapuVcn3

#endif // GARNETAPU_VCN_VCN3_HPP
