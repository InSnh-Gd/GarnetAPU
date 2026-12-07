// SPDX-License-Identifier: MIT
#include "gc_golden.hpp"

#include "gapu_abi_probe.h"
#include "ip_discovery.hpp"
#include "mode_policy.hpp"
#include "resolver.hpp"
#include "smu13.hpp"

#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <stdint.h>

namespace {

// Verified GFX10.3 GC/SDMA/MMHUB register dword offsets relative to IP Discovery segment bases.
constexpr uint32_t kRegGcGbAddrConfig            = 0x263Eu;
constexpr uint32_t kRegGcGl2cAddrMatchMask       = 0x16ACu;
constexpr uint32_t kRegGcMcVmFbOffset            = 0x16E7u;
constexpr uint32_t kRegSdma0GbAddrConfig         = 0x0044u;
constexpr uint32_t kRegMmhubL1TlbCntl            = 0x08F3u; // relative to mmhubSeg1Base
constexpr uint32_t kMmhubL1TlbCntlEnableAdmBit   = (1u << 6); // ENABLE_ADVANCED_DRIVER_MODEL

// Verified AMDRadeonX6000 eAMD_HW_ENGINE_TYPE values for SDMA0 / SDMA1.
constexpr uint32_t kHwEngineSdma0                = 1u;
constexpr uint32_t kHwEngineSdma1                = 2u;

// Verified Tahoe 25G332 AMDRadeonX6000_AMDAccelCPContext::init member offsets.
constexpr size_t   kCpCtxHwOffset                = 0x10u;
constexpr size_t   kCpCtxAccelOffset             = 0x30u;

using VmHwInitFn       = uint32_t (*)(void *vmCtx);
using VmGetUmaFbOffFn  = uint32_t (*)(void *vmCtx);
using Utcl2BypassFn    = void (*)(void *vmCtx);
using PcieIpSwInitFn   = uint32_t (*)(void *pcieCtx, void *arg1);
using MmhubInitRegsFn  = void (*)(void *vmCtx);
using PspFullResetFn   = uint32_t (*)(void *pspCtx, void *arg1);
using CollectStbFn     = bool (*)(void *hw, void *stbInfo);
using PrefSwizzleFn    = uint32_t (*)(void *alignMgr, const void *surfIn);
using GetHwChannelFn   = void *(*)(void *hw, uint32_t engine, uint32_t ring);
using SetGpuRestartFn  = void (*)(void *cpCtx);

mach_vm_address_t gOrgVm1033HwInit     = 0;
mach_vm_address_t gOrgVmGetUmaFbOffset = 0;
mach_vm_address_t gOrgUtcl2Bypass      = 0;
mach_vm_address_t gOrgPcieIpSwInit     = 0;
mach_vm_address_t gOrgMmhub230InitRegs = 0;
mach_vm_address_t gOrgPspFullAsicReset = 0;
mach_vm_address_t gOrgCollectStb       = 0;
mach_vm_address_t gOrgPrefSwizzle2     = 0;
mach_vm_address_t gOrgGetHwChannel     = 0;
mach_vm_address_t gOrgSetGpuRestart    = 0;
uint32_t          gVmFbOffset          = 0;
uint32_t          gSdmaRemapLogCount   = 0;

uint32_t hookVm1033HwInit(void *vmCtx) {
    auto orig = reinterpret_cast<VmHwInitFn>(gOrgVm1033HwInit);
    uint32_t rc = orig(vmCtx);
    if (GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice()) {
        if (rc == 0u) {
            GapuGcGolden::applyGoldenRegisters(*rec);
            GapuGcGolden::applyMmhubAdmBit(*rec);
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

void hookMmhub230InitRegisters(void *vmCtx) {
    reinterpret_cast<MmhubInitRegsFn>(gOrgMmhub230InitRegs)(vmCtx);
    if (GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice()) {
        GapuGcGolden::applyMmhubAdmBit(*rec);
    }
}

uint32_t hookPspFullAsicReset(void *pspCtx, void *arg1) {
    auto orig = reinterpret_cast<PspFullResetFn>(gOrgPspFullAsicReset);
    uint32_t rc = orig(pspCtx, arg1);
    if (rc == 0u) {
        if (GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice()) {
            IOLog("GarnetAPU: [gc] post-PSP full ASIC reset — replaying 610M golden state\n");
            GapuGcGolden::replayPostResetState(*rec);
        }
    }
    return rc;
}

GapuDeviceRecord *matchOwnedHwOrAccel(void *hw, void *accel) {
    if (GapuPciOwner::isGlobalCoreFailed()) {
        return nullptr;
    }
    if (hw != nullptr) {
        if (GapuDeviceRecord *rec = GapuPciOwner::findByHw(hw)) {
            return rec->coreFailed ? nullptr : rec;
        }
    }
    if (accel != nullptr) {
        if (GapuDeviceRecord *rec = GapuPciOwner::findByAccel(accel)) {
            return rec->coreFailed ? nullptr : rec;
        }
    }
    // If caller supplied a concrete hw pointer and our primary 610M already bound a different hwObj,
    // this call belongs to a companion discrete AMD GPU — never hijack it via currentOwnedDevice().
    if (hw != nullptr) {
        GapuDeviceRecord *primary = GapuPciOwner::getPrimaryDevice();
        if (primary && primary->hwObj != nullptr && primary->hwObj != hw) {
            return nullptr;
        }
    }
    GapuDeviceRecord *scoped = GapuIpDiscovery::currentOwnedDevice();
    return (scoped && !scoped->coreFailed) ? scoped : nullptr;
}

bool hookCollectStb(void *hw, void *stbInfo) {
    if (matchOwnedHwOrAccel(hw, nullptr) != nullptr) {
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
    if (matchOwnedHwOrAccel(hw, nullptr) == nullptr) {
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

void *hookGetHwChannel(void *hw, uint32_t engine, uint32_t ring) {
    auto orig = reinterpret_cast<GetHwChannelFn>(gOrgGetHwChannel);
    if (engine == kHwEngineSdma1 && hw != nullptr) {
        GapuDeviceRecord *rec = GapuPciOwner::findByHw(hw);
        if (rec && !rec->coreFailed && !GapuPciOwner::isGlobalCoreFailed()) {
            // 610M has a single SDMA 5.2.x instance (SDMA0); remap SDMA1 requests to SDMA0.
            if (gSdmaRemapLogCount < 4u) {
                gSdmaRemapLogCount++;
                SYSLOG("gapu", "[gc] remapped SDMA1 (engine=2) -> SDMA0 (engine=1) ring=%u", ring);
            }
            engine = kHwEngineSdma0;
        }
    }
    return orig(hw, engine, ring);
}

void hookSetGpuRestart(void *cpCtx) {
    reinterpret_cast<SetGpuRestartFn>(gOrgSetGpuRestart)(cpCtx);
    if (!cpCtx) {
        return;
    }
    auto *bytes = static_cast<uint8_t *>(cpCtx);
    void *hw    = *reinterpret_cast<void **>(bytes + kCpCtxHwOffset);
    void *accel = *reinterpret_cast<void **>(bytes + kCpCtxAccelOffset);

    if (GapuDeviceRecord *rec = matchOwnedHwOrAccel(hw, accel)) {
        IOLog("GarnetAPU: [gc] setGPURestart — replaying 610M golden state + MMHUB ADM\n");
        GapuGcGolden::replayPostResetState(*rec);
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

static void writeGoldenRegistersBody(GapuDeviceRecord &rec) {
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

void applyGoldenRegisters(GapuDeviceRecord &rec) {
    if (!rec.profile || !rec.ipDiscReady) {
        return;
    }
    // Scope DisallowGfxOff strictly to the golden-register programming window.
    (void)GapuSmu13::gfxOffControl(rec, false);
    writeGoldenRegistersBody(rec);
    if (!GapuModePolicy::config().noGfxOff) {
        (void)GapuSmu13::gfxOffControl(rec, true);
    }
}

void applyMmhubAdmBit(GapuDeviceRecord &rec) {
    if (!rec.ipDiscReady || rec.mmhubSeg1Base == 0u) {
        return;
    }
    const uint32_t l1TlbByteOff = (rec.mmhubSeg1Base + kRegMmhubL1TlbCntl) * 4u;
    uint32_t val = 0u;
    if (!GapuPciOwner::readMmio32(rec, l1TlbByteOff, &val)) {
        return;
    }
    if ((val & kMmhubL1TlbCntlEnableAdmBit) == 0u) {
        const uint32_t updated = val | kMmhubL1TlbCntlEnableAdmBit;
        if (GapuPciOwner::writeMmio32(rec, l1TlbByteOff, updated)) {
            SYSLOG("gapu", "[gc] set MMMC_VM_MX_L1_TLB_CNTL ADM bit: 0x%x->0x%x", val, updated);
        }
    }
}

void replayPostResetState(GapuDeviceRecord &rec) {
    // Keep DisallowGfxOff continuously held across golden + MMHUB ADM replay,
    // then re-allow GFXOFF unless gapunogfxoff=1 is set.
    (void)GapuSmu13::gfxOffControl(rec, false);
    writeGoldenRegistersBody(rec);
    applyMmhubAdmBit(rec);
    if (GapuModePolicy::config().noGfxOff) {
        GapuSmu13::disallowGfxOffAndZstates(rec);
    } else {
        (void)GapuSmu13::gfxOffControl(rec, true);
    }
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
        {
            "_mmhub_2_3_0_initialize_registers",
            reinterpret_cast<mach_vm_address_t>(hookMmhub230InitRegisters),
            &gOrgMmhub230InitRegs, nullptr, nullptr, 0, GapuHookTier::Optional, "mmhub-adm"
        },
        {
            "_psp_full_asic_reset",
            reinterpret_cast<mach_vm_address_t>(hookPspFullAsicReset),
            &gOrgPspFullAsicReset, nullptr, nullptr, 0, GapuHookTier::Optional, "psp-reset"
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
        {
            "__ZN26AMDRadeonX6000_AMDHardware12getHWChannelE20_eAMD_HW_ENGINE_TYPE18_eAMD_HW_RING_TYPE",
            reinterpret_cast<mach_vm_address_t>(hookGetHwChannel),
            &gOrgGetHwChannel, nullptr, nullptr, 0, GapuHookTier::Optional, "sdma-remap"
        },
        {
            "__ZN32AMDRadeonX6000_AMDAccelCPContext13setGPURestartEv",
            reinterpret_cast<mach_vm_address_t>(hookSetGpuRestart),
            &gOrgSetGpuRestart, nullptr, nullptr, 0, GapuHookTier::Optional, "gpu-restart"
        },
    };
    GapuResolveSummary summary {};
    return GapuResolver::applyHooks(patcher, x6000Index, specs, arrsize(specs), &summary);
}

} // namespace GapuGcGolden
