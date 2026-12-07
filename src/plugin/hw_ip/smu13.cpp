// SPDX-License-Identifier: MIT
#include "smu13.hpp"

#include "gapu_abi_probe.h"
#include "gapu_smu13.h"
#include "gc_golden.hpp"
#include "ip_discovery.hpp"
#include "mode_policy.hpp"
#include "resolver.hpp"
#include "vcn/vcn3.hpp"

#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
#include <string.h>

namespace {

// Verified Tahoe 25G332 CGS GPU-MC allocator layouts (shared with _smu_sw_init initIn+0x2b0).
struct SmuCgsAllocIn {
    uint32_t memType;    // +0x00 (1=visible VRAM)
    uint32_t pad04;      // +0x04
    uint64_t size;       // +0x08
    uint32_t align;      // +0x10
    uint32_t flags;      // +0x14 (0 for type 1)
    uint64_t pad18;      // +0x18
};

struct SmuCgsAllocOut {
    uint64_t gpuMcAddr;  // +0x00
    void    *cpuPtr;     // +0x08
    uint64_t rsvd10[2];  // +0x10
    void    *memHandle;  // +0x20
};

struct SmuCgsFreeIn {
    uint32_t memTypeMinus1; // +0x00 (0 for type 1)
    uint32_t pad04;         // +0x04
    uint64_t gpuMcAddr;     // +0x08
    uint64_t size;          // +0x10
    void    *cpuPtr;        // +0x18
    void    *memHandle;     // +0x20
};

using SmuCgsAllocFn = int (*)(void *cgsCtx, const SmuCgsAllocIn *in, SmuCgsAllocOut *out);
using SmuCgsFreeFn  = int (*)(void *cgsCtx, const SmuCgsFreeIn *in);

constexpr uint64_t kNativeSmuMagic      = 0x47415055534D5531ULL; // "GAPUSMU1"
constexpr size_t   kNativeSmuPtrOffset  = 0x20u; // Stored inside rec->smuCtx (0x7b0 B)
constexpr size_t   kDriverTableBufBytes = 4096u;

struct NativeSmuState {
    uint64_t          magic;
    GapuDeviceRecord *rec;
    void             *cgsSvcs;
    uint64_t          vramMcAddr;
    void             *vramCpuPtr;
    void             *vramHandle;
    gapu_smu13_ctx_t  core;
};

// Verified Tahoe 25G332 SMU callback argument layouts.
struct AppleSmuEventIn {
    uint32_t structSize; // +0x00
    uint32_t eventId;    // +0x04 (0..11)
    uint64_t arg;        // +0x08
};

struct AppleSmuResetReq {
    uint32_t structSize; // +0x00
    uint32_t mode;       // +0x04 (1=mode1/2, 2=BACO)
};

struct AppleSmuClkLimitOut {
    uint64_t minMhz;     // +0x00
    uint64_t maxMhz;     // +0x08
};

struct AppleSmuCurDpmOut {
    uint64_t uclkMhz;    // +0x00
    uint64_t gfxclkMhz;  // +0x08
    uint64_t socclkMhz;  // +0x10
};

struct AppleSmuDpmLevel {
    uint32_t freqMhz;    // +0x00
    uint32_t pad;        // +0x04
};

struct AppleSmuDpmTableOut {
    uint32_t         count;     // +0x00
    AppleSmuDpmLevel levels[8]; // +0x04..+0x44
};

IOLock *gSmuLock = nullptr;

using SmuSwInitFn = uint32_t (*)(const void *initIn, void *initOut);
using SmuHwInitFn = uint32_t (*)(void *smuCtx, void *hwIn, void *fnTableOut);
using SmuExitFn   = uint32_t (*)(void *smuCtx);

mach_vm_address_t gOrgSmuSwInit = 0;
mach_vm_address_t gOrgSmuHwInit = 0;
mach_vm_address_t gOrgSmuHwExit = 0;
mach_vm_address_t gOrgSmuSwExit = 0;

gapu_smu_sw_layout_t gSmuSwLayout {};
uint32_t             gSmuHwMinOff = 0;
uint32_t             gSmuHwMaxOff = 0;
uint32_t             gSmuHwCount  = 0;

gapu_smu13_version_t selectSmuVersion(const GapuDeviceRecord &rec) {
    if (rec.profile && rec.profile->family == GAPU_FAMILY_MENDOCINO) {
        return GAPU_SMU13_VER_13_0_8;
    }
    return GAPU_SMU13_VER_13_0_5;
}

bool halSmnRead32(void *ctx, uint32_t smnAddr, uint32_t *outVal) {
    auto *rec = static_cast<GapuDeviceRecord *>(ctx);
    return rec != nullptr && GapuPciOwner::readSmn32(*rec, smnAddr, outVal);
}

bool halSmnWrite32(void *ctx, uint32_t smnAddr, uint32_t val) {
    auto *rec = static_cast<GapuDeviceRecord *>(ctx);
    return rec != nullptr && GapuPciOwner::writeSmn32(*rec, smnAddr, val);
}

void halDelayUs(void * /*ctx*/, uint32_t us) {
    IODelay(us);
}

uint64_t halNowUs(void * /*ctx*/) {
    uint64_t abstime = 0;
    uint64_t ns      = 0;
    clock_get_uptime(&abstime);
    absolutetime_to_nanoseconds(abstime, &ns);
    return ns / 1000ULL;
}

void halInvalidateMem(void * /*ctx*/, const void *addr, size_t size) {
    if (!addr || size == 0u) {
        return;
    }
    const auto *p = static_cast<const uint8_t *>(addr);
    for (size_t off = 0u; off < size; off += 64u) {
        GapuGcGolden::flushCacheLine(p + off);
    }
    __asm__ __volatile__("lfence" : : : "memory");
}

NativeSmuState *getStateFromSmuCtx(void *smuCtx) {
    if (!smuCtx || gSmuSwLayout.ctx_size < kNativeSmuPtrOffset + sizeof(void *) ||
        GapuPciOwner::findBySmuCtx(smuCtx) == nullptr) {
        return nullptr;
    }
    auto *st = *reinterpret_cast<NativeSmuState **>(
        static_cast<uint8_t *>(smuCtx) + kNativeSmuPtrOffset);
    return (st && st->magic == kNativeSmuMagic) ? st : nullptr;
}

NativeSmuState *getStateFromRecord(GapuDeviceRecord &rec) {
    return getStateFromSmuCtx(rec.smuCtx);
}

bool allocDriverTableVram(NativeSmuState &st) {
    if (st.vramMcAddr != 0u && st.vramCpuPtr != nullptr) {
        return true;
    }
    if (!st.cgsSvcs) {
        return false;
    }
    auto *vtbl    = static_cast<uint8_t *>(st.cgsSvcs);
    void *cgsCtx  = *reinterpret_cast<void **>(vtbl + 0x08);
    auto  allocFn = *reinterpret_cast<SmuCgsAllocFn *>(vtbl + 0x10);
    if (!allocFn) {
        return false;
    }

    SmuCgsAllocIn in {};
    in.memType = 1u; // visible VRAM (matches MIT smu_v13_0_5_ppt.c AMDGPU_GEM_DOMAIN_VRAM)
    in.size    = kDriverTableBufBytes;
    in.align   = 4096u;
    in.flags   = 0u;

    SmuCgsAllocOut out {};
    if (allocFn(cgsCtx, &in, &out) != 0 || out.gpuMcAddr == 0u || !out.cpuPtr) {
        return false;
    }
    memset(out.cpuPtr, 0, kDriverTableBufBytes);
    st.vramMcAddr = out.gpuMcAddr;
    st.vramCpuPtr = out.cpuPtr;
    st.vramHandle = out.memHandle;
    return true;
}

void freeDriverTableVram(NativeSmuState &st) {
    gapu_smu13_clear_driver_table(&st.core);
    if (st.cgsSvcs && st.vramMcAddr != 0u) {
        auto *vtbl   = static_cast<uint8_t *>(st.cgsSvcs);
        void *cgsCtx = *reinterpret_cast<void **>(vtbl + 0x08);
        auto  freeFn = *reinterpret_cast<SmuCgsFreeFn *>(vtbl + 0x20);
        if (freeFn) {
            SmuCgsFreeIn in {};
            in.memTypeMinus1 = 0u; // memType 1 - 1
            in.gpuMcAddr     = st.vramMcAddr;
            in.size          = kDriverTableBufBytes;
            in.cpuPtr        = st.vramCpuPtr;
            in.memHandle     = st.vramHandle;
            (void)freeFn(cgsCtx, &in);
        }
    }
    st.vramMcAddr = 0u;
    st.vramCpuPtr = nullptr;
    st.vramHandle = nullptr;
}

// ---------- All 21 verified _smu_hw_init callback implementations (+0x08..+0xa8) ----------

uint32_t cbSmuStubOk(...) {
    return 0u;
}

// +0x08 _smu_event_notify
uint32_t cbSmuEventNotify(void *smuCtx, const AppleSmuEventIn *evIn, void * /*arg*/) {
    NativeSmuState *st = getStateFromSmuCtx(smuCtx);
    if (!st || !evIn) {
        return 1u;
    }
    IOLockLock(gSmuLock);
    switch (evIn->eventId) {
    case 0u:  // power_up
    case 4u:  // resume
    case 6u:  // post_reset
    case 10u: // power_state_change_up
        if (st->vramMcAddr != 0u && st->vramCpuPtr != nullptr) {
            (void)gapu_smu13_set_driver_table(&st->core, st->vramMcAddr,
                                              st->vramCpuPtr, kDriverTableBufBytes);
            (void)gapu_smu13_get_dpm_clocks(&st->core, true, nullptr);
        }
        if (st->core.cfg.no_gfxoff) {
            (void)gapu_smu13_disallow_gfxoff_and_zstates(&st->core);
        }
        break;
    case 1u: // power_down
    case 2u: // pre_reset
    case 3u: // suspend
        if (!st->core.cfg.no_gfxoff) {
            (void)gapu_smu13_gfx_off_control(&st->core, true);
        }
        break;
    default:
        break;
    }
    IOLockUnlock(gSmuLock);
    return 0u;
}

// +0x10 _smu_perform_full_asic_reset
uint32_t cbSmuFullAsicReset(void *smuCtx, const AppleSmuResetReq *req) {
    NativeSmuState *st = getStateFromSmuCtx(smuCtx);
    if (!st || !req) {
        return 1u;
    }
    if (req->mode == 2u) {
        // Discrete BACO is not supported on APUs; report cleanly without wedging caller.
        return 4u;
    }
    IOLockLock(gSmuLock);
    (void)gapu_smu13_mode2_reset(&st->core);
    IOLockUnlock(gSmuLock);
    return 0u;
}

// +0x18 _smu_perform_per_engine_reset
uint32_t cbSmuPerEngineReset(void *smuCtx, const void * /*req*/) {
    return getStateFromSmuCtx(smuCtx) ? 0u : 1u;
}

// +0x20 _smu_pp_table_control
uint32_t cbSmuPpTableControl(void *smuCtx, uint32_t /*cmd*/, const void * /*in*/, void * /*out*/) {
    return getStateFromSmuCtx(smuCtx) ? 0u : 1u;
}

// +0x28 _smu_overdrive_control
uint32_t cbSmuOverdriveControl(void *smuCtx, uint32_t /*cmd*/, const void * /*in*/, void * /*out*/) {
    return getStateFromSmuCtx(smuCtx) ? 4u : 1u;
}

// +0x30 _smu_fan_control (APU has no discrete GPU fan controller)
uint32_t cbSmuFanControl(void *smuCtx, uint32_t /*cmd*/, const void * /*in*/, void * /*out*/) {
    return getStateFromSmuCtx(smuCtx) ? 4u : 1u;
}

// +0x38 _smu_thermal_control
uint32_t cbSmuThermalControl(void *smuCtx, uint32_t cmd, const void * /*in*/, void *out) {
    NativeSmuState *st = getStateFromSmuCtx(smuCtx);
    if (!st) {
        return 1u;
    }
    if (cmd == 0u && out != nullptr) {
        *static_cast<uint32_t *>(out) = 95u; // TjMax operating limit (deg C)
        return 0u;
    }
    if (cmd == 3u && out != nullptr) {
        // Verified Tahoe 25G332 _smu_11_0_7_get_target_operating_temperature: 8 uint32_t slots.
        auto *t = static_cast<uint32_t *>(out);
        t[0] = 95u;  // edge target
        t[1] = 95u;  // hotspot target
        t[2] = 0u;   // liquid
        t[3] = 105u; // critical shutdown
        t[4] = 1u;   // valid flag
        t[5] = 95u;  // mem
        t[6] = 95u;  // vr_gfx
        t[7] = 95u;  // vr_soc
        return 0u;
    }
    return 0u;
}

// +0x40 _smu_fullscreen_event
uint32_t cbSmuFullscreenEvent(void *smuCtx, uint32_t /*flag*/) {
    return getStateFromSmuCtx(smuCtx) ? 0u : 1u;
}

// +0x48 _smu_dpm_control (20 verified cases 0..19 on Tahoe 25G332)
uint32_t cbSmuDpmControl(void *smuCtx, uint32_t cmd, const void *in, void *out) {
    NativeSmuState *st = getStateFromSmuCtx(smuCtx);
    if (!st) {
        return 1u;
    }

    IOLockLock(gSmuLock);
    uint32_t rc = 0u;
    switch (cmd) {
    case 0u: { // force highest DPM
        gapu_smu13_dpm_clocks_t clks {};
        (void)gapu_smu13_get_dpm_clocks(&st->core, false, &clks);
        (void)gapu_smu13_set_hard_min_gfxclk(&st->core, clks.max_gfxclk_mhz);
        break;
    }
    case 1u: { // force lowest DPM
        gapu_smu13_dpm_clocks_t clks {};
        (void)gapu_smu13_get_dpm_clocks(&st->core, false, &clks);
        (void)gapu_smu13_set_hard_min_gfxclk(&st->core, 0u);
        (void)gapu_smu13_set_soft_max_gfxclk(&st->core, clks.min_gfxclk_mhz);
        break;
    }
    case 2u: { // unforce DPM
        gapu_smu13_dpm_clocks_t clks {};
        (void)gapu_smu13_get_dpm_clocks(&st->core, false, &clks);
        (void)gapu_smu13_set_hard_min_gfxclk(&st->core, 0u);
        (void)gapu_smu13_set_soft_max_gfxclk(&st->core, clks.max_gfxclk_mhz);
        break;
    }
    case 3u: { // get_smu_clock_limits(in={u32 clkType}, out={u64 min, u64 max})
        if (!in || !out) {
            rc = 1u;
            break;
        }
        const uint32_t clkId = *static_cast<const uint32_t *>(in);
        uint32_t lo = 0u, hi = 0u;
        if (!gapu_smu13_get_clock_limits(&st->core, clkId, &lo, &hi)) {
            lo = 0u;
            hi = 0u;
        }
        auto *lim = static_cast<AppleSmuClkLimitOut *>(out);
        lim->minMhz = lo;
        lim->maxMhz = hi;
        break;
    }
    case 4u: { // set_clock_limit(in={u32 clkType, u32 minMhz, u32 maxMhz})
        if (in != nullptr) {
            const auto *args = static_cast<const uint32_t *>(in);
            const uint32_t clkId  = args[0];
            const uint32_t minMhz = args[1];
            const uint32_t maxMhz = args[2];
            if (clkId == GAPU_SMU_CLK_GFXCLK) {
                (void)gapu_smu13_set_hard_min_gfxclk(&st->core, minMhz);
                if (maxMhz != 0u) {
                    (void)gapu_smu13_set_soft_max_gfxclk(&st->core, maxMhz);
                }
            } else if (clkId == GAPU_SMU_CLK_SOCCLK) {
                (void)gapu_smu13_set_hard_min_socclk(&st->core, minMhz);
            } else if (clkId == GAPU_SMU_CLK_FCLK) {
                (void)gapu_smu13_set_hard_min_fclk(&st->core, minMhz);
            } else if (clkId == GAPU_SMU_CLK_VCLK || clkId == GAPU_SMU_CLK_DCLK) {
                (void)gapu_smu13_set_vcn_min_clk_mhz(&st->core, minMhz);
            }
        }
        break;
    }
    case 5u: { // get_current_dpm(out={u64 uclk, u64 gfxclk, u64 socclk})
        if (!out) {
            rc = 1u;
            break;
        }
        gapu_smu13_metrics_t m {};
        (void)gapu_smu13_get_metrics(&st->core, false, &m);
        auto *cur = static_cast<AppleSmuCurDpmOut *>(out);
        cur->uclkMhz   = m.uclk_mhz;
        cur->gfxclkMhz = m.gfxclk_mhz;
        cur->socclkMhz = m.socclk_mhz;
        break;
    }
    case 10u: { // get_all_queried_smu_clock_limits(in, out=18x{u64 min, u64 max})
        if (!out) {
            rc = 1u;
            break;
        }
        auto *arr = static_cast<AppleSmuClkLimitOut *>(out);
        for (uint32_t clkId = 0u; clkId < 18u; ++clkId) {
            uint32_t lo = 0u, hi = 0u;
            if (gapu_smu13_get_clock_limits(&st->core, clkId, &lo, &hi)) {
                arr[clkId].minMhz = lo;
                arr[clkId].maxMhz = hi;
            } else {
                arr[clkId].minMhz = 0u;
                arr[clkId].maxMhz = 0u;
            }
        }
        break;
    }
    case 12u: { // get_dpm_table(in={u32 clkType}, out={u32 count; {u32 freq, u32 pad}[]})
        if (!in || !out) {
            rc = 1u;
            break;
        }
        const uint32_t clkId = *static_cast<const uint32_t *>(in);
        uint32_t freqs[8] {};
        const uint32_t n = gapu_smu13_get_clock_levels(&st->core, clkId, freqs, 8u);
        auto *tbl = static_cast<AppleSmuDpmTableOut *>(out);
        tbl->count = n;
        for (uint32_t i = 0u; i < n; ++i) {
            tbl->levels[i].freqMhz = freqs[i];
            tbl->levels[i].pad     = 0u;
        }
        break;
    }
    case 13u: { // get_voltage_limits(out={u32 minVddGfx, maxVddGfx, minVddSoc, maxVddSoc})
        if (!out) {
            rc = 1u;
            break;
        }
        auto *v = static_cast<uint32_t *>(out);
        v[0] = 600u;
        v[1] = 1250u;
        v[2] = 750u;
        v[3] = 1200u;
        break;
    }
    case 18u: { // query 6 power/clock summary dwords
        if (!out) {
            rc = 1u;
            break;
        }
        gapu_smu13_dpm_clocks_t clks {};
        gapu_smu13_metrics_t    m {};
        (void)gapu_smu13_get_dpm_clocks(&st->core, false, &clks);
        (void)gapu_smu13_get_metrics(&st->core, false, &m);
        uint32_t minU = 0u, maxU = 0u;
        (void)gapu_smu13_get_clock_limits(&st->core, GAPU_SMU_CLK_UCLK, &minU, &maxU);
        auto *w = static_cast<uint32_t *>(out);
        w[0] = clks.min_gfxclk_mhz;
        w[1] = clks.max_gfxclk_mhz;
        w[2] = minU;
        w[3] = maxU;
        w[4] = m.power_limit_w;
        w[5] = 95u;
        break;
    }
    default:
        // Cases 6,7,8,9,11,14,15,16,17,19 (workload policy, UCLK fast switch, PCIe, prefetcher):
        // clean no-op success on integrated APU.
        rc = 0u;
        break;
    }
    IOLockUnlock(gSmuLock);
    return rc;
}

// +0x50 _smu_power_control (16 verified cases 0..15 on Tahoe 25G332)
uint32_t cbSmuPowerControl(void *smuCtx, uint32_t cmd, const void *in, void *out) {
    NativeSmuState *st = getStateFromSmuCtx(smuCtx);
    if (!st) {
        return 1u;
    }

    IOLockLock(gSmuLock);
    uint32_t rc = 0u;
    switch (cmd) {
    case 2u: { // get_power_limit
        if (!out) {
            rc = 1u;
            break;
        }
        gapu_smu13_metrics_t m {};
        (void)gapu_smu13_get_metrics(&st->core, false, &m);
        *static_cast<uint32_t *>(out) = m.power_limit_w;
        break;
    }
    case 4u: // power feature query
        if (out != nullptr) {
            *static_cast<uint8_t *>(out) = 0u;
        }
        break;
    case 8u: { // enable_power_gating(in={u32 engine: 0=VCN0, 1=JPEG, 4=VCN1})
        if (in != nullptr && !GapuModePolicy::config().noVcn && !GapuVcn3::isMediaExtActive()) {
            const uint32_t engine = *static_cast<const uint32_t *>(in);
            if (engine == 0u) {
                (void)gapu_smu13_power_gate_vcn(&st->core, true);
            } else if (engine == 1u) {
                (void)gapu_smu13_power_gate_jpeg(&st->core, true);
            }
            // Engine 4 (VCN1) is absent on 610M: cleanly ignored.
        }
        break;
    }
    case 9u: { // disable_power_gating(in={u32 engine: 0=VCN0, 1=JPEG, 4=VCN1})
        if (in != nullptr && !GapuModePolicy::config().noVcn) {
            const uint32_t engine = *static_cast<const uint32_t *>(in);
            if (engine == 0u) {
                (void)gapu_smu13_power_gate_vcn(&st->core, false);
            } else if (engine == 1u) {
                (void)gapu_smu13_power_gate_jpeg(&st->core, false);
            }
        }
        break;
    }
    default:
        rc = 0u;
        break;
    }
    IOLockUnlock(gSmuLock);
    return rc;
}

// +0x58 _smu_ips_control
uint32_t cbSmuIpsControl(void *smuCtx, uint32_t /*cmd*/) {
    return getStateFromSmuCtx(smuCtx) ? 0u : 1u;
}

// +0x60 _smu_azalia_control
uint32_t cbSmuAzaliaControl(void *smuCtx, uint32_t /*cmd*/) {
    return getStateFromSmuCtx(smuCtx) ? 0u : 1u;
}

// +0x68 _smu_ulv_control
uint32_t cbSmuUlvControl(void *smuCtx, uint32_t /*cmd*/) {
    return getStateFromSmuCtx(smuCtx) ? 0u : 1u;
}

// +0x70 _smu_gfx_off_control (VERIFIED POLARITY: cmd==0 => AllowGfxOff, cmd==1 => DisallowGfxOff)
uint32_t cbSmuGfxOffControl(void *smuCtx, uint32_t cmd) {
    NativeSmuState *st = getStateFromSmuCtx(smuCtx);
    if (!st) {
        return 1u;
    }
    const bool allow = (cmd == 0u);
    IOLockLock(gSmuLock);
    (void)gapu_smu13_gfx_off_control(&st->core, allow);
    IOLockUnlock(gSmuLock);
    return 0u;
}

// +0x78 _smu_system_features_control
uint32_t cbSmuSystemFeaturesControl(void *smuCtx, const uint8_t *enable) {
    NativeSmuState *st = getStateFromSmuCtx(smuCtx);
    if (!st) {
        return 1u;
    }
    if (enable != nullptr && *enable == 0u) {
        IOLockLock(gSmuLock);
        (void)gapu_smu13_prepare_unload(&st->core);
        IOLockUnlock(gSmuLock);
    }
    return 0u;
}

// +0x80 _smu_i2c_control
uint32_t cbSmuI2cControl(void *smuCtx, void * /*req*/) {
    return getStateFromSmuCtx(smuCtx) ? 4u : 1u;
}

// +0x88 _smu_power_feature_caps
uint32_t cbSmuPowerFeatureCaps(void *smuCtx, uint64_t *capsOut) {
    NativeSmuState *st = getStateFromSmuCtx(smuCtx);
    if (!st || !capsOut) {
        return 1u;
    }
    uint64_t caps = (1ULL << 4) | (1ULL << 5); // VCN0 PG + JPEG PG
    if (!st->core.cfg.no_gfxoff) {
        caps |= 1ULL; // GFXOFF supported
    }
    *capsOut = caps;
    return 0u;
}

// +0x90 _smu_pm_log
uint32_t cbSmuPmLog(void *smuCtx, uint32_t cmd, const void *in, void *out) {
    NativeSmuState *st = getStateFromSmuCtx(smuCtx);
    if (!st) {
        return 1u;
    }
    switch (cmd) {
    case 0u: // supported sensor mask (0x56 bytes)
        if (out != nullptr) {
            memset(out, 0, 0x56u);
        }
        return 0u;
    case 1u: // pm log buffer size query
        if (out != nullptr) {
            *static_cast<uint32_t *>(out) = 0xb0u;
        }
        return 0u;
    case 2u: // read pm log snapshot
        if (out != nullptr) {
            memset(out, 0, 0xb0u);
        }
        return 0u;
    case 4u: { // query single sensor
        if (!in || !out) {
            return 1u;
        }
        const uint32_t sensor = *static_cast<const uint32_t *>(in);
        gapu_smu13_metrics_t m {};
        IOLockLock(gSmuLock);
        (void)gapu_smu13_get_metrics(&st->core, false, &m);
        IOLockUnlock(gSmuLock);

        uint32_t val = 0u;
        switch (sensor) {
        case 0u: val = m.gfx_temp_c;       break;
        case 1u: val = m.soc_temp_c;       break;
        case 2u: val = m.socket_power_mw;  break;
        case 3u: val = m.gfxclk_mhz;       break;
        case 4u: val = m.uclk_mhz;         break;
        case 5u: val = m.gfx_activity_pct; break;
        case 6u: val = m.vdd_gfx_mv;       break;
        case 7u: val = m.vdd_soc_mv;       break;
        default: val = 0u;                 break;
        }
        *static_cast<uint32_t *>(out) = val;
        return 0u;
    }
    default:
        return 0u;
    }
}

// +0x98 _smu_query_ras_status
uint32_t cbSmuQueryRasStatus(void *smuCtx, void *out) {
    if (!getStateFromSmuCtx(smuCtx)) {
        return 1u;
    }
    if (out != nullptr) {
        *static_cast<uint32_t *>(out) = 0u;
    }
    return 0u;
}

// +0xa0 _smu_notify_number_of_displays
uint32_t cbSmuNotifyNumDisplays(void *smuCtx, uint32_t /*numDisplays*/) {
    return getStateFromSmuCtx(smuCtx) ? 0u : 1u;
}

// +0xa8 _smu_push_to_stb (APU has no discrete STB FIFO)
uint32_t cbSmuPushToStb(void *smuCtx, const void * /*in*/) {
    return getStateFromSmuCtx(smuCtx) ? 4u : 1u;
}

// ---------- Core HWLibs SMU lifecycle hooks ----------

uint32_t hookSmuSwInit(const void *initIn, void *initOut) {
    GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice();
    if (!rec) {
        return reinterpret_cast<SmuSwInitFn>(gOrgSmuSwInit)(initIn, initOut);
    }

    if (!initIn || !initOut || gSmuSwLayout.ctx_size < kNativeSmuPtrOffset + sizeof(void *) ||
        gSmuSwLayout.init_out_size < 0x10u) {
        return 1u;
    }
    const auto    *inBytes = static_cast<const uint8_t *>(initIn);
    const uint32_t inSz    = *reinterpret_cast<const uint32_t *>(inBytes + 0x00);
    const uint32_t outSz   = *reinterpret_cast<const uint32_t *>(initOut);
    if (inSz != gSmuSwLayout.init_in_size || outSz != gSmuSwLayout.init_out_size) {
        IOLog("GarnetAPU: smu13 sw_init ABI mismatch in=%u/%u out=%u/%u\n",
              inSz, gSmuSwLayout.init_in_size, outSz, gSmuSwLayout.init_out_size);
        return 1u;
    }

    if (!rec->smuCtx) {
        rec->smuCtx = IOMalloc(gSmuSwLayout.ctx_size);
        if (!rec->smuCtx) {
            return 2u;
        }
        memset(rec->smuCtx, 0, gSmuSwLayout.ctx_size);
    }

    NativeSmuState *st = getStateFromSmuCtx(rec->smuCtx);
    if (!st) {
        st = static_cast<NativeSmuState *>(IOMalloc(sizeof(NativeSmuState)));
        if (!st) {
            return 2u;
        }
        memset(st, 0, sizeof(*st));
        st->magic = kNativeSmuMagic;
        st->rec   = rec;
        *reinterpret_cast<NativeSmuState **>(
            static_cast<uint8_t *>(rec->smuCtx) + kNativeSmuPtrOffset) = st;
    }

    // Verified Tahoe 25G332 _smu_sw_init: initIn+0x2b0 = cgsSvcs, initIn+0x2b8 = cosSvcs.
    void *cgsSvcs = (inSz >= 0x2b8u) ? *reinterpret_cast<void *const *>(inBytes + 0x2b0) : nullptr;
    void *cosSvcs = (inSz >= 0x2c0u) ? *reinterpret_cast<void *const *>(inBytes + 0x2b8) : nullptr;
    st->cgsSvcs   = cgsSvcs;
    *reinterpret_cast<void **>(static_cast<uint8_t *>(rec->smuCtx) + 0x08) = cgsSvcs;
    *reinterpret_cast<void **>(static_cast<uint8_t *>(rec->smuCtx) + 0x10) = cosSvcs;

    gapu_smu13_ops_t ops {};
    ops.ctx            = rec;
    ops.smn_read32     = halSmnRead32;
    ops.smn_write32    = halSmnWrite32;
    ops.delay_us       = halDelayUs;
    ops.now_us         = halNowUs;
    ops.invalidate_mem = halInvalidateMem;

    gapu_smu13_config_t cfg {};
    cfg.version        = selectSmuVersion(*rec);
    cfg.no_gfxoff      = GapuModePolicy::config().noGfxOff;
    cfg.poll_step_us   = 50u;
    cfg.poll_max_iters = 1000u;
    cfg.cache_ttl_us   = 5000u;

    IOLockLock(gSmuLock);
    (void)gapu_smu13_init(&st->core, &ops, &cfg);
    uint32_t smuVer = 0u;
    const bool alive = gapu_smu13_probe_version(&st->core, &smuVer);
    // Only clamp GFXOFF disabled at sw_init when explicitly requested via gapunogfxoff=1.
    if (alive && cfg.no_gfxoff) {
        (void)gapu_smu13_disallow_gfxoff_and_zstates(&st->core);
    }
    IOLockUnlock(gSmuLock);

    auto *outBytes = static_cast<uint8_t *>(initOut);
    *reinterpret_cast<void **>(outBytes + 0x08) = rec->smuCtx;
    memset(outBytes + 0x10, 0, gSmuSwLayout.init_out_size - 0x10u);

    if (alive) {
        IOLog("GarnetAPU: smu13 sw_init ver=0x%08x if=0x%x gfxoff=%s\n",
              smuVer, st->core.driver_if_version, cfg.no_gfxoff ? "clamped-off" : "live");
        SYSLOG("gapu", "[smu13] MIT APU SMU ready: version=0x%08x gfxoff=%s",
               smuVer, cfg.no_gfxoff ? "clamped-off" : "live");
    } else {
        IOLog("GarnetAPU: smu13 sw_init no-ver (using safe APU fallbacks)\n");
        SYSLOG("gapu", "[smu13] APU SMU mailbox ping returned no version (using safe fallbacks)");
    }
    return 0u;
}

uint32_t hookSmuHwInit(void *smuCtx, void *hwIn, void *fnTableOut) {
    GapuDeviceRecord *rec = GapuPciOwner::findBySmuCtx(smuCtx);
    if (!rec) {
        return reinterpret_cast<SmuHwInitFn>(gOrgSmuHwInit)(smuCtx, hwIn, fnTableOut);
    }
    if (!fnTableOut || gSmuHwCount == 0u || gSmuHwMaxOff < gSmuHwMinOff) {
        return 1u;
    }

    NativeSmuState *st = getStateFromSmuCtx(smuCtx);
    bool dmaReady = false;
    if (st) {
        IOLockLock(gSmuLock);
        if (st->core.smu_alive && allocDriverTableVram(*st)) {
            dmaReady = gapu_smu13_set_driver_table(&st->core, st->vramMcAddr,
                                                   st->vramCpuPtr, kDriverTableBufBytes);
            if (dmaReady) {
                (void)gapu_smu13_get_dpm_clocks(&st->core, true, nullptr);
                (void)gapu_smu13_get_metrics(&st->core, true, nullptr);
            }
        }
        IOLockUnlock(gSmuLock);
    }

    // Populate all 21 dynamically-probed callback slots (+0x08..+0xa8 on Tahoe 25G332).
    auto *tbl = static_cast<uint8_t *>(fnTableOut);
    for (uint32_t off = gSmuHwMinOff; off <= gSmuHwMaxOff; off += sizeof(void *)) {
        *reinterpret_cast<void **>(tbl + off) = reinterpret_cast<void *>(cbSmuStubOk);
    }
    auto setSlot = [&](uint32_t off, void *fn) {
        if (off >= gSmuHwMinOff && off <= gSmuHwMaxOff) {
            *reinterpret_cast<void **>(tbl + off) = fn;
        }
    };
    setSlot(0x08u, reinterpret_cast<void *>(cbSmuEventNotify));
    setSlot(0x10u, reinterpret_cast<void *>(cbSmuFullAsicReset));
    setSlot(0x18u, reinterpret_cast<void *>(cbSmuPerEngineReset));
    setSlot(0x20u, reinterpret_cast<void *>(cbSmuPpTableControl));
    setSlot(0x28u, reinterpret_cast<void *>(cbSmuOverdriveControl));
    setSlot(0x30u, reinterpret_cast<void *>(cbSmuFanControl));
    setSlot(0x38u, reinterpret_cast<void *>(cbSmuThermalControl));
    setSlot(0x40u, reinterpret_cast<void *>(cbSmuFullscreenEvent));
    setSlot(0x48u, reinterpret_cast<void *>(cbSmuDpmControl));
    setSlot(0x50u, reinterpret_cast<void *>(cbSmuPowerControl));
    setSlot(0x58u, reinterpret_cast<void *>(cbSmuIpsControl));
    setSlot(0x60u, reinterpret_cast<void *>(cbSmuAzaliaControl));
    setSlot(0x68u, reinterpret_cast<void *>(cbSmuUlvControl));
    setSlot(0x70u, reinterpret_cast<void *>(cbSmuGfxOffControl));
    setSlot(0x78u, reinterpret_cast<void *>(cbSmuSystemFeaturesControl));
    setSlot(0x80u, reinterpret_cast<void *>(cbSmuI2cControl));
    setSlot(0x88u, reinterpret_cast<void *>(cbSmuPowerFeatureCaps));
    setSlot(0x90u, reinterpret_cast<void *>(cbSmuPmLog));
    setSlot(0x98u, reinterpret_cast<void *>(cbSmuQueryRasStatus));
    setSlot(0xa0u, reinterpret_cast<void *>(cbSmuNotifyNumDisplays));
    setSlot(0xa8u, reinterpret_cast<void *>(cbSmuPushToStb));

    IOLog("GarnetAPU: smu13 hw_init ready (%u MIT callbacks, dma=%u, clk=%u..%u MHz)\n",
          gSmuHwCount, dmaReady ? 1u : 0u,
          st ? st->core.clocks.min_gfxclk_mhz : 0u,
          st ? st->core.clocks.max_gfxclk_mhz : 0u);
    SYSLOG("gapu", "[smu13] MIT APU hw_init complete (%u callbacks, dma=%u)",
           gSmuHwCount, dmaReady ? 1u : 0u);
    return 0u;
}

uint32_t hookSmuHwExit(void *smuCtx) {
    if (GapuPciOwner::findBySmuCtx(smuCtx) != nullptr) {
        if (NativeSmuState *st = getStateFromSmuCtx(smuCtx)) {
            IOLockLock(gSmuLock);
            freeDriverTableVram(*st);
            IOLockUnlock(gSmuLock);
        }
        return 0u;
    }
    return reinterpret_cast<SmuExitFn>(gOrgSmuHwExit)(smuCtx);
}

uint32_t hookSmuSwExit(void *smuCtx) {
    GapuDeviceRecord *rec = GapuPciOwner::findBySmuCtx(smuCtx);
    if (rec) {
        if (NativeSmuState *st = getStateFromSmuCtx(smuCtx)) {
            IOLockLock(gSmuLock);
            freeDriverTableVram(*st);
            st->magic = 0u;
            IOLockUnlock(gSmuLock);
            *reinterpret_cast<NativeSmuState **>(
                static_cast<uint8_t *>(smuCtx) + kNativeSmuPtrOffset) = nullptr;
            IOFree(st, sizeof(NativeSmuState));
        }
        void *ctx = rec->smuCtx;
        rec->smuCtx = nullptr;
        if (ctx && gSmuSwLayout.ctx_size != 0u) {
            IOFree(ctx, gSmuSwLayout.ctx_size);
        }
        return 0u;
    }
    return reinterpret_cast<SmuExitFn>(gOrgSmuSwExit)(smuCtx);
}

// Helper for standalone calls before _smu_sw_init allocates NativeSmuState.
bool initTempSmuCtx(GapuDeviceRecord &rec, gapu_smu13_ctx_t *outCtx) {
    gapu_smu13_ops_t ops {};
    ops.ctx            = &rec;
    ops.smn_read32     = halSmnRead32;
    ops.smn_write32    = halSmnWrite32;
    ops.delay_us       = halDelayUs;
    ops.now_us         = halNowUs;
    ops.invalidate_mem = halInvalidateMem;

    gapu_smu13_config_t cfg {};
    cfg.version        = selectSmuVersion(rec);
    cfg.no_gfxoff      = GapuModePolicy::config().noGfxOff;
    cfg.poll_step_us   = 50u;
    cfg.poll_max_iters = 1000u;
    cfg.cache_ttl_us   = 5000u;
    return gapu_smu13_init(outCtx, &ops, &cfg);
}

} // namespace

namespace GapuSmu13 {

bool init() {
    gSmuLock = IOLockAlloc();
    return gSmuLock != nullptr;
}

bool installHWLibsHooks(KernelPatcher &patcher, size_t hwLibsIndex) {
    mach_vm_address_t swInitAddr = patcher.solveSymbol(hwLibsIndex, "_smu_sw_init");
    mach_vm_address_t hwInitAddr = patcher.solveSymbol(hwLibsIndex, "_smu_hw_init");
    patcher.clearError();

    if (!swInitAddr ||
        !gapu_probe_smu_sw_layout(reinterpret_cast<const uint8_t *>(swInitAddr), 320u,
                                  &gSmuSwLayout)) {
        IOLog("GarnetAPU: [smu13] failed to probe _smu_sw_init layout — fail-closed\n");
        return false;
    }
    if (!hwInitAddr ||
        !gapu_probe_smu_hw_table(reinterpret_cast<const uint8_t *>(hwInitAddr), 512u,
                                 &gSmuHwMinOff, &gSmuHwMaxOff, &gSmuHwCount)) {
        IOLog("GarnetAPU: [smu13] failed to probe _smu_hw_init table — fail-closed\n");
        return false;
    }
    SYSLOG("gapu", "[smu13] probed ABI: ctx=0x%x in=%u out=%u tbl=+0x%x..+0x%x (%u)",
           gSmuSwLayout.ctx_size, gSmuSwLayout.init_in_size, gSmuSwLayout.init_out_size,
           gSmuHwMinOff, gSmuHwMaxOff, gSmuHwCount);

    const GapuHookSpec specs[] = {
        {
            "_smu_sw_init",
            reinterpret_cast<mach_vm_address_t>(hookSmuSwInit),
            &gOrgSmuSwInit, nullptr, nullptr, 0, GapuHookTier::Core, "smu13"
        },
        {
            "_smu_hw_init",
            reinterpret_cast<mach_vm_address_t>(hookSmuHwInit),
            &gOrgSmuHwInit, nullptr, nullptr, 0, GapuHookTier::Core, "smu13"
        },
        {
            "_smu_hw_exit",
            reinterpret_cast<mach_vm_address_t>(hookSmuHwExit),
            &gOrgSmuHwExit, nullptr, nullptr, 0, GapuHookTier::Core, "smu13"
        },
        {
            "_smu_sw_exit",
            reinterpret_cast<mach_vm_address_t>(hookSmuSwExit),
            &gOrgSmuSwExit, nullptr, nullptr, 0, GapuHookTier::Core, "smu13"
        },
    };
    GapuResolveSummary summary {};
    return GapuResolver::applyHooks(patcher, hwLibsIndex, specs, arrsize(specs), &summary);
}

bool sendMessage(GapuDeviceRecord &rec, uint32_t msgId, uint32_t param, uint32_t *outArg) {
    if (!gSmuLock) {
        return false;
    }
    IOLockLock(gSmuLock);
    bool ok = false;
    if (NativeSmuState *st = getStateFromRecord(rec)) {
        ok = gapu_smu13_send_msg(&st->core, msgId, param, outArg);
    } else {
        gapu_smu13_ctx_t tmp {};
        if (initTempSmuCtx(rec, &tmp)) {
            ok = gapu_smu13_send_msg(&tmp, msgId, param, outArg);
        }
    }
    IOLockUnlock(gSmuLock);
    return ok;
}

bool getSmuVersion(GapuDeviceRecord &rec, uint32_t *outVer) {
    if (!gSmuLock) {
        return false;
    }
    IOLockLock(gSmuLock);
    bool ok = false;
    if (NativeSmuState *st = getStateFromRecord(rec)) {
        ok = gapu_smu13_probe_version(&st->core, outVer);
    } else {
        gapu_smu13_ctx_t tmp {};
        if (initTempSmuCtx(rec, &tmp)) {
            ok = gapu_smu13_probe_version(&tmp, outVer);
        }
    }
    IOLockUnlock(gSmuLock);
    return ok;
}

bool gfxOffControl(GapuDeviceRecord &rec, bool allow) {
    if (!gSmuLock) {
        return false;
    }
    IOLockLock(gSmuLock);
    bool ok = false;
    if (NativeSmuState *st = getStateFromRecord(rec)) {
        ok = gapu_smu13_gfx_off_control(&st->core, allow);
    } else {
        gapu_smu13_ctx_t tmp {};
        if (initTempSmuCtx(rec, &tmp)) {
            ok = gapu_smu13_gfx_off_control(&tmp, allow);
        }
    }
    IOLockUnlock(gSmuLock);
    return ok;
}

void disallowGfxOffAndZstates(GapuDeviceRecord &rec) {
    if (!gSmuLock) {
        return;
    }
    IOLockLock(gSmuLock);
    if (NativeSmuState *st = getStateFromRecord(rec)) {
        (void)gapu_smu13_disallow_gfxoff_and_zstates(&st->core);
    } else {
        gapu_smu13_ctx_t tmp {};
        if (initTempSmuCtx(rec, &tmp)) {
            (void)gapu_smu13_disallow_gfxoff_and_zstates(&tmp);
        }
    }
    IOLockUnlock(gSmuLock);
}

bool powerGateVcn(GapuDeviceRecord &rec, bool gate) {
    if (!gSmuLock) {
        return false;
    }
    IOLockLock(gSmuLock);
    bool ok = false;
    if (NativeSmuState *st = getStateFromRecord(rec)) {
        if (gate) {
            (void)gapu_smu13_power_gate_jpeg(&st->core, true);
            ok = gapu_smu13_power_gate_vcn(&st->core, true);
        } else {
            ok = gapu_smu13_power_gate_vcn(&st->core, false);
            if (ok) {
                (void)gapu_smu13_power_gate_jpeg(&st->core, false);
            }
        }
    } else {
        gapu_smu13_ctx_t tmp {};
        if (initTempSmuCtx(rec, &tmp)) {
            if (gate) {
                (void)gapu_smu13_power_gate_jpeg(&tmp, true);
                ok = gapu_smu13_power_gate_vcn(&tmp, true);
            } else {
                ok = gapu_smu13_power_gate_vcn(&tmp, false);
                if (ok) {
                    (void)gapu_smu13_power_gate_jpeg(&tmp, false);
                }
            }
        }
    }
    IOLockUnlock(gSmuLock);
    return ok;
}

bool setVcnMinClockMHz(GapuDeviceRecord &rec, uint32_t mhz) {
    if (!gSmuLock) {
        return false;
    }
    IOLockLock(gSmuLock);
    bool ok = false;
    if (NativeSmuState *st = getStateFromRecord(rec)) {
        ok = gapu_smu13_set_vcn_min_clk_mhz(&st->core, mhz);
    } else {
        gapu_smu13_ctx_t tmp {};
        if (initTempSmuCtx(rec, &tmp)) {
            ok = gapu_smu13_set_vcn_min_clk_mhz(&tmp, mhz);
        }
    }
    IOLockUnlock(gSmuLock);
    return ok;
}

} // namespace GapuSmu13
