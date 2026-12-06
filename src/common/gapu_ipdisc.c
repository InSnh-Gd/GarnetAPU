/* SPDX-License-Identifier: MIT */
#include "gapu_ipdisc.h"

#include <string.h>

#define IPDS_SIG_BYTES       "IPDS"
#define IPDISC_MIN_BIN_SIZE  20u
#define IPDISC_MIN_IPDS_SIZE 80u
#define IPDISC_MAX_DIES      16u
#define IPDISC_MAX_IPS       256u

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint16_t sum16(const uint8_t *p, size_t len) {
    uint16_t acc = 0u;
    for (size_t i = 0u; i < len; ++i) {
        acc = (uint16_t)(acc + p[i]);
    }
    return acc;
}

static bool fits(size_t total, size_t off, size_t width) {
    return off <= total && (total - off) >= width;
}

gapu_ipdisc_status_t gapu_ipdisc_parse(const uint8_t      *buf,
                                       size_t              buf_len,
                                       gapu_ipdisc_view_t *out_view) {
    if (buf == NULL || out_view == NULL) {
        return GAPU_IPDISC_ERR_INVALID_ARG;
    }
    memset(out_view, 0, sizeof(*out_view));

    if (buf_len < IPDISC_MIN_BIN_SIZE) {
        return GAPU_IPDISC_ERR_TRUNCATED;
    }
    if (rd32(buf + 0u) != GAPU_IPDISC_BINARY_SIG) {
        return GAPU_IPDISC_ERR_BAD_SIG;
    }

    uint16_t ver_major = rd16(buf + 4u);
    if (ver_major != 1u && ver_major != 2u) {
        return GAPU_IPDISC_ERR_BAD_SIG;
    }

    uint16_t declared_csum = rd16(buf + 8u);
    uint16_t bin_size      = rd16(buf + 10u);
    if (bin_size < IPDISC_MIN_BIN_SIZE || (size_t)bin_size > buf_len) {
        return GAPU_IPDISC_ERR_TRUNCATED;
    }
    if (sum16(buf + 10u, (size_t)bin_size - 10u) != declared_csum) {
        return GAPU_IPDISC_ERR_BAD_CHECKSUM;
    }

    uint16_t dir_start  = 12u;
    uint16_t num_tables = 4u;
    if (ver_major == 2u) {
        dir_start  = 16u;
        num_tables = rd16(buf + 12u);
        if (num_tables == 0u || num_tables > (uint16_t)((bin_size - 16u) / 8u)) {
            return GAPU_IPDISC_ERR_TRUNCATED;
        }
    } else {
        uint16_t max_legacy = (uint16_t)((bin_size - 12u) / 8u);
        if (max_legacy == 0u) {
            return GAPU_IPDISC_ERR_TRUNCATED;
        }
        if (max_legacy < num_tables) {
            num_tables = max_legacy;
        }
    }

    uint16_t dir_end  = (uint16_t)(dir_start + num_tables * 8u);
    uint16_t ipds_off = rd16(buf + dir_start + 0u);
    uint16_t ipds_sum = rd16(buf + dir_start + 2u);
    uint16_t ipds_sz  = rd16(buf + dir_start + 4u);

    if (ipds_off < dir_end || ipds_sz < IPDISC_MIN_IPDS_SIZE ||
        !fits((size_t)bin_size, (size_t)ipds_off, (size_t)ipds_sz)) {
        return GAPU_IPDISC_ERR_TRUNCATED;
    }
    if (sum16(buf + ipds_off, (size_t)ipds_sz) != ipds_sum) {
        return GAPU_IPDISC_ERR_BAD_CHECKSUM;
    }

    const uint8_t *ipd = buf + ipds_off;
    if (memcmp(ipd, IPDS_SIG_BYTES, 4u) != 0) {
        return GAPU_IPDISC_ERR_BAD_SIG;
    }

    uint16_t ipds_ver   = rd16(ipd + 4u);
    uint16_t inner_size = rd16(ipd + 6u);
    uint16_t num_dies   = rd16(ipd + 12u);
    if (ipds_ver < 1u || ipds_ver > 4u || inner_size < IPDISC_MIN_IPDS_SIZE ||
        inner_size > ipds_sz || num_dies < 1u || num_dies > IPDISC_MAX_DIES) {
        return GAPU_IPDISC_ERR_TRUNCATED;
    }

    uint16_t die0_off   = 0u;
    unsigned die0_found = 0u;
    for (uint16_t i = 0u; i < num_dies; ++i) {
        size_t eoff = 14u + (size_t)i * 4u;
        if (!fits((size_t)inner_size, eoff, 4u)) {
            return GAPU_IPDISC_ERR_TRUNCATED;
        }
        uint16_t die_id = rd16(ipd + eoff);
        uint16_t d_off  = rd16(ipd + eoff + 2u);
        if (die_id == 0u) {
            die0_off = d_off;
            ++die0_found;
        }
    }
    if (die0_found != 1u) {
        return GAPU_IPDISC_ERR_NOT_FOUND;
    }

    size_t ipd_end = (size_t)ipds_off + (size_t)inner_size;
    if ((size_t)die0_off < (size_t)ipds_off + IPDISC_MIN_IPDS_SIZE ||
        !fits(ipd_end, (size_t)die0_off, 4u)) {
        return GAPU_IPDISC_ERR_TRUNCATED;
    }

    size_t die_limit = ipd_end;
    for (uint16_t i = 0u; i < num_dies; ++i) {
        size_t   eoff  = 14u + (size_t)i * 4u;
        uint16_t o_off = rd16(ipd + eoff + 2u);
        if (o_off > die0_off && (size_t)o_off < die_limit) {
            die_limit = (size_t)o_off;
        }
    }

    uint16_t hdr_die_id = rd16(buf + die0_off + 0u);
    uint16_t num_ips    = rd16(buf + die0_off + 2u);
    if (hdr_die_id != 0u || num_ips < 1u || num_ips > IPDISC_MAX_IPS) {
        return GAPU_IPDISC_ERR_TRUNCATED;
    }

    bool   wide_bases  = (ipds_ver == 4u) && ((ipd[78u] & 0x1u) != 0u);
    size_t base_stride = wide_bases ? 8u : 4u;

    /* Pre-validate every Die 0 IP record fits cleanly within die_limit. */
    size_t cursor = (size_t)die0_off + 4u;
    for (uint16_t i = 0u; i < num_ips; ++i) {
        if (!fits(die_limit, cursor, 8u)) {
            return GAPU_IPDISC_ERR_TRUNCATED;
        }
        size_t n_bases = buf[cursor + 3u];
        cursor += 8u;
        if (!fits(die_limit, cursor, n_bases * base_stride)) {
            return GAPU_IPDISC_ERR_TRUNCATED;
        }
        cursor += n_bases * base_stride;
    }

    out_view->binary_ver_major    = ver_major;
    out_view->binary_size         = bin_size;
    out_view->ipds_ver            = ipds_ver;
    out_view->num_dies            = num_dies;
    out_view->die0_ip_count       = num_ips;
    out_view->wide_bases          = wide_bases;
    out_view->die0_records_offset = (size_t)die0_off + 4u;
    out_view->die0_records_limit  = die_limit;
    return GAPU_IPDISC_OK;
}

gapu_ipdisc_status_t gapu_ipdisc_find_ip(const uint8_t            *buf,
                                         size_t                    buf_len,
                                         const gapu_ipdisc_view_t *view,
                                         uint16_t                  hw_id,
                                         uint8_t                   instance,
                                         gapu_ip_entry_t          *out_entry) {
    if (buf == NULL || view == NULL || out_entry == NULL) {
        return GAPU_IPDISC_ERR_INVALID_ARG;
    }
    memset(out_entry, 0, sizeof(*out_entry));

    if (view->die0_records_limit > buf_len ||
        view->die0_records_offset > view->die0_records_limit) {
        return GAPU_IPDISC_ERR_TRUNCATED;
    }

    size_t base_stride = view->wide_bases ? 8u : 4u;
    size_t cursor      = view->die0_records_offset;

    for (uint16_t i = 0u; i < view->die0_ip_count; ++i) {
        if (!fits(view->die0_records_limit, cursor, 8u)) {
            return GAPU_IPDISC_ERR_TRUNCATED;
        }
        uint16_t rec_hwid  = rd16(buf + cursor + 0u);
        uint8_t  rec_inst  = buf[cursor + 2u];
        uint8_t  n_bases   = buf[cursor + 3u];
        uint8_t  rec_major = buf[cursor + 4u];
        uint8_t  rec_minor = buf[cursor + 5u];
        uint8_t  rec_rev   = buf[cursor + 6u];
        size_t   base_off  = cursor + 8u;
        size_t   payload   = (size_t)n_bases * base_stride;

        if (!fits(view->die0_records_limit, base_off, payload)) {
            return GAPU_IPDISC_ERR_TRUNCATED;
        }

        if (rec_hwid == hw_id && rec_inst == instance) {
            out_entry->hw_id     = rec_hwid;
            out_entry->instance  = rec_inst;
            out_entry->major     = rec_major;
            out_entry->minor     = rec_minor;
            out_entry->revision  = rec_rev;
            out_entry->num_bases = n_bases;
            uint8_t copy_n       = n_bases < GAPU_IPDISC_MAX_BASES ? n_bases : GAPU_IPDISC_MAX_BASES;
            for (uint8_t b = 0u; b < copy_n; ++b) {
                out_entry->bases[b] = rd32(buf + base_off + (size_t)b * base_stride);
            }
            return GAPU_IPDISC_OK;
        }

        cursor = base_off + payload;
    }

    return GAPU_IPDISC_ERR_NOT_FOUND;
}

bool gapu_ipdisc_reg_byte_offset(const uint8_t            *buf,
                                 size_t                    buf_len,
                                 const gapu_ipdisc_view_t *view,
                                 uint16_t                  hw_id,
                                 uint8_t                   instance,
                                 uint8_t                   segment,
                                 uint32_t                  reg_dword_offset,
                                 uint32_t                 *out_byte_offset) {
    if (out_byte_offset == NULL || segment >= GAPU_IPDISC_MAX_BASES) {
        return false;
    }
    gapu_ip_entry_t ip;
    if (gapu_ipdisc_find_ip(buf, buf_len, view, hw_id, instance, &ip) != GAPU_IPDISC_OK) {
        return false;
    }
    if (segment >= ip.num_bases) {
        return false;
    }
    uint64_t total_dwords = (uint64_t)ip.bases[segment] + (uint64_t)reg_dword_offset;
    if (total_dwords > (UINT32_MAX / 4u)) {
        return false;
    }
    *out_byte_offset = (uint32_t)(total_dwords * 4u);
    return true;
}
