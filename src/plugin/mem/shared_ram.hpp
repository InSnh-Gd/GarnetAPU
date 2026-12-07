// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_MEM_SHARED_RAM_HPP
#define GARNETAPU_MEM_SHARED_RAM_HPP

#include <Headers/kern_patcher.hpp>
#include <stddef.h>
#include <stdint.h>

struct GapuDeviceRecord;

namespace GapuSharedRam {

bool init();

// Install Mechanism B 4-hook surface + scanout/dual-pool/DCC guards in AMDRadeonX6000.
bool installX6000Hooks(KernelPatcher &patcher, size_t x6000Index);

// Observability & vtrim helpers.
uint64_t getWiredSysmemBytes();
size_t   getWiredObjectCount();

// Snapshot up to maxOut live Mechanism-B-backed AMDAccelVidMemory* pointers belonging to accelObj.
// Caller MUST hold IOGraphicsAccelerator2::acceleratorLock() for accelObj while iterating results.
size_t   snapshotBackedVidMemoriesForAccel(void *accelObj, void **outPtrs, size_t maxOut);

// Verify vidMemObj still has a live, non-dying Mechanism-B backing entry.
bool     isBackedVidMemoryAlive(void *vidMemObj);

// Validate whether mcAddr lies strictly within lower real UMA [mcBase, mcBase + realUmaBytes).
bool     isLowerUmaAddress(void *hwMem, uint64_t mcAddr);

// Query lower real UMA bounds for an owned device (for Mode 3 'amtr' scanout validation).
bool     getUmaBounds(GapuDeviceRecord *rec, uint64_t *outMcBase, uint64_t *outRealUmaBytes);

} // namespace GapuSharedRam

#endif // GARNETAPU_MEM_SHARED_RAM_HPP
