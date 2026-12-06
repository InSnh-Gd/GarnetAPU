/* SPDX-License-Identifier: MIT */
#ifndef GARNETAPU_EDID_H
#define GARNETAPU_EDID_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GAPU_EDID_BLOCK_SIZE 128u

typedef struct {
    uint32_t id;
    uint32_t width;
    uint32_t height;
    uint32_t refresh_hz;
    bool     hidpi;
    uint32_t nominal_width;
    uint32_t nominal_height;
} gapu_vfb_mode_t;

/* Return Mode 2 virtual display timing ladder (1080p/1440p/4K HiDPI & LoDPI @ 60/120 Hz). */
const gapu_vfb_mode_t *gapu_vfb_get_modes(size_t *out_count);

/* Build a standards-compliant 128-byte VESA EDID 1.4 block for Mode 2 virtual display. */
void gapu_edid_build_vfb(uint8_t out_edid[GAPU_EDID_BLOCK_SIZE],
                         uint8_t head_index);

/* Validate an EDID 1.x 128-byte base block header magic and 8-bit checksum. */
bool gapu_edid_validate(const uint8_t *edid, size_t len);

/* Extract preferred DTD active resolution (width, height) from a valid 128-byte EDID. */
bool gapu_edid_preferred_size(const uint8_t *edid,
                              size_t         len,
                              uint32_t      *out_width,
                              uint32_t      *out_height);

#ifdef __cplusplus
}
#endif

#endif /* GARNETAPU_EDID_H */
