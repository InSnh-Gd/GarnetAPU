/* SPDX-License-Identifier: MIT */
#ifndef GARNETAPU_PATTERN_H
#define GARNETAPU_PATTERN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Verify that buf[0..pat_len) matches pattern[0..pat_len) under byte mask
 * (mask == NULL means exact match on every byte; mask[i] == 0 is wildcard).
 */
bool gapu_pattern_match(const uint8_t *buf,
                        size_t         buf_len,
                        const uint8_t *pattern,
                        const uint8_t *mask,
                        size_t         pat_len);

/*
 * Search buf[0..buf_len) for the first match of pattern/mask.
 * Returns true and stores byte offset in *out_offset when found.
 */
bool gapu_pattern_find(const uint8_t *buf,
                       size_t         buf_len,
                       const uint8_t *pattern,
                       const uint8_t *mask,
                       size_t         pat_len,
                       size_t        *out_offset);

#ifdef __cplusplus
}
#endif

#endif /* GARNETAPU_PATTERN_H */
