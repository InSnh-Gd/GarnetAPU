/* SPDX-License-Identifier: MIT */
#include "gapu_mode.h"

#include <stddef.h>

static bool has_active_companion_display_gpu(const gapu_boot_env_t *env) {
    bool garnet_active = env->garnet_pci_present && !env->boot_arg_garnet_off;
    bool nvidia_active = env->nvidia_pci_present && !env->boot_arg_nv_off;
    return garnet_active || nvidia_active || env->other_display_gpu_active;
}

bool gapu_should_yield_to_nullmoth_gopfb(const gapu_boot_env_t *env) {
    return env != NULL &&
           env->nvidia_pci_present &&
           !env->boot_arg_nv_off &&
           env->nmhybrid_gopfb_active;
}

bool gapu_nm_is_hybrid_level_active(bool present, int32_t level, bool gopfb_off) {
    return present && !gopfb_off && level >= 1 && level <= GAPU_NM_HYBRID_MAX_LEVEL;
}

bool gapu_nm_parse_guard_tripped(bool root_prop_present,
                                 bool root_guard_off,
                                 const uint8_t *starts_bytes,
                                 size_t starts_len) {
    /* Match NullMoth v3.2 per-boot latch precedence: never override root latch on start 2. */
    if (root_prop_present) {
        return root_guard_off;
    }
    return starts_bytes != NULL &&
           starts_len >= 1u &&
           starts_bytes[0] >= GAPU_NM_GUARD_LIMIT;
}

gapu_mode_t gapu_resolve_mode(const gapu_boot_env_t *env) {
    if (env == NULL || env->recovery_or_installer || env->boot_arg_off ||
        env->watchdog_disarmed) {
        return GAPU_MODE_OFF;
    }

    /*
     * NullMoth v3.2 nmhybrid=1..4 (without -nmgopfboff): NMGopFB requires real unspoofed
     * 1002:164E/13C0/1506 and owns BAR0 UEFI GOP scanout at IOProbeScore=60000. Yield 610M
     * completely so NMGopFB probes cleanly and AMDRadeonX6000 never overwrites BAR0 GOP.
     */
    if (gapu_should_yield_to_nullmoth_gopfb(env)) {
        return GAPU_MODE_OFF;
    }

    /* Without built-in BootKC runtime FB (e.g. -gapunobootkcfb), stay strictly Mode 1. */
    if (!env->bootkc_fb_present) {
        return GAPU_MODE_HEADLESS;
    }

    switch (env->requested_mode) {
    case GAPU_REQ_MODE_HEADLESS:
        return GAPU_MODE_HEADLESS;
    case GAPU_REQ_MODE_VFB:
        return GAPU_MODE_VFB;
    case GAPU_REQ_MODE_DISPLAY:
        if (env->phase1b_display_enabled && env->physical_sink_present) {
            return GAPU_MODE_DISPLAY;
        }
        /* Fail closed when Mode 3 is requested with no physical sink. */
        return has_active_companion_display_gpu(env) ? GAPU_MODE_HEADLESS : GAPU_MODE_VFB;
    case GAPU_REQ_MODE_AUTO:
    default:
        /* S4 guardrail: auto stays safely on Mode 1/2; Mode 3 requires explicit gapumode=display. */
        return has_active_companion_display_gpu(env) ? GAPU_MODE_HEADLESS : GAPU_MODE_VFB;
    }
}

gapu_gva_state_t gapu_resolve_gva(const gapu_boot_env_t *env, gapu_mode_t resolved_mode) {
    if (env == NULL || resolved_mode == GAPU_MODE_OFF) {
        return GAPU_GVA_OFF;
    }
    /* Fail closed on VCN fault or -gapunovcn to prevent 2s VCN watchdog loops. */
    if (!env->vcn_healthy || env->boot_arg_novcn) {
        return GAPU_GVA_OFF;
    }
    if (env->requested_gva == GAPU_REQ_GVA_OFF) {
        return GAPU_GVA_OFF;
    }
    if (env->requested_gva == GAPU_REQ_GVA_PREFER) {
        return GAPU_GVA_ACTIVE;
    }
    /* auto (D16): yield GVA only when active Garnet VCN 5.0 is claiming AppleGVA. */
    bool garnet_gva_active = env->garnet_pci_present &&
                             !env->boot_arg_garnet_off &&
                             !env->boot_arg_garnet_gva_off;
    return garnet_gva_active ? GAPU_GVA_OFF : GAPU_GVA_ACTIVE;
}

bool gapu_should_quiesce_gop(const gapu_boot_env_t *env, gapu_mode_t resolved_mode) {
    if (env == NULL || resolved_mode != GAPU_MODE_HEADLESS) {
        return false;
    }
    /* Never blank UEFI GOP OTG while NullMoth NMGopFB is actively scanning out BAR0. */
    return !gapu_should_yield_to_nullmoth_gopfb(env);
}

static bool wd_is_space(uint8_t c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

uint32_t gapu_watchdog_parse_count(const uint8_t *bytes, size_t len) {
    if (bytes == NULL || len == 0u) {
        return 0u;
    }
    size_t b = 0u;
    size_t e = len;
    while (b < e && wd_is_space(bytes[b])) {
        ++b;
    }
    while (e > b && (bytes[e - 1u] == '\0' || wd_is_space(bytes[e - 1u]))) {
        --e;
    }
    if (b == e) {
        return 0u;
    }
    uint32_t count = 0u;
    size_t digits = 0u;
    for (size_t i = b; i < e; ++i) {
        if (bytes[i] < '0' || bytes[i] > '9' || ++digits > 2u) {
            return 0u;
        }
        count = count * 10u + (uint32_t)(bytes[i] - '0');
    }
    return count <= GAPU_WATCHDOG_MAX_COUNT ? count : 0u;
}

size_t gapu_watchdog_format_count(uint32_t count, char *buf, size_t cap) {
    if (buf == NULL || cap < 3u || count > GAPU_WATCHDOG_MAX_COUNT) {
        return 0u;
    }
    if (count >= 10u) {
        buf[0] = (char)('0' + (count / 10u));
        buf[1] = (char)('0' + (count % 10u));
        buf[2] = '\0';
        return 2u;
    }
    buf[0] = (char)('0' + count);
    buf[1] = '\0';
    return 1u;
}

bool gapu_watchdog_is_parked(uint32_t stored_count, bool bypass) {
    return !bypass && stored_count >= GAPU_WATCHDOG_PARK_THRESHOLD;
}

bool gapu_watchdog_should_write_on_start(uint32_t stored_count, bool eager, bool bypass) {
    if (bypass || stored_count >= GAPU_WATCHDOG_PARK_THRESHOLD) {
        return false;
    }
    /* Zero-wear policy: skip SPI flash writes on healthy boots (stored_count == 0) unless eager. */
    return eager || stored_count > 0u;
}

uint32_t gapu_watchdog_next_count(uint32_t stored_count) {
    if (stored_count >= GAPU_WATCHDOG_MAX_COUNT) {
        return GAPU_WATCHDOG_MAX_COUNT;
    }
    return stored_count + 1u;
}
