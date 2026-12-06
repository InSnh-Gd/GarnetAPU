// SPDX-License-Identifier: MIT
#include "cs_patch.hpp"

#include "gapu_contract.h"
#include "gapu_pattern.h"
#include "mode_policy.hpp"
#include "pci_owner.hpp"
#include "resolver.hpp"

#include <Headers/kern_mach.hpp>
#include <Headers/kern_util.hpp>
#include <mach/memory_object_types.h>
#include <mach/vm_prot.h>
#include <mach/vm_types.h>
#include <stdint.h>
#include <string.h>
#include <sys/proc.h>

namespace {

// Verified on live macOS 26.7.2 (25G332) x86_64h:
// Addr2V2::Gfx10Lib::HwlComputePipeBankXor has an identical 35-byte prologue in BOTH
// on-disk AMDRadeonX6000GLDriver (0x8bab0, unique 1/1) AND Cryptex shared-cache
// AMDRadeonX6000MTLDriver (unslid VA 0x7ffb1125ce50, unique 1/1; stays within 1 page).
// Replacing the prologue with `mov dword ptr [rdx+4], 0; xor eax, eax; ret` guarantees
// pOut->pipeBankXor = 0 and returns ADDR_OK without relying on caller zero-init.
static constexpr uint8_t kGfx10PipeBankXorFind[35] = {
    0x55, 0x48, 0x89, 0xe5,                               // push rbp; mov rbp, rsp
    0x8b, 0x46, 0x0c,                                     // mov eax, [rsi+0xc]
    0x8b, 0x8c, 0x87, 0x88, 0x00, 0x00, 0x00,             // mov ecx, [rdi+rax*4+0x88]
    0x41, 0x89, 0xc8,                                     // mov r8d, ecx
    0x41, 0x81, 0xe0, 0x00, 0x06, 0x00, 0x00,             // and r8d, 0x600
    0x31, 0xc0,                                           // xor eax, eax
    0x41, 0x81, 0xf8, 0x00, 0x02, 0x00, 0x00,             // cmp r8d, 0x200
    0x75, 0x7e,                                           // jne +0x7e
};

// Mask out byte 34 (jne rel8 branch displacement) so minor compiler reordering across
// macOS sub-versions still matches uniquely on the 34-byte prologue + addrlib checks.
static constexpr uint8_t kGfx10PipeBankXorMask[35] = {
    0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0x00,
};

static constexpr uint8_t kGfx10PipeBankXorReplace[35] = {
    0xc7, 0x42, 0x04, 0x00, 0x00, 0x00, 0x00,             // mov dword ptr [rdx+4], 0
    0x31, 0xc0,                                           // xor eax, eax (ADDR_OK)
    0xc3,                                                 // ret
    // Remaining 25 bytes unchanged (never executed; preserves exact 35-byte span)
    0x88, 0x00, 0x00, 0x00,
    0x41, 0x89, 0xc8,
    0x41, 0x81, 0xe0, 0x00, 0x06, 0x00, 0x00,
    0x31, 0xc0,
    0x41, 0x81, 0xf8, 0x00, 0x02, 0x00, 0x00,
    0x75, 0x7e,
};

struct GapuUmdCodePatch {
    const char    *label;
    const uint8_t *find;
    const uint8_t *mask;
    const uint8_t *replace;
    size_t         len;
};

struct GapuUmdVmPatch {
    const char    *label;
    uint64_t       unslidAddr;  // dyld shared cache unslid VA (added to gSharedCacheSlide)
    const uint8_t *find;
    const uint8_t *mask;
    const uint8_t *replace;
    size_t         verifyLen;
    size_t         writeLen;
};

static const GapuUmdCodePatch kUmdPatches[] = {
    {
        "Tahoe25G332_Gfx10Lib_HwlComputePipeBankXor",
        kGfx10PipeBankXorFind,
        kGfx10PipeBankXorMask,
        kGfx10PipeBankXorReplace,
        sizeof(kGfx10PipeBankXorFind),
    },
};
static constexpr size_t kUmdPatchCount = sizeof(kUmdPatches) / sizeof(kUmdPatches[0]);

static const GapuUmdVmPatch kUmdVmPatches[] = {
    {
        "Tahoe25G332_MTLDriver_HwlComputePipeBankXor",
        0x7FFB1125CE50ULL,
        kGfx10PipeBankXorFind,
        kGfx10PipeBankXorMask,
        kGfx10PipeBankXorReplace,
        sizeof(kGfx10PipeBankXorFind),
        10u,
    },
};
static constexpr size_t kUmdVmPatchCount = sizeof(kUmdVmPatches) / sizeof(kUmdVmPatches[0]);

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

using VmSharedRegionSlideFn = int (*)(uint32_t                 slide,
                                      mach_vm_offset_t         entryStartAddress,
                                      mach_vm_size_t           entrySize,
                                      mach_vm_offset_t         slideStart,
                                      mach_vm_size_t           slideSize,
                                      mach_vm_offset_t         slidMapping,
                                      memory_object_control_t  srFileControl);

using TaskSetMainThreadQosFn = void (*)(task_t task, thread_t mainThread);
using GetTaskMapFn           = vm_map_t (*)(task_t task);
using VmMapReadUserFn        = kern_return_t (*)(vm_map_t         map,
                                                 vm_map_address_t srcAddr,
                                                 void            *dstKernel,
                                                 vm_size_t        size);
using VmMapWriteUserFn       = kern_return_t (*)(vm_map_t         map,
                                                 const void      *srcKernel,
                                                 vm_map_address_t dstAddr,
                                                 vm_size_t        size);
using VmProtectFn            = kern_return_t (*)(vm_map_t         map,
                                                 vm_offset_t      start,
                                                 vm_size_t        size,
                                                 boolean_t        setMaximum,
                                                 vm_prot_t        newProtection);

mach_vm_address_t   gOrgCsValidateRange    = 0;
mach_vm_address_t   gOrgCsValidatePage     = 0;
mach_vm_address_t   gOrgVmSharedSlide      = 0;
mach_vm_address_t   gOrgTaskSetMainQos     = 0;

GetTaskMapFn        gGetTaskMap            = nullptr;
VmMapReadUserFn     gVmMapReadUser         = nullptr;
VmMapWriteUserFn    gVmMapWriteUser        = nullptr;
VmProtectFn         gVmProtect             = nullptr;

uint32_t            gSharedCacheSlide      = 0;
bool                gSharedSlideCaptured   = false;
bool                gVmBackendReady        = false;
uint64_t            gPatchedPages          = 0;

bool shouldPatchUserspaceCommon() {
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
    return true;
}

bool shouldPatchCsPages() {
    return shouldPatchUserspaceCommon() && kUmdPatchCount > 0;
}

bool shouldPatchVmPages() {
    // Under Full SIP + Stock AMFI, Backend 1 (_cs_validate_range) patches both on-disk GLDriver
    // and Cryptex shared-cache MTLDriver pages cleanly before CS validation without triggering
    // CS_KILL. Backend 2 (vm_protect) is opt-in via gapuumd=vm.
    return GapuModePolicy::config().umdBackend == 2 &&
           shouldPatchUserspaceCommon() && gVmBackendReady && gSharedSlideCaptured &&
           kUmdVmPatchCount > 0;
}

void applyPatchesToValidatedRange(void *writableData, size_t len) {
    if (!writableData || len == 0 || !shouldPatchCsPages()) {
        return;
    }
    auto *bytes = static_cast<uint8_t *>(writableData);
    for (size_t i = 0; i < kUmdPatchCount; ++i) {
        const GapuUmdCodePatch &p = kUmdPatches[i];
        size_t off = 0;
        if (!gapu_pattern_find(bytes, len, p.find, p.mask, p.len, &off)) {
            continue;
        }
        // Toggle CR0.WP under Lilu's kernelWriteLock so RO code pages never fault on write.
        if (MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) == KERN_SUCCESS) {
            memcpy(bytes + off, p.replace, p.len);
            (void)MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
            ++gPatchedPages;
            if (gPatchedPages == 1u) {
                IOLog("GarnetAPU: umd patched '%s'\n", p.label);
            }
            DBGLOG("gapu", "[umd/cs] patched '%s' at +0x%zx (total=%llu)",
                   p.label, off, gPatchedPages);
        }
    }
}

bool applyVmPatch(vm_map_t map, const GapuUmdVmPatch &p) {
    if (!map || !p.find || !p.replace || p.verifyLen == 0 || p.verifyLen > 64u ||
        p.writeLen == 0 || p.writeLen > p.verifyLen ||
        !gVmMapReadUser || !gVmMapWriteUser || !gVmProtect) {
        return false;
    }
    const mach_vm_address_t addr = p.unslidAddr + static_cast<mach_vm_address_t>(gSharedCacheSlide);
    uint8_t probe[64] {};
    if (gVmMapReadUser(map, static_cast<vm_map_address_t>(addr), probe, static_cast<vm_size_t>(p.verifyLen)) != KERN_SUCCESS) {
        return false;
    }
    size_t matchOff = 0;
    if (!gapu_pattern_find(probe, p.verifyLen, p.find, p.mask, p.verifyLen, &matchOff) || matchOff != 0u) {
        return false; // Strict byte verification failed — never write blind.
    }

    const vm_offset_t pageStart = static_cast<vm_offset_t>(addr & ~static_cast<mach_vm_address_t>(PAGE_MASK));
    const vm_size_t   pageSpan  = (((addr + p.writeLen - 1u) & ~static_cast<mach_vm_address_t>(PAGE_MASK)) - pageStart) + PAGE_SIZE;

    kern_return_t kr = gVmProtect(map, pageStart, pageSpan, FALSE, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
    if (kr != KERN_SUCCESS) {
        return false;
    }
    kr = gVmMapWriteUser(map, p.replace, static_cast<vm_map_address_t>(addr), static_cast<vm_size_t>(p.writeLen));
    (void)gVmProtect(map, pageStart, pageSpan, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
    if (kr != KERN_SUCCESS) {
        return false;
    }
    ++gPatchedPages;
    DBGLOG("gapu", "[umd/vm] patched '%s' @ 0x%llx (total=%llu)",
           p.label, static_cast<unsigned long long>(addr), gPatchedPages);
    return true;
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

int hookVmSharedRegionSlide(uint32_t                 slide,
                            mach_vm_offset_t         entryStartAddress,
                            mach_vm_size_t           entrySize,
                            mach_vm_offset_t         slideStart,
                            mach_vm_size_t           slideSize,
                            mach_vm_offset_t         slidMapping,
                            memory_object_control_t  srFileControl) {
    if (!gSharedSlideCaptured && slide != 0u) {
        gSharedCacheSlide    = slide;
        gSharedSlideCaptured = true;
        DBGLOG("gapu", "[umd/vm] captured dyld shared cache slide=0x%x", slide);
    }
    auto orig = reinterpret_cast<VmSharedRegionSlideFn>(gOrgVmSharedSlide);
    return orig(slide, entryStartAddress, entrySize, slideStart, slideSize, slidMapping, srFileControl);
}

void hookTaskSetMainThreadQos(task_t task, thread_t mainThread) {
    auto orig = reinterpret_cast<TaskSetMainThreadQosFn>(gOrgTaskSetMainQos);
    orig(task, mainThread);

    if (!task || !shouldPatchVmPages() || !gGetTaskMap) {
        return;
    }
    vm_map_t map = gGetTaskMap(task);
    if (!map) {
        return;
    }
    for (size_t i = 0; i < kUmdVmPatchCount; ++i) {
        (void)applyVmPatch(map, kUmdVmPatches[i]);
    }
}

bool installCsBackend(KernelPatcher &patcher) {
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
        SYSLOG("gapu", "[umd] Backend 1 armed: _cs_validate_range (patterns=%zu)", kUmdPatchCount);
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
        SYSLOG("gapu", "[umd] Backend 1 armed: _cs_validate_page (patterns=%zu)", kUmdPatchCount);
        return true;
    }
    return false;
}

bool installVmBackend(KernelPatcher &patcher) {
    gGetTaskMap     = reinterpret_cast<GetTaskMapFn>(patcher.solveSymbol(KernelPatcher::KernelID, "_get_task_map"));
    gVmMapReadUser  = reinterpret_cast<VmMapReadUserFn>(patcher.solveSymbol(KernelPatcher::KernelID, "_vm_map_read_user"));
    gVmMapWriteUser = reinterpret_cast<VmMapWriteUserFn>(patcher.solveSymbol(KernelPatcher::KernelID, "_vm_map_write_user"));
    gVmProtect      = reinterpret_cast<VmProtectFn>(patcher.solveSymbol(KernelPatcher::KernelID, "_vm_protect"));

    if (!gGetTaskMap || !gVmMapReadUser || !gVmMapWriteUser || !gVmProtect) {
        SYSLOG("gapu", "[umd] Backend 2 VM helpers incomplete (taskMap=%d read=%d write=%d prot=%d)",
               gGetTaskMap ? 1 : 0, gVmMapReadUser ? 1 : 0, gVmMapWriteUser ? 1 : 0, gVmProtect ? 1 : 0);
        return false;
    }

    const GapuHookSpec vmSpecs[] = {
        {
            "_vm_shared_region_slide",
            reinterpret_cast<mach_vm_address_t>(hookVmSharedRegionSlide),
            &gOrgVmSharedSlide, nullptr, nullptr, 0, GapuHookTier::Optional, "umd"
        },
        {
            "_task_set_main_thread_qos",
            reinterpret_cast<mach_vm_address_t>(hookTaskSetMainThreadQos),
            &gOrgTaskSetMainQos, nullptr, nullptr, 0, GapuHookTier::Optional, "umd"
        },
    };
    GapuResolveSummary summary {};
    (void)GapuResolver::applyHooks(patcher, KernelPatcher::KernelID, vmSpecs, arrsize(vmSpecs), &summary);
    gVmBackendReady = (summary.applied == arrsize(vmSpecs));
    if (gVmBackendReady) {
        SYSLOG("gapu", "[umd] Backend 2 armed: vm_protect/vm_map_write_user (patterns=%zu)", kUmdVmPatchCount);
    }
    return gVmBackendReady;
}

} // namespace

namespace GapuCsPatch {

bool installKernelHooks(KernelPatcher &patcher) {
    if (GapuModePolicy::config().noUmd) {
        SYSLOG("gapu", "[umd] disabled by %s", GAPU_ARG_NOUMD);
        return true;
    }

    const int backend = GapuModePolicy::config().umdBackend; // 0=auto, 1=cs, 2=vm
    bool csOk = false;
    bool vmOk = false;

    if (backend == 0 || backend == 1) {
        csOk = installCsBackend(patcher);
    }
    if (backend == 2 || (backend == 0 && !csOk)) {
        vmOk = installVmBackend(patcher);
    }

    if (!csOk && !vmOk) {
        SYSLOG("gapu", "[umd] no userspace patch backend armed — relying on kernel swizzle remap");
        return false;
    }
    return true;
}

uint64_t getPatchedPageCount() {
    return gPatchedPages;
}

uint32_t getSharedCacheSlide() {
    return gSharedCacheSlide;
}

bool isVmBackendReady() {
    return gVmBackendReady;
}

} // namespace GapuCsPatch
