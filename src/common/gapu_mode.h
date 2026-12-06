/* SPDX-License-Identifier: MIT */
#ifndef GARNETAPU_MODE_H
#define GARNETAPU_MODE_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    GAPU_REQ_MODE_AUTO = 0,
    GAPU_REQ_MODE_HEADLESS,
    GAPU_REQ_MODE_VFB,
    GAPU_REQ_MODE_DISPLAY,
} gapu_req_mode_t;

typedef enum {
    GAPU_MODE_OFF = 0,
    GAPU_MODE_HEADLESS, /* Mode 1: Co-GPU displayless (EFI-only capable) */
    GAPU_MODE_VFB,      /* Mode 2: Monitorless virtual display (AuxKC) */
    GAPU_MODE_DISPLAY,  /* Mode 3: Physical DCN 3.1.5/3.1.6 display (AuxKC, Phase 1B) */
} gapu_mode_t;

typedef enum {
    GAPU_REQ_GVA_AUTO = 0,
    GAPU_REQ_GVA_PREFER,
    GAPU_REQ_GVA_OFF,
} gapu_req_gva_t;

typedef enum {
    GAPU_GVA_OFF = 0,
    GAPU_GVA_ACTIVE,
} gapu_gva_state_t;

typedef struct {
    bool            recovery_or_installer;
    bool            boot_arg_off;           /* -gapuoff */
    bool            watchdog_disarmed;      /* 60s boot-survival disarm */
    gapu_req_mode_t requested_mode;         /* gapumode=... */
    gapu_req_gva_t  requested_gva;          /* gapugva=... */
    bool            auxkc_fb_present;       /* AMDGarnetAPUFramebuffer.kext available */
    bool            phase1b_display_enabled;/* Mode 3 DCN backend built/enabled */
    bool            physical_sink_present;  /* Active GOP or HPD sink on 610M */
    bool            garnet_pci_present;     /* RDNA 4 PCI present */
    bool            boot_arg_garnet_off;    /* -garnetoff */
    bool            boot_arg_garnet_gva_off;/* garnet-gva=0 */
    bool            nvidia_pci_present;     /* NullMoth RTX PCI present */
    bool            boot_arg_nv_off;        /* -nvoff */
    bool            other_display_gpu_active;
    bool            vcn_healthy;
    bool            boot_arg_novcn;         /* -gapunovcn */
} gapu_boot_env_t;

gapu_mode_t      gapu_resolve_mode(const gapu_boot_env_t *env);
gapu_gva_state_t gapu_resolve_gva(const gapu_boot_env_t *env, gapu_mode_t resolved_mode);

#ifdef __cplusplus
}
#endif

#endif /* GARNETAPU_MODE_H */
