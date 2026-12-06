// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_HW_IP_GC_GOLDEN_HPP
#define GARNETAPU_HW_IP_GC_GOLDEN_HPP

#include "pci_owner.hpp"

#include <Headers/kern_patcher.hpp>

namespace GapuGcGolden {

// Install GC 10.3.6/10.3.7 golden register, UMA FB offset, and PCIe skip hooks in HWLibs.
bool installHWLibsHooks(KernelPatcher &patcher, size_t hwLibsIndex);

// Install AMDRadeonX6000 STB skip hook (Optional tier).
bool installX6000Hooks(KernelPatcher &patcher, size_t x6000Index);

// Apply verified 610M golden registers (GB_ADDR_CONFIG=0x42, GL2C_ADDR_MATCH_MASK, SDMA0).
void applyGoldenRegisters(GapuDeviceRecord &rec);

// Cache-line flush helper for bare-metal IH ring write-pointer coherency.
void flushCacheLine(const void *addr);

} // namespace GapuGcGolden

#endif // GARNETAPU_HW_IP_GC_GOLDEN_HPP
