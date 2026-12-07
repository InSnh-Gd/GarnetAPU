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
    int             umdBackend;      // 0=auto, 1=cs, 2=vm
    bool            noBootKcFb;      // -gapunobootkcfb
    bool            noIh;            // -gapunoih
    bool            noPm;            // -gapunopm
    bool            noMediaExt;      // -gapunomediaext
    bool            dccEnabled;      // gapudcc=0|1 (default 1)
    bool            dcnAdvEnabled;   // gapudcnadv=1 (default 0)
    bool            pspAppleFallback;// gapupsp=apple (default false: MIT native PSP 13)
    bool            noGfxOff;        // gapunogfxoff=1 (default false: AllowGfxOff passthrough)
    bool            noWatchdog;      // -gapunowatchdog
    bool            watchdogEager;   // gapuwatchdog-eager=1
    bool            watchdogParked;  // GarnetAPUBootWatchdog >= 2
    bool            garnetOff;       // -garnetoff, garnet=0, or GarnetBootWatchdog >= 2
    bool            garnetGvaOff;    // garnet-gva=0 / garnet-vcn=0 / garnet-vt=0
    bool            nvOff;           // -nvoff, nv_disable=1, -wegnoegpu, nvfb=0, nullmoth-remove, or boot guard >= 2
    int32_t         nmHybridLevel;   // parsed nmhybrid=<1..4>, 0 if absent/invalid
    bool            nmHybridActive;  // nmhybrid=1..4 without -nmgopfboff (NMGopFB claims 610M GOP)
    bool            recoveryOrInstaller;
};

namespace GapuModePolicy {

bool init();
const GapuBootConfig &config();

// Zero-wear Full-SIP NVRAM watchdog check (uses IODTNVRAM property + IONVRAM-SYNCNOW-PROPERTY).
// Returns true if GarnetAPU is parked and must stay inert fail-closed.
bool checkAndAdvanceWatchdogOnStart();

// True when nmhybrid=1..4 (without -nmgopfboff or -nvoff) requires deferring early PCI ID
// spoofing until companion GPU discovery confirms whether NMGopFB claims 610M.
bool shouldDeferEarlyPciSpoof();

// Compute effective mode, GVA state, NMGopFB yield, and GOP quiesce via pure C11 gapu_mode rules.
gapu_mode_t      resolveForDevice(const GapuDeviceRecord &rec);
gapu_gva_state_t resolveGvaForDevice(const GapuDeviceRecord &rec, gapu_mode_t resolvedMode);
bool             shouldYieldToNullMothGopFb(const GapuDeviceRecord &rec);
bool             shouldQuiesceGop(const GapuDeviceRecord &rec, gapu_mode_t resolvedMode);

// Mode 1: cleanly quiesce dangling UEFI GOP OTG master enable when present.
void quiesceUefiGopIfNeeded(GapuDeviceRecord &rec);

// Bounded 2-second barrier synchronizing processHWLibs before createHWInterface.
void signalHWLibsReady(bool succeeded);
bool waitForHWLibsReady(uint32_t timeoutMs);
int  getHWLibsState(); // 0=pending, 1=ok, -1=failed

} // namespace GapuModePolicy

#endif // GARNETAPU_MODE_POLICY_HPP
