/* SPDX-License-Identifier: MIT */
#include "gapu_pattern.h"

bool gapu_pattern_match(const uint8_t *buf,
                        size_t         buf_len,
                        const uint8_t *pattern,
                        const uint8_t *mask,
                        size_t         pat_len) {
    if (buf == NULL || pattern == NULL || pat_len == 0u || pat_len > buf_len) {
        return false;
    }
    for (size_t i = 0u; i < pat_len; ++i) {
        uint8_t m = mask != NULL ? mask[i] : 0xFFu;
        if ((buf[i] & m) != (pattern[i] & m)) {
            return false;
        }
    }
    return true;
}

bool gapu_pattern_find(const uint8_t *buf,
                       size_t         buf_len,
                       const uint8_t *pattern,
                       const uint8_t *mask,
                       size_t         pat_len,
                       size_t        *out_offset) {
    if (buf == NULL || pattern == NULL || pat_len == 0u || pat_len > buf_len) {
        return false;
    }
    size_t limit = buf_len - pat_len;
    for (size_t off = 0u; off <= limit; ++off) {
        if (gapu_pattern_match(buf + off, buf_len - off, pattern, mask, pat_len)) {
            if (out_offset != NULL) {
                *out_offset = off;
            }
            return true;
        }
    }
    return false;
}
