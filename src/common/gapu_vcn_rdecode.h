/* SPDX-License-Identifier: MIT */
#ifndef GARNETAPU_VCN_RDECODE_H
#define GARNETAPU_VCN_RDECODE_H

/*
 * Standard MIT AMD VCN 3.x (vcn_v3_0 / amdgpu_vcn.h) RDECODE hardware message
 * structures, DPB reference-frame slot manager, and deterministic IB/RB packet
 * builders for AV1 and VP9 hardware decode on VCN 3.1.2 / 3.1.1 (Radeon 610M).
 */

#include "gapu_codec_parse.h"
#include "gapu_vcn_uapi.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ===================== VCN 3.x RDECODE Constants ===================== */

/* VCN 3.x RDECODE message types (rvcn_dec_message_header_t.msg_type) */
#define RDECODE_MSG_CREATE                     0x00000000u
#define RDECODE_MSG_DECODE                     0x00000001u
#define RDECODE_MSG_DESTROY                    0x00000002u

/* VCN 3.x RDECODE sub-message IDs (Mesa ac_vcn_dec.h) */
#define RDECODE_MESSAGE_CREATE                 0x00000001u
#define RDECODE_MESSAGE_DECODE                 0x00000002u
#define RDECODE_MESSAGE_VP9                    0x0000000Eu
#define RDECODE_MESSAGE_DYNAMIC_DPB_T2         0x00000010u
#define RDECODE_MESSAGE_AV1                    0x00000011u

/* VCN 3.x codec stream types (Mesa ac_vcn_dec.h) */
#define RDECODE_CODEC_H264_PERF                0x00000007u
#define RDECODE_CODEC_H265                     0x00000010u
#define RDECODE_CODEC_VP9                      0x00000011u
#define RDECODE_CODEC_AV1                      0x00000013u

/* VCN 3.x RDECODE command buffer target IDs (Mesa ac_vcn_dec.h GPCOM VCPU commands) */
#define RDECODE_CMD_MSG_BUFFER                 0x00000000u
#define RDECODE_CMD_DPB_BUFFER                 0x00000001u
#define RDECODE_CMD_DECODING_TARGET_BUFFER     0x00000002u
#define RDECODE_CMD_FEEDBACK_BUFFER            0x00000003u
#define RDECODE_CMD_PROB_TBL_BUFFER            0x00000004u
#define RDECODE_CMD_SESSION_CONTEXT_BUFFER     0x00000005u
#define RDECODE_CMD_BITSTREAM_BUFFER           0x00000100u
#define RDECODE_CMD_IT_SCALING_TABLE_BUFFER    0x00000204u
#define RDECODE_CMD_CONTEXT_BUFFER             0x00000206u

/* VCN 3.x IB parameter signatures */
#define RDECODE_IB_PARAM_DECODE_BUFFER         0x00000001u
#define RDECODE_IB_PARAM_SESSION_CONTEXT       0x00000005u
#define RDECODE_IB_PARAM_FEEDBACK              0x00000003u
#define RDECODE_IB_PARAM_END                   0x0000000Fu

/* VCN 3.x MIT soc15d.h / vcn_v3_0 PACKET0 / PACKET2 ring & IB wire encoding macros.
 * VCN 3.0 RBC/IB PACKET0 encodes 16-bit VCN-internal register offsets (NO vcn_seg0_base).
 */
#define GAPU_VCN3_PACKET_TYPE0                 0u
#define GAPU_VCN3_PACKET0(reg_internal, n) \
    (((uint32_t)GAPU_VCN3_PACKET_TYPE0 << 30) | \
     (((uint32_t)(n) & 0x3FFFu) << 16) | \
     ((uint32_t)(reg_internal) & 0xFFFFu))
#define GAPU_VCN3_PACKET2_NOP                  0x80000000u

/* Compatibility aliases backed by real MIT soc15d.h / vcn_v3_0 wire encoding */
#define RDECODE_PKT0(reg_internal, n)          GAPU_VCN3_PACKET0((reg_internal), (n))
#define RDECODE_PKT2()                         GAPU_VCN3_PACKET2_NOP

/* VCN 3.x GPCOM_VCPU_CMD KMD ring opcodes (MIT amdgpu_vcn.h / vcn_v2_0.c).
 * Bit 31 (VCN_DEC_KMD_CMD) distinguishes KMD ring commands (FENCE, PACKET_START,
 * PACKET_END) from UMD IB RDECODE_CMD_* buffer commands (e.g. MSG_BUFFER=0).
 */
#define GAPU_VCN3_DEC_KMD_CMD                  0x80000000u
#define GAPU_VCN3_DEC_CMD_FENCE                0x00000000u
#define GAPU_VCN3_DEC_CMD_TRAP                 0x00000001u
#define GAPU_VCN3_DEC_CMD_WRITE_REG            0x00000004u
#define GAPU_VCN3_DEC_CMD_REG_READ_COND_WAIT   0x00000006u
#define GAPU_VCN3_DEC_CMD_PACKET_START         0x0000000Au
#define GAPU_VCN3_DEC_CMD_PACKET_END           0x0000000Bu

/* 48-bit MMHUB VMID 0 GPU MC address space ceiling (AGP / GART / VRAM) */
#define GAPU_VCN_GPU_MC_ADDR_BITS              48u
#define GAPU_VCN_GPU_MC_ADDR_MASK              ((1ULL << GAPU_VCN_GPU_MC_ADDR_BITS) - 1ULL)

/* VCN 3.x decode buffer valid-mask bits */
#define RDECODE_CMDBUF_FLAGS_MSG_BUFFER        (1u << 0)
#define RDECODE_CMDBUF_FLAGS_DPB_BUFFER        (1u << 1)
#define RDECODE_CMDBUF_FLAGS_BITSTREAM_BUFFER  (1u << 2)
#define RDECODE_CMDBUF_FLAGS_DECODING_TARGET   (1u << 3)
#define RDECODE_CMDBUF_FLAGS_FEEDBACK_BUFFER   (1u << 4)
#define RDECODE_CMDBUF_FLAGS_SESSION_CONTEXT   (1u << 5)
#define RDECODE_CMDBUF_FLAGS_PROB_TBL_BUFFER   (1u << 6)
#define RDECODE_CMDBUF_FLAGS_CONTEXT_BUFFER    (1u << 7)

/* VCN 3.x Dynamic DPB flags */
#define RDECODE_DPB_TYPE_TIER_2                0x00000002u
#define RDECODE_DYNAMIC_DPB_FLAG_T2            (1u << 0)
#define RDECODE_SW_MODE_LINEAR                 0u
#define RDECODE_ARRAY_MODE_LINEAR              0u
#define RDECODE_OUT_FORMAT_NV12                0u
#define RDECODE_OUT_FORMAT_P010                1u
#define RDECODE_FEEDBACK_PROFILING             0x00000001u

/*
 * Real MIT VCN 3.0 / 3.1.1 / 3.1.2 register offsets (Linux vcn_v3_0.c,
 * vcn_3_0_0_offset.h, verified against Tahoe 25G332 AMDRadeonX6000HWLibs
 * _queue_decode_3_0_hw_init_ring & _queue_decode_3_0_build_command):
 *
 *  - Internal offsets (GAPU_VCN3_INT_*): used directly inside RBC/IB PACKET0
 *    headers (16-bit VCN-internal address space, NEVER add vcn_seg0_base).
 *  - External MMIO offsets (GAPU_VCN3_MMUVD_*): added to IP Discovery VCN
 *    bases[1] (BASE_IDX = 1) for CPU BAR5 MMIO register reads/writes.
 */
#define GAPU_VCN3_INT_GPCOM_VCPU_CMD            0x000Fu
#define GAPU_VCN3_INT_GPCOM_VCPU_DATA0          0x0010u
#define GAPU_VCN3_INT_GPCOM_VCPU_DATA1          0x0011u
#define GAPU_VCN3_INT_CONTEXT_ID                0x0027u
#define GAPU_VCN3_INT_NO_OP                     0x0029u
#define GAPU_VCN3_INT_RBC_IB_SIZE               0x025Cu
#define GAPU_VCN3_INT_ENGINE_CNTL               0x026Du /* mmUVD_ENGINE_CNTL (0x02ED) - 0x80 */
#define GAPU_VCN3_INT_LMI_RBC_IB_64BIT_BAR_LO   0x03B4u
#define GAPU_VCN3_INT_LMI_RBC_IB_64BIT_BAR_HI   0x03B5u
#define GAPU_VCN3_INT_LMI_RBC_IB_VMID           0x0431u
#define GAPU_VCN3_INT_SCRATCH9                  0xC01Du

#define GAPU_VCN3_MMUVD_POWER_STATUS            0x0004u
#define GAPU_VCN3_MMUVD_STATUS                  0x0080u
#define GAPU_VCN3_MMUVD_GPCOM_VCPU_CMD          0x008Fu
#define GAPU_VCN3_MMUVD_GPCOM_VCPU_DATA0        0x0090u
#define GAPU_VCN3_MMUVD_GPCOM_VCPU_DATA1        0x0091u
#define GAPU_VCN3_MMUVD_CONTEXT_ID              0x00A7u
#define GAPU_VCN3_MMUVD_RBC_RB_CNTL             0x02DEu
#define GAPU_VCN3_MMUVD_RBC_RB_RPTR_ADDR        0x02DFu
#define GAPU_VCN3_MMUVD_RBC_RB_RPTR             0x02E0u
#define GAPU_VCN3_MMUVD_RBC_RB_WPTR             0x02E1u
#define GAPU_VCN3_MMUVD_ENGINE_CNTL             0x02EDu
#define GAPU_VCN3_MMUVD_LMI_RBC_64BIT_BAR_LO    0x0432u
#define GAPU_VCN3_MMUVD_LMI_RBC_64BIT_BAR_HI    0x0433u
#define GAPU_VCN3_MMUVD_LMI_RBC_RB_VMID         0x04B0u

/* VCN 3.x UVD_RBC_RB_CNTL bit definitions (MIT vcn_3_0_0_sh_mask.h) */
#define GAPU_VCN3_RBC_CNTL_BUFSZ_MASK          0x0000001Fu
#define GAPU_VCN3_RBC_CNTL_BLKSZ_SHIFT         8u
#define GAPU_VCN3_RBC_CNTL_BLKSZ_MASK          0x00001F00u
#define GAPU_VCN3_RBC_CNTL_NO_FETCH            (1u << 16)
#define GAPU_VCN3_RBC_CNTL_WPTR_POLL_EN        (1u << 20)
#define GAPU_VCN3_RBC_CNTL_NO_UPDATE           (1u << 24)
#define GAPU_VCN3_RBC_CNTL_RPTR_WR_EN          (1u << 28)

/* VCN 3.x UVD_STATUS bit definitions */
#define GAPU_VCN3_UVD_STATUS_BUSY              0x00000001u
#define GAPU_VCN3_UVD_STATUS_IDLE              0x00000002u

/* Bounded RBC idle wait limit (ms) and valid SOC15 PACKET0 base ceiling */
#define GAPU_VCN3_RBC_IDLE_TIMEOUT_MAX_MS      25u
#define GAPU_VCN3_MAX_SEG_BASE                 (0x3FFFFu - GAPU_VCN3_MMUVD_LMI_RBC_RB_VMID)

/* MMHUB 2.3/2.4 AGP aperture register offsets relative to mmhubSeg1Base (dwords) */
#define GAPU_MMHUB23_MMMC_VM_AGP_TOP           0x08EEu
#define GAPU_MMHUB23_MMMC_VM_AGP_BOT           0x08EFu
#define GAPU_MMHUB23_MMMC_VM_AGP_BASE          0x08F0u

#define RDECODE_MAX_HEADER_INDICES             8u
#define RDECODE_MSG_HEADER_STATICS             0x00010000u

/* ===================== Standard MIT VCN 3.x Message Structs ===================== */

typedef struct {
    uint32_t message_id;
    uint32_t offset;
    uint32_t size;
    uint32_t filled;
} rvcn_dec_message_index_t;

typedef struct {
    uint32_t                 header_size;
    uint32_t                 total_size;
    uint32_t                 num_buffers;
    uint32_t                 msg_type;
    uint32_t                 stream_handle;
    uint32_t                 status_report_feedback_number;
    rvcn_dec_message_index_t index[RDECODE_MAX_HEADER_INDICES];
} rvcn_dec_message_header_t;

typedef struct {
    uint32_t stream_type;
    uint32_t session_flags;
    uint32_t width_in_samples;
    uint32_t height_in_samples;
} rvcn_dec_message_create_t;

typedef struct {
    uint32_t stream_type;
    uint32_t decode_flags;
    uint32_t width_in_samples;
    uint32_t height_in_samples;

    uint32_t bsd_size;
    uint32_t dpb_size;
    uint32_t dt_size;
    uint32_t sct_size;
    uint32_t sc_coeff_size;

    uint32_t hw_ctxt_size;
    uint32_t sw_ctxt_size;
    uint32_t pic_param_size;
    uint32_t mb_cntl_size;
    uint32_t reserved0[4];
    uint32_t decode_buffer_flags;

    uint32_t db_pitch;
    uint32_t db_aligned_height;
    uint32_t db_tiling_mode;
    uint32_t db_swizzle_mode;
    uint32_t db_array_mode;
    uint32_t db_field_mode;
    uint32_t db_surf_tile_config;

    uint32_t dt_pitch;
    uint32_t dt_uv_pitch;
    uint32_t dt_tiling_mode;
    uint32_t dt_swizzle_mode;
    uint32_t dt_array_mode;
    uint32_t dt_field_mode;
    uint32_t dt_out_format;
    uint32_t dt_surf_tile_config;
    uint32_t dt_uv_surf_tile_config;
    uint32_t dt_luma_top_offset;
    uint32_t dt_luma_bottom_offset;
    uint32_t dt_chroma_top_offset;
    uint32_t dt_chroma_bottom_offset;
    uint32_t dt_chromaV_top_offset;
    uint32_t dt_chromaV_bottom_offset;

    uint32_t mif_wrc_en;
    uint32_t db_pitch_uv;
    uint32_t reserved1[2];
} rvcn_dec_message_decode_t;

typedef struct {
    uint32_t offset;
    uint32_t size;
} rvcn_dec_av1_tile_info_t;

typedef struct {
    uint32_t wmtype;
    int32_t  wmmat[6];
    uint8_t  invalid;
    uint8_t  reserved[3];
} rvcn_dec_av1_gm_t;

typedef struct {
    uint8_t  apply_grain;
    uint8_t  scaling_points_y[14][2];
    uint8_t  num_y_points;
    uint8_t  scaling_points_cb[10][2];
    uint8_t  num_cb_points;
    uint8_t  scaling_points_cr[10][2];
    uint8_t  num_cr_points;
    uint8_t  scaling_shift;
    uint8_t  ar_coeff_lag;
    int8_t   ar_coeffs_y[24];
    int8_t   ar_coeffs_cb[25];
    int8_t   ar_coeffs_cr[25];
    uint8_t  ar_coeff_shift;
    uint8_t  grain_scale_shift;
    uint8_t  cb_mult;
    uint8_t  cb_luma_mult;
    uint16_t cb_offset;
    uint8_t  cr_mult;
    uint8_t  cr_luma_mult;
    uint16_t cr_offset;
    uint8_t  overlap_flag;
    uint8_t  clip_to_restricted_range;
    uint8_t  chroma_scaling_from_luma;
    uint8_t  reserved;
    uint16_t random_seed;
    uint16_t reserved2;
} rvcn_dec_av1_fg_t;

typedef struct {
    uint32_t frame_header_flags;
    uint32_t current_frame_id;
    uint32_t frame_offset;

    uint8_t  profile;
    uint8_t  is_annexb;
    uint8_t  frame_type;
    uint8_t  primary_ref_frame;

    uint8_t  curr_pic_idx;
    uint8_t  sb_size;
    uint8_t  interp_filter;
    uint8_t  filter_params[2];
    uint8_t  filter_params_u;
    uint8_t  filter_params_v;
    uint8_t  sharpness_level;

    int8_t   ref_deltas[8];
    int8_t   mode_deltas[2];
    uint8_t  base_qindex;
    int8_t   y_dc_delta_q;
    int8_t   u_dc_delta_q;
    int8_t   v_dc_delta_q;
    int8_t   u_ac_delta_q;
    int8_t   v_ac_delta_q;
    uint8_t  qm_y;
    uint8_t  qm_u;
    uint8_t  qm_v;
    uint8_t  delta_q_res;
    uint8_t  delta_lf_res;
    uint8_t  tile_cols;
    uint8_t  tile_rows;
    uint8_t  tx_mode;
    uint8_t  reference_mode;
    uint8_t  chroma_sample_position;
    uint8_t  reserved0[2];

    uint16_t tile_col_start_sb[65];
    uint16_t tile_row_start_sb[65];
    uint16_t context_update_tile_id;
    uint16_t reserved1;

    uint32_t width;
    uint32_t height;
    uint32_t superres_upscaled_width;
    uint8_t  superres_scale_denominator;
    uint8_t  order_hint_bits;
    uint8_t  ref_frame_map[8];
    uint8_t  frame_refs[7];
    uint8_t  ref_frame_sign_bias[7];

    uint8_t  bit_depth_luma_minus8;
    uint8_t  bit_depth_chroma_minus8;
    uint8_t  feature_mask[8];
    int16_t  feature_data[8][8];

    uint8_t  cdef_damping;
    uint8_t  cdef_bits;
    uint16_t cdef_strengths[16];
    uint16_t cdef_uv_strengths[16];

    uint8_t  frame_restoration_type[3];
    uint8_t  log2_restoration_unit_size_minus5[3];

    uint8_t  p010_mode;
    uint8_t  msb_mode;
    uint8_t  luma_10to8;
    uint8_t  chroma_10to8;
    uint8_t  preskip_segid;
    uint8_t  last_active_segid;
    uint8_t  seg_lossless_flag;
    uint8_t  coded_lossless;

    rvcn_dec_av1_fg_t        film_grain;
    uint32_t                 uncompressed_header_size;
    rvcn_dec_av1_gm_t        global_motion[8];
    uint32_t                 tile_count;
    rvcn_dec_av1_tile_info_t tile_info[GAPU_AV1_MAX_TILES];
} rvcn_dec_message_av1_t;

typedef struct {
    uint32_t frame_header_flags;

    uint8_t  frame_context_idx;
    uint8_t  reset_frame_context;
    uint8_t  curr_pic_idx;
    uint8_t  interp_filter;

    uint8_t  filter_level;
    uint8_t  sharpness_level;
    uint8_t  lf_adj_level[8][4][2];
    uint8_t  base_qindex;
    int8_t   y_dc_delta_q;
    int8_t   uv_ac_delta_q;
    int8_t   uv_dc_delta_q;

    uint8_t  log2_tile_cols;
    uint8_t  log2_tile_rows;
    uint8_t  tx_mode;
    uint8_t  reference_mode;
    uint8_t  chroma_format;
    uint8_t  ref_frame_map[8];
    uint8_t  frame_refs[3];
    uint8_t  ref_frame_sign_bias[3];
    uint8_t  frame_to_show;

    uint8_t  bit_depth_luma_minus8;
    uint8_t  bit_depth_chroma_minus8;
    uint8_t  p010_mode;
    uint8_t  msb_mode;
    uint8_t  luma_10to8;
    uint8_t  chroma_10to8;
    uint8_t  reserved0[2];

    uint32_t uncompressed_header_size;
    uint32_t compressed_header_size;
    uint8_t  seg_feature_mask[8];
    int16_t  seg_feature_data[8][4];
} rvcn_dec_message_vp9_t;

typedef struct {
    uint32_t dpbConfigFlags;
    uint32_t dpbLumaPitch;
    uint32_t dpbLumaAlignedHeight;
    uint32_t dpbLumaAlignedSize;

    uint32_t dpbChromaPitch;
    uint32_t dpbChromaAlignedHeight;
    uint32_t dpbChromaAlignedSize;

    uint8_t  dpbArraySize;
    uint8_t  dpbCurArraySlice;
    uint8_t  dpbRefArraySlice[16];
    uint8_t  dpbReserved0[2];

    uint32_t dpbAddrLo[16];
    uint32_t dpbAddrHi[16];
    uint32_t dpbCurrLo;
    uint32_t dpbCurrHi;
    uint32_t dpbCurrPicIdx;
    uint32_t dpbReserved1[3];
} rvcn_dec_message_dynamic_dpb_t2_t;

typedef struct {
    uint32_t header_size;
    uint32_t total_size;
    uint32_t num_buffers;
    uint32_t status_report_feedback_number;
    uint32_t status;
    uint32_t reserved[3];
} rvcn_dec_feedback_header_t;

typedef struct {
    uint32_t size;
    uint32_t decoding_time;
    uint32_t decode_plus_overhead;
    uint32_t master_timer_ticks;
} rvcn_dec_feedback_profiling_t;

/* VCN 3.x IB buffer address bundle */
typedef struct {
    uint32_t valid_mask;           /* RDECODE_CMDBUF_FLAGS_* */
    uint64_t msg_buffer_addr;
    uint64_t dpb_buffer_addr;
    uint64_t bitstream_buffer_addr;
    uint64_t target_buffer_addr;
    uint64_t feedback_buffer_addr;
    uint64_t session_context_addr;
    uint64_t prob_tbl_addr;
    uint64_t context_buffer_addr;
} gapu_vcn_ib_addrs_t;

/* ===================== DPB Reference-Frame Slot Manager ===================== */

#define GAPU_VCN_DPB_MAX_SURFACES  16u
#define GAPU_VCN_DPB_INVALID_IDX   0xFFu

typedef struct {
    bool     valid;
    bool     pinned;
    uint8_t  ref_count;
    uint8_t  order_hint;
    uint32_t buffer_handle;
    uint64_t dma_addr;
    uint32_t luma_pitch;
    uint32_t chroma_offset;
    uint32_t byte_size;
    uint32_t width;
    uint32_t height;
    uint32_t last_used_frame;
} gapu_vcn_dpb_surface_t;

typedef struct {
    gapu_vcn_dpb_surface_t surfaces[GAPU_VCN_DPB_MAX_SURFACES];
    uint8_t                ref_map[GAPU_VCN_MAX_DPB_SLOTS]; /* ref slot 0..7 -> surface idx or 0xFF */
    uint32_t               active_surface_count;
} gapu_vcn_dpb_t;

/* Frame decode submission parameters for packet builders. */
typedef struct {
    uint32_t stream_handle;
    uint32_t feedback_number;
    uint32_t bitstream_size;
    uint32_t output_width;
    uint32_t output_height;
    uint32_t output_luma_pitch;
    uint32_t output_chroma_offset;
    uint32_t output_total_size;
    uint64_t output_dma_addr;
    uint8_t  curr_pic_idx;
    bool     output_p010;
} gapu_vcn_decode_params_t;

/* ===================== Public API ===================== */

/* Alignment helpers for VCN 3.x surfaces. */
uint32_t gapu_vcn_align_pitch(uint32_t width, uint32_t bytes_per_pixel);
uint32_t gapu_vcn_align_height(uint32_t height);

/* DPB slot lifecycle operations. */
void gapu_vcn_dpb_init(gapu_vcn_dpb_t *dpb);

bool gapu_vcn_dpb_bind_surface(gapu_vcn_dpb_t *dpb,
                               uint8_t         surf_idx,
                               uint32_t        buffer_handle,
                               uint64_t        dma_addr,
                               uint32_t        luma_pitch,
                               uint32_t        chroma_offset,
                               uint32_t        byte_size);

void gapu_vcn_dpb_unbind_handle(gapu_vcn_dpb_t *dpb, uint32_t buffer_handle);

bool gapu_vcn_dpb_alloc_surface(gapu_vcn_dpb_t *dpb,
                                uint32_t        frame_num,
                                uint8_t        *out_surf_idx);

bool gapu_vcn_dpb_evict_lru(gapu_vcn_dpb_t *dpb, uint8_t *out_surf_idx);

void gapu_vcn_dpb_apply_refresh(gapu_vcn_dpb_t *dpb,
                                uint8_t         surf_idx,
                                uint8_t         refresh_frame_flags,
                                uint32_t        width,
                                uint32_t        height,
                                uint8_t         order_hint,
                                uint32_t        frame_num);

bool gapu_vcn_dpb_lookup_ref(const gapu_vcn_dpb_t *dpb,
                             uint8_t               ref_slot,
                             uint8_t              *out_surf_idx,
                             uint64_t             *out_dma_addr);

void gapu_vcn_dpb_export_ref_info(const gapu_vcn_dpb_t  *dpb,
                                  gapu_ref_frame_info_t  out_refs[GAPU_VCN_MAX_DPB_SLOTS]);

/* Deterministic RDECODE message builders (returns bytes written, or 0 on error/overflow). */
size_t gapu_vcn_build_create_msg(uint8_t         *out_buf,
                                 size_t           out_cap,
                                 uint32_t         stream_handle,
                                 uint32_t         feedback_num,
                                 gapu_vcn_codec_t codec,
                                 uint32_t         width,
                                 uint32_t         height);

size_t gapu_vcn_build_destroy_msg(uint8_t  *out_buf,
                                  size_t    out_cap,
                                  uint32_t  stream_handle,
                                  uint32_t  feedback_num);

size_t gapu_vcn_build_av1_decode_msg(uint8_t                        *out_buf,
                                     size_t                          out_cap,
                                     const gapu_av1_seq_hdr_t       *seq,
                                     const gapu_av1_frame_hdr_t     *frame,
                                     const gapu_vcn_dpb_t           *dpb,
                                     const gapu_vcn_decode_params_t *params);

size_t gapu_vcn_build_vp9_decode_msg(uint8_t                        *out_buf,
                                     size_t                          out_cap,
                                     const gapu_vp9_frame_hdr_t     *frame,
                                     const gapu_vcn_dpb_t           *dpb,
                                     const gapu_vcn_decode_params_t *params);

/* ===================== MMHUB AGP Translation & RBC State Helpers ===================== */

typedef struct {
    uint32_t agp_base; /* MMMC_VM_AGP_BASE (bits [23:0] -> addr >> 24) */
    uint32_t agp_bot;  /* MMMC_VM_AGP_BOT  (bits [23:0] -> addr >> 24) */
    uint32_t agp_top;  /* MMMC_VM_AGP_TOP  (bits [23:0], inclusive 16 MiB block) */
} gapu_vcn_agp_aperture_t;

typedef enum {
    GAPU_VCN_RBC_OK              = 0,
    GAPU_VCN_RBC_ERR_INVALID_ARG = 1,
    GAPU_VCN_RBC_ERR_MMIO        = 2,
    GAPU_VCN_RBC_ERR_VCPU_HALTED = 3,
    GAPU_VCN_RBC_ERR_BUSY        = 4,
    GAPU_VCN_RBC_ERR_TIMEOUT     = 5,
} gapu_vcn_rbc_status_t;

typedef struct {
    bool (*read32)(void *ctx, uint32_t reg_dword_off, uint32_t *out_val);
    bool (*write32)(void *ctx, uint32_t reg_dword_off, uint32_t val);
    void (*delay_us)(void *ctx, uint32_t us);
    void *ctx;
} gapu_vcn_mmio_ops_t;

typedef struct {
    uint32_t vcn_seg0_base;     /* VCN UVD base segment in dwords (IP Discovery bases[1] on VCN 3.x) */
    uint64_t ring_mc_addr;      /* Private GPU-MC ring base address (256-byte aligned, <= 48-bit) */
    uint32_t ring_size_bytes;   /* Power-of-two ring size in bytes (256 .. 1 MiB) */
    uint32_t idle_timeout_ms;   /* Bounded idle wait before switching (clamped <= 25 ms) */
    uint32_t rptr_addr_hi_off;  /* Optional dword offset for RPTR_ADDR_HI (0 = skip on VCN 3.0/3.1) */
} gapu_vcn_rbc_plan_t;

typedef struct {
    bool     valid;
    uint32_t uvd_status;
    uint32_t rbc_rb_cntl;
    uint32_t rbc_rb_rptr;
    uint32_t rbc_rb_wptr;
    uint32_t rbc_rb_rptr_addr_lo;
    uint32_t rbc_rb_rptr_addr_hi;
    uint32_t lmi_rbc_bar_lo;
    uint32_t lmi_rbc_bar_hi;
    uint32_t lmi_rbc_rb_vmid;
} gapu_vcn_rbc_snapshot_t;

/*
 * Validate MMHUB MMMC_VM_AGP_BASE/BOT/TOP and translate a 44-bit host physical
 * DMA range into MMHUB VMID 0 GPU MC space:
 *   gpuMcAddr = (agp_bot << 24) + (host_phys_addr - (agp_base << 24))
 * Fails closed (returns false, *out_gpu_mc_addr = 0) if AGP is disabled
 * (agp_bot > agp_top), malformed, or does not cover [host_phys_addr, +byte_size).
 */
bool gapu_vcn_agp_translate(const gapu_vcn_agp_aperture_t *agp,
                            uint64_t                       host_phys_addr,
                            uint64_t                       byte_size,
                            uint64_t                      *out_gpu_mc_addr);

/* Deterministic VCN 3.1.x IB command-buffer dword emitter (returns dwords written, or 0 on error). */
size_t gapu_vcn_build_decode_ib(uint32_t                  *out_dwords,
                                size_t                     max_dwords,
                                uint32_t                   vcn_seg0_base,
                                const gapu_vcn_ib_addrs_t *addrs);

/*
 * Emit real MIT vcn_v3_0 PACKET0 RB indirect-buffer exec + VCN_DEC_CMD_FENCE
 * memory writeback to a private GPU-MC fence address (returns dwords written,
 * or 0 on error). Never touches Apple's MMUVD_SCRATCH9.
 */
size_t gapu_vcn_build_rb_submit(uint32_t *out_dwords,
                                size_t    max_dwords,
                                uint32_t  vcn_seg0_base,
                                uint64_t  ib_mc_addr,
                                uint32_t  ib_size_dwords,
                                uint64_t  fence_mc_addr,
                                uint32_t  fence_value);

/* Validate RBC switch plan and compute 5-bit UVD_RBC_RB_CNTL.RB_BUFSZ. */
bool gapu_vcn_rbc_plan_valid(const gapu_vcn_rbc_plan_t *plan, uint32_t *out_rb_bufsz);

/* Verify VCPU is booted and responsive via MMUVD_STATUS (fail closed if halted). */
gapu_vcn_rbc_status_t gapu_vcn_rbc_check_vcpu_alive(const gapu_vcn_mmio_ops_t *ops,
                                                    uint32_t                   vcn_seg0_base,
                                                    uint32_t                  *out_status);

/* Bounded poll (<= 25 ms) for RBC idle (RPTR == WPTR and UVD_STATUS not busy). */
gapu_vcn_rbc_status_t gapu_vcn_rbc_wait_idle(const gapu_vcn_mmio_ops_t *ops,
                                             uint32_t                   vcn_seg0_base,
                                             uint32_t                   timeout_ms);

/* Snapshot Apple's live RBC registers verbatim without modifying hardware state. */
gapu_vcn_rbc_status_t gapu_vcn_rbc_snapshot(const gapu_vcn_mmio_ops_t *ops,
                                            const gapu_vcn_rbc_plan_t *plan,
                                            gapu_vcn_rbc_snapshot_t   *out_snap);

/* Halt fetch, switch RBC to private GPU-MC ring (disabling RPTR writeback), and clear RB_NO_FETCH. */
gapu_vcn_rbc_status_t gapu_vcn_rbc_program_private(const gapu_vcn_mmio_ops_t     *ops,
                                                   const gapu_vcn_rbc_plan_t     *plan,
                                                   const gapu_vcn_rbc_snapshot_t *saved);

/* Halt fetch and restore Apple's saved RBC registers verbatim. */
gapu_vcn_rbc_status_t gapu_vcn_rbc_restore(const gapu_vcn_mmio_ops_t     *ops,
                                           const gapu_vcn_rbc_plan_t     *plan,
                                           const gapu_vcn_rbc_snapshot_t *saved);

/* Full begin-switch sequence: VCPU alive -> bounded idle wait -> snapshot -> program private ring. */
gapu_vcn_rbc_status_t gapu_vcn_rbc_begin_switch(const gapu_vcn_mmio_ops_t *ops,
                                                const gapu_vcn_rbc_plan_t *plan,
                                                gapu_vcn_rbc_snapshot_t   *out_snap);

/* Full end-switch sequence: halt fetch and restore saved Apple RBC registers verbatim. */
gapu_vcn_rbc_status_t gapu_vcn_rbc_end_switch(const gapu_vcn_mmio_ops_t     *ops,
                                              const gapu_vcn_rbc_plan_t     *plan,
                                              const gapu_vcn_rbc_snapshot_t *saved);

#ifdef __cplusplus
}
#endif

#endif /* GARNETAPU_VCN_RDECODE_H */
