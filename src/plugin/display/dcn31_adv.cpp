// SPDX-License-Identifier: MIT
#include "display/dcn31_adv.hpp"
#include "display/dcn31.hpp"

#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <string.h>

namespace {

constexpr uint32_t kMaxFrlPollIters = 100u;

void writeAzaliaIndirect(GapuDeviceRecord &rec,
                         uint32_t          epIdx,
                         uint32_t          indirectIdx,
                         uint32_t          val) {
    const uint32_t rIdx  = gapu_dcn_az_reg(epIdx, GAPU_DCN_REG_AZ_EP0_INDEX);
    const uint32_t rData = gapu_dcn_az_reg(epIdx, GAPU_DCN_REG_AZ_EP0_DATA);
    (void)GapuDcn31::writeReg(rec, rIdx, indirectIdx & 0x3FFFu);
    (void)GapuDcn31::writeReg(rec, rData, val);
}

uint32_t dphyPatternSelCode(uint8_t tps) {
    switch (tps) {
    case GAPU_DP_TPS1: return 0u;
    case GAPU_DP_TPS2: return 1u;
    case GAPU_DP_TPS3: return 2u;
    case GAPU_DP_TPS4: return 4u;
    default:           return 0u;
    }
}

} // namespace

namespace GapuDcn31Adv {

bool isEnabled() {
    uint32_t adv = 0u;
    return PE_parse_boot_argn("gapudcnadv", &adv, sizeof(adv)) != 0 && adv != 0u;
}

bool configureDsc(GapuDeviceRecord            &rec,
                  uint32_t                     headIdx,
                  const GapuDisplayHead       &head,
                  const gapu_dcn_mode_entry_t &mode) {
    if (!isEnabled() || headIdx >= GAPU_DCN_MAX_HEADS ||
        mode.timing.h_active > 16384u || mode.timing.v_active > 16384u) {
        return false;
    }

    gapu_dsc_input_t in {};
    in.pic_width         = static_cast<uint16_t>(mode.timing.h_active);
    in.pic_height        = static_cast<uint16_t>(mode.timing.v_active);
    in.bpc               = (head.bpc == 10u || head.bpc == 12u) ? head.bpc : 8u;
    in.target_bpp_x16    = 128u; // 8.0 bpp visually lossless DSC 1.2a
    in.slice_count       = 0u;   // Auto-select 1/2/4/8 slices
    in.slice_height      = 0u;   // Auto-select slice height
    in.block_pred_enable = true;

    gapu_dsc_config_t cfg {};
    uint8_t pps[GAPU_DSC_PPS_SIZE] {};
    uint32_t ppsRegs[GAPU_DCN_DSC_PPS_REG_COUNT] {};
    if (!gapu_dsc_calc_params(&in, &cfg) ||
        !gapu_dsc_build_pps(&cfg, pps) ||
        !gapu_dsc_pack_dcn_pps_regs(pps, ppsRegs)) {
        return false;
    }

    const uint32_t dscIdx = head.otgIndex & 1u;
    // Enable DSC top clock and program all 23 DSCC_PPS_CONFIG registers.
    if (!GapuDcn31::writeReg(rec, gapu_dcn_dsc_reg(dscIdx, GAPU_DCN_REG_DSC_TOP0_CONTROL),
                             GAPU_DCN_DSC_TOP_CLOCK_EN_MASK)) {
        return false;
    }
    const uint32_t ppsBase = gapu_dcn_dsc_reg(dscIdx, GAPU_DCN_REG_DSCC0_PPS_CONFIG0);
    for (uint32_t i = 0u; i < GAPU_DCN_DSC_PPS_REG_COUNT; ++i) {
        if (!GapuDcn31::writeReg(rec, ppsBase + i, ppsRegs[i])) {
            return false;
        }
    }

    // For DP/eDP sinks, enable sink DSC decoding via DPCD 0x00160.
    if (head.portType == kGapuPortDP || head.portType == kGapuPortEDP) {
        uint8_t dscEn = 0x01u;
        (void)GapuDcn31::auxTransfer(rec, head.auxIndex, 0x08u, GAPU_DPCD_DSC_ENABLE,
                                     &dscEn, 1u, true);
    }

    SYSLOG("gapu", "[dcn31-adv] head%u DSC 1.2a armed (%ux%u slices=%u chunk=%uB bpc=%u)",
           headIdx, cfg.pic_width, cfg.pic_height, cfg.slice_count, cfg.chunk_size, cfg.bpc);
    return true;
}

bool configureHdmiFrl(GapuDeviceRecord            &rec,
                      uint32_t                     headIdx,
                      GapuDisplayHead             &head,
                      const gapu_dcn_edid_info_t  &edid,
                      const gapu_dcn_mode_entry_t &mode) {
    if (!isEnabled() || headIdx >= GAPU_DCN_MAX_HEADS || edid.max_frl_rate == 0u) {
        return false;
    }

    gapu_frl_mode_req_t req {};
    req.pixel_clock_khz   = mode.timing.pixel_clock_khz;
    req.bpc               = (head.bpc == 10u || head.bpc == 12u) ? head.bpc : 8u;
    req.max_sink_frl_rate = edid.max_frl_rate;
    req.max_ffe_levels    = 3u;
    req.dsc_allowed       = edid.dsc_1p2_supported;
    req.dsc_bpp_x16       = 128u;

    gapu_frl_config_t frlCfg {};
    if (!gapu_frl_select_config(&req, &frlCfg)) {
        return false;
    }

    gapu_scdc_write_t scdcWrites[GAPU_SCDC_MAX_WRITES] {};
    size_t writeCount = 0u;
    if (!gapu_frl_build_scdc_table(&frlCfg, scdcWrites, GAPU_SCDC_MAX_WRITES, &writeCount)) {
        return false;
    }

    // Execute HDMI 2.1 SCDC register programming over DC I2C (slave 0x54).
    for (size_t i = 0u; i < writeCount; ++i) {
        uint8_t val = scdcWrites[i].val;
        if (!GapuDcn31::ddcI2cTransfer(rec, head.auxIndex, GAPU_SCDC_I2C_ADDR,
                                       scdcWrites[i].reg, &val, 1u, true)) {
            SYSLOG("gapu", "[dcn31-adv] head%u HDMI FRL SCDC write reg=0x%02x failed",
                   headIdx, scdcWrites[i].reg);
            return false;
        }
    }

    // Poll SCDC Status_Flags_0 (0x40) bit 6 (FLT_ready) with strict bound.
    bool fltReady = false;
    for (uint32_t iter = 0u; iter < kMaxFrlPollIters; ++iter) {
        uint8_t st0 = 0u;
        if (GapuDcn31::ddcI2cTransfer(rec, head.auxIndex, GAPU_SCDC_I2C_ADDR,
                                      GAPU_SCDC_STATUS_FLAGS_0, &st0, 1u, false) &&
            (st0 & 0x40u) != 0u) {
            fltReady = true;
            break;
        }
        IODelay(200);
    }

    // Update DMCUB scratch with active FRL lane/rate descriptor for PHY/HPO coordination.
    (void)GapuDcn31::writeReg(rec, GAPU_DCN_REG_DMCUB_SCRATCH14,
                              (static_cast<uint32_t>(frlCfg.frl_rate) & 0x0Fu) |
                              ((static_cast<uint32_t>(frlCfg.lane_count) & 0x0Fu) << 4) |
                              (frlCfg.requires_dsc ? (1u << 8) : 0u));

    head.frlActive    = true;
    head.linkRateCode = frlCfg.frl_rate;
    head.laneCount    = frlCfg.lane_count;

    if (frlCfg.requires_dsc) {
        head.dscActive = configureDsc(rec, headIdx, head, mode);
    }

    SYSLOG("gapu", "[dcn31-adv] head%u HDMI 2.1 FRL rate=%u (%uGbps x %u lanes, fltReady=%d dsc=%d)",
           headIdx, frlCfg.frl_rate, frlCfg.lane_rate_gbps, frlCfg.lane_count,
           fltReady ? 1 : 0, head.dscActive ? 1 : 0);
    return true;
}

bool trainDp14Link(GapuDeviceRecord &rec,
                   uint32_t          headIdx,
                   GapuDisplayHead  &head) {
    if (!isEnabled() || headIdx >= GAPU_DCN_MAX_HEADS) {
        return false;
    }

    // Read DPCD receiver capabilities 0x0000..0x000E (15 bytes).
    uint8_t dpcdCaps[15] {};
    if (!GapuDcn31::auxTransfer(rec, head.auxIndex, 0x09u, GAPU_DPCD_DPCD_REV,
                                dpcdCaps, sizeof(dpcdCaps), false)) {
        return false;
    }

    uint8_t maxRate = dpcdCaps[1];
    if (maxRate != GAPU_DP_RATE_RBR && maxRate != GAPU_DP_RATE_HBR &&
        maxRate != GAPU_DP_RATE_HBR2 && maxRate != GAPU_DP_RATE_HBR3) {
        maxRate = GAPU_DP_RATE_HBR2;
    }
    uint8_t maxLanes = static_cast<uint8_t>(dpcdCaps[2] & 0x1Fu);
    if (maxLanes != 1u && maxLanes != 2u && maxLanes != 4u) {
        maxLanes = 4u;
    }
    const bool enhanced = (dpcdCaps[2] & 0x80u) != 0u;
    const bool tps3Sup  = (dpcdCaps[2] & 0x40u) != 0u;
    const bool tps4Sup  = (dpcdCaps[3] & 0x80u) != 0u;

    gapu_dp_lt_state_t st {};
    if (!gapu_dp_lt_init(&st, maxRate, maxLanes, tps3Sup, tps4Sup, enhanced)) {
        return false;
    }

    const uint32_t pipe    = head.otgIndex & 1u;
    const uint32_t rDphy   = gapu_dcn_dig_reg(pipe, GAPU_DCN_REG_DP0_DPHY_CNTL);
    const uint32_t rTpsSel = gapu_dcn_dig_reg(pipe, GAPU_DCN_REG_DP0_DPHY_TRAINING_PAT_SEL);
    const uint32_t rVidEn  = gapu_dcn_dig_reg(pipe, GAPU_DCN_REG_DP0_VID_STREAM_CNTL);

    uint8_t statusBuf[6] {};
    bool haveStatus = false;

    for (uint32_t step = 0u; step < 64u; ++step) {
        gapu_dp_lt_action_t act {};
        if (!gapu_dp_lt_step(&st, haveStatus ? statusBuf : nullptr, &act)) {
            break;
        }

        // Program DCN DP DPHY training pattern selector.
        if (act.write_tps) {
            if (act.training_pattern == GAPU_DP_TPS_DISABLE) {
                (void)GapuDcn31::writeReg(rec, rTpsSel, 0u);
                uint32_t dphy = 0u;
                if (GapuDcn31::readReg(rec, rDphy, &dphy)) {
                    (void)GapuDcn31::writeReg(rec, rDphy, dphy & ~1u);
                }
            } else {
                (void)GapuDcn31::writeReg(rec, rTpsSel, dphyPatternSelCode(act.training_pattern));
                uint32_t dphy = 0u;
                (void)GapuDcn31::readReg(rec, rDphy, &dphy);
                (void)GapuDcn31::writeReg(rec, rDphy, dphy | 1u);
            }
        }

        // Write DPCD 0x100..0x101 (link rate + lane count).
        if (act.write_link_cfg) {
            uint8_t cfg2[2] = { act.dpcd_100_106[0], act.dpcd_100_106[1] };
            if (!GapuDcn31::auxTransfer(rec, head.auxIndex, 0x08u, GAPU_DPCD_LINK_BW_SET,
                                        cfg2, 2u, true)) {
                return false;
            }
        }
        // Write DPCD 0x102 (training pattern set).
        if (act.write_tps) {
            uint8_t tpsByte = act.dpcd_100_106[2];
            if (!GapuDcn31::auxTransfer(rec, head.auxIndex, 0x08u, GAPU_DPCD_TRAINING_PATTERN_SET,
                                        &tpsByte, 1u, true)) {
                return false;
            }
        }
        // Write DPCD 0x103..0x106 (voltage swing / pre-emphasis).
        if (act.write_lanes) {
            uint8_t lane4[4] = {
                act.dpcd_100_106[3], act.dpcd_100_106[4],
                act.dpcd_100_106[5], act.dpcd_100_106[6],
            };
            if (!GapuDcn31::auxTransfer(rec, head.auxIndex, 0x08u, GAPU_DPCD_TRAINING_LANE0_SET,
                                        lane4, st.lane_count, true)) {
                return false;
            }
        }

        if (act.next_phase == GAPU_DP_LT_DONE) {
            // Re-enable DP video stream after training succeeds.
            uint32_t vid = 0u;
            (void)GapuDcn31::readReg(rec, rVidEn, &vid);
            (void)GapuDcn31::writeReg(rec, rVidEn, vid | 1u);
            head.linkRateCode = st.link_rate;
            head.laneCount    = st.lane_count;
            SYSLOG("gapu", "[dcn31-adv] head%u DP 1.4 link trained rate=0x%02x lanes=%u steps=%u",
                   headIdx, st.link_rate, st.lane_count, st.total_steps);
            return true;
        }
        if (act.next_phase == GAPU_DP_LT_FAILED) {
            break;
        }

        if (act.wait_us > 0u) {
            IODelay(act.wait_us);
        }

        // Read DPCD 0x202..0x207 (lane status, interlane align, adjust requests).
        if (!GapuDcn31::auxTransfer(rec, head.auxIndex, 0x09u, GAPU_DPCD_LANE0_1_STATUS,
                                    statusBuf, sizeof(statusBuf), false)) {
            break;
        }
        haveStatus = true;
    }

    SYSLOG("gapu", "[dcn31-adv] head%u DP 1.4 link training did not converge", headIdx);
    return false;
}

bool programHdauEld(GapuDeviceRecord           &rec,
                    uint32_t                    headIdx,
                    const GapuDisplayHead      &head,
                    const gapu_dcn_edid_info_t &edid) {
    if (!isEnabled() || headIdx >= GAPU_DCN_MAX_HEADS || !edid.valid) {
        return false;
    }

    uint8_t eld[GAPU_ELD_MAX_SIZE] {};
    size_t eldLen = 0u;
    const uint8_t connType = (head.portType == kGapuPortHDMI) ? GAPU_ELD_CONN_HDMI : GAPU_ELD_CONN_DP;
    const uint64_t portId  = (static_cast<uint64_t>(rec.realDeviceId) << 16) | headIdx;
    if (!gapu_hdau_build_eld_v2(&edid, portId, connType, eld, &eldLen)) {
        return false;
    }

    const uint32_t epIdx = head.otgIndex & 1u;

    // 1. Program speaker allocation into Azalia endpoint indirect register 0x0025.
    const uint32_t spk = edid.speaker_alloc ? edid.speaker_alloc : (edid.sad_count > 0u ? 0x01u : 0x00u);
    writeAzaliaIndirect(rec, epIdx, GAPU_DCN_AZ_IX_CHANNEL_SPEAKER, spk);

    // 2. Program CEA Short Audio Descriptors into AUDIO_DESCRIPTOR0..13 (0x0028..0x0035).
    const uint8_t maxDescs = edid.sad_count < 14u ? edid.sad_count : 14u;
    for (uint8_t i = 0u; i < maxDescs; ++i) {
        const uint32_t sadWord = static_cast<uint32_t>(edid.sads[i].raw[0]) |
                                 (static_cast<uint32_t>(edid.sads[i].raw[1]) << 8) |
                                 (static_cast<uint32_t>(edid.sads[i].raw[2]) << 16);
        writeAzaliaIndirect(rec, epIdx, GAPU_DCN_AZ_IX_AUDIO_DESC0 + i, sadWord);
    }

    // 3. Program ELD v2 header + payload dwords into SINK_INFO0..8 (0x003A..0x0042).
    const uint32_t maxSinkDwords = 9u;
    const uint32_t dwordsToWrite = static_cast<uint32_t>((eldLen / 4u) < maxSinkDwords
                                                             ? (eldLen / 4u)
                                                             : maxSinkDwords);
    for (uint32_t d = 0u; d < dwordsToWrite; ++d) {
        const uint32_t w = static_cast<uint32_t>(eld[d * 4u]) |
                           (static_cast<uint32_t>(eld[d * 4u + 1u]) << 8) |
                           (static_cast<uint32_t>(eld[d * 4u + 2u]) << 16) |
                           (static_cast<uint32_t>(eld[d * 4u + 3u]) << 24);
        writeAzaliaIndirect(rec, epIdx, GAPU_DCN_AZ_IX_SINK_INFO0 + d, w);
    }

    // 4. Signal Azalia codec endpoint audio-enabled & ELD-valid via HOT_PLUG_CONTROL (0x0054).
    writeAzaliaIndirect(rec, epIdx, GAPU_DCN_AZ_IX_HOT_PLUG_CTRL, 0x00000001u);

    SYSLOG("gapu", "[dcn31-adv] head%u HDAU/Azalia ELD v2 programmed (len=%zu sads=%u spk=0x%02x)",
           headIdx, eldLen, edid.sad_count, spk);
    return true;
}

void applyForMode(GapuDeviceRecord            &rec,
                  uint32_t                     headIdx,
                  GapuDisplayHead             &head,
                  const gapu_dcn_edid_info_t  &edid,
                  const gapu_dcn_mode_entry_t &mode) {
    if (!isEnabled()) {
        return;
    }

    head.dscActive = false;
    head.frlActive = false;

    if (head.portType == kGapuPortHDMI && edid.max_frl_rate > 0u &&
        mode.timing.pixel_clock_khz > 594000u) {
        (void)configureHdmiFrl(rec, headIdx, head, edid, mode);
    } else if (head.portType == kGapuPortDP || head.portType == kGapuPortEDP) {
        // Trigger DP 1.4 link training for high-bandwidth modes (> HBR2 17.28 Gbps) or cold link.
        const uint64_t reqMbps = (static_cast<uint64_t>(mode.timing.pixel_clock_khz) *
                                  static_cast<uint64_t>((head.bpc ? head.bpc : 8u) * 3u)) / 1000ULL;
        if (reqMbps > 17280ULL) {
            (void)trainDp14Link(rec, headIdx, head);
        }
        // Enable DSC 1.2a when uncompressed bandwidth exceeds DP 1.4 HBR3 4-lane (25.92 Gbps).
        if (reqMbps > 25920ULL) {
            head.dscActive = configureDsc(rec, headIdx, head, mode);
        }
    }

    if (edid.sad_count > 0u) {
        (void)programHdauEld(rec, headIdx, head, edid);
    }
}

} // namespace GapuDcn31Adv
