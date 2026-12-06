/* SPDX-License-Identifier: MIT */
#include "gapu_edid.h"

#include <string.h>

static const gapu_vfb_mode_t kVfbModes[] = {
    { 1u, 1920u, 1080u,  60u, false, 1920u, 1080u },
    { 2u, 1920u, 1080u, 120u, false, 1920u, 1080u },
    { 3u, 2560u, 1440u,  60u, false, 2560u, 1440u },
    { 4u, 2560u, 1440u, 120u, false, 2560u, 1440u },
    { 5u, 3840u, 2160u,  60u, true,  1920u, 1080u }, /* 1080p HiDPI (2x) */
    { 6u, 3840u, 2160u, 120u, true,  1920u, 1080u }, /* 1080p HiDPI 120Hz */
    { 7u, 3840u, 2160u,  60u, false, 3840u, 2160u }, /* 4K native */
};

const gapu_vfb_mode_t *gapu_vfb_get_modes(size_t *out_count) {
    if (out_count != NULL) {
        *out_count = sizeof(kVfbModes) / sizeof(kVfbModes[0]);
    }
    return kVfbModes;
}

static void write_dtd(uint8_t *d, uint32_t pclk_10khz,
                      uint32_t hact, uint32_t hblank,
                      uint32_t vact, uint32_t vblank,
                      uint32_t hso, uint32_t hspw,
                      uint32_t vso, uint32_t vspw,
                      uint32_t himg_mm, uint32_t vimg_mm) {
    d[0]  = (uint8_t)(pclk_10khz & 0xFFu);
    d[1]  = (uint8_t)((pclk_10khz >> 8) & 0xFFu);
    d[2]  = (uint8_t)(hact & 0xFFu);
    d[3]  = (uint8_t)(hblank & 0xFFu);
    d[4]  = (uint8_t)((((hact >> 8) & 0x0Fu) << 4) | ((hblank >> 8) & 0x0Fu));
    d[5]  = (uint8_t)(vact & 0xFFu);
    d[6]  = (uint8_t)(vblank & 0xFFu);
    d[7]  = (uint8_t)((((vact >> 8) & 0x0Fu) << 4) | ((vblank >> 8) & 0x0Fu));
    d[8]  = (uint8_t)(hso & 0xFFu);
    d[9]  = (uint8_t)(hspw & 0xFFu);
    d[10] = (uint8_t)(((vso & 0x0Fu) << 4) | (vspw & 0x0Fu));
    d[11] = (uint8_t)((((hso >> 8) & 0x03u) << 6) | (((hspw >> 8) & 0x03u) << 4) |
                      (((vso >> 4) & 0x03u) << 2) | ((vspw >> 4) & 0x03u));
    d[12] = (uint8_t)(himg_mm & 0xFFu);
    d[13] = (uint8_t)(vimg_mm & 0xFFu);
    d[14] = (uint8_t)((((himg_mm >> 8) & 0x0Fu) << 4) | ((vimg_mm >> 8) & 0x0Fu));
    d[15] = 0u;
    d[16] = 0u;
    d[17] = 0x1Eu; /* Digital separate sync, +H/+V */
}

void gapu_edid_build_vfb(uint8_t out_edid[GAPU_EDID_BLOCK_SIZE],
                         uint8_t head_index) {
    if (out_edid == NULL) {
        return;
    }
    memset(out_edid, 0, GAPU_EDID_BLOCK_SIZE);

    /* EDID 1.4 header magic */
    out_edid[0] = 0x00u;
    memset(out_edid + 1u, 0xFFu, 6u);
    out_edid[7] = 0x00u;

    /* Manufacturer ID "GAP" (5-bit ASCII: G=7, A=1, P=16), Product ID 0x0610 */
    uint16_t mfg = (uint16_t)((7u << 10) | (1u << 5) | 16u);
    out_edid[8]  = (uint8_t)((mfg >> 8) & 0xFFu);
    out_edid[9]  = (uint8_t)(mfg & 0xFFu);
    out_edid[10] = 0x10u;
    out_edid[11] = 0x06u;
    out_edid[12] = (uint8_t)(head_index + 1u); /* Serial */
    out_edid[16] = 1u;  /* Week 1 */
    out_edid[17] = 36u; /* Year 2026 (1990 + 36) */
    out_edid[18] = 1u;  /* EDID version 1 */
    out_edid[19] = 4u;  /* EDID revision 4 */

    /* Digital input, 8 bpc, DisplayPort interface, 60 cm x 34 cm (~27" 16:9) */
    out_edid[20] = 0xA5u;
    out_edid[21] = 60u;
    out_edid[22] = 34u;
    out_edid[23] = 120u; /* Gamma 2.2 */
    out_edid[24] = 0x06u; /* sRGB + preferred timing in DTD 1 */

    /* Standard sRGB chromaticity coordinates */
    out_edid[25] = 0xEEu; out_edid[26] = 0x91u;
    out_edid[27] = 0xA3u; out_edid[28] = 0x54u;
    out_edid[29] = 0x4Cu; out_edid[30] = 0x99u;
    out_edid[31] = 0x26u; out_edid[32] = 0x0Fu;
    out_edid[33] = 0x50u; out_edid[34] = 0x54u;

    /* Standard timings: 1920x1080@60, 2560x1440@60, rest unused (0x01, 0x01) */
    out_edid[38] = 0xD1u; out_edid[39] = 0xC0u; /* 1920x1080 @ 60Hz (16:9) */
    for (size_t i = 40u; i < 54u; ++i) {
        out_edid[i] = 0x01u;
    }

    /* DTD 1 (54..71): Preferred 3840x2160 @ 60Hz CVT-RB (533.25 MHz -> 53325 * 10kHz) */
    write_dtd(out_edid + 54u, 53325u, 3840u, 160u, 2160u, 62u, 48u, 32u, 3u, 5u, 600u, 340u);

    /* DTD 2 (72..89): 1920x1080 @ 60Hz (148.50 MHz -> 14850 * 10kHz) */
    write_dtd(out_edid + 72u, 14850u, 1920u, 280u, 1080u, 45u, 88u, 44u, 4u, 5u, 600u, 340u);

    /* Descriptor 3 (90..107): Monitor Name "GarnetAPU VFB" */
    out_edid[93] = 0xFCu;
    static const uint8_t kName[13] = {
        'G','a','r','n','e','t','A','P','U',' ','V','F','B'
    };
    memcpy(out_edid + 95u, kName, 13u);

    /* Descriptor 4 (108..125): Display Range Limits (48..120 Hz, 30..270 kHz, 600 MHz) */
    out_edid[111] = 0xFDu;
    out_edid[113] = 48u;
    out_edid[114] = 120u;
    out_edid[115] = 30u;
    out_edid[116] = 255u;
    out_edid[117] = 60u; /* 600 MHz max pixel clock */
    out_edid[118] = 0x00u;
    out_edid[119] = 0x0Au;
    memset(out_edid + 120u, 0x20u, 6u);

    /* Final 8-bit checksum byte */
    uint8_t sum = 0u;
    for (size_t i = 0u; i < 127u; ++i) {
        sum = (uint8_t)(sum + out_edid[i]);
    }
    out_edid[127] = (uint8_t)(0u - sum);
}

bool gapu_edid_validate(const uint8_t *edid, size_t len) {
    static const uint8_t kMagic[8] = { 0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x00u };
    if (edid == NULL || len < GAPU_EDID_BLOCK_SIZE) {
        return false;
    }
    if (memcmp(edid, kMagic, sizeof(kMagic)) != 0) {
        return false;
    }
    uint8_t sum = 0u;
    for (size_t i = 0u; i < GAPU_EDID_BLOCK_SIZE; ++i) {
        sum = (uint8_t)(sum + edid[i]);
    }
    return sum == 0u;
}

bool gapu_edid_preferred_size(const uint8_t *edid,
                              size_t         len,
                              uint32_t      *out_width,
                              uint32_t      *out_height) {
    if (!gapu_edid_validate(edid, len) || out_width == NULL || out_height == NULL) {
        return false;
    }
    const uint8_t *d = edid + 54u;
    if (d[0] == 0u && d[1] == 0u) {
        return false;
    }
    uint32_t w = (uint32_t)d[2] | ((uint32_t)(d[4] >> 4) << 8);
    uint32_t h = (uint32_t)d[5] | ((uint32_t)(d[7] >> 4) << 8);
    if (w == 0u || h == 0u) {
        return false;
    }
    *out_width  = w;
    *out_height = h;
    return true;
}
