// SPDX-License-Identifier: MIT
#include "display/dcn31.hpp"
#include "display/dcn31_adv.hpp"

#include "gapu_edid.h"

#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <string.h>

namespace {

constexpr uint32_t kRegGcMcVmFbLocationBase = 0x16FCu; // GC BASE_IDX 0
constexpr uint32_t kAuxMaxPayload           = 16u;
constexpr uint32_t kAuxPollIters            = 2000u;
constexpr uint32_t kI2cPollIters            = 2000u;
constexpr uint32_t kOtgDisablePollIters     = 500u;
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
    bool                    isEdp;
    bool                    hwVblRegistered;
    bool                    hwVblEnabled;
    bool                    hasPendingFlip;
    uint8_t                 dmcubSeq;
    uint8_t                 gammaBank;
    GapuDeviceRecord       *rec;
    gapu_dcn_timing_t       otgTiming;
    gapu_dcn_edid_info_t    edidInfo;
    gapu_dcn_hubp_surface_t pendingFlip;
    GapuDcn31::FbVblSinkFn  vblSink;
    void                   *vblSinkCtx;
    DcnSavedHeadRegs        savedRegs;
};

IOLock                     *gDcnLock       = nullptr;
IOSimpleLock               *gVblSpinLock   = nullptr;
GapuDcn31::VblRegisterFn    gVblRegFn      = nullptr;
GapuDcn31::VblUnregisterFn  gVblUnregFn    = nullptr;
GapuDcn31::UmaValidatorFn   gUmaValidator  = nullptr;

DcnHeadRuntime              gHeads[GAPU_DCN_MAX_HEADS] {};
gapu_dcn_gamma_lut_t        gGammaScratch {};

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

void notifyDmcubClockAndTiming(GapuDeviceRecord            &rec,
                               uint32_t                     otgIdx,
                               const gapu_dcn_timing_t     &timing,
                               uint8_t                      bpc,
                               uint8_t                      encoderMode,
                               uint8_t                     &seqNum) {
    gapu_dmcub_cmd_t pclkCmd {};
    gapu_dmcub_cmd_t crtcCmd {};
    gapu_atombios_crtc_params_t atomParams {};
    if (!gapu_dcn_build_dmcub_pclk_cmd(static_cast<uint8_t>(otgIdx),
                                       timing.pixel_clock_khz, bpc, encoderMode,
                                       ++seqNum, &pclkCmd) ||
        !gapu_dcn_build_dmcub_crtc_cmd(static_cast<uint8_t>(otgIdx),
                                       &timing, ++seqNum, &crtcCmd) ||
        !gapu_dcn_build_atombios_crtc_params(static_cast<uint8_t>(otgIdx),
                                             &timing, bpc, encoderMode, &atomParams)) {
        return;
    }

    uint32_t cntl = 0u, cntl2 = 0u;
    if (!GapuDcn31::readReg(rec, GAPU_DCN_REG_DMCUB_CNTL, &cntl) ||
        !GapuDcn31::readReg(rec, GAPU_DCN_REG_DMCUB_CNTL2, &cntl2)) {
        return;
    }
    if ((cntl & GAPU_DCN_DMCUB_CNTL_ENABLE_MASK) == 0u ||
        (cntl2 & GAPU_DCN_DMCUB_CNTL2_SOFT_RESET_MASK) != 0u) {
        return;
    }

    // Publish AtomBIOS-compatible pixel-clock & CRTC metadata into DMCUB scratch mailbox
    // so running GOP DMCUB firmware tracks the updated pixel clock without touching unmapped ring RAM.
    uint32_t rptr = 0u, wptr = 0u;
    (void)GapuDcn31::readReg(rec, GAPU_DCN_REG_DMCUB_INBOX1_RPTR, &rptr);
    (void)GapuDcn31::readReg(rec, GAPU_DCN_REG_DMCUB_INBOX1_WPTR, &wptr);
    (void)GapuDcn31::writeReg(rec, GAPU_DCN_REG_DMCUB_SCRATCH0, atomParams.pixel_clock_10khz);
    (void)GapuDcn31::writeReg(rec, GAPU_DCN_REG_DMCUB_SCRATCH1,
                              (static_cast<uint32_t>(atomParams.h_total) << 16) |
                              static_cast<uint32_t>(atomParams.v_total));
    SYSLOG("gapu", "[dcn31] DMCUB/AtomBIOS pclk=%u0kHz otg=%u inbox(r=%u,w=%u) cmdSeq=%u",
           atomParams.pixel_clock_10khz, otgIdx, rptr, wptr, seqNum);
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

} // namespace

namespace GapuDcn31 {

void setVblRegistrar(VblRegisterFn regFn, VblUnregisterFn unregFn) {
    __atomic_store_n(&gVblRegFn, regFn, __ATOMIC_RELEASE);
    __atomic_store_n(&gVblUnregFn, unregFn, __ATOMIC_RELEASE);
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
        // Full CRTC re-timing: OTG timing registers + DMCUB/AtomBIOS pixel clock & CRTC programming.
        gapu_dcn_otg_regs_t otgRegs {};
        gapu_dcn_dpp_scaler_t bypassScl {};
        if (!gapu_dcn_calc_otg_timing(&mode.timing, &otgRegs) ||
            !gapu_dcn_calc_dpp_scaler(mode.timing.h_active, mode.timing.v_active,
                                      mode.timing.h_active, mode.timing.v_active,
                                      false, &bypassScl)) {
            IOLockUnlock(gDcnLock);
            return kIOReturnUnsupportedMode;
        }

        const uint32_t rCtrl = gapu_dcn_otg_reg(otg, GAPU_DCN_REG_OTG0_CONTROL);
        uint32_t ctrl = 0u;
        (void)readReg(rec, rCtrl, &ctrl);

        (void)writeReg(rec, rLock, GAPU_DCN_OTG_MASTER_UPDATE_LOCK_MASK);
        // Cleanly disable OTG before reprogramming CRTC timing.
        (void)writeReg(rec, rCtrl, ctrl & ~GAPU_DCN_OTG_CONTROL_MASTER_EN_MASK);
        for (uint32_t iter = 0u; iter < kOtgDisablePollIters; ++iter) {
            uint32_t cur = 0u;
            if (!readReg(rec, rCtrl, &cur) ||
                (cur & GAPU_DCN_OTG_CONTROL_CUR_MASTER_EN_MASK) == 0u) {
                break;
            }
            IODelay(50);
        }

        const uint8_t encMode = head.isEdp ? 2u : (head.portType == kGapuPortHDMI ? 1u : 0u);
        notifyDmcubClockAndTiming(rec, otg, mode.timing, head.bpc ? head.bpc : 8u,
                                  encMode, rt.dmcubSeq);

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

        SYSLOG("gapu", "[dcn31] head%u full CRTC modeset %ux%u@%uHz pclk=%ukHz",
               headIdx, mode.timing.h_active, mode.timing.v_active,
               mode.timing.refresh_hz, mode.timing.pixel_clock_khz);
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
    auto unregFn = __atomic_load_n(&gVblUnregFn, __ATOMIC_ACQUIRE);

    IOLockLock(gDcnLock);
    for (uint32_t i = 0u; i < GAPU_DCN_MAX_HEADS; ++i) {
        if (gHeads[i].rec != &rec) {
            continue;
        }
        if (gHeads[i].hwVblRegistered && unregFn) {
            unregFn(gHeads[i].otgIndex);
        }
        IOSimpleLockLock(gVblSpinLock);
        gHeads[i].active          = false;
        gHeads[i].hwVblRegistered = false;
        gHeads[i].hwVblEnabled    = false;
        gHeads[i].hasPendingFlip  = false;
        gHeads[i].vblSink         = nullptr;
        gHeads[i].vblSinkCtx      = nullptr;
        gHeads[i].rec             = nullptr;
        IOSimpleLockUnlock(gVblSpinLock);
    }
    IOLockUnlock(gDcnLock);
}

} // namespace GapuDcn31
