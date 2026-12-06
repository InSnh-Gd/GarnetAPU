/* SPDX-License-Identifier: MIT */
#ifndef GARNETAPU_ATOM_H
#define GARNETAPU_ATOM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    GAPU_ATOM_OK = 0,
    GAPU_ATOM_ERR_INVALID_ARG,
    GAPU_ATOM_ERR_BAD_ROM,
    GAPU_ATOM_ERR_TRUNCATED,
} gapu_atom_status_t;

typedef struct {
    uint16_t atom_header_off;
    uint16_t master_cmd_off;
    uint16_t master_data_off;
    uint16_t rom_size_blocks; /* in 512-byte PCI Option ROM blocks */
    bool     checksum_valid;
} gapu_atom_info_t;

/* Inspect an Option ROM / ATOM VBIOS image without modifying it. */
gapu_atom_status_t gapu_atom_inspect(const uint8_t    *rom,
                                     size_t            rom_len,
                                     gapu_atom_info_t *out_info);

/*
 * Copy and augment an APU VFCT ATOM VBIOS into out_buf (caller-owned, zero alloc):
 * - Validates Option ROM (0x55AA) and ATOM header
 * - Updates PCI Option ROM block count if padded/aligned to 512 bytes
 * - Recalculates standard 8-bit Option ROM checksum byte (offset 0x21)
 */
gapu_atom_status_t gapu_atom_augment_vbios(const uint8_t *src_rom,
                                           size_t         src_len,
                                           uint8_t       *out_buf,
                                           size_t         out_cap,
                                           size_t        *out_len);

#ifdef __cplusplus
}
#endif

#endif /* GARNETAPU_ATOM_H */
