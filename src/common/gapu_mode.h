/* SPDX-License-Identifier: MIT */
#ifndef GARNETAPU_MODE_H
#define GARNETAPU_MODE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GAPU_WATCHDOG_PARK_THRESHOLD 2u
#define GAPU_WATCHDOG_MAX_COUNT      99u
#define GAPU_NM_GUARD_LIMIT          2u
#define GAPU_NM_HYBRID_MAX_LEVEL     4

typedef enum {
    GAPU_REQ_MODE_AUTO = 0,
    GAPU_REQ_MODE_HEADLESS,
    GAPU_REQ_MODE_VFB,
    GAPU_REQ_MODE_DISPLAY,
} gapu_req_mode_t;

typedef enum {
    GAPU_MODE_OFF = 0,
    GAPU_MODE_HEADLESS, /* Mode 1: Co-GPU displayless */
    GAPU_MODE_VFB,      /* Mode 2: Monitorless virtual display (100% BootKC runtime FB) */
    GAPU_MODE_DISPLAY,  /* Mode 3: Physical DCN 3.1.5/3.1.6 display (opt-in gapumode=display) */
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
    bool            watchdog_disarmed;      /* Zero-wear NVRAM watchdog parked (>= 2) */
    gapu_req_mode_t requested_mode;         /* gapumode=... */
    gapu_req_gva_t  requested_gva;          /* gapugva=... */
    bool            bootkc_fb_present;      /* Built-in BootKC runtime IOFramebuffer active */
    bool            phase1b_display_enabled;/* Mode 3 DCN backend built/enabled */
    bool            physical_sink_present;  /* Active GOP or HPD sink on 610M */
    bool            garnet_pci_present;     /* RDNA 4 PCI present */
    bool            boot_arg_garnet_off;    /* -garnetoff, garnet=0, or Garnet watchdog parked */
    bool            boot_arg_garnet_gva_off;/* garnet-gva=0, garnet-vcn=0, or garnet-vt=0 */
    bool            nvidia_pci_present;     /* NullMoth RTX PCI present */
    bool            boot_arg_nv_off;        /* -nvoff, nv_disable=1, -wegnoegpu, nvfb=0, nullmoth-remove, or boot guard >= 2 */
    bool            nmhybrid_gopfb_active;  /* NullMoth nmhybrid=1..4 (without -nmgopfboff) */
    bool            other_display_gpu_active;
    bool            vcn_healthy;
    bool            boot_arg_novcn;         /* -gapunovcn */
} gapu_boot_env_t;

gapu_mode_t      gapu_resolve_mode(const gapu_boot_env_t *env);
gapu_gva_state_t gapu_resolve_gva(const gapu_boot_env_t *env, gapu_mode_t resolved_mode);
bool             gapu_should_yield_to_nullmoth_gopfb(const gapu_boot_env_t *env);
bool             gapu_should_quiesce_gop(const gapu_boot_env_t *env, gapu_mode_t resolved_mode);

/* NullMoth v3.2 coexistence parsers (pure C11, tested under ASan/UBSan). */
bool gapu_nm_is_hybrid_level_active(bool present, int32_t level, bool gopfb_off);
bool gapu_nm_parse_guard_tripped(bool root_prop_present,
                                 bool root_guard_off,
                                 const uint8_t *starts_bytes,
                                 size_t starts_len);

/* Zero-wear Full-SIP NVRAM watchdog helpers (pure C11, tested under ASan/UBSan). */
uint32_t gapu_watchdog_parse_count(const uint8_t *bytes, size_t len);
size_t   gapu_watchdog_format_count(uint32_t count, char *buf, size_t cap);
bool     gapu_watchdog_is_parked(uint32_t stored_count, bool bypass);
bool     gapu_watchdog_should_write_on_start(uint32_t stored_count, bool eager, bool bypass);
uint32_t gapu_watchdog_next_count(uint32_t stored_count);

#ifdef __cplusplus
}
#endif

#endif /* GARNETAPU_MODE_H */
