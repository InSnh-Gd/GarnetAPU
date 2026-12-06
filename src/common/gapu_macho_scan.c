/* SPDX-License-Identifier: MIT */
#include "gapu_macho_scan.h"

#include <string.h>

static uint32_t read_le32(const uint8_t *p) {
    return ((uint32_t)p[0]) |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t read_le64(const uint8_t *p) {
    return ((uint64_t)read_le32(p)) |
           ((uint64_t)read_le32(p + 4u) << 32);
}

static bool segname_is_text(const uint8_t *segname16) {
    static const char kText[6] = { '_', '_', 'T', 'E', 'X', 'T' };
    if (memcmp(segname16, kText, sizeof(kText)) != 0) {
        return false;
    }
    return segname16[6] == '\0';
}

static bool has_component_suffix(const char *path, size_t path_len,
                                 const char *suffix, size_t suffix_len) {
    if (path_len < suffix_len) {
        return false;
    }
    const size_t start = path_len - suffix_len;
    if (memcmp(path + start, suffix, suffix_len) != 0) {
        return false;
    }
    return start == 0u || path[start - 1u] == '/';
}

bool gapu_macho64_parse_header(const uint8_t *hdr_bytes,
                               size_t         hdr_len,
                               uint32_t      *out_ncmds,
                               uint32_t      *out_sizeofcmds,
                               size_t        *out_total_header_bytes) {
    if (hdr_bytes == NULL || hdr_len < GAPU_MACHO_HEADER64_SIZE) {
        return false;
    }

    const uint32_t magic      = read_le32(hdr_bytes + 0u);
    const uint32_t cputype    = read_le32(hdr_bytes + 4u);
    const uint32_t ncmds      = read_le32(hdr_bytes + 16u);
    const uint32_t sizeofcmds = read_le32(hdr_bytes + 20u);

    if (magic != GAPU_MH_MAGIC_64 || cputype != GAPU_CPU_TYPE_X86_64) {
        return false;
    }
    if (ncmds == 0u || ncmds > GAPU_MACHO_MAX_CMDS) {
        return false;
    }
    if (sizeofcmds < 8u || sizeofcmds > GAPU_MACHO_MAX_CMDS_BYTES) {
        return false;
    }

    if (out_ncmds != NULL) {
        *out_ncmds = ncmds;
    }
    if (out_sizeofcmds != NULL) {
        *out_sizeofcmds = sizeofcmds;
    }
    if (out_total_header_bytes != NULL) {
        *out_total_header_bytes = (size_t)GAPU_MACHO_HEADER64_SIZE + (size_t)sizeofcmds;
    }
    return true;
}

bool gapu_macho64_find_text_segment(const uint8_t            *buf,
                                    size_t                    buf_len,
                                    uint64_t                  load_addr,
                                    gapu_macho_text_bounds_t *out_bounds) {
    if (buf == NULL || out_bounds == NULL || load_addr == 0u) {
        return false;
    }
    memset(out_bounds, 0, sizeof(*out_bounds));

    uint32_t ncmds      = 0u;
    uint32_t sizeofcmds = 0u;
    size_t   total_hdr  = 0u;
    if (!gapu_macho64_parse_header(buf, buf_len, &ncmds, &sizeofcmds, &total_hdr)) {
        return false;
    }
    if (buf_len < total_hdr) {
        return false;
    }

    const uint32_t cputype  = read_le32(buf + 4u);
    const uint32_t filetype = read_le32(buf + 12u);

    size_t off = GAPU_MACHO_HEADER64_SIZE;
    for (uint32_t i = 0u; i < ncmds; ++i) {
        if (off > total_hdr || (total_hdr - off) < 8u) {
            return false;
        }
        const uint32_t cmd     = read_le32(buf + off + 0u);
        const uint32_t cmdsize = read_le32(buf + off + 4u);

        if (cmdsize < 8u || (cmdsize & 3u) != 0u || (size_t)cmdsize > (total_hdr - off)) {
            return false;
        }

        if (cmd == GAPU_LC_SEGMENT_64) {
            if (cmdsize < GAPU_SEG64_CMD_SIZE) {
                return false;
            }
            if (segname_is_text(buf + off + 8u)) {
                const uint64_t vmaddr   = read_le64(buf + off + 24u);
                const uint64_t vmsize   = read_le64(buf + off + 32u);
                const uint64_t fileoff  = read_le64(buf + off + 40u);
                const uint64_t filesize = read_le64(buf + off + 48u);

                if (vmsize == 0u || vmsize > GAPU_TEXT_MAX_SCAN_BYTES) {
                    return false;
                }
                if (vmsize > (UINT64_MAX - load_addr)) {
                    return false;
                }

                const uint64_t diff = load_addr - vmaddr;
                int64_t slide = 0;
                memcpy(&slide, &diff, sizeof(slide));

                out_bounds->cputype          = cputype;
                out_bounds->filetype         = filetype;
                out_bounds->ncmds            = ncmds;
                out_bounds->sizeofcmds       = sizeofcmds;
                out_bounds->text_vmaddr      = vmaddr;
                out_bounds->text_vmsize      = vmsize;
                out_bounds->text_fileoff     = fileoff;
                out_bounds->text_filesize    = filesize;
                out_bounds->load_addr        = load_addr;
                out_bounds->text_runtime_va  = load_addr;
                out_bounds->text_runtime_end = load_addr + vmsize;
                out_bounds->slide            = slide;
                return true;
            }
        }

        off += (size_t)cmdsize;
    }

    return false;
}

bool gapu_dyld_parse_all_image_infos(const uint8_t            *buf,
                                     size_t                    buf_len,
                                     gapu_dyld_infos_header_t *out_hdr) {
    if (buf == NULL || out_hdr == NULL || buf_len < GAPU_DYLD_INFO_HEADER_MIN) {
        return false;
    }
    memset(out_hdr, 0, sizeof(*out_hdr));

    const uint32_t version = read_le32(buf + 0u);
    const uint32_t count   = read_le32(buf + 4u);
    const uint64_t arr     = read_le64(buf + 8u);

    if (version == 0u || version > 64u) {
        return false;
    }
    if (count > GAPU_DYLD_MAX_IMAGES) {
        return false;
    }
    if (count > 0u && arr == 0u) {
        return false;
    }

    out_hdr->version          = version;
    out_hdr->info_array_count = count;
    out_hdr->info_array_addr  = arr;
    return true;
}

bool gapu_dyld_parse_image_entry(const uint8_t           *buf,
                                 size_t                   buf_len,
                                 size_t                   index,
                                 gapu_dyld_image_entry_t *out_entry) {
    if (buf == NULL || out_entry == NULL) {
        return false;
    }
    memset(out_entry, 0, sizeof(*out_entry));

    if (index > (SIZE_MAX / GAPU_DYLD_IMAGE_INFO_SIZE)) {
        return false;
    }
    const size_t off = index * GAPU_DYLD_IMAGE_INFO_SIZE;
    if (off > buf_len || (buf_len - off) < GAPU_DYLD_IMAGE_INFO_SIZE) {
        return false;
    }

    out_entry->image_load_address   = read_le64(buf + off + 0u);
    out_entry->image_file_path_addr = read_le64(buf + off + 8u);
    out_entry->image_file_mod_date  = read_le64(buf + off + 16u);
    return true;
}

gapu_umd_image_kind_t gapu_umd_match_image_path(const char *path, size_t max_len) {
    if (path == NULL || max_len == 0u) {
        return GAPU_UMD_IMAGE_NONE;
    }

    size_t len = 0u;
    while (len < max_len && path[len] != '\0') {
        ++len;
    }
    if (len == 0u) {
        return GAPU_UMD_IMAGE_NONE;
    }

    static const char kSuffixGl[]  = "AMDRadeonX6000GLDriver";
    static const char kSuffixMtl[] = "AMDRadeonX6000MTLDriver";
    static const char kSuffixVa2[] = "AMDRadeonVADriver2";

    if (has_component_suffix(path, len, kSuffixGl, sizeof(kSuffixGl) - 1u)) {
        return GAPU_UMD_IMAGE_GL;
    }
    if (has_component_suffix(path, len, kSuffixMtl, sizeof(kSuffixMtl) - 1u)) {
        return GAPU_UMD_IMAGE_MTL;
    }
    if (has_component_suffix(path, len, kSuffixVa2, sizeof(kSuffixVa2) - 1u)) {
        return GAPU_UMD_IMAGE_VA2;
    }
    return GAPU_UMD_IMAGE_NONE;
}
