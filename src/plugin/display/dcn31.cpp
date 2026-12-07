// SPDX-License-Identifier: MIT
#include "display/dcn31.hpp"
#include "display/dcn31_adv.hpp"

#include "gapu_edid.h"

#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <string.h>

namespace {

constexpr uint32_t kRegGcMcVmFbLocationBase = 0x16FCu; // GC BASE_IDX 0
constexpr uint32_t kRegMmIndexByte          = 0x0000u;
constexpr uint32_t kRegMmDataByte           = 0x0004u;
constexpr uint32_t kRegMmIndexHiByte        = 0x0018u;
constexpr uint32_t kMmIndexVramMask         = 0x80000000u;
constexpr uint32_t kAuxMaxPayload           = 16u;
constexpr uint32_t kAuxPollIters            = 2000u;
constexpr uint32_t kI2cPollIters            = 2000u;
constexpr uint32_t kOtgDisablePollIters     = 500u;
constexpr uint32_t kDmcubPollIters          = 500u; // 500 * 100 us = 50 ms bounded cap
constexpr uint32_t kDmcubPollDelayUs        = 100u;
constexpr uint32_t kDefaultPwmFreqHz        = 1000u;

struct DcnSavedHeadRegs {
    bool     valid;
    uint32_t otgControl;
    uint32_t otgHTotal;
    uint32_t otgHBlank;
    uint32_t otgHSync;
    uint32_t otgHSyncCntl;
    uint32_t otgVTotal;
    uint32_t otgVBlank;
    uint32_t otgVSync;
    uint32_t otgVSyncCntl;
    uint32_t otgVInt0Pos;
    uint32_t otgVInt0Ctrl;
    uint32_t hubpSurfCfg;
    uint32_t hubpTilingCfg;
    uint32_t hubpVpStart;
    uint32_t hubpVpDim;
    uint32_t hubpPitch;
    uint32_t hubpAddrLo;
    uint32_t hubpAddrHi;
    uint32_t blPwmPeriod;
    uint32_t blPwmCntl;
};

struct DcnHeadRuntime {
    bool                    active;
    uint32_t                otgIndex;
    uint32_t                hubpIndex;
    uint32_t                auxIndex;
    uint32_t                hpdIndex;
    bool                    isEdp;
    bool                    hwVblRegistered;
    bool                    hwVblEnabled;
    bool                    hwHpdRegistered;
    bool                    hwHpdEnabled;
    bool                    hasPendingFlip;
    uint8_t                 gammaBank;
    GapuDeviceRecord       *rec;
    GapuDisplayHead        *headPtr;
    gapu_dcn_timing_t       otgTiming;
    gapu_dcn_edid_info_t    edidInfo;
    gapu_dcn_hubp_surface_t pendingFlip;
    GapuDcn31::FbVblSinkFn  vblSink;
    void                   *vblSinkCtx;
    GapuDcn31::FbHpdSinkFn  hpdSink;
    void                   *hpdSinkCtx;
    thread_call_t           hpdDebounceCall;
    gapu_dcn_hpd_debounce_t hpdDebounce;
    DcnSavedHeadRegs        savedRegs;
};

IOLock                     *gDcnLock       = nullptr;
IOSimpleLock               *gVblSpinLock   = nullptr;
GapuDcn31::VblRegisterFn    gVblRegFn      = nullptr;
GapuDcn31::VblUnregisterFn  gVblUnregFn    = nullptr;
GapuDcn31::HpdRegisterFn    gHpdRegFn      = nullptr;
GapuDcn31::HpdUnregisterFn  gHpdUnregFn    = nullptr;
GapuDcn31::UmaValidatorFn   gUmaValidator  = nullptr;

DcnHeadRuntime              gHeads[GAPU_DCN_MAX_HEADS] {};
gapu_dcn_gamma_lut_t        gGammaScratch {};
gapu_dcn_edid_info_t        gHpdEdidScratch {};
bool                        gDmcubDegraded = false;

void ensureLocks() {
    if (__atomic_load_n(&gDcnLock, __ATOMIC_ACQUIRE) == nullptr) {
        IOLock *fresh = IOLockAlloc();
        IOLock *expected = nullptr;
        if (fresh && !__atomic_compare_exchange_n(&gDcnLock, &expected, fresh, false,
                                                  __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            IOLockFree(fresh);
        }
    }
    if (__atomic_load_n(&gVblSpinLock, __ATOMIC_ACQUIRE) == nullptr) {
        IOSimpleLock *fresh = IOSimpleLockAlloc();
        IOSimpleLock *expected = nullptr;
        if (fresh && !__atomic_compare_exchange_n(&gVblSpinLock, &expected, fresh, false,
                                                  __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            IOSimpleLockFree(fresh);
        }
    }
}

uint64_t readUmaBase(GapuDeviceRecord &rec) {
    uint64_t umaBase = 0ULL;
    if (rec.ipDiscReady && rec.gcSeg0Base != 0u) {
        uint32_t fbLocBase = 0u;
        uint32_t byteOff = 0u;
        if (gapu_dcn_reg_byte_offset(rec.gcSeg0Base, kRegGcMcVmFbLocationBase, &byteOff) &&
            GapuPciOwner::readMmio32(rec, byteOff, &fbLocBase)) {
            umaBase = static_cast<uint64_t>(fbLocBase & 0xFFFFFFu) << 24;
        }
    }
    return umaBase;
}

bool validateLowerUma(GapuDeviceRecord &rec, uint64_t mcAddr, uint64_t sizeBytes) {
    // 1. Always enforce local lower-UMA hardware range (from GCMC_VM_FB_LOCATION_BASE + configMemsizeMB/bar0).
    const uint64_t umaBase = readUmaBase(rec);
    uint64_t realUmaBytes = rec.configMemsizeMB
        ? (static_cast<uint64_t>(rec.configMemsizeMB) << 20)
        : rec.bar0Size;
    if (realUmaBytes == 0ULL) {
        realUmaBytes = 512ULL * 1024ULL * 1024ULL;
    }

    if (!gapu_dcn_is_mc_addr_in_lower_uma(mcAddr, sizeBytes, umaBase, realUmaBytes)) {
        return false;
    }

    // 2. If Track 2 Shared-RAM validator is injected, also verify against live Mechanism B pool bounds.
    auto validator = __atomic_load_n(&gUmaValidator, __ATOMIC_ACQUIRE);
    if (validator != nullptr && !validator(&rec, mcAddr, sizeBytes)) {
        return false;
    }
    return true;
}

bool programHubpSurfaceLocked(GapuDeviceRecord &rec,
                              uint32_t          hubpIdx,
                              const gapu_dcn_hubp_surface_t &surf) {
    const uint32_t rFlip   = gapu_dcn_hubp_reg(hubpIdx, GAPU_DCN_REG_HUBP0_FLIP_CONTROL);
    const uint32_t rCfg    = gapu_dcn_hubp_reg(hubpIdx, GAPU_DCN_REG_HUBP0_SURFACE_CONFIG);
    const uint32_t rTile   = gapu_dcn_hubp_reg(hubpIdx, GAPU_DCN_REG_HUBP0_TILING_CONFIG);
    const uint32_t rPitch  = gapu_dcn_hubp_reg(hubpIdx, GAPU_DCN_REG_HUBP0_SURFACE_PITCH);
    const uint32_t rVpPos  = gapu_dcn_hubp_reg(hubpIdx, GAPU_DCN_REG_HUBP0_PRI_VIEWPORT_START);
    const uint32_t rVpDim  = gapu_dcn_hubp_reg(hubpIdx, GAPU_DCN_REG_HUBP0_PRI_VIEWPORT_DIM);
    const uint32_t rAddrLo = gapu_dcn_hubp_reg(hubpIdx, GAPU_DCN_REG_HUBP0_PRIMARY_SURF_ADDR);
    const uint32_t rAddrHi = gapu_dcn_hubp_reg(hubpIdx, GAPU_DCN_REG_HUBP0_PRIMARY_SURF_ADDR_HI);

    uint32_t flipCtrl = 0u;
    (void)GapuDcn31::readReg(rec, rFlip, &flipCtrl);

    // Lock surface double-buffered update, program registers, then atomically unlock.
    (void)GapuDcn31::writeReg(rec, rFlip,
                              (flipCtrl & ~GAPU_DCN_HUBP_FLIP_TYPE_IMMEDIATE_MASK) |
                              GAPU_DCN_HUBP_FLIP_UPDATE_LOCK_MASK);

    bool ok = true;
    ok = GapuDcn31::writeReg(rec, rCfg,    surf.surface_config_reg) && ok;
    ok = GapuDcn31::writeReg(rec, rTile,   surf.tiling_config_reg)  && ok;
    ok = GapuDcn31::writeReg(rec, rPitch,  surf.pitch_reg)          && ok;
    ok = GapuDcn31::writeReg(rec, rVpPos,  surf.viewport_start_reg) && ok;
    ok = GapuDcn31::writeReg(rec, rVpDim,  surf.viewport_dim_reg)   && ok;
    ok = GapuDcn31::writeReg(rec, rAddrHi, surf.addr_hi)            && ok;
    ok = GapuDcn31::writeReg(rec, rAddrLo, surf.addr_lo)            && ok;

    (void)GapuDcn31::writeReg(rec, rFlip,
                              flipCtrl & ~(GAPU_DCN_HUBP_FLIP_UPDATE_LOCK_MASK |
                                           GAPU_DCN_HUBP_FLIP_TYPE_IMMEDIATE_MASK));
    return ok;
}

bool programDppScalerLocked(GapuDeviceRecord            &rec,
                            uint32_t                     dppIdx,
                            const gapu_dcn_dpp_scaler_t &scl) {
    bool ok = true;
    ok = GapuDcn31::writeReg(rec, gapu_dcn_dpp_reg(dppIdx, GAPU_DCN_REG_DSCL0_SCL_MODE),
                             scl.scl_mode_reg) && ok;
    ok = GapuDcn31::writeReg(rec, gapu_dcn_dpp_reg(dppIdx, GAPU_DCN_REG_DSCL0_SCL_TAP_CONTROL),
                             scl.tap_control_reg) && ok;
    ok = GapuDcn31::writeReg(rec, gapu_dcn_dpp_reg(dppIdx, GAPU_DCN_REG_DSCL0_HORZ_SCALE_RATIO),
                             scl.horz_ratio_reg) && ok;
    ok = GapuDcn31::writeReg(rec, gapu_dcn_dpp_reg(dppIdx, GAPU_DCN_REG_DSCL0_HORZ_FILTER_INIT),
                             scl.horz_init_reg) && ok;
    ok = GapuDcn31::writeReg(rec, gapu_dcn_dpp_reg(dppIdx, GAPU_DCN_REG_DSCL0_VERT_SCALE_RATIO),
                             scl.vert_ratio_reg) && ok;
    ok = GapuDcn31::writeReg(rec, gapu_dcn_dpp_reg(dppIdx, GAPU_DCN_REG_DSCL0_VERT_FILTER_INIT),
                             scl.vert_init_reg) && ok;
    ok = GapuDcn31::writeReg(rec, gapu_dcn_dpp_reg(dppIdx, GAPU_DCN_REG_DSCL0_RECOUT_START),
                             scl.recout_start_reg) && ok;
    ok = GapuDcn31::writeReg(rec, gapu_dcn_dpp_reg(dppIdx, GAPU_DCN_REG_DSCL0_RECOUT_SIZE),
                             scl.recout_size_reg) && ok;
    ok = GapuDcn31::writeReg(rec, gapu_dcn_dpp_reg(dppIdx, GAPU_DCN_REG_DSCL0_MPC_SIZE),
                             scl.mpc_size_reg) && ok;
    return ok;
}

uint64_t getNowMs() {
    uint64_t nowAbs = 0ULL;
    uint64_t nowNs  = 0ULL;
    clock_get_uptime(&nowAbs);
    absolutetime_to_nanoseconds(nowAbs, &nowNs);
    return nowNs / 1000000ULL;
}

uint64_t resolveRealUmaBytes(const GapuDeviceRecord &rec) {
    uint64_t bytes = rec.configMemsizeMB
        ? (static_cast<uint64_t>(rec.configMemsizeMB) << 20)
        : rec.bar0Size;
    if (bytes == 0ULL) {
        bytes = 512ULL * 1024ULL * 1024ULL;
    }
    return bytes;
}

bool writeVramViaMmIndex(GapuDeviceRecord &rec,
                         uint64_t          vramByteAddr,
                         const uint8_t    *src,
                         size_t            len) {
    if (!src || (len & 3u) != 0u || (vramByteAddr & 3u) != 0u ||
        !GapuPciOwner::ensureMmioMapped(rec)) {
        return false;
    }

    uint32_t savedIdx = 0u, savedHi = 0u;
    (void)GapuPciOwner::readMmio32(rec, kRegMmIndexByte, &savedIdx);
    (void)GapuPciOwner::readMmio32(rec, kRegMmIndexHiByte, &savedHi);

    uint32_t lastHi = 0xFFFFFFFFu;
    const size_t dwords = len / 4u;
    bool ok = true;
    for (size_t i = 0u; i < dwords; ++i) {
        const uint64_t pos = vramByteAddr + (static_cast<uint64_t>(i) * 4u);
        const uint32_t lo  = static_cast<uint32_t>(pos & 0x7FFFFFFFu) | kMmIndexVramMask;
        const uint32_t hi  = static_cast<uint32_t>(pos >> 31);
        uint32_t val = 0u;
        memcpy(&val, src + (i * 4u), sizeof(val));

        if (hi != lastHi) {
            if (!GapuPciOwner::writeMmio32(rec, kRegMmIndexHiByte, hi)) {
                ok = false;
                break;
            }
            lastHi = hi;
        }
        if (!GapuPciOwner::writeMmio32(rec, kRegMmIndexByte, lo) ||
            !GapuPciOwner::writeMmio32(rec, kRegMmDataByte, val)) {
            ok = false;
            break;
        }
    }

    (void)GapuPciOwner::writeMmio32(rec, kRegMmIndexHiByte, savedHi);
    (void)GapuPciOwner::writeMmio32(rec, kRegMmIndexByte, savedIdx);
    __asm__ volatile("mfence" ::: "memory");
    return ok;
}

bool writeVramBytes(GapuDeviceRecord &rec,
                    uint64_t          umaBase,
                    uint64_t          mcAddr,
                    const void       *src,
                    size_t            len) {
    if (!src || len == 0u || (len & 3u) != 0u || mcAddr < umaBase) {
        return false;
    }
    const uint64_t vramOff = mcAddr - umaBase;
    const auto *bytes = static_cast<const uint8_t *>(src);

    // Prefer direct BAR0 sub-mapping when target lies within PCI BAR0 aperture.
    if (rec.pci) {
        if (IODeviceMemory *bar0 = rec.pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0)) {
            const uint64_t bar0Len = static_cast<uint64_t>(bar0->getLength());
            if (vramOff <= bar0Len && static_cast<uint64_t>(len) <= bar0Len - vramOff) {
                if (IOMemoryMap *map = bar0->createMappingInTask(
                        kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache, vramOff, len)) {
                    auto *dst32 = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
                    const size_t dwords = len / 4u;
                    for (size_t i = 0u; i < dwords; ++i) {
                        uint32_t dw = 0u;
                        memcpy(&dw, bytes + (i * 4u), sizeof(dw));
                        dst32[i] = dw;
                    }
                    __asm__ volatile("sfence" ::: "memory");
                    map->release();
                    return true;
                }
            }
        }
    }

    // Fallback: MM_INDEX/MM_DATA indirect VRAM write (handles UMA beyond BAR0 aperture).
    return writeVramViaMmIndex(rec, vramOff, bytes, len);
}

bool probeDmcubInbox1(GapuDeviceRecord         &rec,
                      uint64_t                 *outUmaBase,
                      gapu_dmcub_inbox1_info_t *outInfo) {
    if (!outInfo) {
        return false;
    }

    gapu_dmcub_hw_state_t hw {};
    if (!GapuDcn31::readReg(rec, GAPU_DCN_REG_DMCUB_CNTL, &hw.cntl) ||
        !GapuDcn31::readReg(rec, GAPU_DCN_REG_DMCUB_CNTL2, &hw.cntl2) ||
        !GapuDcn31::readReg(rec, GAPU_DCN_REG_DMCUB_SCRATCH0, &hw.scratch0) ||
        !GapuDcn31::readReg(rec, GAPU_DCN_REG_DMCUB_INBOX1_BASE, &hw.inbox1_base) ||
        !GapuDcn31::readReg(rec, GAPU_DCN_REG_DMCUB_INBOX1_SIZE, &hw.inbox1_size) ||
        !GapuDcn31::readReg(rec, GAPU_DCN_REG_DMCUB_INBOX1_WPTR, &hw.inbox1_wptr) ||
        !GapuDcn31::readReg(rec, GAPU_DCN_REG_DMCUB_INBOX1_RPTR, &hw.inbox1_rptr)) {
        return false;
    }

    for (uint32_t i = 0u; i < GAPU_DCN_DMCUB_CW_COUNT; ++i) {
        (void)GapuDcn31::readReg(rec, gapu_dcn_dmcub_cw_base_reg(i), &hw.cw[i].base_address);
        (void)GapuDcn31::readReg(rec, gapu_dcn_dmcub_cw_top_reg(i), &hw.cw[i].top_address);
        (void)GapuDcn31::readReg(rec, gapu_dcn_dmcub_cw_offset_reg(i), &hw.cw[i].offset_lo);
        (void)GapuDcn31::readReg(rec, gapu_dcn_dmcub_cw_offset_hi_reg(i), &hw.cw[i].offset_hi);
    }
    (void)GapuDcn31::readReg(rec, GAPU_DCN_REG_DMCUB_REGION4_TOP_ADDRESS, &hw.region4_top);
    (void)GapuDcn31::readReg(rec, GAPU_DCN_REG_DMCUB_REGION4_OFFSET, &hw.region4_off_lo);
    (void)GapuDcn31::readReg(rec, GAPU_DCN_REG_DMCUB_REGION4_OFFSET_HIGH, &hw.region4_off_hi);

    const uint64_t umaBase      = readUmaBase(rec);
    const uint64_t realUmaBytes = resolveRealUmaBytes(rec);
    if (outUmaBase) {
        *outUmaBase = umaBase;
    }

    return gapu_dcn_dmcub_validate_inbox1(&hw, umaBase, realUmaBytes, outInfo);
}

void writeDmcubScratchMetadata(GapuDeviceRecord        &rec,
                               uint32_t                 otgIdx,
                               const gapu_dcn_timing_t &timing,
                               uint8_t                  bpc,
                               uint8_t                  encModeLegacy) {
    gapu_atombios_crtc_params_t atomParams {};
    if (!gapu_dcn_build_atombios_crtc_params(static_cast<uint8_t>(otgIdx),
                                             &timing, bpc, encModeLegacy, &atomParams)) {
        return;
    }
    (void)GapuDcn31::writeReg(rec, GAPU_DCN_REG_DMCUB_SCRATCH0, atomParams.pixel_clock_10khz);
    (void)GapuDcn31::writeReg(rec, GAPU_DCN_REG_DMCUB_SCRATCH1,
                              (static_cast<uint32_t>(atomParams.h_total) << 16) |
                              static_cast<uint32_t>(atomParams.v_total));
}

bool submitDmcubInbox1Cmd(GapuDeviceRecord               &rec,
                          uint64_t                        umaBase,
                          const gapu_dmcub_inbox1_info_t &info,
                          const gapu_dmcub_cmd_t         &cmd) {
    if (!info.valid || info.inbox1_size < GAPU_DMUB_CMD_SIZE_BYTES) {
        return false;
    }

    // Re-read live WPTR/RPTR immediately before writing the slot.
    uint32_t wptr = 0u, rptr = 0u;
    if (!GapuDcn31::readReg(rec, GAPU_DCN_REG_DMCUB_INBOX1_WPTR, &wptr) ||
        !GapuDcn31::readReg(rec, GAPU_DCN_REG_DMCUB_INBOX1_RPTR, &rptr)) {
        return false;
    }
    if (wptr >= info.inbox1_size || (wptr & (GAPU_DMUB_CMD_SIZE_BYTES - 1u)) != 0u ||
        rptr >= info.inbox1_size || (rptr & (GAPU_DMUB_CMD_SIZE_BYTES - 1u)) != 0u) {
        return false;
    }

    const uint32_t nextWptr = gapu_dcn_dmcub_next_wptr(wptr, info.inbox1_size);
    if (nextWptr == rptr) {
        return false; // Inbox1 ring full
    }

    const uint64_t slotMc = info.inbox1_mc_base + static_cast<uint64_t>(wptr);
    if (!writeVramBytes(rec, umaBase, slotMc, cmd.bytes, sizeof(cmd.bytes))) {
        return false;
    }

    __asm__ volatile("mfence" ::: "memory");
    if (!GapuDcn31::writeReg(rec, GAPU_DCN_REG_DMCUB_INBOX1_WPTR, nextWptr)) {
        return false;
    }

    // Bounded poll (<= 50 ms) for GOP DMCUB to consume the 64-byte packet.
    for (uint32_t iter = 0u; iter < kDmcubPollIters; ++iter) {
        uint32_t curRptr = 0u;
        if (!GapuDcn31::readReg(rec, GAPU_DCN_REG_DMCUB_INBOX1_RPTR, &curRptr) ||
            curRptr == 0xFFFFFFFFu) {
            return false;
        }
        if (curRptr == nextWptr) {
            return true;
        }
        IODelay(kDmcubPollDelayUs);
    }
    return false;
}

bool edidExtChecksumOk(const uint8_t blk[128]) {
    uint8_t sum = 0u;
    for (size_t i = 0u; i < 128u; ++i) {
        sum = static_cast<uint8_t>(sum + blk[i]);
    }
    return sum == 0u;
}

bool readEdidViaAux(GapuDeviceRecord &rec, uint32_t auxIdx, uint8_t outEdid[256], uint32_t *outBlocks) {
    // Set EDID offset 0x00 via I2C-over-AUX write (cmd 0x04 = MOT|I2C_WRITE, addr 0x50)
    uint8_t zero = 0u;
    if (!GapuDcn31::auxTransfer(rec, auxIdx, 0x04u, 0x50u, &zero, 1u, true)) {
        return false;
    }
    // Read 128 bytes in 16-byte chunks via I2C-over-AUX read (cmd 0x05 = MOT|I2C_READ)
    for (uint32_t off = 0u; off < 128u; off += 16u) {
        uint8_t cmd = (off + 16u < 128u) ? 0x05u : 0x01u;
        if (!GapuDcn31::auxTransfer(rec, auxIdx, cmd, 0x50u, outEdid + off, 16u, false)) {
            return false;
        }
    }
    if (!gapu_edid_validate(outEdid, 128u)) {
        return false;
    }
    *outBlocks = 1u;

    // Optional Block 1 (CEA-861 or DisplayID extension) when EDID[126] >= 1.
    if (outEdid[126] >= 1u) {
        uint8_t extOff = 128u;
        if (GapuDcn31::auxTransfer(rec, auxIdx, 0x04u, 0x50u, &extOff, 1u, true)) {
            bool extOk = true;
            for (uint32_t off = 0u; off < 128u; off += 16u) {
                uint8_t cmd = (off + 16u < 128u) ? 0x05u : 0x01u;
                if (!GapuDcn31::auxTransfer(rec, auxIdx, cmd, 0x50u, outEdid + 128u + off, 16u, false)) {
                    extOk = false;
                    break;
                }
            }
            if (extOk && edidExtChecksumOk(outEdid + 128u)) {
                *outBlocks = 2u;
            }
        }
    }
    return true;
}

bool readEdidViaDdcI2c(GapuDeviceRecord &rec, uint32_t ddcIdx, uint8_t outEdid[256], uint32_t *outBlocks) {
    for (uint32_t off = 0u; off < 128u; off += 16u) {
        if (!GapuDcn31::ddcI2cTransfer(rec, ddcIdx, 0x50u, static_cast<uint8_t>(off),
                                       outEdid + off, 16u, false)) {
            return false;
        }
    }
    if (!gapu_edid_validate(outEdid, 128u)) {
        return false;
    }
    *outBlocks = 1u;
    if (outEdid[126] >= 1u) {
        bool extOk = true;
        for (uint32_t off = 0u; off < 128u; off += 16u) {
            if (!GapuDcn31::ddcI2cTransfer(rec, ddcIdx, 0x50u, static_cast<uint8_t>(128u + off),
                                           outEdid + 128u + off, 16u, false)) {
                extOk = false;
                break;
            }
        }
        if (extOk && edidExtChecksumOk(outEdid + 128u)) {
            *outBlocks = 2u;
        }
    }
    return true;
}

void vblAdapterCallback(uint32_t headIdx, void * /*ctx*/) {
    GapuDcn31::onHwVblInterrupt(headIdx);
}

void hpdAdapterCallback(uint32_t hpdIdx, bool isRxPulse, void * /*ctx*/) {
    GapuDcn31::onHwHpdInterrupt(hpdIdx, isRxPulse);
}

// Deferred HPD debounce worker (runs on kernel thread_call, never on IH 5.2 ISR/filter).
void hpdDebounceWork(thread_call_param_t param0, thread_call_param_t /*param1*/) {
    const uint32_t headIdx = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(param0));
    if (headIdx >= GAPU_DCN_MAX_HEADS || !gDcnLock || !gVblSpinLock) {
        return;
    }

    IOLockLock(gDcnLock);
    DcnHeadRuntime &rt = gHeads[headIdx];
    if (!rt.active || !rt.hwHpdEnabled || !rt.rec) {
        IOLockUnlock(gDcnLock);
        return;
    }

    GapuDeviceRecord *rec = rt.rec;
    uint32_t rawStatus = 0u;
    gapu_dcn_hpd_status_t st {};
    if (!GapuDcn31::readReg(*rec, gapu_dcn_hpd_reg(rt.hpdIndex), &rawStatus) ||
        !gapu_dcn_hpd_parse_status(rawStatus, &st)) {
        IOLockUnlock(gDcnLock);
        return;
    }

    // Re-sync interrupt polarity to opposite edge of freshly sampled HPD sense.
    uint32_t curCtrl = 0u;
    if (GapuDcn31::readReg(*rec, gapu_dcn_hpd_ctrl_reg(rt.hpdIndex), &curCtrl)) {
        uint32_t nextCtrl = gapu_dcn_hpd_ack_control_value(
            curCtrl, st.int_pending, st.rx_pending, st.connected);
        (void)GapuDcn31::writeReg(*rec, gapu_dcn_hpd_ctrl_reg(rt.hpdIndex), nextCtrl);
    }

    const uint64_t nowMs = getNowMs();
    bool finalConnected = false;
    bool isRxOnly       = false;
    bool deliver        = false;

    IOSimpleLockLock(gVblSpinLock);
    deliver = gapu_dcn_hpd_debounce_complete(&rt.hpdDebounce, st.connected, nowMs,
                                             &finalConnected, &isRxOnly);
    IOSimpleLockUnlock(gVblSpinLock);

    if (!deliver) {
        IOLockUnlock(gDcnLock);
        return;
    }

    // On connect (or DP short-pulse while connected), re-read EDID via AUX/DDC I2C.
    if (finalConnected) {
        uint8_t rawEdid[256] {};
        uint32_t edidBlocks = 0u;
        bool viaAux = false;
        if (GapuDcn31::readEdidRaw(*rec, rt.auxIndex, rawEdid, &edidBlocks, &viaAux) &&
            gapu_dcn_parse_edid(rawEdid, edidBlocks * 128u, &gHpdEdidScratch) &&
            gHpdEdidScratch.mode_count > 0u) {
            rt.edidInfo = gHpdEdidScratch;
            if (rt.headPtr) {
                const gapu_dcn_mode_entry_t &native = rt.edidInfo.modes[0];
                rt.headPtr->online          = true;
                rt.headPtr->nativeWidth     = native.timing.h_active;
                rt.headPtr->nativeHeight    = native.timing.v_active;
                rt.headPtr->nativeRefreshHz = native.timing.refresh_hz;
                rt.headPtr->pixelClockKhz   = native.timing.pixel_clock_khz;
                rt.headPtr->imageWidthMm    = rt.edidInfo.image_width_mm ? rt.edidInfo.image_width_mm : 600u;
                rt.headPtr->imageHeightMm   = rt.edidInfo.image_height_mm ? rt.edidInfo.image_height_mm : 340u;
                rt.headPtr->bpc             = rt.edidInfo.bpc ? rt.edidInfo.bpc : 8u;
                rt.headPtr->maxFrlRate      = rt.edidInfo.max_frl_rate;
                rt.headPtr->audioCapable    = (rt.edidInfo.sad_count > 0u);
                rt.headPtr->edidBlockCount  = edidBlocks;
                memcpy(rt.headPtr->edid, rawEdid, GAPU_EDID_BLOCK_SIZE);
                if (edidBlocks >= 2u) {
                    memcpy(rt.headPtr->edidExt, rawEdid + GAPU_EDID_BLOCK_SIZE, GAPU_EDID_BLOCK_SIZE);
                }
                if (GapuDcn31Adv::isEnabled() && rt.headPtr->audioCapable) {
                    (void)GapuDcn31Adv::programHdauEld(*rec, headIdx, *rt.headPtr, rt.edidInfo);
                }
            }
        } else if (rt.headPtr) {
            rt.headPtr->online = true;
        }
    } else if (rt.headPtr) {
        rt.headPtr->online = false;
    }

    GapuDcn31::FbHpdSinkFn sink = nullptr;
    void *sinkCtx = nullptr;
    IOSimpleLockLock(gVblSpinLock);
    sink    = rt.hpdSink;
    sinkCtx = rt.hpdSinkCtx;
    IOSimpleLockUnlock(gVblSpinLock);

    SYSLOG("gapu", "[dcn31] head%u HPD debounced connected=%d rxOnly=%d modes=%u",
           headIdx, finalConnected ? 1 : 0, isRxOnly ? 1 : 0, rt.edidInfo.mode_count);

    IOLockUnlock(gDcnLock);

    // Invoke WindowServer connectSlot callback outside all locks.
    if (sink) {
        sink(headIdx, finalConnected, sinkCtx);
    }
}

} // namespace

namespace GapuDcn31 {

void setVblRegistrar(VblRegisterFn regFn, VblUnregisterFn unregFn) {
    __atomic_store_n(&gVblRegFn, regFn, __ATOMIC_RELEASE);
    __atomic_store_n(&gVblUnregFn, unregFn, __ATOMIC_RELEASE);
}

void setHpdRegistrar(HpdRegisterFn regFn, HpdUnregisterFn unregFn) {
    __atomic_store_n(&gHpdRegFn, regFn, __ATOMIC_RELEASE);
    __atomic_store_n(&gHpdUnregFn, unregFn, __ATOMIC_RELEASE);
}

void setUmaValidator(UmaValidatorFn fn) {
    __atomic_store_n(&gUmaValidator, fn, __ATOMIC_RELEASE);
}

void setFbVblSink(uint32_t headIdx, FbVblSinkFn fn, void *ctx) {
    if (headIdx >= GAPU_DCN_MAX_HEADS) {
        return;
    }
    ensureLocks();
    if (!gVblSpinLock) {
        return;
    }
    IOSimpleLockLock(gVblSpinLock);
    gHeads[headIdx].vblSink    = fn;
    gHeads[headIdx].vblSinkCtx = ctx;
    IOSimpleLockUnlock(gVblSpinLock);
}

void setFbHpdSink(uint32_t headIdx, GapuDisplayHead *headPtr, FbHpdSinkFn fn, void *ctx) {
    if (headIdx >= GAPU_DCN_MAX_HEADS) {
        return;
    }
    ensureLocks();
    if (!gDcnLock || !gVblSpinLock) {
        return;
    }
    IOLockLock(gDcnLock);
    gHeads[headIdx].headPtr = headPtr;
    IOSimpleLockLock(gVblSpinLock);
    gHeads[headIdx].hpdSink    = fn;
    gHeads[headIdx].hpdSinkCtx = ctx;
    IOSimpleLockUnlock(gVblSpinLock);
    IOLockUnlock(gDcnLock);
}

bool readReg(GapuDeviceRecord &rec, uint32_t dwordOff, uint32_t *outVal) {
    if (!rec.ipDiscReady || rec.dmuSeg2Base == 0u || !outVal) {
        return false;
    }
    uint32_t byteOff = 0u;
    if (!gapu_dcn_reg_byte_offset(rec.dmuSeg2Base, dwordOff, &byteOff)) {
        return false;
    }
    return GapuPciOwner::readMmio32(rec, byteOff, outVal);
}

bool writeReg(GapuDeviceRecord &rec, uint32_t dwordOff, uint32_t val) {
    if (!rec.ipDiscReady || rec.dmuSeg2Base == 0u) {
        return false;
    }
    uint32_t byteOff = 0u;
    if (!gapu_dcn_reg_byte_offset(rec.dmuSeg2Base, dwordOff, &byteOff)) {
        return false;
    }
    return GapuPciOwner::writeMmio32(rec, byteOff, val);
}

bool auxTransfer(GapuDeviceRecord &rec,
                 uint32_t          auxIdx,
                 uint8_t           cmd,
                 uint32_t          addr,
                 uint8_t          *buf,
                 uint32_t          len,
                 bool              isWrite) {
    if (auxIdx >= GAPU_DCN_MAX_HEADS || len > kAuxMaxPayload || (len > 0u && !buf)) {
        return false;
    }

    const uint32_t rCtrl   = gapu_dcn_aux_reg(auxIdx, GAPU_DCN_REG_DP_AUX0_CONTROL);
    const uint32_t rSwCtrl = gapu_dcn_aux_reg(auxIdx, GAPU_DCN_REG_DP_AUX0_SW_CONTROL);
    const uint32_t rStatus = gapu_dcn_aux_reg(auxIdx, GAPU_DCN_REG_DP_AUX0_SW_STATUS);
    const uint32_t rData   = gapu_dcn_aux_reg(auxIdx, GAPU_DCN_REG_DP_AUX0_SW_DATA);

    uint32_t ctrl = 0u;
    if (!readReg(rec, rCtrl, &ctrl)) {
        return false;
    }
    if ((ctrl & 1u) == 0u) {
        (void)writeReg(rec, rCtrl, ctrl | 1u);
    }

    // Build 3- or 4-byte DP AUX request header: [cmd[3:0] | addr[19:16]], addr[15:8], addr[7:0], [len-1].
    uint8_t hdr[4] {};
    hdr[0] = static_cast<uint8_t>(((cmd & 0x0Fu) << 4) | ((addr >> 16) & 0x0Fu));
    hdr[1] = static_cast<uint8_t>((addr >> 8) & 0xFFu);
    hdr[2] = static_cast<uint8_t>(addr & 0xFFu);
    uint32_t hdrLen = 3u;
    if (len > 0u) {
        hdr[3] = static_cast<uint8_t>((len - 1u) & 0x0Fu);
        hdrLen = 4u;
    }

    // Write request bytes to AUX SW FIFO (index 0, auto-increment).
    uint32_t wrTotal = hdrLen + (isWrite ? len : 0u);
    for (uint32_t i = 0u; i < wrTotal; ++i) {
        uint8_t b = (i < hdrLen) ? hdr[i] : buf[i - hdrLen];
        uint32_t dataWord = (static_cast<uint32_t>(b) << GAPU_DCN_AUX_SW_DATA_SHIFT);
        if (i == 0u) {
            dataWord |= (0u << GAPU_DCN_AUX_SW_DATA_INDEX_SHIFT);
        }
        if (!writeReg(rec, rData, dataWord)) {
            return false;
        }
    }

    // Trigger SW AUX transaction.
    uint32_t goWord = ((wrTotal & 0x1Fu) << GAPU_DCN_AUX_SW_WR_BYTES_SHIFT) | GAPU_DCN_AUX_SW_GO_MASK;
    if (!writeReg(rec, rSwCtrl, goWord)) {
        return false;
    }

    uint32_t st = 0u;
    bool done = false;
    for (uint32_t iter = 0u; iter < kAuxPollIters; ++iter) {
        if (!readReg(rec, rStatus, &st)) {
            return false;
        }
        if ((st & GAPU_DCN_AUX_SW_DONE_MASK) != 0u) {
            done = true;
            break;
        }
        IODelay(10);
    }
    if (!done || (st & (GAPU_DCN_AUX_SW_RX_TIMEOUT_MASK | GAPU_DCN_AUX_SW_HPD_DISCON_MASK)) != 0u) {
        return false;
    }

    // Read reply header byte (index 0, RW=1) -> reply[7:4] == 0x00 is AUX_ACK.
    (void)writeReg(rec, rData, GAPU_DCN_AUX_SW_DATA_RW_MASK);
    uint32_t replyWord = 0u;
    if (!readReg(rec, rData, &replyWord)) {
        return false;
    }
    uint8_t replyByte = static_cast<uint8_t>((replyWord >> GAPU_DCN_AUX_SW_DATA_SHIFT) & 0xFFu);
    if ((replyByte & 0x30u) != 0u) {
        return false; // NACK or DEFER
    }

    if (!isWrite && len > 0u) {
        for (uint32_t i = 0u; i < len; ++i) {
            uint32_t rw = 0u;
            if (!readReg(rec, rData, &rw)) {
                return false;
            }
            buf[i] = static_cast<uint8_t>((rw >> GAPU_DCN_AUX_SW_DATA_SHIFT) & 0xFFu);
        }
    }
    return true;
}

bool ddcI2cTransfer(GapuDeviceRecord &rec,
                    uint32_t          ddcIdx,
                    uint8_t           slaveAddr7,
                    uint8_t           regOffset,
                    uint8_t          *buf,
                    uint32_t          len,
                    bool              isWrite) {
    if (ddcIdx >= 4u || len == 0u || len > 16u || !buf) {
        return false;
    }

    // Reset I2C status before initiating transaction.
    (void)writeReg(rec, GAPU_DCN_REG_DC_I2C_CONTROL,
                   GAPU_DCN_I2C_SW_STATUS_RESET_MASK | ((ddcIdx & 0x07u) << 8));

    if (isWrite) {
        // Single write transaction: slaveAddr<<1 | 0, regOffset, buf[0..len-1].
        uint32_t tx0 = (1u << 12) | (1u << 13) | (1u << 8) | (((len + 1u) & 0x3FFu) << 16);
        (void)writeReg(rec, GAPU_DCN_REG_DC_I2C_TRANSACTION0, tx0);
        // Load address + regOffset + data into DC_I2C_DATA FIFO.
        (void)writeReg(rec, GAPU_DCN_REG_DC_I2C_DATA,
                       (1u << 31) | (static_cast<uint32_t>(slaveAddr7 << 1) << 8));
        (void)writeReg(rec, GAPU_DCN_REG_DC_I2C_DATA, (static_cast<uint32_t>(regOffset) << 8));
        for (uint32_t i = 0u; i < len; ++i) {
            (void)writeReg(rec, GAPU_DCN_REG_DC_I2C_DATA, (static_cast<uint32_t>(buf[i]) << 8));
        }
        (void)writeReg(rec, GAPU_DCN_REG_DC_I2C_CONTROL,
                       GAPU_DCN_I2C_GO_MASK | ((ddcIdx & 0x07u) << 8));
    } else {
        // Transaction 0: write offset (1 byte), Transaction 1: read len bytes.
        uint32_t tx0 = (1u << 12) | (1u << 8) | (1u << 16); // START, write 1 byte
        uint32_t tx1 = 1u | (1u << 12) | (1u << 13) | (1u << 8) | ((len & 0x3FFu) << 16);
        (void)writeReg(rec, GAPU_DCN_REG_DC_I2C_TRANSACTION0, tx0);
        (void)writeReg(rec, GAPU_DCN_REG_DC_I2C_TRANSACTION0 + 1u, tx1);
        (void)writeReg(rec, GAPU_DCN_REG_DC_I2C_DATA,
                       (1u << 31) | (static_cast<uint32_t>(slaveAddr7 << 1) << 8));
        (void)writeReg(rec, GAPU_DCN_REG_DC_I2C_DATA, (static_cast<uint32_t>(regOffset) << 8));
        (void)writeReg(rec, GAPU_DCN_REG_DC_I2C_DATA,
                       (static_cast<uint32_t>((slaveAddr7 << 1) | 1u) << 8));
        (void)writeReg(rec, GAPU_DCN_REG_DC_I2C_CONTROL,
                       GAPU_DCN_I2C_GO_MASK | ((ddcIdx & 0x07u) << 8) | (1u << 20));
    }

    uint32_t st = 0u;
    bool done = false;
    for (uint32_t iter = 0u; iter < kI2cPollIters; ++iter) {
        if (!readReg(rec, GAPU_DCN_REG_DC_I2C_SW_STATUS, &st)) {
            return false;
        }
        if ((st & GAPU_DCN_I2C_SW_DONE_MASK) != 0u) {
            done = true;
            break;
        }
        IODelay(15);
    }
    if (!done || (st & (GAPU_DCN_I2C_SW_ABORTED_MASK | GAPU_DCN_I2C_SW_TIMEOUT_MASK |
                        GAPU_DCN_I2C_SW_STOPPED_NACK_MASK)) != 0u) {
        return false;
    }

    if (!isWrite) {
        (void)writeReg(rec, GAPU_DCN_REG_DC_I2C_DATA, (1u << 31) | 1u);
        for (uint32_t i = 0u; i < len; ++i) {
            uint32_t dw = 0u;
            if (!readReg(rec, GAPU_DCN_REG_DC_I2C_DATA, &dw)) {
                return false;
            }
            buf[i] = static_cast<uint8_t>((dw >> 8) & 0xFFu);
        }
    }
    return true;
}

bool readEdidRaw(GapuDeviceRecord &rec,
                 uint32_t          headIdx,
                 uint8_t           outEdid[256],
                 uint32_t         *outBlocks,
                 bool             *outViaAux) {
    if (!outEdid || !outBlocks || headIdx >= GAPU_DCN_MAX_HEADS) {
        return false;
    }
    memset(outEdid, 0, 256u);
    *outBlocks = 0u;
    if (outViaAux) {
        *outViaAux = false;
    }
    if (readEdidViaAux(rec, headIdx, outEdid, outBlocks)) {
        if (outViaAux) *outViaAux = true;
        return true;
    }
    if (readEdidViaDdcI2c(rec, headIdx, outEdid, outBlocks)) {
        return true;
    }
    return false;
}

bool probeHeads(GapuDeviceRecord &rec,
                GapuDisplayHead   outHeads[kGapuMaxDisplayHeads],
                uint32_t         *outCount) {
    if (!outHeads || !outCount) {
        return false;
    }
    *outCount = 0u;
    ensureLocks();
    if (!gDcnLock || !gVblSpinLock) {
        return false;
    }
    if (!rec.ipDiscReady || rec.dmuSeg2Base == 0u || !GapuPciOwner::ensureMmioMapped(rec)) {
        SYSLOG("gapu", "[dcn31] DMU seg2 or MMIO unavailable — 0 physical heads");
        return false;
    }

    IOLockLock(gDcnLock);
    memset(gHeads, 0, sizeof(gHeads));
    gDmcubDegraded = false;

    uint32_t found = 0u;
    for (uint32_t pipe = 0u; pipe < GAPU_DCN_MAX_HEADS; ++pipe) {
        uint32_t otgCtrl = 0u;
        uint32_t hpdSt   = 0u;
        const bool otgOk = readReg(rec, gapu_dcn_otg_reg(pipe, GAPU_DCN_REG_OTG0_CONTROL), &otgCtrl);
        const bool hpdOk = readReg(rec, gapu_dcn_hpd_reg(pipe), &hpdSt);

        const bool otgActive = otgOk && ((otgCtrl & GAPU_DCN_OTG_CONTROL_MASTER_EN_MASK) != 0u);
        const bool hpdSense  = hpdOk && ((hpdSt & GAPU_DCN_HPD_SENSE_MASK) != 0u);
        if (!otgActive && !hpdSense) {
            continue;
        }

        // Read live GOP OTG timing registers when active.
        gapu_dcn_otg_regs_t otgRegs {};
        gapu_dcn_timing_t   gopTiming {};
        bool haveGopTiming = false;
        if (otgActive) {
            (void)readReg(rec, gapu_dcn_otg_reg(pipe, GAPU_DCN_REG_OTG0_H_TOTAL), &otgRegs.h_total_reg);
            (void)readReg(rec, gapu_dcn_otg_reg(pipe, GAPU_DCN_REG_OTG0_H_BLANK_START_END), &otgRegs.h_blank_start_end_reg);
            (void)readReg(rec, gapu_dcn_otg_reg(pipe, GAPU_DCN_REG_OTG0_H_SYNC_A), &otgRegs.h_sync_a_reg);
            (void)readReg(rec, gapu_dcn_otg_reg(pipe, GAPU_DCN_REG_OTG0_H_SYNC_A_CNTL), &otgRegs.h_sync_a_cntl_reg);
            (void)readReg(rec, gapu_dcn_otg_reg(pipe, GAPU_DCN_REG_OTG0_V_TOTAL), &otgRegs.v_total_reg);
            (void)readReg(rec, gapu_dcn_otg_reg(pipe, GAPU_DCN_REG_OTG0_V_BLANK_START_END), &otgRegs.v_blank_start_end_reg);
            (void)readReg(rec, gapu_dcn_otg_reg(pipe, GAPU_DCN_REG_OTG0_V_SYNC_A), &otgRegs.v_sync_a_reg);
            (void)readReg(rec, gapu_dcn_otg_reg(pipe, GAPU_DCN_REG_OTG0_V_SYNC_A_CNTL), &otgRegs.v_sync_a_cntl_reg);
            haveGopTiming = gapu_dcn_decode_otg_timing(&otgRegs, &gopTiming);
        }

        // Read real EDID over DP AUX or DDC I2C.
        uint8_t rawEdid[256] {};
        uint32_t edidBlocks = 0u;
        bool viaAux = false;
        bool haveEdid = readEdidRaw(rec, pipe, rawEdid, &edidBlocks, &viaAux);

        // If neither OTG is active nor EDID can be read over AUX/DDC, skip disconnected HPD ghost.
        if (!otgActive && !haveEdid) {
            continue;
        }

        DcnHeadRuntime &rt = gHeads[found];
        rt.active    = true;
        rt.otgIndex  = pipe;
        rt.hubpIndex = pipe;
        rt.auxIndex  = pipe;
        rt.hpdIndex  = pipe;
        rt.rec       = &rec;

        bool parsed = false;
        if (haveEdid) {
            parsed = gapu_dcn_parse_edid(rawEdid, edidBlocks * 128u, &rt.edidInfo);
        }
        if (!parsed && haveGopTiming) {
            parsed = gapu_dcn_build_fallback_ladder(&gopTiming, &rt.edidInfo);
            gapu_edid_build_vfb(rawEdid, static_cast<uint8_t>(found));
            edidBlocks = 1u;
        }
        if (!parsed || rt.edidInfo.mode_count == 0u) {
            memset(&rt, 0, sizeof(rt));
            continue;
        }

        const gapu_dcn_mode_entry_t &native = rt.edidInfo.modes[0];
        rt.otgTiming = haveGopTiming ? gopTiming : native.timing;

        // Detect eDP panel via active PWRSEQ backlight PWM or DP AUX eDP DPCD capability.
        uint32_t blCntl = 0u, blPeriod = 0u;
        bool blActive = readReg(rec, gapu_dcn_bl_reg(pipe, GAPU_DCN_REG_BL0_PWM_CNTL), &blCntl) &&
                        ((blCntl & GAPU_DCN_BL_PWM_EN_MASK) != 0u);
        (void)readReg(rec, gapu_dcn_bl_reg(pipe, GAPU_DCN_REG_BL0_PWM_PERIOD_CNTL), &blPeriod);
        rt.isEdp = (pipe == 0u) && blActive;

        // Read current HUBP primary scanout address.
        uint32_t surfLo = 0u, surfHi = 0u;
        (void)readReg(rec, gapu_dcn_hubp_reg(pipe, GAPU_DCN_REG_HUBP0_PRIMARY_SURF_ADDR), &surfLo);
        (void)readReg(rec, gapu_dcn_hubp_reg(pipe, GAPU_DCN_REG_HUBP0_PRIMARY_SURF_ADDR_HI), &surfHi);
        uint64_t liveMc = (static_cast<uint64_t>(surfHi) << 32) | static_cast<uint64_t>(surfLo);

        GapuDisplayHead &h = outHeads[found];
        memset(&h, 0, sizeof(h));
        h.headIndex           = found;
        h.active              = true;
        h.online              = true;
        h.virtualHead         = false;
        h.currentModeId       = native.mode_id;
        h.currentDepth        = 0;
        h.width               = native.timing.h_active;
        h.height              = native.timing.v_active;
        h.refreshHz           = native.timing.refresh_hz;
        h.nativeWidth         = native.timing.h_active;
        h.nativeHeight        = native.timing.v_active;
        h.nativeRefreshHz     = native.timing.refresh_hz;
        h.pixelClockKhz       = native.timing.pixel_clock_khz;
        h.imageWidthMm        = rt.edidInfo.image_width_mm ? rt.edidInfo.image_width_mm : 600u;
        h.imageHeightMm       = rt.edidInfo.image_height_mm ? rt.edidInfo.image_height_mm : 340u;
        h.otgIndex            = static_cast<uint8_t>(pipe);
        h.hubpIndex           = static_cast<uint8_t>(pipe);
        h.auxIndex            = static_cast<uint8_t>(pipe);
        h.bpc                 = rt.edidInfo.bpc ? rt.edidInfo.bpc : 8u;
        h.maxFrlRate          = rt.edidInfo.max_frl_rate;
        h.isEdp               = rt.isEdp;
        h.audioCapable        = (rt.edidInfo.sad_count > 0u);
        h.linkRateCode        = GAPU_DP_RATE_HBR2;
        h.laneCount           = 4u;
        if (rt.isEdp) {
            h.portType = kGapuPortEDP;
        } else if (rt.edidInfo.is_hdmi && !viaAux) {
            h.portType = kGapuPortHDMI;
        } else {
            h.portType = kGapuPortDP;
        }
        h.backlightLevel      = blActive ? gapu_dcn_decode_pwm_level(blPeriod, blCntl)
                                         : GAPU_DCN_PWM_LEVEL_MAX;
        h.activeScanoutMcAddr = liveMc;
        h.edidBlockCount      = edidBlocks;
        memcpy(h.edid, rawEdid, GAPU_EDID_BLOCK_SIZE);
        if (edidBlocks >= 2u) {
            memcpy(h.edidExt, rawEdid + GAPU_EDID_BLOCK_SIZE, GAPU_EDID_BLOCK_SIZE);
        }

        // If opt-in gapudcnadv=1 is active, program initial HDAU ELD if audio SADs exist.
        if (GapuDcn31Adv::isEnabled() && h.audioCapable) {
            (void)GapuDcn31Adv::programHdauEld(rec, found, h, rt.edidInfo);
        }

        SYSLOG("gapu", "[dcn31] head%u: pipe=%u otg=%d hpd=%d edid=%uB native=%ux%u@%uHz modes=%u port=%u edp=%d",
               found, pipe, otgActive ? 1 : 0, hpdSense ? 1 : 0, edidBlocks * 128u,
               h.nativeWidth, h.nativeHeight, h.nativeRefreshHz, rt.edidInfo.mode_count,
               h.portType, h.isEdp ? 1 : 0);
        found++;
    }

    IOLockUnlock(gDcnLock);
    *outCount = found;
    return found > 0u;
}

const gapu_dcn_edid_info_t *getHeadEdidInfo(uint32_t headIdx) {
    if (headIdx >= GAPU_DCN_MAX_HEADS || !gHeads[headIdx].active) {
        return nullptr;
    }
    return &gHeads[headIdx].edidInfo;
}

const gapu_dcn_mode_entry_t *findModeById(uint32_t headIdx, uint32_t modeId) {
    const gapu_dcn_edid_info_t *info = getHeadEdidInfo(headIdx);
    if (!info) {
        return nullptr;
    }
    for (uint32_t i = 0u; i < info->mode_count; ++i) {
        if (info->modes[i].mode_id == modeId) {
            return &info->modes[i];
        }
    }
    return nullptr;
}

uint64_t resolvePrimaryScanoutMcAddr(GapuDeviceRecord      &rec,
                                     const GapuDisplayHead &head) {
    const uint32_t alignedRow = ((head.width * 4u) + (GAPU_DCN_SURFACE_ALIGN_BYTES - 1u)) &
                                ~(GAPU_DCN_SURFACE_ALIGN_BYTES - 1u);
    const uint64_t surfBytes = (alignedRow > 0u && head.height > 0u)
        ? (static_cast<uint64_t>(alignedRow) * static_cast<uint64_t>(head.height))
        : static_cast<uint64_t>(GAPU_DCN_SURFACE_ALIGN_BYTES);

    if (head.activeScanoutMcAddr != 0ULL &&
        validateLowerUma(rec, head.activeScanoutMcAddr, surfBytes)) {
        return head.activeScanoutMcAddr;
    }

    const uint64_t umaBase = readUmaBase(rec);
    if (umaBase <= UINT64_MAX - head.fbOffset) {
        return umaBase + head.fbOffset;
    }
    return head.fbOffset;
}

IOReturn commitSurfaceFlip(GapuDeviceRecord &rec,
                           uint32_t          headIdx,
                           uint64_t          mcAddr,
                           uint32_t          width,
                           uint32_t          height,
                           uint32_t          bytesPerRow) {
    if (headIdx >= GAPU_DCN_MAX_HEADS || !gHeads[headIdx].active) {
        return kIOReturnBadArgument;
    }
    gapu_dcn_hubp_surface_t surf {};
    if (!gapu_dcn_calc_hubp_surface(mcAddr, width, height, 4u,
                                    GAPU_DCN_SURF_FMT_ARGB8888,
                                    GAPU_DCN_TILE_LINEAR,
                                    bytesPerRow, &surf)) {
        return kIOReturnBadArgument;
    }

    // Strict S9 lower-UMA check: reject any upper Mechanism B virtual MC address!
    if (!validateLowerUma(rec, mcAddr, surf.surface_bytes)) {
        SYSLOG("gapu", "[dcn31] head%u REJECTED upper/non-UMA flip mc=0x%llx size=0x%llx",
               headIdx,
               static_cast<unsigned long long>(mcAddr),
               static_cast<unsigned long long>(surf.surface_bytes));
        return kIOReturnNotPermitted;
    }

    ensureLocks();
    if (!gDcnLock || !gVblSpinLock) {
        return kIOReturnNotReady;
    }

    IOLockLock(gDcnLock);
    DcnHeadRuntime &rt = gHeads[headIdx];
    const uint32_t rFlip = gapu_dcn_hubp_reg(rt.hubpIndex, GAPU_DCN_REG_HUBP0_FLIP_CONTROL);
    uint32_t flipCtrl = 0u;
    (void)readReg(rec, rFlip, &flipCtrl);

    if ((flipCtrl & GAPU_DCN_HUBP_FLIP_PENDING_MASK) != 0u) {
        // Defer surface update until VBL clears SURFACE_FLIP_PENDING to prevent tearing/stalls.
        IOSimpleLockLock(gVblSpinLock);
        rt.pendingFlip    = surf;
        rt.hasPendingFlip = true;
        IOSimpleLockUnlock(gVblSpinLock);
        IOLockUnlock(gDcnLock);
        return kIOReturnSuccess;
    }

    bool ok = programHubpSurfaceLocked(rec, rt.hubpIndex, surf);
    IOLockUnlock(gDcnLock);
    return ok ? kIOReturnSuccess : kIOReturnIOError;
}

IOReturn setDisplayMode(GapuDeviceRecord            &rec,
                        uint32_t                     headIdx,
                        GapuDisplayHead             &head,
                        const gapu_dcn_mode_entry_t &mode) {
    if (headIdx >= GAPU_DCN_MAX_HEADS || !gHeads[headIdx].active) {
        return kIOReturnBadArgument;
    }
    ensureLocks();
    if (!gDcnLock) {
        return kIOReturnNotReady;
    }

    IOLockLock(gDcnLock);
    DcnHeadRuntime &rt = gHeads[headIdx];
    const uint32_t otg  = rt.otgIndex;
    const uint32_t hubp = rt.hubpIndex;
    const uint32_t rLock = gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_MASTER_UPDATE_LOCK);

    const bool useDppScaling = gapu_dcn_can_use_dpp_scaling(
        mode.timing.h_active, mode.timing.v_active, mode.timing.refresh_hz,
        rt.otgTiming.h_active, rt.otgTiming.v_active, rt.otgTiming.refresh_hz);

    const uint32_t alignedRow = ((mode.timing.h_active * 4u) + (GAPU_DCN_SURFACE_ALIGN_BYTES - 1u)) &
                                ~(GAPU_DCN_SURFACE_ALIGN_BYTES - 1u);
    const uint32_t pitchReg   = ((alignedRow / 4u) - 1u) & 0x3FFFu;

    if (useDppScaling) {
        gapu_dcn_dpp_scaler_t scl {};
        if (!gapu_dcn_calc_dpp_scaler(mode.timing.h_active, mode.timing.v_active,
                                      rt.otgTiming.h_active, rt.otgTiming.v_active,
                                      true, &scl)) {
            IOLockUnlock(gDcnLock);
            return kIOReturnUnsupportedMode;
        }
        (void)writeReg(rec, rLock, GAPU_DCN_OTG_MASTER_UPDATE_LOCK_MASK);
        (void)writeReg(rec, gapu_dcn_hubp_reg(hubp, GAPU_DCN_REG_HUBP0_SURFACE_PITCH), pitchReg);
        (void)writeReg(rec, gapu_dcn_hubp_reg(hubp, GAPU_DCN_REG_HUBP0_PRI_VIEWPORT_START), 0u);
        (void)writeReg(rec, gapu_dcn_hubp_reg(hubp, GAPU_DCN_REG_HUBP0_PRI_VIEWPORT_DIM),
                       (mode.timing.h_active & 0x3FFFu) | ((mode.timing.v_active & 0x3FFFu) << 16));
        (void)programDppScalerLocked(rec, hubp, scl);
        (void)writeReg(rec, rLock, 0u);
        SYSLOG("gapu", "[dcn31] head%u mode %ux%u@%uHz via HUBP/DPP scaling on %ux%u@%uHz OTG",
               headIdx, mode.timing.h_active, mode.timing.v_active, mode.timing.refresh_hz,
               rt.otgTiming.h_active, rt.otgTiming.v_active, rt.otgTiming.refresh_hz);
    } else {
        // Full CRTC re-timing: validate GOP DMCUB Inbox1 readiness BEFORE disabling OTG!
        gapu_dcn_otg_regs_t otgRegs {};
        gapu_dcn_dpp_scaler_t bypassScl {};
        if (!gapu_dcn_calc_otg_timing(&mode.timing, &otgRegs) ||
            !gapu_dcn_calc_dpp_scaler(mode.timing.h_active, mode.timing.v_active,
                                      mode.timing.h_active, mode.timing.v_active,
                                      false, &bypassScl)) {
            IOLockUnlock(gDcnLock);
            return kIOReturnUnsupportedMode;
        }

        const uint8_t bpcVal        = (head.bpc == 10u || head.bpc == 12u) ? head.bpc : 8u;
        const uint8_t encModeLegacy = head.isEdp ? 2u : (head.portType == kGapuPortHDMI ? 1u : 0u);
        const uint8_t atomEncMode   = (head.portType == kGapuPortHDMI)
            ? GAPU_ATOM_ENCODER_MODE_HDMI
            : GAPU_ATOM_ENCODER_MODE_DP;

        gapu_dmcub_cmd_t pclkCmd {};
        const bool pclkCmdBuilt = gapu_dcn_build_dmcub_pclk_cmd(
            static_cast<uint8_t>(otg),
            static_cast<uint8_t>(otg),
            static_cast<uint8_t>(otg),
            atomEncMode,
            mode.timing.pixel_clock_khz,
            bpcVal,
            0u,
            &pclkCmd);

        uint64_t umaBase = 0ULL;
        gapu_dmcub_inbox1_info_t inboxInfo {};
        const bool inboxReady = !gDmcubDegraded && pclkCmdBuilt &&
                                probeDmcubInbox1(rec, &umaBase, &inboxInfo);

        if (!inboxReady) {
            // CRITICAL PRE-OTG FALLBACK: GOP DMCUB Inbox1 is inactive, degraded, or unmapped.
            // Do NOT disable/blank live OTG; publish scratch metadata and fall back to HUBP/DPP scaling.
            writeDmcubScratchMetadata(rec, otg, mode.timing, bpcVal, encModeLegacy);

            gapu_dcn_dpp_scaler_t fbScl {};
            if (!gapu_dcn_calc_dpp_scaler(mode.timing.h_active, mode.timing.v_active,
                                          rt.otgTiming.h_active, rt.otgTiming.v_active,
                                          true, &fbScl)) {
                IOLockUnlock(gDcnLock);
                return kIOReturnUnsupportedMode;
            }
            (void)writeReg(rec, rLock, GAPU_DCN_OTG_MASTER_UPDATE_LOCK_MASK);
            (void)writeReg(rec, gapu_dcn_hubp_reg(hubp, GAPU_DCN_REG_HUBP0_SURFACE_PITCH), pitchReg);
            (void)writeReg(rec, gapu_dcn_hubp_reg(hubp, GAPU_DCN_REG_HUBP0_PRI_VIEWPORT_START), 0u);
            (void)writeReg(rec, gapu_dcn_hubp_reg(hubp, GAPU_DCN_REG_HUBP0_PRI_VIEWPORT_DIM),
                           (mode.timing.h_active & 0x3FFFu) | ((mode.timing.v_active & 0x3FFFu) << 16));
            (void)programDppScalerLocked(rec, hubp, fbScl);
            (void)writeReg(rec, rLock, 0u);
            SYSLOG("gapu", "[dcn31] head%u DMCUB Inbox1 %s — kept live %ux%u@%uHz OTG and fell back to HUBP/DPP scaling",
                   headIdx, gDmcubDegraded ? "degraded" : "inactive",
                   rt.otgTiming.h_active, rt.otgTiming.v_active, rt.otgTiming.refresh_hz);
        } else {
            const uint32_t rCtrl = gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_CONTROL);
            uint32_t ctrl = 0u;
            (void)readReg(rec, rCtrl, &ctrl);

            (void)writeReg(rec, rLock, GAPU_DCN_OTG_MASTER_UPDATE_LOCK_MASK);
            // Cleanly disable OTG only after GOP DMCUB Inbox1 readiness is verified.
            (void)writeReg(rec, rCtrl, ctrl & ~GAPU_DCN_OTG_CONTROL_MASTER_EN_MASK);
            for (uint32_t iter = 0u; iter < kOtgDisablePollIters; ++iter) {
                uint32_t cur = 0u;
                if (!readReg(rec, rCtrl, &cur) ||
                    (cur & GAPU_DCN_OTG_CONTROL_CUR_MASTER_EN_MASK) == 0u) {
                    break;
                }
                IODelay(50);
            }

            const bool dmubOk = submitDmcubInbox1Cmd(rec, umaBase, inboxInfo, pclkCmd);
            writeDmcubScratchMetadata(rec, otg, mode.timing, bpcVal, encModeLegacy);

            if (!dmubOk) {
                // SAFE BLACK-SCREEN PROTECTION: GOP DMCUB did not consume the pixel-clock packet.
                // Do NOT overwrite OTG timing registers without a matching clock; restore live OTG
                // with HUBP/DPP scaling and latch degraded mode so future modesets never blank.
                gDmcubDegraded = true;
                gapu_dcn_dpp_scaler_t fbScl {};
                if (gapu_dcn_calc_dpp_scaler(mode.timing.h_active, mode.timing.v_active,
                                             rt.otgTiming.h_active, rt.otgTiming.v_active,
                                             true, &fbScl)) {
                    (void)writeReg(rec, gapu_dcn_hubp_reg(hubp, GAPU_DCN_REG_HUBP0_SURFACE_PITCH), pitchReg);
                    (void)writeReg(rec, gapu_dcn_hubp_reg(hubp, GAPU_DCN_REG_HUBP0_PRI_VIEWPORT_START), 0u);
                    (void)writeReg(rec, gapu_dcn_hubp_reg(hubp, GAPU_DCN_REG_HUBP0_PRI_VIEWPORT_DIM),
                                   (mode.timing.h_active & 0x3FFFu) | ((mode.timing.v_active & 0x3FFFu) << 16));
                    (void)programDppScalerLocked(rec, hubp, fbScl);
                }
                (void)writeReg(rec, rCtrl, ctrl | GAPU_DCN_OTG_CONTROL_MASTER_EN_MASK);
                (void)writeReg(rec, rLock, 0u);
                SYSLOG("gapu", "[dcn31] head%u DMCUB Inbox1 timed out — preserved %ux%u@%uHz OTG and fell back to HUBP/DPP scaling",
                       headIdx, rt.otgTiming.h_active, rt.otgTiming.v_active, rt.otgTiming.refresh_hz);
            } else {
                (void)writeReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_H_TOTAL), otgRegs.h_total_reg);
                (void)writeReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_H_BLANK_START_END), otgRegs.h_blank_start_end_reg);
                (void)writeReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_H_SYNC_A), otgRegs.h_sync_a_reg);
                (void)writeReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_H_SYNC_A_CNTL), otgRegs.h_sync_a_cntl_reg);
                (void)writeReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_V_TOTAL), otgRegs.v_total_reg);
                (void)writeReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_V_BLANK_START_END), otgRegs.v_blank_start_end_reg);
                (void)writeReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_V_SYNC_A), otgRegs.v_sync_a_reg);
                (void)writeReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_V_SYNC_A_CNTL), otgRegs.v_sync_a_cntl_reg);
                (void)writeReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_V_INT0_POSITION), otgRegs.v_int0_pos_reg);

                (void)writeReg(rec, gapu_dcn_hubp_reg(hubp, GAPU_DCN_REG_HUBP0_SURFACE_PITCH), pitchReg);
                (void)writeReg(rec, gapu_dcn_hubp_reg(hubp, GAPU_DCN_REG_HUBP0_PRI_VIEWPORT_START), 0u);
                (void)writeReg(rec, gapu_dcn_hubp_reg(hubp, GAPU_DCN_REG_HUBP0_PRI_VIEWPORT_DIM),
                               (mode.timing.h_active & 0x3FFFu) | ((mode.timing.v_active & 0x3FFFu) << 16));
                (void)programDppScalerLocked(rec, hubp, bypassScl);

                // Re-enable OTG and release master update lock.
                (void)writeReg(rec, rCtrl, ctrl | GAPU_DCN_OTG_CONTROL_MASTER_EN_MASK);
                (void)writeReg(rec, rLock, 0u);
                rt.otgTiming = mode.timing;

                SYSLOG("gapu", "[dcn31] head%u full CRTC modeset %ux%u@%uHz pclk=%ukHz dmub_inbox1=1(cw=%u mc=0x%llx)",
                       headIdx, mode.timing.h_active, mode.timing.v_active,
                       mode.timing.refresh_hz, mode.timing.pixel_clock_khz,
                       inboxInfo.cw_index,
                       static_cast<unsigned long long>(inboxInfo.inbox1_mc_base));
            }
        }
    }

    head.currentModeId = mode.mode_id;
    head.width         = mode.timing.h_active;
    head.height        = mode.timing.v_active;
    head.refreshHz     = mode.timing.refresh_hz;
    head.pixelClockKhz = mode.timing.pixel_clock_khz;

    if (GapuDcn31Adv::isEnabled()) {
        GapuDcn31Adv::applyForMode(rec, headIdx, head, rt.edidInfo, mode);
    }

    IOLockUnlock(gDcnLock);
    return kIOReturnSuccess;
}

IOReturn setGammaTable(GapuDeviceRecord &rec,
                       uint32_t          headIdx,
                       uint32_t          channelCount,
                       uint32_t          dataCount,
                       uint32_t          dataWidth,
                       const void       *data) {
    if (headIdx >= GAPU_DCN_MAX_HEADS || !gHeads[headIdx].active) {
        return kIOReturnBadArgument;
    }
    ensureLocks();
    if (!gDcnLock) {
        return kIOReturnNotReady;
    }

    IOLockLock(gDcnLock);
    if (!gapu_dcn_encode_gamma_lut(channelCount, dataCount, dataWidth, data, &gGammaScratch)) {
        IOLockUnlock(gDcnLock);
        return kIOReturnBadArgument;
    }

    DcnHeadRuntime &rt = gHeads[headIdx];
    const uint32_t dpp   = rt.hubpIndex;
    const uint32_t rCtrl = gapu_dcn_dpp_reg(dpp, GAPU_DCN_REG_CM0_GAMCOR_CONTROL);
    const uint32_t rIdx  = gapu_dcn_dpp_reg(dpp, GAPU_DCN_REG_CM0_GAMCOR_LUT_INDEX);
    const uint32_t rData = gapu_dcn_dpp_reg(dpp, GAPU_DCN_REG_CM0_GAMCOR_LUT_DATA);
    const uint32_t rLCtl = gapu_dcn_dpp_reg(dpp, GAPU_DCN_REG_CM0_GAMCOR_LUT_CONTROL);

    // Double-buffered bank swap (RAM A = 0, RAM B = 1) to avoid flicker.
    const uint8_t nextBank = static_cast<uint8_t>(rt.gammaBank ^ 1u);
    const uint32_t hostSel = (static_cast<uint32_t>(nextBank) << 6);

    // Write R (mask 0x4), G (mask 0x2), B (mask 0x1) into CM_GAMCOR_LUT_DATA.
    const uint32_t masks[3] = { 0x4u, 0x2u, 0x1u };
    const uint32_t *chans[3] = { gGammaScratch.hw_r, gGammaScratch.hw_g, gGammaScratch.hw_b };
    for (uint32_t c = 0u; c < 3u; ++c) {
        (void)writeReg(rec, rLCtl, hostSel | masks[c]);
        (void)writeReg(rec, rIdx, 0u);
        for (uint32_t i = 0u; i < GAPU_DCN_GAMMA_ENTRIES; ++i) {
            (void)writeReg(rec, rData, chans[c][i] & 0x3FFFFu);
        }
    }

    // Mode=2 (programmable RAM LUT), select=nextBank (bit 2).
    (void)writeReg(rec, rCtrl, 2u | (static_cast<uint32_t>(nextBank) << 2));
    rt.gammaBank = nextBank;

    IOLockUnlock(gDcnLock);
    return kIOReturnSuccess;
}

bool getBacklightLevel(GapuDeviceRecord &rec, uint32_t headIdx, uint32_t *outLevel) {
    if (!outLevel || headIdx >= GAPU_DCN_MAX_HEADS || !gHeads[headIdx].active) {
        return false;
    }
    const uint32_t pipe = gHeads[headIdx].otgIndex;
    uint32_t period = 0u, cntl = 0u;
    if (!readReg(rec, gapu_dcn_bl_reg(pipe, GAPU_DCN_REG_BL0_PWM_PERIOD_CNTL), &period) ||
        !readReg(rec, gapu_dcn_bl_reg(pipe, GAPU_DCN_REG_BL0_PWM_CNTL), &cntl)) {
        return false;
    }
    *outLevel = gapu_dcn_decode_pwm_level(period, cntl);
    return true;
}

IOReturn setBacklightLevel(GapuDeviceRecord &rec, uint32_t headIdx, uint32_t level0to1024) {
    if (headIdx >= GAPU_DCN_MAX_HEADS || !gHeads[headIdx].active || !gHeads[headIdx].isEdp) {
        return kIOReturnUnsupported;
    }
    gapu_dcn_pwm_regs_t pwm {};
    if (!gapu_dcn_calc_pwm_backlight(level0to1024, kDefaultPwmFreqHz,
                                     GAPU_DCN_DEFAULT_REFCLK_HZ, &pwm)) {
        return kIOReturnBadArgument;
    }
    ensureLocks();
    if (!gDcnLock) {
        return kIOReturnNotReady;
    }

    IOLockLock(gDcnLock);
    const uint32_t pipe  = gHeads[headIdx].otgIndex;
    const uint32_t rLock = gapu_dcn_bl_reg(pipe, GAPU_DCN_REG_BL0_PWM_GRP1_REG_LOCK);
    (void)writeReg(rec, rLock, 1u);
    bool ok = writeReg(rec, gapu_dcn_bl_reg(pipe, GAPU_DCN_REG_BL0_PWM_PERIOD_CNTL), pwm.period_cntl_reg) &&
              writeReg(rec, gapu_dcn_bl_reg(pipe, GAPU_DCN_REG_BL0_PWM_CNTL), pwm.pwm_cntl_reg);
    (void)writeReg(rec, rLock, 0u);
    IOLockUnlock(gDcnLock);
    return ok ? kIOReturnSuccess : kIOReturnIOError;
}

bool enableHwVbl(GapuDeviceRecord &rec, uint32_t headIdx, bool enable) {
    if (headIdx >= GAPU_DCN_MAX_HEADS || !gHeads[headIdx].active) {
        return false;
    }
    if (checkKernelArgument("-gapunoih")) {
        return false;
    }

    auto regFn   = __atomic_load_n(&gVblRegFn, __ATOMIC_ACQUIRE);
    auto unregFn = __atomic_load_n(&gVblUnregFn, __ATOMIC_ACQUIRE);
    if (!regFn || !unregFn) {
        return false; // Track 1 IH 5.2 ICM not hooked — caller uses safe timer fallback.
    }

    ensureLocks();
    if (!gDcnLock) {
        return false;
    }

    IOLockLock(gDcnLock);
    DcnHeadRuntime &rt = gHeads[headIdx];
    const uint32_t otg = rt.otgIndex;
    const uint32_t rIntCtrl = gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_V_INT0_CONTROL);

    if (enable) {
        if (!rt.hwVblRegistered) {
            if (!regFn(otg, &vblAdapterCallback, nullptr)) {
                IOLockUnlock(gDcnLock);
                return false;
            }
            rt.hwVblRegistered = true;
        }
        uint32_t cur = 0u;
        (void)readReg(rec, rIntCtrl, &cur);
        (void)writeReg(rec, rIntCtrl, cur | GAPU_DCN_OTG_V_INT0_ENABLE_MASK | GAPU_DCN_OTG_V_INT0_CLEAR_MASK);
        rt.hwVblEnabled = true;
    } else {
        uint32_t cur = 0u;
        (void)readReg(rec, rIntCtrl, &cur);
        (void)writeReg(rec, rIntCtrl, (cur & ~GAPU_DCN_OTG_V_INT0_ENABLE_MASK) | GAPU_DCN_OTG_V_INT0_CLEAR_MASK);
        rt.hwVblEnabled = false;
        if (rt.hwVblRegistered) {
            unregFn(otg);
            rt.hwVblRegistered = false;
        }
    }
    const bool live = rt.hwVblEnabled;
    IOLockUnlock(gDcnLock);
    return live;
}

void onHwVblInterrupt(uint32_t headOrOtg) {
    if (headOrOtg >= GAPU_DCN_MAX_HEADS || !gVblSpinLock) {
        return;
    }

    FbVblSinkFn sink = nullptr;
    void       *ctx  = nullptr;
    GapuDeviceRecord *rec = nullptr;
    uint32_t matchedHead = headOrOtg;
    uint32_t otgIdx  = 0u;
    uint32_t hubpIdx = 0u;
    bool hasPending  = false;
    gapu_dcn_hubp_surface_t deferred {};

    IOSimpleLockLock(gVblSpinLock);
    DcnHeadRuntime *foundRt = nullptr;
    for (uint32_t i = 0u; i < GAPU_DCN_MAX_HEADS; ++i) {
        if (gHeads[i].active && gHeads[i].otgIndex == headOrOtg) {
            foundRt     = &gHeads[i];
            matchedHead = i;
            break;
        }
    }
    if (!foundRt && gHeads[headOrOtg].active) {
        foundRt     = &gHeads[headOrOtg];
        matchedHead = headOrOtg;
    }
    if (foundRt) {
        rec     = foundRt->rec;
        otgIdx  = foundRt->otgIndex;
        hubpIdx = foundRt->hubpIndex;
        sink    = foundRt->vblSink;
        ctx     = foundRt->vblSinkCtx;
        if (foundRt->hasPendingFlip) {
            deferred                = foundRt->pendingFlip;
            foundRt->hasPendingFlip = false;
            hasPending              = true;
        }
    }
    IOSimpleLockUnlock(gVblSpinLock);

    if (rec) {
        // Ack OTG vertical interrupt 0 status.
        const uint32_t rIntCtrl = gapu_dcn_otg_reg(otgIdx, GAPU_DCN_REG_OTG0_V_INT0_CONTROL);
        uint32_t cur = 0u;
        if (readReg(*rec, rIntCtrl, &cur)) {
            (void)writeReg(*rec, rIntCtrl, cur | GAPU_DCN_OTG_V_INT0_CLEAR_MASK);
        }
        // Drain deferred HUBP surface flip on VBL boundary without blocking IH 5.2 workloop.
        if (hasPending) {
            if (gDcnLock && IOLockTryLock(gDcnLock)) {
                (void)programHubpSurfaceLocked(*rec, hubpIdx, deferred);
                IOLockUnlock(gDcnLock);
            } else {
                // Re-arm deferred flip for next VBL if no newer flip superseded it.
                IOSimpleLockLock(gVblSpinLock);
                if (matchedHead < GAPU_DCN_MAX_HEADS &&
                    gHeads[matchedHead].active && !gHeads[matchedHead].hasPendingFlip) {
                    gHeads[matchedHead].pendingFlip    = deferred;
                    gHeads[matchedHead].hasPendingFlip = true;
                }
                IOSimpleLockUnlock(gVblSpinLock);
            }
        }
    }

    if (sink) {
        sink(matchedHead, ctx);
    }
}

bool enableHwHpd(GapuDeviceRecord &rec, uint32_t headIdx, bool enable) {
    // Strictly boot-probed physical heads only (never arm HPD when headCount == 0).
    if (headIdx >= GAPU_DCN_MAX_HEADS || !gHeads[headIdx].active) {
        return false;
    }
    if (checkKernelArgument("-gapunoih")) {
        return false;
    }

    auto regFn   = __atomic_load_n(&gHpdRegFn, __ATOMIC_ACQUIRE);
    auto unregFn = __atomic_load_n(&gHpdUnregFn, __ATOMIC_ACQUIRE);
    if (!regFn || !unregFn) {
        return false;
    }

    ensureLocks();
    if (!gDcnLock || !gVblSpinLock) {
        return false;
    }

    thread_call_t callToCancel = nullptr;
    IOLockLock(gDcnLock);
    DcnHeadRuntime &rt = gHeads[headIdx];
    if (!rt.active || rt.rec != &rec) {
        IOLockUnlock(gDcnLock);
        return false;
    }

    const uint32_t hpd = rt.hpdIndex;
    const uint32_t rStatus = gapu_dcn_hpd_reg(hpd);
    const uint32_t rCtrl   = gapu_dcn_hpd_ctrl_reg(hpd);

    if (enable) {
        if (!rt.hpdDebounceCall) {
            thread_call_t freshCall = thread_call_allocate(
                &hpdDebounceWork,
                reinterpret_cast<thread_call_param_t>(static_cast<uintptr_t>(headIdx)));
            if (!freshCall) {
                IOLockUnlock(gDcnLock);
                return false;
            }
            IOSimpleLockLock(gVblSpinLock);
            rt.hpdDebounceCall = freshCall;
            IOSimpleLockUnlock(gVblSpinLock);
        }

        uint32_t rawSt = 0u;
        gapu_dcn_hpd_status_t parsed {};
        bool initConn = true;
        if (readReg(rec, rStatus, &rawSt) && gapu_dcn_hpd_parse_status(rawSt, &parsed)) {
            initConn = parsed.connected;
        }

        IOSimpleLockLock(gVblSpinLock);
        gapu_dcn_hpd_debounce_init(&rt.hpdDebounce, initConn, GAPU_DCN_HPD_DEBOUNCE_MS_DEFAULT);
        IOSimpleLockUnlock(gVblSpinLock);

        if (!rt.hwHpdRegistered) {
            if (!regFn(hpd, &hpdAdapterCallback, nullptr)) {
                IOLockUnlock(gDcnLock);
                return false;
            }
            rt.hwHpdRegistered = true;
        }

        // Route this HPD pin's plug/unplug and RX IRQs to Host IH (0), not DMCUB (1).
        uint32_t dest = 0u;
        if (readReg(rec, GAPU_DCN_REG_HPD_INTERRUPT_DEST, &dest) && dest != 0xFFFFFFFFu) {
            const uint32_t pinMask = (1u << hpd) | (1u << (8u + hpd));
            if ((dest & pinMask) != 0u) {
                (void)writeReg(rec, GAPU_DCN_REG_HPD_INTERRUPT_DEST, dest & ~pinMask);
            }
        }

        // Ensure HPD pin circuitry is enabled and arm opposite edge polarity + IRQ enable.
        uint32_t pinCtrl = 0u;
        if (readReg(rec, gapu_dcn_hpd_pin_ctrl_reg(hpd), &pinCtrl) && pinCtrl != 0xFFFFFFFFu) {
            if ((pinCtrl & GAPU_DCN_HPD_CONTROL_EN_MASK) == 0u) {
                (void)writeReg(rec, gapu_dcn_hpd_pin_ctrl_reg(hpd), pinCtrl | GAPU_DCN_HPD_CONTROL_EN_MASK);
            }
        }
        uint32_t curCtrl = 0u;
        (void)readReg(rec, rCtrl, &curCtrl);
        uint32_t armedCtrl = gapu_dcn_hpd_ack_control_value(curCtrl, true, true, initConn) |
                             GAPU_DCN_HPD_INT_EN_MASK;
        if (!rt.edidInfo.is_hdmi) {
            armedCtrl |= GAPU_DCN_HPD_RX_INT_EN_MASK;
        }
        (void)writeReg(rec, rCtrl, armedCtrl);
        IOSimpleLockLock(gVblSpinLock);
        rt.hwHpdEnabled = true;
        IOSimpleLockUnlock(gVblSpinLock);

        SYSLOG("gapu", "[dcn31] head%u HW HPD armed (pin=%u initConn=%d)",
               headIdx, hpd, initConn ? 1 : 0);
    } else {
        uint32_t curCtrl = 0u;
        if (readReg(rec, rCtrl, &curCtrl) && curCtrl != 0xFFFFFFFFu) {
            uint32_t disCtrl = (curCtrl & ~(GAPU_DCN_HPD_INT_EN_MASK | GAPU_DCN_HPD_RX_INT_EN_MASK)) |
                               GAPU_DCN_HPD_INT_ACK_MASK | GAPU_DCN_HPD_RX_INT_ACK_MASK;
            (void)writeReg(rec, rCtrl, disCtrl);
        }
        IOSimpleLockLock(gVblSpinLock);
        rt.hwHpdEnabled = false;
        IOSimpleLockUnlock(gVblSpinLock);
        if (rt.hwHpdRegistered) {
            unregFn(hpd);
            rt.hwHpdRegistered = false;
        }
        callToCancel = rt.hpdDebounceCall;
    }

    const bool live = rt.hwHpdEnabled;
    IOLockUnlock(gDcnLock);

    if (callToCancel) {
        thread_call_cancel_wait(callToCancel);
    }
    return live;
}

void onHwHpdInterrupt(uint32_t hpdIdx, bool isRxPulse) {
    if (hpdIdx >= GAPU_DCN_HPD_MAX_PINS || !gVblSpinLock) {
        return;
    }

    GapuDeviceRecord *rec          = nullptr;
    thread_call_t     debounceCall = nullptr;
    uint32_t          matchedHead  = GAPU_DCN_MAX_HEADS;

    // Only service HPD for boot-probed active heads (0..headCount_-1).
    IOSimpleLockLock(gVblSpinLock);
    for (uint32_t i = 0u; i < GAPU_DCN_MAX_HEADS; ++i) {
        if (gHeads[i].active && gHeads[i].hwHpdEnabled && gHeads[i].hpdIndex == hpdIdx) {
            matchedHead  = i;
            rec          = gHeads[i].rec;
            debounceCall = gHeads[i].hpdDebounceCall;
            break;
        }
    }
    IOSimpleLockUnlock(gVblSpinLock);

    if (matchedHead >= GAPU_DCN_MAX_HEADS || !rec) {
        return;
    }

    // Read & immediately acknowledge HPDx_INT_STATUS and flip polarity to stop level storm.
    uint32_t rawStatus = 0u;
    gapu_dcn_hpd_status_t st {};
    if (!readReg(*rec, gapu_dcn_hpd_reg(hpdIdx), &rawStatus) ||
        !gapu_dcn_hpd_parse_status(rawStatus, &st)) {
        return;
    }

    uint32_t curCtrl = 0u;
    if (readReg(*rec, gapu_dcn_hpd_ctrl_reg(hpdIdx), &curCtrl) && curCtrl != 0xFFFFFFFFu) {
        uint32_t ackCtrl = gapu_dcn_hpd_ack_control_value(
            curCtrl,
            st.int_pending || !isRxPulse,
            st.rx_pending || isRxPulse,
            st.connected);
        (void)writeReg(*rec, gapu_dcn_hpd_ctrl_reg(hpdIdx), ackCtrl);
    }

    // Schedule non-blocking debounce callback on kernel thread_call (never AUX/DDC on IH thread).
    const uint64_t nowMs = getNowMs();
    uint32_t delayMs = 0u;
    IOSimpleLockLock(gVblSpinLock);
    if (gHeads[matchedHead].active && gHeads[matchedHead].hwHpdEnabled) {
        delayMs = gapu_dcn_hpd_debounce_on_irq(
            &gHeads[matchedHead].hpdDebounce,
            st.connected,
            isRxPulse || st.rx_pending,
            nowMs);
    }
    IOSimpleLockUnlock(gVblSpinLock);

    if (delayMs > 0u && debounceCall) {
        uint64_t deadline = 0ULL;
        clock_interval_to_deadline(delayMs, kMillisecondScale, &deadline);
        thread_call_enter_delayed(debounceCall, deadline);
    }
}

void saveDisplayState(GapuDeviceRecord &rec) {
    ensureLocks();
    if (!gDcnLock || !rec.ipDiscReady || rec.dmuSeg2Base == 0u) {
        return;
    }
    IOLockLock(gDcnLock);
    for (uint32_t i = 0u; i < GAPU_DCN_MAX_HEADS; ++i) {
        DcnHeadRuntime &rt = gHeads[i];
        if (!rt.active || rt.rec != &rec) {
            continue;
        }
        const uint32_t otg  = rt.otgIndex;
        const uint32_t hubp = rt.hubpIndex;
        DcnSavedHeadRegs &s = rt.savedRegs;
        memset(&s, 0, sizeof(s));

        (void)readReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_CONTROL), &s.otgControl);
        (void)readReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_H_TOTAL), &s.otgHTotal);
        (void)readReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_H_BLANK_START_END), &s.otgHBlank);
        (void)readReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_H_SYNC_A), &s.otgHSync);
        (void)readReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_H_SYNC_A_CNTL), &s.otgHSyncCntl);
        (void)readReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_V_TOTAL), &s.otgVTotal);
        (void)readReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_V_BLANK_START_END), &s.otgVBlank);
        (void)readReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_V_SYNC_A), &s.otgVSync);
        (void)readReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_V_SYNC_A_CNTL), &s.otgVSyncCntl);
        (void)readReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_V_INT0_POSITION), &s.otgVInt0Pos);
        (void)readReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_V_INT0_CONTROL), &s.otgVInt0Ctrl);

        (void)readReg(rec, gapu_dcn_hubp_reg(hubp, GAPU_DCN_REG_HUBP0_SURFACE_CONFIG), &s.hubpSurfCfg);
        (void)readReg(rec, gapu_dcn_hubp_reg(hubp, GAPU_DCN_REG_HUBP0_TILING_CONFIG), &s.hubpTilingCfg);
        (void)readReg(rec, gapu_dcn_hubp_reg(hubp, GAPU_DCN_REG_HUBP0_PRI_VIEWPORT_START), &s.hubpVpStart);
        (void)readReg(rec, gapu_dcn_hubp_reg(hubp, GAPU_DCN_REG_HUBP0_PRI_VIEWPORT_DIM), &s.hubpVpDim);
        (void)readReg(rec, gapu_dcn_hubp_reg(hubp, GAPU_DCN_REG_HUBP0_SURFACE_PITCH), &s.hubpPitch);
        (void)readReg(rec, gapu_dcn_hubp_reg(hubp, GAPU_DCN_REG_HUBP0_PRIMARY_SURF_ADDR), &s.hubpAddrLo);
        (void)readReg(rec, gapu_dcn_hubp_reg(hubp, GAPU_DCN_REG_HUBP0_PRIMARY_SURF_ADDR_HI), &s.hubpAddrHi);

        (void)readReg(rec, gapu_dcn_bl_reg(otg, GAPU_DCN_REG_BL0_PWM_PERIOD_CNTL), &s.blPwmPeriod);
        (void)readReg(rec, gapu_dcn_bl_reg(otg, GAPU_DCN_REG_BL0_PWM_CNTL), &s.blPwmCntl);
        s.valid = true;

        // Display-only sleep: blank OTG master enable (never touches IH 5.2, GFX, or VCN).
        (void)writeReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_CONTROL),
                       s.otgControl & ~GAPU_DCN_OTG_CONTROL_MASTER_EN_MASK);
        if (rt.isEdp) {
            (void)writeReg(rec, gapu_dcn_bl_reg(otg, GAPU_DCN_REG_BL0_PWM_CNTL),
                           s.blPwmCntl & ~GAPU_DCN_BL_PWM_EN_MASK);
        }
    }
    IOLockUnlock(gDcnLock);
}

void restoreDisplayState(GapuDeviceRecord &rec) {
    ensureLocks();
    if (!gDcnLock || !rec.ipDiscReady || rec.dmuSeg2Base == 0u) {
        return;
    }
    IOLockLock(gDcnLock);
    for (uint32_t i = 0u; i < GAPU_DCN_MAX_HEADS; ++i) {
        DcnHeadRuntime &rt = gHeads[i];
        if (!rt.active || rt.rec != &rec || !rt.savedRegs.valid) {
            continue;
        }
        const uint32_t otg  = rt.otgIndex;
        const uint32_t hubp = rt.hubpIndex;
        const DcnSavedHeadRegs &s = rt.savedRegs;
        const uint32_t rLock = gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_MASTER_UPDATE_LOCK);

        (void)writeReg(rec, rLock, GAPU_DCN_OTG_MASTER_UPDATE_LOCK_MASK);
        (void)writeReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_H_TOTAL), s.otgHTotal);
        (void)writeReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_H_BLANK_START_END), s.otgHBlank);
        (void)writeReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_H_SYNC_A), s.otgHSync);
        (void)writeReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_H_SYNC_A_CNTL), s.otgHSyncCntl);
        (void)writeReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_V_TOTAL), s.otgVTotal);
        (void)writeReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_V_BLANK_START_END), s.otgVBlank);
        (void)writeReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_V_SYNC_A), s.otgVSync);
        (void)writeReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_V_SYNC_A_CNTL), s.otgVSyncCntl);
        (void)writeReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_V_INT0_POSITION), s.otgVInt0Pos);
        (void)writeReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_V_INT0_CONTROL), s.otgVInt0Ctrl);

        (void)writeReg(rec, gapu_dcn_hubp_reg(hubp, GAPU_DCN_REG_HUBP0_SURFACE_CONFIG), s.hubpSurfCfg);
        (void)writeReg(rec, gapu_dcn_hubp_reg(hubp, GAPU_DCN_REG_HUBP0_TILING_CONFIG), s.hubpTilingCfg);
        (void)writeReg(rec, gapu_dcn_hubp_reg(hubp, GAPU_DCN_REG_HUBP0_PRI_VIEWPORT_START), s.hubpVpStart);
        (void)writeReg(rec, gapu_dcn_hubp_reg(hubp, GAPU_DCN_REG_HUBP0_PRI_VIEWPORT_DIM), s.hubpVpDim);
        (void)writeReg(rec, gapu_dcn_hubp_reg(hubp, GAPU_DCN_REG_HUBP0_SURFACE_PITCH), s.hubpPitch);
        (void)writeReg(rec, gapu_dcn_hubp_reg(hubp, GAPU_DCN_REG_HUBP0_PRIMARY_SURF_ADDR_HI), s.hubpAddrHi);
        (void)writeReg(rec, gapu_dcn_hubp_reg(hubp, GAPU_DCN_REG_HUBP0_PRIMARY_SURF_ADDR), s.hubpAddrLo);

        (void)writeReg(rec, gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_CONTROL), s.otgControl);
        (void)writeReg(rec, rLock, 0u);

        if (rt.isEdp) {
            (void)writeReg(rec, gapu_dcn_bl_reg(otg, GAPU_DCN_REG_BL0_PWM_PERIOD_CNTL), s.blPwmPeriod);
            (void)writeReg(rec, gapu_dcn_bl_reg(otg, GAPU_DCN_REG_BL0_PWM_CNTL), s.blPwmCntl);
        }
    }
    IOLockUnlock(gDcnLock);
}

void shutdownForDevice(GapuDeviceRecord &rec) {
    ensureLocks();
    if (!gDcnLock || !gVblSpinLock) {
        return;
    }
    auto unregVblFn = __atomic_load_n(&gVblUnregFn, __ATOMIC_ACQUIRE);
    auto unregHpdFn = __atomic_load_n(&gHpdUnregFn, __ATOMIC_ACQUIRE);

    thread_call_t callsToFree[GAPU_DCN_MAX_HEADS] {};

    IOLockLock(gDcnLock);
    for (uint32_t i = 0u; i < GAPU_DCN_MAX_HEADS; ++i) {
        if (gHeads[i].rec != &rec) {
            continue;
        }
        if (gHeads[i].hwVblRegistered && unregVblFn) {
            unregVblFn(gHeads[i].otgIndex);
        }
        if (gHeads[i].hwHpdEnabled) {
            const uint32_t rCtrl = gapu_dcn_hpd_ctrl_reg(gHeads[i].hpdIndex);
            uint32_t curCtrl = 0u;
            if (readReg(rec, rCtrl, &curCtrl) && curCtrl != 0xFFFFFFFFu) {
                (void)writeReg(rec, rCtrl,
                               (curCtrl & ~(GAPU_DCN_HPD_INT_EN_MASK | GAPU_DCN_HPD_RX_INT_EN_MASK)) |
                               GAPU_DCN_HPD_INT_ACK_MASK | GAPU_DCN_HPD_RX_INT_ACK_MASK);
            }
        }
        if (gHeads[i].hwHpdRegistered && unregHpdFn) {
            unregHpdFn(gHeads[i].hpdIndex);
        }
        callsToFree[i] = gHeads[i].hpdDebounceCall;

        IOSimpleLockLock(gVblSpinLock);
        gHeads[i].active          = false;
        gHeads[i].hwVblRegistered = false;
        gHeads[i].hwVblEnabled    = false;
        gHeads[i].hwHpdRegistered = false;
        gHeads[i].hwHpdEnabled    = false;
        gHeads[i].hasPendingFlip  = false;
        gHeads[i].vblSink         = nullptr;
        gHeads[i].vblSinkCtx      = nullptr;
        gHeads[i].hpdSink         = nullptr;
        gHeads[i].hpdSinkCtx      = nullptr;
        gHeads[i].headPtr         = nullptr;
        gHeads[i].hpdDebounceCall = nullptr;
        gHeads[i].rec             = nullptr;
        IOSimpleLockUnlock(gVblSpinLock);
    }
    IOLockUnlock(gDcnLock);

    // Cancel and free deferred HPD debounce timers strictly outside gDcnLock.
    for (uint32_t i = 0u; i < GAPU_DCN_MAX_HEADS; ++i) {
        if (callsToFree[i]) {
            thread_call_cancel_wait(callsToFree[i]);
            thread_call_free(callsToFree[i]);
        }
    }
}

} // namespace GapuDcn31
