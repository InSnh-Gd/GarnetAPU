// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_HW_IP_SMU13_HPP
#define GARNETAPU_HW_IP_SMU13_HPP

#include "pci_owner.hpp"

#include <Headers/kern_patcher.hpp>
#include <stdint.h>

namespace GapuSmu13 {

bool init();

// Hook _smu_sw_init / _smu_hw_init / _smu_hw_exit / _smu_sw_exit in HWLibs (Core tier).
bool installHWLibsHooks(KernelPatcher &patcher, size_t hwLibsIndex);

// Serialized SMU 13.0.5 (gc_10_3_6) / SMU 13.0.8 (gc_10_3_7) mailbox transactions.
bool sendMessage(GapuDeviceRecord &rec, uint32_t msgId, uint32_t param, uint32_t *outArg);
bool getSmuVersion(GapuDeviceRecord &rec, uint32_t *outVer);
bool gfxOffControl(GapuDeviceRecord &rec, bool allow);
void disallowGfxOffAndZstates(GapuDeviceRecord &rec);
bool powerGateVcn(GapuDeviceRecord &rec, bool gate);
bool setVcnMinClockMHz(GapuDeviceRecord &rec, uint32_t mhz);

} // namespace GapuSmu13

#endif // GARNETAPU_HW_IP_SMU13_HPP
