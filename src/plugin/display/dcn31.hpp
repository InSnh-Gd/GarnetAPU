// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_DISPLAY_DCN31_HPP
#define GARNETAPU_DISPLAY_DCN31_HPP

#include "display/agdc.hpp"
#include "gapu_dcn.h"
#include "pci_owner.hpp"

#include <IOKit/IOReturn.h>
#include <stdint.h>

namespace GapuDcn31 {

// Injectable Track 1 IH 5.2 ICM VBL & HPD registrar callbacks (zero circular dependency).
using VblCallbackFn   = void (*)(uint32_t headIdx, void *ctx);
using VblRegisterFn   = bool (*)(uint32_t headIdx, VblCallbackFn cb, void *ctx);
using VblUnregisterFn = void (*)(uint32_t headIdx);

using HpdCallbackFn   = void (*)(uint32_t hpdIdx, bool isRxPulse, void *ctx);
using HpdRegisterFn   = bool (*)(uint32_t hpdIdx, HpdCallbackFn cb, void *ctx);
using HpdUnregisterFn = void (*)(uint32_t hpdIdx);

// Injectable Track 2 Shared-RAM lower-UMA validator callback (fallback uses configMemsizeMB/bar0).
using UmaValidatorFn = bool (*)(GapuDeviceRecord *rec, uint64_t mcAddr, uint64_t sizeBytes);

// Internal framebuffer VBL & HPD sinks registered by fb_latebind / display_controller for Mode 3 heads.
using FbVblSinkFn = void (*)(uint32_t headIdx, void *ctx);
using FbHpdSinkFn = void (*)(uint32_t headIdx, bool connected, void *ctx);

void setVblRegistrar(VblRegisterFn regFn, VblUnregisterFn unregFn);
void setHpdRegistrar(HpdRegisterFn regFn, HpdUnregisterFn unregFn);
void setUmaValidator(UmaValidatorFn fn);
void setFbVblSink(uint32_t headIdx, FbVblSinkFn fn, void *ctx);
void setFbHpdSink(uint32_t headIdx, GapuDisplayHead *headPtr, FbHpdSinkFn fn, void *ctx);

// Hardware VBL & HPD interrupt entry points called by IH 5.2 ICM.
void onHwVblInterrupt(uint32_t headIdx);
void onHwHpdInterrupt(uint32_t hpdIdx, bool isRxPulse);

// Probe DMU OTG0/1 + HPD0/1 + AUX/DDC EDID on an owned 610M record.
// Returns true and *outCount in [1..2] when active physical heads are discovered;
// returns false and *outCount == 0 when 0 physical heads are active (caller fails closed).
bool probeHeads(GapuDeviceRecord &rec,
                GapuDisplayHead   outHeads[kGapuMaxDisplayHeads],
                uint32_t         *outCount);

// Per-head parsed EDID & mode ladder accessors (Mode 3).
const gapu_dcn_edid_info_t  *getHeadEdidInfo(uint32_t headIdx);
const gapu_dcn_mode_entry_t *findModeById(uint32_t headIdx, uint32_t modeId);

// Resolve the lower-UMA MC address for a head's primary scanout aperture
// (uses activeScanoutMcAddr if already in lower UMA, else GCMC_VM_FB_LOCATION_BASE + head.fbOffset).
uint64_t resolvePrimaryScanoutMcAddr(GapuDeviceRecord      &rec,
                                     const GapuDisplayHead &head);

// Real 'amtr' HUBP primary surface flip with strict lower-UMA validation & pending-flip deferral.
IOReturn commitSurfaceFlip(GapuDeviceRecord &rec,
                           uint32_t          headIdx,
                           uint64_t          mcAddr,
                           uint32_t          width,
                           uint32_t          height,
                           uint32_t          bytesPerRow);

// Full Mode 3 setDisplayMode(): HUBP/DPP scaling when target matches GOP OTG timing,
// or full OTG CRTC timing + DMCUB/AtomBIOS pixel-clock programming on native changes.
IOReturn setDisplayMode(GapuDeviceRecord            &rec,
                        uint32_t                     headIdx,
                        GapuDisplayHead             &head,
                        const gapu_dcn_mode_entry_t &mode);

// Program DPP CM_GAMCOR 10-bit 256-entry Gamma LUT.
IOReturn setGammaTable(GapuDeviceRecord &rec,
                       uint32_t          headIdx,
                       uint32_t          channelCount,
                       uint32_t          dataCount,
                       uint32_t          dataWidth,
                       const void       *data);

// eDP PWM backlight control (PWRSEQn_BL_PWM_*).
bool     getBacklightLevel(GapuDeviceRecord &rec, uint32_t headIdx, uint32_t *outLevel);
IOReturn setBacklightLevel(GapuDeviceRecord &rec, uint32_t headIdx, uint32_t level0to1024);

// Enable/disable HW VBL IRQ via IH 5.2 ICM; returns true if HW VBL is live,
// or false if unhooked / -gapunoih (signaling caller to use safe timer fallback).
bool enableHwVbl(GapuDeviceRecord &rec, uint32_t headIdx, bool enable);

// Enable/disable HW HPD IRQ via IH 5.2 ICM for boot-probed heads only (0..headCount-1).
bool enableHwHpd(GapuDeviceRecord &rec, uint32_t headIdx, bool enable);

// S3 / Display-sleep save & restore (strictly scoped to DCN OTG/HUBP/PWM state; never touches IH 5.2).
void saveDisplayState(GapuDeviceRecord &rec);
void restoreDisplayState(GapuDeviceRecord &rec);

// Clean teardown when AMDGarnetAPUBootDisplayController stops.
void shutdownForDevice(GapuDeviceRecord &rec);

// Low-level DMU seg2 MMIO, DP AUX, and DC I2C helpers shared with dcn31_adv.cpp.
bool readReg(GapuDeviceRecord &rec, uint32_t dwordOff, uint32_t *outVal);
bool writeReg(GapuDeviceRecord &rec, uint32_t dwordOff, uint32_t val);

bool auxTransfer(GapuDeviceRecord &rec,
                 uint32_t          auxIdx,
                 uint8_t           cmd,
                 uint32_t          addr,
                 uint8_t          *buf,
                 uint32_t          len,
                 bool              isWrite);

bool ddcI2cTransfer(GapuDeviceRecord &rec,
                    uint32_t          ddcIdx,
                    uint8_t           slaveAddr7,
                    uint8_t           regOffset,
                    uint8_t          *buf,
                    uint32_t          len,
                    bool              isWrite);

bool readEdidRaw(GapuDeviceRecord &rec,
                 uint32_t          headIdx,
                 uint8_t           outEdid[256],
                 uint32_t         *outBlocks,
                 bool             *outViaAux);

} // namespace GapuDcn31

#endif // GARNETAPU_DISPLAY_DCN31_HPP
