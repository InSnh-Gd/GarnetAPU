// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_MODE_POLICY_HPP
#define GARNETAPU_MODE_POLICY_HPP

#include "gapu_mode.h"
#include "pci_owner.hpp"

#include <stdint.h>

struct GapuBootConfig {
    bool            bootArgOff;
    bool            probeMode;
    gapu_req_mode_t reqMode;
    gapu_req_gva_t  reqGva;
    bool            noVcn;
    bool            vcnEncodeEnabled;
    bool            noStampPoll;
    bool            noGtt;
    bool            noVtrim;
    uint32_t        vtrimThresholdMB;
    bool            noUmd;
    bool            garnetOff;
    bool            garnetGvaOff;
    bool            nvOff;
    bool            recoveryOrInstaller;
};

namespace GapuModePolicy {

bool init();
const GapuBootConfig &config();

// Compute effective mode and GVA state via pure C11 gapu_mode rules.
gapu_mode_t      resolveForDevice(const GapuDeviceRecord &rec);
gapu_gva_state_t resolveGvaForDevice(const GapuDeviceRecord &rec, gapu_mode_t resolvedMode);

// Mode 1: cleanly quiesce dangling UEFI GOP OTG master enable when present.
void quiesceUefiGopIfNeeded(GapuDeviceRecord &rec);

// Bounded 2-second barrier synchronizing processHWLibs before createHWInterface.
void signalHWLibsReady(bool succeeded);
bool waitForHWLibsReady(uint32_t timeoutMs);

} // namespace GapuModePolicy

#endif // GARNETAPU_MODE_POLICY_HPP
