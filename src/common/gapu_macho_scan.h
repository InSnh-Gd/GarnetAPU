/* SPDX-License-Identifier: MIT */
#ifndef GARNETAPU_MACHO_SCAN_H
#define GARNETAPU_MACHO_SCAN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Portable pure-C 64-bit Mach-O __TEXT segment and dyld_all_image_infos
 * parser for dynamic UMD Backend 2 (gapuumd=vm).
 *
 * Host-safe (ISO C11) and macOS kernel-safe (-nostdinc -mkernel).
 */

#define GAPU_MH_MAGIC_64           0xFEEDFACFu
#define GAPU_CPU_TYPE_X86_64       0x01000007u
#define GAPU_LC_SEGMENT_64         0x19u

#define GAPU_MACHO_HEADER64_SIZE   32u
#define GAPU_SEG64_CMD_SIZE        72u
#define GAPU_MACHO_MAX_CMDS        1024u
#define GAPU_MACHO_MAX_CMDS_BYTES  (64u * 1024u)
#define GAPU_TEXT_MAX_SCAN_BYTES   (32u * 1024u * 1024u)

#define GAPU_DYLD_INFO_HEADER_MIN  16u
#define GAPU_DYLD_IMAGE_INFO_SIZE  24u
#define GAPU_DYLD_MAX_IMAGES       4096u

typedef enum {
    GAPU_UMD_IMAGE_NONE = 0,
    GAPU_UMD_IMAGE_GL   = 1, /* AMDRadeonX6000GLDriver */
    GAPU_UMD_IMAGE_MTL  = 2, /* AMDRadeonX6000MTLDriver */
    GAPU_UMD_IMAGE_VA2  = 3, /* AMDRadeonVADriver2 */
} gapu_umd_image_kind_t;

typedef struct {
    uint32_t cputype;
    uint32_t filetype;
    uint32_t ncmds;
    uint32_t sizeofcmds;
    uint64_t text_vmaddr;      /* Unslid __TEXT vmaddr from LC_SEGMENT_64 */
    uint64_t text_vmsize;      /* __TEXT vmsize in bytes */
    uint64_t text_fileoff;     /* __TEXT fileoff */
    uint64_t text_filesize;    /* __TEXT filesize */
    uint64_t load_addr;        /* Runtime Mach-O load address */
    uint64_t text_runtime_va;  /* Runtime __TEXT start address */
    uint64_t text_runtime_end; /* Runtime __TEXT exclusive end (overflow-checked) */
    int64_t  slide;            /* Runtime slide: (int64_t)(load_addr - text_vmaddr) */
} gapu_macho_text_bounds_t;

typedef struct {
    uint32_t version;
    uint32_t info_array_count; /* Clamped to <= GAPU_DYLD_MAX_IMAGES */
    uint64_t info_array_addr;
} gapu_dyld_infos_header_t;

typedef struct {
    uint64_t image_load_address;
    uint64_t image_file_path_addr;
    uint64_t image_file_mod_date;
} gapu_dyld_image_entry_t;

/*
 * Validate a 32-byte x86_64 mach_header_64 and compute the total byte length
 * required to read header + all load commands (bounded by GAPU_MACHO_MAX_CMDS_BYTES).
 */
bool gapu_macho64_parse_header(const uint8_t *hdr_bytes,
                               size_t         hdr_len,
                               uint32_t      *out_ncmds,
                               uint32_t      *out_sizeofcmds,
                               size_t        *out_total_header_bytes);

/*
 * Parse a 64-bit x86_64 Mach-O header + load commands buffer loaded at
 * runtime address load_addr and extract LC_SEGMENT_64("__TEXT") bounds.
 * Performs strict bounds, alignment, and integer-overflow checks.
 */
bool gapu_macho64_find_text_segment(const uint8_t            *buf,
                                    size_t                    buf_len,
                                    uint64_t                  load_addr,
                                    gapu_macho_text_bounds_t *out_bounds);

/*
 * Parse the 24-byte prefix of 64-bit struct dyld_all_image_infos.
 * Validates version >= 1, non-zero info_array_addr when count > 0, and
 * rejects absurd image counts above GAPU_DYLD_MAX_IMAGES.
 */
bool gapu_dyld_parse_all_image_infos(const uint8_t            *buf,
                                     size_t                    buf_len,
                                     gapu_dyld_infos_header_t *out_hdr);

/*
 * Parse one 24-byte 64-bit struct dyld_image_info entry at array index `index`.
 */
bool gapu_dyld_parse_image_entry(const uint8_t           *buf,
                                 size_t                   buf_len,
                                 size_t                   index,
                                 gapu_dyld_image_entry_t *out_entry);

/*
 * Match an image path (bounded by max_len bytes) against the AMD X6000 UMD
 * basename suffixes:
 *   - AMDRadeonX6000GLDriver
 *   - AMDRadeonX6000MTLDriver
 *   - AMDRadeonVADriver2
 * Requires an exact path-component boundary (full string or preceded by '/').
 */
gapu_umd_image_kind_t gapu_umd_match_image_path(const char *path, size_t max_len);

#ifdef __cplusplus
}
#endif

#endif /* GARNETAPU_MACHO_SCAN_H */
