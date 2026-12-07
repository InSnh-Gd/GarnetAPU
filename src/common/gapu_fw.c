/* SPDX-License-Identifier: MIT */
#include "gapu_fw.h"

#include <string.h>

#define FW_COMMON_HDR_SIZE    32u
#define FW_DMCUB_HDR_SIZE     40u
#define FW_GFX_V1_HDR_SIZE    44u
#define FW_TA_V2_HDR_MIN_SIZE 36u
#define FW_TA_V2_ENTRY_SIZE   16u
#define FW_TA_V2_MAX_ENTRIES  16u
#define FW_RLC_V2_0_HDR_SIZE  108u
#define FW_RLC_V2_1_HDR_SIZE  156u
#define FW_RLC_V2_2_HDR_SIZE  172u

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static bool slice_within(size_t offset, size_t size, size_t min_off, size_t limit) {
    if (size == 0u) {
        return true;
    }
    if (offset < min_off || offset > limit) {
        return false;
    }
    return size <= (limit - offset);
}

gapu_fw_status_t gapu_fw_parse_common(const uint8_t    *buf,
                                      size_t            buf_len,
                                      gapu_fw_common_t *out) {
    if (buf == NULL || out == NULL) {
        return GAPU_FW_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));

    if (buf_len < FW_COMMON_HDR_SIZE) {
        return GAPU_FW_ERR_TRUNCATED;
    }

    uint32_t size_bytes  = rd32(buf + 0u);
    uint32_t hdr_bytes   = rd32(buf + 4u);
    uint16_t ver_major   = rd16(buf + 8u);
    uint16_t ver_minor   = rd16(buf + 10u);
    uint16_t ip_major    = rd16(buf + 12u);
    uint16_t ip_minor    = rd16(buf + 14u);
    uint32_t ucode_ver   = rd32(buf + 16u);
    uint32_t ucode_size  = rd32(buf + 20u);
    uint32_t ucode_off   = rd32(buf + 24u);
    uint32_t crc32       = rd32(buf + 28u);

    if (size_bytes < FW_COMMON_HDR_SIZE || (size_t)size_bytes > buf_len) {
        return GAPU_FW_ERR_TRUNCATED;
    }
    if (hdr_bytes < FW_COMMON_HDR_SIZE || hdr_bytes > size_bytes) {
        return GAPU_FW_ERR_BAD_HEADER;
    }
    if (ucode_off < hdr_bytes) {
        return GAPU_FW_ERR_BAD_HEADER;
    }
    if ((size_t)ucode_off > (size_t)size_bytes ||
        (size_t)ucode_size > (size_t)size_bytes - (size_t)ucode_off) {
        return GAPU_FW_ERR_TRUNCATED;
    }

    out->size_bytes        = size_bytes;
    out->header_size_bytes = hdr_bytes;
    out->header_ver_major  = ver_major;
    out->header_ver_minor  = ver_minor;
    out->ip_ver_major      = ip_major;
    out->ip_ver_minor      = ip_minor;
    out->ucode_version     = ucode_ver;
    out->crc32             = crc32;
    out->payload.offset    = (size_t)ucode_off;
    out->payload.size      = (size_t)ucode_size;
    return GAPU_FW_OK;
}

gapu_fw_status_t gapu_fw_parse_rlc_v2(const uint8_t *buf,
                                      size_t         buf_len,
                                      gapu_fw_rlc_t *out) {
    if (buf == NULL || out == NULL) {
        return GAPU_FW_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));

    gapu_fw_status_t st = gapu_fw_parse_common(buf, buf_len, &out->common);
    if (st != GAPU_FW_OK) {
        return st;
    }
    if (out->common.header_ver_major != 2u) {
        return GAPU_FW_ERR_UNSUPPORTED_VER;
    }
    if (out->common.header_size_bytes < FW_RLC_V2_0_HDR_SIZE) {
        return GAPU_FW_ERR_BAD_HEADER;
    }

    size_t limit   = (size_t)out->common.size_bytes;
    size_t min_off = (size_t)out->common.header_size_bytes;
    out->feature_version = rd32(buf + 32u);

    if (out->common.header_ver_minor >= 1u) {
        if (out->common.header_size_bytes < FW_RLC_V2_1_HDR_SIZE) {
            return GAPU_FW_ERR_BAD_HEADER;
        }
        /* v2.1 appends cntl/gpm/srm (ver, feat, size, offset) tuples starting at byte 108. */
        size_t cntl_sz  = rd32(buf + 116u);
        size_t cntl_off = rd32(buf + 120u);
        size_t gpm_sz   = rd32(buf + 132u);
        size_t gpm_off  = rd32(buf + 136u);
        size_t srm_sz   = rd32(buf + 148u);
        size_t srm_off  = rd32(buf + 152u);

        if (!slice_within(cntl_off, cntl_sz, min_off, limit) ||
            !slice_within(gpm_off, gpm_sz, min_off, limit) ||
            !slice_within(srm_off, srm_sz, min_off, limit)) {
            return GAPU_FW_ERR_TRUNCATED;
        }
        out->sr_list_cntl.offset = cntl_off;
        out->sr_list_cntl.size   = cntl_sz;
        out->sr_list_gpm.offset  = gpm_off;
        out->sr_list_gpm.size    = gpm_sz;
        out->sr_list_srm.offset  = srm_off;
        out->sr_list_srm.size    = srm_sz;
    }

    if (out->common.header_ver_minor >= 2u) {
        if (out->common.header_size_bytes < FW_RLC_V2_2_HDR_SIZE) {
            return GAPU_FW_ERR_BAD_HEADER;
        }
        /* v2.2 appends (iram_size, iram_offset, dram_size, dram_offset) at byte 156. */
        size_t iram_sz  = rd32(buf + 156u);
        size_t iram_off = rd32(buf + 160u);
        size_t dram_sz  = rd32(buf + 164u);
        size_t dram_off = rd32(buf + 168u);

        if (!slice_within(iram_off, iram_sz, min_off, limit) ||
            !slice_within(dram_off, dram_sz, min_off, limit)) {
            return GAPU_FW_ERR_TRUNCATED;
        }
        out->iram.offset = iram_off;
        out->iram.size   = iram_sz;
        out->dram.offset = dram_off;
        out->dram.size   = dram_sz;
    }

    return GAPU_FW_OK;
}

uint32_t gapu_fw_ta_v2_count(const uint8_t *buf, size_t buf_len) {
    gapu_fw_common_t com;
    if (gapu_fw_parse_common(buf, buf_len, &com) != GAPU_FW_OK) {
        return 0u;
    }
    if (com.header_ver_major != 2u || com.header_size_bytes < FW_TA_V2_HDR_MIN_SIZE) {
        return 0u;
    }
    uint32_t count = rd32(buf + 32u);
    if (count == 0u || count > FW_TA_V2_MAX_ENTRIES) {
        return 0u;
    }
    size_t table_end = FW_TA_V2_HDR_MIN_SIZE + (size_t)count * FW_TA_V2_ENTRY_SIZE;
    if (table_end > com.payload.offset) {
        return 0u;
    }
    return count;
}

gapu_fw_status_t gapu_fw_find_ta_v2(const uint8_t      *buf,
                                    size_t              buf_len,
                                    uint32_t            ta_type,
                                    gapu_fw_ta_entry_t *out) {
    if (buf == NULL || out == NULL) {
        return GAPU_FW_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));

    gapu_fw_common_t com;
    gapu_fw_status_t st = gapu_fw_parse_common(buf, buf_len, &com);
    if (st != GAPU_FW_OK) {
        return st;
    }
    if (com.header_ver_major != 2u) {
        return GAPU_FW_ERR_UNSUPPORTED_VER;
    }
    uint32_t count = gapu_fw_ta_v2_count(buf, buf_len);
    if (count == 0u) {
        return GAPU_FW_ERR_BAD_HEADER;
    }

    for (uint32_t i = 0u; i < count; ++i) {
        const uint8_t *e = buf + FW_TA_V2_HDR_MIN_SIZE + (size_t)i * FW_TA_V2_ENTRY_SIZE;
        uint32_t type    = rd32(e + 0u);
        uint32_t ver     = rd32(e + 4u);
        uint32_t rel_off = rd32(e + 8u);
        uint32_t sz      = rd32(e + 12u);

        if ((size_t)rel_off > com.payload.size || (size_t)sz > com.payload.size - (size_t)rel_off) {
            return GAPU_FW_ERR_TRUNCATED;
        }
        if (type == ta_type) {
            out->ta_type      = type;
            out->ta_version   = ver;
            out->slice.offset = com.payload.offset + (size_t)rel_off;
            out->slice.size   = (size_t)sz;
            return GAPU_FW_OK;
        }
    }
    return GAPU_FW_ERR_NOT_FOUND;
}

gapu_fw_status_t gapu_fw_parse_gfx_v1(const uint8_t *buf,
                                      size_t         buf_len,
                                      gapu_fw_gfx_t *out) {
    if (buf == NULL || out == NULL) {
        return GAPU_FW_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));

    gapu_fw_status_t st = gapu_fw_parse_common(buf, buf_len, &out->common);
    if (st != GAPU_FW_OK) {
        return st;
    }
    if (out->common.header_ver_major != 1u) {
        return GAPU_FW_ERR_UNSUPPORTED_VER;
    }
    if (out->common.header_size_bytes < FW_GFX_V1_HDR_SIZE) {
        return GAPU_FW_ERR_BAD_HEADER;
    }

    uint32_t feat   = rd32(buf + 32u);
    uint32_t jt_off = rd32(buf + 36u); /* dwords from payload start */
    uint32_t jt_sz  = rd32(buf + 40u); /* dwords */

    if (jt_off > (uint32_t)(out->common.payload.size / 4u)) {
        return GAPU_FW_ERR_TRUNCATED;
    }
    size_t jt_off_bytes = (size_t)jt_off * 4u;
    if (jt_sz > (uint32_t)((out->common.payload.size - jt_off_bytes) / 4u)) {
        return GAPU_FW_ERR_TRUNCATED;
    }
    size_t jt_sz_bytes = (size_t)jt_sz * 4u;

    out->feature_version = feat;
    out->code.offset     = out->common.payload.offset;
    out->code.size       = (jt_off_bytes != 0u) ? jt_off_bytes : out->common.payload.size;
    if (jt_sz_bytes != 0u) {
        out->jt.offset = out->common.payload.offset + jt_off_bytes;
        out->jt.size   = jt_sz_bytes;
    }
    return GAPU_FW_OK;
}

gapu_fw_status_t gapu_fw_parse_dmcub(const uint8_t   *buf,
                                     size_t           buf_len,
                                     gapu_fw_dmcub_t *out) {
    if (buf == NULL || out == NULL) {
        return GAPU_FW_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));

    gapu_fw_status_t st = gapu_fw_parse_common(buf, buf_len, &out->common);
    if (st != GAPU_FW_OK) {
        return st;
    }
    if (out->common.header_ver_major != 1u) {
        return GAPU_FW_ERR_UNSUPPORTED_VER;
    }
    if (out->common.header_size_bytes < FW_DMCUB_HDR_SIZE) {
        return GAPU_FW_ERR_BAD_HEADER;
    }

    uint32_t inst_const = rd32(buf + 32u);
    uint32_t bss_data   = rd32(buf + 36u);
    if ((size_t)inst_const > out->common.payload.size) {
        return GAPU_FW_ERR_TRUNCATED;
    }

    out->inst_const_bytes = inst_const;
    out->bss_data_bytes   = bss_data;
    return GAPU_FW_OK;
}
