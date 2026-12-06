// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_MEM_VTRIM_HPP
#define GARNETAPU_MEM_VTRIM_HPP

#include <Headers/kern_patcher.hpp>

namespace GapuVtrim {

bool init();

// Resolve IOAccelMemory::{testAllEvent, pruneOrphanedMappings} in IOAcceleratorFamily2 (Optional).
bool resolveAccelFamilySymbols(KernelPatcher &patcher, size_t ioAccelIndex);

// Arm periodic Tier-1 vtrim timer if enabled by boot-args.
void startBackgroundTimer();

// Asynchronously schedule an immediate Tier-1 vtrim pass via thread_call
// (safe under allocation locks; zero synchronous re-entry).
void triggerSoon();

} // namespace GapuVtrim

#endif // GARNETAPU_MEM_VTRIM_HPP
