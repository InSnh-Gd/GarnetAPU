/* SPDX-License-Identifier: MIT */
#ifndef GARNETAPU_CODEC_PARSE_H
#define GARNETAPU_CODEC_PARSE_H

/*
 * Full-syntax pure-C11 zero-allocation AV1 & VP9 bitstream parser.
 * Fuzz-hardened: every bit/byte read is strictly bounds-checked with zero
 * dynamic allocation and zero undefined behavior under ASan/UBSan.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Status codes returned by AV1/VP9 parsers. */
typedef enum {
    GAPU_CODEC_OK = 0,
    GAPU_CODEC_ERR_INVALID_ARG,
    GAPU_CODEC_ERR_TRUNCATED,
    GAPU_CODEC_ERR_SYNTAX,
    GAPU_CODEC_ERR_UNSUPPORTED,
    GAPU_CODEC_ERR_NO_SEQ_HDR,
    GAPU_CODEC_ERR_NO_FRAME,
    GAPU_CODEC_ERR_TOO_MANY_TILES,
} gapu_codec_status_t;

/* ===================== AV1 Constants & Structures ===================== */

#define GAPU_AV1_MAX_TILES            256u
#define GAPU_AV1_MAX_TILE_COLS        64u
#define GAPU_AV1_MAX_TILE_ROWS        64u
#define GAPU_AV1_NUM_REF_FRAMES       8u
#define GAPU_AV1_REFS_PER_FRAME       7u
#define GAPU_AV1_MAX_SEGMENTS         8u
#define GAPU_AV1_SEG_LVL_MAX          8u
#define GAPU_AV1_MAX_OPERATING_POINTS 32u

typedef enum {
    GAPU_AV1_OBU_SEQUENCE_HEADER        = 1u,
    GAPU_AV1_OBU_TEMPORAL_DELIMITER     = 2u,
    GAPU_AV1_OBU_FRAME_HEADER           = 3u,
    GAPU_AV1_OBU_TILE_GROUP             = 4u,
    GAPU_AV1_OBU_METADATA               = 5u,
    GAPU_AV1_OBU_FRAME                  = 6u,
    GAPU_AV1_OBU_REDUNDANT_FRAME_HEADER = 7u,
    GAPU_AV1_OBU_TILE_LIST              = 8u,
    GAPU_AV1_OBU_PADDING                = 15u,
} gapu_av1_obu_type_t;

typedef enum {
    GAPU_AV1_FRAME_KEY        = 0u,
    GAPU_AV1_FRAME_INTER      = 1u,
    GAPU_AV1_FRAME_INTRA_ONLY = 2u,
    GAPU_AV1_FRAME_SWITCH     = 3u,
} gapu_av1_frame_type_t;

typedef enum {
    GAPU_AV1_RESTORE_NONE       = 0u,
    GAPU_AV1_RESTORE_WIENER     = 1u,
    GAPU_AV1_RESTORE_SGRPROJ    = 2u,
    GAPU_AV1_RESTORE_SWITCHABLE = 3u,
} gapu_av1_restore_type_t;

typedef struct {
    uint8_t  obu_type;
    bool     has_extension;
    bool     has_size_field;
    uint8_t  temporal_id;
    uint8_t  spatial_id;
    size_t   header_size;
    size_t   payload_offset;
    size_t   payload_size;
    size_t   total_size;
} gapu_av1_obu_header_t;

typedef struct {
    bool     valid;
    uint8_t  seq_profile;                   /* 0=Main, 1=High, 2=Professional */
    bool     still_picture;
    bool     reduced_still_picture_header;
    bool     timing_info_present;
    bool     decoder_model_info_present;
    bool     initial_display_delay_present;
    uint8_t  operating_points_cnt;
    uint8_t  seq_level_idx[GAPU_AV1_MAX_OPERATING_POINTS];
    uint8_t  seq_tier[GAPU_AV1_MAX_OPERATING_POINTS];
    uint8_t  frame_width_bits;
    uint8_t  frame_height_bits;
    uint32_t max_frame_width;
    uint32_t max_frame_height;
    bool     frame_id_numbers_present;
    uint8_t  delta_frame_id_length;
    uint8_t  additional_frame_id_length;
    bool     use_128x128_superblock;
    bool     enable_filter_intra;
    bool     enable_intra_edge_filter;
    bool     enable_interintra_compound;
    bool     enable_masked_compound;
    bool     enable_warped_motion;
    bool     enable_dual_filter;
    bool     enable_order_hint;
    bool     enable_jnt_comp;
    bool     enable_ref_frame_mvs;
    uint8_t  seq_force_screen_content_tools; /* 0, 1, or 2 (SELECT) */
    uint8_t  seq_force_integer_mv;           /* 0, 1, or 2 (SELECT) */
    uint8_t  order_hint_bits;                /* 0 when !enable_order_hint, else 1..8 */
    bool     enable_superres;
    bool     enable_cdef;
    bool     enable_restoration;

    /* color_config() */
    uint8_t  bit_depth;                      /* 8, 10, or 12 */
    bool     mono_chrome;
    bool     color_description_present;
    uint8_t  color_primaries;
    uint8_t  transfer_characteristics;
    uint8_t  matrix_coefficients;
    bool     color_range;                    /* 0=studio swing, 1=full swing */
    uint8_t  subsampling_x;
    uint8_t  subsampling_y;
    uint8_t  chroma_sample_position;
    bool     separate_uv_delta_q;

    bool     film_grain_params_present;
} gapu_av1_seq_hdr_t;

typedef struct {
    uint32_t offset; /* Byte offset relative to packet buffer start */
    uint32_t size;   /* Tile payload byte length */
} gapu_av1_tile_desc_t;

typedef struct {
    uint8_t gm_type;
    int32_t gm_params[6];
} gapu_av1_global_motion_t;

typedef struct {
    bool     apply_grain;
    uint16_t grain_seed;
    bool     update_grain;
    uint8_t  film_grain_params_ref_idx;
    uint8_t  num_y_points;
    uint8_t  point_y_value[14];
    uint8_t  point_y_scaling[14];
    bool     chroma_scaling_from_luma;
    uint8_t  num_cb_points;
    uint8_t  point_cb_value[10];
    uint8_t  point_cb_scaling[10];
    uint8_t  num_cr_points;
    uint8_t  point_cr_value[10];
    uint8_t  point_cr_scaling[10];
    uint8_t  grain_scaling_minus_8;
    uint8_t  ar_coeff_lag;
    int8_t   ar_coeffs_y[24];
    int8_t   ar_coeffs_cb[25];
    int8_t   ar_coeffs_cr[25];
    uint8_t  ar_coeff_shift_minus_6;
    uint8_t  grain_scale_shift;
    uint8_t  cb_mult;
    uint8_t  cb_luma_mult;
    uint16_t cb_offset;
    uint8_t  cr_mult;
    uint8_t  cr_luma_mult;
    uint16_t cr_offset;
    bool     overlap_flag;
    bool     clip_to_restricted_range;
} gapu_av1_film_grain_t;

typedef struct {
    bool     valid;
    bool     show_existing_frame;
    uint8_t  frame_to_show_map_idx;
    uint8_t  frame_type;                    /* gapu_av1_frame_type_t */
    bool     show_frame;
    bool     showable_frame;
    bool     error_resilient_mode;
    bool     disable_cdf_update;
    bool     allow_screen_content_tools;
    bool     force_integer_mv;
    uint32_t current_frame_id;
    bool     frame_size_override_flag;
    uint8_t  order_hint;
    uint8_t  primary_ref_frame;
    uint8_t  refresh_frame_flags;

    /* Dimensions & superres */
    uint32_t frame_width;
    uint32_t frame_height;
    uint32_t upscaled_width;
    bool     use_superres;
    uint8_t  superres_denom;
    uint32_t render_width;
    uint32_t render_height;

    /* Reference & motion flags */
    bool     allow_intrabc;
    bool     frame_refs_short_signaling;
    uint8_t  ref_frame_idx[GAPU_AV1_REFS_PER_FRAME];
    bool     allow_high_precision_mv;
    uint8_t  interpolation_filter;
    bool     is_motion_mode_switchable;
    bool     use_ref_frame_mvs;
    bool     disable_frame_end_update_cdf;
    bool     allow_warped_motion;
    bool     reduced_tx_set;
    uint8_t  tx_mode;
    bool     reference_select;
    bool     skip_mode_present;

    /* Tile info */
    bool     uniform_tile_spacing_flag;
    uint8_t  tile_cols;
    uint8_t  tile_rows;
    uint8_t  tile_cols_log2;
    uint8_t  tile_rows_log2;
    uint16_t tile_col_start_sb[GAPU_AV1_MAX_TILE_COLS + 1u];
    uint16_t tile_row_start_sb[GAPU_AV1_MAX_TILE_ROWS + 1u];
    uint16_t context_update_tile_id;
    uint8_t  tile_size_bytes;

    /* Quantization */
    uint8_t  base_q_idx;
    int8_t   delta_q_y_dc;
    int8_t   delta_q_u_dc;
    int8_t   delta_q_u_ac;
    int8_t   delta_q_v_dc;
    int8_t   delta_q_v_ac;
    bool     using_qmatrix;
    uint8_t  qm_y;
    uint8_t  qm_u;
    uint8_t  qm_v;
    bool     coded_lossless;
    bool     all_lossless;

    /* Segmentation */
    bool     segmentation_enabled;
    bool     segmentation_update_map;
    bool     segmentation_temporal_update;
    bool     segmentation_update_data;
    uint8_t  seg_feature_mask[GAPU_AV1_MAX_SEGMENTS];
    int16_t  seg_feature_data[GAPU_AV1_MAX_SEGMENTS][GAPU_AV1_SEG_LVL_MAX];
    uint8_t  last_active_seg_id;
    bool     preskip_seg_id;

    /* Delta Q / Delta LF */
    bool     delta_q_present;
    uint8_t  delta_q_res;
    bool     delta_lf_present;
    uint8_t  delta_lf_res;
    bool     delta_lf_multi;

    /* Loop filter */
    uint8_t  loop_filter_level[4];
    uint8_t  loop_filter_sharpness;
    bool     loop_filter_delta_enabled;
    bool     loop_filter_delta_update;
    int8_t   loop_filter_ref_deltas[GAPU_AV1_NUM_REF_FRAMES];
    int8_t   loop_filter_mode_deltas[2];

    /* CDEF */
    uint8_t  cdef_damping;                  /* 3..6 */
    uint8_t  cdef_bits;                     /* 0..3 */
    uint8_t  cdef_y_pri_strength[8];
    uint8_t  cdef_y_sec_strength[8];
    uint8_t  cdef_uv_pri_strength[8];
    uint8_t  cdef_uv_sec_strength[8];

    /* Loop Restoration */
    uint8_t  lr_type[3];                    /* gapu_av1_restore_type_t */
    uint8_t  lr_unit_shift;
    uint8_t  lr_uv_shift;

    /* Global Motion & Film Grain */
    gapu_av1_global_motion_t global_motion[GAPU_AV1_NUM_REF_FRAMES];
    gapu_av1_film_grain_t    film_grain;

    /* Tile group payloads */
    uint32_t header_bytes_consumed;
    uint32_t tile_count;
    gapu_av1_tile_desc_t tiles[GAPU_AV1_MAX_TILES];
} gapu_av1_frame_hdr_t;

/* Reference slot dimensions for AV1/VP9 inter frames inheriting size from refs. */
typedef struct {
    uint32_t width;
    uint32_t height;
    uint8_t  order_hint;
    bool     valid;
} gapu_ref_frame_info_t;

/* ===================== VP9 Constants & Structures ===================== */

#define GAPU_VP9_MAX_SUPERFRAME_FRAMES 8u
#define GAPU_VP9_NUM_REF_FRAMES        8u
#define GAPU_VP9_REFS_PER_FRAME        3u
#define GAPU_VP9_MAX_SEGMENTS          8u
#define GAPU_VP9_SEG_LVL_MAX           4u

typedef struct {
    bool     is_superframe;
    uint8_t  num_frames;
    uint32_t frame_offsets[GAPU_VP9_MAX_SUPERFRAME_FRAMES];
    uint32_t frame_sizes[GAPU_VP9_MAX_SUPERFRAME_FRAMES];
} gapu_vp9_superframe_t;

typedef struct {
    bool     valid;
    uint8_t  profile;                       /* 0..3 */
    bool     show_existing_frame;
    uint8_t  frame_to_show_map_idx;
    bool     keyframe;                      /* true when frame_type == 0 */
    bool     show_frame;
    bool     error_resilient_mode;
    bool     intra_only;
    uint8_t  reset_frame_context;

    /* Color config */
    uint8_t  bit_depth;                     /* 8, 10, or 12 */
    uint8_t  color_space;                   /* 0..7 */
    bool     color_range;
    uint8_t  subsampling_x;
    uint8_t  subsampling_y;

    /* Dimensions */
    uint32_t width;
    uint32_t height;
    uint32_t render_width;
    uint32_t render_height;

    /* References & motion */
    uint8_t  refresh_frame_flags;
    uint8_t  ref_frame_idx[GAPU_VP9_REFS_PER_FRAME];
    uint8_t  ref_frame_sign_bias[GAPU_VP9_REFS_PER_FRAME];
    bool     allow_high_precision_mv;
    uint8_t  interpolation_filter;          /* 0..4 (4=switchable) */
    bool     refresh_frame_context;
    bool     frame_parallel_decoding_mode;
    uint8_t  frame_context_idx;

    /* Loop filter */
    uint8_t  loop_filter_level;
    uint8_t  loop_filter_sharpness;
    bool     loop_filter_delta_enabled;
    bool     loop_filter_delta_update;
    int8_t   loop_filter_ref_deltas[4];
    int8_t   loop_filter_mode_deltas[2];

    /* Quantization */
    uint8_t  base_q_idx;
    int8_t   delta_q_y_dc;
    int8_t   delta_q_uv_dc;
    int8_t   delta_q_uv_ac;
    bool     lossless;

    /* Segmentation */
    bool     segmentation_enabled;
    bool     segmentation_update_map;
    uint8_t  seg_tree_probs[7];
    bool     segmentation_temporal_update;
    uint8_t  seg_pred_probs[3];
    bool     segmentation_update_data;
    bool     segmentation_abs_or_delta;
    uint8_t  seg_feature_mask[GAPU_VP9_MAX_SEGMENTS];
    int16_t  seg_feature_data[GAPU_VP9_MAX_SEGMENTS][GAPU_VP9_SEG_LVL_MAX];

    /* Tiling & header split */
    uint8_t  log2_tile_cols;
    uint8_t  log2_tile_rows;
    uint32_t uncompressed_header_bytes;
    uint32_t compressed_header_bytes;
} gapu_vp9_frame_hdr_t;

/* ===================== Public API ===================== */

/* AV1 LEB128 and OBU header readers. */
gapu_codec_status_t gapu_av1_read_leb128(const uint8_t *buf,
                                         size_t         buf_len,
                                         uint32_t      *out_val,
                                         size_t        *out_bytes_read);

gapu_codec_status_t gapu_av1_read_obu_header(const uint8_t         *buf,
                                             size_t                 buf_len,
                                             gapu_av1_obu_header_t *out_hdr);

/* Parse AV1 OBU_SEQUENCE_HEADER payload. */
gapu_codec_status_t gapu_av1_parse_seq_header(const uint8_t      *payload,
                                              size_t              payload_len,
                                              gapu_av1_seq_hdr_t *out_seq);

/* Parse ISO-BMFF av1C configuration box (4-byte header + optional configOBUs). */
gapu_codec_status_t gapu_av1_parse_av1c_config(const uint8_t      *av1c,
                                               size_t              av1c_len,
                                               gapu_av1_seq_hdr_t *out_seq);

/* Parse AV1 OBU_FRAME_HEADER or leading uncompressed header of OBU_FRAME. */
gapu_codec_status_t gapu_av1_parse_frame_header(const uint8_t               *payload,
                                                size_t                       payload_len,
                                                const gapu_av1_seq_hdr_t    *seq,
                                                const gapu_ref_frame_info_t  refs[GAPU_AV1_NUM_REF_FRAMES],
                                                gapu_av1_frame_hdr_t        *out_frame);

/* Parse AV1 OBU_TILE_GROUP (or trailing tile group inside OBU_FRAME) appending tiles. */
gapu_codec_status_t gapu_av1_parse_tile_group(const uint8_t        *payload,
                                              size_t                payload_len,
                                              uint32_t              packet_base_offset,
                                              bool                  is_obu_frame,
                                              gapu_av1_frame_hdr_t *io_frame);

/* Parse a complete AV1 temporal unit / packet (walks OBUs, updates io_seq if SEQ_HDR present). */
gapu_codec_status_t gapu_av1_parse_packet(const uint8_t               *packet,
                                          size_t                       packet_len,
                                          gapu_av1_seq_hdr_t          *io_seq,
                                          const gapu_ref_frame_info_t  refs[GAPU_AV1_NUM_REF_FRAMES],
                                          gapu_av1_frame_hdr_t        *out_frame);

/* Parse VP9 superframe index (returns 1 frame if input is not a superframe). */
gapu_codec_status_t gapu_vp9_parse_superframe(const uint8_t         *packet,
                                              size_t                 packet_len,
                                              gapu_vp9_superframe_t *out_sf);

/* Parse VP9 uncompressed frame header. */
gapu_codec_status_t gapu_vp9_parse_frame_header(const uint8_t               *frame_data,
                                                size_t                       frame_len,
                                                const gapu_ref_frame_info_t  refs[GAPU_VP9_NUM_REF_FRAMES],
                                                gapu_vp9_frame_hdr_t        *out_hdr);

#ifdef __cplusplus
}
#endif

#endif /* GARNETAPU_CODEC_PARSE_H */
