// SPDX-License-Identifier: MIT
#include "gapu_contract.h"
#include "probe/probe.hpp"

#include <Headers/kern_api.hpp>
#include <Headers/kern_util.hpp>
#include <Headers/plugin_start.hpp>

static const char *bootargOff[]   = { GAPU_ARG_OFF };
static const char *bootargDebug[] = { "-gapudbg" };
static const char *bootargBeta[]  = { "-gapubeta" };

static void gapuPluginStart() {
    if (checkKernelArgument(GAPU_ARG_PROBE)) {
        SYSLOG("gapu", "starting in Phase 0 strictly read-only probe mode (%s)", GAPU_ARG_PROBE);
        GapuProbe::start();
        return;
    }

    SYSLOG("gapu", "Phase 0 build loaded inert (pass %s for read-only hardware capture)",
           GAPU_ARG_PROBE);
}

PluginConfiguration ADDPR(config) {
    xStringify(PRODUCT_NAME),
    parseModuleVersion(xStringify(MODULE_VERSION)),
    LiluAPI::AllowNormal,
    bootargOff,
    arrsize(bootargOff),
    bootargDebug,
    arrsize(bootargDebug),
    bootargBeta,
    arrsize(bootargBeta),
    KernelVersion::Sequoia,
    KernelVersion::Tahoe,
    gapuPluginStart,
};
