/* SPDX-License-Identifier: MIT */
#ifndef GARNETAPU_IPDISC_H
#define GARNETAPU_IPDISC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* AMD IP Discovery hardware IP IDs (from MIT Linux discovery.h / soc15_hw_ip.h). */
#define GAPU_HWID_MP1    1u
#define GAPU_HWID_THM    3u
#define GAPU_HWID_SMUIO  4u
#define GAPU_HWID_GC     11u
#define GAPU_HWID_VCN    12u
#define GAPU_HWID_MMHUB  34u
#define GAPU_HWID_ATHUB  35u
#define GAPU_HWID_OSSSYS 40u
#define GAPU_HWID_HDP    41u
#define GAPU_HWID_SDMA0  42u
#define GAPU_HWID_NBIF   108u
#define GAPU_HWID_UMC    150u
#define GAPU_HWID_MP0    255u
#define GAPU_HWID_DMU    271u

#define GAPU_IPDISC_BINARY_SIG 0x28211407u
#define GAPU_IPDISC_MAX_BASES  8u

typedef enum {
    GAPU_IPDISC_OK = 0,
    GAPU_IPDISC_ERR_INVALID_ARG,
    GAPU_IPDISC_ERR_TRUNCATED,
    GAPU_IPDISC_ERR_BAD_SIG,
    GAPU_IPDISC_ERR_BAD_CHECKSUM,
    GAPU_IPDISC_ERR_NOT_FOUND,
} gapu_ipdisc_status_t;

typedef struct {
    uint16_t hw_id;
    uint8_t  instance;
    uint8_t  major;
    uint8_t  minor;
    uint8_t  revision;
    uint8_t  num_bases;
    uint32_t bases[GAPU_IPDISC_MAX_BASES];
} gapu_ip_entry_t;

typedef struct {
    uint16_t binary_ver_major;
    uint16_t binary_size;
    uint16_t ipds_ver;
    uint16_t num_dies;
    uint16_t die0_ip_count;
    bool     wide_bases;
    size_t   die0_records_offset;
    size_t   die0_records_limit;
} gapu_ipdisc_view_t;

/*
 * Validate an AMD IP Discovery TMR buffer (typically 10 KiB at vram_size - 64 KiB)
 * in place (zero allocation). Verifies binary header and IPDS table checksums.
 */
gapu_ipdisc_status_t gapu_ipdisc_parse(const uint8_t      *buf,
                                       size_t              buf_len,
                                       gapu_ipdisc_view_t *out_view);

/* Look up a specific (hw_id, instance) IP record in Die 0. */
gapu_ipdisc_status_t gapu_ipdisc_find_ip(const uint8_t            *buf,
                                         size_t                    buf_len,
                                         const gapu_ipdisc_view_t *view,
                                         uint16_t                  hw_id,
                                         uint8_t                   instance,
                                         gapu_ip_entry_t          *out_entry);

/* Compute MMIO byte offset from (hw_id, instance, segment) + dword register offset. */
bool gapu_ipdisc_reg_byte_offset(const uint8_t            *buf,
                                 size_t                    buf_len,
                                 const gapu_ipdisc_view_t *view,
                                 uint16_t                  hw_id,
                                 uint8_t                   instance,
                                 uint8_t                   segment,
                                 uint32_t                  reg_dword_offset,
                                 uint32_t                 *out_byte_offset);

#ifdef __cplusplus
}
#endif

#endif /* GARNETAPU_IPDISC_H */
