/* SPDX-License-Identifier: MIT */
#ifndef GARNETAPU_VCN_UAPI_H
#define GARNETAPU_VCN_UAPI_H

/*
 * Shared versioned IOKit IOUserClient UAPI contract between:
 *   - Kernel:    AMDGarnetAPUVcnUserClient (src/plugin/vcn/vcn_userclient.{hpp,cpp})
 *   - Userspace: GarnetAPUVideoDecoder.appex (src/mediaext/GarnetAPUVideoDecoder/)
 *   - Host tests: pure-C11 unit/fuzz tests
 *
 * All structures are fixed-size, naturally aligned, little-endian, and contain
 * explicit padding so 64-bit kernel and userspace ABI layouts match exactly.
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__cplusplus)
#define GAPU_VCN_STATIC_ASSERT(cond, msg) static_assert((cond), msg)
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define GAPU_VCN_STATIC_ASSERT(cond, msg) _Static_assert((cond), msg)
#else
#define GAPU_VCN_STATIC_ASSERT(cond, msg) typedef char gapu_vcn_sa_##__LINE__[(cond) ? 1 : -1]
#endif

/* Protocol version and IOServiceOpen connection type ('VCN1'). */
#define GAPU_VCN_UAPI_VERSION         1u
#define GAPU_VCN_USERCLIENT_TYPE      0x56434E31u
#define GAPU_VCN_USERCLIENT_CLASS     "AMDGarnetAPUVcnUserClient"
#define GAPU_VCN_PROVIDER_CLASS       "AMDGarnetAPUBootDisplayController"

/* Strict kernel resource and bounds limits. */
#define GAPU_VCN_MAX_SESSIONS         8u
#define GAPU_VCN_MAX_BUFFERS          32u
#define GAPU_VCN_MAX_DPB_SLOTS        8u
#define GAPU_VCN_DPB_SLOT_NONE        0xFFu
#define GAPU_VCN_MIN_WIDTH            16u
#define GAPU_VCN_MIN_HEIGHT           16u
#define GAPU_VCN_MAX_WIDTH            7680u
#define GAPU_VCN_MAX_HEIGHT           4320u
#define GAPU_VCN_MAX_BITSTREAM_BYTES  (32u * 1024u * 1024u)
#define GAPU_VCN_MAX_BUFFER_BYTES     (128u * 1024u * 1024u)
#define GAPU_VCN_MAX_WAIT_MS          5000u
#define GAPU_VCN_DMA_ADDR_BITS        44u
#define GAPU_VCN_DMA_ADDR_MASK        ((1ULL << GAPU_VCN_DMA_ADDR_BITS) - 1ULL)
#define GAPU_VCN_PITCH_ALIGN_BYTES    256u
#define GAPU_VCN_HEIGHT_ALIGN_PX      64u

/* Supported hardware decode codecs. */
typedef enum {
    GAPU_VCN_CODEC_NONE = 0u,
    GAPU_VCN_CODEC_AV1  = 1u,
    GAPU_VCN_CODEC_VP9  = 2u,
} gapu_vcn_codec_t;

/* Capability bitmask for gapu_vcn_caps_out_t.codec_mask. */
#define GAPU_VCN_CAP_CODEC_AV1        (1u << 0)
#define GAPU_VCN_CAP_CODEC_VP9        (1u << 1)

/* Capability flags for gapu_vcn_caps_out_t.flags. */
#define GAPU_VCN_CAP_FLAG_RING_READY      (1u << 0)
#define GAPU_VCN_CAP_FLAG_DYNAMIC_DPB_T2  (1u << 1)
#define GAPU_VCN_CAP_FLAG_10BIT_P010      (1u << 2)
#define GAPU_VCN_CAP_FLAG_FILM_GRAIN      (1u << 3)

/* Output pixel formats. */
typedef enum {
    GAPU_VCN_PIXFMT_NONE = 0u,
    GAPU_VCN_PIXFMT_NV12 = 1u, /* 8-bit 4:2:0 semi-planar */
    GAPU_VCN_PIXFMT_P010 = 2u, /* 10-bit 4:2:0 semi-planar (MSB-aligned) */
} gapu_vcn_pixfmt_t;

/* Registered buffer roles. */
typedef enum {
    GAPU_VCN_BUF_NONE      = 0u,
    GAPU_VCN_BUF_BITSTREAM = 1u,
    GAPU_VCN_BUF_DPB       = 2u,
    GAPU_VCN_BUF_OUTPUT    = 3u,
} gapu_vcn_buf_kind_t;

/* Buffer registration flags. */
#define GAPU_VCN_BUF_FLAG_IOSURFACE   (1u << 0)
#define GAPU_VCN_BUF_FLAG_READ_ONLY   (1u << 1)
#define GAPU_VCN_BUF_FLAG_WRITE_ONLY  (1u << 2)

/* Frame submission flags. */
#define GAPU_VCN_FRAME_FLAG_SHOW_FRAME          (1u << 0)
#define GAPU_VCN_FRAME_FLAG_SHOW_EXISTING       (1u << 1)
#define GAPU_VCN_FRAME_FLAG_FILM_GRAIN          (1u << 2)
#define GAPU_VCN_FRAME_FLAG_ERROR_RESILIENT     (1u << 3)
#define GAPU_VCN_FRAME_FLAG_INTRA_ONLY          (1u << 4)
#define GAPU_VCN_FRAME_FLAG_HAS_SEQ_HDR         (1u << 5)

/* External method selectors (must match AMDGarnetAPUVcnUserClient::sMethods). */
typedef enum {
    GAPU_VCN_SEL_GET_CAPS          = 0u,
    GAPU_VCN_SEL_CREATE_SESSION    = 1u,
    GAPU_VCN_SEL_DESTROY_SESSION   = 2u,
    GAPU_VCN_SEL_REGISTER_BUFFER   = 3u,
    GAPU_VCN_SEL_UNREGISTER_BUFFER = 4u,
    GAPU_VCN_SEL_SUBMIT_FRAME      = 5u,
    GAPU_VCN_SEL_WAIT_FENCE        = 6u,
    GAPU_VCN_SEL_COUNT             = 7u,
} gapu_vcn_selector_t;

/* Selector 0: GAPU_VCN_SEL_GET_CAPS (0 in, struct out) */
typedef struct {
    uint32_t uapi_version;
    uint32_t hw_ready;         /* 1 if VCN healthy, enabled, and ring ready; 0 otherwise */
    uint32_t codec_mask;       /* GAPU_VCN_CAP_CODEC_* */
    uint32_t vcn_ip_ver;       /* Packed (major<<16)|(minor<<8)|rev, e.g. 0x00030102 */
    uint32_t max_width;
    uint32_t max_height;
    uint32_t max_bit_depth;    /* 8 or 10 */
    uint32_t max_dpb_slots;    /* GAPU_VCN_MAX_DPB_SLOTS (8) */
    uint32_t dma_addr_bits;    /* GAPU_VCN_DMA_ADDR_BITS (44) */
    uint32_t flags;            /* GAPU_VCN_CAP_FLAG_* */
    uint32_t reserved[6];
} gapu_vcn_caps_out_t;
GAPU_VCN_STATIC_ASSERT(sizeof(gapu_vcn_caps_out_t) == 64u, "gapu_vcn_caps_out_t size mismatch");

/* Selector 1: GAPU_VCN_SEL_CREATE_SESSION */
typedef struct {
    uint32_t uapi_version;
    uint32_t codec;            /* gapu_vcn_codec_t */
    uint32_t width;
    uint32_t height;
    uint32_t bit_depth;        /* 8 or 10 */
    uint32_t pixfmt;           /* gapu_vcn_pixfmt_t */
    uint32_t flags;
    uint32_t reserved;
} gapu_vcn_create_session_in_t;
GAPU_VCN_STATIC_ASSERT(sizeof(gapu_vcn_create_session_in_t) == 32u,
                       "gapu_vcn_create_session_in_t size mismatch");

typedef struct {
    uint32_t session_id;
    uint32_t dpb_slot_count;
    uint32_t luma_pitch_align;
    uint32_t status;
} gapu_vcn_create_session_out_t;
GAPU_VCN_STATIC_ASSERT(sizeof(gapu_vcn_create_session_out_t) == 16u,
                       "gapu_vcn_create_session_out_t size mismatch");

/* Selector 2: GAPU_VCN_SEL_DESTROY_SESSION */
typedef struct {
    uint32_t session_id;
    uint32_t reserved;
} gapu_vcn_destroy_session_in_t;
GAPU_VCN_STATIC_ASSERT(sizeof(gapu_vcn_destroy_session_in_t) == 8u,
                       "gapu_vcn_destroy_session_in_t size mismatch");

/* Selector 3: GAPU_VCN_SEL_REGISTER_BUFFER */
typedef struct {
    uint32_t session_id;
    uint32_t kind;             /* gapu_vcn_buf_kind_t */
    uint32_t dpb_slot;         /* 0..7 for DPB, GAPU_VCN_DPB_SLOT_NONE otherwise */
    uint32_t flags;            /* GAPU_VCN_BUF_FLAG_* */
    uint64_t user_addr;        /* Caller-task virtual address (IOSurface or shared buffer) */
    uint64_t byte_size;        /* Total byte size to pin and DMA-map */
    uint32_t iosurface_id;     /* Optional IOSurfaceID for diagnostics */
    uint32_t stride_bytes;     /* Luma pitch in bytes (DPB/OUTPUT), 0 for bitstream */
    uint32_t chroma_offset;    /* Byte offset to UV plane (DPB/OUTPUT), 0 for bitstream */
    uint32_t reserved;
} gapu_vcn_register_buffer_in_t;
GAPU_VCN_STATIC_ASSERT(sizeof(gapu_vcn_register_buffer_in_t) == 48u,
                       "gapu_vcn_register_buffer_in_t size mismatch");

typedef struct {
    uint32_t buffer_handle;
    uint32_t mapped_segments;
    uint32_t dpb_slot;
    uint32_t status;
} gapu_vcn_register_buffer_out_t;
GAPU_VCN_STATIC_ASSERT(sizeof(gapu_vcn_register_buffer_out_t) == 16u,
                       "gapu_vcn_register_buffer_out_t size mismatch");

/* Selector 4: GAPU_VCN_SEL_UNREGISTER_BUFFER */
typedef struct {
    uint32_t session_id;
    uint32_t buffer_handle;
} gapu_vcn_unregister_buffer_in_t;
GAPU_VCN_STATIC_ASSERT(sizeof(gapu_vcn_unregister_buffer_in_t) == 8u,
                       "gapu_vcn_unregister_buffer_in_t size mismatch");

/* Selector 5: GAPU_VCN_SEL_SUBMIT_FRAME */
typedef struct {
    uint32_t session_id;
    uint32_t codec;            /* gapu_vcn_codec_t */
    uint32_t bitstream_handle;
    uint32_t bitstream_offset;
    uint32_t bitstream_size;
    uint32_t output_handle;
    uint32_t target_dpb_slot;  /* 0..7 or GAPU_VCN_DPB_SLOT_NONE */
    uint32_t frame_width;
    uint32_t frame_height;
    uint32_t output_stride;
    uint32_t output_chroma_offset;
    uint32_t frame_type;       /* 0=key, 1=inter, 2=intra_only, 3=switch */
    uint32_t bit_depth;        /* 8 or 10 */
    uint32_t refresh_frame_flags; /* 8-bit reference slot refresh bitmask */
    uint32_t flags;            /* GAPU_VCN_FRAME_FLAG_* */
    uint32_t show_existing_frame_idx;
    uint8_t  ref_frame_slots[GAPU_VCN_MAX_DPB_SLOTS]; /* DPB slot indices (0..7 or 0xFF) */
    uint32_t tile_cols;
    uint32_t tile_rows;
    uint32_t base_q_idx;
    uint32_t frame_number;
    uint32_t reserved[4];
} gapu_vcn_submit_frame_in_t;
GAPU_VCN_STATIC_ASSERT(sizeof(gapu_vcn_submit_frame_in_t) == 104u,
                       "gapu_vcn_submit_frame_in_t size mismatch");

typedef struct {
    uint64_t fence_value;
    uint32_t dpb_slot_used;
    uint32_t status;
} gapu_vcn_submit_frame_out_t;
GAPU_VCN_STATIC_ASSERT(sizeof(gapu_vcn_submit_frame_out_t) == 16u,
                       "gapu_vcn_submit_frame_out_t size mismatch");

/* Selector 6: GAPU_VCN_SEL_WAIT_FENCE */
typedef struct {
    uint32_t session_id;
    uint32_t timeout_ms;
    uint64_t fence_value;
} gapu_vcn_wait_fence_in_t;
GAPU_VCN_STATIC_ASSERT(sizeof(gapu_vcn_wait_fence_in_t) == 16u,
                       "gapu_vcn_wait_fence_in_t size mismatch");

typedef struct {
    uint64_t completed_fence;
    uint32_t completed;        /* 1 if fence reached, 0 if timed out */
    uint32_t status;
} gapu_vcn_wait_fence_out_t;
GAPU_VCN_STATIC_ASSERT(sizeof(gapu_vcn_wait_fence_out_t) == 16u,
                       "gapu_vcn_wait_fence_out_t size mismatch");

#ifdef __cplusplus
}
#endif

#endif /* GARNETAPU_VCN_UAPI_H */
