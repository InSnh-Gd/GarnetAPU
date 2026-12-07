// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_PROBE_HPP
#define GARNETAPU_PROBE_HPP

namespace GapuProbe {

// Start the read-only hardware probe observer (-gapuprobe).
// Zero PCI spoofing, zero Apple kext hooks, zero MMIO/NVRAM writes.
void start();

} // namespace GapuProbe

#endif // GARNETAPU_PROBE_HPP
