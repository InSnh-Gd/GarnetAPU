// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_VCN_VCN3_HPP
#define GARNETAPU_VCN_VCN3_HPP

#include "pci_owner.hpp"

#include <Headers/kern_patcher.hpp>
#include <IOKit/IOMemoryDescriptor.h>
#include <stdint.h>

namespace GapuVcn3 {

bool init();

// Install _Phw_SwSmu_PowerGateVcn hook in AMDRadeonX6000HWLibs (Optional tier).
bool installHWLibsHooks(KernelPatcher &patcher, size_t hwLibsIndex);

// Install MMHUB 2.3/2.4 VM remap, VCN commit serialization, waitForStamp, and
// AMDHWGart resolver in AMDRadeonX6000 (Optional tier).
bool installX6000Hooks(KernelPatcher &patcher, size_t x6000Index);

// Runtime VCN clock boost mode (debug.gapu_vcnboost: 0=off, 1=auto 3s idle decay, 2=always).
bool setVcnBoostMode(int mode);
int  getVcnBoostMode();

// D17 shared VCN serialization lock (shared between AppleGVA/AMDRadeonX6000 and
// AMDGarnetAPUVcnUserClient).
void lockVcn();
void unlockVcn();

// Shared SMU/VCN power-gate + boost state machine for AV1/VP9 MediaExtension submissions.
// Caller MUST hold lockVcn() around prepareHardwareForDecode() .. releaseHardwareAfterDecode().
bool prepareHardwareForDecode(GapuDeviceRecord &rec);
void releaseHardwareAfterDecode(GapuDeviceRecord &rec);

// Lock-free query: true while AMDGarnetAPUVcnUserClient holds an active AV1/VP9 decode ref
// (used by SMU _smu_power_control so Apple cannot power-gate VCN0 mid-frame without AB/BA locks).
bool isMediaExtActive();

// Map/unmap a prepared IOMemoryDescriptor into Apple's live MMHUB VMID 0 GART
// when MMMC_VM_AGP is disabled/unconfigured. Caller must NOT hold lockVcn().
bool mapBufferToVmid0Gart(GapuDeviceRecord   &rec,
                          IOMemoryDescriptor *desc,
                          bool                readOnly,
                          uint64_t           *outGpuMcAddr);
void unmapBufferFromVmid0Gart(GapuDeviceRecord   &rec,
                              IOMemoryDescriptor *desc,
                              uint64_t            gpuMcAddr);

} // namespace GapuVcn3

#endif // GARNETAPU_VCN_VCN3_HPP
