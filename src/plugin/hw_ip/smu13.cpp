// SPDX-License-Identifier: MIT
#include "smu13.hpp"

#include "ip_discovery.hpp"
#include "resolver.hpp"

#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <string.h>

namespace {

// SMU 13.0.5 (Raphael / Granite Ridge, gc_10_3_6) MP1 SMN mailbox registers
constexpr uint32_t kSmu1305MsgReg  = 0x03B10508u; // MP1_SMN_C2PMSG_2
constexpr uint32_t kSmu1305RespReg = 0x03B10584u; // MP1_SMN_C2PMSG_33
constexpr uint32_t kSmu1305ArgReg  = 0x03B10588u; // MP1_SMN_C2PMSG_34

// SMU 13.0.8 (Mendocino, gc_10_3_7, Yellow Carp layout) MP1 SMN mailbox registers
constexpr uint32_t kSmu1308MsgReg  = 0x03B10A08u; // MP1_SMN_C2PMSG_66
constexpr uint32_t kSmu1308RespReg = 0x03B10A68u; // MP1_SMN_C2PMSG_90
constexpr uint32_t kSmu1308ArgReg  = 0x03B10A48u; // MP1_SMN_C2PMSG_82

constexpr uint32_t kSmuRespOk         = 0x01u;
constexpr uint32_t kSmuMsgTest        = 0x01u;
constexpr uint32_t kSmuMsgGetVersion  = 0x02u;
constexpr uint32_t kSmuMsgPowerDnVcn  = 0x04u;
constexpr uint32_t kSmuMsgPowerUpVcn  = 0x05u;
constexpr uint32_t kSmuMsgSetHardVcn  = 0x06u;

constexpr uint32_t kSmuPollStepUs     = 50u;
constexpr uint32_t kSmuPollMaxIter    = 1000u; // 50 ms bounded timeout

IOLock *gSmuLock = nullptr;

using SmuSwInitFn = uint32_t (*)(const void *initIn, void *initOut);
using SmuHwInitFn = uint32_t (*)(void *smuCtx, void *hwIn, void *fnTableOut);
using SmuExitFn   = uint32_t (*)(void *smuCtx);

mach_vm_address_t gOrgSmuSwInit = 0;
mach_vm_address_t gOrgSmuHwInit = 0;
mach_vm_address_t gOrgSmuHwExit = 0;
mach_vm_address_t gOrgSmuSwExit = 0;

void selectMailboxRegs(const GapuDeviceRecord &rec,
                       uint32_t *msgReg,
                       uint32_t *respReg,
                       uint32_t *argReg) {
    if (rec.profile && rec.profile->family == GAPU_FAMILY_MENDOCINO) {
        *msgReg  = kSmu1308MsgReg;
        *respReg = kSmu1308RespReg;
        *argReg  = kSmu1308ArgReg;
    } else {
        *msgReg  = kSmu1305MsgReg;
        *respReg = kSmu1305RespReg;
        *argReg  = kSmu1305ArgReg;
    }
}

uint32_t stubSmuCallbackOk(...) {
    return 0;
}

uint32_t hookSmuSwInit(const void *initIn, void *initOut) {
    GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice();
    if (!rec) {
        return reinterpret_cast<SmuSwInitFn>(gOrgSmuSwInit)(initIn, initOut);
    }

    if (!initOut) {
        return 1;
    }

    // Allocate a clean opaque SMU context matching Tahoe 25G332 0x7b0 size and bind it to rec.
    if (!rec->smuCtx) {
        rec->smuCtx = IOMalloc(0x7b0);
        if (!rec->smuCtx) {
            return 2;
        }
        memset(rec->smuCtx, 0, 0x7b0);
    }

    auto *outBytes = static_cast<uint8_t *>(initOut);
    *reinterpret_cast<void **>(outBytes + 0x08) = rec->smuCtx;
    outBytes[0x10] = 0;

    uint32_t smuVer = 0;
    if (GapuSmu13::getSmuVersion(*rec, &smuVer)) {
        SYSLOG("gapu", "[smu13] APU SMU ready: version=0x%08x", smuVer);
    } else {
        SYSLOG("gapu", "[smu13] APU SMU mailbox ping returned no version (continuing with safe stubs)");
    }
    return 0;
}

uint32_t hookSmuHwInit(void *smuCtx, void *hwIn, void *fnTableOut) {
    GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice();
    if (!rec || smuCtx != rec->smuCtx) {
        return reinterpret_cast<SmuHwInitFn>(gOrgSmuHwInit)(smuCtx, hwIn, fnTableOut);
    }
    if (!fnTableOut) {
        return 1;
    }

    // Verified Tahoe 25G332 _smu_hw_init populates 21 function pointers at +0x08..+0xa8.
    auto *tbl = static_cast<uint8_t *>(fnTableOut);
    for (size_t off = 0x08; off <= 0xa8; off += sizeof(void *)) {
        *reinterpret_cast<void **>(tbl + off) = reinterpret_cast<void *>(stubSmuCallbackOk);
    }
    SYSLOG("gapu", "[smu13] bypassed discrete SMU 11.0.12 hw_init for APU");
    return 0;
}

uint32_t hookSmuHwExit(void *smuCtx) {
    GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice();
    if (rec && smuCtx == rec->smuCtx) {
        return 0;
    }
    return reinterpret_cast<SmuExitFn>(gOrgSmuHwExit)(smuCtx);
}

uint32_t hookSmuSwExit(void *smuCtx) {
    GapuDeviceRecord *rec = GapuIpDiscovery::currentOwnedDevice();
    if (rec && smuCtx == rec->smuCtx) {
        IOFree(rec->smuCtx, 0x7b0);
        rec->smuCtx = nullptr;
        return 0;
    }
    return reinterpret_cast<SmuExitFn>(gOrgSmuSwExit)(smuCtx);
}

} // namespace

namespace GapuSmu13 {

bool init() {
    gSmuLock = IOLockAlloc();
    return gSmuLock != nullptr;
}

bool installHWLibsHooks(KernelPatcher &patcher, size_t hwLibsIndex) {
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
    uint32_t msgReg = 0, respReg = 0, argReg = 0;
    selectMailboxRegs(rec, &msgReg, &respReg, &argReg);

    IOLockLock(gSmuLock);

    // Wait for any previous transaction to finish.
    uint32_t resp = 0;
    for (uint32_t i = 0; i < kSmuPollMaxIter; ++i) {
        if (!GapuPciOwner::readSmn32(rec, respReg, &resp)) {
            IOLockUnlock(gSmuLock);
            return false;
        }
        if (resp != 0u) {
            break;
        }
        IODelay(kSmuPollStepUs);
    }

    // Clear response, write argument, then kick message register.
    if (!GapuPciOwner::writeSmn32(rec, respReg, 0u) ||
        !GapuPciOwner::writeSmn32(rec, argReg, param) ||
        !GapuPciOwner::writeSmn32(rec, msgReg, msgId)) {
        IOLockUnlock(gSmuLock);
        return false;
    }

    resp = 0;
    for (uint32_t i = 0; i < kSmuPollMaxIter; ++i) {
        if (!GapuPciOwner::readSmn32(rec, respReg, &resp)) {
            IOLockUnlock(gSmuLock);
            return false;
        }
        if (resp != 0u) {
            break;
        }
        IODelay(kSmuPollStepUs);
    }

    bool ok = (resp == kSmuRespOk);
    if (ok && outArg) {
        (void)GapuPciOwner::readSmn32(rec, argReg, outArg);
    }
    IOLockUnlock(gSmuLock);

    if (!ok) {
        SYSLOG("gapu", "[smu13] msg=0x%x param=0x%x failed (resp=0x%x)", msgId, param, resp);
    }
    return ok;
}

bool getSmuVersion(GapuDeviceRecord &rec, uint32_t *outVer) {
    uint32_t echo = 0;
    if (!sendMessage(rec, kSmuMsgTest, 0x55AAu, &echo)) {
        return false;
    }
    return sendMessage(rec, kSmuMsgGetVersion, 0u, outVer);
}

bool powerGateVcn(GapuDeviceRecord &rec, bool gate) {
    return sendMessage(rec, gate ? kSmuMsgPowerDnVcn : kSmuMsgPowerUpVcn, 0u, nullptr);
}

bool setVcnMinClockMHz(GapuDeviceRecord &rec, uint32_t mhz) {
    return sendMessage(rec, kSmuMsgSetHardVcn, mhz, nullptr);
}

} // namespace GapuSmu13
