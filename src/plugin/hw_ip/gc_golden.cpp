// SPDX-License-Identifier: MIT
#include "gc_golden.hpp"

#include "ip_discovery.hpp"
#include "resolver.hpp"

#include <Headers/kern_util.hpp>
#include <stdint.h>

namespace {

// Verified GFX10.3 GC/SDMA register dword offsets relative to IP Discovery seg0 base.
constexpr uint32_t kRegGcGbAddrConfig      = 0x263Eu;
constexpr uint32_t kRegGcGl2cAddrMatchMask = 0x16ACu;
constexpr uint32_t kRegGcMcVmFbOffset      = 0x16E7u;
constexpr uint32_t kRegSdma0GbAddrConfig   = 0x0044u;

using VmHwInitFn       = uint32_t (*)(void *vmCtx);
using VmGetUmaFbOffFn  = uint32_t (*)(void *vmCtx);
using PcieIpSwInitFn   = uint32_t (*)(void *pcieCtx, void *arg1);
using CollectStbFn     = uint32_t (*)(void *hw, void *stbInfo);

mach_vm_address_t gOrgVm1033HwInit     = 0;
mach_vm_address_t gOrgVmGetUmaFbOffset = 0;
mach_vm_address_t gOrgPcieIpSwInit     = 0;
mach_vm_address_t gOrgCollectStb       = 0;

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

    // Verified Tahoe 25G332 _vm_10_1_get_uma_physical_fb_offset stores (fb_offset << 24) at vm+0x210.
    uint32_t rc = orig(vmCtx);
    if (rec->ipDiscReady && rec->gcSeg0Base != 0) {
        uint32_t fbOffReg = 0;
        const uint32_t byteOff = (rec->gcSeg0Base + kRegGcMcVmFbOffset) * 4u;
        if (GapuPciOwner::readMmio32(*rec, byteOff, &fbOffReg)) {
            auto *bytes = static_cast<uint8_t *>(vmCtx);
            *reinterpret_cast<uint64_t *>(bytes + 0x210) = static_cast<uint64_t>(fbOffReg) << 24;
        }
    }
    return rc;
}

uint32_t hookPcieIpSwInit(void *pcieCtx, void *arg1) {
    if (GapuIpDiscovery::currentOwnedDevice() != nullptr) {
        // Integrated AM5 APU has no discrete PCIe Gen4 link-width/BACO engine.
        return 0u;
    }
    return reinterpret_cast<PcieIpSwInitFn>(gOrgPcieIpSwInit)(pcieCtx, arg1);
}

uint32_t hookCollectStb(void *hw, void *stbInfo) {
    if (GapuIpDiscovery::currentOwnedDevice() != nullptr) {
        return 0u;
    }
    return reinterpret_cast<CollectStbFn>(gOrgCollectStb)(hw, stbInfo);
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
        (void)GapuPciOwner::writeMmio32(rec, gbOff, rec.profile->gb_addr_config);
        (void)GapuPciOwner::writeMmio32(rec, gl2cOff, rec.profile->gl2c_addr_match_mask);
    }

    if (rec.sdma0Seg0Base != 0) {
        const uint32_t sdmaGbOff = (rec.sdma0Seg0Base + kRegSdma0GbAddrConfig) * 4u;
        (void)GapuPciOwner::writeMmio32(rec, sdmaGbOff, rec.profile->gb_addr_config);
    }

    SYSLOG("gapu", "[gc] applied 610M golden regs: GB_ADDR_CONFIG=0x%x GL2C_MASK=0x%x",
           rec.profile->gb_addr_config, rec.profile->gl2c_addr_match_mask);
}

bool installHWLibsHooks(KernelPatcher &patcher, size_t hwLibsIndex) {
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
    };
    GapuResolveSummary summary {};
    return GapuResolver::applyHooks(patcher, x6000Index, specs, arrsize(specs), &summary);
}

} // namespace GapuGcGolden
