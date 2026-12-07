/* SPDX-License-Identifier: MIT */
#include "gapu_dcn.h"

#include <string.h>

/* ---- Register offset helpers ---- */

bool gapu_dcn_reg_byte_offset(uint32_t  dmu_seg2_base,
                              uint32_t  reg_dword_offset,
                              uint32_t *out_byte_offset) {
    if (out_byte_offset == NULL) {
        return false;
    }
    if (dmu_seg2_base > (UINT32_MAX / 4u) ||
        reg_dword_offset > (UINT32_MAX / 4u) - dmu_seg2_base) {
        return false;
    }
    *out_byte_offset = (dmu_seg2_base + reg_dword_offset) * 4u;
    return true;
}

uint32_t gapu_dcn_otg_reg(uint32_t head, uint32_t otg0_off) {
    return otg0_off + (head & 1u) * GAPU_DCN_OTG_STRIDE;
}

uint32_t gapu_dcn_hubp_reg(uint32_t head, uint32_t hubp0_off) {
    return hubp0_off + (head & 1u) * GAPU_DCN_HUBP_STRIDE;
}

uint32_t gapu_dcn_dpp_reg(uint32_t head, uint32_t dpp0_off) {
    return dpp0_off + (head & 1u) * GAPU_DCN_DPP_STRIDE;
}

uint32_t gapu_dcn_aux_reg(uint32_t head, uint32_t aux0_off) {
    return aux0_off + (head & 1u) * GAPU_DCN_AUX_STRIDE;
}

uint32_t gapu_dcn_hpd_reg(uint32_t head) {
    return GAPU_DCN_REG_HPD0_INT_STATUS + (head & 1u) * GAPU_DCN_HPD_STRIDE;
}

uint32_t gapu_dcn_hpd_ctrl_reg(uint32_t head) {
    return GAPU_DCN_REG_HPD0_INT_CONTROL + (head & 1u) * GAPU_DCN_HPD_STRIDE;
}

uint32_t gapu_dcn_hpd_pin_ctrl_reg(uint32_t head) {
    return GAPU_DCN_REG_HPD0_CONTROL + (head & 1u) * GAPU_DCN_HPD_STRIDE;
}

uint32_t gapu_dcn_dmcub_cw_base_reg(uint32_t cw) {
    return GAPU_DCN_REG_DMCUB_REGION3_CW0_BASE + (cw & 7u);
}

uint32_t gapu_dcn_dmcub_cw_top_reg(uint32_t cw) {
    return GAPU_DCN_REG_DMCUB_REGION3_CW0_TOP + (cw & 7u);
}

uint32_t gapu_dcn_dmcub_cw_offset_reg(uint32_t cw) {
    return GAPU_DCN_REG_DMCUB_REGION3_CW0_OFFSET + ((cw & 7u) * 2u);
}

uint32_t gapu_dcn_dmcub_cw_offset_hi_reg(uint32_t cw) {
    return GAPU_DCN_REG_DMCUB_REGION3_CW0_OFFSET_HI + ((cw & 7u) * 2u);
}

uint32_t gapu_dcn_bl_reg(uint32_t head, uint32_t bl0_off) {
    return bl0_off + (head & 1u) * GAPU_DCN_BL_STRIDE;
}

uint32_t gapu_dcn_dig_reg(uint32_t head, uint32_t dig0_off) {
    return dig0_off + (head & 1u) * GAPU_DCN_DIG_STRIDE;
}

uint32_t gapu_dcn_dsc_reg(uint32_t head, uint32_t dsc0_off) {
    return dsc0_off + (head & 1u) * GAPU_DCN_DSC_STRIDE;
}

uint32_t gapu_dcn_az_reg(uint32_t head, uint32_t az0_off) {
    return az0_off + (head & 1u) * GAPU_DCN_AZ_STRIDE;
}

/* ---- HUBP primary surface & lower-UMA validator ---- */

bool gapu_dcn_calc_hubp_surface(uint64_t                 mc_addr,
                                uint32_t                 width,
                                uint32_t                 height,
                                uint32_t                 bpp,
                                uint32_t                 pixel_format,
                                gapu_dcn_tiling_t        tiling,
                                uint32_t                 bytes_per_row,
                                gapu_dcn_hubp_surface_t *out) {
    if (out == NULL || width == 0u || height == 0u ||
        width > 16384u || height > 16384u ||
        (bpp != 4u && bpp != 8u)) {
        return false;
    }
    if ((mc_addr & (GAPU_DCN_SURFACE_ALIGN_BYTES - 1u)) != 0u ||
        mc_addr >= GAPU_DCN_DMA_ADDR_LIMIT) {
        return false;
    }

    uint32_t min_row = width * bpp;
    uint32_t row = (bytes_per_row >= min_row) ? bytes_per_row : min_row;
    uint32_t aligned_row = (row + (GAPU_DCN_SURFACE_ALIGN_BYTES - 1u)) &
                           ~(GAPU_DCN_SURFACE_ALIGN_BYTES - 1u);
    if (aligned_row < min_row) {
        return false;
    }

    uint32_t pitch_pixels = aligned_row / bpp;
    if (pitch_pixels == 0u || (pitch_pixels - 1u) > 0x3FFFu) {
        return false;
    }

    uint64_t surf_bytes = (uint64_t)aligned_row * (uint64_t)height;
    if (mc_addr > GAPU_DCN_DMA_ADDR_LIMIT - surf_bytes) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    out->addr_lo               = (uint32_t)(mc_addr & 0xFFFFFFFFu);
    out->addr_hi               = (uint32_t)((mc_addr >> 32) & 0xFFFFFFFFu);
    out->aligned_bytes_per_row = aligned_row;
    out->pitch_reg             = (pitch_pixels - 1u) & 0x3FFFu;
    out->surface_config_reg    = pixel_format & 0x7Fu;
    out->tiling_config_reg     = ((uint32_t)tiling) & 0x1Fu;
    out->viewport_start_reg    = 0u;
    out->viewport_dim_reg      = (width & 0x3FFFu) | ((height & 0x3FFFu) << 16);
    out->surface_bytes         = surf_bytes;
    return true;
}

bool gapu_dcn_is_mc_addr_in_lower_uma(uint64_t mc_addr,
                                      uint64_t surface_bytes,
                                      uint64_t uma_mc_base,
                                      uint64_t real_uma_bytes) {
    if (surface_bytes == 0u || real_uma_bytes == 0u) {
        return false;
    }
    if ((mc_addr & (GAPU_DCN_SURFACE_ALIGN_BYTES - 1u)) != 0u) {
        return false;
    }
    if (mc_addr < uma_mc_base) {
        return false;
    }
    if (mc_addr > UINT64_MAX - surface_bytes) {
        return false;
    }
    if (uma_mc_base > UINT64_MAX - real_uma_bytes) {
        return false;
    }
    uint64_t end = mc_addr + surface_bytes;
    uint64_t uma_top = uma_mc_base + real_uma_bytes;
    if (end > uma_top || end > GAPU_DCN_DMA_ADDR_LIMIT) {
        return false;
    }
    return true;
}

/* ---- DPP hardware scaler ---- */

bool gapu_dcn_calc_dpp_scaler(uint32_t               src_w,
                              uint32_t               src_h,
                              uint32_t               dst_w,
                              uint32_t               dst_h,
                              bool                   preserve_aspect,
                              gapu_dcn_dpp_scaler_t *out) {
    if (out == NULL || src_w == 0u || src_h == 0u || dst_w == 0u || dst_h == 0u ||
        src_w > 16384u || src_h > 16384u || dst_w > 16384u || dst_h > 16384u) {
        return false;
    }

    uint32_t rec_w = dst_w;
    uint32_t rec_h = dst_h;
    uint32_t rec_x = 0u;
    uint32_t rec_y = 0u;

    if (preserve_aspect && (src_w != dst_w || src_h != dst_h)) {
        uint64_t lhs = (uint64_t)src_w * (uint64_t)dst_h;
        uint64_t rhs = (uint64_t)dst_w * (uint64_t)src_h;
        if (lhs > rhs) {
            rec_h = (uint32_t)(((uint64_t)dst_w * (uint64_t)src_h) / (uint64_t)src_w);
            if (rec_h == 0u) rec_h = 1u;
            if (rec_h > dst_h) rec_h = dst_h;
            rec_y = (dst_h - rec_h) / 2u;
        } else if (lhs < rhs) {
            rec_w = (uint32_t)(((uint64_t)dst_h * (uint64_t)src_w) / (uint64_t)src_h);
            if (rec_w == 0u) rec_w = 1u;
            if (rec_w > dst_w) rec_w = dst_w;
            rec_x = (dst_w - rec_w) / 2u;
        }
    }

    /* DCN 1.19 fixed-point scale ratio: (src << 19) / rec_out */
    uint64_t h_ratio64 = ((uint64_t)src_w << 19) / (uint64_t)rec_w;
    uint64_t v_ratio64 = ((uint64_t)src_h << 19) / (uint64_t)rec_h;
    /* Hardware bounds: [0.125x, 8.0x] => [0x10000, 0x400000] */
    if (h_ratio64 < 0x10000ULL || h_ratio64 > 0x400000ULL ||
        v_ratio64 < 0x10000ULL || v_ratio64 > 0x400000ULL) {
        return false;
    }

    bool bypass = (src_w == dst_w && src_h == dst_h);
    memset(out, 0, sizeof(*out));
    out->bypass = bypass;
    if (bypass) {
        out->scl_mode_reg    = 0u; /* DSCL_MODE_SCALING_444_BYPASS */
        out->tap_control_reg = 0u;
        out->horz_ratio_reg  = 1u << 19;
        out->vert_ratio_reg  = 1u << 19;
        out->horz_init_reg   = 0u;
        out->vert_init_reg   = 0u;
    } else {
        /* 444 RGB scaling, 4-tap H/V (encoded as taps - 1 = 3) */
        out->scl_mode_reg    = 1u; /* DSCL_MODE_SCALING_444_RGB_ENABLE */
        out->tap_control_reg = (3u << 0) | (3u << 8);
        out->horz_ratio_reg  = (uint32_t)(h_ratio64 & 0xFFFFFFu);
        out->vert_ratio_reg  = (uint32_t)(v_ratio64 & 0xFFFFFFu);
        /* Centered initial phase: (ratio - 1.0) / 2 clamped >= 0, plus tap offset */
        uint32_t h_init = (uint32_t)((h_ratio64 + (1ULL << 19)) >> 1);
        uint32_t v_init = (uint32_t)((v_ratio64 + (1ULL << 19)) >> 1);
        out->horz_init_reg   = h_init & 0x1FFFFFFu;
        out->vert_init_reg   = v_init & 0x1FFFFFFu;
    }

    out->recout_start_reg = (rec_x & 0x1FFFu) | ((rec_y & 0x1FFFu) << 16);
    out->recout_size_reg  = (rec_w & 0x3FFFu) | ((rec_h & 0x3FFFu) << 16);
    out->mpc_size_reg     = (dst_w & 0x3FFFu) | ((dst_h & 0x3FFFu) << 16);
    return true;
}

bool gapu_dcn_can_use_dpp_scaling(uint32_t src_w,
                                  uint32_t src_h,
                                  uint32_t src_hz,
                                  uint32_t otg_w,
                                  uint32_t otg_h,
                                  uint32_t otg_hz) {
    if (src_w == 0u || src_h == 0u || otg_w == 0u || otg_h == 0u ||
        src_hz == 0u || otg_hz == 0u) {
        return false;
    }
    uint32_t hz_diff = (src_hz >= otg_hz) ? (src_hz - otg_hz) : (otg_hz - src_hz);
    if (hz_diff > 1u) {
        return false;
    }
    /* Allow 0.25x..4.0x scaling via DPP without changing OTG/link clock */
    if (src_w * 4u < otg_w || src_w > otg_w * 4u) {
        return false;
    }
    if (src_h * 4u < otg_h || src_h > otg_h * 4u) {
        return false;
    }
    return true;
}

/* ---- OTG CRTC timing calculator & decoder ---- */

bool gapu_dcn_calc_otg_timing(const gapu_dcn_timing_t *timing,
                              gapu_dcn_otg_regs_t     *out_regs) {
    if (timing == NULL || out_regs == NULL) {
        return false;
    }
    if (timing->h_active == 0u || timing->v_active == 0u ||
        timing->h_sync_width == 0u || timing->v_sync_width == 0u) {
        return false;
    }
    uint64_t h_total = (uint64_t)timing->h_active + timing->h_front_porch +
                       timing->h_sync_width + timing->h_back_porch;
    uint64_t v_total = (uint64_t)timing->v_active + timing->v_front_porch +
                       timing->v_sync_width + timing->v_back_porch;
    if (h_total < 64u || h_total > 0x7FFFu || v_total < 64u || v_total > 0x7FFFu) {
        return false;
    }

    uint32_t h_blank_end   = timing->h_sync_width + timing->h_back_porch;
    uint32_t h_blank_start = h_blank_end + timing->h_active;
    uint32_t v_blank_end   = timing->v_sync_width + timing->v_back_porch;
    uint32_t v_blank_start = v_blank_end + timing->v_active;
    if (h_blank_start > h_total || v_blank_start > v_total) {
        return false;
    }

    memset(out_regs, 0, sizeof(*out_regs));
    out_regs->h_total_reg           = (uint32_t)(h_total - 1u) & 0x7FFFu;
    out_regs->h_blank_start_end_reg = (h_blank_start & 0x7FFFu) |
                                      ((h_blank_end & 0x7FFFu) << 16);
    out_regs->h_sync_a_reg          = ((timing->h_sync_width & 0x7FFFu) << 16);
    out_regs->h_sync_a_cntl_reg     = timing->h_sync_positive ? 0u : 1u;

    out_regs->v_total_reg           = (uint32_t)(v_total - 1u) & 0x7FFFu;
    out_regs->v_blank_start_end_reg = (v_blank_start & 0x7FFFu) |
                                      ((v_blank_end & 0x7FFFu) << 16);
    out_regs->v_sync_a_reg          = ((timing->v_sync_width & 0x7FFFu) << 16);
    out_regs->v_sync_a_cntl_reg     = timing->v_sync_positive ? 0u : 1u;
    out_regs->v_int0_pos_reg        = (v_blank_start & 0x7FFFu) |
                                      ((v_blank_start & 0x7FFFu) << 16);
    return true;
}

bool gapu_dcn_decode_otg_timing(const gapu_dcn_otg_regs_t *regs,
                                gapu_dcn_timing_t         *out_timing) {
    if (regs == NULL || out_timing == NULL) {
        return false;
    }
    uint32_t h_total       = (regs->h_total_reg & 0x7FFFu) + 1u;
    uint32_t h_blank_start = regs->h_blank_start_end_reg & 0x7FFFu;
    uint32_t h_blank_end   = (regs->h_blank_start_end_reg >> 16) & 0x7FFFu;
    uint32_t h_sync_start  = regs->h_sync_a_reg & 0x7FFFu;
    uint32_t h_sync_end    = (regs->h_sync_a_reg >> 16) & 0x7FFFu;

    uint32_t v_total       = (regs->v_total_reg & 0x7FFFu) + 1u;
    uint32_t v_blank_start = regs->v_blank_start_end_reg & 0x7FFFu;
    uint32_t v_blank_end   = (regs->v_blank_start_end_reg >> 16) & 0x7FFFu;
    uint32_t v_sync_start  = regs->v_sync_a_reg & 0x7FFFu;
    uint32_t v_sync_end    = (regs->v_sync_a_reg >> 16) & 0x7FFFu;

    if (h_blank_start <= h_blank_end || v_blank_start <= v_blank_end) {
        return false;
    }
    if (h_blank_start > h_total || v_blank_start > v_total) {
        return false;
    }

    uint32_t h_active = h_blank_start - h_blank_end;
    uint32_t v_active = v_blank_start - v_blank_end;
    uint32_t h_sw = (h_sync_end > h_sync_start) ? (h_sync_end - h_sync_start) : 32u;
    uint32_t v_sw = (v_sync_end > v_sync_start) ? (v_sync_end - v_sync_start) : 5u;
    if (h_active < 320u || v_active < 200u || h_active > 16384u || v_active > 16384u) {
        return false;
    }

    memset(out_timing, 0, sizeof(*out_timing));
    out_timing->h_active        = h_active;
    out_timing->h_sync_width    = h_sw;
    out_timing->h_back_porch    = (h_blank_end > h_sw) ? (h_blank_end - h_sw) : 0u;
    out_timing->h_front_porch   = h_total - h_blank_start;
    out_timing->v_active        = v_active;
    out_timing->v_sync_width    = v_sw;
    out_timing->v_back_porch    = (v_blank_end > v_sw) ? (v_blank_end - v_sw) : 0u;
    out_timing->v_front_porch   = v_total - v_blank_start;
    out_timing->h_sync_positive = (regs->h_sync_a_cntl_reg & 1u) == 0u;
    out_timing->v_sync_positive = (regs->v_sync_a_cntl_reg & 1u) == 0u;
    out_timing->refresh_hz      = 60u;
    out_timing->pixel_clock_khz = (uint32_t)(((uint64_t)h_total * (uint64_t)v_total * 60ULL) / 1000ULL);
    return true;
}

/* ---- Real MIT dmub_cmd.h VBIOS wire encoding, CW translation & HPD helpers ---- */

static void write_le32(uint8_t *dst, uint32_t v) {
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
    dst[2] = (uint8_t)((v >> 16) & 0xFFu);
    dst[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static bool dmcub_is_valid_inbox_size(uint32_t sz) {
    return (sz >= GAPU_DMUB_CMD_SIZE_BYTES) &&
           (sz <= GAPU_DCN_DMCUB_INBOX1_MAX_SIZE) &&
           ((sz & (sz - 1u)) == 0u);
}

static bool dmcub_addr_in_uma(uint64_t mc_base,
                              uint32_t span_bytes,
                              uint64_t uma_mc_base,
                              uint64_t real_uma_bytes) {
    if (span_bytes == 0u || real_uma_bytes == 0u) {
        return false;
    }
    if ((mc_base & (GAPU_DMUB_CMD_SIZE_BYTES - 1u)) != 0u) {
        return false;
    }
    if (uma_mc_base > UINT64_MAX - real_uma_bytes) {
        return false;
    }
    if (mc_base < uma_mc_base || mc_base > UINT64_MAX - (uint64_t)span_bytes) {
        return false;
    }
    uint64_t end     = mc_base + (uint64_t)span_bytes;
    uint64_t uma_top = uma_mc_base + real_uma_bytes;
    return (end <= uma_top) && (end <= GAPU_DCN_DMA_ADDR_LIMIT);
}

bool gapu_dcn_build_dmcub_pclk_cmd(uint8_t           crtc_id,
                                   uint8_t           pll_id,
                                   uint8_t           encoder_obj_id,
                                   uint8_t           encoder_mode,
                                   uint32_t          pixel_clock_khz,
                                   uint8_t           bpc,
                                   uint8_t           misc_info,
                                   gapu_dmcub_cmd_t *out_cmd) {
    if (out_cmd == NULL || crtc_id >= GAPU_DCN_MAX_HEADS ||
        pixel_clock_khz < 10000u || pixel_clock_khz > 2500000u) {
        return false;
    }

    uint8_t dc_ratio = GAPU_ATOM_PCLK_V7_DC_RATIO_DIS;
    if (bpc == 8u) {
        dc_ratio = GAPU_ATOM_PCLK_V7_DC_RATIO_DIS;
    } else if (bpc == 10u) {
        dc_ratio = GAPU_ATOM_PCLK_V7_DC_RATIO_5_4;
    } else if (bpc == 12u) {
        dc_ratio = GAPU_ATOM_PCLK_V7_DC_RATIO_3_2;
    } else {
        return false;
    }

    memset(out_cmd, 0, sizeof(*out_cmd));

    /* Exact MIT dmub_cmd_header wire layout (4 bytes) */
    out_cmd->bytes[0] = GAPU_DMUB_CMD_TYPE_VBIOS;
    out_cmd->bytes[1] = GAPU_DMUB_VBIOS_SET_PIXEL_CLOCK;
    out_cmd->bytes[2] = 0u; /* ret_status=0, multi_cmd_pending=0, is_reg_based=0 */
    out_cmd->bytes[3] = (uint8_t)sizeof(gapu_atom_set_pixel_clock_v1_7_t);

    /* Exact MIT atomfirmware.h set_pixel_clock_parameter_v1_7 payload (16 bytes, LE) */
    uint32_t pixclk_100hz = pixel_clock_khz * 10u;
    write_le32(out_cmd->bytes + 4u, pixclk_100hz);
    out_cmd->bytes[8]  = pll_id;
    out_cmd->bytes[9]  = encoder_obj_id;
    out_cmd->bytes[10] = encoder_mode;
    out_cmd->bytes[11] = misc_info;
    out_cmd->bytes[12] = crtc_id;
    out_cmd->bytes[13] = dc_ratio;
    out_cmd->bytes[14] = 0u; /* reserved1[0] */
    out_cmd->bytes[15] = 0u; /* reserved1[1] */
    /* bytes[16..19] = reserved2 (0), bytes[20..63] = pad (0) */
    return true;
}

bool gapu_dcn_dmcub_translate_cw_to_mc(const gapu_dmcub_cw_regs_t cw[GAPU_DCN_DMCUB_CW_COUNT],
                                       uint32_t                   dmcub_addr,
                                       uint32_t                   span_bytes,
                                       uint64_t                  *out_mc_addr,
                                       uint8_t                   *out_cw_index) {
    if (cw == NULL || out_mc_addr == NULL || span_bytes == 0u || dmcub_addr == 0xFFFFFFFFu) {
        return false;
    }

    /* Region 3 CW windows serve 0x60000000..0x7FFFFFFF (or raw 29-bit offsets); reject Region 4+. */
    uint32_t prefix = dmcub_addr & GAPU_DCN_DMCUB_REGION_PREFIX_MASK;
    if (prefix != GAPU_DCN_DMCUB_REGION3_PREFIX && prefix != 0u) {
        return false;
    }

    uint32_t addr29 = dmcub_addr & GAPU_DCN_DMCUB_CW_ADDR_MASK;
    for (uint32_t i = 0u; i < GAPU_DCN_DMCUB_CW_COUNT; ++i) {
        if ((cw[i].top_address & GAPU_DCN_DMCUB_CW_ENABLE_MASK) == 0u) {
            continue;
        }
        uint32_t base29 = cw[i].base_address & GAPU_DCN_DMCUB_CW_ADDR_MASK;
        uint32_t top29  = cw[i].top_address & GAPU_DCN_DMCUB_CW_ADDR_MASK;
        if (top29 <= base29) {
            continue;
        }
        if (addr29 < base29) {
            continue;
        }
        uint64_t req_end = (uint64_t)addr29 + (uint64_t)span_bytes - 1ULL;
        if (req_end > (uint64_t)top29) {
            continue;
        }

        uint64_t cw_mc =
            ((uint64_t)(cw[i].offset_hi & GAPU_DCN_DMCUB_CW_OFFSET_HI_MASK) << 32) |
            (uint64_t)(cw[i].offset_lo & GAPU_DCN_DMCUB_CW_OFFSET_LO_MASK);
        uint64_t delta = (uint64_t)(addr29 - base29);
        if (cw_mc > UINT64_MAX - delta) {
            continue;
        }
        uint64_t translated = cw_mc + delta;
        if (translated > UINT64_MAX - (uint64_t)span_bytes ||
            translated + (uint64_t)span_bytes > GAPU_DCN_DMA_ADDR_LIMIT) {
            continue;
        }

        *out_mc_addr = translated;
        if (out_cw_index != NULL) {
            *out_cw_index = (uint8_t)i;
        }
        return true;
    }

    return false;
}

bool gapu_dcn_dmcub_validate_inbox1(const gapu_dmcub_hw_state_t *hw,
                                    uint64_t                     uma_mc_base,
                                    uint64_t                     real_uma_bytes,
                                    gapu_dmcub_inbox1_info_t    *out_info) {
    if (out_info != NULL) {
        memset(out_info, 0, sizeof(*out_info));
        out_info->cw_index = 0xFFu;
    }
    if (hw == NULL || real_uma_bytes == 0u) {
        return false;
    }
    /* Reject dead PCI/MMIO reads. */
    if (hw->cntl == 0xFFFFFFFFu || hw->cntl2 == 0xFFFFFFFFu ||
        hw->inbox1_base == 0xFFFFFFFFu || hw->inbox1_size == 0xFFFFFFFFu ||
        hw->inbox1_wptr == 0xFFFFFFFFu || hw->inbox1_rptr == 0xFFFFFFFFu) {
        return false;
    }
    /* DMCUB must be enabled and out of soft reset. */
    if ((hw->cntl & GAPU_DCN_DMCUB_CNTL_ENABLE_MASK) == 0u ||
        (hw->cntl2 & GAPU_DCN_DMCUB_CNTL2_SOFT_RESET_MASK) != 0u) {
        return false;
    }
    /* Inbox1 size must be a 64B-aligned power of two in [64, 65536]. */
    if (!dmcub_is_valid_inbox_size(hw->inbox1_size)) {
        return false;
    }
    /* WPTR and RPTR must lie within INBOX1_SIZE and be 64B-aligned. */
    if (hw->inbox1_wptr >= hw->inbox1_size ||
        (hw->inbox1_wptr & (GAPU_DMUB_CMD_SIZE_BYTES - 1u)) != 0u ||
        hw->inbox1_rptr >= hw->inbox1_size ||
        (hw->inbox1_rptr & (GAPU_DMUB_CMD_SIZE_BYTES - 1u)) != 0u) {
        return false;
    }

    uint64_t mc_base = 0ULL;
    uint8_t  cw_idx  = 0xFFu;
    bool     via_r4  = false;

    if (!gapu_dcn_dmcub_translate_cw_to_mc(hw->cw, hw->inbox1_base, hw->inbox1_size,
                                           &mc_base, &cw_idx)) {
        /* Fallback: check Region 4 (0x80000000 aperture) used by some UEFI GOPs. */
        uint32_t prefix = hw->inbox1_base & GAPU_DCN_DMCUB_REGION_PREFIX_MASK;
        if (prefix != GAPU_DCN_DMCUB_REGION4_PREFIX ||
            (hw->region4_top & GAPU_DCN_DMCUB_CW_ENABLE_MASK) == 0u) {
            return false;
        }
        uint32_t r4_off = hw->inbox1_base & GAPU_DCN_DMCUB_CW_ADDR_MASK;
        uint32_t r4_top = hw->region4_top & GAPU_DCN_DMCUB_CW_ADDR_MASK;
        if ((uint64_t)r4_off + (uint64_t)hw->inbox1_size - 1ULL > (uint64_t)r4_top) {
            return false;
        }
        uint64_t r4_mc =
            ((uint64_t)(hw->region4_off_hi & GAPU_DCN_DMCUB_CW_OFFSET_HI_MASK) << 32) |
            (uint64_t)(hw->region4_off_lo & GAPU_DCN_DMCUB_CW_OFFSET_LO_MASK);
        if (r4_mc > UINT64_MAX - (uint64_t)r4_off) {
            return false;
        }
        mc_base = r4_mc + (uint64_t)r4_off;
        via_r4  = true;
    }

    if (!dmcub_addr_in_uma(mc_base, hw->inbox1_size, uma_mc_base, real_uma_bytes)) {
        return false;
    }

    if (out_info != NULL) {
        out_info->valid              = true;
        out_info->mapped_via_region4 = via_r4;
        out_info->cw_index           = cw_idx;
        out_info->inbox1_mc_base     = mc_base;
        out_info->inbox1_size        = hw->inbox1_size;
        out_info->inbox1_wptr        = hw->inbox1_wptr;
        out_info->inbox1_rptr        = hw->inbox1_rptr;
    }
    return true;
}

uint32_t gapu_dcn_dmcub_next_wptr(uint32_t wptr, uint32_t inbox1_size) {
    if (!dmcub_is_valid_inbox_size(inbox1_size) ||
        wptr >= inbox1_size ||
        (wptr & (GAPU_DMUB_CMD_SIZE_BYTES - 1u)) != 0u) {
        return 0u;
    }
    return (wptr + GAPU_DMUB_CMD_SIZE_BYTES) & (inbox1_size - 1u);
}

bool gapu_dcn_build_atombios_crtc_params(uint8_t                      otg_inst,
                                         const gapu_dcn_timing_t     *timing,
                                         uint8_t                      bpc,
                                         uint8_t                      encoder_mode,
                                         gapu_atombios_crtc_params_t *out_params) {
    if (out_params == NULL || timing == NULL || otg_inst >= GAPU_DCN_MAX_HEADS) {
        return false;
    }
    gapu_dcn_otg_regs_t regs;
    if (!gapu_dcn_calc_otg_timing(timing, &regs)) {
        return false;
    }

    uint32_t h_total = timing->h_active + timing->h_front_porch +
                       timing->h_sync_width + timing->h_back_porch;
    uint32_t v_total = timing->v_active + timing->v_front_porch +
                       timing->v_sync_width + timing->v_back_porch;

    memset(out_params, 0, sizeof(*out_params));
    out_params->pixel_clock_10khz = (timing->pixel_clock_khz + 5u) / 10u;
    out_params->crtc_id           = otg_inst;
    out_params->bpc               = (bpc == 10u || bpc == 12u) ? bpc : 8u;
    out_params->encoder_mode      = encoder_mode;
    out_params->flags             = (uint8_t)((timing->h_sync_positive ? 0u : 1u) |
                                              (timing->v_sync_positive ? 0u : 2u));
    out_params->h_total           = (uint16_t)h_total;
    out_params->h_disp            = (uint16_t)timing->h_active;
    out_params->h_sync_start      = (uint16_t)(timing->h_active + timing->h_front_porch);
    out_params->h_sync_width      = (uint16_t)timing->h_sync_width;
    out_params->v_total           = (uint16_t)v_total;
    out_params->v_disp            = (uint16_t)timing->v_active;
    out_params->v_sync_start      = (uint16_t)(timing->v_active + timing->v_front_porch);
    out_params->v_sync_width      = (uint16_t)timing->v_sync_width;
    return true;
}

/* ---- DCN 3.1.5 / 3.1.6 HPD status, ack, IV decode & debounce helpers ---- */

bool gapu_dcn_hpd_parse_status(uint32_t raw_status, gapu_dcn_hpd_status_t *out) {
    if (out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    if (raw_status == 0xFFFFFFFFu) {
        return false;
    }
    out->valid         = true;
    out->int_pending   = (raw_status & GAPU_DCN_HPD_INT_STATUS_MASK) != 0u;
    out->sense         = (raw_status & GAPU_DCN_HPD_SENSE_MASK) != 0u;
    out->sense_delayed = (raw_status & GAPU_DCN_HPD_SENSE_DELAYED_MASK) != 0u;
    out->rx_pending    = (raw_status & GAPU_DCN_HPD_RX_INT_STATUS_MASK) != 0u;
    out->connected     = out->sense;
    return true;
}

uint32_t gapu_dcn_hpd_ack_control_value(uint32_t cur_ctrl,
                                        bool     ack_hpd,
                                        bool     ack_rx,
                                        bool     current_connected) {
    uint32_t val = cur_ctrl & ~(GAPU_DCN_HPD_INT_ACK_MASK |
                                GAPU_DCN_HPD_RX_INT_ACK_MASK |
                                GAPU_DCN_HPD_INT_POLARITY_MASK);
    if (ack_hpd) {
        val |= GAPU_DCN_HPD_INT_ACK_MASK;
    }
    if (ack_rx) {
        val |= GAPU_DCN_HPD_RX_INT_ACK_MASK;
    }
    /* Arm opposite edge polarity: when currently connected (high), arm polarity=0 (disconnect). */
    if (!current_connected) {
        val |= GAPU_DCN_HPD_INT_POLARITY_MASK;
    }
    return val;
}

bool gapu_dcn_hpd_decode_iv(uint8_t   client_id,
                            uint8_t   src_id,
                            uint32_t  src_data0,
                            uint32_t *out_hpd_idx,
                            bool     *out_is_rx) {
    if (out_hpd_idx == NULL || client_id != GAPU_DCN_IH_CLIENT_DCE) {
        return false;
    }
    if (src_id == GAPU_DCN_IH_SRC_DC_HPD) {
        /* MIT irqsrcs_dcn_1_0.h: ctx 0..5 = HPD1..6 plug/unplug, ctx 6..11 = HPD1..6 RX */
        if (src_data0 < GAPU_DCN_HPD_MAX_PINS) {
            *out_hpd_idx = src_data0;
            if (out_is_rx != NULL) {
                *out_is_rx = false;
            }
            return true;
        }
        if (src_data0 < (GAPU_DCN_HPD_MAX_PINS * 2u)) {
            *out_hpd_idx = src_data0 - GAPU_DCN_HPD_MAX_PINS;
            if (out_is_rx != NULL) {
                *out_is_rx = true;
            }
            return true;
        }
        return false;
    }
    if (src_id == GAPU_DCN_IH_SRC_DC_HPD_LEGACY) {
        if (src_data0 < GAPU_DCN_HPD_MAX_PINS) {
            *out_hpd_idx = src_data0;
            if (out_is_rx != NULL) {
                *out_is_rx = false;
            }
            return true;
        }
        return false;
    }
    return false;
}

void gapu_dcn_hpd_debounce_init(gapu_dcn_hpd_debounce_t *st,
                                bool                     initial_connected,
                                uint32_t                 debounce_ms) {
    if (st == NULL) {
        return;
    }
    memset(st, 0, sizeof(*st));
    st->initialized         = true;
    st->committed_connected = initial_connected;
    st->debounce_ms         = (debounce_ms > 0u) ? debounce_ms : GAPU_DCN_HPD_DEBOUNCE_MS_DEFAULT;
}

uint32_t gapu_dcn_hpd_debounce_on_irq(gapu_dcn_hpd_debounce_t *st,
                                      bool                     sense_high,
                                      bool                     is_rx_pulse,
                                      uint64_t                 now_ms) {
    if (st == NULL) {
        return 0u;
    }
    if (!st->initialized) {
        gapu_dcn_hpd_debounce_init(st, !sense_high, GAPU_DCN_HPD_DEBOUNCE_MS_DEFAULT);
    }
    uint32_t delay = (st->debounce_ms > 0u) ? st->debounce_ms : GAPU_DCN_HPD_DEBOUNCE_MS_DEFAULT;
    st->pending           = true;
    st->pending_connected = sense_high;
    if (is_rx_pulse) {
        st->pending_rx = true;
    }
    st->deadline_ms = (now_ms <= UINT64_MAX - (uint64_t)delay) ? (now_ms + (uint64_t)delay) : UINT64_MAX;
    st->irq_count++;
    return delay;
}

bool gapu_dcn_hpd_debounce_complete(gapu_dcn_hpd_debounce_t *st,
                                    bool                     sense_high,
                                    uint64_t                 now_ms,
                                    bool                    *out_connected,
                                    bool                    *out_is_rx_only) {
    if (st == NULL || !st->initialized || !st->pending) {
        return false;
    }
    if (now_ms < st->deadline_ms) {
        return false;
    }

    bool rx_seen = st->pending_rx;
    st->pending    = false;
    st->pending_rx = false;

    if (sense_high != st->committed_connected) {
        st->committed_connected = sense_high;
        if (out_connected != NULL) {
            *out_connected = sense_high;
        }
        if (out_is_rx_only != NULL) {
            *out_is_rx_only = false;
        }
        return true;
    }

    if (sense_high && rx_seen) {
        if (out_connected != NULL) {
            *out_connected = true;
        }
        if (out_is_rx_only != NULL) {
            *out_is_rx_only = true;
        }
        return true;
    }

    /* Transient glitch settled back to committed state: suppress delivery. */
    return false;
}

/* ---- 10-bit 256-entry Gamma LUT encoder ---- */

static uint16_t read_gamma_sample_10bit(const uint8_t *bytes,
                                        uint32_t       index,
                                        uint32_t       data_width) {
    if (data_width <= 8u) {
        uint16_t v8 = bytes[index];
        /* Scale 0..255 -> 0..1023 accurately: (v8 << 2) | (v8 >> 6) */
        return (uint16_t)((v8 << 2) | (v8 >> 6));
    }
    uint16_t v16 = (uint16_t)((uint16_t)bytes[index * 2u] |
                              ((uint16_t)bytes[index * 2u + 1u] << 8));
    if (data_width == 10u) {
        return (uint16_t)(v16 & 0x3FFu);
    }
    if (data_width == 12u) {
        return (uint16_t)((v16 & 0xFFFu) >> 2);
    }
    return (uint16_t)(v16 >> 6);
}

static uint32_t encode_gamcor_word(uint16_t cur10, uint16_t next10) {
    /*
     * DCN 3.1.x CM_GAMCOR_LUT_DATA (18-bit PWL word):
     *   [17:8] = 10-bit base value (U0.10)
     *   [7:0]  = 8-bit forward delta clamped to [0..255]
     */
    uint32_t base = cur10 & 0x3FFu;
    uint32_t delta = (next10 > cur10) ? (uint32_t)(next10 - cur10) : 0u;
    if (delta > 0xFFu) {
        delta = 0xFFu;
    }
    return (base << 8) | delta;
}

bool gapu_dcn_encode_gamma_lut(uint32_t              channel_count,
                               uint32_t              data_count,
                               uint32_t              data_width,
                               const void           *data,
                               gapu_dcn_gamma_lut_t *out_lut) {
    if (out_lut == NULL || data == NULL) {
        return false;
    }
    if (channel_count != 1u && channel_count != 3u) {
        return false;
    }
    if (data_count == 0u || data_count > 4096u) {
        return false;
    }
    if (data_width != 8u && data_width != 10u && data_width != 12u && data_width != 16u) {
        return false;
    }

    const uint8_t *raw = (const uint8_t *)data;
    const size_t elem_bytes = (data_width <= 8u) ? 1u : 2u;
    const size_t chan_stride = (size_t)data_count * elem_bytes;

    for (uint32_t i = 0u; i < GAPU_DCN_GAMMA_ENTRIES; ++i) {
        uint32_t src_idx = (data_count == 1u)
            ? 0u
            : (uint32_t)(((uint64_t)i * (uint64_t)(data_count - 1u) + 127ULL) / 255ULL);
        if (src_idx >= data_count) {
            src_idx = data_count - 1u;
        }
        uint16_t r10 = read_gamma_sample_10bit(raw, src_idx, data_width);
        uint16_t g10 = (channel_count == 3u)
            ? read_gamma_sample_10bit(raw + chan_stride, src_idx, data_width)
            : r10;
        uint16_t b10 = (channel_count == 3u)
            ? read_gamma_sample_10bit(raw + chan_stride * 2u, src_idx, data_width)
            : r10;
        out_lut->r[i] = r10;
        out_lut->g[i] = g10;
        out_lut->b[i] = b10;
    }

    for (uint32_t i = 0u; i < GAPU_DCN_GAMMA_ENTRIES; ++i) {
        uint32_t nxt = (i + 1u < GAPU_DCN_GAMMA_ENTRIES) ? (i + 1u) : i;
        out_lut->hw_r[i] = encode_gamcor_word(out_lut->r[i], out_lut->r[nxt]);
        out_lut->hw_g[i] = encode_gamcor_word(out_lut->g[i], out_lut->g[nxt]);
        out_lut->hw_b[i] = encode_gamcor_word(out_lut->b[i], out_lut->b[nxt]);
    }
    return true;
}

/* ---- eDP PWM backlight converter ---- */

bool gapu_dcn_calc_pwm_backlight(uint32_t             level_0_1024,
                                 uint32_t             pwm_freq_hz,
                                 uint32_t             refclk_hz,
                                 gapu_dcn_pwm_regs_t *out_regs) {
    if (out_regs == NULL || pwm_freq_hz < 50u || pwm_freq_hz > 100000u ||
        refclk_hz < 1000000u) {
        return false;
    }
    if (level_0_1024 > GAPU_DCN_PWM_LEVEL_MAX) {
        level_0_1024 = GAPU_DCN_PWM_LEVEL_MAX;
    }

    /* DCN BL_PWM_PERIOD = (refclk / (16 * pwm_freq)) - 1, with 16-bit period counter */
    uint32_t period = (refclk_hz / (16u * pwm_freq_hz));
    if (period < 16u) {
        period = 16u;
    }
    if (period > 0xFFFFu) {
        period = 0xFFFFu;
    }

    uint32_t active = (uint32_t)(((uint64_t)period * (uint64_t)level_0_1024 +
                                  (GAPU_DCN_PWM_LEVEL_MAX / 2u)) /
                                 GAPU_DCN_PWM_LEVEL_MAX);
    if (active > period) {
        active = period;
    }

    memset(out_regs, 0, sizeof(*out_regs));
    out_regs->period_val      = (uint16_t)period;
    out_regs->active_val      = (uint16_t)active;
    /* bitcnt=0 => 16-bit integer period resolution */
    out_regs->period_cntl_reg = (uint32_t)out_regs->period_val;
    out_regs->pwm_cntl_reg    = (uint32_t)out_regs->active_val |
                                ((level_0_1024 > 0u) ? GAPU_DCN_BL_PWM_EN_MASK : 0u);
    return true;
}

uint32_t gapu_dcn_decode_pwm_level(uint32_t period_cntl_reg,
                                   uint32_t pwm_cntl_reg) {
    if ((pwm_cntl_reg & GAPU_DCN_BL_PWM_EN_MASK) == 0u) {
        return 0u;
    }
    uint32_t period = period_cntl_reg & 0xFFFFu;
    uint32_t active = pwm_cntl_reg & 0xFFFFu;
    if (period == 0u) {
        return GAPU_DCN_PWM_LEVEL_MAX;
    }
    if (active >= period) {
        return GAPU_DCN_PWM_LEVEL_MAX;
    }
    return (uint32_t)(((uint64_t)active * GAPU_DCN_PWM_LEVEL_MAX + (period / 2u)) / period);
}

/* ---- EDID 1.4 + CEA-861 + DisplayID 1.3 parser & mode ladder ---- */

static bool edid_block_checksum_ok(const uint8_t *blk) {
    uint8_t sum = 0u;
    for (size_t i = 0u; i < 128u; ++i) {
        sum = (uint8_t)(sum + blk[i]);
    }
    return sum == 0u;
}

static uint32_t calc_refresh_hz(const gapu_dcn_timing_t *t) {
    uint64_t htot = (uint64_t)t->h_active + t->h_front_porch + t->h_sync_width + t->h_back_porch;
    uint64_t vtot = (uint64_t)t->v_active + t->v_front_porch + t->v_sync_width + t->v_back_porch;
    if (htot == 0u || vtot == 0u || t->pixel_clock_khz == 0u) {
        return 0u;
    }
    uint64_t denom = htot * vtot;
    uint64_t hz = ((uint64_t)t->pixel_clock_khz * 1000ULL + (denom / 2ULL)) / denom;
    if (hz < 20u || hz > 360u) {
        return 0u;
    }
    return (uint32_t)hz;
}

static void add_mode_unique(gapu_dcn_edid_info_t    *info,
                            const gapu_dcn_timing_t *t,
                            bool                     hidpi,
                            bool                     is_native,
                            uint32_t                 nom_w,
                            uint32_t                 nom_h) {
    if (info->mode_count >= GAPU_DCN_MAX_MODES || t == NULL) {
        return;
    }
    if (t->h_active < 640u || t->v_active < 480u ||
        t->h_active > 16384u || t->v_active > 16384u ||
        t->refresh_hz < 24u || t->refresh_hz > 360u) {
        return;
    }
    for (uint32_t i = 0u; i < info->mode_count; ++i) {
        const gapu_dcn_mode_entry_t *e = &info->modes[i];
        if (e->timing.h_active == t->h_active &&
            e->timing.v_active == t->v_active &&
            e->timing.refresh_hz == t->refresh_hz &&
            e->hidpi == hidpi &&
            e->nominal_width == nom_w &&
            e->nominal_height == nom_h) {
            return;
        }
    }
    gapu_dcn_mode_entry_t *dst = &info->modes[info->mode_count++];
    memset(dst, 0, sizeof(*dst));
    dst->timing         = *t;
    dst->hidpi          = hidpi;
    dst->is_native      = is_native;
    dst->nominal_width  = nom_w;
    dst->nominal_height = nom_h;
}

static bool parse_edid_dtd(const uint8_t *d, gapu_dcn_timing_t *out) {
    uint32_t pclk_10khz = (uint32_t)d[0] | ((uint32_t)d[1] << 8);
    if (pclk_10khz == 0u) {
        return false;
    }
    uint32_t h_act   = (uint32_t)d[2] | ((uint32_t)(d[4] >> 4) << 8);
    uint32_t h_blank = (uint32_t)d[3] | ((uint32_t)(d[4] & 0x0Fu) << 8);
    uint32_t v_act   = (uint32_t)d[5] | ((uint32_t)(d[7] >> 4) << 8);
    uint32_t v_blank = (uint32_t)d[6] | ((uint32_t)(d[7] & 0x0Fu) << 8);
    uint32_t h_fp    = (uint32_t)d[8] | ((uint32_t)((d[11] >> 6) & 0x03u) << 8);
    uint32_t h_sw    = (uint32_t)d[9] | ((uint32_t)((d[11] >> 4) & 0x03u) << 8);
    uint32_t v_fp    = (uint32_t)(d[10] >> 4) | ((uint32_t)((d[11] >> 2) & 0x03u) << 4);
    uint32_t v_sw    = (uint32_t)(d[10] & 0x0Fu) | ((uint32_t)(d[11] & 0x03u) << 4);

    if (h_act < 640u || v_act < 480u || h_sw == 0u || v_sw == 0u ||
        h_fp + h_sw > h_blank || v_fp + v_sw > v_blank) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    out->h_active        = h_act;
    out->h_front_porch   = h_fp;
    out->h_sync_width    = h_sw;
    out->h_back_porch    = h_blank - h_fp - h_sw;
    out->v_active        = v_act;
    out->v_front_porch   = v_fp;
    out->v_sync_width    = v_sw;
    out->v_back_porch    = v_blank - v_fp - v_sw;
    out->pixel_clock_khz = pclk_10khz * 10u;
    out->h_sync_positive = (d[17] & 0x02u) != 0u;
    out->v_sync_positive = (d[17] & 0x04u) != 0u;
    out->refresh_hz      = calc_refresh_hz(out);
    return out->refresh_hz != 0u;
}

static bool build_cvt_rb_timing(uint32_t w, uint32_t h, uint32_t hz, gapu_dcn_timing_t *out) {
    if (w < 640u || h < 480u || hz < 24u || hz > 240u || out == NULL) {
        return false;
    }
    const uint32_t h_fp = 48u;
    const uint32_t h_sw = 32u;
    const uint32_t h_bp = 80u;
    const uint32_t v_fp = 3u;
    const uint32_t v_sw = 5u;
    const uint32_t v_bp = (h >= 2160u) ? 54u : ((h >= 1440u) ? 33u : 37u);
    uint64_t pclk_hz = (uint64_t)(w + h_fp + h_sw + h_bp) *
                       (uint64_t)(h + v_fp + v_sw + v_bp) *
                       (uint64_t)hz;
    memset(out, 0, sizeof(*out));
    out->h_active        = w;
    out->h_front_porch   = h_fp;
    out->h_sync_width    = h_sw;
    out->h_back_porch    = h_bp;
    out->v_active        = h;
    out->v_front_porch   = v_fp;
    out->v_sync_width    = v_sw;
    out->v_back_porch    = v_bp;
    out->pixel_clock_khz = (uint32_t)((pclk_hz + 500ULL) / 1000ULL);
    out->refresh_hz      = hz;
    out->h_sync_positive = true;
    out->v_sync_positive = false;
    return true;
}

static bool lookup_cea_vic_timing(uint8_t vic, gapu_dcn_timing_t *out) {
    switch (vic) {
    case 4u:   return build_cvt_rb_timing(1280u,  720u,  60u, out);
    case 16u:  return build_cvt_rb_timing(1920u, 1080u,  60u, out);
    case 63u:  return build_cvt_rb_timing(1920u, 1080u, 120u, out);
    case 95u:  return build_cvt_rb_timing(3840u, 2160u,  30u, out);
    case 97u:  return build_cvt_rb_timing(3840u, 2160u,  60u, out);
    case 118u: return build_cvt_rb_timing(3840u, 2160u, 120u, out);
    case 102u: return build_cvt_rb_timing(4096u, 2160u,  60u, out);
    case 117u: return build_cvt_rb_timing(3840u, 2160u, 100u, out);
    default:   return false;
    }
}

static void parse_cea_block(const uint8_t *blk, gapu_dcn_edid_info_t *info) {
    if (blk[0] != 0x02u || !edid_block_checksum_ok(blk)) {
        return;
    }
    uint8_t dtd_off = blk[2];
    if (dtd_off < 4u || dtd_off > 127u) {
        return;
    }

    size_t pos = 4u;
    while (pos < (size_t)dtd_off) {
        uint8_t hdr = blk[pos];
        uint8_t tag = (uint8_t)((hdr >> 5) & 0x07u);
        uint8_t len = (uint8_t)(hdr & 0x1Fu);
        pos++;
        if (len > (size_t)dtd_off - pos) {
            break;
        }
        const uint8_t *payload = blk + pos;

        if (tag == 1u) {
            /* Audio Data Block: 3-byte Short Audio Descriptors */
            for (size_t i = 0u; i + 3u <= len && info->sad_count < GAPU_DCN_MAX_CEA_SADS; i += 3u) {
                gapu_cea_sad_t *sad = &info->sads[info->sad_count++];
                sad->raw[0]       = payload[i];
                sad->raw[1]       = payload[i + 1u];
                sad->raw[2]       = payload[i + 2u];
                sad->format_code  = (uint8_t)((payload[i] >> 3) & 0x0Fu);
                sad->max_channels = (uint8_t)((payload[i] & 0x07u) + 1u);
                sad->sample_rates = (uint8_t)(payload[i + 1u] & 0x7Fu);
                sad->byte2        = payload[i + 2u];
            }
        } else if (tag == 2u) {
            /* Video Data Block: VIC list */
            for (size_t i = 0u; i < len; ++i) {
                uint8_t raw_vic = payload[i];
                uint8_t vic = (raw_vic >= 129u && raw_vic <= 192u)
                    ? (uint8_t)(raw_vic & 0x7Fu)
                    : raw_vic;
                gapu_dcn_timing_t t;
                if (lookup_cea_vic_timing(vic, &t)) {
                    add_mode_unique(info, &t, false, false, t.h_active, t.v_active);
                }
            }
        } else if (tag == 3u && len >= 3u) {
            /* Vendor-Specific Data Block */
            uint32_t oui = (uint32_t)payload[0] |
                           ((uint32_t)payload[1] << 8) |
                           ((uint32_t)payload[2] << 16);
            if (oui == 0x000C03u) {
                info->is_hdmi = true;
                if (len >= 7u && payload[6] > 0u) {
                    uint32_t mhz = (uint32_t)payload[6] * 5u;
                    if (mhz > info->max_tmds_mhz) {
                        info->max_tmds_mhz = mhz;
                    }
                }
            } else if (oui == 0xC45DD8u && len >= 5u) {
                /* HDMI Forum VSDB (HDMI 2.0 / 2.1 FRL + DSC) */
                info->is_hdmi = true;
                if (payload[4] > 0u) {
                    uint32_t mhz = (uint32_t)payload[4] * 5u;
                    if (mhz > info->max_tmds_mhz) {
                        info->max_tmds_mhz = mhz;
                    }
                }
                if (len >= 8u) {
                    uint8_t frl = (uint8_t)((payload[7] >> 4) & 0x0Fu);
                    if (frl <= 6u && frl > info->max_frl_rate) {
                        info->max_frl_rate = frl;
                    }
                }
                if (len >= 11u && (payload[10] & 0x80u) != 0u) {
                    info->dsc_1p2_supported = true;
                }
            }
        } else if (tag == 4u && len >= 1u) {
            /* Speaker Allocation Data Block */
            info->speaker_alloc = payload[0];
        }

        pos += len;
    }

    /* Parse trailing 18-byte DTDs in CEA block */
    for (size_t off = dtd_off; off + 18u <= 127u; off += 18u) {
        gapu_dcn_timing_t t;
        if (parse_edid_dtd(blk + off, &t)) {
            add_mode_unique(info, &t, false, false, t.h_active, t.v_active);
        }
    }
}

static void parse_displayid_block(const uint8_t *blk, gapu_dcn_edid_info_t *info) {
    if (blk[0] != 0x70u || !edid_block_checksum_ok(blk)) {
        return;
    }
    /* DisplayID section starts at blk[1]: ver, sec_len, prod_type, ext_cnt */
    uint8_t sec_len = blk[2];
    if (sec_len == 0u || (size_t)sec_len + 5u > 127u) {
        return;
    }
    /* Verify DisplayID inner checksum over bytes 1..(sec_len + 5) */
    uint8_t sum = 0u;
    for (size_t i = 1u; i <= (size_t)sec_len + 5u; ++i) {
        sum = (uint8_t)(sum + blk[i]);
    }
    if (sum != 0u) {
        return;
    }

    size_t pos = 5u;
    size_t end = 5u + (size_t)sec_len;
    while (pos + 3u <= end) {
        uint8_t db_tag = blk[pos];
        uint8_t db_len = blk[pos + 2u];
        pos += 3u;
        if (db_len > end - pos) {
            break;
        }
        const uint8_t *p = blk + pos;
        if (db_tag == 0x03u || db_tag == 0x22u) {
            /* Type I (0x03, 10 kHz clock) or Type VII (0x22, 1 kHz clock), 20-byte descriptors */
            for (size_t i = 0u; i + 20u <= db_len; i += 20u) {
                const uint8_t *e = p + i;
                uint32_t raw_pclk = (uint32_t)e[0] | ((uint32_t)e[1] << 8) | ((uint32_t)e[2] << 16);
                uint32_t pclk_khz = (db_tag == 0x03u) ? ((raw_pclk + 1u) * 10u) : (raw_pclk + 1u);
                uint32_t h_act   = ((uint32_t)e[4]  | ((uint32_t)e[5]  << 8)) + 1u;
                uint32_t h_blank = ((uint32_t)e[6]  | ((uint32_t)e[7]  << 8)) + 1u;
                uint32_t h_fp    = ((uint32_t)e[8]  | ((uint32_t)(e[9] & 0x7Fu) << 8)) + 1u;
                uint32_t h_sw    = ((uint32_t)e[10] | ((uint32_t)e[11] << 8)) + 1u;
                uint32_t v_act   = ((uint32_t)e[12] | ((uint32_t)e[13] << 8)) + 1u;
                uint32_t v_blank = ((uint32_t)e[14] | ((uint32_t)e[15] << 8)) + 1u;
                uint32_t v_fp    = ((uint32_t)e[16] | ((uint32_t)(e[17] & 0x7Fu) << 8)) + 1u;
                uint32_t v_sw    = ((uint32_t)e[18] | ((uint32_t)e[19] << 8)) + 1u;

                if (h_act >= 640u && v_act >= 480u &&
                    h_fp + h_sw <= h_blank && v_fp + v_sw <= v_blank) {
                    gapu_dcn_timing_t t;
                    memset(&t, 0, sizeof(t));
                    t.h_active        = h_act;
                    t.h_front_porch   = h_fp;
                    t.h_sync_width    = h_sw;
                    t.h_back_porch    = h_blank - h_fp - h_sw;
                    t.v_active        = v_act;
                    t.v_front_porch   = v_fp;
                    t.v_sync_width    = v_sw;
                    t.v_back_porch    = v_blank - v_fp - v_sw;
                    t.pixel_clock_khz = pclk_khz;
                    t.h_sync_positive = (e[9]  & 0x80u) != 0u;
                    t.v_sync_positive = (e[17] & 0x80u) != 0u;
                    t.refresh_hz      = calc_refresh_hz(&t);
                    if (t.refresh_hz != 0u) {
                        bool pref = (e[3] & 0x80u) != 0u;
                        add_mode_unique(info, &t, false, pref && info->mode_count == 0u,
                                        t.h_active, t.v_active);
                    }
                }
            }
        }
        pos += db_len;
    }
}

static void synthesize_hidpi_and_sort(gapu_dcn_edid_info_t *info) {
    /* Add 2x HiDPI scaled variants for high-res modes (>= 2560x1440) */
    uint32_t base_count = info->mode_count;
    for (uint32_t i = 0u; i < base_count && info->mode_count < GAPU_DCN_MAX_MODES; ++i) {
        const gapu_dcn_mode_entry_t m = info->modes[i];
        if (!m.hidpi && m.timing.h_active >= 2560u && m.timing.v_active >= 1440u) {
            add_mode_unique(info, &m.timing, true, false,
                            m.timing.h_active / 2u, m.timing.v_active / 2u);
        }
    }

    /* Insertion sort: native first, then descending area, then descending refresh, non-HiDPI before HiDPI */
    for (uint32_t i = 1u; i < info->mode_count; ++i) {
        gapu_dcn_mode_entry_t key = info->modes[i];
        uint64_t key_area = (uint64_t)key.timing.h_active * (uint64_t)key.timing.v_active;
        uint32_t j = i;
        while (j > 0u) {
            const gapu_dcn_mode_entry_t *prev = &info->modes[j - 1u];
            uint64_t prev_area = (uint64_t)prev->timing.h_active * (uint64_t)prev->timing.v_active;
            bool key_before = false;
            if (key.is_native != prev->is_native) {
                key_before = key.is_native;
            } else if (key_area != prev_area) {
                key_before = key_area > prev_area;
            } else if (key.timing.refresh_hz != prev->timing.refresh_hz) {
                key_before = key.timing.refresh_hz > prev->timing.refresh_hz;
            } else if (key.hidpi != prev->hidpi) {
                key_before = !key.hidpi;
            }
            if (!key_before) {
                break;
            }
            info->modes[j] = info->modes[j - 1u];
            j--;
        }
        info->modes[j] = key;
    }

    for (uint32_t i = 0u; i < info->mode_count; ++i) {
        info->modes[i].mode_id = i + 1u;
    }
}

bool gapu_dcn_parse_edid(const uint8_t        *edid,
                         size_t                len,
                         gapu_dcn_edid_info_t *out_info) {
    static const uint8_t kMagic[8] = { 0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x00u };
    if (edid == NULL || out_info == NULL || len < 128u) {
        return false;
    }
    memset(out_info, 0, sizeof(*out_info));
    if (memcmp(edid, kMagic, sizeof(kMagic)) != 0 || !edid_block_checksum_ok(edid)) {
        return false;
    }

    out_info->valid           = true;
    out_info->manufacturer_id = (uint16_t)(((uint16_t)edid[8] << 8) | edid[9]);
    out_info->product_code    = (uint16_t)((uint16_t)edid[10] | ((uint16_t)edid[11] << 8));
    out_info->serial_number   = (uint32_t)edid[12] | ((uint32_t)edid[13] << 8) |
                                ((uint32_t)edid[14] << 16) | ((uint32_t)edid[15] << 24);
    out_info->image_width_mm  = (uint32_t)edid[21] * 10u;
    out_info->image_height_mm = (uint32_t)edid[22] * 10u;

    /* Byte 20: digital input color depth & interface (EDID 1.4) */
    out_info->bpc = 8u;
    if ((edid[20] & 0x80u) != 0u) {
        uint8_t depth_code = (uint8_t)((edid[20] >> 4) & 0x07u);
        if (depth_code == 1u) out_info->bpc = 6u;
        else if (depth_code == 2u) out_info->bpc = 8u;
        else if (depth_code == 3u) out_info->bpc = 10u;
        else if (depth_code == 4u) out_info->bpc = 12u;
        out_info->digital_interface = (uint8_t)(edid[20] & 0x0Fu);
        if (out_info->digital_interface == 5u) {
            out_info->is_dp = true;
        } else if (out_info->digital_interface == 2u || out_info->digital_interface == 3u) {
            out_info->is_hdmi = true;
        }
    }

    /* Base 4 descriptors (offsets 54, 72, 90, 108) */
    for (size_t i = 0u; i < 4u; ++i) {
        const uint8_t *d = edid + 54u + i * 18u;
        if (d[0] != 0u || d[1] != 0u) {
            gapu_dcn_timing_t t;
            if (parse_edid_dtd(d, &t)) {
                add_mode_unique(out_info, &t, false, (i == 0u), t.h_active, t.v_active);
            }
        } else if (d[3] == 0xFCu) {
            /* Monitor name string */
            size_t n = 0u;
            for (size_t c = 0u; c < 13u; ++c) {
                uint8_t ch = d[5u + c];
                if (ch == 0x0Au || ch == 0x00u) {
                    break;
                }
                out_info->monitor_name[n++] = (char)((ch >= 0x20u && ch <= 0x7Eu) ? ch : ' ');
            }
            while (n > 0u && out_info->monitor_name[n - 1u] == ' ') {
                n--;
            }
            out_info->monitor_name[n] = '\0';
        } else if (d[3] == 0xFDu) {
            /* Display range limits */
            out_info->min_v_hz = d[5];
            out_info->max_v_hz = d[6];
        }
    }

    /* Standard timings (bytes 38..53) */
    for (size_t off = 38u; off + 2u <= 54u; off += 2u) {
        uint8_t b0 = edid[off];
        uint8_t b1 = edid[off + 1u];
        if ((b0 == 0x01u && b1 == 0x01u) || (b0 == 0x00u && b1 == 0x00u)) {
            continue;
        }
        uint32_t w = ((uint32_t)b0 + 31u) * 8u;
        uint32_t ar = (uint32_t)((b1 >> 6) & 0x03u);
        uint32_t h = 0u;
        if (ar == 0u)      h = (w * 10u) / 16u;
        else if (ar == 1u) h = (w * 3u)  / 4u;
        else if (ar == 2u) h = (w * 4u)  / 5u;
        else               h = (w * 9u)  / 16u;
        uint32_t hz = (uint32_t)(b1 & 0x3Fu) + 60u;
        gapu_dcn_timing_t t;
        if (build_cvt_rb_timing(w, h, hz, &t)) {
            add_mode_unique(out_info, &t, false, false, t.h_active, t.v_active);
        }
    }

    /* Extension blocks (CEA-861 & DisplayID 1.3) */
    uint8_t ext_count = edid[126];
    size_t avail_exts = (len / 128u) - 1u;
    if (ext_count > avail_exts) {
        ext_count = (uint8_t)avail_exts;
    }
    if (ext_count > GAPU_DCN_MAX_EDID_BLOCKS - 1u) {
        ext_count = GAPU_DCN_MAX_EDID_BLOCKS - 1u;
    }
    for (uint8_t e = 0u; e < ext_count; ++e) {
        const uint8_t *blk = edid + ((size_t)(e + 1u) * 128u);
        if (blk[0] == 0x02u) {
            parse_cea_block(blk, out_info);
        } else if (blk[0] == 0x70u) {
            parse_displayid_block(blk, out_info);
        }
    }

    if (out_info->mode_count == 0u) {
        gapu_dcn_timing_t def;
        if (build_cvt_rb_timing(1920u, 1080u, 60u, &def)) {
            add_mode_unique(out_info, &def, false, true, 1920u, 1080u);
        }
    }

    synthesize_hidpi_and_sort(out_info);
    return true;
}

bool gapu_dcn_build_fallback_ladder(const gapu_dcn_timing_t *gop_timing,
                                    gapu_dcn_edid_info_t    *out_info) {
    if (gop_timing == NULL || out_info == NULL ||
        gop_timing->h_active < 640u || gop_timing->v_active < 480u) {
        return false;
    }
    memset(out_info, 0, sizeof(*out_info));
    out_info->valid           = true;
    out_info->bpc             = 8u;
    out_info->is_dp           = true;
    out_info->image_width_mm  = 600u;
    out_info->image_height_mm = 340u;
    memcpy(out_info->monitor_name, "GarnetAPU DCN", 14u);

    gapu_dcn_timing_t t = *gop_timing;
    if (t.refresh_hz == 0u) {
        t.refresh_hz = 60u;
    }
    add_mode_unique(out_info, &t, false, true, t.h_active, t.v_active);
    synthesize_hidpi_and_sort(out_info);
    return out_info->mode_count > 0u;
}
