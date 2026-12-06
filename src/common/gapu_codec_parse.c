/* SPDX-License-Identifier: MIT */
#include "gapu_codec_parse.h"

#include <string.h>

/* ===================== Bounds-Checked Bit Reader ===================== */

typedef struct {
    const uint8_t *data;
    size_t         byte_len;
    size_t         bit_pos;
    bool           overflow;
} gapu_br_t;

static void br_init(gapu_br_t *br, const uint8_t *data, size_t byte_len) {
    br->data     = data;
    br->byte_len = byte_len;
    br->bit_pos  = 0u;
    br->overflow = (data == NULL && byte_len > 0u);
}

static size_t br_bits_left(const gapu_br_t *br) {
    if (br->overflow) {
        return 0u;
    }
    size_t total_bits = br->byte_len * 8u;
    if (br->byte_len > (SIZE_MAX / 8u) || br->bit_pos >= total_bits) {
        return 0u;
    }
    return total_bits - br->bit_pos;
}

static uint32_t br_read_bits(gapu_br_t *br, unsigned n) {
    if (n == 0u) {
        return 0u;
    }
    if (n > 32u || br->overflow || br_bits_left(br) < (size_t)n) {
        br->overflow = true;
        return 0u;
    }
    uint32_t val = 0u;
    for (unsigned i = 0u; i < n; ++i) {
        size_t   byte_idx = br->bit_pos >> 3;
        unsigned bit_idx  = 7u - (unsigned)(br->bit_pos & 7u);
        uint32_t bit      = (uint32_t)((br->data[byte_idx] >> bit_idx) & 1u);
        val = (val << 1) | bit;
        br->bit_pos++;
    }
    return val;
}

static bool br_read_bit(gapu_br_t *br) {
    return br_read_bits(br, 1u) != 0u;
}

static int32_t br_read_su(gapu_br_t *br, unsigned n) {
    if (n == 0u || n > 32u) {
        br->overflow = true;
        return 0;
    }
    uint32_t v = br_read_bits(br, n);
    if (br->overflow) {
        return 0;
    }
    uint64_t sign_bit = 1ULL << (n - 1u);
    if ((uint64_t)v & sign_bit) {
        int64_t sv = (int64_t)v - (int64_t)(sign_bit << 1);
        return (int32_t)sv;
    }
    return (int32_t)v;
}

static void br_byte_align(gapu_br_t *br) {
    size_t rem = br->bit_pos & 7u;
    if (rem != 0u) {
        (void)br_read_bits(br, (unsigned)(8u - rem));
    }
}

static uint32_t br_read_uvlc(gapu_br_t *br) {
    unsigned leading_zeros = 0u;
    while (leading_zeros < 32u) {
        bool done = br_read_bit(br);
        if (br->overflow) {
            return 0u;
        }
        if (done) {
            break;
        }
        leading_zeros++;
    }
    if (leading_zeros >= 32u) {
        return 0xFFFFFFFFu;
    }
    if (leading_zeros == 0u) {
        return 0u;
    }
    uint32_t val = br_read_bits(br, leading_zeros);
    if (br->overflow) {
        return 0u;
    }
    uint64_t res = ((1ULL << leading_zeros) - 1ULL) + (uint64_t)val;
    return (res > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (uint32_t)res;
}

static unsigned u32_floor_log2(uint32_t x) {
    unsigned r = 0u;
    while (x > 1u) {
        x >>= 1;
        r++;
    }
    return r;
}

static uint32_t br_read_ns(gapu_br_t *br, uint32_t n) {
    if (n <= 1u) {
        return 0u;
    }
    unsigned w = u32_floor_log2(n) + 1u;
    uint32_t m = (uint32_t)((1ULL << w) - (uint64_t)n);
    uint32_t v = br_read_bits(br, w - 1u);
    if (br->overflow || v < m) {
        return v;
    }
    uint32_t extra = br_read_bits(br, 1u);
    return (v << 1) - m + extra;
}

static uint32_t read_le_u32(const uint8_t *p, unsigned nbytes) {
    uint32_t v = 0u;
    for (unsigned i = 0u; i < nbytes; ++i) {
        v |= ((uint32_t)p[i]) << (i * 8u);
    }
    return v;
}

static uint32_t av1_tile_log2(uint32_t blk_size, uint32_t target) {
    uint32_t k = 0u;
    while (k < 16u && (blk_size << k) < target) {
        k++;
    }
    return k;
}

static int8_t av1_read_delta_q(gapu_br_t *br) {
    if (!br_read_bit(br)) {
        return 0;
    }
    return (int8_t)br_read_su(br, 7u);
}

/* AV1 Section 5.9.25..5.9.28: subexponential signed decoding for global motion */
static int32_t av1_inverse_recenter(int32_t r, uint32_t v) {
    if (v > (uint32_t)(2 * r)) {
        return (int32_t)v;
    }
    if ((v & 1u) != 0u) {
        return r - (int32_t)((v + 1u) >> 1);
    }
    return r + (int32_t)(v >> 1);
}

static uint32_t av1_decode_unsigned_subexp_with_ref(gapu_br_t *br,
                                                    uint32_t   mx,
                                                    int32_t    r) {
    /* decode_subexp(mx) with k = 3 */
    const unsigned k = 3u;
    uint32_t       i = 0u;
    uint32_t       mk = 0u;
    uint32_t       v = 0u;
    for (;;) {
        unsigned b = (i > 0u) ? (k + i - 1u) : k;
        if (b >= 31u) {
            br->overflow = true;
            return 0u;
        }
        uint32_t a = 1u << b;
        if (mx <= mk + 3u * a) {
            v = br_read_ns(br, mx - mk) + mk;
            break;
        }
        if (br_read_bit(br)) {
            i++;
            mk += a;
        } else {
            v = br_read_bits(br, b) + mk;
            break;
        }
        if (br->overflow) {
            return 0u;
        }
    }
    if ((r * 2) <= (int32_t)mx) {
        return (uint32_t)av1_inverse_recenter(r, v);
    }
    return (uint32_t)((int32_t)mx - 1 - av1_inverse_recenter((int32_t)mx - 1 - r, v));
}

static int32_t av1_decode_signed_subexp_with_ref(gapu_br_t *br,
                                                 int32_t    low,
                                                 int32_t    high,
                                                 int32_t    r) {
    if (high <= low) {
        return low;
    }
    uint32_t mx = (uint32_t)(high - low);
    uint32_t x  = av1_decode_unsigned_subexp_with_ref(br, mx, r - low);
    return (int32_t)x + low;
}

static int32_t av1_read_global_param(gapu_br_t *br,
                                     uint8_t    type,
                                     unsigned   idx,
                                     bool       allow_hp_mv,
                                     int32_t    prev_param) {
    const int32_t prec_bits = 16; /* WARPEDMODEL_PREC_BITS */
    int32_t       abs_bits  = 12; /* GM_ALPHA_PREC_BITS */
    int32_t       prec_diff = prec_bits - abs_bits;
    int32_t       round_val = 1 << prec_diff;
    int32_t       sub       = 0;

    if (idx < 2u) {
        if (type == 1u) { /* TRANSLATION */
            abs_bits  = 9 - (allow_hp_mv ? 0 : 1);
            prec_diff = prec_bits - abs_bits;
            round_val = 1 << prec_diff;
        } else {
            abs_bits  = 12;
            prec_diff = prec_bits - abs_bits;
            round_val = 1 << prec_diff;
        }
    } else {
        abs_bits  = 12;
        prec_diff = prec_bits - abs_bits;
        round_val = 1 << prec_diff;
        if (idx == 2u || idx == 5u) {
            sub = 1 << abs_bits;
        }
    }

    int32_t mx  = 1 << abs_bits;
    int32_t r   = (prev_param >> prec_diff) - sub;
    int32_t val = av1_decode_signed_subexp_with_ref(br, -mx, mx + 1, r);
    return (val + sub) * round_val;
}

/* ===================== AV1 LEB128 & OBU Header ===================== */

gapu_codec_status_t gapu_av1_read_leb128(const uint8_t *buf,
                                         size_t         buf_len,
                                         uint32_t      *out_val,
                                         size_t        *out_bytes_read) {
    if (buf == NULL || out_val == NULL || out_bytes_read == NULL) {
        return GAPU_CODEC_ERR_INVALID_ARG;
    }
    *out_val        = 0u;
    *out_bytes_read = 0u;
    if (buf_len == 0u) {
        return GAPU_CODEC_ERR_TRUNCATED;
    }

    uint64_t value = 0u;
    for (size_t i = 0u; i < 8u; ++i) {
        if (i >= buf_len) {
            return GAPU_CODEC_ERR_TRUNCATED;
        }
        uint8_t byte = buf[i];
        value |= ((uint64_t)(byte & 0x7Fu)) << (i * 7u);
        if ((byte & 0x80u) == 0u) {
            if (value > 0xFFFFFFFFULL) {
                return GAPU_CODEC_ERR_SYNTAX;
            }
            *out_val        = (uint32_t)value;
            *out_bytes_read = i + 1u;
            return GAPU_CODEC_OK;
        }
    }
    return GAPU_CODEC_ERR_SYNTAX;
}

gapu_codec_status_t gapu_av1_read_obu_header(const uint8_t         *buf,
                                             size_t                 buf_len,
                                             gapu_av1_obu_header_t *out_hdr) {
    if (buf == NULL || out_hdr == NULL) {
        return GAPU_CODEC_ERR_INVALID_ARG;
    }
    memset(out_hdr, 0, sizeof(*out_hdr));
    if (buf_len < 1u) {
        return GAPU_CODEC_ERR_TRUNCATED;
    }

    uint8_t hdr0 = buf[0];
    if ((hdr0 & 0x80u) != 0u) {
        /* obu_forbidden_bit must be 0 */
        return GAPU_CODEC_ERR_SYNTAX;
    }
    out_hdr->obu_type       = (uint8_t)((hdr0 >> 3) & 0x0Fu);
    out_hdr->has_extension  = ((hdr0 & 0x04u) != 0u);
    out_hdr->has_size_field = ((hdr0 & 0x02u) != 0u);

    size_t pos = 1u;
    if (out_hdr->has_extension) {
        if (buf_len < 2u) {
            return GAPU_CODEC_ERR_TRUNCATED;
        }
        uint8_t ext = buf[1];
        if ((ext & 0x07u) != 0u) {
            return GAPU_CODEC_ERR_SYNTAX;
        }
        out_hdr->temporal_id = (uint8_t)((ext >> 5) & 0x07u);
        out_hdr->spatial_id  = (uint8_t)((ext >> 3) & 0x03u);
        pos = 2u;
    }

    size_t payload_size = 0u;
    if (out_hdr->has_size_field) {
        uint32_t leb_val = 0u;
        size_t   leb_len = 0u;
        gapu_codec_status_t st = gapu_av1_read_leb128(buf + pos, buf_len - pos, &leb_val, &leb_len);
        if (st != GAPU_CODEC_OK) {
            return st;
        }
        pos += leb_len;
        payload_size = (size_t)leb_val;
        if (payload_size > buf_len - pos) {
            return GAPU_CODEC_ERR_TRUNCATED;
        }
    } else {
        payload_size = buf_len - pos;
    }

    out_hdr->header_size    = pos;
    out_hdr->payload_offset = pos;
    out_hdr->payload_size   = payload_size;
    out_hdr->total_size     = pos + payload_size;
    return GAPU_CODEC_OK;
}

/* ===================== AV1 Sequence Header ===================== */

gapu_codec_status_t gapu_av1_parse_seq_header(const uint8_t      *payload,
                                              size_t              payload_len,
                                              gapu_av1_seq_hdr_t *out_seq) {
    if (payload == NULL || out_seq == NULL) {
        return GAPU_CODEC_ERR_INVALID_ARG;
    }
    memset(out_seq, 0, sizeof(*out_seq));
    if (payload_len == 0u) {
        return GAPU_CODEC_ERR_TRUNCATED;
    }

    gapu_br_t br;
    br_init(&br, payload, payload_len);

    out_seq->seq_profile = (uint8_t)br_read_bits(&br, 3u);
    if (out_seq->seq_profile > 2u) {
        return GAPU_CODEC_ERR_SYNTAX;
    }
    out_seq->still_picture                = br_read_bit(&br);
    out_seq->reduced_still_picture_header = br_read_bit(&br);

    if (out_seq->reduced_still_picture_header) {
        out_seq->operating_points_cnt = 1u;
        out_seq->seq_level_idx[0]     = (uint8_t)br_read_bits(&br, 5u);
    } else {
        out_seq->timing_info_present = br_read_bit(&br);
        uint8_t buf_delay_len = 0u;
        if (out_seq->timing_info_present) {
            (void)br_read_bits(&br, 32u); /* num_units_in_display_tick */
            (void)br_read_bits(&br, 32u); /* time_scale */
            if (br_read_bit(&br)) {       /* equal_picture_interval */
                (void)br_read_uvlc(&br);  /* num_ticks_per_picture_minus_1 */
            }
            out_seq->decoder_model_info_present = br_read_bit(&br);
            if (out_seq->decoder_model_info_present) {
                buf_delay_len = (uint8_t)(br_read_bits(&br, 5u) + 1u);
                (void)br_read_bits(&br, 32u); /* num_units_in_decoding_tick */
                (void)br_read_bits(&br, 5u);  /* buffer_removal_time_length_minus_1 */
                (void)br_read_bits(&br, 5u);  /* frame_presentation_time_length_minus_1 */
            }
        }
        out_seq->initial_display_delay_present = br_read_bit(&br);
        uint8_t op_cnt_m1 = (uint8_t)br_read_bits(&br, 5u);
        out_seq->operating_points_cnt = (uint8_t)(op_cnt_m1 + 1u);
        for (uint8_t i = 0u; i < out_seq->operating_points_cnt; ++i) {
            (void)br_read_bits(&br, 12u); /* operating_point_idc */
            uint8_t level = (uint8_t)br_read_bits(&br, 5u);
            out_seq->seq_level_idx[i] = level;
            out_seq->seq_tier[i]      = (level > 7u) ? (uint8_t)br_read_bits(&br, 1u) : 0u;
            if (out_seq->decoder_model_info_present) {
                if (br_read_bit(&br)) { /* decoder_model_present_for_this_op */
                    (void)br_read_bits(&br, buf_delay_len);
                    (void)br_read_bits(&br, buf_delay_len);
                    (void)br_read_bit(&br);
                }
            }
            if (out_seq->initial_display_delay_present) {
                if (br_read_bit(&br)) {
                    (void)br_read_bits(&br, 4u);
                }
            }
            if (br.overflow) {
                return GAPU_CODEC_ERR_TRUNCATED;
            }
        }
    }

    out_seq->frame_width_bits  = (uint8_t)(br_read_bits(&br, 4u) + 1u);
    out_seq->frame_height_bits = (uint8_t)(br_read_bits(&br, 4u) + 1u);
    out_seq->max_frame_width   = br_read_bits(&br, out_seq->frame_width_bits) + 1u;
    out_seq->max_frame_height  = br_read_bits(&br, out_seq->frame_height_bits) + 1u;

    if (!out_seq->reduced_still_picture_header) {
        out_seq->frame_id_numbers_present = br_read_bit(&br);
        if (out_seq->frame_id_numbers_present) {
            out_seq->delta_frame_id_length      = (uint8_t)(br_read_bits(&br, 4u) + 2u);
            out_seq->additional_frame_id_length = (uint8_t)(br_read_bits(&br, 3u) + 1u);
        }
    }

    out_seq->use_128x128_superblock   = br_read_bit(&br);
    out_seq->enable_filter_intra      = br_read_bit(&br);
    out_seq->enable_intra_edge_filter = br_read_bit(&br);

    if (out_seq->reduced_still_picture_header) {
        out_seq->seq_force_screen_content_tools = 2u; /* SELECT_SCREEN_CONTENT_TOOLS */
        out_seq->seq_force_integer_mv           = 2u; /* SELECT_INTEGER_MV */
        out_seq->order_hint_bits                = 0u;
    } else {
        out_seq->enable_interintra_compound = br_read_bit(&br);
        out_seq->enable_masked_compound     = br_read_bit(&br);
        out_seq->enable_warped_motion       = br_read_bit(&br);
        out_seq->enable_dual_filter         = br_read_bit(&br);
        out_seq->enable_order_hint          = br_read_bit(&br);
        if (out_seq->enable_order_hint) {
            out_seq->enable_jnt_comp      = br_read_bit(&br);
            out_seq->enable_ref_frame_mvs = br_read_bit(&br);
        }
        if (br_read_bit(&br)) { /* seq_choose_screen_content_tools */
            out_seq->seq_force_screen_content_tools = 2u;
        } else {
            out_seq->seq_force_screen_content_tools = (uint8_t)br_read_bits(&br, 1u);
        }
        if (out_seq->seq_force_screen_content_tools > 0u) {
            if (br_read_bit(&br)) { /* seq_choose_integer_mv */
                out_seq->seq_force_integer_mv = 2u;
            } else {
                out_seq->seq_force_integer_mv = (uint8_t)br_read_bits(&br, 1u);
            }
        } else {
            out_seq->seq_force_integer_mv = 2u;
        }
        if (out_seq->enable_order_hint) {
            out_seq->order_hint_bits = (uint8_t)(br_read_bits(&br, 3u) + 1u);
        } else {
            out_seq->order_hint_bits = 0u;
        }
    }

    out_seq->enable_superres    = br_read_bit(&br);
    out_seq->enable_cdef        = br_read_bit(&br);
    out_seq->enable_restoration = br_read_bit(&br);

    /* color_config() */
    bool high_bitdepth = br_read_bit(&br);
    if (out_seq->seq_profile == 2u && high_bitdepth) {
        bool twelve_bit   = br_read_bit(&br);
        out_seq->bit_depth = twelve_bit ? 12u : 10u;
    } else {
        out_seq->bit_depth = high_bitdepth ? 10u : 8u;
    }

    if (out_seq->seq_profile == 1u) {
        out_seq->mono_chrome = false;
    } else {
        out_seq->mono_chrome = br_read_bit(&br);
    }

    out_seq->color_description_present = br_read_bit(&br);
    if (out_seq->color_description_present) {
        out_seq->color_primaries          = (uint8_t)br_read_bits(&br, 8u);
        out_seq->transfer_characteristics = (uint8_t)br_read_bits(&br, 8u);
        out_seq->matrix_coefficients      = (uint8_t)br_read_bits(&br, 8u);
    } else {
        out_seq->color_primaries          = 2u; /* CP_UNSPECIFIED */
        out_seq->transfer_characteristics = 2u; /* TC_UNSPECIFIED */
        out_seq->matrix_coefficients      = 2u; /* MC_UNSPECIFIED */
    }

    if (out_seq->mono_chrome) {
        out_seq->color_range            = br_read_bit(&br);
        out_seq->subsampling_x          = 1u;
        out_seq->subsampling_y          = 1u;
        out_seq->chroma_sample_position = 0u;
        out_seq->separate_uv_delta_q    = false;
    } else if (out_seq->color_primaries == 1u &&
               out_seq->transfer_characteristics == 13u &&
               out_seq->matrix_coefficients == 0u) {
        /* sRGB identity matrix */
        out_seq->color_range   = true;
        out_seq->subsampling_x = 0u;
        out_seq->subsampling_y = 0u;
        out_seq->separate_uv_delta_q = br_read_bit(&br);
    } else {
        out_seq->color_range = br_read_bit(&br);
        if (out_seq->seq_profile == 0u) {
            out_seq->subsampling_x = 1u;
            out_seq->subsampling_y = 1u;
        } else if (out_seq->seq_profile == 1u) {
            out_seq->subsampling_x = 0u;
            out_seq->subsampling_y = 0u;
        } else {
            if (out_seq->bit_depth == 12u) {
                out_seq->subsampling_x = (uint8_t)br_read_bits(&br, 1u);
                out_seq->subsampling_y = out_seq->subsampling_x ? (uint8_t)br_read_bits(&br, 1u) : 0u;
            } else {
                out_seq->subsampling_x = 1u;
                out_seq->subsampling_y = 0u;
            }
        }
        if (out_seq->subsampling_x && out_seq->subsampling_y) {
            out_seq->chroma_sample_position = (uint8_t)br_read_bits(&br, 2u);
        }
        out_seq->separate_uv_delta_q = br_read_bit(&br);
    }

    out_seq->film_grain_params_present = br_read_bit(&br);

    if (br.overflow) {
        return GAPU_CODEC_ERR_TRUNCATED;
    }

    out_seq->valid = true;
    return GAPU_CODEC_OK;
}

gapu_codec_status_t gapu_av1_parse_av1c_config(const uint8_t      *av1c,
                                               size_t              av1c_len,
                                               gapu_av1_seq_hdr_t *out_seq) {
    if (av1c == NULL || out_seq == NULL) {
        return GAPU_CODEC_ERR_INVALID_ARG;
    }
    memset(out_seq, 0, sizeof(*out_seq));
    if (av1c_len < 4u) {
        return GAPU_CODEC_ERR_TRUNCATED;
    }
    /* Byte 0: marker(1)=1, version(7)=1 -> 0x81 */
    if (av1c[0] != 0x81u) {
        return GAPU_CODEC_ERR_SYNTAX;
    }

    /* Try parsing embedded configOBUs first if present. */
    size_t pos = 4u;
    while (pos < av1c_len) {
        gapu_av1_obu_header_t obu;
        gapu_codec_status_t st = gapu_av1_read_obu_header(av1c + pos, av1c_len - pos, &obu);
        if (st != GAPU_CODEC_OK || obu.total_size == 0u) {
            return (st == GAPU_CODEC_OK) ? GAPU_CODEC_ERR_SYNTAX : st;
        }
        if (obu.obu_type == GAPU_AV1_OBU_SEQUENCE_HEADER) {
            return gapu_av1_parse_seq_header(av1c + pos + obu.payload_offset,
                                             obu.payload_size, out_seq);
        }
        pos += obu.total_size;
    }

    /* Fallback: populate minimal fields from the 4-byte av1C header. */
    out_seq->seq_profile            = (uint8_t)((av1c[1] >> 5) & 0x07u);
    out_seq->seq_level_idx[0]       = (uint8_t)(av1c[1] & 0x1Fu);
    out_seq->seq_tier[0]            = (uint8_t)((av1c[2] >> 7) & 0x01u);
    bool high_bd                    = ((av1c[2] & 0x40u) != 0u);
    bool twelve_bd                  = ((av1c[2] & 0x20u) != 0u);
    out_seq->bit_depth              = (high_bd && twelve_bd) ? 12u : (high_bd ? 10u : 8u);
    out_seq->mono_chrome            = ((av1c[2] & 0x10u) != 0u);
    out_seq->subsampling_x          = (uint8_t)((av1c[2] >> 3) & 0x01u);
    out_seq->subsampling_y          = (uint8_t)((av1c[2] >> 2) & 0x01u);
    out_seq->chroma_sample_position = (uint8_t)(av1c[2] & 0x03u);
    out_seq->operating_points_cnt   = 1u;
    return GAPU_CODEC_ERR_NO_SEQ_HDR;
}

/* ===================== AV1 Frame Header Sub-Parsers ===================== */

static void av1_parse_superres_and_render(gapu_br_t                *br,
                                          const gapu_av1_seq_hdr_t *seq,
                                          gapu_av1_frame_hdr_t     *f) {
    f->upscaled_width = f->frame_width;
    if (seq->enable_superres && br_read_bit(br)) {
        f->use_superres   = true;
        f->superres_denom = (uint8_t)(br_read_bits(br, 3u) + 9u);
        f->frame_width    = (f->upscaled_width * 8u + (f->superres_denom / 2u)) / f->superres_denom;
    } else {
        f->use_superres   = false;
        f->superres_denom = 8u;
    }

    if (br_read_bit(br)) { /* render_and_frame_size_different */
        f->render_width  = br_read_bits(br, 16u) + 1u;
        f->render_height = br_read_bits(br, 16u) + 1u;
    } else {
        f->render_width  = f->upscaled_width;
        f->render_height = f->frame_height;
    }
}

static void av1_parse_frame_size(gapu_br_t                *br,
                                 const gapu_av1_seq_hdr_t *seq,
                                 gapu_av1_frame_hdr_t     *f) {
    if (f->frame_size_override_flag) {
        f->frame_width  = br_read_bits(br, seq->frame_width_bits) + 1u;
        f->frame_height = br_read_bits(br, seq->frame_height_bits) + 1u;
    } else {
        f->frame_width  = seq->max_frame_width;
        f->frame_height = seq->max_frame_height;
    }
    av1_parse_superres_and_render(br, seq, f);
}

static bool av1_parse_tile_info(gapu_br_t                *br,
                                const gapu_av1_seq_hdr_t *seq,
                                gapu_av1_frame_hdr_t     *f) {
    uint32_t mi_cols = 2u * ((f->frame_width + 7u) >> 3);
    uint32_t mi_rows = 2u * ((f->frame_height + 7u) >> 3);
    uint32_t sb_cols = seq->use_128x128_superblock ? ((mi_cols + 31u) >> 5) : ((mi_cols + 15u) >> 4);
    uint32_t sb_rows = seq->use_128x128_superblock ? ((mi_rows + 31u) >> 5) : ((mi_rows + 15u) >> 4);
    if (sb_cols == 0u) sb_cols = 1u;
    if (sb_rows == 0u) sb_rows = 1u;

    uint32_t sb_shift          = seq->use_128x128_superblock ? 5u : 4u;
    uint32_t sb_size           = sb_shift + 2u;
    uint32_t max_tile_width_sb = 4096u >> sb_size;
    uint32_t max_tile_area_sb  = (4096u * 2304u) >> (2u * sb_size);
    uint32_t min_log2_cols     = av1_tile_log2(max_tile_width_sb, sb_cols);
    uint32_t max_log2_cols     = av1_tile_log2(1u, sb_cols < GAPU_AV1_MAX_TILE_COLS ? sb_cols : GAPU_AV1_MAX_TILE_COLS);
    uint32_t max_log2_rows     = av1_tile_log2(1u, sb_rows < GAPU_AV1_MAX_TILE_ROWS ? sb_rows : GAPU_AV1_MAX_TILE_ROWS);
    uint32_t area_log2         = av1_tile_log2(max_tile_area_sb, sb_rows * sb_cols);
    uint32_t min_log2_tiles    = (min_log2_cols > area_log2) ? min_log2_cols : area_log2;

    f->uniform_tile_spacing_flag = br_read_bit(br);
    if (f->uniform_tile_spacing_flag) {
        uint32_t cols_log2 = min_log2_cols;
        while (cols_log2 < max_log2_cols && br_read_bit(br)) {
            cols_log2++;
        }
        uint32_t tile_w_sb = (sb_cols + (1u << cols_log2) - 1u) >> cols_log2;
        if (tile_w_sb == 0u) tile_w_sb = 1u;
        uint32_t i = 0u;
        for (uint32_t sb = 0u; sb < sb_cols && i < GAPU_AV1_MAX_TILE_COLS; sb += tile_w_sb) {
            f->tile_col_start_sb[i++] = (uint16_t)sb;
        }
        f->tile_col_start_sb[i] = (uint16_t)sb_cols;
        f->tile_cols            = (uint8_t)i;
        f->tile_cols_log2       = (uint8_t)cols_log2;

        uint32_t min_log2_rows = (min_log2_tiles > cols_log2) ? (min_log2_tiles - cols_log2) : 0u;
        uint32_t rows_log2     = min_log2_rows;
        while (rows_log2 < max_log2_rows && br_read_bit(br)) {
            rows_log2++;
        }
        uint32_t tile_h_sb = (sb_rows + (1u << rows_log2) - 1u) >> rows_log2;
        if (tile_h_sb == 0u) tile_h_sb = 1u;
        i = 0u;
        for (uint32_t sb = 0u; sb < sb_rows && i < GAPU_AV1_MAX_TILE_ROWS; sb += tile_h_sb) {
            f->tile_row_start_sb[i++] = (uint16_t)sb;
        }
        f->tile_row_start_sb[i] = (uint16_t)sb_rows;
        f->tile_rows            = (uint8_t)i;
        f->tile_rows_log2       = (uint8_t)rows_log2;
    } else {
        uint32_t widest_sb = 0u;
        uint32_t start_sb  = 0u;
        uint32_t cols      = 0u;
        while (start_sb < sb_cols) {
            if (cols >= GAPU_AV1_MAX_TILE_COLS) {
                return false;
            }
            f->tile_col_start_sb[cols] = (uint16_t)start_sb;
            uint32_t rem   = sb_cols - start_sb;
            uint32_t max_w = rem < max_tile_width_sb ? rem : max_tile_width_sb;
            uint32_t w     = br_read_ns(br, max_w) + 1u;
            if (br->overflow) {
                return false;
            }
            if (w > widest_sb) widest_sb = w;
            start_sb += w;
            cols++;
        }
        f->tile_col_start_sb[cols] = (uint16_t)sb_cols;
        f->tile_cols               = (uint8_t)cols;
        f->tile_cols_log2          = (uint8_t)av1_tile_log2(1u, cols);

        uint32_t max_area_sb = (min_log2_tiles > 0u) ? (max_tile_area_sb >> (min_log2_tiles + 1u))
                                                     : (sb_rows * sb_cols);
        if (max_area_sb == 0u) max_area_sb = 1u;
        uint32_t max_h_sb = widest_sb > 0u ? (max_area_sb / widest_sb) : sb_rows;
        if (max_h_sb == 0u) max_h_sb = 1u;

        start_sb      = 0u;
        uint32_t rows = 0u;
        while (start_sb < sb_rows) {
            if (rows >= GAPU_AV1_MAX_TILE_ROWS) {
                return false;
            }
            f->tile_row_start_sb[rows] = (uint16_t)start_sb;
            uint32_t rem   = sb_rows - start_sb;
            uint32_t max_h = rem < max_h_sb ? rem : max_h_sb;
            uint32_t h     = br_read_ns(br, max_h) + 1u;
            if (br->overflow) {
                return false;
            }
            start_sb += h;
            rows++;
        }
        f->tile_row_start_sb[rows] = (uint16_t)sb_rows;
        f->tile_rows               = (uint8_t)rows;
        f->tile_rows_log2          = (uint8_t)av1_tile_log2(1u, rows);
    }

    if (f->tile_cols_log2 > 0u || f->tile_rows_log2 > 0u) {
        f->context_update_tile_id = (uint16_t)br_read_bits(br, (unsigned)f->tile_cols_log2 +
                                                                   (unsigned)f->tile_rows_log2);
        f->tile_size_bytes        = (uint8_t)(br_read_bits(br, 2u) + 1u);
    } else {
        f->context_update_tile_id = 0u;
        f->tile_size_bytes        = 1u;
    }

    return !br->overflow && f->tile_cols > 0u && f->tile_rows > 0u;
}

static void av1_parse_segmentation(gapu_br_t *br, gapu_av1_frame_hdr_t *f) {
    static const uint8_t kSegBits[GAPU_AV1_SEG_LVL_MAX]   = { 8u, 6u, 6u, 6u, 6u, 3u, 0u, 0u };
    static const bool    kSegSigned[GAPU_AV1_SEG_LVL_MAX] = { true, true, true, true, true, false, false, false };

    f->segmentation_enabled = br_read_bit(br);
    if (!f->segmentation_enabled) {
        return;
    }
    if (f->primary_ref_frame == 7u) {
        f->segmentation_update_map      = true;
        f->segmentation_temporal_update = false;
        f->segmentation_update_data     = true;
    } else {
        f->segmentation_update_map = br_read_bit(br);
        if (f->segmentation_update_map) {
            f->segmentation_temporal_update = br_read_bit(br);
        }
        f->segmentation_update_data = br_read_bit(br);
    }

    if (f->segmentation_update_data) {
        for (uint8_t i = 0u; i < GAPU_AV1_MAX_SEGMENTS; ++i) {
            for (uint8_t j = 0u; j < GAPU_AV1_SEG_LVL_MAX; ++j) {
                if (br_read_bit(br)) {
                    f->seg_feature_mask[i] |= (uint8_t)(1u << j);
                    f->last_active_seg_id = i;
                    if (j >= 5u) {
                        f->preskip_seg_id = true;
                    }
                    uint8_t bits = kSegBits[j];
                    if (bits > 0u) {
                        if (kSegSigned[j]) {
                            f->seg_feature_data[i][j] = (int16_t)br_read_su(br, (unsigned)bits + 1u);
                        } else {
                            f->seg_feature_data[i][j] = (int16_t)br_read_bits(br, bits);
                        }
                    } else {
                        f->seg_feature_data[i][j] = 1;
                    }
                }
            }
        }
    }
}

static void av1_parse_film_grain(gapu_br_t                *br,
                                 const gapu_av1_seq_hdr_t *seq,
                                 gapu_av1_frame_hdr_t     *f) {
    if (!seq->film_grain_params_present || (!f->show_frame && !f->showable_frame)) {
        return;
    }
    gapu_av1_film_grain_t *fg = &f->film_grain;
    fg->apply_grain = br_read_bit(br);
    if (!fg->apply_grain) {
        return;
    }
    fg->grain_seed = (uint16_t)br_read_bits(br, 16u);
    if (f->frame_type == GAPU_AV1_FRAME_INTER) {
        fg->update_grain = br_read_bit(br);
    } else {
        fg->update_grain = true;
    }
    if (!fg->update_grain) {
        fg->film_grain_params_ref_idx = (uint8_t)br_read_bits(br, 3u);
        return;
    }

    fg->num_y_points = (uint8_t)br_read_bits(br, 4u);
    if (fg->num_y_points > 14u) {
        br->overflow = true;
        return;
    }
    for (uint8_t i = 0u; i < fg->num_y_points; ++i) {
        fg->point_y_value[i]   = (uint8_t)br_read_bits(br, 8u);
        fg->point_y_scaling[i] = (uint8_t)br_read_bits(br, 8u);
    }

    fg->chroma_scaling_from_luma = seq->mono_chrome ? false : br_read_bit(br);
    if (seq->mono_chrome || fg->chroma_scaling_from_luma ||
        (seq->subsampling_x == 1u && seq->subsampling_y == 1u && fg->num_y_points == 0u)) {
        fg->num_cb_points = 0u;
        fg->num_cr_points = 0u;
    } else {
        fg->num_cb_points = (uint8_t)br_read_bits(br, 4u);
        if (fg->num_cb_points > 10u) {
            br->overflow = true;
            return;
        }
        for (uint8_t i = 0u; i < fg->num_cb_points; ++i) {
            fg->point_cb_value[i]   = (uint8_t)br_read_bits(br, 8u);
            fg->point_cb_scaling[i] = (uint8_t)br_read_bits(br, 8u);
        }
        fg->num_cr_points = (uint8_t)br_read_bits(br, 4u);
        if (fg->num_cr_points > 10u) {
            br->overflow = true;
            return;
        }
        for (uint8_t i = 0u; i < fg->num_cr_points; ++i) {
            fg->point_cr_value[i]   = (uint8_t)br_read_bits(br, 8u);
            fg->point_cr_scaling[i] = (uint8_t)br_read_bits(br, 8u);
        }
    }

    fg->grain_scaling_minus_8 = (uint8_t)br_read_bits(br, 2u);
    fg->ar_coeff_lag          = (uint8_t)br_read_bits(br, 2u);
    unsigned num_pos_luma     = 2u * fg->ar_coeff_lag * (fg->ar_coeff_lag + 1u);
    unsigned num_pos_chroma   = num_pos_luma + (fg->num_y_points > 0u ? 1u : 0u);
    if (num_pos_luma > 24u || num_pos_chroma > 25u) {
        br->overflow = true;
        return;
    }
    if (fg->num_y_points > 0u) {
        for (unsigned i = 0u; i < num_pos_luma; ++i) {
            fg->ar_coeffs_y[i] = (int8_t)((int32_t)br_read_bits(br, 8u) - 128);
        }
    }
    if (fg->chroma_scaling_from_luma || fg->num_cb_points > 0u) {
        for (unsigned i = 0u; i < num_pos_chroma; ++i) {
            fg->ar_coeffs_cb[i] = (int8_t)((int32_t)br_read_bits(br, 8u) - 128);
        }
    }
    if (fg->chroma_scaling_from_luma || fg->num_cr_points > 0u) {
        for (unsigned i = 0u; i < num_pos_chroma; ++i) {
            fg->ar_coeffs_cr[i] = (int8_t)((int32_t)br_read_bits(br, 8u) - 128);
        }
    }
    fg->ar_coeff_shift_minus_6 = (uint8_t)br_read_bits(br, 2u);
    fg->grain_scale_shift      = (uint8_t)br_read_bits(br, 2u);
    if (fg->num_cb_points > 0u) {
        fg->cb_mult      = (uint8_t)br_read_bits(br, 8u);
        fg->cb_luma_mult = (uint8_t)br_read_bits(br, 8u);
        fg->cb_offset    = (uint16_t)br_read_bits(br, 9u);
    }
    if (fg->num_cr_points > 0u) {
        fg->cr_mult      = (uint8_t)br_read_bits(br, 8u);
        fg->cr_luma_mult = (uint8_t)br_read_bits(br, 8u);
        fg->cr_offset    = (uint16_t)br_read_bits(br, 9u);
    }
    fg->overlap_flag             = br_read_bit(br);
    fg->clip_to_restricted_range = br_read_bit(br);
}

/* ===================== AV1 Frame Header ===================== */

gapu_codec_status_t gapu_av1_parse_frame_header(const uint8_t               *payload,
                                                size_t                       payload_len,
                                                const gapu_av1_seq_hdr_t    *seq,
                                                const gapu_ref_frame_info_t  refs[GAPU_AV1_NUM_REF_FRAMES],
                                                gapu_av1_frame_hdr_t        *out_frame) {
    if (payload == NULL || seq == NULL || out_frame == NULL) {
        return GAPU_CODEC_ERR_INVALID_ARG;
    }
    memset(out_frame, 0, sizeof(*out_frame));
    if (!seq->valid) {
        return GAPU_CODEC_ERR_NO_SEQ_HDR;
    }
    if (payload_len == 0u) {
        return GAPU_CODEC_ERR_TRUNCATED;
    }

    /* Default AV1 loop filter ref/mode deltas (Section 5.9.11). */
    out_frame->loop_filter_ref_deltas[0] = 1;
    out_frame->loop_filter_ref_deltas[1] = 0;
    out_frame->loop_filter_ref_deltas[2] = 0;
    out_frame->loop_filter_ref_deltas[3] = 0;
    out_frame->loop_filter_ref_deltas[4] = -1;
    out_frame->loop_filter_ref_deltas[5] = 0;
    out_frame->loop_filter_ref_deltas[6] = -1;
    out_frame->loop_filter_ref_deltas[7] = -1;
    out_frame->qm_y = 15u;
    out_frame->qm_u = 15u;
    out_frame->qm_v = 15u;

    gapu_br_t br;
    br_init(&br, payload, payload_len);

    uint8_t id_len = seq->frame_id_numbers_present
                         ? (uint8_t)(seq->additional_frame_id_length + seq->delta_frame_id_length)
                         : 0u;
    const uint8_t all_frames = 0xFFu;

    if (seq->reduced_still_picture_header) {
        out_frame->show_existing_frame        = false;
        out_frame->frame_type                 = GAPU_AV1_FRAME_KEY;
        out_frame->show_frame                 = true;
        out_frame->showable_frame             = false;
        out_frame->error_resilient_mode       = true;
        out_frame->disable_cdf_update         = false;
        out_frame->allow_screen_content_tools = (seq->seq_force_screen_content_tools == 2u)
                                                    ? false
                                                    : (seq->seq_force_screen_content_tools != 0u);
        out_frame->force_integer_mv           = true;
        out_frame->frame_size_override_flag   = false;
        out_frame->primary_ref_frame          = 7u;
        out_frame->refresh_frame_flags        = all_frames;
        av1_parse_frame_size(&br, seq, out_frame);
    } else {
        out_frame->show_existing_frame = br_read_bit(&br);
        if (out_frame->show_existing_frame) {
            out_frame->frame_to_show_map_idx = (uint8_t)br_read_bits(&br, 3u);
            if (seq->frame_id_numbers_present && id_len > 0u) {
                (void)br_read_bits(&br, id_len);
            }
            if (br.overflow) {
                return GAPU_CODEC_ERR_TRUNCATED;
            }
            br_byte_align(&br);
            out_frame->header_bytes_consumed = (uint32_t)(br.bit_pos >> 3);
            out_frame->valid                 = true;
            return GAPU_CODEC_OK;
        }

        out_frame->frame_type = (uint8_t)br_read_bits(&br, 2u);
        out_frame->show_frame = br_read_bit(&br);
        if (out_frame->show_frame) {
            out_frame->showable_frame = (out_frame->frame_type != GAPU_AV1_FRAME_KEY);
        } else {
            out_frame->showable_frame = br_read_bit(&br);
        }

        const bool frame_is_intra = (out_frame->frame_type == GAPU_AV1_FRAME_KEY ||
                                     out_frame->frame_type == GAPU_AV1_FRAME_INTRA_ONLY);

        if (out_frame->frame_type == GAPU_AV1_FRAME_SWITCH ||
            (out_frame->frame_type == GAPU_AV1_FRAME_KEY && out_frame->show_frame)) {
            out_frame->error_resilient_mode = true;
        } else {
            out_frame->error_resilient_mode = br_read_bit(&br);
        }

        out_frame->disable_cdf_update = br_read_bit(&br);
        if (seq->seq_force_screen_content_tools == 2u) {
            out_frame->allow_screen_content_tools = br_read_bit(&br);
        } else {
            out_frame->allow_screen_content_tools = (seq->seq_force_screen_content_tools != 0u);
        }

        if (out_frame->allow_screen_content_tools) {
            if (seq->seq_force_integer_mv == 2u) {
                out_frame->force_integer_mv = br_read_bit(&br);
            } else {
                out_frame->force_integer_mv = (seq->seq_force_integer_mv != 0u);
            }
        } else {
            out_frame->force_integer_mv = false;
        }
        if (frame_is_intra) {
            out_frame->force_integer_mv = true;
        }

        if (seq->frame_id_numbers_present && id_len > 0u) {
            out_frame->current_frame_id = br_read_bits(&br, id_len);
        }

        if (out_frame->frame_type == GAPU_AV1_FRAME_SWITCH) {
            out_frame->frame_size_override_flag = true;
        } else if (seq->reduced_still_picture_header) {
            out_frame->frame_size_override_flag = false;
        } else {
            out_frame->frame_size_override_flag = br_read_bit(&br);
        }

        if (seq->enable_order_hint && seq->order_hint_bits > 0u) {
            out_frame->order_hint = (uint8_t)br_read_bits(&br, seq->order_hint_bits);
        }

        if (frame_is_intra || out_frame->error_resilient_mode) {
            out_frame->primary_ref_frame = 7u;
        } else {
            out_frame->primary_ref_frame = (uint8_t)br_read_bits(&br, 3u);
        }

        if (out_frame->frame_type == GAPU_AV1_FRAME_KEY && out_frame->show_frame) {
            out_frame->refresh_frame_flags = all_frames;
        } else {
            out_frame->refresh_frame_flags = (uint8_t)br_read_bits(&br, 8u);
        }

        if ((!frame_is_intra || out_frame->refresh_frame_flags != all_frames) &&
            out_frame->error_resilient_mode && seq->enable_order_hint) {
            for (uint8_t i = 0u; i < GAPU_AV1_NUM_REF_FRAMES; ++i) {
                (void)br_read_bits(&br, seq->order_hint_bits); /* ref_order_hint[i] */
            }
        }

        if (frame_is_intra) {
            av1_parse_frame_size(&br, seq, out_frame);
            if (out_frame->allow_screen_content_tools &&
                out_frame->upscaled_width == out_frame->frame_width) {
                out_frame->allow_intrabc = br_read_bit(&br);
            }
        } else {
            if (!seq->enable_order_hint) {
                out_frame->frame_refs_short_signaling = false;
            } else {
                out_frame->frame_refs_short_signaling = br_read_bit(&br);
                if (out_frame->frame_refs_short_signaling) {
                    out_frame->ref_frame_idx[0] = (uint8_t)br_read_bits(&br, 3u); /* last */
                    out_frame->ref_frame_idx[3] = (uint8_t)br_read_bits(&br, 3u); /* golden */
                }
            }

            for (uint8_t i = 0u; i < GAPU_AV1_REFS_PER_FRAME; ++i) {
                if (!out_frame->frame_refs_short_signaling) {
                    out_frame->ref_frame_idx[i] = (uint8_t)br_read_bits(&br, 3u);
                }
                if (seq->frame_id_numbers_present && seq->delta_frame_id_length > 0u) {
                    (void)br_read_bits(&br, seq->delta_frame_id_length);
                }
            }

            if (out_frame->frame_size_override_flag && !out_frame->error_resilient_mode) {
                bool found_ref = false;
                for (uint8_t i = 0u; i < GAPU_AV1_REFS_PER_FRAME; ++i) {
                    if (br_read_bit(&br)) {
                        uint8_t slot = out_frame->ref_frame_idx[i] & 7u;
                        if (refs != NULL && refs[slot].valid &&
                            refs[slot].width > 0u && refs[slot].height > 0u) {
                            out_frame->frame_width  = refs[slot].width;
                            out_frame->frame_height = refs[slot].height;
                        } else {
                            out_frame->frame_width  = seq->max_frame_width;
                            out_frame->frame_height = seq->max_frame_height;
                        }
                        found_ref = true;
                        break;
                    }
                }
                if (!found_ref) {
                    av1_parse_frame_size(&br, seq, out_frame);
                } else {
                    av1_parse_superres_and_render(&br, seq, out_frame);
                }
            } else {
                av1_parse_frame_size(&br, seq, out_frame);
            }

            out_frame->allow_high_precision_mv = out_frame->force_integer_mv ? false : br_read_bit(&br);
            if (br_read_bit(&br)) {
                out_frame->interpolation_filter = 4u; /* SWITCHABLE */
            } else {
                out_frame->interpolation_filter = (uint8_t)br_read_bits(&br, 2u);
            }
            out_frame->is_motion_mode_switchable = br_read_bit(&br);
            if (out_frame->error_resilient_mode || !seq->enable_ref_frame_mvs) {
                out_frame->use_ref_frame_mvs = false;
            } else {
                out_frame->use_ref_frame_mvs = br_read_bit(&br);
            }
        }

        if (!out_frame->disable_cdf_update) {
            out_frame->disable_frame_end_update_cdf = br_read_bit(&br);
        } else {
            out_frame->disable_frame_end_update_cdf = true;
        }
    }

    if (br.overflow) {
        return GAPU_CODEC_ERR_TRUNCATED;
    }

    /* tile_info() */
    if (!av1_parse_tile_info(&br, seq, out_frame)) {
        return br.overflow ? GAPU_CODEC_ERR_TRUNCATED : GAPU_CODEC_ERR_SYNTAX;
    }

    /* quantization_params() */
    out_frame->base_q_idx   = (uint8_t)br_read_bits(&br, 8u);
    out_frame->delta_q_y_dc = av1_read_delta_q(&br);
    if (!seq->mono_chrome) {
        bool diff_uv_delta = seq->separate_uv_delta_q ? br_read_bit(&br) : false;
        out_frame->delta_q_u_dc = av1_read_delta_q(&br);
        out_frame->delta_q_u_ac = av1_read_delta_q(&br);
        if (diff_uv_delta) {
            out_frame->delta_q_v_dc = av1_read_delta_q(&br);
            out_frame->delta_q_v_ac = av1_read_delta_q(&br);
        } else {
            out_frame->delta_q_v_dc = out_frame->delta_q_u_dc;
            out_frame->delta_q_v_ac = out_frame->delta_q_u_ac;
        }
    }
    out_frame->using_qmatrix = br_read_bit(&br);
    if (out_frame->using_qmatrix) {
        out_frame->qm_y = (uint8_t)br_read_bits(&br, 4u);
        out_frame->qm_u = (uint8_t)br_read_bits(&br, 4u);
        out_frame->qm_v = seq->separate_uv_delta_q ? (uint8_t)br_read_bits(&br, 4u) : out_frame->qm_u;
    }

    /* segmentation_params() */
    av1_parse_segmentation(&br, out_frame);

    /* delta_q_params() */
    if (out_frame->base_q_idx > 0u) {
        out_frame->delta_q_present = br_read_bit(&br);
    }
    if (out_frame->delta_q_present) {
        out_frame->delta_q_res = (uint8_t)br_read_bits(&br, 2u);
    }

    /* delta_lf_params() */
    if (out_frame->delta_q_present && !out_frame->allow_intrabc) {
        out_frame->delta_lf_present = br_read_bit(&br);
        if (out_frame->delta_lf_present) {
            out_frame->delta_lf_res   = (uint8_t)br_read_bits(&br, 2u);
            out_frame->delta_lf_multi = br_read_bit(&br);
        }
    }

    /* Compute coded_lossless / all_lossless */
    out_frame->coded_lossless = (out_frame->base_q_idx == 0u &&
                                 out_frame->delta_q_y_dc == 0 &&
                                 out_frame->delta_q_u_dc == 0 &&
                                 out_frame->delta_q_u_ac == 0 &&
                                 out_frame->delta_q_v_dc == 0 &&
                                 out_frame->delta_q_v_ac == 0 &&
                                 !out_frame->segmentation_enabled);
    out_frame->all_lossless = out_frame->coded_lossless &&
                              (out_frame->frame_width == out_frame->upscaled_width);

    /* loop_filter_params() */
    if (!out_frame->coded_lossless && !out_frame->allow_intrabc) {
        out_frame->loop_filter_level[0] = (uint8_t)br_read_bits(&br, 6u);
        out_frame->loop_filter_level[1] = (uint8_t)br_read_bits(&br, 6u);
        if (!seq->mono_chrome &&
            (out_frame->loop_filter_level[0] != 0u || out_frame->loop_filter_level[1] != 0u)) {
            out_frame->loop_filter_level[2] = (uint8_t)br_read_bits(&br, 6u);
            out_frame->loop_filter_level[3] = (uint8_t)br_read_bits(&br, 6u);
        }
        out_frame->loop_filter_sharpness     = (uint8_t)br_read_bits(&br, 3u);
        out_frame->loop_filter_delta_enabled = br_read_bit(&br);
        if (out_frame->loop_filter_delta_enabled) {
            out_frame->loop_filter_delta_update = br_read_bit(&br);
            if (out_frame->loop_filter_delta_update) {
                for (uint8_t i = 0u; i < GAPU_AV1_NUM_REF_FRAMES; ++i) {
                    if (br_read_bit(&br)) {
                        out_frame->loop_filter_ref_deltas[i] = (int8_t)br_read_su(&br, 7u);
                    }
                }
                for (uint8_t i = 0u; i < 2u; ++i) {
                    if (br_read_bit(&br)) {
                        out_frame->loop_filter_mode_deltas[i] = (int8_t)br_read_su(&br, 7u);
                    }
                }
            }
        }
    }

    /* cdef_params() */
    if (!out_frame->coded_lossless && !out_frame->allow_intrabc && seq->enable_cdef) {
        out_frame->cdef_damping = (uint8_t)(br_read_bits(&br, 2u) + 3u);
        out_frame->cdef_bits    = (uint8_t)br_read_bits(&br, 2u);
        unsigned cdef_cnt       = 1u << out_frame->cdef_bits;
        for (unsigned i = 0u; i < cdef_cnt; ++i) {
            out_frame->cdef_y_pri_strength[i] = (uint8_t)br_read_bits(&br, 4u);
            out_frame->cdef_y_sec_strength[i] = (uint8_t)br_read_bits(&br, 2u);
            if (!seq->mono_chrome) {
                out_frame->cdef_uv_pri_strength[i] = (uint8_t)br_read_bits(&br, 4u);
                out_frame->cdef_uv_sec_strength[i] = (uint8_t)br_read_bits(&br, 2u);
            }
        }
    }

    /* lr_params() */
    if (!out_frame->all_lossless && !out_frame->allow_intrabc && seq->enable_restoration) {
        static const uint8_t kRemapLr[4] = {
            GAPU_AV1_RESTORE_NONE,
            GAPU_AV1_RESTORE_SWITCHABLE,
            GAPU_AV1_RESTORE_WIENER,
            GAPU_AV1_RESTORE_SGRPROJ
        };
        bool uses_lr        = false;
        bool uses_chroma_lr = false;
        unsigned planes     = seq->mono_chrome ? 1u : 3u;
        for (unsigned p = 0u; p < planes; ++p) {
            uint8_t t = (uint8_t)br_read_bits(&br, 2u);
            out_frame->lr_type[p] = kRemapLr[t & 3u];
            if (out_frame->lr_type[p] != GAPU_AV1_RESTORE_NONE) {
                uses_lr = true;
                if (p > 0u) uses_chroma_lr = true;
            }
        }
        if (uses_lr) {
            if (seq->use_128x128_superblock) {
                out_frame->lr_unit_shift = (uint8_t)(br_read_bits(&br, 1u) + 1u);
            } else {
                out_frame->lr_unit_shift = (uint8_t)br_read_bits(&br, 1u);
                if (out_frame->lr_unit_shift != 0u) {
                    out_frame->lr_unit_shift = (uint8_t)(out_frame->lr_unit_shift + br_read_bits(&br, 1u));
                }
            }
            if (seq->subsampling_x && seq->subsampling_y && uses_chroma_lr) {
                out_frame->lr_uv_shift = (uint8_t)br_read_bits(&br, 1u);
            }
        }
    }

    /* tx_mode() */
    if (out_frame->coded_lossless) {
        out_frame->tx_mode = 0u; /* ONLY_4X4 */
    } else {
        out_frame->tx_mode = br_read_bit(&br) ? 2u : 1u; /* TX_MODE_SELECT : TX_MODE_LARGEST */
    }

    const bool frame_is_intra = (out_frame->frame_type == GAPU_AV1_FRAME_KEY ||
                                 out_frame->frame_type == GAPU_AV1_FRAME_INTRA_ONLY);

    /* frame_reference_mode() */
    if (!frame_is_intra) {
        out_frame->reference_select = br_read_bit(&br);
    }

    /* skip_mode_params() */
    if (!frame_is_intra && out_frame->reference_select && seq->enable_order_hint) {
        /* Read skip_mode_present when forward+backward refs exist; guard safely. */
        bool has_fwd_bwd = false;
        if (refs != NULL) {
            for (uint8_t i = 0u; i < GAPU_AV1_REFS_PER_FRAME; ++i) {
                uint8_t slot = out_frame->ref_frame_idx[i] & 7u;
                if (refs[slot].valid && refs[slot].order_hint != out_frame->order_hint) {
                    has_fwd_bwd = true;
                    break;
                }
            }
        }
        if (has_fwd_bwd) {
            out_frame->skip_mode_present = br_read_bit(&br);
        }
    }

    /* allow_warped_motion */
    if (!frame_is_intra && !out_frame->error_resilient_mode && seq->enable_warped_motion) {
        out_frame->allow_warped_motion = br_read_bit(&br);
    }

    /* reduced_tx_set */
    out_frame->reduced_tx_set = br_read_bit(&br);

    /* global_motion_params() */
    for (uint8_t ref = 0u; ref < GAPU_AV1_NUM_REF_FRAMES; ++ref) {
        out_frame->global_motion[ref].gm_type      = 0u; /* IDENTITY */
        out_frame->global_motion[ref].gm_params[0] = 0;
        out_frame->global_motion[ref].gm_params[1] = 0;
        out_frame->global_motion[ref].gm_params[2] = 1 << 16;
        out_frame->global_motion[ref].gm_params[3] = 0;
        out_frame->global_motion[ref].gm_params[4] = 0;
        out_frame->global_motion[ref].gm_params[5] = 1 << 16;
    }
    if (!frame_is_intra) {
        for (uint8_t ref = 1u; ref < GAPU_AV1_NUM_REF_FRAMES; ++ref) {
            uint8_t gm_type = 0u;
            if (br_read_bit(&br)) {
                if (br_read_bit(&br)) {
                    gm_type = 2u; /* ROTZOOM */
                } else {
                    gm_type = br_read_bit(&br) ? 1u : 3u; /* TRANSLATION : AFFINE */
                }
            }
            out_frame->global_motion[ref].gm_type = gm_type;
            if (gm_type >= 2u) {
                out_frame->global_motion[ref].gm_params[2] =
                    av1_read_global_param(&br, gm_type, 2u, out_frame->allow_high_precision_mv, 1 << 16);
                out_frame->global_motion[ref].gm_params[3] =
                    av1_read_global_param(&br, gm_type, 3u, out_frame->allow_high_precision_mv, 0);
                if (gm_type == 3u) {
                    out_frame->global_motion[ref].gm_params[4] =
                        av1_read_global_param(&br, gm_type, 4u, out_frame->allow_high_precision_mv, 0);
                    out_frame->global_motion[ref].gm_params[5] =
                        av1_read_global_param(&br, gm_type, 5u, out_frame->allow_high_precision_mv, 1 << 16);
                } else {
                    out_frame->global_motion[ref].gm_params[4] = -out_frame->global_motion[ref].gm_params[3];
                    out_frame->global_motion[ref].gm_params[5] = out_frame->global_motion[ref].gm_params[2];
                }
            }
            if (gm_type >= 1u) {
                out_frame->global_motion[ref].gm_params[0] =
                    av1_read_global_param(&br, gm_type, 0u, out_frame->allow_high_precision_mv, 0);
                out_frame->global_motion[ref].gm_params[1] =
                    av1_read_global_param(&br, gm_type, 1u, out_frame->allow_high_precision_mv, 0);
            }
        }
    }

    /* film_grain_params() */
    av1_parse_film_grain(&br, seq, out_frame);

    if (br.overflow) {
        return GAPU_CODEC_ERR_TRUNCATED;
    }

    br_byte_align(&br);
    out_frame->header_bytes_consumed = (uint32_t)(br.bit_pos >> 3);
    out_frame->valid                 = true;
    return GAPU_CODEC_OK;
}

/* ===================== AV1 Tile Group ===================== */

gapu_codec_status_t gapu_av1_parse_tile_group(const uint8_t        *payload,
                                              size_t                payload_len,
                                              uint32_t              packet_base_offset,
                                              bool                  is_obu_frame,
                                              gapu_av1_frame_hdr_t *io_frame) {
    if (payload == NULL || io_frame == NULL || !io_frame->valid) {
        return GAPU_CODEC_ERR_INVALID_ARG;
    }
    uint32_t num_tiles = (uint32_t)io_frame->tile_cols * (uint32_t)io_frame->tile_rows;
    if (num_tiles == 0u || num_tiles > GAPU_AV1_MAX_TILES) {
        return GAPU_CODEC_ERR_TOO_MANY_TILES;
    }
    if (payload_len == 0u) {
        return GAPU_CODEC_ERR_TRUNCATED;
    }

    gapu_br_t br;
    br_init(&br, payload, payload_len);

    bool tile_start_end_present = false;
    if (num_tiles > 1u) {
        tile_start_end_present = br_read_bit(&br);
    }

    uint32_t tg_start = 0u;
    uint32_t tg_end   = num_tiles - 1u;
    if (!is_obu_frame && tile_start_end_present) {
        unsigned tile_bits = (unsigned)io_frame->tile_cols_log2 + (unsigned)io_frame->tile_rows_log2;
        if (tile_bits > 0u) {
            tg_start = br_read_bits(&br, tile_bits);
            tg_end   = br_read_bits(&br, tile_bits);
        }
    } else if (is_obu_frame && tile_start_end_present) {
        /* Per AV1 spec Section 5.11.1, tile_start_and_end_present_flag must be 0 in OBU_FRAME. */
        return GAPU_CODEC_ERR_SYNTAX;
    }

    br_byte_align(&br);
    if (br.overflow || tg_start > tg_end || tg_end >= num_tiles) {
        return br.overflow ? GAPU_CODEC_ERR_TRUNCATED : GAPU_CODEC_ERR_SYNTAX;
    }

    size_t pos       = br.bit_pos >> 3;
    uint8_t sz_bytes = io_frame->tile_size_bytes;
    if (sz_bytes < 1u || sz_bytes > 4u) {
        return GAPU_CODEC_ERR_SYNTAX;
    }

    for (uint32_t t = tg_start; t <= tg_end; ++t) {
        if (io_frame->tile_count >= GAPU_AV1_MAX_TILES) {
            return GAPU_CODEC_ERR_TOO_MANY_TILES;
        }
        uint32_t tile_sz = 0u;
        if (t == tg_end) {
            if (pos > payload_len) {
                return GAPU_CODEC_ERR_TRUNCATED;
            }
            tile_sz = (uint32_t)(payload_len - pos);
        } else {
            if (payload_len - pos < (size_t)sz_bytes) {
                return GAPU_CODEC_ERR_TRUNCATED;
            }
            tile_sz = read_le_u32(payload + pos, sz_bytes) + 1u;
            pos += (size_t)sz_bytes;
            if ((size_t)tile_sz > payload_len - pos) {
                return GAPU_CODEC_ERR_TRUNCATED;
            }
        }
        if ((uint64_t)packet_base_offset + (uint64_t)pos > UINT32_MAX) {
            return GAPU_CODEC_ERR_SYNTAX;
        }
        io_frame->tiles[io_frame->tile_count].offset = packet_base_offset + (uint32_t)pos;
        io_frame->tiles[io_frame->tile_count].size   = tile_sz;
        io_frame->tile_count++;
        pos += (size_t)tile_sz;
    }

    return GAPU_CODEC_OK;
}

/* ===================== AV1 Packet Walker ===================== */

gapu_codec_status_t gapu_av1_parse_packet(const uint8_t               *packet,
                                          size_t                       packet_len,
                                          gapu_av1_seq_hdr_t          *io_seq,
                                          const gapu_ref_frame_info_t  refs[GAPU_AV1_NUM_REF_FRAMES],
                                          gapu_av1_frame_hdr_t        *out_frame) {
    if (packet == NULL || io_seq == NULL || out_frame == NULL) {
        return GAPU_CODEC_ERR_INVALID_ARG;
    }
    memset(out_frame, 0, sizeof(*out_frame));
    if (packet_len == 0u) {
        return GAPU_CODEC_ERR_TRUNCATED;
    }

    size_t pos       = 0u;
    bool   got_frame = false;

    while (pos < packet_len) {
        gapu_av1_obu_header_t obu;
        gapu_codec_status_t st = gapu_av1_read_obu_header(packet + pos, packet_len - pos, &obu);
        if (st != GAPU_CODEC_OK || obu.total_size == 0u) {
            return (st == GAPU_CODEC_OK) ? GAPU_CODEC_ERR_SYNTAX : st;
        }

        const uint8_t *payload = packet + pos + obu.payload_offset;
        size_t         plen    = obu.payload_size;

        switch (obu.obu_type) {
        case GAPU_AV1_OBU_SEQUENCE_HEADER:
            st = gapu_av1_parse_seq_header(payload, plen, io_seq);
            if (st != GAPU_CODEC_OK) {
                return st;
            }
            break;

        case GAPU_AV1_OBU_FRAME_HEADER:
            st = gapu_av1_parse_frame_header(payload, plen, io_seq, refs, out_frame);
            if (st != GAPU_CODEC_OK) {
                return st;
            }
            got_frame = true;
            break;

        case GAPU_AV1_OBU_FRAME: {
            st = gapu_av1_parse_frame_header(payload, plen, io_seq, refs, out_frame);
            if (st != GAPU_CODEC_OK) {
                return st;
            }
            got_frame = true;
            if (!out_frame->show_existing_frame) {
                if (out_frame->header_bytes_consumed > plen) {
                    return GAPU_CODEC_ERR_TRUNCATED;
                }
                size_t tg_off = pos + obu.payload_offset + (size_t)out_frame->header_bytes_consumed;
                if (tg_off > UINT32_MAX) {
                    return GAPU_CODEC_ERR_SYNTAX;
                }
                st = gapu_av1_parse_tile_group(
                    payload + out_frame->header_bytes_consumed,
                    plen - out_frame->header_bytes_consumed,
                    (uint32_t)tg_off,
                    true,
                    out_frame);
                if (st != GAPU_CODEC_OK) {
                    return st;
                }
            }
            break;
        }

        case GAPU_AV1_OBU_TILE_GROUP:
            if (!got_frame) {
                return GAPU_CODEC_ERR_NO_FRAME;
            }
            if (pos + obu.payload_offset > UINT32_MAX) {
                return GAPU_CODEC_ERR_SYNTAX;
            }
            st = gapu_av1_parse_tile_group(payload, plen,
                                           (uint32_t)(pos + obu.payload_offset),
                                           false, out_frame);
            if (st != GAPU_CODEC_OK) {
                return st;
            }
            break;

        case GAPU_AV1_OBU_TEMPORAL_DELIMITER:
        case GAPU_AV1_OBU_METADATA:
        case GAPU_AV1_OBU_REDUNDANT_FRAME_HEADER:
        case GAPU_AV1_OBU_TILE_LIST:
        case GAPU_AV1_OBU_PADDING:
        default:
            break;
        }

        pos += obu.total_size;
    }

    return got_frame ? GAPU_CODEC_OK : GAPU_CODEC_ERR_NO_FRAME;
}

/* ===================== VP9 Superframe Parser ===================== */

gapu_codec_status_t gapu_vp9_parse_superframe(const uint8_t         *packet,
                                              size_t                 packet_len,
                                              gapu_vp9_superframe_t *out_sf) {
    if (packet == NULL || out_sf == NULL) {
        return GAPU_CODEC_ERR_INVALID_ARG;
    }
    memset(out_sf, 0, sizeof(*out_sf));
    if (packet_len == 0u || packet_len > UINT32_MAX) {
        return GAPU_CODEC_ERR_TRUNCATED;
    }

    uint8_t marker = packet[packet_len - 1u];
    if ((marker & 0xE0u) == 0xC0u) {
        unsigned bytes_per_sz = ((marker >> 3) & 0x03u) + 1u;
        unsigned num_frames   = (marker & 0x07u) + 1u;
        size_t   index_size   = 2u + (size_t)num_frames * (size_t)bytes_per_sz;

        if (packet_len >= index_size && packet[packet_len - index_size] == marker) {
            size_t payload_limit = packet_len - index_size;
            size_t idx_pos       = packet_len - index_size + 1u;
            size_t offset        = 0u;

            for (unsigned i = 0u; i < num_frames; ++i) {
                uint32_t fsz = read_le_u32(packet + idx_pos + (size_t)i * bytes_per_sz, bytes_per_sz);
                if (fsz == 0u || (size_t)fsz > payload_limit - offset) {
                    return GAPU_CODEC_ERR_SYNTAX;
                }
                out_sf->frame_offsets[i] = (uint32_t)offset;
                out_sf->frame_sizes[i]   = fsz;
                offset += (size_t)fsz;
            }
            out_sf->is_superframe = true;
            out_sf->num_frames    = (uint8_t)num_frames;
            return GAPU_CODEC_OK;
        }
    }

    /* Regular single-frame VP9 packet. */
    out_sf->is_superframe    = false;
    out_sf->num_frames       = 1u;
    out_sf->frame_offsets[0] = 0u;
    out_sf->frame_sizes[0]   = (uint32_t)packet_len;
    return GAPU_CODEC_OK;
}

/* ===================== VP9 Uncompressed Header Helpers ===================== */

static bool vp9_check_sync_code(gapu_br_t *br) {
    uint32_t b0 = br_read_bits(br, 8u);
    uint32_t b1 = br_read_bits(br, 8u);
    uint32_t b2 = br_read_bits(br, 8u);
    return !br->overflow && (b0 == 0x49u && b1 == 0x83u && b2 == 0x42u);
}

static bool vp9_parse_color_config(gapu_br_t *br, gapu_vp9_frame_hdr_t *h) {
    if (h->profile >= 2u) {
        h->bit_depth = br_read_bit(br) ? 12u : 10u;
    } else {
        h->bit_depth = 8u;
    }
    h->color_space = (uint8_t)br_read_bits(br, 3u);
    if (h->color_space != 7u) { /* != CS_RGB */
        h->color_range = br_read_bit(br);
        if (h->profile == 1u || h->profile == 3u) {
            h->subsampling_x = (uint8_t)br_read_bits(br, 1u);
            h->subsampling_y = (uint8_t)br_read_bits(br, 1u);
            if (br_read_bit(br)) { /* reserved_zero */
                return false;
            }
        } else {
            h->subsampling_x = 1u;
            h->subsampling_y = 1u;
        }
    } else {
        if (h->profile == 0u || h->profile == 2u) {
            return false; /* RGB illegal on profiles 0/2 */
        }
        h->color_range   = true;
        h->subsampling_x = 0u;
        h->subsampling_y = 0u;
        if (br_read_bit(br)) { /* reserved_zero */
            return false;
        }
    }
    return !br->overflow;
}

static void vp9_parse_frame_size_and_render(gapu_br_t *br, gapu_vp9_frame_hdr_t *h) {
    h->width  = br_read_bits(br, 16u) + 1u;
    h->height = br_read_bits(br, 16u) + 1u;
    if (br_read_bit(br)) { /* render_and_frame_size_different */
        h->render_width  = br_read_bits(br, 16u) + 1u;
        h->render_height = br_read_bits(br, 16u) + 1u;
    } else {
        h->render_width  = h->width;
        h->render_height = h->height;
    }
}

static int8_t vp9_read_delta_q(gapu_br_t *br) {
    if (!br_read_bit(br)) {
        return 0;
    }
    int32_t mag  = (int32_t)br_read_bits(br, 4u);
    bool    sign = br_read_bit(br);
    return (int8_t)(sign ? -mag : mag);
}

static int8_t vp9_read_lf_delta(gapu_br_t *br) {
    int32_t mag  = (int32_t)br_read_bits(br, 6u);
    bool    sign = br_read_bit(br);
    return (int8_t)(sign ? -mag : mag);
}

/* ===================== VP9 Uncompressed Frame Header ===================== */

gapu_codec_status_t gapu_vp9_parse_frame_header(const uint8_t               *frame_data,
                                                size_t                       frame_len,
                                                const gapu_ref_frame_info_t  refs[GAPU_VP9_NUM_REF_FRAMES],
                                                gapu_vp9_frame_hdr_t        *out_hdr) {
    if (frame_data == NULL || out_hdr == NULL) {
        return GAPU_CODEC_ERR_INVALID_ARG;
    }
    memset(out_hdr, 0, sizeof(*out_hdr));
    if (frame_len == 0u) {
        return GAPU_CODEC_ERR_TRUNCATED;
    }

    /* Default VP9 loop filter deltas. */
    out_hdr->loop_filter_ref_deltas[0] = 1;
    out_hdr->loop_filter_ref_deltas[1] = 0;
    out_hdr->loop_filter_ref_deltas[2] = -1;
    out_hdr->loop_filter_ref_deltas[3] = -1;

    gapu_br_t br;
    br_init(&br, frame_data, frame_len);

    uint32_t marker = br_read_bits(&br, 2u);
    if (br.overflow || marker != 2u) {
        return br.overflow ? GAPU_CODEC_ERR_TRUNCATED : GAPU_CODEC_ERR_SYNTAX;
    }

    uint32_t prof_lo = br_read_bits(&br, 1u);
    uint32_t prof_hi = br_read_bits(&br, 1u);
    out_hdr->profile = (uint8_t)((prof_hi << 1) | prof_lo);
    if (out_hdr->profile == 3u) {
        if (br_read_bit(&br)) { /* reserved_zero */
            return GAPU_CODEC_ERR_SYNTAX;
        }
    }

    out_hdr->show_existing_frame = br_read_bit(&br);
    if (out_hdr->show_existing_frame) {
        out_hdr->frame_to_show_map_idx = (uint8_t)br_read_bits(&br, 3u);
        if (br.overflow) {
            return GAPU_CODEC_ERR_TRUNCATED;
        }
        br_byte_align(&br);
        out_hdr->uncompressed_header_bytes = (uint32_t)(br.bit_pos >> 3);
        out_hdr->valid                     = true;
        return GAPU_CODEC_OK;
    }

    bool inter_frame              = br_read_bit(&br);
    out_hdr->keyframe             = !inter_frame;
    out_hdr->show_frame           = br_read_bit(&br);
    out_hdr->error_resilient_mode = br_read_bit(&br);

    if (out_hdr->keyframe) {
        if (!vp9_check_sync_code(&br)) {
            return br.overflow ? GAPU_CODEC_ERR_TRUNCATED : GAPU_CODEC_ERR_SYNTAX;
        }
        if (!vp9_parse_color_config(&br, out_hdr)) {
            return br.overflow ? GAPU_CODEC_ERR_TRUNCATED : GAPU_CODEC_ERR_SYNTAX;
        }
        vp9_parse_frame_size_and_render(&br, out_hdr);
        out_hdr->refresh_frame_flags = 0xFFu;
    } else {
        out_hdr->intra_only = out_hdr->show_frame ? false : br_read_bit(&br);
        if (!out_hdr->error_resilient_mode) {
            out_hdr->reset_frame_context = (uint8_t)br_read_bits(&br, 2u);
        }

        if (out_hdr->intra_only) {
            if (!vp9_check_sync_code(&br)) {
                return br.overflow ? GAPU_CODEC_ERR_TRUNCATED : GAPU_CODEC_ERR_SYNTAX;
            }
            if (out_hdr->profile > 0u) {
                if (!vp9_parse_color_config(&br, out_hdr)) {
                    return br.overflow ? GAPU_CODEC_ERR_TRUNCATED : GAPU_CODEC_ERR_SYNTAX;
                }
            } else {
                out_hdr->bit_depth     = 8u;
                out_hdr->color_space   = 0u;
                out_hdr->subsampling_x = 1u;
                out_hdr->subsampling_y = 1u;
            }
            out_hdr->refresh_frame_flags = (uint8_t)br_read_bits(&br, 8u);
            vp9_parse_frame_size_and_render(&br, out_hdr);
        } else {
            out_hdr->bit_depth           = (out_hdr->profile >= 2u) ? 10u : 8u;
            out_hdr->subsampling_x       = (out_hdr->profile == 0u || out_hdr->profile == 2u) ? 1u : 0u;
            out_hdr->subsampling_y       = out_hdr->subsampling_x;
            out_hdr->refresh_frame_flags = (uint8_t)br_read_bits(&br, 8u);
            for (unsigned i = 0u; i < GAPU_VP9_REFS_PER_FRAME; ++i) {
                out_hdr->ref_frame_idx[i]       = (uint8_t)br_read_bits(&br, 3u);
                out_hdr->ref_frame_sign_bias[i] = (uint8_t)br_read_bits(&br, 1u);
            }

            /* frame_size_with_refs() */
            bool found_ref = false;
            for (unsigned i = 0u; i < GAPU_VP9_REFS_PER_FRAME; ++i) {
                if (br_read_bit(&br)) {
                    uint8_t slot = out_hdr->ref_frame_idx[i] & 7u;
                    if (refs != NULL && refs[slot].valid &&
                        refs[slot].width > 0u && refs[slot].height > 0u) {
                        out_hdr->width  = refs[slot].width;
                        out_hdr->height = refs[slot].height;
                    }
                    found_ref = true;
                    break;
                }
            }
            if (!found_ref) {
                out_hdr->width  = br_read_bits(&br, 16u) + 1u;
                out_hdr->height = br_read_bits(&br, 16u) + 1u;
            }
            if (br_read_bit(&br)) {
                out_hdr->render_width  = br_read_bits(&br, 16u) + 1u;
                out_hdr->render_height = br_read_bits(&br, 16u) + 1u;
            } else {
                out_hdr->render_width  = out_hdr->width;
                out_hdr->render_height = out_hdr->height;
            }

            out_hdr->allow_high_precision_mv = br_read_bit(&br);
            if (br_read_bit(&br)) {
                out_hdr->interpolation_filter = 4u; /* SWITCHABLE */
            } else {
                static const uint8_t kVp9InterpMap[4] = { 1u, 0u, 2u, 3u };
                out_hdr->interpolation_filter = kVp9InterpMap[br_read_bits(&br, 2u) & 3u];
            }
        }
    }

    if (!out_hdr->error_resilient_mode) {
        out_hdr->refresh_frame_context        = br_read_bit(&br);
        out_hdr->frame_parallel_decoding_mode = br_read_bit(&br);
    } else {
        out_hdr->refresh_frame_context        = false;
        out_hdr->frame_parallel_decoding_mode = true;
    }
    out_hdr->frame_context_idx = (uint8_t)br_read_bits(&br, 2u);

    /* loop_filter_params() */
    out_hdr->loop_filter_level         = (uint8_t)br_read_bits(&br, 6u);
    out_hdr->loop_filter_sharpness     = (uint8_t)br_read_bits(&br, 3u);
    out_hdr->loop_filter_delta_enabled = br_read_bit(&br);
    if (out_hdr->loop_filter_delta_enabled) {
        out_hdr->loop_filter_delta_update = br_read_bit(&br);
        if (out_hdr->loop_filter_delta_update) {
            for (unsigned i = 0u; i < 4u; ++i) {
                if (br_read_bit(&br)) {
                    out_hdr->loop_filter_ref_deltas[i] = vp9_read_lf_delta(&br);
                }
            }
            for (unsigned i = 0u; i < 2u; ++i) {
                if (br_read_bit(&br)) {
                    out_hdr->loop_filter_mode_deltas[i] = vp9_read_lf_delta(&br);
                }
            }
        }
    }

    /* quantization_params() */
    out_hdr->base_q_idx    = (uint8_t)br_read_bits(&br, 8u);
    out_hdr->delta_q_y_dc  = vp9_read_delta_q(&br);
    out_hdr->delta_q_uv_dc = vp9_read_delta_q(&br);
    out_hdr->delta_q_uv_ac = vp9_read_delta_q(&br);
    out_hdr->lossless      = (out_hdr->base_q_idx == 0u &&
                              out_hdr->delta_q_y_dc == 0 &&
                              out_hdr->delta_q_uv_dc == 0 &&
                              out_hdr->delta_q_uv_ac == 0);

    /* segmentation_params() */
    out_hdr->segmentation_enabled = br_read_bit(&br);
    if (out_hdr->segmentation_enabled) {
        out_hdr->segmentation_update_map = br_read_bit(&br);
        if (out_hdr->segmentation_update_map) {
            for (unsigned i = 0u; i < 7u; ++i) {
                out_hdr->seg_tree_probs[i] = br_read_bit(&br) ? (uint8_t)br_read_bits(&br, 8u) : 255u;
            }
            out_hdr->segmentation_temporal_update = br_read_bit(&br);
            for (unsigned i = 0u; i < 3u; ++i) {
                if (out_hdr->segmentation_temporal_update && br_read_bit(&br)) {
                    out_hdr->seg_pred_probs[i] = (uint8_t)br_read_bits(&br, 8u);
                } else {
                    out_hdr->seg_pred_probs[i] = 255u;
                }
            }
        }
        out_hdr->segmentation_update_data = br_read_bit(&br);
        if (out_hdr->segmentation_update_data) {
            static const uint8_t kVp9SegBits[GAPU_VP9_SEG_LVL_MAX]   = { 8u, 6u, 2u, 0u };
            static const bool    kVp9SegSigned[GAPU_VP9_SEG_LVL_MAX] = { true, true, false, false };
            out_hdr->segmentation_abs_or_delta = br_read_bit(&br);
            for (unsigned i = 0u; i < GAPU_VP9_MAX_SEGMENTS; ++i) {
                for (unsigned j = 0u; j < GAPU_VP9_SEG_LVL_MAX; ++j) {
                    if (br_read_bit(&br)) {
                        out_hdr->seg_feature_mask[i] |= (uint8_t)(1u << j);
                        uint8_t bits = kVp9SegBits[j];
                        if (bits > 0u) {
                            int32_t val = (int32_t)br_read_bits(&br, bits);
                            if (kVp9SegSigned[j] && br_read_bit(&br)) {
                                val = -val;
                            }
                            out_hdr->seg_feature_data[i][j] = (int16_t)val;
                        } else {
                            out_hdr->seg_feature_data[i][j] = 1;
                        }
                    }
                }
            }
        }
    }

    /* tile_info() */
    uint32_t sb64_cols = (out_hdr->width > 0u) ? ((out_hdr->width + 63u) >> 6) : 1u;
    uint32_t min_log2_cols = 0u;
    while (min_log2_cols < 6u && (64u << min_log2_cols) < sb64_cols) {
        min_log2_cols++;
    }
    uint32_t max_log2_cols = 0u;
    while (max_log2_cols < 6u && (sb64_cols >> (max_log2_cols + 1u)) >= 4u) {
        max_log2_cols++;
    }
    uint32_t log2_cols = min_log2_cols;
    while (log2_cols < max_log2_cols && br_read_bit(&br)) {
        log2_cols++;
    }
    out_hdr->log2_tile_cols = (uint8_t)log2_cols;

    uint8_t log2_rows = (uint8_t)br_read_bits(&br, 1u);
    if (log2_rows != 0u) {
        log2_rows = (uint8_t)(log2_rows + br_read_bits(&br, 1u));
    }
    out_hdr->log2_tile_rows = log2_rows;

    /* header_size_in_bytes (compressed header length) */
    out_hdr->compressed_header_bytes = br_read_bits(&br, 16u);
    br_byte_align(&br);
    if (br.overflow) {
        return GAPU_CODEC_ERR_TRUNCATED;
    }

    out_hdr->uncompressed_header_bytes = (uint32_t)(br.bit_pos >> 3);
    if ((size_t)out_hdr->uncompressed_header_bytes + (size_t)out_hdr->compressed_header_bytes > frame_len) {
        return GAPU_CODEC_ERR_TRUNCATED;
    }

    out_hdr->valid = true;
    return GAPU_CODEC_OK;
}
