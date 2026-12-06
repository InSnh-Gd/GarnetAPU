/* SPDX-License-Identifier: MIT */
#include "gapu_vfct.h"
#include "gapu_asic.h"

#include <string.h>

/* Public ACPI SDT + AMD UEFI_ACPI_VFCT wire layout (little-endian, MIT amdgpu_bios.c).
 *   0x00..0x23 (36B): ACPI SDT header (Signature="VFCT", Length at +0x04)
 *   0x24..0x33 (16B): TableUUID[16]
 *   0x34..0x37 ( 4B): VBIOSImageOffset (typically 0x4C = 76)
 *   0x38..0x3B ( 4B): Lib1ImageOffset
 *   0x3C..0x4B (16B): Reserved[4]
 */
#define VFCT_ACPI_HDR_SIZE      36u
#define VFCT_HEADER_MIN_SIZE    76u  /* 0x4C: 36-byte ACPI header + 40-byte VFCT body */
#define VFCT_OFF_LENGTH         4u
#define VFCT_OFF_IMAGE_OFFSET   52u  /* 0x34 */

/* VFCT_IMAGE_HEADER (28 bytes = 0x1C) immediately followed by VBIOSContent[ImageLength]. */
#define VFCT_IMG_HDR_SIZE       28u
#define VFCT_IMG_OFF_PCIBUS     0u
#define VFCT_IMG_OFF_PCIDEV     4u
#define VFCT_IMG_OFF_PCIFUNC    8u
#define VFCT_IMG_OFF_VENDOR     12u
#define VFCT_IMG_OFF_DEVICE     14u
#define VFCT_IMG_OFF_SSVID      16u
#define VFCT_IMG_OFF_SSID       18u
#define VFCT_IMG_OFF_REVISION   20u
#define VFCT_IMG_OFF_IMGLEN     24u

#define ATOM_ROM_MIN_SIZE       512u
#define ATOM_ROM_MAX_SIZE       (256u * 1024u)
#define ATOM_PTR_OFFSET         0x48u

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static bool valid_atom_rom(const uint8_t *rom, size_t len) {
    if (len < ATOM_ROM_MIN_SIZE || len > ATOM_ROM_MAX_SIZE) {
        return false;
    }
    if (rom[0] != 0x55u || rom[1] != 0xAAu) {
        return false;
    }
    uint16_t atom_off = rd16(rom + ATOM_PTR_OFFSET);
    if ((size_t)atom_off + 8u > len) {
        return false;
    }
    return memcmp(rom + atom_off + 4u, "ATOM", 4u) == 0;
}

gapu_vfct_status_t gapu_vfct_extract_vbios(const uint8_t     *table,
                                           size_t             table_len,
                                           uint16_t           target_vendor,
                                           uint16_t           target_device,
                                           gapu_vfct_image_t *out_image) {
    if (table == NULL || out_image == NULL) {
        return GAPU_VFCT_ERR_INVALID_ARG;
    }
    memset(out_image, 0, sizeof(*out_image));

    if (table_len < VFCT_HEADER_MIN_SIZE) {
        return GAPU_VFCT_ERR_TRUNCATED;
    }
    if (memcmp(table, "VFCT", 4u) != 0) {
        return GAPU_VFCT_ERR_BAD_SIGNATURE;
    }

    uint32_t acpi_len = rd32(table + VFCT_OFF_LENGTH);
    if (acpi_len < VFCT_HEADER_MIN_SIZE || (size_t)acpi_len > table_len) {
        return GAPU_VFCT_ERR_TRUNCATED;
    }

    uint8_t sum = 0;
    for (size_t i = 0; i < (size_t)acpi_len; ++i) {
        sum = (uint8_t)(sum + table[i]);
    }
    if (sum != 0u) {
        return GAPU_VFCT_ERR_BAD_CHECKSUM;
    }

    uint32_t img_off = rd32(table + VFCT_OFF_IMAGE_OFFSET);
    if (img_off < VFCT_HEADER_MIN_SIZE || (size_t)img_off >= (size_t)acpi_len) {
        return GAPU_VFCT_ERR_TRUNCATED;
    }

    size_t cursor = (size_t)img_off;
    bool   matched_any = false;
    size_t wildcard_hits = 0u;
    gapu_vfct_image_t wildcard_img;
    memset(&wildcard_img, 0, sizeof(wildcard_img));

    while (cursor < (size_t)acpi_len) {
        if ((size_t)acpi_len - cursor < VFCT_IMG_HDR_SIZE) {
            return matched_any ? GAPU_VFCT_ERR_BAD_ROM : GAPU_VFCT_ERR_TRUNCATED;
        }
        const uint8_t *hdr = table + cursor;
        uint32_t pci_bus   = rd32(hdr + VFCT_IMG_OFF_PCIBUS);
        uint32_t pci_dev   = rd32(hdr + VFCT_IMG_OFF_PCIDEV);
        uint32_t pci_func  = rd32(hdr + VFCT_IMG_OFF_PCIFUNC);
        uint16_t vendor    = rd16(hdr + VFCT_IMG_OFF_VENDOR);
        uint16_t device    = rd16(hdr + VFCT_IMG_OFF_DEVICE);
        uint32_t img_len   = rd32(hdr + VFCT_IMG_OFF_IMGLEN);

        /* Zero-length entry terminates VFCT GOP image list. */
        if (img_len == 0u) {
            break;
        }

        size_t payload_off = cursor + VFCT_IMG_HDR_SIZE;
        if ((size_t)img_len > (size_t)acpi_len - payload_off) {
            return GAPU_VFCT_ERR_TRUNCATED;
        }

        bool id_match = (vendor == target_vendor) &&
                        (target_device != 0u
                             ? (device == target_device)
                             : (gapu_match_pci_device(vendor, device,
                                                      GAPU_PCI_CLASS_DISPLAY << 16) != NULL));

        if (id_match) {
            matched_any = true;
            if (!valid_atom_rom(table + payload_off, (size_t)img_len)) {
                return GAPU_VFCT_ERR_BAD_ROM;
            }
            out_image->rom_offset = payload_off;
            out_image->rom_length = (size_t)img_len;
            out_image->vendor_id  = vendor;
            out_image->device_id  = device;
            out_image->pci_bus    = (uint16_t)pci_bus;
            out_image->pci_dev    = (uint8_t)pci_dev;
            out_image->pci_func   = (uint8_t)pci_func;
            return GAPU_VFCT_OK;
        }

        /* OEM BIOS fallback candidate: valid AMD ATOM ROM whose VFCT header left device wildcarded. */
        if (vendor == target_vendor && (device == 0u || device == 0xFFFFu) &&
            valid_atom_rom(table + payload_off, (size_t)img_len)) {
            wildcard_hits++;
            if (wildcard_hits == 1u) {
                wildcard_img.rom_offset = payload_off;
                wildcard_img.rom_length = (size_t)img_len;
                wildcard_img.vendor_id  = vendor;
                wildcard_img.device_id  = device;
                wildcard_img.pci_bus    = (uint16_t)pci_bus;
                wildcard_img.pci_dev    = (uint8_t)pci_dev;
                wildcard_img.pci_func   = (uint8_t)pci_func;
            }
        }

        cursor = payload_off + (size_t)img_len;
    }

    if (!matched_any && wildcard_hits == 1u) {
        *out_image = wildcard_img;
        return GAPU_VFCT_OK;
    }

    return matched_any ? GAPU_VFCT_ERR_BAD_ROM : GAPU_VFCT_ERR_NO_MATCH;
}
