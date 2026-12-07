/* SPDX-License-Identifier: MIT */
#include "gapu_asic.h"

#include <stddef.h>

static const gapu_asic_profile_t kGapuProfiles[] = {
    {
        .pci_device_id            = GAPU_PCI_DEV_RAPHAEL,
        .family                   = GAPU_FAMILY_RAPHAEL,
        .name                     = "AMD Radeon 610M (Raphael)",
        .fw_profile               = "gc_10_3_6",
        .gc                       = {10, 3, 6},
        .psp                      = {13, 0, 5},
        .smu                      = {13, 0, 5},
        .sdma                     = {5, 2, 6},
        .vcn                      = {3, 1, 2},
        .dcn                      = {3, 1, 5},
        .vcn_smu_if               = 2,
        .dma_mask_bits            = 44,
        .gb_addr_config           = 0x00000042u,
        .gl2c_addr_match_mask     = 0xFFFFFFF3u,
        .spoof_device_id          = GAPU_NAVI23_SPOOF_DEV_ID,
        .spoof_rev_id             = GAPU_NAVI23_SPOOF_REV_ID,
        .skip_gc1031_utcl2_bypass = true,
        .tmz_default_on           = false,
    },
    {
        .pci_device_id            = GAPU_PCI_DEV_GRANITE_RIDGE,
        .family                   = GAPU_FAMILY_GRANITE_RIDGE,
        .name                     = "AMD Radeon 610M (Granite Ridge)",
        .fw_profile               = "gc_10_3_6",
        .gc                       = {10, 3, 6},
        .psp                      = {13, 0, 5},
        .smu                      = {13, 0, 5},
        .sdma                     = {5, 2, 6},
        .vcn                      = {3, 1, 2},
        .dcn                      = {3, 1, 5},
        .vcn_smu_if               = 2,
        .dma_mask_bits            = 44,
        .gb_addr_config           = 0x00000042u,
        .gl2c_addr_match_mask     = 0xFFFFFFF3u,
        .spoof_device_id          = GAPU_NAVI23_SPOOF_DEV_ID,
        .spoof_rev_id             = GAPU_NAVI23_SPOOF_REV_ID,
        .skip_gc1031_utcl2_bypass = true,
        .tmz_default_on           = false,
    },
    {
        .pci_device_id            = GAPU_PCI_DEV_MENDOCINO,
        .family                   = GAPU_FAMILY_MENDOCINO,
        .name                     = "AMD Radeon 610M (Mendocino)",
        .fw_profile               = "gc_10_3_7",
        .gc                       = {10, 3, 7},
        .psp                      = {13, 0, 8},
        .smu                      = {13, 0, 8},
        .sdma                     = {5, 2, 7},
        .vcn                      = {3, 1, 1},
        .dcn                      = {3, 1, 6},
        .vcn_smu_if               = 1,
        .dma_mask_bits            = 44,
        .gb_addr_config           = 0x00000042u,
        .gl2c_addr_match_mask     = 0xFFFFFFF3u,
        .spoof_device_id          = GAPU_NAVI23_SPOOF_DEV_ID,
        .spoof_rev_id             = GAPU_NAVI23_SPOOF_REV_ID,
        .skip_gc1031_utcl2_bypass = false,
        .tmz_default_on           = true,
    },
};

const gapu_asic_profile_t *gapu_match_pci_device(uint16_t vendor_id,
                                                 uint16_t device_id,
                                                 uint32_t class_code) {
    if (vendor_id != GAPU_PCI_VENDOR_AMD) {
        return NULL;
    }
    if (((class_code >> 16) & 0xFFu) != GAPU_PCI_CLASS_DISPLAY) {
        return NULL;
    }
    for (size_t i = 0; i < sizeof(kGapuProfiles) / sizeof(kGapuProfiles[0]); ++i) {
        if (kGapuProfiles[i].pci_device_id == device_id) {
            return &kGapuProfiles[i];
        }
    }
    return NULL;
}

bool gapu_is_garnet_rdna4_pci(uint16_t vendor_id, uint16_t device_id) {
    if (vendor_id != GAPU_PCI_VENDOR_AMD) {
        return false;
    }
    /* Cover Navi 48 (0x7550..0x755F) and Navi 44 (0x7590..0x759F) RDNA 4 SKUs. */
    return (device_id >= 0x7550u && device_id <= 0x755Fu) ||
           (device_id >= 0x7590u && device_id <= 0x759Fu);
}

bool gapu_is_nullmoth_nvidia_pci(uint16_t vendor_id, uint32_t class_code) {
    return vendor_id == GAPU_PCI_VENDOR_NVIDIA &&
           (((class_code >> 16) & 0xFFu) == GAPU_PCI_CLASS_DISPLAY);
}

bool gapu_is_apple_navi2x_dgpu_pci(uint16_t vendor_id, uint16_t device_id) {
    if (vendor_id != GAPU_PCI_VENDOR_AMD) {
        return false;
    }
    /* Cover discrete Navi 10/12/14/21/22/23/24 and RDNA 3 dGPUs (0x7310..0x74FF) that may
     * bind Apple AMDRadeonX6000* natively or via spoof; disjoint from 610M and Garnet RDNA 4. */
    return device_id >= 0x7310u && device_id <= 0x74FFu;
}
