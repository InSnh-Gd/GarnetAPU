/* SPDX-License-Identifier: MIT */
#include "gapu_atom.h"

#include <string.h>

#define ATOM_ROM_MIN_SIZE   512u
#define ATOM_ROM_MAX_SIZE   (256u * 1024u)
#define ATOM_PTR_OFFSET     0x48u
#define ATOM_CHECKSUM_OFF   0x21u
#define ATOM_HDR_MIN_SIZE   34u

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint8_t sum8(const uint8_t *p, size_t len) {
    uint8_t s = 0u;
    for (size_t i = 0u; i < len; ++i) {
        s = (uint8_t)(s + p[i]);
    }
    return s;
}

gapu_atom_status_t gapu_atom_inspect(const uint8_t    *rom,
                                     size_t            rom_len,
                                     gapu_atom_info_t *out_info) {
    if (rom == NULL || out_info == NULL) {
        return GAPU_ATOM_ERR_INVALID_ARG;
    }
    memset(out_info, 0, sizeof(*out_info));

    if (rom_len < ATOM_ROM_MIN_SIZE || rom_len > ATOM_ROM_MAX_SIZE) {
        return GAPU_ATOM_ERR_TRUNCATED;
    }
    if (rom[0] != 0x55u || rom[1] != 0xAAu) {
        return GAPU_ATOM_ERR_BAD_ROM;
    }

    uint16_t atom_off = rd16(rom + ATOM_PTR_OFFSET);
    if ((size_t)atom_off + ATOM_HDR_MIN_SIZE > rom_len) {
        return GAPU_ATOM_ERR_TRUNCATED;
    }
    if (memcmp(rom + atom_off + 4u, "ATOM", 4u) != 0) {
        return GAPU_ATOM_ERR_BAD_ROM;
    }

    uint16_t blocks = rom[2];
    size_t   check_len = blocks > 0u ? (size_t)blocks * 512u : rom_len;
    if (check_len > rom_len) {
        check_len = rom_len;
    }

    out_info->atom_header_off = atom_off;
    out_info->master_cmd_off  = rd16(rom + atom_off + 30u);
    out_info->master_data_off = rd16(rom + atom_off + 32u);
    out_info->rom_size_blocks = blocks;
    out_info->checksum_valid  = (sum8(rom, check_len) == 0u);
    return GAPU_ATOM_OK;
}

gapu_atom_status_t gapu_atom_augment_vbios(const uint8_t *src_rom,
                                           size_t         src_len,
                                           uint8_t       *out_buf,
                                           size_t         out_cap,
                                           size_t        *out_len) {
    if (src_rom == NULL || out_buf == NULL || out_len == NULL) {
        return GAPU_ATOM_ERR_INVALID_ARG;
    }
    *out_len = 0u;

    gapu_atom_info_t info;
    gapu_atom_status_t st = gapu_atom_inspect(src_rom, src_len, &info);
    if (st != GAPU_ATOM_OK) {
        return st;
    }

    /* Pad to 512-byte PCI Option ROM block boundary (max 128 KiB block byte = 255). */
    size_t aligned = (src_len + 511u) & ~(size_t)511u;
    if (aligned > ATOM_ROM_MAX_SIZE || aligned > out_cap) {
        return GAPU_ATOM_ERR_TRUNCATED;
    }

    memcpy(out_buf, src_rom, src_len);
    if (aligned > src_len) {
        memset(out_buf + src_len, 0, aligned - src_len);
    }

    size_t blocks = aligned / 512u;
    if (blocks <= 255u) {
        out_buf[2] = (uint8_t)blocks;
    }

    /* Recompute 8-bit Option ROM checksum at offset 0x21 so total sum == 0 mod 256. */
    out_buf[ATOM_CHECKSUM_OFF] = 0u;
    size_t check_len = (blocks <= 255u) ? (blocks * 512u) : aligned;
    out_buf[ATOM_CHECKSUM_OFF] = (uint8_t)(0u - sum8(out_buf, check_len));

    *out_len = aligned;
    return GAPU_ATOM_OK;
}
