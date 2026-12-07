// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_HW_IP_IH52_ICM_HPP
#define GARNETAPU_HW_IP_IH52_ICM_HPP

#include "pci_owner.hpp"

#include <IOKit/IOReturn.h>
#include <stddef.h>
#include <stdint.h>

namespace GapuIh52Icm {

// Verified Tahoe 25G332 AmdTtlServices::icmRegisterInterrupt / icmUnregisterInterrupt
// callback table installed at AmdTtlServices + probed offset (+0x578 on 25G332).
struct TtlIcmCallbacks {
    void *ctx;
    IOReturn (*registerInterrupt)(void *ctx, const void *in, void **out);
    IOReturn (*unregisterInterrupt)(void *ctx, void *const *in);
};

// Verified Tahoe 25G332 32-byte _IofbIcmRegisterInterruptInput ABI.
struct IofbIcmRegisterInput {
    uint32_t interruptId; // +0x00
    uint32_t subIndex;    // +0x04
    void    *aux;         // +0x08
    void    *callback;    // +0x10
    void    *context;     // +0x18
};

static_assert(sizeof(IofbIcmRegisterInput) == 32u,
              "IofbIcmRegisterInput must match Apple's 32-byte ABI");
static_assert(offsetof(IofbIcmRegisterInput, interruptId) == 0x00u, "interruptId +0x00");
static_assert(offsetof(IofbIcmRegisterInput, subIndex) == 0x04u, "subIndex +0x04");
static_assert(offsetof(IofbIcmRegisterInput, aux) == 0x08u, "aux +0x08");
static_assert(offsetof(IofbIcmRegisterInput, callback) == 0x10u, "callback +0x10");
static_assert(offsetof(IofbIcmRegisterInput, context) == 0x18u, "context +0x18");

// Mode 3 DCN hardware VBL & HPD callback signatures.
using VblCb = void (*)(uint32_t headIdx, void *ctx);
using HpdCb = void (*)(uint32_t hpdIdx, bool isRxPulse, void *ctx);

// Initialize locks and evaluate -gapunoih kill-switch. Safe to call multiple times.
bool init();

// True when -gapunoih kill-switch is active (safe stub fallback mode).
bool isStubMode();

// Allocate 44-bit DMA 64 KiB IH 5.2 ring, program OSSSYS registers, and bind PCI MSI.
// Idempotent per device; falls back cleanly to stub mode on -gapunoih or init failure.
bool startForDevice(GapuDeviceRecord &rec);

// Suspend IH 5.2 hardware ring & MSI delivery (called strictly AFTER X6000 drains queues).
// Passing nullptr suspends all started devices.
void suspend(GapuDeviceRecord *rec = nullptr);

// Re-program IH 5.2 hardware ring & re-enable MSI delivery (called BEFORE post-wake GPU work).
// Passing nullptr resumes all suspended devices.
void resume(GapuDeviceRecord *rec = nullptr);

// Return Apple TTL ICM callback table bound to rec (or default table if rec == nullptr).
TtlIcmCallbacks *getIcmCallbacks(GapuDeviceRecord *rec = nullptr);

// Track 3 Mode 3 DCN hardware VBL listener registration (headIdx 0..3).
bool registerVblListener(uint32_t headIdx, VblCb cb, void *ctx);
void unregisterVblListener(uint32_t headIdx);

// Track 3 Mode 3 DCN hardware HPD listener registration (hpdIdx 0..5).
bool registerHpdListener(uint32_t hpdIdx, HpdCb cb, void *ctx);
void unregisterHpdListener(uint32_t hpdIdx);

// Synchronize with all active IH 5.2 workloops so in-flight VBL/HPD callbacks drain
// before callers tear down sink contexts (no-op if already executing on the workloop).
void syncWorkLoopBarrier();

} // namespace GapuIh52Icm

#endif // GARNETAPU_HW_IP_IH52_ICM_HPP
