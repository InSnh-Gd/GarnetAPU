/* SPDX-License-Identifier: MIT */
#include "gapu_dcn_adv.h"

#include <string.h>

/* =========================================================================
 * 1. VESA DSC 1.2a PPS & RC Parameter Calculator
 * ========================================================================= */

static const uint8_t kDscRcBufThresh[GAPU_DSC_NUM_BUF_THRESH] = {
    14u, 28u, 42u, 56u, 70u, 84u, 98u, 105u, 112u, 119u, 121u, 123u, 125u, 126u
};

/* Standard VESA DSC 1.2a 8-bpc @ 8-bpp RC range parameters (Table E-4) */
static const gapu_dsc_rc_range_t kDscRcRange8bpc8bpp[GAPU_DSC_NUM_BUF_RANGES] = {
    {  0u,  4u,   2 }, {  0u,  4u,   0 }, {  1u,  5u,   0 }, {  1u,  6u,  -2 },
    {  3u,  7u,  -4 }, {  3u,  7u,  -6 }, {  3u,  7u,  -8 }, {  3u,  8u,  -8 },
    {  3u,  9u,  -8 }, {  3u, 10u, -10 }, {  5u, 11u, -10 }, {  5u, 12u, -12 },
    {  5u, 13u, -12 }, {  7u, 13u, -12 }, { 13u, 15u, -12 },
};

/* Standard VESA DSC 1.2a 8-bpc @ 12-bpp RC range parameters */
static const gapu_dsc_rc_range_t kDscRcRange8bpc12bpp[GAPU_DSC_NUM_BUF_RANGES] = {
    {  0u,  2u,   2 }, {  0u,  4u,   0 }, {  1u,  5u,   0 }, {  1u,  6u,  -2 },
    {  3u,  7u,  -4 }, {  3u,  7u,  -6 }, {  3u,  7u,  -8 }, {  3u,  8u,  -8 },
    {  3u,  9u,  -8 }, {  3u, 10u, -10 }, {  5u, 11u, -10 }, {  5u, 12u, -12 },
    {  5u, 13u, -12 }, {  7u, 13u, -12 }, { 13u, 15u, -12 },
};

static uint32_t div_ceil_u32(uint32_t a, uint32_t b) {
    return (a + b - 1u) / b;
}

bool gapu_dsc_calc_params(const gapu_dsc_input_t *in, gapu_dsc_config_t *out) {
    if (in == NULL || out == NULL) {
        return false;
    }
    if (in->pic_width < 256u || in->pic_height < 128u ||
        in->pic_width > 16384u || in->pic_height > 16384u) {
        return false;
    }
    if (in->bpc != 8u && in->bpc != 10u && in->bpc != 12u) {
        return false;
    }
    /* DSC 1.2a valid bpp: [8.0..24.0] in 1/16 steps (128..384) */
    if (in->target_bpp_x16 < 128u || in->target_bpp_x16 > 384u) {
        return false;
    }

    uint8_t slices = in->slice_count;
    if (slices == 0u) {
        if (in->pic_width >= 5120u && (in->pic_width % 8u) == 0u) {
            slices = 8u;
        } else if (in->pic_width >= 3840u && (in->pic_width % 4u) == 0u) {
            slices = 4u;
        } else if (in->pic_width >= 1920u && (in->pic_width % 2u) == 0u) {
            slices = 2u;
        } else {
            slices = 1u;
        }
    }
    if ((slices != 1u && slices != 2u && slices != 4u && slices != 8u) ||
        (in->pic_width % slices) != 0u) {
        return false;
    }

    uint16_t slice_w = (uint16_t)(in->pic_width / slices);
    if (slice_w < 64u) {
        return false;
    }

    uint16_t slice_h = in->slice_height;
    if (slice_h == 0u) {
        if ((in->pic_height % 108u) == 0u) {
            slice_h = 108u;
        } else if ((in->pic_height % 128u) == 0u) {
            slice_h = 128u;
        } else if ((in->pic_height % 64u) == 0u) {
            slice_h = 64u;
        } else if ((in->pic_height % 16u) == 0u) {
            slice_h = 16u;
        } else if ((in->pic_height % 8u) == 0u) {
            slice_h = 8u;
        } else {
            slice_h = in->pic_height;
        }
    }
    if (slice_h < 8u || (in->pic_height % slice_h) != 0u) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    out->dsc_version_major  = 1u;
    out->dsc_version_minor  = 2u;
    out->bpc                = in->bpc;
    out->linebuf_depth      = (uint8_t)(in->bpc + 1u);
    if (out->linebuf_depth > 13u) {
        out->linebuf_depth = 13u;
    }
    out->block_pred_enable  = in->block_pred_enable;
    out->convert_rgb        = !(in->native_422 || in->native_420);
    out->native_422         = in->native_422;
    out->native_420         = in->native_420;
    out->bits_per_pixel_x16 = in->target_bpp_x16;
    out->pic_width          = in->pic_width;
    out->pic_height         = in->pic_height;
    out->slice_count        = slices;
    out->slice_width        = slice_w;
    out->slice_height       = slice_h;

    /* chunk_size = ceil(slice_width * bpp / 8) = ceil(slice_width * bpp_x16 / 128) */
    uint32_t chunk_sz = div_ceil_u32((uint32_t)slice_w * (uint32_t)in->target_bpp_x16, 128u);
    if (chunk_sz == 0u || chunk_sz > 0xFFFFu) {
        return false;
    }
    out->chunk_size = (uint16_t)chunk_sz;

    out->rc_model_size  = 8192u;
    out->rc_edge_factor = 6u;
    out->rc_tgt_offset_hi = 3u;
    out->rc_tgt_offset_lo = 3u;

    /* Select initial_xmit_delay and initial_offset per DSC 1.2a Table E-2 */
    uint32_t bpp_int = (uint32_t)in->target_bpp_x16 >> 4;
    if (bpp_int >= 12u) {
        out->initial_xmit_delay = 341u;
        out->initial_offset     = 2048u;
    } else if (bpp_int >= 10u) {
        out->initial_xmit_delay = 410u;
        out->initial_offset     = 5632u;
    } else {
        out->initial_xmit_delay = 512u;
        out->initial_offset     = 6144u;
    }

    uint32_t hrd_delay = (uint32_t)out->initial_xmit_delay +
                         div_ceil_u32((uint32_t)out->initial_xmit_delay * 16u, in->target_bpp_x16);
    if (hrd_delay <= out->initial_xmit_delay) {
        out->initial_dec_delay = 526u;
    } else {
        /* Standard DSC 1.2a mux word size = 48 bits for 8/10 bpc, 64 bits for 12 bpc */
        uint32_t mux_word = (in->bpc == 12u) ? 64u : 48u;
        uint32_t min_rate_buf = ((uint32_t)out->rc_model_size - out->initial_offset) +
                                (uint32_t)div_ceil_u32((uint32_t)out->initial_xmit_delay *
                                                       in->target_bpp_x16, 16u) +
                                (3u * mux_word);
        uint32_t dec_delay = div_ceil_u32(min_rate_buf * 16u, in->target_bpp_x16) -
                             out->initial_xmit_delay;
        out->initial_dec_delay = (uint16_t)(dec_delay > 0xFFFFu ? 0xFFFFu : dec_delay);
    }

    /* initial_scale_value = floor(8 * rc_model_size / (rc_model_size - initial_offset)) */
    uint32_t rc_avail = (uint32_t)out->rc_model_size - (uint32_t)out->initial_offset;
    out->initial_scale_value = (uint8_t)((8u * (uint32_t)out->rc_model_size) / rc_avail);
    if (out->initial_scale_value < 8u) {
        out->initial_scale_value = 8u;
    }

    out->first_line_bpg_offset = (slice_h >= 8u) ? 12u : 15u;

    /* groups_per_line = ceil(slice_width / 3) */
    uint32_t groups_per_line = div_ceil_u32((uint32_t)slice_w, 3u);
    uint32_t groups_total = groups_per_line * (uint32_t)slice_h;
    uint32_t num_extra_mux_bits = (in->bpc == 12u) ? 190u : 142u;
    uint32_t slice_bits = 8u * (uint32_t)out->chunk_size * (uint32_t)slice_h;
    while (num_extra_mux_bits > 0u && ((slice_bits - num_extra_mux_bits) % 48u) != 0u) {
        num_extra_mux_bits--;
    }

    uint32_t final_off = (uint32_t)out->rc_model_size -
                         (((uint32_t)out->initial_xmit_delay * (uint32_t)in->target_bpp_x16 + 8u) >> 4) +
                         num_extra_mux_bits;
    out->final_offset = (uint16_t)(final_off > 0xFFFFu ? 0xFFFFu : final_off);

    uint32_t nfl_bpg = div_ceil_u32((uint32_t)out->first_line_bpg_offset << 11,
                                    (uint32_t)(slice_h - 1u));
    out->nfl_bpg_offset = (uint16_t)(nfl_bpg > 0xFFFFu ? 0xFFFFu : nfl_bpg);

    uint32_t slice_bpg = div_ceil_u32(((uint32_t)out->rc_model_size - (uint32_t)out->initial_offset +
                                       num_extra_mux_bits) << 11,
                                      groups_total);
    out->slice_bpg_offset = (uint16_t)(slice_bpg > 0xFFFFu ? 0xFFFFu : slice_bpg);

    uint32_t scale_dec = (out->initial_scale_value > 8u)
        ? (groups_per_line / (uint32_t)(out->initial_scale_value - 8u))
        : 4095u;
    if (scale_dec == 0u) scale_dec = 1u;
    if (scale_dec > 4095u) scale_dec = 4095u;
    out->scale_decrement_interval = (uint16_t)scale_dec;

    uint32_t final_scale = (out->rc_model_size > out->final_offset)
        ? ((8u * (uint32_t)out->rc_model_size) / ((uint32_t)out->rc_model_size - out->final_offset))
        : 8u;
    if (final_scale > 9u && (out->nfl_bpg_offset + out->slice_bpg_offset) > 0u) {
        uint32_t num = ((uint32_t)out->final_offset << 11) /
                       ((uint32_t)out->nfl_bpg_offset + (uint32_t)out->slice_bpg_offset);
        uint32_t den = (final_scale - 9u);
        uint32_t inc = (num / den);
        out->scale_increment_interval = (uint16_t)(inc > 0xFFFFu ? 0xFFFFu : inc);
    } else {
        out->scale_increment_interval = 0u;
    }

    uint8_t qp_bpc_mod = (uint8_t)(2u * (in->bpc - 8u));
    out->flatness_min_qp      = (uint8_t)(3u + qp_bpc_mod);
    out->flatness_max_qp      = (uint8_t)(12u + qp_bpc_mod);
    out->rc_quant_incr_limit0 = (uint8_t)(11u + qp_bpc_mod);
    out->rc_quant_incr_limit1 = (uint8_t)(11u + qp_bpc_mod);

    memcpy(out->rc_buf_thresh, kDscRcBufThresh, sizeof(kDscRcBufThresh));
    const gapu_dsc_rc_range_t *base_tbl = (bpp_int >= 12u) ? kDscRcRange8bpc12bpp : kDscRcRange8bpc8bpp;
    for (size_t i = 0u; i < GAPU_DSC_NUM_BUF_RANGES; ++i) {
        out->rc_range_params[i].range_min_qp     = (uint8_t)(base_tbl[i].range_min_qp + qp_bpc_mod);
        out->rc_range_params[i].range_max_qp     = (uint8_t)(base_tbl[i].range_max_qp + qp_bpc_mod);
        out->rc_range_params[i].range_bpg_offset = base_tbl[i].range_bpg_offset;
    }
    return true;
}

static void put_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)((v >> 8) & 0xFFu);
    p[1] = (uint8_t)(v & 0xFFu);
}

bool gapu_dsc_build_pps(const gapu_dsc_config_t *cfg, uint8_t out_pps[GAPU_DSC_PPS_SIZE]) {
    if (cfg == NULL || out_pps == NULL || cfg->pic_width == 0u || cfg->pic_height == 0u) {
        return false;
    }
    memset(out_pps, 0, GAPU_DSC_PPS_SIZE);

    out_pps[0] = (uint8_t)(((cfg->dsc_version_major & 0x0Fu) << 4) |
                           (cfg->dsc_version_minor & 0x0Fu));
    out_pps[1] = 0u; /* pps_identifier */
    out_pps[2] = 0u;
    out_pps[3] = (uint8_t)(((cfg->bpc & 0x0Fu) << 4) | (cfg->linebuf_depth & 0x0Fu));
    out_pps[4] = (uint8_t)((cfg->block_pred_enable ? 0x20u : 0u) |
                           (cfg->convert_rgb       ? 0x10u : 0u) |
                           (cfg->simple_422        ? 0x08u : 0u) |
                           (cfg->vbr_enable        ? 0x04u : 0u) |
                           ((cfg->bits_per_pixel_x16 >> 8) & 0x03u));
    out_pps[5] = (uint8_t)(cfg->bits_per_pixel_x16 & 0xFFu);

    put_be16(out_pps + 6u,  cfg->pic_height);
    put_be16(out_pps + 8u,  cfg->pic_width);
    put_be16(out_pps + 10u, cfg->slice_height);
    put_be16(out_pps + 12u, cfg->slice_width);
    put_be16(out_pps + 14u, cfg->chunk_size);

    out_pps[16] = (uint8_t)((cfg->initial_xmit_delay >> 8) & 0x03u);
    out_pps[17] = (uint8_t)(cfg->initial_xmit_delay & 0xFFu);
    put_be16(out_pps + 18u, cfg->initial_dec_delay);
    out_pps[20] = 0u;
    out_pps[21] = (uint8_t)(cfg->initial_scale_value & 0x3Fu);
    put_be16(out_pps + 22u, cfg->scale_increment_interval);
    out_pps[24] = (uint8_t)((cfg->scale_decrement_interval >> 8) & 0x0Fu);
    out_pps[25] = (uint8_t)(cfg->scale_decrement_interval & 0xFFu);
    out_pps[26] = 0u;
    out_pps[27] = (uint8_t)(cfg->first_line_bpg_offset & 0x1Fu);
    put_be16(out_pps + 28u, cfg->nfl_bpg_offset);
    put_be16(out_pps + 30u, cfg->slice_bpg_offset);
    put_be16(out_pps + 32u, cfg->initial_offset);
    put_be16(out_pps + 34u, cfg->final_offset);
    out_pps[36] = (uint8_t)(cfg->flatness_min_qp & 0x1Fu);
    out_pps[37] = (uint8_t)(cfg->flatness_max_qp & 0x1Fu);
    put_be16(out_pps + 38u, cfg->rc_model_size);
    out_pps[40] = (uint8_t)(cfg->rc_edge_factor & 0x0Fu);
    out_pps[41] = (uint8_t)(cfg->rc_quant_incr_limit0 & 0x1Fu);
    out_pps[42] = (uint8_t)(cfg->rc_quant_incr_limit1 & 0x1Fu);
    out_pps[43] = (uint8_t)(((cfg->rc_tgt_offset_hi & 0x0Fu) << 4) |
                            (cfg->rc_tgt_offset_lo & 0x0Fu));

    for (size_t i = 0u; i < GAPU_DSC_NUM_BUF_THRESH; ++i) {
        out_pps[44u + i] = cfg->rc_buf_thresh[i];
    }

    for (size_t i = 0u; i < GAPU_DSC_NUM_BUF_RANGES; ++i) {
        uint16_t min_qp = (uint16_t)(cfg->rc_range_params[i].range_min_qp & 0x1Fu);
        uint16_t max_qp = (uint16_t)(cfg->rc_range_params[i].range_max_qp & 0x1Fu);
        uint16_t bpg_u6 = (uint16_t)((uint8_t)cfg->rc_range_params[i].range_bpg_offset & 0x3Fu);
        uint16_t packed = (uint16_t)((min_qp << 11) | (max_qp << 6) | bpg_u6);
        put_be16(out_pps + 58u + i * 2u, packed);
    }

    out_pps[88] = (uint8_t)((cfg->native_420 ? 0x02u : 0u) |
                            (cfg->native_422 ? 0x01u : 0u));
    return true;
}

bool gapu_dsc_pack_dcn_pps_regs(const uint8_t pps[GAPU_DSC_PPS_SIZE],
                                uint32_t      out_regs[GAPU_DCN_DSC_PPS_REG_COUNT]) {
    if (pps == NULL || out_regs == NULL) {
        return false;
    }
    /* Pack PPS bytes 0..91 into 23 little-endian 32-bit DSCC_PPS_CONFIG0..22 registers */
    for (uint32_t i = 0u; i < GAPU_DCN_DSC_PPS_REG_COUNT; ++i) {
        size_t off = (size_t)i * 4u;
        out_regs[i] = (uint32_t)pps[off] |
                      ((uint32_t)pps[off + 1u] << 8) |
                      ((uint32_t)pps[off + 2u] << 16) |
                      ((uint32_t)pps[off + 3u] << 24);
    }
    return true;
}

/* =========================================================================
 * 2. HDMI 2.1 FRL Link Rate/Lane Selector & SCDC Table
 * ========================================================================= */

typedef struct {
    uint8_t  frl_rate;
    uint8_t  lane_rate_gbps;
    uint8_t  lane_count;
    uint32_t effective_mbps; /* raw_mbps * (16/18) * 0.96 (16b/18b + RS-FEC/superblock) */
} gapu_frl_tier_t;

static const gapu_frl_tier_t kFrlTiers[6] = {
    { 1u,  3u, 3u,  7680u }, /*  9 Gbps * 16/18 * 0.96 */
    { 2u,  6u, 3u, 15360u }, /* 18 Gbps */
    { 3u,  6u, 4u, 20480u }, /* 24 Gbps */
    { 4u,  8u, 4u, 27306u }, /* 32 Gbps */
    { 5u, 10u, 4u, 34133u }, /* 40 Gbps */
    { 6u, 12u, 4u, 40960u }, /* 48 Gbps */
};

static bool pick_frl_tier(uint32_t           req_mbps,
                          uint8_t            max_sink_rate,
                          uint8_t            ffe_levels,
                          bool               dsc_used,
                          gapu_frl_config_t *out) {
    /* Enforce at least 3% (30 permille) bandwidth margin */
    uint64_t min_eff = ((uint64_t)req_mbps * 1030ULL + 999ULL) / 1000ULL;
    for (size_t i = 0u; i < 6u; ++i) {
        if (kFrlTiers[i].frl_rate > max_sink_rate) {
            break;
        }
        if ((uint64_t)kFrlTiers[i].effective_mbps >= min_eff) {
            memset(out, 0, sizeof(*out));
            out->frl_rate        = kFrlTiers[i].frl_rate;
            out->lane_rate_gbps  = kFrlTiers[i].lane_rate_gbps;
            out->lane_count      = kFrlTiers[i].lane_count;
            out->ffe_levels      = (ffe_levels > 3u) ? 3u : ffe_levels;
            out->requires_dsc    = dsc_used;
            out->required_mbps   = req_mbps;
            out->effective_mbps  = kFrlTiers[i].effective_mbps;
            out->margin_permille = (uint32_t)(((uint64_t)(kFrlTiers[i].effective_mbps - req_mbps) * 1000ULL) /
                                              (uint64_t)kFrlTiers[i].effective_mbps);
            return true;
        }
    }
    return false;
}

bool gapu_frl_select_config(const gapu_frl_mode_req_t *req, gapu_frl_config_t *out) {
    if (req == NULL || out == NULL || req->pixel_clock_khz == 0u ||
        req->max_sink_frl_rate == 0u || req->max_sink_frl_rate > 6u) {
        return false;
    }
    if (req->bpc != 8u && req->bpc != 10u && req->bpc != 12u) {
        return false;
    }

    uint64_t uncomp_mbps = ((uint64_t)req->pixel_clock_khz * (uint64_t)(req->bpc * 3u) + 999ULL) / 1000ULL;
    if (uncomp_mbps == 0u || uncomp_mbps > UINT32_MAX) {
        return false;
    }

    if (pick_frl_tier((uint32_t)uncomp_mbps, req->max_sink_frl_rate,
                      req->max_ffe_levels, false, out)) {
        return true;
    }

    if (req->dsc_allowed) {
        uint16_t bpp_x16 = (req->dsc_bpp_x16 >= 128u && req->dsc_bpp_x16 <= 384u)
            ? req->dsc_bpp_x16
            : 128u; /* Default 8.0 bpp DSC */
        uint64_t dsc_mbps = ((uint64_t)req->pixel_clock_khz * (uint64_t)bpp_x16 + 15999ULL) / 16000ULL;
        if (dsc_mbps > 0u && dsc_mbps <= UINT32_MAX &&
            pick_frl_tier((uint32_t)dsc_mbps, req->max_sink_frl_rate,
                          req->max_ffe_levels, true, out)) {
            return true;
        }
    }
    return false;
}

bool gapu_frl_build_scdc_table(const gapu_frl_config_t *cfg,
                               gapu_scdc_write_t       *out_writes,
                               size_t                   max_writes,
                               size_t                  *out_count) {
    if (cfg == NULL || out_writes == NULL || out_count == NULL ||
        cfg->frl_rate < 1u || cfg->frl_rate > 6u || max_writes < 5u) {
        return false;
    }
    out_writes[0].reg = GAPU_SCDC_SOURCE_VERSION;
    out_writes[0].val = 0x01u;
    out_writes[1].reg = GAPU_SCDC_TMDS_CONFIG;
    out_writes[1].val = 0x00u; /* Disable TMDS scrambler when switching to FRL */
    out_writes[2].reg = GAPU_SCDC_CONFIG_0;
    out_writes[2].val = 0x00u;
    out_writes[3].reg = GAPU_SCDC_CONFIG_1;
    out_writes[3].val = (uint8_t)(((cfg->ffe_levels & 0x0Fu) << 4) | (cfg->frl_rate & 0x0Fu));
    out_writes[4].reg = GAPU_SCDC_UPDATE_0;
    out_writes[4].val = 0x30u; /* Clear FRL_start (bit 4) & FLT_update (bit 5) */
    *out_count = 5u;
    return true;
}

/* =========================================================================
 * 3. DP 1.4 CR + Channel EQ Link-Training State Machine
 * ========================================================================= */

static bool valid_dp_rate(uint8_t rate) {
    return rate == GAPU_DP_RATE_RBR || rate == GAPU_DP_RATE_HBR ||
           rate == GAPU_DP_RATE_HBR2 || rate == GAPU_DP_RATE_HBR3;
}

static uint8_t step_down_dp_rate(uint8_t rate) {
    switch (rate) {
    case GAPU_DP_RATE_HBR3: return GAPU_DP_RATE_HBR2;
    case GAPU_DP_RATE_HBR2: return GAPU_DP_RATE_HBR;
    case GAPU_DP_RATE_HBR:  return GAPU_DP_RATE_RBR;
    default:                return 0u;
    }
}

static uint8_t select_eq_tps(const gapu_dp_lt_state_t *st) {
    if (st->tps4_supported && st->link_rate >= GAPU_DP_RATE_HBR3) {
        return GAPU_DP_TPS4;
    }
    if (st->tps3_supported && st->link_rate >= GAPU_DP_RATE_HBR2) {
        return GAPU_DP_TPS3;
    }
    return GAPU_DP_TPS2;
}

static uint8_t encode_lane_set(uint8_t swing, uint8_t pre) {
    uint8_t v = (uint8_t)(swing & 0x03u);
    uint8_t p = (uint8_t)(pre & 0x03u);
    if (v + p > 3u) {
        p = (uint8_t)(3u - v);
    }
    uint8_t byte = (uint8_t)(v | (p << 3));
    if (v == 3u) byte |= 0x04u; /* MAX_SWING_REACHED */
    if (p == 3u) byte |= 0x20u; /* MAX_PRE-EMPHASIS_REACHED */
    return byte;
}

static void fill_dpcd_100_106(const gapu_dp_lt_state_t *st,
                              uint8_t                   tps,
                              gapu_dp_lt_action_t      *act) {
    act->training_pattern = tps;
    act->dpcd_100_106[0]  = st->link_rate;
    act->dpcd_100_106[1]  = (uint8_t)((st->lane_count & 0x1Fu) |
                                      (st->enhanced_framing ? 0x80u : 0u));
    /* Bit 5 disables scrambling for TPS1/TPS2/TPS3 (TPS4 keeps scrambling enabled) */
    uint8_t scram_dis = (tps == GAPU_DP_TPS1 || tps == GAPU_DP_TPS2 || tps == GAPU_DP_TPS3)
        ? 0x20u : 0x00u;
    act->dpcd_100_106[2] = (uint8_t)((tps & 0x0Fu) | scram_dis);
    for (uint8_t i = 0u; i < 4u; ++i) {
        act->dpcd_100_106[3u + i] = (i < st->lane_count)
            ? encode_lane_set(st->voltage_swing[i], st->pre_emphasis[i])
            : 0u;
    }
}

static bool all_lanes_cr_done(const uint8_t dpcd_202_207[6], uint8_t lanes) {
    for (uint8_t i = 0u; i < lanes; ++i) {
        uint8_t b = dpcd_202_207[i / 2u];
        uint8_t nibble = (uint8_t)((i & 1u) ? (b >> 4) : (b & 0x0Fu));
        if ((nibble & 0x01u) == 0u) {
            return false;
        }
    }
    return true;
}

static bool all_lanes_eq_done(const uint8_t dpcd_202_207[6], uint8_t lanes) {
    /* DPCD 0x204 bit 0 = INTERLANE_ALIGN_DONE */
    if ((dpcd_202_207[2] & 0x01u) == 0u) {
        return false;
    }
    for (uint8_t i = 0u; i < lanes; ++i) {
        uint8_t b = dpcd_202_207[i / 2u];
        uint8_t nibble = (uint8_t)((i & 1u) ? (b >> 4) : (b & 0x0Fu));
        /* Bit 0=CR_DONE, Bit 1=EQ_DONE, Bit 2=SYMBOL_LOCKED */
        if ((nibble & 0x07u) != 0x07u) {
            return false;
        }
    }
    return true;
}

static bool apply_adjust_request(gapu_dp_lt_state_t *st, const uint8_t dpcd_202_207[6]) {
    bool same_v = true;
    for (uint8_t i = 0u; i < st->lane_count; ++i) {
        uint8_t adj = dpcd_202_207[4u + (i / 2u)];
        uint8_t nib = (uint8_t)((i & 1u) ? (adj >> 4) : (adj & 0x0Fu));
        uint8_t req_v = (uint8_t)(nib & 0x03u);
        uint8_t req_p = (uint8_t)((nib >> 2) & 0x03u);
        if (req_v + req_p > 3u) {
            req_p = (uint8_t)(3u - req_v);
        }
        if (req_v != st->voltage_swing[i]) {
            same_v = false;
        }
        st->voltage_swing[i] = req_v;
        st->pre_emphasis[i]  = req_p;
    }
    return same_v;
}

static bool fallback_lower_rate(gapu_dp_lt_state_t *st, gapu_dp_lt_action_t *act) {
    uint8_t next_rate = step_down_dp_rate(st->link_rate);
    if (next_rate == 0u) {
        st->phase = GAPU_DP_LT_FAILED;
        fill_dpcd_100_106(st, GAPU_DP_TPS_DISABLE, act);
        act->next_phase = GAPU_DP_LT_FAILED;
        act->write_tps  = true;
        return true;
    }
    st->link_rate       = next_rate;
    st->phase           = GAPU_DP_LT_CR;
    st->cr_same_v_count = 0u;
    st->cr_total_tries  = 0u;
    st->eq_tries        = 0u;
    memset(st->voltage_swing, 0, sizeof(st->voltage_swing));
    memset(st->pre_emphasis, 0, sizeof(st->pre_emphasis));
    fill_dpcd_100_106(st, GAPU_DP_TPS1, act);
    act->next_phase     = GAPU_DP_LT_CR;
    act->wait_us        = 100u;
    act->write_link_cfg = true;
    act->write_tps      = true;
    act->write_lanes    = true;
    return true;
}

bool gapu_dp_lt_init(gapu_dp_lt_state_t *st,
                     uint8_t             max_rate,
                     uint8_t             lane_count,
                     bool                tps3_supported,
                     bool                tps4_supported,
                     bool                enhanced_framing) {
    if (st == NULL || !valid_dp_rate(max_rate) ||
        (lane_count != 1u && lane_count != 2u && lane_count != 4u)) {
        return false;
    }
    memset(st, 0, sizeof(*st));
    st->phase            = GAPU_DP_LT_INIT;
    st->link_rate        = max_rate;
    st->lane_count       = lane_count;
    st->tps3_supported   = tps3_supported;
    st->tps4_supported   = tps4_supported;
    st->enhanced_framing = enhanced_framing;
    return true;
}

bool gapu_dp_lt_step(gapu_dp_lt_state_t  *st,
                     const uint8_t        dpcd_202_207[6],
                     gapu_dp_lt_action_t *out_action) {
    if (st == NULL || out_action == NULL) {
        return false;
    }
    memset(out_action, 0, sizeof(*out_action));

    if (st->phase == GAPU_DP_LT_DONE || st->phase == GAPU_DP_LT_FAILED) {
        out_action->next_phase = st->phase;
        return false;
    }
    /* Hard global safety bound so link training always terminates */
    if (st->total_steps >= 64u) {
        st->phase = GAPU_DP_LT_FAILED;
        fill_dpcd_100_106(st, GAPU_DP_TPS_DISABLE, out_action);
        out_action->next_phase = GAPU_DP_LT_FAILED;
        out_action->write_tps  = true;
        return true;
    }
    st->total_steps++;

    if (st->phase == GAPU_DP_LT_INIT) {
        st->phase = GAPU_DP_LT_CR;
        fill_dpcd_100_106(st, GAPU_DP_TPS1, out_action);
        out_action->next_phase     = GAPU_DP_LT_CR;
        out_action->wait_us        = 100u;
        out_action->write_link_cfg = true;
        out_action->write_tps      = true;
        out_action->write_lanes    = true;
        return true;
    }

    if (dpcd_202_207 == NULL) {
        return false;
    }

    if (st->phase == GAPU_DP_LT_CR) {
        if (all_lanes_cr_done(dpcd_202_207, st->lane_count)) {
            st->phase    = GAPU_DP_LT_EQ;
            st->eq_tries = 0u;
            uint8_t eq_tps = select_eq_tps(st);
            fill_dpcd_100_106(st, eq_tps, out_action);
            out_action->next_phase  = GAPU_DP_LT_EQ;
            out_action->wait_us     = 400u;
            out_action->write_tps   = true;
            out_action->write_lanes = true;
            return true;
        }

        st->cr_total_tries++;
        bool all_max_v = true;
        for (uint8_t i = 0u; i < st->lane_count; ++i) {
            if (st->voltage_swing[i] < 3u) {
                all_max_v = false;
                break;
            }
        }
        bool same_v = apply_adjust_request(st, dpcd_202_207);
        if (same_v) {
            st->cr_same_v_count++;
        } else {
            st->cr_same_v_count = 0u;
        }

        if (all_max_v || st->cr_same_v_count >= 5u || st->cr_total_tries >= 10u) {
            return fallback_lower_rate(st, out_action);
        }

        fill_dpcd_100_106(st, GAPU_DP_TPS1, out_action);
        out_action->next_phase  = GAPU_DP_LT_CR;
        out_action->wait_us     = 100u;
        out_action->write_lanes = true;
        return true;
    }

    if (st->phase == GAPU_DP_LT_EQ) {
        if (!all_lanes_cr_done(dpcd_202_207, st->lane_count)) {
            return fallback_lower_rate(st, out_action);
        }
        if (all_lanes_eq_done(dpcd_202_207, st->lane_count)) {
            st->phase = GAPU_DP_LT_DONE;
            fill_dpcd_100_106(st, GAPU_DP_TPS_DISABLE, out_action);
            out_action->next_phase = GAPU_DP_LT_DONE;
            out_action->write_tps  = true;
            return true;
        }

        st->eq_tries++;
        if (st->eq_tries >= 5u) {
            return fallback_lower_rate(st, out_action);
        }

        (void)apply_adjust_request(st, dpcd_202_207);
        fill_dpcd_100_106(st, select_eq_tps(st), out_action);
        out_action->next_phase  = GAPU_DP_LT_EQ;
        out_action->wait_us     = 400u;
        out_action->write_lanes = true;
        return true;
    }

    return false;
}

/* =========================================================================
 * 4. HDAU / Azalia ELD v2 Packet Builder
 * ========================================================================= */

bool gapu_hdau_build_eld_v2(const gapu_dcn_edid_info_t *edid,
                            uint64_t                    port_id,
                            uint8_t                     conn_type,
                            uint8_t                     out_eld[GAPU_ELD_MAX_SIZE],
                            size_t                     *out_len) {
    if (edid == NULL || out_eld == NULL || out_len == NULL || !edid->valid) {
        return false;
    }
    memset(out_eld, 0, GAPU_ELD_MAX_SIZE);

    size_t mnl = 0u;
    while (mnl < 13u && edid->monitor_name[mnl] != '\0') {
        mnl++;
    }
    uint8_t sad_cnt = edid->sad_count;
    if (sad_cnt > 15u) {
        sad_cnt = 15u;
    }

    /* ELD v2 layout: 20-byte header + MNL bytes + sad_cnt*3 bytes, padded to 4B */
    size_t raw_len = 20u + mnl + (size_t)sad_cnt * 3u;
    size_t padded_len = (raw_len + 3u) & ~(size_t)3u;
    if (padded_len > GAPU_ELD_MAX_SIZE) {
        return false;
    }
    uint8_t baseline_dwords = (uint8_t)((padded_len - 4u) / 4u);

    /* Byte 0: ELD_Ver[7:3] = 2 (0x10) */
    out_eld[0] = (uint8_t)(2u << 3);
    out_eld[1] = 0u;
    /* Byte 2: Baseline_ELD_Len (in dwords, excluding 4-byte header) */
    out_eld[2] = baseline_dwords;
    out_eld[3] = 0u;
    /* Byte 4: CEA_EDID_Ver[7:5] = 3 (v3), MNL[4:0] */
    out_eld[4] = (uint8_t)((3u << 5) | ((uint8_t)mnl & 0x1Fu));
    /* Byte 5: SAD_Count[7:4], Conn_Type[3:2], S_AI[1]=0, HDCP[0]=0 */
    out_eld[5] = (uint8_t)(((sad_cnt & 0x0Fu) << 4) | ((conn_type & 0x03u) << 2));
    /* Byte 6: Aud_Synch_Delay (0 = unknown/0ms) */
    out_eld[6] = 0u;
    /* Byte 7: Speaker Allocation Block (default FLR=0x01 if audio present) */
    out_eld[7] = edid->speaker_alloc ? edid->speaker_alloc : (sad_cnt > 0u ? 0x01u : 0x00u);

    /* Bytes 8..15: 64-bit Port_ID (little-endian) */
    for (size_t i = 0u; i < 8u; ++i) {
        out_eld[8u + i] = (uint8_t)((port_id >> (i * 8u)) & 0xFFu);
    }

    /* Bytes 16..17: Manufacturer Name (big-endian as in EDID bytes 8..9) */
    out_eld[16] = (uint8_t)((edid->manufacturer_id >> 8) & 0xFFu);
    out_eld[17] = (uint8_t)(edid->manufacturer_id & 0xFFu);
    /* Bytes 18..19: Product Code (little-endian as in EDID bytes 10..11) */
    out_eld[18] = (uint8_t)(edid->product_code & 0xFFu);
    out_eld[19] = (uint8_t)((edid->product_code >> 8) & 0xFFu);

    /* Bytes 20..: Monitor Name String */
    if (mnl > 0u) {
        memcpy(out_eld + 20u, edid->monitor_name, mnl);
    }

    /* Following MNL: CEA Short Audio Descriptors */
    size_t sad_off = 20u + mnl;
    for (uint8_t i = 0u; i < sad_cnt; ++i) {
        out_eld[sad_off + (size_t)i * 3u]      = edid->sads[i].raw[0];
        out_eld[sad_off + (size_t)i * 3u + 1u] = edid->sads[i].raw[1];
        out_eld[sad_off + (size_t)i * 3u + 2u] = edid->sads[i].raw[2];
    }

    *out_len = padded_len;
    return true;
}
