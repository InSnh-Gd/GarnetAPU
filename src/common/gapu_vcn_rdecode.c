/* SPDX-License-Identifier: MIT */
#include "gapu_vcn_rdecode.h"

#include <string.h>

static uint32_t align_up_u32(uint32_t val, uint32_t align) {
    if (align <= 1u) {
        return val;
    }
    uint32_t rem = val % align;
    if (rem == 0u) {
        return val;
    }
    uint32_t add = align - rem;
    if (val > UINT32_MAX - add) {
        return val;
    }
    return val + add;
}

static size_t align_up_sz(size_t val, size_t align) {
    if (align <= 1u) {
        return val;
    }
    size_t rem = val % align;
    if (rem == 0u) {
        return val;
    }
    size_t add = align - rem;
    if (val > SIZE_MAX - add) {
        return val;
    }
    return val + add;
}

static bool gpu_mc_addr_valid(uint64_t addr) {
    return addr != 0u && (addr & ~GAPU_VCN_GPU_MC_ADDR_MASK) == 0u;
}

static bool dma_addr_valid(uint64_t addr) {
    return gpu_mc_addr_valid(addr);
}

static bool host_dma_range_valid(uint64_t addr, uint64_t byte_size) {
    if (addr == 0u || byte_size == 0u || addr > GAPU_VCN_DMA_ADDR_MASK) {
        return false;
    }
    return byte_size <= (GAPU_VCN_DMA_ADDR_MASK - addr) + 1ULL;
}

static bool gpu_mc_range_valid(uint64_t addr, uint64_t byte_size) {
    if (addr == 0u || byte_size == 0u || addr > GAPU_VCN_GPU_MC_ADDR_MASK) {
        return false;
    }
    return byte_size <= (GAPU_VCN_GPU_MC_ADDR_MASK - addr) + 1ULL;
}

static bool vcn_seg_base_valid(uint32_t vcn_seg0_base) {
    return vcn_seg0_base <= GAPU_VCN3_MAX_SEG_BASE;
}

uint32_t gapu_vcn_align_pitch(uint32_t width, uint32_t bytes_per_pixel) {
    if (width == 0u || bytes_per_pixel == 0u) {
        return 0u;
    }
    uint64_t raw = (uint64_t)width * (uint64_t)bytes_per_pixel;
    if (raw > UINT32_MAX - GAPU_VCN_PITCH_ALIGN_BYTES) {
        return 0u;
    }
    return align_up_u32((uint32_t)raw, GAPU_VCN_PITCH_ALIGN_BYTES);
}

uint32_t gapu_vcn_align_height(uint32_t height) {
    if (height == 0u || height > UINT32_MAX - GAPU_VCN_HEIGHT_ALIGN_PX) {
        return 0u;
    }
    return align_up_u32(height, GAPU_VCN_HEIGHT_ALIGN_PX);
}

/* ===================== DPB Reference-Frame Slot Manager ===================== */

void gapu_vcn_dpb_init(gapu_vcn_dpb_t *dpb) {
    if (dpb == NULL) {
        return;
    }
    memset(dpb, 0, sizeof(*dpb));
    for (uint8_t i = 0u; i < GAPU_VCN_MAX_DPB_SLOTS; ++i) {
        dpb->ref_map[i] = GAPU_VCN_DPB_INVALID_IDX;
    }
}

static void dpb_recount_refs(gapu_vcn_dpb_t *dpb) {
    for (uint8_t s = 0u; s < GAPU_VCN_DPB_MAX_SURFACES; ++s) {
        dpb->surfaces[s].ref_count = 0u;
    }
    for (uint8_t r = 0u; r < GAPU_VCN_MAX_DPB_SLOTS; ++r) {
        uint8_t s = dpb->ref_map[r];
        if (s < GAPU_VCN_DPB_MAX_SURFACES && dpb->surfaces[s].valid) {
            dpb->surfaces[s].ref_count++;
        } else if (s != GAPU_VCN_DPB_INVALID_IDX) {
            dpb->ref_map[r] = GAPU_VCN_DPB_INVALID_IDX;
        }
    }
    uint32_t count = 0u;
    for (uint8_t s = 0u; s < GAPU_VCN_DPB_MAX_SURFACES; ++s) {
        if (dpb->surfaces[s].valid) {
            count++;
        }
    }
    dpb->active_surface_count = count;
}

bool gapu_vcn_dpb_bind_surface(gapu_vcn_dpb_t *dpb,
                               uint8_t         surf_idx,
                               uint32_t        buffer_handle,
                               uint64_t        dma_addr,
                               uint32_t        luma_pitch,
                               uint32_t        chroma_offset,
                               uint32_t        byte_size) {
    if (dpb == NULL || surf_idx >= GAPU_VCN_DPB_MAX_SURFACES ||
        buffer_handle == 0u || !dma_addr_valid(dma_addr) ||
        luma_pitch == 0u || byte_size == 0u || chroma_offset >= byte_size) {
        return false;
    }
    gapu_vcn_dpb_surface_t *surf = &dpb->surfaces[surf_idx];
    surf->valid           = true;
    surf->pinned          = true;
    surf->buffer_handle   = buffer_handle;
    surf->dma_addr        = dma_addr;
    surf->luma_pitch      = luma_pitch;
    surf->chroma_offset   = chroma_offset;
    surf->byte_size       = byte_size;
    surf->last_used_frame = 0u;
    dpb_recount_refs(dpb);
    return true;
}

void gapu_vcn_dpb_unbind_handle(gapu_vcn_dpb_t *dpb, uint32_t buffer_handle) {
    if (dpb == NULL || buffer_handle == 0u) {
        return;
    }
    for (uint8_t s = 0u; s < GAPU_VCN_DPB_MAX_SURFACES; ++s) {
        if (dpb->surfaces[s].valid && dpb->surfaces[s].buffer_handle == buffer_handle) {
            for (uint8_t r = 0u; r < GAPU_VCN_MAX_DPB_SLOTS; ++r) {
                if (dpb->ref_map[r] == s) {
                    dpb->ref_map[r] = GAPU_VCN_DPB_INVALID_IDX;
                }
            }
            memset(&dpb->surfaces[s], 0, sizeof(dpb->surfaces[s]));
        }
    }
    dpb_recount_refs(dpb);
}

bool gapu_vcn_dpb_alloc_surface(gapu_vcn_dpb_t *dpb,
                                uint32_t        frame_num,
                                uint8_t        *out_surf_idx) {
    if (dpb == NULL || out_surf_idx == NULL) {
        return false;
    }
    /* Prefer a valid, bound surface with ref_count == 0 and oldest last_used_frame. */
    uint8_t  best       = GAPU_VCN_DPB_INVALID_IDX;
    uint32_t best_frame = UINT32_MAX;
    for (uint8_t s = 0u; s < GAPU_VCN_DPB_MAX_SURFACES; ++s) {
        if (dpb->surfaces[s].valid && dpb->surfaces[s].ref_count == 0u) {
            if (best == GAPU_VCN_DPB_INVALID_IDX || dpb->surfaces[s].last_used_frame < best_frame) {
                best       = s;
                best_frame = dpb->surfaces[s].last_used_frame;
            }
        }
    }
    if (best != GAPU_VCN_DPB_INVALID_IDX) {
        dpb->surfaces[best].last_used_frame = frame_num;
        *out_surf_idx                       = best;
        return true;
    }
    /* If all valid surfaces are referenced, evict LRU referenced surface. */
    if (gapu_vcn_dpb_evict_lru(dpb, &best)) {
        dpb->surfaces[best].last_used_frame = frame_num;
        *out_surf_idx                       = best;
        return true;
    }
    return false;
}

bool gapu_vcn_dpb_evict_lru(gapu_vcn_dpb_t *dpb, uint8_t *out_surf_idx) {
    if (dpb == NULL || out_surf_idx == NULL) {
        return false;
    }
    uint8_t  victim       = GAPU_VCN_DPB_INVALID_IDX;
    uint32_t victim_frame = UINT32_MAX;
    for (uint8_t s = 0u; s < GAPU_VCN_DPB_MAX_SURFACES; ++s) {
        if (dpb->surfaces[s].valid) {
            if (victim == GAPU_VCN_DPB_INVALID_IDX ||
                dpb->surfaces[s].last_used_frame < victim_frame) {
                victim       = s;
                victim_frame = dpb->surfaces[s].last_used_frame;
            }
        }
    }
    if (victim == GAPU_VCN_DPB_INVALID_IDX) {
        return false;
    }
    for (uint8_t r = 0u; r < GAPU_VCN_MAX_DPB_SLOTS; ++r) {
        if (dpb->ref_map[r] == victim) {
            dpb->ref_map[r] = GAPU_VCN_DPB_INVALID_IDX;
        }
    }
    dpb_recount_refs(dpb);
    *out_surf_idx = victim;
    return true;
}

void gapu_vcn_dpb_apply_refresh(gapu_vcn_dpb_t *dpb,
                                uint8_t         surf_idx,
                                uint8_t         refresh_frame_flags,
                                uint32_t        width,
                                uint32_t        height,
                                uint8_t         order_hint,
                                uint32_t        frame_num) {
    if (dpb == NULL || surf_idx >= GAPU_VCN_DPB_MAX_SURFACES || !dpb->surfaces[surf_idx].valid) {
        return;
    }
    dpb->surfaces[surf_idx].width           = width;
    dpb->surfaces[surf_idx].height          = height;
    dpb->surfaces[surf_idx].order_hint      = order_hint;
    dpb->surfaces[surf_idx].last_used_frame = frame_num;

    for (uint8_t r = 0u; r < GAPU_VCN_MAX_DPB_SLOTS; ++r) {
        if ((refresh_frame_flags & (uint8_t)(1u << r)) != 0u) {
            dpb->ref_map[r] = surf_idx;
        }
    }
    dpb_recount_refs(dpb);
}

bool gapu_vcn_dpb_lookup_ref(const gapu_vcn_dpb_t *dpb,
                             uint8_t               ref_slot,
                             uint8_t              *out_surf_idx,
                             uint64_t             *out_dma_addr) {
    if (dpb == NULL || ref_slot >= GAPU_VCN_MAX_DPB_SLOTS) {
        return false;
    }
    uint8_t s = dpb->ref_map[ref_slot];
    if (s >= GAPU_VCN_DPB_MAX_SURFACES || !dpb->surfaces[s].valid) {
        return false;
    }
    if (out_surf_idx != NULL) {
        *out_surf_idx = s;
    }
    if (out_dma_addr != NULL) {
        *out_dma_addr = dpb->surfaces[s].dma_addr;
    }
    return true;
}

void gapu_vcn_dpb_export_ref_info(const gapu_vcn_dpb_t  *dpb,
                                  gapu_ref_frame_info_t  out_refs[GAPU_VCN_MAX_DPB_SLOTS]) {
    if (out_refs == NULL) {
        return;
    }
    memset(out_refs, 0, sizeof(gapu_ref_frame_info_t) * GAPU_VCN_MAX_DPB_SLOTS);
    if (dpb == NULL) {
        return;
    }
    for (uint8_t r = 0u; r < GAPU_VCN_MAX_DPB_SLOTS; ++r) {
        uint8_t s = dpb->ref_map[r];
        if (s < GAPU_VCN_DPB_MAX_SURFACES && dpb->surfaces[s].valid) {
            out_refs[r].valid      = true;
            out_refs[r].width      = dpb->surfaces[s].width;
            out_refs[r].height     = dpb->surfaces[s].height;
            out_refs[r].order_hint = dpb->surfaces[s].order_hint;
        }
    }
}

/* ===================== Common RDECODE Sub-Message Builders ===================== */

static void fill_decode_common(rvcn_dec_message_decode_t      *dec,
                               uint32_t                        stream_type,
                               const gapu_vcn_decode_params_t *params) {
    uint32_t bpp      = params->output_p010 ? 2u : 1u;
    uint32_t pitch    = params->output_luma_pitch ? params->output_luma_pitch
                                                  : gapu_vcn_align_pitch(params->output_width, bpp);
    uint32_t aligned_h = gapu_vcn_align_height(params->output_height);
    uint32_t chroma_off = params->output_chroma_offset ? params->output_chroma_offset
                                                       : (pitch * aligned_h);

    dec->stream_type            = stream_type;
    dec->decode_flags           = 0u;
    dec->width_in_samples       = params->output_width;
    dec->height_in_samples      = params->output_height;
    dec->bsd_size               = params->bitstream_size;
    dec->dpb_size               = 0u;
    dec->dt_size                = params->output_total_size;
    dec->decode_buffer_flags    = RDECODE_DPB_TYPE_TIER_2;

    dec->db_pitch               = pitch;
    dec->db_pitch_uv            = pitch;
    dec->db_aligned_height      = aligned_h;
    dec->db_tiling_mode         = RDECODE_SW_MODE_LINEAR;
    dec->db_swizzle_mode        = RDECODE_SW_MODE_LINEAR;
    dec->db_array_mode          = RDECODE_ARRAY_MODE_LINEAR;

    dec->dt_pitch               = pitch;
    dec->dt_uv_pitch            = pitch;
    dec->dt_tiling_mode         = RDECODE_SW_MODE_LINEAR;
    dec->dt_swizzle_mode        = RDECODE_SW_MODE_LINEAR;
    dec->dt_array_mode          = RDECODE_ARRAY_MODE_LINEAR;
    dec->dt_out_format          = params->output_p010 ? RDECODE_OUT_FORMAT_P010 : RDECODE_OUT_FORMAT_NV12;
    dec->dt_luma_top_offset     = 0u;
    dec->dt_luma_bottom_offset  = 0u;
    dec->dt_chroma_top_offset   = chroma_off;
    dec->dt_chroma_bottom_offset = chroma_off;
    dec->mif_wrc_en             = 1u;
}

static void fill_dynamic_dpb_t2(rvcn_dec_message_dynamic_dpb_t2_t *t2,
                                const gapu_vcn_dpb_t              *dpb,
                                const gapu_vcn_decode_params_t    *params) {
    uint32_t bpp       = params->output_p010 ? 2u : 1u;
    uint32_t pitch     = params->output_luma_pitch ? params->output_luma_pitch
                                                   : gapu_vcn_align_pitch(params->output_width, bpp);
    uint32_t aligned_h = gapu_vcn_align_height(params->output_height);
    uint32_t luma_sz   = pitch * aligned_h;
    uint32_t chroma_h  = aligned_h / 2u;
    uint32_t chroma_sz = pitch * chroma_h;

    t2->dpbConfigFlags        = RDECODE_DYNAMIC_DPB_FLAG_T2;
    t2->dpbLumaPitch          = pitch;
    t2->dpbLumaAlignedHeight  = aligned_h;
    t2->dpbLumaAlignedSize    = luma_sz;
    t2->dpbChromaPitch        = pitch;
    t2->dpbChromaAlignedHeight = chroma_h;
    t2->dpbChromaAlignedSize  = chroma_sz;
    t2->dpbCurrLo             = (uint32_t)(params->output_dma_addr & 0xFFFFFFFFULL);
    t2->dpbCurrHi             = (uint32_t)(params->output_dma_addr >> 32);
    t2->dpbCurrPicIdx         = params->curr_pic_idx;
    t2->dpbCurArraySlice      = params->curr_pic_idx;

    uint8_t arr_size = 0u;
    for (uint8_t s = 0u; s < GAPU_VCN_DPB_MAX_SURFACES; ++s) {
        t2->dpbRefArraySlice[s] = GAPU_VCN_DPB_INVALID_IDX;
        if (dpb != NULL && dpb->surfaces[s].valid) {
            t2->dpbAddrLo[s]        = (uint32_t)(dpb->surfaces[s].dma_addr & 0xFFFFFFFFULL);
            t2->dpbAddrHi[s]        = (uint32_t)(dpb->surfaces[s].dma_addr >> 32);
            t2->dpbRefArraySlice[s] = s;
            arr_size                = (uint8_t)(s + 1u);
        }
    }
    t2->dpbArraySize = arr_size;
}

/* ===================== Create / Destroy Message Builders ===================== */

size_t gapu_vcn_build_create_msg(uint8_t         *out_buf,
                                 size_t           out_cap,
                                 uint32_t         stream_handle,
                                 uint32_t         feedback_num,
                                 gapu_vcn_codec_t codec,
                                 uint32_t         width,
                                 uint32_t         height) {
    if (out_buf == NULL || width < GAPU_VCN_MIN_WIDTH || width > GAPU_VCN_MAX_WIDTH ||
        height < GAPU_VCN_MIN_HEIGHT || height > GAPU_VCN_MAX_HEIGHT) {
        return 0u;
    }

    uint32_t stream_type = 0u;
    if (codec == GAPU_VCN_CODEC_AV1) {
        stream_type = RDECODE_CODEC_AV1;
    } else if (codec == GAPU_VCN_CODEC_VP9) {
        stream_type = RDECODE_CODEC_VP9;
    } else {
        return 0u;
    }

    size_t hdr_sz    = align_up_sz(sizeof(rvcn_dec_message_header_t), 16u);
    size_t create_sz = align_up_sz(sizeof(rvcn_dec_message_create_t), 16u);
    size_t total_sz  = hdr_sz + create_sz;
    if (out_cap < total_sz) {
        return 0u;
    }

    memset(out_buf, 0, total_sz);

    rvcn_dec_message_header_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.header_size                   = (uint32_t)hdr_sz;
    hdr.total_size                    = (uint32_t)total_sz;
    hdr.num_buffers                   = 1u;
    hdr.msg_type                      = RDECODE_MSG_CREATE;
    hdr.stream_handle                 = stream_handle;
    hdr.status_report_feedback_number = feedback_num;
    hdr.index[0].message_id           = RDECODE_MESSAGE_CREATE;
    hdr.index[0].offset               = (uint32_t)hdr_sz;
    hdr.index[0].size                 = (uint32_t)sizeof(rvcn_dec_message_create_t);
    hdr.index[0].filled               = 0u;

    rvcn_dec_message_create_t crt;
    memset(&crt, 0, sizeof(crt));
    crt.stream_type       = stream_type;
    crt.session_flags     = 0u;
    crt.width_in_samples  = width;
    crt.height_in_samples = height;

    memcpy(out_buf, &hdr, sizeof(hdr));
    memcpy(out_buf + hdr_sz, &crt, sizeof(crt));
    return total_sz;
}

size_t gapu_vcn_build_destroy_msg(uint8_t  *out_buf,
                                  size_t    out_cap,
                                  uint32_t  stream_handle,
                                  uint32_t  feedback_num) {
    if (out_buf == NULL) {
        return 0u;
    }
    size_t hdr_sz = align_up_sz(sizeof(rvcn_dec_message_header_t), 16u);
    if (out_cap < hdr_sz) {
        return 0u;
    }
    memset(out_buf, 0, hdr_sz);

    rvcn_dec_message_header_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.header_size                   = (uint32_t)hdr_sz;
    hdr.total_size                    = (uint32_t)hdr_sz;
    hdr.num_buffers                   = 0u;
    hdr.msg_type                      = RDECODE_MSG_DESTROY;
    hdr.stream_handle                 = stream_handle;
    hdr.status_report_feedback_number = feedback_num;

    memcpy(out_buf, &hdr, sizeof(hdr));
    return hdr_sz;
}

/* ===================== AV1 Decode Message Builder ===================== */

size_t gapu_vcn_build_av1_decode_msg(uint8_t                        *out_buf,
                                     size_t                          out_cap,
                                     const gapu_av1_seq_hdr_t       *seq,
                                     const gapu_av1_frame_hdr_t     *frame,
                                     const gapu_vcn_dpb_t           *dpb,
                                     const gapu_vcn_decode_params_t *params) {
    if (out_buf == NULL || seq == NULL || frame == NULL || params == NULL ||
        !seq->valid || !frame->valid || !dma_addr_valid(params->output_dma_addr)) {
        return 0u;
    }

    size_t off_hdr = 0u;
    size_t off_dec = align_up_sz(sizeof(rvcn_dec_message_header_t), 16u);
    size_t off_av1 = off_dec + align_up_sz(sizeof(rvcn_dec_message_decode_t), 16u);
    size_t off_dpb = off_av1 + align_up_sz(sizeof(rvcn_dec_message_av1_t), 16u);
    size_t total   = off_dpb + align_up_sz(sizeof(rvcn_dec_message_dynamic_dpb_t2_t), 16u);

    if (out_cap < total) {
        return 0u;
    }

    /* Zero full output buffer and write each sub-message directly in place (tiny stack frame). */
    memset(out_buf, 0, total);

    rvcn_dec_message_header_t *hdr = (rvcn_dec_message_header_t *)(void *)(out_buf + off_hdr);
    hdr->header_size                   = (uint32_t)off_dec;
    hdr->total_size                    = (uint32_t)total;
    hdr->num_buffers                   = 3u;
    hdr->msg_type                      = RDECODE_MSG_DECODE;
    hdr->stream_handle                 = params->stream_handle;
    hdr->status_report_feedback_number = params->feedback_number;

    hdr->index[0].message_id = RDECODE_MESSAGE_DECODE;
    hdr->index[0].offset     = (uint32_t)off_dec;
    hdr->index[0].size       = (uint32_t)sizeof(rvcn_dec_message_decode_t);

    hdr->index[1].message_id = RDECODE_MESSAGE_AV1;
    hdr->index[1].offset     = (uint32_t)off_av1;
    hdr->index[1].size       = (uint32_t)sizeof(rvcn_dec_message_av1_t);

    hdr->index[2].message_id = RDECODE_MESSAGE_DYNAMIC_DPB_T2;
    hdr->index[2].offset     = (uint32_t)off_dpb;
    hdr->index[2].size       = (uint32_t)sizeof(rvcn_dec_message_dynamic_dpb_t2_t);

    rvcn_dec_message_decode_t *dec = (rvcn_dec_message_decode_t *)(void *)(out_buf + off_dec);
    fill_decode_common(dec, RDECODE_CODEC_AV1, params);

    rvcn_dec_message_av1_t *av1 = (rvcn_dec_message_av1_t *)(void *)(out_buf + off_av1);

    /* Pack frame_header_flags matching MIT Mesa radeon_vcn_dec.c AV1 layout */
    uint32_t flags = 0u;
    if (frame->show_frame)                     flags |= (1u << 0);
    if (frame->disable_cdf_update)             flags |= (1u << 1);
    if (frame->allow_screen_content_tools)     flags |= (1u << 2);
    if (frame->force_integer_mv)               flags |= (1u << 3);
    if (frame->allow_intrabc)                  flags |= (1u << 4);
    if (frame->allow_high_precision_mv)        flags |= (1u << 5);
    if (frame->is_motion_mode_switchable)      flags |= (1u << 6);
    if (frame->use_ref_frame_mvs)              flags |= (1u << 7);
    if (frame->disable_frame_end_update_cdf)   flags |= (1u << 8);
    if (frame->segmentation_enabled)           flags |= (1u << 9);
    if (frame->segmentation_update_map)        flags |= (1u << 10);
    if (frame->segmentation_temporal_update)   flags |= (1u << 11);
    if (frame->delta_q_present)                flags |= (1u << 12);
    if (frame->delta_lf_present)               flags |= (1u << 13);
    if (frame->delta_lf_multi)                 flags |= (1u << 14);
    if (frame->loop_filter_delta_enabled)      flags |= (1u << 15);
    if (frame->skip_mode_present)              flags |= (1u << 16);
    if (frame->allow_warped_motion)            flags |= (1u << 17);
    if (frame->reduced_tx_set)                 flags |= (1u << 18);
    if (seq->enable_filter_intra)              flags |= (1u << 19);
    if (seq->enable_intra_edge_filter)         flags |= (1u << 20);
    if (seq->enable_interintra_compound)       flags |= (1u << 21);
    if (seq->enable_masked_compound)           flags |= (1u << 22);
    if (seq->enable_dual_filter)               flags |= (1u << 23);
    if (seq->enable_order_hint)                flags |= (1u << 24);
    if (seq->enable_jnt_comp)                  flags |= (1u << 25);
    if (frame->use_superres)                   flags |= (1u << 26);
    if (frame->show_existing_frame)            flags |= (1u << 27);
    av1->frame_header_flags = flags;

    av1->current_frame_id  = frame->current_frame_id;
    av1->frame_offset      = frame->order_hint;
    av1->profile           = seq->seq_profile;
    av1->is_annexb         = 0u;
    av1->frame_type        = frame->frame_type;
    av1->primary_ref_frame = frame->primary_ref_frame;
    av1->curr_pic_idx      = params->curr_pic_idx;
    av1->sb_size           = seq->use_128x128_superblock ? 1u : 0u;
    av1->interp_filter     = frame->interpolation_filter;

    av1->filter_params[0]  = frame->loop_filter_level[0];
    av1->filter_params[1]  = frame->loop_filter_level[1];
    av1->filter_params_u   = frame->loop_filter_level[2];
    av1->filter_params_v   = frame->loop_filter_level[3];
    av1->sharpness_level   = frame->loop_filter_sharpness;
    memcpy(av1->ref_deltas, frame->loop_filter_ref_deltas, sizeof(av1->ref_deltas));
    memcpy(av1->mode_deltas, frame->loop_filter_mode_deltas, sizeof(av1->mode_deltas));

    av1->base_qindex            = frame->base_q_idx;
    av1->y_dc_delta_q           = frame->delta_q_y_dc;
    av1->u_dc_delta_q           = frame->delta_q_u_dc;
    av1->v_dc_delta_q           = frame->delta_q_v_dc;
    av1->u_ac_delta_q           = frame->delta_q_u_ac;
    av1->v_ac_delta_q           = frame->delta_q_v_ac;
    av1->qm_y                   = frame->qm_y;
    av1->qm_u                   = frame->qm_u;
    av1->qm_v                   = frame->qm_v;
    av1->delta_q_res            = frame->delta_q_res;
    av1->delta_lf_res           = frame->delta_lf_res;
    av1->tile_cols              = frame->tile_cols;
    av1->tile_rows              = frame->tile_rows;
    av1->tx_mode                = frame->tx_mode;
    av1->reference_mode         = frame->reference_select ? 1u : 0u;
    av1->chroma_sample_position = seq->chroma_sample_position;

    memcpy(av1->tile_col_start_sb, frame->tile_col_start_sb, sizeof(av1->tile_col_start_sb));
    memcpy(av1->tile_row_start_sb, frame->tile_row_start_sb, sizeof(av1->tile_row_start_sb));
    av1->context_update_tile_id = frame->context_update_tile_id;

    av1->width                      = frame->frame_width;
    av1->height                     = frame->frame_height;
    av1->superres_upscaled_width    = frame->upscaled_width;
    av1->superres_scale_denominator = frame->superres_denom;
    av1->order_hint_bits            = seq->order_hint_bits;

    for (uint8_t r = 0u; r < GAPU_AV1_NUM_REF_FRAMES; ++r) {
        av1->ref_frame_map[r] = (dpb != NULL) ? dpb->ref_map[r] : GAPU_VCN_DPB_INVALID_IDX;
    }
    for (uint8_t i = 0u; i < GAPU_AV1_REFS_PER_FRAME; ++i) {
        uint8_t slot         = frame->ref_frame_idx[i] & 7u;
        av1->frame_refs[i]   = av1->ref_frame_map[slot];
        av1->ref_frame_sign_bias[i] = 0u;
    }

    uint8_t bd_m8                = (seq->bit_depth >= 8u) ? (uint8_t)(seq->bit_depth - 8u) : 0u;
    av1->bit_depth_luma_minus8   = bd_m8;
    av1->bit_depth_chroma_minus8 = bd_m8;

    memcpy(av1->feature_mask, frame->seg_feature_mask, sizeof(av1->feature_mask));
    memcpy(av1->feature_data, frame->seg_feature_data, sizeof(av1->feature_data));

    av1->cdef_damping = frame->cdef_damping;
    av1->cdef_bits    = frame->cdef_bits;
    for (unsigned i = 0u; i < 8u; ++i) {
        av1->cdef_strengths[i] = (uint16_t)(((uint16_t)frame->cdef_y_pri_strength[i] << 2) |
                                            (uint16_t)(frame->cdef_y_sec_strength[i] & 3u));
        av1->cdef_uv_strengths[i] = (uint16_t)(((uint16_t)frame->cdef_uv_pri_strength[i] << 2) |
                                               (uint16_t)(frame->cdef_uv_sec_strength[i] & 3u));
    }

    for (unsigned p = 0u; p < 3u; ++p) {
        av1->frame_restoration_type[p]            = frame->lr_type[p];
        uint8_t shift                             = (p == 0u) ? frame->lr_unit_shift : (uint8_t)(frame->lr_unit_shift - frame->lr_uv_shift);
        av1->log2_restoration_unit_size_minus5[p] = (uint8_t)(1u + shift);
    }

    av1->p010_mode         = params->output_p010 ? 1u : 0u;
    av1->msb_mode          = params->output_p010 ? 1u : 0u;
    av1->luma_10to8        = (!params->output_p010 && seq->bit_depth > 8u) ? 1u : 0u;
    av1->chroma_10to8      = av1->luma_10to8;
    av1->preskip_segid     = frame->preskip_seg_id ? 1u : 0u;
    av1->last_active_segid = frame->last_active_seg_id;
    av1->coded_lossless    = frame->coded_lossless ? 1u : 0u;

    /* Film grain */
    const gapu_av1_film_grain_t *sfg = &frame->film_grain;
    av1->film_grain.apply_grain              = sfg->apply_grain ? 1u : 0u;
    av1->film_grain.random_seed              = sfg->grain_seed;
    av1->film_grain.num_y_points             = sfg->num_y_points;
    for (uint8_t i = 0u; i < sfg->num_y_points && i < 14u; ++i) {
        av1->film_grain.scaling_points_y[i][0] = sfg->point_y_value[i];
        av1->film_grain.scaling_points_y[i][1] = sfg->point_y_scaling[i];
    }
    av1->film_grain.num_cb_points = sfg->num_cb_points;
    for (uint8_t i = 0u; i < sfg->num_cb_points && i < 10u; ++i) {
        av1->film_grain.scaling_points_cb[i][0] = sfg->point_cb_value[i];
        av1->film_grain.scaling_points_cb[i][1] = sfg->point_cb_scaling[i];
    }
    av1->film_grain.num_cr_points = sfg->num_cr_points;
    for (uint8_t i = 0u; i < sfg->num_cr_points && i < 10u; ++i) {
        av1->film_grain.scaling_points_cr[i][0] = sfg->point_cr_value[i];
        av1->film_grain.scaling_points_cr[i][1] = sfg->point_cr_scaling[i];
    }
    av1->film_grain.scaling_shift            = (uint8_t)(sfg->grain_scaling_minus_8 + 8u);
    av1->film_grain.ar_coeff_lag             = sfg->ar_coeff_lag;
    memcpy(av1->film_grain.ar_coeffs_y, sfg->ar_coeffs_y, sizeof(av1->film_grain.ar_coeffs_y));
    memcpy(av1->film_grain.ar_coeffs_cb, sfg->ar_coeffs_cb, sizeof(av1->film_grain.ar_coeffs_cb));
    memcpy(av1->film_grain.ar_coeffs_cr, sfg->ar_coeffs_cr, sizeof(av1->film_grain.ar_coeffs_cr));
    av1->film_grain.ar_coeff_shift           = (uint8_t)(sfg->ar_coeff_shift_minus_6 + 6u);
    av1->film_grain.grain_scale_shift        = sfg->grain_scale_shift;
    av1->film_grain.cb_mult                  = sfg->cb_mult;
    av1->film_grain.cb_luma_mult             = sfg->cb_luma_mult;
    av1->film_grain.cb_offset                = sfg->cb_offset;
    av1->film_grain.cr_mult                  = sfg->cr_mult;
    av1->film_grain.cr_luma_mult             = sfg->cr_luma_mult;
    av1->film_grain.cr_offset                = sfg->cr_offset;
    av1->film_grain.overlap_flag             = sfg->overlap_flag ? 1u : 0u;
    av1->film_grain.clip_to_restricted_range = sfg->clip_to_restricted_range ? 1u : 0u;
    av1->film_grain.chroma_scaling_from_luma = sfg->chroma_scaling_from_luma ? 1u : 0u;

    /* Global motion */
    for (uint8_t i = 0u; i < GAPU_AV1_NUM_REF_FRAMES; ++i) {
        av1->global_motion[i].wmtype = frame->global_motion[i].gm_type;
        memcpy(av1->global_motion[i].wmmat, frame->global_motion[i].gm_params,
               sizeof(av1->global_motion[i].wmmat));
    }

    av1->uncompressed_header_size = frame->header_bytes_consumed;
    uint32_t tcnt                 = frame->tile_count < GAPU_AV1_MAX_TILES
                                        ? frame->tile_count
                                        : GAPU_AV1_MAX_TILES;
    av1->tile_count               = tcnt;
    for (uint32_t t = 0u; t < tcnt; ++t) {
        av1->tile_info[t].offset = frame->tiles[t].offset;
        av1->tile_info[t].size   = frame->tiles[t].size;
    }

    rvcn_dec_message_dynamic_dpb_t2_t *t2 =
        (rvcn_dec_message_dynamic_dpb_t2_t *)(void *)(out_buf + off_dpb);
    fill_dynamic_dpb_t2(t2, dpb, params);

    return total;
}

/* ===================== VP9 Decode Message Builder ===================== */

size_t gapu_vcn_build_vp9_decode_msg(uint8_t                        *out_buf,
                                     size_t                          out_cap,
                                     const gapu_vp9_frame_hdr_t     *frame,
                                     const gapu_vcn_dpb_t           *dpb,
                                     const gapu_vcn_decode_params_t *params) {
    if (out_buf == NULL || frame == NULL || params == NULL ||
        !frame->valid || !dma_addr_valid(params->output_dma_addr)) {
        return 0u;
    }

    size_t off_hdr = 0u;
    size_t off_dec = align_up_sz(sizeof(rvcn_dec_message_header_t), 16u);
    size_t off_vp9 = off_dec + align_up_sz(sizeof(rvcn_dec_message_decode_t), 16u);
    size_t off_dpb = off_vp9 + align_up_sz(sizeof(rvcn_dec_message_vp9_t), 16u);
    size_t total   = off_dpb + align_up_sz(sizeof(rvcn_dec_message_dynamic_dpb_t2_t), 16u);

    if (out_cap < total) {
        return 0u;
    }

    memset(out_buf, 0, total);

    rvcn_dec_message_header_t *hdr = (rvcn_dec_message_header_t *)(void *)(out_buf + off_hdr);
    hdr->header_size                   = (uint32_t)off_dec;
    hdr->total_size                    = (uint32_t)total;
    hdr->num_buffers                   = 3u;
    hdr->msg_type                      = RDECODE_MSG_DECODE;
    hdr->stream_handle                 = params->stream_handle;
    hdr->status_report_feedback_number = params->feedback_number;

    hdr->index[0].message_id = RDECODE_MESSAGE_DECODE;
    hdr->index[0].offset     = (uint32_t)off_dec;
    hdr->index[0].size       = (uint32_t)sizeof(rvcn_dec_message_decode_t);

    hdr->index[1].message_id = RDECODE_MESSAGE_VP9;
    hdr->index[1].offset     = (uint32_t)off_vp9;
    hdr->index[1].size       = (uint32_t)sizeof(rvcn_dec_message_vp9_t);

    hdr->index[2].message_id = RDECODE_MESSAGE_DYNAMIC_DPB_T2;
    hdr->index[2].offset     = (uint32_t)off_dpb;
    hdr->index[2].size       = (uint32_t)sizeof(rvcn_dec_message_dynamic_dpb_t2_t);

    rvcn_dec_message_decode_t *dec = (rvcn_dec_message_decode_t *)(void *)(out_buf + off_dec);
    fill_decode_common(dec, RDECODE_CODEC_VP9, params);

    rvcn_dec_message_vp9_t *vp9 = (rvcn_dec_message_vp9_t *)(void *)(out_buf + off_vp9);

    uint32_t flags = 0u;
    if (!frame->keyframe)                   flags |= (1u << 0); /* frame_type = inter */
    if (frame->show_frame)                  flags |= (1u << 1);
    if (frame->error_resilient_mode)        flags |= (1u << 2);
    if (frame->intra_only)                  flags |= (1u << 3);
    if (frame->allow_high_precision_mv)     flags |= (1u << 4);
    if (frame->refresh_frame_context)       flags |= (1u << 5);
    if (frame->frame_parallel_decoding_mode) flags |= (1u << 6);
    if (frame->segmentation_enabled)        flags |= (1u << 7);
    if (frame->segmentation_update_map)     flags |= (1u << 8);
    if (frame->segmentation_temporal_update) flags |= (1u << 9);
    if (frame->segmentation_abs_or_delta)   flags |= (1u << 10);
    if (frame->lossless)                    flags |= (1u << 11);
    if (frame->show_existing_frame)         flags |= (1u << 12);
    vp9->frame_header_flags = flags;

    vp9->frame_context_idx    = frame->frame_context_idx;
    vp9->reset_frame_context  = frame->reset_frame_context;
    vp9->curr_pic_idx         = params->curr_pic_idx;
    vp9->interp_filter        = frame->interpolation_filter;
    vp9->filter_level         = frame->loop_filter_level;
    vp9->sharpness_level      = frame->loop_filter_sharpness;

    /* Compute per-segment/ref/mode adjusted loop-filter table. */
    for (unsigned seg = 0u; seg < GAPU_VP9_MAX_SEGMENTS; ++seg) {
        int32_t base_lvl = (int32_t)frame->loop_filter_level;
        if (frame->segmentation_enabled && (frame->seg_feature_mask[seg] & 2u) != 0u) {
            base_lvl = frame->segmentation_abs_or_delta
                           ? (int32_t)frame->seg_feature_data[seg][1]
                           : (base_lvl + (int32_t)frame->seg_feature_data[seg][1]);
        }
        if (base_lvl < 0) base_lvl = 0;
        if (base_lvl > 63) base_lvl = 63;

        for (unsigned ref = 0u; ref < 4u; ++ref) {
            for (unsigned mode = 0u; mode < 2u; ++mode) {
                int32_t lvl = base_lvl;
                if (frame->loop_filter_delta_enabled && base_lvl > 0) {
                    int32_t shift = (base_lvl >= 32) ? 1 : 0;
                    lvl += frame->loop_filter_ref_deltas[ref] * (1 << shift);
                    if (ref > 0u) {
                        lvl += frame->loop_filter_mode_deltas[mode] * (1 << shift);
                    }
                }
                if (lvl < 0) lvl = 0;
                if (lvl > 63) lvl = 63;
                vp9->lf_adj_level[seg][ref][mode] = (uint8_t)lvl;
            }
        }
    }

    vp9->base_qindex    = frame->base_q_idx;
    vp9->y_dc_delta_q   = frame->delta_q_y_dc;
    vp9->uv_ac_delta_q  = frame->delta_q_uv_ac;
    vp9->uv_dc_delta_q  = frame->delta_q_uv_dc;
    vp9->log2_tile_cols = frame->log2_tile_cols;
    vp9->log2_tile_rows = frame->log2_tile_rows;
    vp9->chroma_format  = (frame->subsampling_x == 1u && frame->subsampling_y == 1u) ? 1u : 3u;

    for (uint8_t r = 0u; r < GAPU_VP9_NUM_REF_FRAMES; ++r) {
        vp9->ref_frame_map[r] = (dpb != NULL) ? dpb->ref_map[r] : GAPU_VCN_DPB_INVALID_IDX;
    }
    for (uint8_t i = 0u; i < GAPU_VP9_REFS_PER_FRAME; ++i) {
        uint8_t slot                = frame->ref_frame_idx[i] & 7u;
        vp9->frame_refs[i]          = vp9->ref_frame_map[slot];
        vp9->ref_frame_sign_bias[i] = frame->ref_frame_sign_bias[i];
    }
    vp9->frame_to_show = frame->frame_to_show_map_idx;

    uint8_t bd_m8                = (frame->bit_depth >= 8u) ? (uint8_t)(frame->bit_depth - 8u) : 0u;
    vp9->bit_depth_luma_minus8   = bd_m8;
    vp9->bit_depth_chroma_minus8 = bd_m8;
    vp9->p010_mode               = params->output_p010 ? 1u : 0u;
    vp9->msb_mode                = params->output_p010 ? 1u : 0u;
    vp9->luma_10to8              = (!params->output_p010 && frame->bit_depth > 8u) ? 1u : 0u;
    vp9->chroma_10to8            = vp9->luma_10to8;

    vp9->uncompressed_header_size = frame->uncompressed_header_bytes;
    vp9->compressed_header_size   = frame->compressed_header_bytes;
    memcpy(vp9->seg_feature_mask, frame->seg_feature_mask, sizeof(vp9->seg_feature_mask));
    memcpy(vp9->seg_feature_data, frame->seg_feature_data, sizeof(vp9->seg_feature_data));

    rvcn_dec_message_dynamic_dpb_t2_t *t2 =
        (rvcn_dec_message_dynamic_dpb_t2_t *)(void *)(out_buf + off_dpb);
    fill_dynamic_dpb_t2(t2, dpb, params);

    return total;
}

/* ===================== MMHUB VMID 0 AGP Translation ===================== */

bool gapu_vcn_agp_translate(const gapu_vcn_agp_aperture_t *agp,
                            uint64_t                       host_phys_addr,
                            uint64_t                       byte_size,
                            uint64_t                      *out_gpu_mc_addr) {
    if (out_gpu_mc_addr != NULL) {
        *out_gpu_mc_addr = 0u;
    }
    if (agp == NULL || out_gpu_mc_addr == NULL || byte_size == 0u) {
        return false;
    }

    /* Reject unmapped MMIO reads and non-24-bit aperture register values. */
    if (agp->agp_base == 0xFFFFFFFFu || agp->agp_bot == 0xFFFFFFFFu || agp->agp_top == 0xFFFFFFFFu) {
        return false;
    }
    if ((agp->agp_base & ~0x00FFFFFFu) != 0u ||
        (agp->agp_bot & ~0x00FFFFFFu) != 0u ||
        (agp->agp_top & ~0x00FFFFFFu) != 0u) {
        return false;
    }

    /* Aperture disabled when BOT > TOP (e.g., Apple default BOT=0xFFFFFF, TOP=0). */
    if (agp->agp_bot > agp->agp_top) {
        return false;
    }

    if (!host_dma_range_valid(host_phys_addr, byte_size)) {
        return false;
    }

    /* MMHUB AGP registers represent 16 MiB-granularity [47:24] addresses; TOP is inclusive. */
    uint64_t base_bytes   = ((uint64_t)agp->agp_base) << 24;
    uint64_t bot_bytes    = ((uint64_t)agp->agp_bot) << 24;
    uint64_t top_end_excl = (((uint64_t)agp->agp_top) + 1ULL) << 24;
    if (top_end_excl <= bot_bytes) {
        return false;
    }
    uint64_t aperture_size = top_end_excl - bot_bytes;

    if (host_phys_addr < base_bytes) {
        return false;
    }
    uint64_t offset = host_phys_addr - base_bytes;
    if (offset >= aperture_size || byte_size > (aperture_size - offset)) {
        return false;
    }

    uint64_t mc_addr = bot_bytes + offset;
    if (!gpu_mc_range_valid(mc_addr, byte_size)) {
        return false;
    }

    *out_gpu_mc_addr = mc_addr;
    return true;
}

/* ===================== VCN 3.1.x IB & RB Packet Emitters ===================== */

static bool emit_gpcom_addr_cmd(uint32_t *out,
                                size_t    max_dwords,
                                size_t   *io_pos,
                                uint64_t  mc_addr,
                                uint32_t  cmd_id) {
    if (!gpu_mc_addr_valid(mc_addr) || (*io_pos + 6u) > max_dwords) {
        return false;
    }
    size_t p = *io_pos;
    /* VCN 3.0 IB PACKET0 uses VCN-internal offsets (0x10/0x11/0x0f), NOT vcn_seg0_base. */
    out[p++] = GAPU_VCN3_PACKET0(GAPU_VCN3_INT_GPCOM_VCPU_DATA0, 0u);
    out[p++] = (uint32_t)(mc_addr & 0xFFFFFFFFULL);
    out[p++] = GAPU_VCN3_PACKET0(GAPU_VCN3_INT_GPCOM_VCPU_DATA1, 0u);
    out[p++] = (uint32_t)(mc_addr >> 32);
    out[p++] = GAPU_VCN3_PACKET0(GAPU_VCN3_INT_GPCOM_VCPU_CMD, 0u);
    out[p++] = (cmd_id << 1);
    *io_pos  = p;
    return true;
}

size_t gapu_vcn_build_decode_ib(uint32_t                  *out_dwords,
                                size_t                     max_dwords,
                                uint32_t                   vcn_seg0_base,
                                const gapu_vcn_ib_addrs_t *addrs) {
    if (out_dwords == NULL || addrs == NULL || !vcn_seg_base_valid(vcn_seg0_base) ||
        (addrs->valid_mask & RDECODE_CMDBUF_FLAGS_MSG_BUFFER) == 0u) {
        return 0u;
    }

    size_t pos = 0u;

    if ((addrs->valid_mask & RDECODE_CMDBUF_FLAGS_SESSION_CONTEXT) != 0u) {
        if (!emit_gpcom_addr_cmd(out_dwords, max_dwords, &pos,
                                 addrs->session_context_addr, RDECODE_CMD_SESSION_CONTEXT_BUFFER)) {
            return 0u;
        }
    }
    if (!emit_gpcom_addr_cmd(out_dwords, max_dwords, &pos,
                             addrs->msg_buffer_addr, RDECODE_CMD_MSG_BUFFER)) {
        return 0u;
    }
    if ((addrs->valid_mask & RDECODE_CMDBUF_FLAGS_DPB_BUFFER) != 0u) {
        if (!emit_gpcom_addr_cmd(out_dwords, max_dwords, &pos,
                                 addrs->dpb_buffer_addr, RDECODE_CMD_DPB_BUFFER)) {
            return 0u;
        }
    }
    if ((addrs->valid_mask & RDECODE_CMDBUF_FLAGS_DECODING_TARGET) != 0u) {
        if (!emit_gpcom_addr_cmd(out_dwords, max_dwords, &pos,
                                 addrs->target_buffer_addr, RDECODE_CMD_DECODING_TARGET_BUFFER)) {
            return 0u;
        }
    }
    if ((addrs->valid_mask & RDECODE_CMDBUF_FLAGS_BITSTREAM_BUFFER) != 0u) {
        if (!emit_gpcom_addr_cmd(out_dwords, max_dwords, &pos,
                                 addrs->bitstream_buffer_addr, RDECODE_CMD_BITSTREAM_BUFFER)) {
            return 0u;
        }
    }
    if ((addrs->valid_mask & RDECODE_CMDBUF_FLAGS_PROB_TBL_BUFFER) != 0u) {
        if (!emit_gpcom_addr_cmd(out_dwords, max_dwords, &pos,
                                 addrs->prob_tbl_addr, RDECODE_CMD_PROB_TBL_BUFFER)) {
            return 0u;
        }
    }
    if ((addrs->valid_mask & RDECODE_CMDBUF_FLAGS_CONTEXT_BUFFER) != 0u) {
        if (!emit_gpcom_addr_cmd(out_dwords, max_dwords, &pos,
                                 addrs->context_buffer_addr, RDECODE_CMD_CONTEXT_BUFFER)) {
            return 0u;
        }
    }
    if ((addrs->valid_mask & RDECODE_CMDBUF_FLAGS_FEEDBACK_BUFFER) != 0u) {
        if (!emit_gpcom_addr_cmd(out_dwords, max_dwords, &pos,
                                 addrs->feedback_buffer_addr, RDECODE_CMD_FEEDBACK_BUFFER)) {
            return 0u;
        }
    }

    /* Trigger decode via internal mmUVD_ENGINE_CNTL (0x026D) = 1 (Mesa radv_video.c). */
    if (pos + 2u > max_dwords) {
        return 0u;
    }
    out_dwords[pos++] = GAPU_VCN3_PACKET0(GAPU_VCN3_INT_ENGINE_CNTL, 0u);
    out_dwords[pos++] = RDECODE_IB_PARAM_DECODE_BUFFER;

    /* Pad IB to 8-dword alignment using VCN 3.0 internal NO_OP pairs (amdgpu_vcn_dec_send_msg
     * and Apple 25G332 _queue_decode_3_0_build_command: PACKET0(0x29, 0), 0).
     */
    while ((pos & 7u) != 0u) {
        if (pos + 2u > max_dwords) {
            return 0u;
        }
        out_dwords[pos++] = GAPU_VCN3_PACKET0(GAPU_VCN3_INT_NO_OP, 0u);
        out_dwords[pos++] = 0u;
    }

    return pos;
}

size_t gapu_vcn_build_rb_submit(uint32_t *out_dwords,
                                size_t    max_dwords,
                                uint32_t  vcn_seg0_base,
                                uint64_t  ib_mc_addr,
                                uint32_t  ib_size_dwords,
                                uint64_t  fence_mc_addr,
                                uint32_t  fence_value) {
    if (out_dwords == NULL || !vcn_seg_base_valid(vcn_seg0_base) ||
        !gpu_mc_addr_valid(ib_mc_addr) || (ib_mc_addr & 3ULL) != 0u ||
        ib_size_dwords == 0u ||
        !gpu_mc_addr_valid(fence_mc_addr) || (fence_mc_addr & 3ULL) != 0u ||
        max_dwords < 24u) {
        return 0u;
    }

    size_t p = 0u;

    /* 1. MIT vcn_v2_0_dec_ring_insert_start (used by vcn_v3_0_dec_ring_vm_funcs) */
    out_dwords[p++] = GAPU_VCN3_PACKET0(GAPU_VCN3_INT_GPCOM_VCPU_DATA0, 0u);
    out_dwords[p++] = 0u;
    out_dwords[p++] = GAPU_VCN3_PACKET0(GAPU_VCN3_INT_GPCOM_VCPU_CMD, 0u);
    out_dwords[p++] = GAPU_VCN3_DEC_KMD_CMD | (GAPU_VCN3_DEC_CMD_PACKET_START << 1);

    /* 2. MIT vcn_v2_0_dec_ring_emit_ib (VCN 3.0 internal offsets, VMID 0) */
    out_dwords[p++] = GAPU_VCN3_PACKET0(GAPU_VCN3_INT_LMI_RBC_IB_VMID, 0u);
    out_dwords[p++] = 0u;
    out_dwords[p++] = GAPU_VCN3_PACKET0(GAPU_VCN3_INT_LMI_RBC_IB_64BIT_BAR_LO, 0u);
    out_dwords[p++] = (uint32_t)(ib_mc_addr & 0xFFFFFFFFULL);
    out_dwords[p++] = GAPU_VCN3_PACKET0(GAPU_VCN3_INT_LMI_RBC_IB_64BIT_BAR_HI, 0u);
    out_dwords[p++] = (uint32_t)(ib_mc_addr >> 32);
    out_dwords[p++] = GAPU_VCN3_PACKET0(GAPU_VCN3_INT_RBC_IB_SIZE, 0u);
    out_dwords[p++] = ib_size_dwords;

    /*
     * 3. MIT vcn_v2_0_dec_ring_emit_fence: write fence_value to private GPU-MC
     * fence_mc_addr via internal CONTEXT_ID + DATA0/1 + (VCN_DEC_KMD_CMD | FENCE<<1).
     * Leaves Apple's SCRATCH9 (0xC01D) completely untouched.
     */
    out_dwords[p++] = GAPU_VCN3_PACKET0(GAPU_VCN3_INT_CONTEXT_ID, 0u);
    out_dwords[p++] = fence_value;
    out_dwords[p++] = GAPU_VCN3_PACKET0(GAPU_VCN3_INT_GPCOM_VCPU_DATA0, 0u);
    out_dwords[p++] = (uint32_t)(fence_mc_addr & 0xFFFFFFFFULL);
    out_dwords[p++] = GAPU_VCN3_PACKET0(GAPU_VCN3_INT_GPCOM_VCPU_DATA1, 0u);
    out_dwords[p++] = (uint32_t)(fence_mc_addr >> 32);
    out_dwords[p++] = GAPU_VCN3_PACKET0(GAPU_VCN3_INT_GPCOM_VCPU_CMD, 0u);
    out_dwords[p++] = GAPU_VCN3_DEC_KMD_CMD | (GAPU_VCN3_DEC_CMD_FENCE << 1);

    /* 4. MIT vcn_v2_0_dec_ring_insert_end + 2-dword NO_OP pad (24 dwords, 8-dw aligned) */
    out_dwords[p++] = GAPU_VCN3_PACKET0(GAPU_VCN3_INT_GPCOM_VCPU_CMD, 0u);
    out_dwords[p++] = GAPU_VCN3_DEC_KMD_CMD | (GAPU_VCN3_DEC_CMD_PACKET_END << 1);
    out_dwords[p++] = GAPU_VCN3_PACKET0(GAPU_VCN3_INT_NO_OP, 0u);
    out_dwords[p++] = 0u;

    return p;
}

/* ===================== VCN 3.1.x Pure-C RBC Save / Switch / Restore ===================== */

static bool mmio_ops_valid(const gapu_vcn_mmio_ops_t *ops) {
    return ops != NULL && ops->read32 != NULL && ops->write32 != NULL;
}

static bool rbc_read(const gapu_vcn_mmio_ops_t *ops, uint32_t reg_dw, uint32_t *out_val) {
    if (!ops->read32(ops->ctx, reg_dw, out_val)) {
        return false;
    }
    return *out_val != 0xFFFFFFFFu;
}

bool gapu_vcn_rbc_plan_valid(const gapu_vcn_rbc_plan_t *plan, uint32_t *out_rb_bufsz) {
    if (plan == NULL || !vcn_seg_base_valid(plan->vcn_seg0_base)) {
        return false;
    }
    if (!gpu_mc_range_valid(plan->ring_mc_addr, plan->ring_size_bytes) ||
        (plan->ring_mc_addr & 0xFFULL) != 0u) {
        return false;
    }
    uint32_t sz = plan->ring_size_bytes;
    if (sz < 256u || sz > (1u << 20) || (sz & (sz - 1u)) != 0u) {
        return false;
    }
    uint32_t log2_sz = 0u;
    uint32_t tmp = sz;
    while (tmp > 1u) {
        tmp >>= 1;
        log2_sz++;
    }
    if (log2_sz > GAPU_VCN3_RBC_CNTL_BUFSZ_MASK) {
        return false;
    }
    if (out_rb_bufsz != NULL) {
        *out_rb_bufsz = log2_sz;
    }
    return true;
}

gapu_vcn_rbc_status_t gapu_vcn_rbc_check_vcpu_alive(const gapu_vcn_mmio_ops_t *ops,
                                                    uint32_t                   vcn_seg0_base,
                                                    uint32_t                  *out_status) {
    if (!mmio_ops_valid(ops) || !vcn_seg_base_valid(vcn_seg0_base)) {
        return GAPU_VCN_RBC_ERR_INVALID_ARG;
    }
    uint32_t st = 0u;
    if (!ops->read32(ops->ctx, vcn_seg0_base + GAPU_VCN3_MMUVD_STATUS, &st)) {
        return GAPU_VCN_RBC_ERR_MMIO;
    }
    if (out_status != NULL) {
        *out_status = st;
    }
    /* VCPU halted/unbooted or MMIO unpowered reads 0x0 or 0xFFFFFFFF. */
    if (st == 0u || st == 0xFFFFFFFFu ||
        (st & (GAPU_VCN3_UVD_STATUS_IDLE | GAPU_VCN3_UVD_STATUS_BUSY)) == 0u) {
        return GAPU_VCN_RBC_ERR_VCPU_HALTED;
    }
    return GAPU_VCN_RBC_OK;
}

gapu_vcn_rbc_status_t gapu_vcn_rbc_wait_idle(const gapu_vcn_mmio_ops_t *ops,
                                             uint32_t                   vcn_seg0_base,
                                             uint32_t                   timeout_ms) {
    if (!mmio_ops_valid(ops) || !vcn_seg_base_valid(vcn_seg0_base)) {
        return GAPU_VCN_RBC_ERR_INVALID_ARG;
    }
    if (timeout_ms > GAPU_VCN3_RBC_IDLE_TIMEOUT_MAX_MS) {
        timeout_ms = GAPU_VCN3_RBC_IDLE_TIMEOUT_MAX_MS;
    }
    const uint32_t max_polls = (timeout_ms == 0u) ? 1u : (timeout_ms * 4u + 1u);

    for (uint32_t i = 0u; i < max_polls; ++i) {
        uint32_t status = 0u, cntl = 0u, rptr = 0u, wptr = 0u;
        if (!rbc_read(ops, vcn_seg0_base + GAPU_VCN3_MMUVD_STATUS, &status) ||
            !rbc_read(ops, vcn_seg0_base + GAPU_VCN3_MMUVD_RBC_RB_CNTL, &cntl) ||
            !rbc_read(ops, vcn_seg0_base + GAPU_VCN3_MMUVD_RBC_RB_RPTR, &rptr) ||
            !rbc_read(ops, vcn_seg0_base + GAPU_VCN3_MMUVD_RBC_RB_WPTR, &wptr)) {
            return GAPU_VCN_RBC_ERR_MMIO;
        }
        if (status == 0u ||
            (status & (GAPU_VCN3_UVD_STATUS_IDLE | GAPU_VCN3_UVD_STATUS_BUSY)) == 0u) {
            return GAPU_VCN_RBC_ERR_VCPU_HALTED;
        }
        const bool ring_idle   = (rptr == wptr) || ((cntl & GAPU_VCN3_RBC_CNTL_NO_FETCH) != 0u);
        const bool engine_idle = (status & GAPU_VCN3_UVD_STATUS_BUSY) == 0u;
        if (ring_idle && engine_idle) {
            return GAPU_VCN_RBC_OK;
        }
        if (i + 1u < max_polls && ops->delay_us != NULL) {
            ops->delay_us(ops->ctx, 250u);
        }
    }
    return GAPU_VCN_RBC_ERR_BUSY;
}

gapu_vcn_rbc_status_t gapu_vcn_rbc_snapshot(const gapu_vcn_mmio_ops_t *ops,
                                            const gapu_vcn_rbc_plan_t *plan,
                                            gapu_vcn_rbc_snapshot_t   *out_snap) {
    if (!mmio_ops_valid(ops) || plan == NULL || out_snap == NULL ||
        !vcn_seg_base_valid(plan->vcn_seg0_base)) {
        return GAPU_VCN_RBC_ERR_INVALID_ARG;
    }
    memset(out_snap, 0, sizeof(*out_snap));
    const uint32_t b = plan->vcn_seg0_base;

    if (!rbc_read(ops, b + GAPU_VCN3_MMUVD_STATUS, &out_snap->uvd_status) ||
        !rbc_read(ops, b + GAPU_VCN3_MMUVD_RBC_RB_CNTL, &out_snap->rbc_rb_cntl) ||
        !rbc_read(ops, b + GAPU_VCN3_MMUVD_RBC_RB_RPTR, &out_snap->rbc_rb_rptr) ||
        !rbc_read(ops, b + GAPU_VCN3_MMUVD_RBC_RB_WPTR, &out_snap->rbc_rb_wptr) ||
        !rbc_read(ops, b + GAPU_VCN3_MMUVD_RBC_RB_RPTR_ADDR, &out_snap->rbc_rb_rptr_addr_lo) ||
        !rbc_read(ops, b + GAPU_VCN3_MMUVD_LMI_RBC_64BIT_BAR_LO, &out_snap->lmi_rbc_bar_lo) ||
        !rbc_read(ops, b + GAPU_VCN3_MMUVD_LMI_RBC_64BIT_BAR_HI, &out_snap->lmi_rbc_bar_hi) ||
        !rbc_read(ops, b + GAPU_VCN3_MMUVD_LMI_RBC_RB_VMID, &out_snap->lmi_rbc_rb_vmid)) {
        memset(out_snap, 0, sizeof(*out_snap));
        return GAPU_VCN_RBC_ERR_MMIO;
    }
    if (plan->rptr_addr_hi_off != 0u) {
        if (!rbc_read(ops, b + plan->rptr_addr_hi_off, &out_snap->rbc_rb_rptr_addr_hi)) {
            memset(out_snap, 0, sizeof(*out_snap));
            return GAPU_VCN_RBC_ERR_MMIO;
        }
    }

    out_snap->valid = true;
    return GAPU_VCN_RBC_OK;
}

gapu_vcn_rbc_status_t gapu_vcn_rbc_program_private(const gapu_vcn_mmio_ops_t     *ops,
                                                   const gapu_vcn_rbc_plan_t     *plan,
                                                   const gapu_vcn_rbc_snapshot_t *saved) {
    uint32_t rb_bufsz = 0u;
    if (!mmio_ops_valid(ops) || !gapu_vcn_rbc_plan_valid(plan, &rb_bufsz) ||
        saved == NULL || !saved->valid) {
        return GAPU_VCN_RBC_ERR_INVALID_ARG;
    }

    const uint32_t b = plan->vcn_seg0_base;

    /* 1. Halt RBC fetch and suppress shadow RPTR writeback before touching BAR/RPTR/WPTR. */
    const uint32_t halt_cntl = saved->rbc_rb_cntl |
                               GAPU_VCN3_RBC_CNTL_NO_FETCH |
                               GAPU_VCN3_RBC_CNTL_NO_UPDATE |
                               GAPU_VCN3_RBC_CNTL_RPTR_WR_EN;
    if (!ops->write32(ops->ctx, b + GAPU_VCN3_MMUVD_RBC_RB_CNTL, halt_cntl)) {
        return GAPU_VCN_RBC_ERR_MMIO;
    }

    /* 2. Program VMID 0 and private GPU-MC ring base address. */
    if (!ops->write32(ops->ctx, b + GAPU_VCN3_MMUVD_LMI_RBC_RB_VMID, 0u) ||
        !ops->write32(ops->ctx, b + GAPU_VCN3_MMUVD_LMI_RBC_64BIT_BAR_LO,
                      (uint32_t)(plan->ring_mc_addr & 0xFFFFFFFFULL)) ||
        !ops->write32(ops->ctx, b + GAPU_VCN3_MMUVD_LMI_RBC_64BIT_BAR_HI,
                      (uint32_t)(plan->ring_mc_addr >> 32))) {
        return GAPU_VCN_RBC_ERR_MMIO;
    }

    /* 3. Disable RPTR_ADDR shadow writeback address so Apple's RPTR page is never clobbered. */
    if (!ops->write32(ops->ctx, b + GAPU_VCN3_MMUVD_RBC_RB_RPTR_ADDR, 0u)) {
        return GAPU_VCN_RBC_ERR_MMIO;
    }
    if (plan->rptr_addr_hi_off != 0u) {
        if (!ops->write32(ops->ctx, b + plan->rptr_addr_hi_off, 0u)) {
            return GAPU_VCN_RBC_ERR_MMIO;
        }
    }

    /* 4. Configure ring size while halted, zero RPTR & WPTR, then clear RB_NO_FETCH. */
    const uint32_t priv_halted = (rb_bufsz & GAPU_VCN3_RBC_CNTL_BUFSZ_MASK) |
                                 (1u << GAPU_VCN3_RBC_CNTL_BLKSZ_SHIFT) |
                                 GAPU_VCN3_RBC_CNTL_NO_FETCH |
                                 GAPU_VCN3_RBC_CNTL_NO_UPDATE |
                                 GAPU_VCN3_RBC_CNTL_RPTR_WR_EN;
    const uint32_t priv_active = priv_halted & ~GAPU_VCN3_RBC_CNTL_NO_FETCH;

    if (!ops->write32(ops->ctx, b + GAPU_VCN3_MMUVD_RBC_RB_CNTL, priv_halted) ||
        !ops->write32(ops->ctx, b + GAPU_VCN3_MMUVD_RBC_RB_RPTR, 0u) ||
        !ops->write32(ops->ctx, b + GAPU_VCN3_MMUVD_RBC_RB_WPTR, 0u) ||
        !ops->write32(ops->ctx, b + GAPU_VCN3_MMUVD_RBC_RB_CNTL, priv_active)) {
        return GAPU_VCN_RBC_ERR_MMIO;
    }

    return GAPU_VCN_RBC_OK;
}

gapu_vcn_rbc_status_t gapu_vcn_rbc_restore(const gapu_vcn_mmio_ops_t     *ops,
                                           const gapu_vcn_rbc_plan_t     *plan,
                                           const gapu_vcn_rbc_snapshot_t *saved) {
    if (!mmio_ops_valid(ops) || plan == NULL || saved == NULL || !saved->valid ||
        !vcn_seg_base_valid(plan->vcn_seg0_base)) {
        return GAPU_VCN_RBC_ERR_INVALID_ARG;
    }

    const uint32_t b = plan->vcn_seg0_base;

    /* 1. Halt fetch & enable SW RPTR write while restoring Apple's saved RBC state. */
    const uint32_t halt_cntl = saved->rbc_rb_cntl |
                               GAPU_VCN3_RBC_CNTL_NO_FETCH |
                               GAPU_VCN3_RBC_CNTL_NO_UPDATE |
                               GAPU_VCN3_RBC_CNTL_RPTR_WR_EN;
    if (!ops->write32(ops->ctx, b + GAPU_VCN3_MMUVD_RBC_RB_CNTL, halt_cntl)) {
        return GAPU_VCN_RBC_ERR_MMIO;
    }

    /* 2. Restore VMID, 64-bit BAR, RPTR_ADDR, RPTR, WPTR, then RBC_RB_CNTL verbatim. */
    if (!ops->write32(ops->ctx, b + GAPU_VCN3_MMUVD_LMI_RBC_RB_VMID, saved->lmi_rbc_rb_vmid) ||
        !ops->write32(ops->ctx, b + GAPU_VCN3_MMUVD_LMI_RBC_64BIT_BAR_LO, saved->lmi_rbc_bar_lo) ||
        !ops->write32(ops->ctx, b + GAPU_VCN3_MMUVD_LMI_RBC_64BIT_BAR_HI, saved->lmi_rbc_bar_hi) ||
        !ops->write32(ops->ctx, b + GAPU_VCN3_MMUVD_RBC_RB_RPTR_ADDR, saved->rbc_rb_rptr_addr_lo)) {
        return GAPU_VCN_RBC_ERR_MMIO;
    }
    if (plan->rptr_addr_hi_off != 0u) {
        if (!ops->write32(ops->ctx, b + plan->rptr_addr_hi_off, saved->rbc_rb_rptr_addr_hi)) {
            return GAPU_VCN_RBC_ERR_MMIO;
        }
    }
    if (!ops->write32(ops->ctx, b + GAPU_VCN3_MMUVD_RBC_RB_RPTR, saved->rbc_rb_rptr) ||
        !ops->write32(ops->ctx, b + GAPU_VCN3_MMUVD_RBC_RB_WPTR, saved->rbc_rb_wptr) ||
        !ops->write32(ops->ctx, b + GAPU_VCN3_MMUVD_RBC_RB_CNTL, saved->rbc_rb_cntl)) {
        return GAPU_VCN_RBC_ERR_MMIO;
    }

    return GAPU_VCN_RBC_OK;
}

gapu_vcn_rbc_status_t gapu_vcn_rbc_begin_switch(const gapu_vcn_mmio_ops_t *ops,
                                                const gapu_vcn_rbc_plan_t *plan,
                                                gapu_vcn_rbc_snapshot_t   *out_snap) {
    if (!mmio_ops_valid(ops) || !gapu_vcn_rbc_plan_valid(plan, NULL) || out_snap == NULL) {
        return GAPU_VCN_RBC_ERR_INVALID_ARG;
    }

    gapu_vcn_rbc_status_t st = gapu_vcn_rbc_check_vcpu_alive(ops, plan->vcn_seg0_base, NULL);
    if (st != GAPU_VCN_RBC_OK) {
        return st;
    }

    st = gapu_vcn_rbc_wait_idle(ops, plan->vcn_seg0_base, plan->idle_timeout_ms);
    if (st != GAPU_VCN_RBC_OK) {
        return st;
    }

    st = gapu_vcn_rbc_snapshot(ops, plan, out_snap);
    if (st != GAPU_VCN_RBC_OK) {
        return st;
    }

    st = gapu_vcn_rbc_program_private(ops, plan, out_snap);
    if (st != GAPU_VCN_RBC_OK) {
        (void)gapu_vcn_rbc_restore(ops, plan, out_snap);
        out_snap->valid = false;
        return st;
    }

    return GAPU_VCN_RBC_OK;
}

gapu_vcn_rbc_status_t gapu_vcn_rbc_end_switch(const gapu_vcn_mmio_ops_t     *ops,
                                              const gapu_vcn_rbc_plan_t     *plan,
                                              const gapu_vcn_rbc_snapshot_t *saved) {
    return gapu_vcn_rbc_restore(ops, plan, saved);
}
