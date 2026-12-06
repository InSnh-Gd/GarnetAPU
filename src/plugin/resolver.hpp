// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_RESOLVER_HPP
#define GARNETAPU_RESOLVER_HPP

#include <Headers/kern_patcher.hpp>
#include <stddef.h>
#include <stdint.h>

enum class GapuHookTier : uint8_t {
    Core = 0,     // Failure disables GarnetAPU takeover for safety (fail-closed)
    Optional = 1, // Failure degrades only the named subsystem cleanly
};

struct GapuHookSpec {
    const char        *symbol;
    mach_vm_address_t  replacement;
    mach_vm_address_t *original;
    const uint8_t     *prologuePattern; // Optional masked byte check at symbol entry
    const uint8_t     *prologueMask;    // NULL => exact match for prologuePattern
    size_t             prologueLen;
    GapuHookTier       tier;
    const char        *subsystem;
};

struct GapuResolveSummary {
    size_t applied;
    size_t optionalFailed;
    bool   coreFailed;
};

namespace GapuResolver {

// Resolve symbols and validate optional prologue masks before routing via Lilu.
// Never uses hardcoded per-build RVAs; stops immediately if any Core hook fails.
bool applyHooks(KernelPatcher      &patcher,
                size_t              kextIndex,
                const GapuHookSpec *specs,
                size_t              count,
                GapuResolveSummary *outSummary);

} // namespace GapuResolver

#endif // GARNETAPU_RESOLVER_HPP
