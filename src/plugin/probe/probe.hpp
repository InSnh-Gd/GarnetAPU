// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_PROBE_HPP
#define GARNETAPU_PROBE_HPP

namespace GapuProbe {

// Start the Phase 0 strictly read-only hardware probe observer.
// Zero PCI spoofing, zero Apple kext hooks, zero MMIO/NVRAM writes.
void start();

} // namespace GapuProbe

#endif // GARNETAPU_PROBE_HPP
