// SPDX-License-Identifier: MIT
#include "resolver.hpp"

#include "gapu_pattern.h"

#include <Headers/kern_util.hpp>

namespace GapuResolver {

bool applyHooks(KernelPatcher      &patcher,
                size_t              kextIndex,
                const GapuHookSpec *specs,
                size_t              count,
                GapuResolveSummary *outSummary) {
    GapuResolveSummary summary { 0, 0, false };

    if (specs == nullptr && count != 0) {
        summary.coreFailed = true;
        if (outSummary) {
            *outSummary = summary;
        }
        return false;
    }

    for (size_t i = 0; i < count; ++i) {
        const GapuHookSpec &spec = specs[i];
        const char *subsys = spec.subsystem ? spec.subsystem : "core";

        mach_vm_address_t addr = patcher.solveSymbol(kextIndex, spec.symbol);
        if (addr == 0) {
            patcher.clearError();
            if (spec.tier == GapuHookTier::Core) {
                SYSLOG("gapu", "[resolver] CORE symbol missing (%s): %s — aborting fail-closed",
                       subsys, spec.symbol);
                summary.coreFailed = true;
                break;
            }
            SYSLOG("gapu", "[resolver] optional symbol missing (%s): %s — degrading subsystem",
                   subsys, spec.symbol);
            ++summary.optionalFailed;
            continue;
        }

        if (spec.prologuePattern != nullptr && spec.prologueLen > 0) {
            const auto *liveBytes = reinterpret_cast<const uint8_t *>(addr);
            if (!gapu_pattern_match(liveBytes, spec.prologueLen,
                                    spec.prologuePattern, spec.prologueMask,
                                    spec.prologueLen)) {
                if (spec.tier == GapuHookTier::Core) {
                    SYSLOG("gapu", "[resolver] CORE prologue mismatch (%s): %s — aborting fail-closed",
                           subsys, spec.symbol);
                    summary.coreFailed = true;
                    break;
                }
                SYSLOG("gapu", "[resolver] optional prologue mismatch (%s): %s — degrading subsystem",
                       subsys, spec.symbol);
                ++summary.optionalFailed;
                continue;
            }
        }

        KernelPatcher::RouteRequest req(spec.symbol, spec.replacement,
                                        spec.original ? *spec.original : addr);
        // Always use routeMultipleLong (6-byte slotted MediumJump when slots exist):
        // avoids Lilu's multi-plugin ShortJump PANIC on BootKC targets and keeps all
        // prologues with RIP-relative instructions beyond +6B safe from 14B LongJump.
        bool ok = patcher.routeMultipleLong(kextIndex, &req, 1);
        if (!ok || patcher.getError() != KernelPatcher::Error::NoError) {
            auto err = patcher.getError();
            patcher.clearError();
            if (spec.tier == GapuHookTier::Core) {
                SYSLOG("gapu", "[resolver] CORE route failed (%s): %s (err=%d) — aborting fail-closed",
                       subsys, spec.symbol, static_cast<int>(err));
                summary.coreFailed = true;
                break;
            }
            SYSLOG("gapu", "[resolver] optional route failed (%s): %s (err=%d) — degrading subsystem",
                   subsys, spec.symbol, static_cast<int>(err));
            ++summary.optionalFailed;
            continue;
        }
        ++summary.applied;
    }

    if (outSummary) {
        *outSummary = summary;
    }
    return !summary.coreFailed;
}

} // namespace GapuResolver
