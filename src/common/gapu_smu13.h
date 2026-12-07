/* SPDX-License-Identifier: MIT */
#ifndef GARNETAPU_SMU13_H
#define GARNETAPU_SMU13_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * MIT-licensed pure C11 SMU 13.0.5 (Raphael / Granite Ridge, gc_10_3_6) and
 * SMU 13.0.8 (Mendocino, gc_10_3_7) MP1 mailbox + DMA telemetry/DPM engine.
 *
 * Wire structures and PPSMC opcodes match AMD's MIT-licensed Linux headers:
 *  - smu13_driver_if_v13_0_5.h / smu_v13_0_5_ppsmc.h / smu_v13_0_5_ppt.c
 *  - smu13_driver_if_yellow_carp.h / smu_v13_0_1_ppsmc.h / yellow_carp_ppt.c
 *
 * Address domain note (verified against smu_v13_0_5_ppt.c & yellow_carp_ppt.c):
 *  - Both SMU 13.0.5 and 13.0.8 allocate driver_table in AMDGPU_GEM_DOMAIN_VRAM
 *    and pass its GPU MC address via SetDriverDramAddrHigh/Low before issuing
 *    TransferTableSmu2Dram(TABLE_DPMCLOCKS=4 | TABLE_SMU_METRICS=7).
 */

typedef enum {
    GAPU_SMU13_VER_13_0_5 = 0, /* Raphael / Granite Ridge (gc_10_3_6) */
    GAPU_SMU13_VER_13_0_8 = 1, /* Mendocino (gc_10_3_7) */
} gapu_smu13_version_t;

/* MP1 SMN mailbox registers (MIT mp_13_0_5_offset.h / mp_13_0_8_offset.h). */
#define GAPU_SMU13_0_5_REG_MSG  0x03B10508u /* MP1_SMN_C2PMSG_2  */
#define GAPU_SMU13_0_5_REG_RESP 0x03B10984u /* MP1_SMN_C2PMSG_33 */
#define GAPU_SMU13_0_5_REG_ARG  0x03B10988u /* MP1_SMN_C2PMSG_34 */

#define GAPU_SMU13_0_8_REG_MSG  0x03B10A08u /* MP1_SMN_C2PMSG_66 */
#define GAPU_SMU13_0_8_REG_RESP 0x03B10A68u /* MP1_SMN_C2PMSG_90 */
#define GAPU_SMU13_0_8_REG_ARG  0x03B10A48u /* MP1_SMN_C2PMSG_82 */

/* PPSMC response codes. */
#define GAPU_PPSMC_RESULT_OK                 0x01u
#define GAPU_PPSMC_RESULT_FAILED             0xFFu
#define GAPU_PPSMC_RESULT_UNKNOWN_CMD        0xFEu
#define GAPU_PPSMC_RESULT_CMD_REJECTED_PREQ  0xFDu
#define GAPU_PPSMC_RESULT_CMD_REJECTED_BUSY  0xFCu

/* Table IDs for TransferTableSmu2Dram (identical on 13.0.5 and 13.0.8). */
#define GAPU_SMU13_TABLE_WATERMARKS  1u
#define GAPU_SMU13_TABLE_DPMCLOCKS   4u
#define GAPU_SMU13_TABLE_SMU_METRICS 7u

/* Mode reset types for GfxDeviceDriverReset. */
#define GAPU_SMU13_RESET_MODE1 1u
#define GAPU_SMU13_RESET_MODE2 2u

/* Exact MIT packed firmware structures: SMU 13.0.5 (smu13_driver_if_v13_0_5.h). */
#define GAPU_SMU13_0_5_MAX_DPM_LEVELS 4u
#define GAPU_SMU13_0_8_MAX_DPM_LEVELS 8u
#define GAPU_SMU13_MAX_DF_PSTATES     4u
#define GAPU_SMU13_MAX_UNIFIED_LEVELS 8u

typedef struct {
    uint32_t fclk;
    uint32_t memclk;
    uint32_t voltage;
} gapu_smu13_0_5_df_pstate_t;

typedef struct {
    uint16_t gfxclk_frequency;    /* [MHz] */
    uint16_t socclk_frequency;    /* [MHz] */
    uint16_t vclk_frequency;      /* [MHz] */
    uint16_t dclk_frequency;      /* [MHz] */
    uint16_t memclk_frequency;    /* [MHz] */
    uint16_t spare;
    uint16_t gfx_activity;        /* [centi-percent] */
    uint16_t uvd_activity;        /* [centi-percent] */
    uint16_t voltage[2];          /* [mV]: VDDCR_VDD, VDDCR_SOC */
    uint16_t current[2];          /* [mA]: VDDCR_VDD, VDDCR_SOC */
    uint16_t power[2];            /* [mW]: VDDCR_VDD, VDDCR_SOC */
    uint16_t gfx_temperature;     /* [centi-Celsius] */
    uint16_t soc_temperature;     /* [centi-Celsius] */
    uint16_t throttler_status;
    uint16_t current_socket_power;/* [mW] */
} gapu_smu13_0_5_metrics_t;

typedef struct {
    uint32_t                   dcf_clocks[4];
    uint32_t                   disp_clocks[4];
    uint32_t                   dpp_clocks[4];
    uint32_t                   soc_clocks[4];
    uint32_t                   v_clocks[4];
    uint32_t                   d_clocks[4];
    uint32_t                   soc_voltage[4];
    gapu_smu13_0_5_df_pstate_t df_pstate_table[4];
    uint8_t                    num_dcfclk_levels_enabled;
    uint8_t                    num_dispclk_levels_enabled;
    uint8_t                    num_socclk_levels_enabled;
    uint8_t                    vcn_clk_levels_enabled;
    uint8_t                    num_df_pstates_enabled;
    uint8_t                    spare[3];
    uint32_t                   min_gfxclk;
    uint32_t                   max_gfxclk;
} gapu_smu13_0_5_dpm_clocks_t;

/* Exact MIT packed firmware structures: SMU 13.0.8 (smu13_driver_if_yellow_carp.h). */
typedef struct {
    uint32_t fclk;
    uint32_t memclk;
    uint32_t voltage;
    uint8_t  wck_ratio;
    uint8_t  spare[3];
} gapu_smu13_0_8_df_pstate_t;

typedef struct {
    uint16_t gfxclk_frequency;           /* [MHz] */
    uint16_t socclk_frequency;           /* [MHz] */
    uint16_t vclk_frequency;             /* [MHz] */
    uint16_t dclk_frequency;             /* [MHz] */
    uint16_t memclk_frequency;           /* [MHz] */
    uint16_t spare;
    uint16_t gfx_activity;               /* [centi-percent] */
    uint16_t uvd_activity;               /* [centi-percent] */
    uint16_t voltage[2];                 /* [mV] */
    uint16_t current[2];                 /* [mA] */
    uint16_t power[2];                   /* [mW] */
    uint16_t core_frequency[8];          /* [MHz] */
    uint16_t core_power[8];              /* [mW] */
    uint16_t core_temperature[8];        /* [centi-Celsius] */
    uint16_t l3_frequency;               /* [MHz] */
    uint16_t l3_temperature;             /* [centi-Celsius] */
    uint16_t gfx_temperature;            /* [centi-Celsius] */
    uint16_t soc_temperature;            /* [centi-Celsius] */
    uint16_t throttler_status;
    uint16_t current_socket_power;       /* [mW] */
    uint16_t stapm_opn_limit;            /* [W] */
    uint16_t stapm_current_limit;        /* [W] */
    uint32_t apu_power;                  /* [mW] */
    uint32_t dgpu_power;                 /* [mW] */
    uint16_t vdd_tdc_value;              /* [mA] */
    uint16_t soc_tdc_value;              /* [mA] */
    uint16_t vdd_edc_value;              /* [mA] */
    uint16_t soc_edc_value;              /* [mA] */
    uint16_t infrastructure_cpu_max_freq;/* [MHz] */
    uint16_t infrastructure_gfx_max_freq;/* [MHz] */
    uint16_t skin_temp;
    uint16_t device_state;
} gapu_smu13_0_8_metrics_t;

typedef struct {
    uint32_t                   dcf_clocks[8];
    uint32_t                   disp_clocks[8];
    uint32_t                   dpp_clocks[8];
    uint32_t                   soc_clocks[8];
    uint32_t                   v_clocks[8];
    uint32_t                   d_clocks[8];
    uint32_t                   soc_voltage[8];
    gapu_smu13_0_8_df_pstate_t df_pstate_table[4];
    uint8_t                    num_dcfclk_levels_enabled;
    uint8_t                    num_dispclk_levels_enabled;
    uint8_t                    num_socclk_levels_enabled;
    uint8_t                    vcn_clk_levels_enabled;
    uint8_t                    num_df_pstates_enabled;
    uint8_t                    spare[3];
    uint32_t                   min_gfxclk;
    uint32_t                   max_gfxclk;
} gapu_smu13_0_8_dpm_clocks_t;

/* Unified parsed metrics view consumed by HWLibs callbacks & diagnostics. */
typedef struct {
    uint32_t gfxclk_mhz;
    uint32_t socclk_mhz;
    uint32_t vclk_mhz;
    uint32_t dclk_mhz;
    uint32_t uclk_mhz;
    uint32_t fclk_mhz;
    uint32_t gfx_activity_pct;
    uint32_t vcn_activity_pct;
    uint32_t vdd_gfx_mv;
    uint32_t vdd_soc_mv;
    uint32_t gfx_temp_c;
    uint32_t soc_temp_c;
    uint32_t socket_power_mw;
    uint32_t power_limit_w;
    uint32_t throttler_status;
    bool     live;
} gapu_smu13_metrics_t;

/* Unified parsed DPM clocks view consumed by _smu_dpm_control callbacks. */
typedef struct {
    uint32_t min_gfxclk_mhz;
    uint32_t max_gfxclk_mhz;
    uint32_t dcfclk[GAPU_SMU13_MAX_UNIFIED_LEVELS];
    uint32_t dispclk[GAPU_SMU13_MAX_UNIFIED_LEVELS];
    uint32_t dppclk[GAPU_SMU13_MAX_UNIFIED_LEVELS];
    uint32_t socclk[GAPU_SMU13_MAX_UNIFIED_LEVELS];
    uint32_t vclk[GAPU_SMU13_MAX_UNIFIED_LEVELS];
    uint32_t dclk[GAPU_SMU13_MAX_UNIFIED_LEVELS];
    uint32_t fclk[GAPU_SMU13_MAX_DF_PSTATES];
    uint32_t uclk[GAPU_SMU13_MAX_DF_PSTATES];
    uint32_t num_dcfclk;
    uint32_t num_dispclk;
    uint32_t num_socclk;
    uint32_t num_vcn;
    uint32_t num_df_pstates;
    bool     live;
} gapu_smu13_dpm_clocks_t;

/* Clock domain enum for unified queries (matches Apple _smu_dpm_control IDs). */
typedef enum {
    GAPU_SMU_CLK_GFXCLK  = 0u,
    GAPU_SMU_CLK_UCLK    = 1u,
    GAPU_SMU_CLK_SOCCLK  = 2u,
    GAPU_SMU_CLK_DCFCLK  = 3u,
    GAPU_SMU_CLK_VCLK    = 6u,
    GAPU_SMU_CLK_DCLK    = 7u,
    GAPU_SMU_CLK_FCLK    = 10u,
    GAPU_SMU_CLK_DISPCLK = 14u,
    GAPU_SMU_CLK_DPPCLK  = 15u,
} gapu_smu13_clk_id_t;

/* Per-family PPSMC message opcode table. */
typedef struct {
    uint32_t reg_msg;
    uint32_t reg_resp;
    uint32_t reg_arg;
    uint32_t test_message;
    uint32_t get_smu_version;
    uint32_t get_driver_if_version;
    uint32_t power_down_vcn;
    uint32_t power_up_vcn;
    uint32_t set_hard_min_vcn;
    uint32_t set_soft_min_vcn;
    uint32_t set_soft_max_vcn;
    uint32_t power_down_jpeg;
    uint32_t power_up_jpeg;
    uint32_t set_driver_dram_addr_hi;
    uint32_t set_driver_dram_addr_lo;
    uint32_t transfer_table_smu2dram;
    uint32_t transfer_table_dram2smu;
    uint32_t gfx_device_driver_reset;
    uint32_t get_enabled_smu_features;
    uint32_t get_gfxclk_frequency;
    uint32_t get_fclk_frequency;
    uint32_t allow_gfxoff;
    uint32_t disallow_gfxoff;
    uint32_t set_soft_min_gfxclk;
    uint32_t set_soft_max_gfxclk;
    uint32_t set_hard_min_gfxclk;
    uint32_t set_hard_min_socclk;
    uint32_t set_hard_min_fclk;
    uint32_t allow_zstates;
    uint32_t disallow_zstates;
    uint32_t prepare_mp1_for_unload;
} gapu_smu13_msg_table_t;

/* Platform HAL callbacks decoupling pure C11 SMU core from XNU / host mocks. */
typedef struct {
    void *ctx;
    bool (*smn_read32)(void *ctx, uint32_t smn_addr, uint32_t *out_val);
    bool (*smn_write32)(void *ctx, uint32_t smn_addr, uint32_t val);
    void (*delay_us)(void *ctx, uint32_t us);
    uint64_t (*now_us)(void *ctx);
    void (*invalidate_mem)(void *ctx, const void *addr, size_t size);
} gapu_smu13_ops_t;

typedef struct {
    gapu_smu13_version_t version;
    bool                 no_gfxoff;      /* Clamp AllowGfxOff -> DisallowGfxOff (gapunogfxoff=1) */
    uint32_t             poll_step_us;   /* 0 => default 50 us */
    uint32_t             poll_max_iters; /* 0 => default 1000 (50 ms) */
    uint32_t             cache_ttl_us;   /* 0 => default 5000 us (5 ms) */
} gapu_smu13_config_t;

typedef struct {
    gapu_smu13_ops_t        ops;
    gapu_smu13_config_t     cfg;
    gapu_smu13_msg_table_t  msgs;
    bool                    initialized;
    bool                    smu_alive;
    uint32_t                smu_version;
    uint32_t                driver_if_version;
    bool                    gfxoff_allowed;

    /* GPU-MC VRAM driver table buffer programmed via SetDriverDramAddrHigh/Low. */
    uint64_t                driver_table_mc;
    void                   *driver_table_cpu;
    size_t                  driver_table_size;
    bool                    driver_table_ready;

    /* Cached telemetry & DPM clock tables. */
    gapu_smu13_metrics_t    metrics;
    uint64_t                metrics_ts_us;
    bool                    metrics_valid;

    gapu_smu13_dpm_clocks_t clocks;
    bool                    clocks_valid;

    uint32_t                msg_ok_count;
    uint32_t                msg_err_count;
    uint32_t                last_resp;
} gapu_smu13_ctx_t;

/* Populate static message table for SMU 13.0.5 or 13.0.8. */
void gapu_smu13_get_msg_table(gapu_smu13_version_t    version,
                              gapu_smu13_msg_table_t *out);

/* Initialize SMU 13 context with HAL callbacks and family config. */
bool gapu_smu13_init(gapu_smu13_ctx_t          *ctx,
                     const gapu_smu13_ops_t    *ops,
                     const gapu_smu13_config_t *cfg);

/* Execute a single MP1 mailbox transaction (caller must serialize). */
bool gapu_smu13_send_msg(gapu_smu13_ctx_t *ctx,
                         uint32_t          msg_id,
                         uint32_t          param,
                         uint32_t         *out_arg);

/* Probe MP1 liveness via TestMessage(0x55AA) + GetSmuVersion. */
bool gapu_smu13_probe_version(gapu_smu13_ctx_t *ctx, uint32_t *out_ver);

/* Register a 4 KiB-aligned GPU-MC VRAM driver_table buffer with MP1. */
bool gapu_smu13_set_driver_table(gapu_smu13_ctx_t *ctx,
                                 uint64_t          gpu_mc_addr,
                                 void             *cpu_ptr,
                                 size_t            size);

/* Clear driver table binding prior to releasing VRAM buffer. */
void gapu_smu13_clear_driver_table(gapu_smu13_ctx_t *ctx);

/* Refresh cached SmuMetrics_t via TransferTableSmu2Dram (rate-limited by cache_ttl_us).
 * Always populates out_metrics (using safe APU fallback if DMA transfer fails).
 */
bool gapu_smu13_get_metrics(gapu_smu13_ctx_t     *ctx,
                            bool                  force_refresh,
                            gapu_smu13_metrics_t *out_metrics);

/* Refresh cached DpmClocks_t via TransferTableSmu2Dram.
 * Always populates out_clocks (using safe APU fallback if DMA transfer fails).
 */
bool gapu_smu13_get_dpm_clocks(gapu_smu13_ctx_t        *ctx,
                               bool                     force_refresh,
                               gapu_smu13_dpm_clocks_t *out_clocks);

/* Query min/max clock bounds (MHz) for a given clock domain from DpmClocks_t. */
bool gapu_smu13_get_clock_limits(gapu_smu13_ctx_t *ctx,
                                 uint32_t          clk_id,
                                 uint32_t         *out_min_mhz,
                                 uint32_t         *out_max_mhz);

/* Query discrete DPM frequency table (MHz) for a clock domain. Returns level count. */
uint32_t gapu_smu13_get_clock_levels(gapu_smu13_ctx_t *ctx,
                                     uint32_t          clk_id,
                                     uint32_t         *out_levels_mhz,
                                     uint32_t          max_levels);

/* GFXOFF control: allow=true sends AllowGfxOff unless cfg.no_gfxoff clamps to DisallowGfxOff. */
bool gapu_smu13_gfx_off_control(gapu_smu13_ctx_t *ctx, bool allow);

/* Force DisallowGfxOff (+ DisallowZstates on 13.0.8). */
bool gapu_smu13_disallow_gfxoff_and_zstates(gapu_smu13_ctx_t *ctx);

/* VCN / JPEG power gating and VCN hard-min clock control. */
bool gapu_smu13_power_gate_vcn(gapu_smu13_ctx_t *ctx, bool gate);
bool gapu_smu13_power_gate_jpeg(gapu_smu13_ctx_t *ctx, bool gate);
bool gapu_smu13_set_vcn_min_clk_mhz(gapu_smu13_ctx_t *ctx, uint32_t mhz);

/* GFXCLK / SOCCLK / FCLK hard-min / soft-max frequency controls. */
bool gapu_smu13_set_hard_min_gfxclk(gapu_smu13_ctx_t *ctx, uint32_t mhz);
bool gapu_smu13_set_soft_max_gfxclk(gapu_smu13_ctx_t *ctx, uint32_t mhz);
bool gapu_smu13_set_hard_min_socclk(gapu_smu13_ctx_t *ctx, uint32_t mhz);
bool gapu_smu13_set_hard_min_fclk(gapu_smu13_ctx_t *ctx, uint32_t mhz);

/* Trigger Mode 2 GFX reset via GfxDeviceDriverReset. */
bool gapu_smu13_mode2_reset(gapu_smu13_ctx_t *ctx);

/* Notify MP1 prior to unload (PrepareMp1ForUnload). */
bool gapu_smu13_prepare_unload(gapu_smu13_ctx_t *ctx);

#ifdef __cplusplus
}
#endif

#endif /* GARNETAPU_SMU13_H */
