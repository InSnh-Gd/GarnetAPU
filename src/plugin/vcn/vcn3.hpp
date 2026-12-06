// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_VCN_VCN3_HPP
#define GARNETAPU_VCN_VCN3_HPP

#include "pci_owner.hpp"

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

// D17 shared VCN serialization lock (shared between AppleGVA and AMDGarnetAPUVcnUserClient).
void lockVcn();
void unlockVcn();

// Shared SMU/VCN power-gate + boost state machine for AV1/VP9 MediaExtension submissions.
// Caller MUST hold lockVcn() around prepareHardwareForDecode() .. releaseHardwareAfterDecode().
bool prepareHardwareForDecode(GapuDeviceRecord &rec);
void releaseHardwareAfterDecode(GapuDeviceRecord &rec);

} // namespace GapuVcn3

#endif // GARNETAPU_VCN_VCN3_HPP
