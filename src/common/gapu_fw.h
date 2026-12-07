/* SPDX-License-Identifier: MIT */
#ifndef GARNETAPU_FW_H
#define GARNETAPU_FW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    GAPU_FW_OK = 0,
    GAPU_FW_ERR_INVALID_ARG,
    GAPU_FW_ERR_TRUNCATED,
    GAPU_FW_ERR_BAD_HEADER,
    GAPU_FW_ERR_UNSUPPORTED_VER,
    GAPU_FW_ERR_NOT_FOUND,
} gapu_fw_status_t;

typedef struct {
    size_t offset;
    size_t size;
} gapu_fw_slice_t;

typedef struct {
    uint32_t        size_bytes;
    uint32_t        header_size_bytes;
    uint16_t        header_ver_major;
    uint16_t        header_ver_minor;
    uint16_t        ip_ver_major;
    uint16_t        ip_ver_minor;
    uint32_t        ucode_version;
    uint32_t        crc32;
    gapu_fw_slice_t payload;
} gapu_fw_common_t;

typedef struct {
    gapu_fw_common_t common;
    uint32_t         feature_version;
    gapu_fw_slice_t  sr_list_cntl;
    gapu_fw_slice_t  sr_list_gpm;
    gapu_fw_slice_t  sr_list_srm;
    gapu_fw_slice_t  iram;
    gapu_fw_slice_t  dram;
} gapu_fw_rlc_t;

typedef struct {
    uint32_t        ta_type;
    uint32_t        ta_version;
    gapu_fw_slice_t slice;
} gapu_fw_ta_entry_t;

typedef struct {
    gapu_fw_common_t common;
    uint32_t         feature_version;
    gapu_fw_slice_t  code;
    gapu_fw_slice_t  jt;
} gapu_fw_gfx_t;

typedef struct {
    gapu_fw_common_t common;
    uint32_t         inst_const_bytes;
    uint32_t         bss_data_bytes;
} gapu_fw_dmcub_t;

/*
 * Parse and validate an AMD common_firmware_header (32 bytes) in place.
 * Ensures payload [offset, offset+size) lies strictly within [0, size_bytes] <= buf_len.
 */
gapu_fw_status_t gapu_fw_parse_common(const uint8_t    *buf,
                                      size_t            buf_len,
                                      gapu_fw_common_t *out);

/*
 * Parse rlc_firmware_header_v2_0 / v2_1 / v2_2 and validate all sub-slices
 * (primary RLC G ucode, optional v2.1 save/restore lists, optional v2.2 IRAM/DRAM).
 */
gapu_fw_status_t gapu_fw_parse_rlc_v2(const uint8_t *buf,
                                      size_t         buf_len,
                                      gapu_fw_rlc_t *out);

/*
 * Locate a TA sub-image inside a ta_firmware_header_v2_0 bundle by ta_type.
 * Pass entry_index != NULL to inspect the Nth entry when ta_type == 0xFFFFFFFFu.
 */
gapu_fw_status_t gapu_fw_find_ta_v2(const uint8_t      *buf,
                                    size_t              buf_len,
                                    uint32_t            ta_type,
                                    gapu_fw_ta_entry_t *out);

/* Count valid entries in a ta_firmware_header_v2_0 bundle (returns 0 on error). */
uint32_t gapu_fw_ta_v2_count(const uint8_t *buf, size_t buf_len);

/* Parse gfx_firmware_header_v1_0 and split signed code vs optional MEC jump table. */
gapu_fw_status_t gapu_fw_parse_gfx_v1(const uint8_t *buf,
                                      size_t         buf_len,
                                      gapu_fw_gfx_t *out);

/* Parse dmcub_firmware_header_v1_0 and validate inst_const_bytes within payload. */
gapu_fw_status_t gapu_fw_parse_dmcub(const uint8_t   *buf,
                                     size_t           buf_len,
                                     gapu_fw_dmcub_t *out);

#ifdef __cplusplus
}
#endif

#endif /* GARNETAPU_FW_H */
