// SPDX-License-Identifier: MIT
#include "cs_patch.hpp"

#include "gapu_contract.h"
#include "gapu_pattern.h"
#include "mode_policy.hpp"
#include "pci_owner.hpp"
#include "resolver.hpp"

#include <Headers/kern_util.hpp>
#include <mach/memory_object_types.h>
#include <stdint.h>
#include <string.h>

namespace {

// shortcut: exact Tahoe 26 AMDRadeonX6000MTLDriver/GLDriver Gfx10Lib::HwlComputePipeBankXor
// pattern bytes await online capture via tools/audit-userspace-macos.sh; table is empty until
// verified bytes are pinned, so zero unverified page mutations ever happen.
struct GapuUmdCodePatch {
    const char    *label;
    const uint8_t *find;
    const uint8_t *mask;
    const uint8_t *replace;
    size_t         len;
};

static const GapuUmdCodePatch *kUmdPatches     = nullptr;
static constexpr size_t        kUmdPatchCount  = 0;

using CsValidateRangeFn = boolean_t (*)(void                   *blobs,
                                        memory_object_t         pager,
                                        memory_object_offset_t  rangeOffset,
                                        const void             *data,
                                        memory_object_size_t    dataSize,
                                        unsigned               *tainted);

using CsValidatePageFn  = boolean_t (*)(void                   *blobs,
                                        memory_object_t         pager,
                                        memory_object_offset_t  pageOffset,
                                        const void             *data,
                                        unsigned               *tainted);

mach_vm_address_t gOrgCsValidateRange = 0;
mach_vm_address_t gOrgCsValidatePage  = 0;
uint64_t          gPatchedPages       = 0;

bool shouldPatchUserspace() {
    if (GapuModePolicy::config().noUmd || GapuPciOwner::isGlobalCoreFailed()) {
        return false;
    }
    if (GapuPciOwner::getOwnedDeviceCount() == 0) {
        return false;
    }
    // Never mutate shared AMDRadeonX6000MTLDriver/GLDriver pages if an Apple-native Navi 2x dGPU
    // coexists and relies on stock Navi 2x PipeBankXor behavior.
    if (GapuPciOwner::hasAppleNavi2xDgpu()) {
        return false;
    }
    return kUmdPatchCount > 0 && kUmdPatches != nullptr;
}

void applyPatchesToValidatedRange(void *writableData, size_t len) {
    if (!writableData || len == 0 || !shouldPatchUserspace()) {
        return;
    }
    auto *bytes = static_cast<uint8_t *>(writableData);
    for (size_t i = 0; i < kUmdPatchCount; ++i) {
        const GapuUmdCodePatch &p = kUmdPatches[i];
        size_t off = 0;
        if (gapu_pattern_find(bytes, len, p.find, p.mask, p.len, &off)) {
            memcpy(bytes + off, p.replace, p.len);
            ++gPatchedPages;
            DBGLOG("gapu", "[umd] patched '%s' at +0x%zx (total=%llu)",
                   p.label, off, gPatchedPages);
        }
    }
}

boolean_t hookCsValidateRange(void                   *blobs,
                              memory_object_t         pager,
                              memory_object_offset_t  rangeOffset,
                              const void             *data,
                              memory_object_size_t    dataSize,
                              unsigned               *tainted) {
    auto orig = reinterpret_cast<CsValidateRangeFn>(gOrgCsValidateRange);
    boolean_t ok = orig(blobs, pager, rangeOffset, data, dataSize, tainted);
    if (ok && data && dataSize > 0) {
        applyPatchesToValidatedRange(const_cast<void *>(data), static_cast<size_t>(dataSize));
    }
    return ok;
}

boolean_t hookCsValidatePage(void                   *blobs,
                             memory_object_t         pager,
                             memory_object_offset_t  pageOffset,
                             const void             *data,
                             unsigned               *tainted) {
    auto orig = reinterpret_cast<CsValidatePageFn>(gOrgCsValidatePage);
    boolean_t ok = orig(blobs, pager, pageOffset, data, tainted);
    if (ok && data) {
        applyPatchesToValidatedRange(const_cast<void *>(data), PAGE_SIZE);
    }
    return ok;
}

} // namespace

namespace GapuCsPatch {

bool installKernelHooks(KernelPatcher &patcher) {
    if (GapuModePolicy::config().noUmd) {
        SYSLOG("gapu", "[umd] disabled by %s", GAPU_ARG_NOUMD);
        return true;
    }

    const GapuHookSpec rangeSpec[] = {
        {
            "_cs_validate_range",
            reinterpret_cast<mach_vm_address_t>(hookCsValidateRange),
            &gOrgCsValidateRange, nullptr, nullptr, 0, GapuHookTier::Optional, "umd"
        },
    };
    GapuResolveSummary summary {};
    (void)GapuResolver::applyHooks(patcher, KernelPatcher::KernelID, rangeSpec, 1, &summary);
    if (summary.applied == 1) {
        SYSLOG("gapu", "[umd] armed stock-AMFI-safe _cs_validate_range hook (patterns=%zu)",
               kUmdPatchCount);
        return true;
    }

    const GapuHookSpec pageSpec[] = {
        {
            "_cs_validate_page",
            reinterpret_cast<mach_vm_address_t>(hookCsValidatePage),
            &gOrgCsValidatePage, nullptr, nullptr, 0, GapuHookTier::Optional, "umd"
        },
    };
    (void)GapuResolver::applyHooks(patcher, KernelPatcher::KernelID, pageSpec, 1, &summary);
    if (summary.applied == 1) {
        SYSLOG("gapu", "[umd] armed stock-AMFI-safe _cs_validate_page hook (patterns=%zu)",
               kUmdPatchCount);
        return true;
    }

    SYSLOG("gapu", "[umd] neither _cs_validate_range nor _cs_validate_page resolved — UMD patching inactive");
    return false;
}

uint64_t getPatchedPageCount() {
    return gPatchedPages;
}

} // namespace GapuCsPatch
