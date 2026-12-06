// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_POWER_POWER_MGR_HPP
#define GARNETAPU_POWER_POWER_MGR_HPP

#include "pci_owner.hpp"

#include <Headers/kern_patcher.hpp>

namespace GapuPowerMgr {

using DisplayPowerCb = void (*)(void *ctx);

// Initialize S3 power-management locks and evaluate -gapunopm kill-switch (default ON).
bool init();

// Returns true unless -gapunopm kill-switch is present.
bool isEnabled();

// Hook AMDRadeonX6000_AMDGraphicsAccelerator::{internalDidSleep,internalDidWake} and
// AMDRadeonX6000_AMDHardware::willWake to order IH 5.2 suspend/resume and post-wake
// golden-register / MMHUB ADM / SMU DisallowGfxOff replay cleanly around S3 sleep/wake.
// Never emits unverified desktop S0ix SMU mailbox commands.
bool installX6000Hooks(KernelPatcher &patcher, size_t x6000Index);

// Register optional display-controller S3 callbacks (invoked unlocked on system S3 transitions).
void registerDisplayPowerHooks(DisplayPowerCb sleepCb, DisplayPowerCb wakeCb, void *ctx);
void unregisterDisplayPowerHooks();

// Query whether an owned device is currently in S3 sleep state.
bool isDeviceAsleep(const GapuDeviceRecord *rec);

} // namespace GapuPowerMgr

#endif // GARNETAPU_POWER_POWER_MGR_HPP
