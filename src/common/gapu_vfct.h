/* SPDX-License-Identifier: MIT */
#ifndef GARNETAPU_VFCT_H
#define GARNETAPU_VFCT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    GAPU_VFCT_OK = 0,
    GAPU_VFCT_ERR_INVALID_ARG,
    GAPU_VFCT_ERR_TRUNCATED,
    GAPU_VFCT_ERR_BAD_SIGNATURE,
    GAPU_VFCT_ERR_BAD_CHECKSUM,
    GAPU_VFCT_ERR_NO_MATCH,
    GAPU_VFCT_ERR_BAD_ROM,
} gapu_vfct_status_t;

typedef struct {
    size_t   rom_offset;
    size_t   rom_length;
    uint16_t vendor_id;
    uint16_t device_id;
    uint16_t pci_bus;
    uint8_t  pci_dev;
    uint8_t  pci_func;
} gapu_vfct_image_t;

/*
 * Parse an ACPI VFCT table buffer in place (zero allocation) and extract the
 * matching Option ROM / ATOM VBIOS slice for target_vendor:target_device.
 * Pass target_device == 0 to match any supported 610M device ID in VFCT.
 */
gapu_vfct_status_t gapu_vfct_extract_vbios(const uint8_t     *table,
                                           size_t             table_len,
                                           uint16_t           target_vendor,
                                           uint16_t           target_device,
                                           gapu_vfct_image_t *out_image);

#ifdef __cplusplus
}
#endif

#endif /* GARNETAPU_VFCT_H */
