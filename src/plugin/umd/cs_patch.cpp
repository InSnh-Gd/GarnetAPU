// SPDX-License-Identifier: MIT
#include "cs_patch.hpp"

#include "gapu_contract.h"
#include "gapu_macho_scan.h"
#include "gapu_pattern.h"
#include "mode_policy.hpp"
#include "pci_owner.hpp"
#include "resolver.hpp"

#include <Headers/kern_mach.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOReturn.h>
#include <mach/memory_object_types.h>
#include <mach/task_info.h>
#include <mach/vm_param.h>
#include <mach/vm_prot.h>
#include <mach/vm_types.h>
#include <stdint.h>
#include <string.h>
#include <sys/proc.h>

namespace {

// Verified on live macOS 26.7.2 (25G332) x86_64h across all three AMD X6000 UMDs:
// Addr2V2::Gfx10Lib::HwlComputePipeBankXor has an identical 35-byte prologue (unique 1/1) in:
//   1. On-disk AMDRadeonX6000GLDriver (+0x8bab0)
//   2. Cryptex dyld_shared_cache AMDRadeonX6000MTLDriver (__TEXT + 0x188e50)
//   3. Cryptex dyld_shared_cache AMDRadeonVADriver2 (__TEXT + 0x81f20)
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

constexpr size_t kPipeBankXorWriteLen = 10u;
constexpr size_t kVmScanChunkBytes    = 16u * 1024u;
constexpr size_t kVmScanOverlapBytes  = 64u;
constexpr size_t kDyldBatchEntries    = 32u;
constexpr size_t kPathBufBytes        = 256u;
constexpr size_t kPatchedCacheSize    = 64u;

struct GapuUmdCodePatch {
    const char    *label;
    const uint8_t *find;
    const uint8_t *mask;
    const uint8_t *replace;
    size_t         len;
    size_t         writeLen;
};

static const GapuUmdCodePatch kUmdPatches[] = {
    {
        "Gfx10Lib_HwlComputePipeBankXor",
        kGfx10PipeBankXorFind,
        kGfx10PipeBankXorMask,
        kGfx10PipeBankXorReplace,
        sizeof(kGfx10PipeBankXorFind),
        kPipeBankXorWriteLen,
    },
};
static constexpr size_t kUmdPatchCount = sizeof(kUmdPatches) / sizeof(kUmdPatches[0]);

struct PatchedImageRecord {
    vm_map_t map;
    uint64_t loadAddr;
    uint64_t patchVa;
};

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

using NewUserClientFn   = IOReturn (*)(void     *accel,
                                       task_t    owningTask,
                                       void     *securityId,
                                       uint32_t  type,
                                       void    **outHandler);

using GetTaskMapFn             = vm_map_t (*)(task_t task);
using TaskInfoFn               = kern_return_t (*)(task_t                   targetTask,
                                                   task_flavor_t            flavor,
                                                   task_info_t              taskInfoOut,
                                                   mach_msg_type_number_t  *taskInfoCount);
using TaskGetAllImageInfoAddrFn = uint64_t (*)(task_t task);
using VmMapReadUserFn          = kern_return_t (*)(vm_map_t         map,
                                                   vm_map_address_t srcAddr,
                                                   void            *dstKernel,
                                                   vm_size_t        size);
using VmMapWriteUserFn         = kern_return_t (*)(vm_map_t         map,
                                                   const void      *srcKernel,
                                                   vm_map_address_t dstAddr,
                                                   vm_size_t        size);
using VmProtectFn              = kern_return_t (*)(vm_map_t         map,
                                                   vm_offset_t      start,
                                                   vm_size_t        size,
                                                   boolean_t        setMaximum,
                                                   vm_prot_t        newProtection);

mach_vm_address_t          gOrgCsValidateRange      = 0;
mach_vm_address_t          gOrgCsValidatePage       = 0;
mach_vm_address_t          gOrgNewUserClient        = 0;

GetTaskMapFn               gGetTaskMap              = nullptr;
TaskInfoFn                 gTaskInfo                = nullptr;
TaskGetAllImageInfoAddrFn  gTaskGetAllImageInfoAddr = nullptr;
VmMapReadUserFn            gVmMapReadUser           = nullptr;
VmMapWriteUserFn           gVmMapWriteUser          = nullptr;
VmProtectFn                gVmProtect               = nullptr;

IOLock                    *gVmCacheLock             = nullptr;
PatchedImageRecord         gPatchedCache[kPatchedCacheSize] {};
size_t                     gPatchedCacheCursor      = 0;

bool                       gCsBackendActive         = false;
bool                       gVmHelpersReady          = false;
bool                       gVmBackendReady          = false;
uint32_t                   gSharedCacheSlide        = 0;
uint64_t                   gPatchedPages            = 0;

const char *imageKindName(gapu_umd_image_kind_t kind) {
    switch (kind) {
    case GAPU_UMD_IMAGE_GL:  return "AMDRadeonX6000GLDriver";
    case GAPU_UMD_IMAGE_MTL: return "AMDRadeonX6000MTLDriver";
    case GAPU_UMD_IMAGE_VA2: return "AMDRadeonVADriver2";
    default:                 return "unknown";
    }
}

bool shouldPatchUserspaceCommon() {
    if (GapuModePolicy::config().noUmd || GapuPciOwner::isGlobalCoreFailed()) {
        return false;
    }
    if (GapuPciOwner::getOwnedDeviceCount() == 0) {
        return false;
    }
    // Never mutate shared AMDRadeonX6000MTLDriver/GLDriver/VADriver2 pages if an
    // Apple-native Navi 2x dGPU coexists and relies on stock Navi 2x PipeBankXor behavior.
    if (GapuPciOwner::hasAppleNavi2xDgpu()) {
        return false;
    }
    return true;
}

bool shouldPatchCsPages() {
    return shouldPatchUserspaceCommon() && kUmdPatchCount > 0;
}

bool shouldPatchVmPages() {
    const int backend = GapuModePolicy::config().umdBackend;
    const bool vmSelected = (backend == 2) || (backend == 0 && !gCsBackendActive);
    return vmSelected && shouldPatchUserspaceCommon() && gVmBackendReady;
}

bool lookupCachedPatchVa(vm_map_t map, uint64_t loadAddr, uint64_t *outPatchVa) {
    if (!gVmCacheLock || !map || loadAddr == 0u || !outPatchVa) {
        return false;
    }
    bool hit = false;
    IOLockLock(gVmCacheLock);
    for (size_t i = 0; i < kPatchedCacheSize; ++i) {
        if (gPatchedCache[i].map == map &&
            gPatchedCache[i].loadAddr == loadAddr &&
            gPatchedCache[i].patchVa != 0u) {
            *outPatchVa = gPatchedCache[i].patchVa;
            hit = true;
            break;
        }
    }
    IOLockUnlock(gVmCacheLock);
    return hit;
}

void rememberImageCached(vm_map_t map, uint64_t loadAddr, uint64_t patchVa) {
    if (!gVmCacheLock || !map || loadAddr == 0u || patchVa == 0u) {
        return;
    }
    IOLockLock(gVmCacheLock);
    for (size_t i = 0; i < kPatchedCacheSize; ++i) {
        if (gPatchedCache[i].map == map && gPatchedCache[i].loadAddr == loadAddr) {
            gPatchedCache[i].patchVa = patchVa;
            IOLockUnlock(gVmCacheLock);
            return;
        }
    }
    gPatchedCache[gPatchedCacheCursor].map      = map;
    gPatchedCache[gPatchedCacheCursor].loadAddr = loadAddr;
    gPatchedCache[gPatchedCacheCursor].patchVa  = patchVa;
    gPatchedCacheCursor = (gPatchedCacheCursor + 1u) % kPatchedCacheSize;
    IOLockUnlock(gVmCacheLock);
}

bool isAlreadyPatchedAt(vm_map_t map, uint64_t patchVa) {
    if (!map || patchVa == 0u || !gVmMapReadUser) {
        return false;
    }
    uint8_t cur[kPipeBankXorWriteLen] {};
    if (gVmMapReadUser(map, static_cast<vm_map_address_t>(patchVa),
                       cur, static_cast<vm_size_t>(sizeof(cur))) != KERN_SUCCESS) {
        return false;
    }
    return memcmp(cur, kGfx10PipeBankXorReplace, kPipeBankXorWriteLen) == 0;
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
        // Write strictly p.writeLen bytes (never clobber masked tail bytes such as jne rel8).
        if (MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) == KERN_SUCCESS) {
            memcpy(bytes + off, p.replace, p.writeLen);
            (void)MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
            const uint64_t total = __atomic_add_fetch(&gPatchedPages, 1u, __ATOMIC_RELAXED);
            if (total == 1u) {
                IOLog("GarnetAPU: umd patched '%s'\n", p.label);
            }
            DBGLOG("gapu", "[umd/cs] patched '%s' at +0x%zx (total=%llu)",
                   p.label, off, static_cast<unsigned long long>(total));
        }
    }
}

uint64_t getTaskDyldInfoAddr(task_t task) {
    if (!task) {
        return 0u;
    }
    if (gTaskInfo) {
        task_dyld_info_data_t dyldInfo {};
        mach_msg_type_number_t count = TASK_DYLD_INFO_COUNT;
        if (gTaskInfo(task, TASK_DYLD_INFO,
                      reinterpret_cast<task_info_t>(&dyldInfo), &count) == KERN_SUCCESS &&
            dyldInfo.all_image_info_addr != 0u) {
            return static_cast<uint64_t>(dyldInfo.all_image_info_addr);
        }
    }
    if (gTaskGetAllImageInfoAddr) {
        return gTaskGetAllImageInfoAddr(task);
    }
    return 0u;
}

bool readUserPath(vm_map_t map, uint64_t userAddr, char *dst, size_t cap) {
    if (!map || userAddr == 0u || !dst || cap < 2u || !gVmMapReadUser) {
        return false;
    }
    memset(dst, 0, cap);

    // Read within the current page first so strings near a page end never fault into
    // an unmapped guard page, then read a second slice if no NUL was seen yet.
    const size_t maxBytes = cap - 1u;
    const size_t pageRem  = static_cast<size_t>(PAGE_SIZE - (userAddr & PAGE_MASK));
    const size_t firstLen = pageRem < maxBytes ? pageRem : maxBytes;

    if (gVmMapReadUser(map, static_cast<vm_map_address_t>(userAddr),
                       dst, static_cast<vm_size_t>(firstLen)) != KERN_SUCCESS) {
        return false;
    }
    if (memchr(dst, '\0', firstLen) != nullptr) {
        return true;
    }
    if (firstLen < maxBytes && (UINT64_MAX - userAddr) >= firstLen) {
        const size_t restLen = maxBytes - firstLen;
        (void)gVmMapReadUser(map, static_cast<vm_map_address_t>(userAddr + firstLen),
                             dst + firstLen, static_cast<vm_size_t>(restLen));
    }
    dst[cap - 1u] = '\0';
    return dst[0] != '\0';
}

bool verifyAndWriteVmPatch(vm_map_t map, uint64_t targetVa, gapu_umd_image_kind_t kind) {
    if (!map || targetVa == 0u || !gVmMapReadUser || !gVmMapWriteUser || !gVmProtect) {
        return false;
    }
    if ((UINT64_MAX - targetVa) < sizeof(kGfx10PipeBankXorFind)) {
        return false;
    }

    uint8_t verifyBuf[sizeof(kGfx10PipeBankXorFind)] {};
    if (gVmMapReadUser(map, static_cast<vm_map_address_t>(targetVa),
                       verifyBuf, static_cast<vm_size_t>(sizeof(verifyBuf))) != KERN_SUCCESS) {
        return false;
    }

    // Already patched in this process?
    if (memcmp(verifyBuf, kGfx10PipeBankXorReplace, kPipeBankXorWriteLen) == 0) {
        return true;
    }

    // Strict verify-before-write: every unmasked byte must match before touching protections.
    if (!gapu_pattern_match(verifyBuf, sizeof(verifyBuf),
                            kGfx10PipeBankXorFind, kGfx10PipeBankXorMask,
                            sizeof(kGfx10PipeBankXorFind))) {
        return false;
    }

    const uint64_t endVa     = targetVa + kPipeBankXorWriteLen - 1u;
    const vm_offset_t pgBase = static_cast<vm_offset_t>(targetVa & ~static_cast<uint64_t>(PAGE_MASK));
    const vm_offset_t pgEnd  = static_cast<vm_offset_t>(endVa & ~static_cast<uint64_t>(PAGE_MASK));
    const vm_size_t   pgSpan = static_cast<vm_size_t>((pgEnd - pgBase) + PAGE_SIZE);

    kern_return_t kr = gVmProtect(map, pgBase, pgSpan, FALSE,
                                  VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
    if (kr != KERN_SUCCESS) {
        return false;
    }

    kr = gVmMapWriteUser(map, kGfx10PipeBankXorReplace,
                         static_cast<vm_map_address_t>(targetVa),
                         static_cast<vm_size_t>(kPipeBankXorWriteLen));
    (void)gVmProtect(map, pgBase, pgSpan, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
    if (kr != KERN_SUCCESS) {
        return false;
    }

    const uint64_t total = __atomic_add_fetch(&gPatchedPages, 1u, __ATOMIC_RELAXED);
    if (total == 1u) {
        IOLog("GarnetAPU: umd/vm patched %s HwlComputePipeBankXor\n", imageKindName(kind));
    }
    DBGLOG("gapu", "[umd/vm] patched %s @ 0x%llx (total=%llu)",
           imageKindName(kind), static_cast<unsigned long long>(targetVa),
           static_cast<unsigned long long>(total));
    return true;
}

void scanAndPatchLoadedImage(vm_map_t map, uint64_t loadAddr, gapu_umd_image_kind_t kind) {
    if (!map || loadAddr == 0u) {
        return;
    }

    // Fast path: if (map, loadAddr) was cached, verify live bytes at cachedPatchVa rather than
    // trusting the pointer pair blindly (handles vm_map_t zone recycling across exited processes).
    uint64_t cachedPatchVa = 0u;
    if (lookupCachedPatchVa(map, loadAddr, &cachedPatchVa)) {
        if (isAlreadyPatchedAt(map, cachedPatchVa)) {
            return;
        }
        // Recycled vm_map_t with fresh private COW pages: try O(1) direct verify-and-patch first.
        if (verifyAndWriteVmPatch(map, cachedPatchVa, kind)) {
            return;
        }
    }

    uint8_t hdr32[GAPU_MACHO_HEADER64_SIZE] {};
    if (gVmMapReadUser(map, static_cast<vm_map_address_t>(loadAddr),
                       hdr32, static_cast<vm_size_t>(sizeof(hdr32))) != KERN_SUCCESS) {
        return;
    }

    size_t totalHdrBytes = 0u;
    if (!gapu_macho64_parse_header(hdr32, sizeof(hdr32), nullptr, nullptr, &totalHdrBytes)) {
        return;
    }

    auto *hdrBuf = static_cast<uint8_t *>(IOMalloc(totalHdrBytes));
    if (!hdrBuf) {
        return;
    }
    gapu_macho_text_bounds_t bounds {};
    bool parsed = false;
    if (gVmMapReadUser(map, static_cast<vm_map_address_t>(loadAddr),
                       hdrBuf, static_cast<vm_size_t>(totalHdrBytes)) == KERN_SUCCESS) {
        parsed = gapu_macho64_find_text_segment(hdrBuf, totalHdrBytes, loadAddr, &bounds);
    }
    IOFree(hdrBuf, totalHdrBytes);

    if (!parsed) {
        return;
    }

    if (kind == GAPU_UMD_IMAGE_MTL && bounds.slide > 0) {
        gSharedCacheSlide = static_cast<uint32_t>(bounds.slide);
    }

    auto *scanBuf = static_cast<uint8_t *>(IOMalloc(kVmScanChunkBytes));
    if (!scanBuf) {
        return;
    }

    uint64_t matchedVa = 0u;
    uint64_t cursor = bounds.text_runtime_va;
    while (cursor < bounds.text_runtime_end) {
        const uint64_t remain = bounds.text_runtime_end - cursor;
        const size_t chunkLen = remain < kVmScanChunkBytes
                                    ? static_cast<size_t>(remain)
                                    : kVmScanChunkBytes;

        if (gVmMapReadUser(map, static_cast<vm_map_address_t>(cursor),
                           scanBuf, static_cast<vm_size_t>(chunkLen)) == KERN_SUCCESS) {
            size_t matchOff = 0u;
            if (gapu_pattern_find(scanBuf, chunkLen,
                                  kGfx10PipeBankXorFind, kGfx10PipeBankXorMask,
                                  sizeof(kGfx10PipeBankXorFind), &matchOff)) {
                const uint64_t candidateVa = cursor + matchOff;
                if (verifyAndWriteVmPatch(map, candidateVa, kind)) {
                    matchedVa = candidateVa;
                }
                break;
            }
        }

        if (chunkLen >= remain) {
            break;
        }
        // Step with overlap so a 35-byte pattern straddling a 16 KiB chunk boundary is never missed.
        cursor += (chunkLen > kVmScanOverlapBytes)
                      ? static_cast<uint64_t>(chunkLen - kVmScanOverlapBytes)
                      : static_cast<uint64_t>(chunkLen);
    }

    IOFree(scanBuf, kVmScanChunkBytes);
    if (matchedVa != 0u) {
        rememberImageCached(map, loadAddr, matchedVa);
    }
}

void patchTaskUmdImages(task_t task) {
    if (!task || !gGetTaskMap || !gVmMapReadUser) {
        return;
    }
    vm_map_t map = gGetTaskMap(task);
    if (!map) {
        return;
    }
    const uint64_t dyldInfoAddr = getTaskDyldInfoAddr(task);
    if (dyldInfoAddr == 0u) {
        return;
    }

    uint8_t dyldHdrBuf[GAPU_DYLD_INFO_HEADER_MIN] {};
    if (gVmMapReadUser(map, static_cast<vm_map_address_t>(dyldInfoAddr),
                       dyldHdrBuf, static_cast<vm_size_t>(sizeof(dyldHdrBuf))) != KERN_SUCCESS) {
        return;
    }

    gapu_dyld_infos_header_t dyldHdr {};
    if (!gapu_dyld_parse_all_image_infos(dyldHdrBuf, sizeof(dyldHdrBuf), &dyldHdr) ||
        dyldHdr.info_array_count == 0u) {
        return;
    }

    uint8_t batchBuf[kDyldBatchEntries * GAPU_DYLD_IMAGE_INFO_SIZE];
    char    pathBuf[kPathBufBytes];

    for (uint32_t baseIdx = 0u; baseIdx < dyldHdr.info_array_count; baseIdx += kDyldBatchEntries) {
        const uint32_t rem = dyldHdr.info_array_count - baseIdx;
        const size_t batchCount = rem < kDyldBatchEntries
                                      ? static_cast<size_t>(rem)
                                      : kDyldBatchEntries;
        const size_t batchBytes = batchCount * GAPU_DYLD_IMAGE_INFO_SIZE;
        const uint64_t byteOff  = static_cast<uint64_t>(baseIdx) * GAPU_DYLD_IMAGE_INFO_SIZE;

        if (byteOff > (UINT64_MAX - dyldHdr.info_array_addr)) {
            break;
        }
        if (gVmMapReadUser(map, static_cast<vm_map_address_t>(dyldHdr.info_array_addr + byteOff),
                           batchBuf, static_cast<vm_size_t>(batchBytes)) != KERN_SUCCESS) {
            break;
        }

        for (size_t i = 0u; i < batchCount; ++i) {
            gapu_dyld_image_entry_t entry {};
            if (!gapu_dyld_parse_image_entry(batchBuf, batchBytes, i, &entry)) {
                continue;
            }
            if (entry.image_load_address == 0u || entry.image_file_path_addr == 0u) {
                continue;
            }
            uint64_t cachedPatchVa = 0u;
            if (lookupCachedPatchVa(map, entry.image_load_address, &cachedPatchVa) &&
                isAlreadyPatchedAt(map, cachedPatchVa)) {
                continue;
            }
            if (!readUserPath(map, entry.image_file_path_addr, pathBuf, sizeof(pathBuf))) {
                continue;
            }
            const gapu_umd_image_kind_t kind = gapu_umd_match_image_path(pathBuf, sizeof(pathBuf));
            if (kind != GAPU_UMD_IMAGE_NONE) {
                scanAndPatchLoadedImage(map, entry.image_load_address, kind);
            }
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

IOReturn hookNewUserClient(void     *accel,
                           task_t    owningTask,
                           void     *securityId,
                           uint32_t  type,
                           void    **outHandler) {
    auto orig = reinterpret_cast<NewUserClientFn>(gOrgNewUserClient);
    const IOReturn rc = orig(accel, owningTask, securityId, type, outHandler);

    // Filter strictly to active owned 610M accelerators (zero touch on companion GPUs).
    GapuDeviceRecord *rec = GapuPciOwner::findByAccel(accel);
    if (rc == kIOReturnSuccess && owningTask &&
        rec != nullptr && !rec->coreFailed && !GapuPciOwner::isGlobalCoreFailed() &&
        shouldPatchVmPages()) {
        patchTaskUmdImages(owningTask);
    }
    return rc;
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
        gCsBackendActive = true;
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
        gCsBackendActive = true;
        SYSLOG("gapu", "[umd] Backend 1 armed: _cs_validate_page (patterns=%zu)", kUmdPatchCount);
        return true;
    }
    return false;
}

bool resolveVmHelpers(KernelPatcher &patcher) {
    if (!gVmCacheLock) {
        gVmCacheLock = IOLockAlloc();
    }
    gGetTaskMap = reinterpret_cast<GetTaskMapFn>(
        patcher.solveSymbol(KernelPatcher::KernelID, "_get_task_map"));
    gVmMapReadUser = reinterpret_cast<VmMapReadUserFn>(
        patcher.solveSymbol(KernelPatcher::KernelID, "_vm_map_read_user"));
    gVmMapWriteUser = reinterpret_cast<VmMapWriteUserFn>(
        patcher.solveSymbol(KernelPatcher::KernelID, "_vm_map_write_user"));
    gVmProtect = reinterpret_cast<VmProtectFn>(
        patcher.solveSymbol(KernelPatcher::KernelID, "_vm_protect"));
    gTaskInfo = reinterpret_cast<TaskInfoFn>(
        patcher.solveSymbol(KernelPatcher::KernelID, "_task_info"));
    gTaskGetAllImageInfoAddr = reinterpret_cast<TaskGetAllImageInfoAddrFn>(
        patcher.solveSymbol(KernelPatcher::KernelID, "_task_get_all_image_info_addr"));
    patcher.clearError();

    gVmHelpersReady = (gVmCacheLock != nullptr) &&
                      (gGetTaskMap != nullptr) &&
                      (gVmMapReadUser != nullptr) &&
                      (gVmMapWriteUser != nullptr) &&
                      (gVmProtect != nullptr) &&
                      (gTaskInfo != nullptr || gTaskGetAllImageInfoAddr != nullptr);

    if (!gVmHelpersReady) {
        SYSLOG("gapu", "[umd] Backend 2 VM helpers incomplete (taskMap=%d read=%d write=%d prot=%d taskInfo=%d allImg=%d)",
               gGetTaskMap ? 1 : 0, gVmMapReadUser ? 1 : 0,
               gVmMapWriteUser ? 1 : 0, gVmProtect ? 1 : 0,
               gTaskInfo ? 1 : 0, gTaskGetAllImageInfoAddr ? 1 : 0);
    } else {
        SYSLOG("gapu", "[umd] Backend 2 VM helpers resolved — awaiting IOAcceleratorFamily2::newUserClient");
    }
    return gVmHelpersReady;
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
        vmOk = resolveVmHelpers(patcher);
    }

    if (!csOk && !vmOk) {
        SYSLOG("gapu", "[umd] no userspace patch backend armed — relying on kernel swizzle remap");
        return false;
    }
    return true;
}

bool installIOAccel2Hooks(KernelPatcher &patcher, size_t ioAccelIndex) {
    if (GapuModePolicy::config().noUmd) {
        return true;
    }

    const int backend = GapuModePolicy::config().umdBackend;
    const bool wantVm = (backend == 2) || (backend == 0 && !gCsBackendActive);
    if (!wantVm || !gVmHelpersReady) {
        return true;
    }

    const GapuHookSpec accelSpecs[] = {
        {
            "__ZN22IOGraphicsAccelerator213newUserClientEP4taskPvjPP12IOUserClient",
            reinterpret_cast<mach_vm_address_t>(hookNewUserClient),
            &gOrgNewUserClient, nullptr, nullptr, 0, GapuHookTier::Optional, "umd"
        },
    };
    GapuResolveSummary summary {};
    (void)GapuResolver::applyHooks(patcher, ioAccelIndex, accelSpecs, arrsize(accelSpecs), &summary);
    gVmBackendReady = (summary.applied == arrsize(accelSpecs));
    if (gVmBackendReady) {
        SYSLOG("gapu", "[umd] Backend 2 armed: dynamic Mach-O scanner via IOGraphicsAccelerator2::newUserClient");
    }
    return gVmBackendReady;
}

uint64_t getPatchedPageCount() {
    return __atomic_load_n(&gPatchedPages, __ATOMIC_RELAXED);
}

uint32_t getSharedCacheSlide() {
    return gSharedCacheSlide;
}

bool isVmBackendReady() {
    return gVmBackendReady;
}

} // namespace GapuCsPatch
