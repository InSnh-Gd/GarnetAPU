// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_HW_IP_GC_GOLDEN_HPP
#define GARNETAPU_HW_IP_GC_GOLDEN_HPP

#include "pci_owner.hpp"

#include <Headers/kern_patcher.hpp>

namespace GapuGcGolden {

// Install GC 10.3.6/10.3.7 golden register, MMHUB ADM, PSP reset replay,
// UMA FB offset, and PCIe skip hooks in HWLibs.
bool installHWLibsHooks(KernelPatcher &patcher, size_t hwLibsIndex);

// Install AMDRadeonX6000 STB skip, swizzle remap, single-SDMA channel remap,
// and GPU restart golden-register replay hooks (Optional tier).
bool installX6000Hooks(KernelPatcher &patcher, size_t x6000Index);

// Apply verified 610M golden registers (GB_ADDR_CONFIG=0x42, GL2C_ADDR_MATCH_MASK, SDMA0).
void applyGoldenRegisters(GapuDeviceRecord &rec);

// Ensure MMMC_VM_MX_L1_TLB_CNTL (mmhubSeg1Base + 0x8F3) bit 6 (ENABLE_ADVANCED_DRIVER_MODEL) is set.
void applyMmhubAdmBit(GapuDeviceRecord &rec);

// Replay golden registers + MMHUB ADM bit + SMU DisallowGfxOff after GPU reset or S3 resume.
void replayPostResetState(GapuDeviceRecord &rec);

// Cache-line flush helper for bare-metal IH ring write-pointer coherency.
void flushCacheLine(const void *addr);

} // namespace GapuGcGolden

#endif // GARNETAPU_HW_IP_GC_GOLDEN_HPP
