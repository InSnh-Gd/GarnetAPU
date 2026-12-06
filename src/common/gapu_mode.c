/* SPDX-License-Identifier: MIT */
#include "gapu_mode.h"

#include <stddef.h>

static bool has_active_companion_display_gpu(const gapu_boot_env_t *env) {
    bool garnet_active = env->garnet_pci_present && !env->boot_arg_garnet_off;
    bool nvidia_active = env->nvidia_pci_present && !env->boot_arg_nv_off;
    return garnet_active || nvidia_active || env->other_display_gpu_active;
}

gapu_mode_t gapu_resolve_mode(const gapu_boot_env_t *env) {
    if (env == NULL || env->recovery_or_installer || env->boot_arg_off ||
        env->watchdog_disarmed) {
        return GAPU_MODE_OFF;
    }

    /* EFI-only profile (D15): without AuxKC framebuffer, always stay strictly Mode 1. */
    if (!env->auxkc_fb_present) {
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
        if (env->phase1b_display_enabled && env->physical_sink_present) {
            return GAPU_MODE_DISPLAY;
        }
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
