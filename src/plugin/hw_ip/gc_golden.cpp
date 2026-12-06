// SPDX-License-Identifier: MIT
#include "gc_golden.hpp"

#include "gapu_abi_probe.h"
#include "ip_discovery.hpp"
#include "mode_policy.hpp"
#include "resolver.hpp"

#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <stdint.h>

namespace {

// Verified GFX10.3 GC/SDMA register dword offsets relative to IP Discovery seg0 base.
constexpr uint32_t kRegGcGbAddrConfig      = 0x263Eu;
constexpr uint32_t kRegGcGl2cAddrMatchMask = 0x16ACu;
constexpr uint32_t kRegGcMcVmFbOffset      = 0x16E7u;
constexpr uint32_t kRegSdma0GbAddrConfig   = 0x0044u;

using VmHwInitFn       = uint32_t (*)(void *vmCtx);
using VmGetUmaFbOffFn  = uint32_t (*)(void *vmCtx);
using Utcl2BypassFn    = void (*)(void *vmCtx);
using PcieIpSwInitFn   = uint32_t (*)(void *pcieCtx, void *arg1);
using CollectStbFn     = bool (*)(void *hw, void *stbInfo);
using PrefSwizzleFn    = uint32_t (*)(void *alignMgr, const void *surfIn);

mach_vm_address_t gOrgVm1033HwInit     = 0;
mach_vm_address_t gOrgVmGetUmaFbOffset = 0;
mach_vm_address_t gOrgUtcl2Bypass      = 0;
mach_vm_address_t gOrgPcieIpSwInit     = 0;
mach_vm_address_t gOrgCollectStb       = 0;
mach_vm_address_t gOrgPrefSwizzle2     = 0;
uint32_t          gVmFbOffset          = 0;

uint32_t hookVm1033HwInit(void *vmCtx) {
    auto orig = reinterpret_cast<VmHwInitFn>(gOrgVm1033HwInit);
    uint32_t rc = orig(vmCtx);
    if (GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice()) {
        if (rc == 0u) {
            GapuGcGolden::applyGoldenRegisters(*rec);
        }
    }
    return rc;
}

uint32_t hookVmGetUmaFbOffset(void *vmCtx) {
    auto orig = reinterpret_cast<VmGetUmaFbOffFn>(gOrgVmGetUmaFbOffset);
    GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice();
    if (!rec || !vmCtx) {
        return orig(vmCtx);
    }

    // Dynamically probed from _vm_10_1_get_uma_physical_fb_offset (+0x210 on Tahoe 25G332).
    uint32_t rc = orig(vmCtx);
    if (gVmFbOffset != 0u && rec->ipDiscReady && rec->gcSeg0Base != 0) {
        uint32_t fbOffReg = 0;
        const uint32_t byteOff = (rec->gcSeg0Base + kRegGcMcVmFbOffset) * 4u;
        if (GapuPciOwner::readMmio32(*rec, byteOff, &fbOffReg)) {
            auto *bytes = static_cast<uint8_t *>(vmCtx);
            *reinterpret_cast<uint64_t *>(bytes + gVmFbOffset) = static_cast<uint64_t>(fbOffReg) << 24;
        }
    }
    return rc;
}

void hookUtcl2BypassGroups(void *vmCtx) {
    GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice();
    if (rec && rec->profile && rec->profile->skip_gc1031_utcl2_bypass) {
        return;
    }
    reinterpret_cast<Utcl2BypassFn>(gOrgUtcl2Bypass)(vmCtx);
}

uint32_t hookPcieIpSwInit(void *pcieCtx, void *arg1) {
    if (GapuIpDiscovery::currentOwnedDevice() != nullptr) {
        // Integrated AM5 APU has no discrete PCIe Gen4 link-width/BACO engine.
        return 0u;
    }
    return reinterpret_cast<PcieIpSwInitFn>(gOrgPcieIpSwInit)(pcieCtx, arg1);
}

bool hookCollectStb(void *hw, void *stbInfo) {
    if (GapuPciOwner::findByHw(hw) != nullptr || GapuIpDiscovery::currentOwnedDevice() != nullptr) {
        // Prevent 40s WindowServer hang-recovery deadlock on APU without discrete STB FIFO.
        return false;
    }
    return reinterpret_cast<CollectStbFn>(gOrgCollectStb)(hw, stbInfo);
}

uint32_t hookGetPreferredSwizzleMode2(void *alignMgr, const void *surfIn) {
    auto orig = reinterpret_cast<PrefSwizzleFn>(gOrgPrefSwizzle2);
    uint32_t sw = orig(alignMgr, surfIn);
    if (!alignMgr || GapuModePolicy::config().noUmd) {
        return sw;
    }

    // Verified Tahoe 25G332 AMDHWAlignManager2::init stores IAMDHWInterface* at +0x10.
    void *hw = *reinterpret_cast<void **>(static_cast<uint8_t *>(alignMgr) + 0x10);
    if (GapuPciOwner::findByHw(hw) == nullptr && GapuIpDiscovery::currentOwnedDevice() == nullptr) {
        return sw;
    }

    // Remap GFX10 _X XOR modes to Tahoe-verified non-XOR siblings (table 0xbed6200);
    // keep 24 (64KB_Z_X) untouched since non-XOR 64KB_Z (8) is unmapped in Apple's GFX10 table.
    const bool isDisplay = surfIn != nullptr &&
        ((*reinterpret_cast<const uint32_t *>(static_cast<const uint8_t *>(surfIn) + 0x04) & 0x20u) != 0u);
    switch (sw) {
    case 21u: return 5u;                      // 4KB_S_X  -> 4KB_S
    case 22u: return 6u;                      // 4KB_D_X  -> 4KB_D
    case 25u: return 9u;                      // 64KB_S_X -> 64KB_S
    case 26u: return 10u;                     // 64KB_D_X -> 64KB_D
    case 27u: return isDisplay ? 10u : 9u;    // 64KB_R_X -> 64KB_D / 64KB_S
    default:  return sw;
    }
}

} // namespace

namespace GapuGcGolden {

void flushCacheLine(const void *addr) {
    if (!addr) {
        return;
    }
    __asm__ __volatile__("mfence; clflush (%0); mfence" : : "r"(addr) : "memory");
}

void applyGoldenRegisters(GapuDeviceRecord &rec) {
    if (!rec.profile || !rec.ipDiscReady) {
        return;
    }

    if (rec.gcSeg0Base != 0) {
        const uint32_t gbOff   = (rec.gcSeg0Base + kRegGcGbAddrConfig) * 4u;
        const uint32_t gl2cOff = (rec.gcSeg0Base + kRegGcGl2cAddrMatchMask) * 4u;
        uint32_t prevGb = 0, prevGl2c = 0;
        (void)GapuPciOwner::readMmio32(rec, gbOff, &prevGb);
        (void)GapuPciOwner::readMmio32(rec, gl2cOff, &prevGl2c);
        (void)GapuPciOwner::writeMmio32(rec, gbOff, rec.profile->gb_addr_config);
        (void)GapuPciOwner::writeMmio32(rec, gl2cOff, rec.profile->gl2c_addr_match_mask);
        IOLog("GarnetAPU: gc golden GB 0x%x->0x%x GL2C 0x%x->0x%x\n",
              prevGb, rec.profile->gb_addr_config, prevGl2c, rec.profile->gl2c_addr_match_mask);
    }

    if (rec.sdma0Seg0Base != 0) {
        const uint32_t sdmaGbOff = (rec.sdma0Seg0Base + kRegSdma0GbAddrConfig) * 4u;
        (void)GapuPciOwner::writeMmio32(rec, sdmaGbOff, rec.profile->gb_addr_config);
    }

    SYSLOG("gapu", "[gc] applied 610M golden regs: GB_ADDR_CONFIG=0x%x GL2C_MASK=0x%x",
           rec.profile->gb_addr_config, rec.profile->gl2c_addr_match_mask);
}

bool installHWLibsHooks(KernelPatcher &patcher, size_t hwLibsIndex) {
    // Probe vmCtx fb_offset store offset from pristine _vm_10_1_get_uma_physical_fb_offset.
    mach_vm_address_t vmFbAddr = patcher.solveSymbol(hwLibsIndex, "_vm_10_1_get_uma_physical_fb_offset");
    patcher.clearError();
    if (!vmFbAddr ||
        !gapu_probe_vm_fb_offset(reinterpret_cast<const uint8_t *>(vmFbAddr), 160u, &gVmFbOffset)) {
        gVmFbOffset = 0u;
        IOLog("GarnetAPU: [gc] WARN: failed to probe vm_fb_offset — skipping manual override\n");
    } else {
        SYSLOG("gapu", "[gc] probed ABI: vmFbOffset=+0x%x", gVmFbOffset);
    }

    const GapuHookSpec specs[] = {
        {
            "_vm_10_3_3_hw_init",
            reinterpret_cast<mach_vm_address_t>(hookVm1033HwInit),
            &gOrgVm1033HwInit, nullptr, nullptr, 0, GapuHookTier::Core, "gc"
        },
        {
            "_vm_10_1_get_uma_physical_fb_offset",
            reinterpret_cast<mach_vm_address_t>(hookVmGetUmaFbOffset),
            &gOrgVmGetUmaFbOffset, nullptr, nullptr, 0, GapuHookTier::Core, "gc"
        },
        {
            "_gc_10_3_1_initialize_utcl2_bypass_groups",
            reinterpret_cast<mach_vm_address_t>(hookUtcl2BypassGroups),
            &gOrgUtcl2Bypass, nullptr, nullptr, 0, GapuHookTier::Core, "gc-utcl2"
        },
        {
            "_pcie_ip_sw_init",
            reinterpret_cast<mach_vm_address_t>(hookPcieIpSwInit),
            &gOrgPcieIpSwInit, nullptr, nullptr, 0, GapuHookTier::Optional, "pcie"
        },
    };
    GapuResolveSummary summary {};
    return GapuResolver::applyHooks(patcher, hwLibsIndex, specs, arrsize(specs), &summary);
}

bool installX6000Hooks(KernelPatcher &patcher, size_t x6000Index) {
    const GapuHookSpec specs[] = {
        {
            "__ZN32AMDRadeonX6000_AMDNavi23Hardware11collect_stbEP10AmdStbInfo",
            reinterpret_cast<mach_vm_address_t>(hookCollectStb),
            &gOrgCollectStb, nullptr, nullptr, 0, GapuHookTier::Optional, "stb"
        },
        {
            "__ZN33AMDRadeonX6000_AMDHWAlignManager224getPreferredSwizzleMode2EP33_ADDR2_COMPUTE_SURFACE_INFO_INPUT",
            reinterpret_cast<mach_vm_address_t>(hookGetPreferredSwizzleMode2),
            &gOrgPrefSwizzle2, nullptr, nullptr, 0, GapuHookTier::Optional, "swizzle"
        },
    };
    GapuResolveSummary summary {};
    return GapuResolver::applyHooks(patcher, x6000Index, specs, arrsize(specs), &summary);
}

} // namespace GapuGcGolden
