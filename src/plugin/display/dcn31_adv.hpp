// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_DISPLAY_DCN31_ADV_HPP
#define GARNETAPU_DISPLAY_DCN31_ADV_HPP

#include "display/agdc.hpp"
#include "gapu_dcn.h"
#include "gapu_dcn_adv.h"
#include "pci_owner.hpp"

#include <stdint.h>

namespace GapuDcn31Adv {

// Opt-in gate: returns true only when boot-arg gapudcnadv=1 is explicitly set.
bool isEnabled();

// Configure DCN 3.1.5/3.1.6 DSC 1.2a hardware encoder (DSC_TOP + DSCC_PPS_CONFIG0..22
// + DPCD 0x00160 DSC_ENABLE on DP sinks).
bool configureDsc(GapuDeviceRecord      &rec,
                  uint32_t               headIdx,
                  const GapuDisplayHead &head,
                  const gapu_dcn_mode_entry_t &mode);

// Select HDMI 2.1 FRL link rate/lanes, execute SCDC I2C writes (slave 0x54),
// poll FLT_ready, and configure FRL encoder state.
bool configureHdmiFrl(GapuDeviceRecord      &rec,
                      uint32_t               headIdx,
                      GapuDisplayHead       &head,
                      const gapu_dcn_edid_info_t &edid,
                      const gapu_dcn_mode_entry_t &mode);

// Execute DP 1.4 cold link training (DPCD 0x0000..0x000E read, CR+EQ state machine
// driving DPn_DP_DPHY_TRAINING_PATTERN_SEL + DPCD 0x100..0x207 over AUX).
bool trainDp14Link(GapuDeviceRecord &rec,
                   uint32_t          headIdx,
                   GapuDisplayHead  &head);

// Build HDAU / Azalia ELD v2 packet from parsed EDID + CEA SADs and program
// AZF0ENDPOINTn indirect audio descriptor, speaker allocation, sink info, and HPD regs.
bool programHdauEld(GapuDeviceRecord           &rec,
                    uint32_t                    headIdx,
                    const GapuDisplayHead      &head,
                    const gapu_dcn_edid_info_t &edid);

// Entry point invoked from GapuDcn31::setDisplayMode() when gapudcnadv=1.
void applyForMode(GapuDeviceRecord           &rec,
                  uint32_t                    headIdx,
                  GapuDisplayHead            &head,
                  const gapu_dcn_edid_info_t &edid,
                  const gapu_dcn_mode_entry_t &mode);

} // namespace GapuDcn31Adv

#endif // GARNETAPU_DISPLAY_DCN31_ADV_HPP
