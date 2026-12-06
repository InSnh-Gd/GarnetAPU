/* SPDX-License-Identifier: MIT */
#ifndef GARNETAPU_DCN_ADV_H
#define GARNETAPU_DCN_ADV_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gapu_dcn.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. VESA DSC 1.2a 128-byte PPS & RC Parameter Calculator
 * ========================================================================= */
#define GAPU_DSC_PPS_SIZE          128u
#define GAPU_DSC_NUM_BUF_RANGES    15u
#define GAPU_DSC_NUM_BUF_THRESH    14u

typedef struct {
    uint16_t pic_width;
    uint16_t pic_height;
    uint8_t  bpc;              /* 8, 10, or 12 */
    uint16_t target_bpp_x16;   /* Fixed-point 4-bit frac (e.g. 128=8.0bpp, 160=10.0bpp, 192=12.0bpp) */
    uint8_t  slice_count;      /* 0 = auto (1, 2, 4, or 8 dividing pic_width) */
    uint16_t slice_height;     /* 0 = auto (dividing pic_height, typically 108 or 128) */
    bool     native_422;
    bool     native_420;
    bool     block_pred_enable;
} gapu_dsc_input_t;

typedef struct {
    uint8_t range_min_qp;
    uint8_t range_max_qp;
    int8_t  range_bpg_offset;  /* signed 6-bit [-32..31] */
} gapu_dsc_rc_range_t;

typedef struct {
    uint8_t             dsc_version_major;
    uint8_t             dsc_version_minor;
    uint8_t             bpc;
    uint8_t             linebuf_depth;
    bool                block_pred_enable;
    bool                convert_rgb;
    bool                simple_422;
    bool                vbr_enable;
    bool                native_422;
    bool                native_420;
    uint16_t            bits_per_pixel_x16;
    uint16_t            pic_width;
    uint16_t            pic_height;
    uint8_t             slice_count;
    uint16_t            slice_width;
    uint16_t            slice_height;
    uint16_t            chunk_size;
    uint16_t            initial_xmit_delay;
    uint16_t            initial_dec_delay;
    uint8_t             initial_scale_value;
    uint16_t            scale_increment_interval;
    uint16_t            scale_decrement_interval;
    uint8_t             first_line_bpg_offset;
    uint16_t            nfl_bpg_offset;
    uint16_t            slice_bpg_offset;
    uint16_t            initial_offset;
    uint16_t            final_offset;
    uint8_t             flatness_min_qp;
    uint8_t             flatness_max_qp;
    uint16_t            rc_model_size;
    uint8_t             rc_edge_factor;
    uint8_t             rc_quant_incr_limit0;
    uint8_t             rc_quant_incr_limit1;
    uint8_t             rc_tgt_offset_hi;
    uint8_t             rc_tgt_offset_lo;
    uint8_t             rc_buf_thresh[GAPU_DSC_NUM_BUF_THRESH];
    gapu_dsc_rc_range_t rc_range_params[GAPU_DSC_NUM_BUF_RANGES];
} gapu_dsc_config_t;

bool gapu_dsc_calc_params(const gapu_dsc_input_t *in, gapu_dsc_config_t *out);
bool gapu_dsc_build_pps(const gapu_dsc_config_t *cfg, uint8_t out_pps[GAPU_DSC_PPS_SIZE]);
bool gapu_dsc_pack_dcn_pps_regs(const uint8_t pps[GAPU_DSC_PPS_SIZE],
                                uint32_t      out_regs[GAPU_DCN_DSC_PPS_REG_COUNT]);

/* =========================================================================
 * 2. HDMI 2.1 FRL Link Rate/Lane Selector & SCDC Register Table
 * ========================================================================= */
#define GAPU_SCDC_I2C_ADDR         0x54u
#define GAPU_SCDC_SOURCE_VERSION   0x02u
#define GAPU_SCDC_UPDATE_0         0x10u
#define GAPU_SCDC_TMDS_CONFIG      0x20u
#define GAPU_SCDC_CONFIG_0         0x30u
#define GAPU_SCDC_CONFIG_1         0x31u
#define GAPU_SCDC_STATUS_FLAGS_0   0x40u
#define GAPU_SCDC_STATUS_FLAGS_1   0x41u
#define GAPU_SCDC_MAX_WRITES       8u

typedef struct {
    uint32_t pixel_clock_khz;
    uint8_t  bpc;              /* 8, 10, or 12 */
    uint8_t  max_sink_frl_rate;/* 1..6 per HDMI 2.1 Forum VSDB */
    uint8_t  max_ffe_levels;   /* 0..3 */
    bool     dsc_allowed;
    uint16_t dsc_bpp_x16;      /* Target compressed bpp if DSC needed (e.g. 128=8bpp) */
} gapu_frl_mode_req_t;

typedef struct {
    uint8_t  frl_rate;         /* 1..6 */
    uint8_t  lane_rate_gbps;   /* 3, 6, 8, 10, or 12 */
    uint8_t  lane_count;       /* 3 or 4 */
    uint8_t  ffe_levels;       /* 0..3 */
    bool     requires_dsc;
    uint32_t required_mbps;
    uint32_t effective_mbps;   /* Usable payload Mbps after 16b/18b + FRL overhead */
    uint32_t margin_permille;  /* Spare bandwidth headroom in 0.1% units */
} gapu_frl_config_t;

typedef struct {
    uint8_t reg;
    uint8_t val;
} gapu_scdc_write_t;

bool gapu_frl_select_config(const gapu_frl_mode_req_t *req, gapu_frl_config_t *out);
bool gapu_frl_build_scdc_table(const gapu_frl_config_t *cfg,
                               gapu_scdc_write_t       *out_writes,
                               size_t                   max_writes,
                               size_t                  *out_count);

/* =========================================================================
 * 3. DP 1.4 CR + Channel EQ Link-Training State Machine (DPCD 0x100..0x207)
 * ========================================================================= */
#define GAPU_DPCD_DPCD_REV             0x0000u
#define GAPU_DPCD_MAX_LINK_RATE        0x0001u
#define GAPU_DPCD_MAX_LANE_COUNT       0x0002u
#define GAPU_DPCD_MAX_DOWNSPREAD       0x0003u
#define GAPU_DPCD_DSC_ENABLE           0x00160u
#define GAPU_DPCD_LINK_BW_SET          0x0100u
#define GAPU_DPCD_LANE_COUNT_SET       0x0101u
#define GAPU_DPCD_TRAINING_PATTERN_SET 0x0102u
#define GAPU_DPCD_TRAINING_LANE0_SET   0x0103u
#define GAPU_DPCD_LANE0_1_STATUS       0x0202u
#define GAPU_DPCD_LANE_ALIGN_STATUS    0x0204u
#define GAPU_DPCD_ADJUST_REQ_LANE0_1   0x0206u

#define GAPU_DP_RATE_RBR               0x06u /* 1.62 Gbps */
#define GAPU_DP_RATE_HBR               0x0Au /* 2.70 Gbps */
#define GAPU_DP_RATE_HBR2              0x14u /* 5.40 Gbps */
#define GAPU_DP_RATE_HBR3              0x1Eu /* 8.10 Gbps */

#define GAPU_DP_TPS_DISABLE            0x00u
#define GAPU_DP_TPS1                   0x01u
#define GAPU_DP_TPS2                   0x02u
#define GAPU_DP_TPS3                   0x03u
#define GAPU_DP_TPS4                   0x07u

typedef enum {
    GAPU_DP_LT_INIT = 0,
    GAPU_DP_LT_CR,
    GAPU_DP_LT_EQ,
    GAPU_DP_LT_DONE,
    GAPU_DP_LT_FAILED,
} gapu_dp_lt_phase_t;

typedef struct {
    gapu_dp_lt_phase_t phase;
    uint8_t            link_rate;        /* GAPU_DP_RATE_* */
    uint8_t            lane_count;       /* 1, 2, or 4 */
    bool               tps3_supported;
    bool               tps4_supported;
    bool               enhanced_framing;
    uint8_t            voltage_swing[4]; /* 0..3 */
    uint8_t            pre_emphasis[4];  /* 0..3 */
    uint8_t            cr_same_v_count;
    uint8_t            cr_total_tries;
    uint8_t            eq_tries;
    uint8_t            total_steps;
} gapu_dp_lt_state_t;

typedef struct {
    gapu_dp_lt_phase_t next_phase;
    uint8_t            training_pattern; /* GAPU_DP_TPS* */
    uint8_t            dpcd_100_106[7];  /* 0x100..0x106 to write via AUX */
    uint32_t           wait_us;          /* CR: 100us, EQ: 400us */
    bool               write_link_cfg;   /* Write 0x100..0x101 */
    bool               write_tps;        /* Write 0x102 */
    bool               write_lanes;      /* Write 0x103..0x106 */
} gapu_dp_lt_action_t;

bool gapu_dp_lt_init(gapu_dp_lt_state_t *st,
                     uint8_t             max_rate,
                     uint8_t             lane_count,
                     bool                tps3_supported,
                     bool                tps4_supported,
                     bool                enhanced_framing);

/*
 * Advance DP 1.4 link training by one bounded step.
 * On the initial step (st->phase == GAPU_DP_LT_INIT), dpcd_202_207 may be NULL.
 * On CR/EQ steps, dpcd_202_207 holds DPCD 0x202..0x207 read from sink.
 */
bool gapu_dp_lt_step(gapu_dp_lt_state_t  *st,
                     const uint8_t        dpcd_202_207[6],
                     gapu_dp_lt_action_t *out_action);

/* =========================================================================
 * 4. HDAU / Azalia ELD v2 Packet Builder
 * ========================================================================= */
#define GAPU_ELD_MAX_SIZE          128u
#define GAPU_ELD_CONN_HDMI         0u
#define GAPU_ELD_CONN_DP           1u

bool gapu_hdau_build_eld_v2(const gapu_dcn_edid_info_t *edid,
                            uint64_t                    port_id,
                            uint8_t                     conn_type,
                            uint8_t                     out_eld[GAPU_ELD_MAX_SIZE],
                            size_t                     *out_len);

#ifdef __cplusplus
}
#endif

#endif /* GARNETAPU_DCN_ADV_H */
