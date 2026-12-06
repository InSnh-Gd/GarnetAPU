/* SPDX-License-Identifier: MIT */
#ifndef GARNETAPU_ASIC_H
#define GARNETAPU_ASIC_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GAPU_PCI_VENDOR_AMD     0x1002u
#define GAPU_PCI_VENDOR_NVIDIA  0x10DEu
#define GAPU_PCI_CLASS_DISPLAY  0x03u

#define GAPU_PCI_DEV_RAPHAEL       0x164Eu
#define GAPU_PCI_DEV_GRANITE_RIDGE 0x13C0u
#define GAPU_PCI_DEV_MENDOCINO     0x1506u

#define GAPU_NAVI23_SPOOF_DEV_ID   0x73FFu
#define GAPU_NAVI23_SPOOF_REV_ID   0xC7u

typedef enum {
    GAPU_FAMILY_UNKNOWN = 0,
    GAPU_FAMILY_RAPHAEL,       /* GC 10.3.6: Raphael / Dragon Range (164E) */
    GAPU_FAMILY_GRANITE_RIDGE, /* GC 10.3.6: Granite Ridge / Fire Range (13C0) */
    GAPU_FAMILY_MENDOCINO,     /* GC 10.3.7: Mendocino 7020 mobile (1506) */
} gapu_family_t;

typedef struct {
    uint8_t major;
    uint8_t minor;
    uint8_t rev;
} gapu_ip_ver_t;

typedef struct {
    uint16_t      pci_device_id;
    gapu_family_t family;
    const char   *name;
    const char   *fw_profile;
    gapu_ip_ver_t gc;
    gapu_ip_ver_t psp;
    gapu_ip_ver_t smu;
    gapu_ip_ver_t sdma;
    gapu_ip_ver_t vcn;
    gapu_ip_ver_t dcn;
    uint8_t       vcn_smu_if;
    uint8_t       dma_mask_bits;
    uint32_t      gb_addr_config;
    uint32_t      gl2c_addr_match_mask;
    uint16_t      spoof_device_id;
    uint8_t       spoof_rev_id;
    bool          skip_gc1031_utcl2_bypass;
    bool          tmz_default_on;
} gapu_asic_profile_t;

/* Strict 610M PCI ownership matcher: requires AMD vendor, display class, and exact 610M device ID. */
const gapu_asic_profile_t *gapu_match_pci_device(uint16_t vendor_id,
                                                 uint16_t device_id,
                                                 uint32_t class_code);

/* Multi-GPU coexistence classifiers (never claim these devices). */
bool gapu_is_garnet_rdna4_pci(uint16_t vendor_id, uint16_t device_id);
bool gapu_is_nullmoth_nvidia_pci(uint16_t vendor_id, uint32_t class_code);
bool gapu_is_apple_navi2x_dgpu_pci(uint16_t vendor_id, uint16_t device_id);

#ifdef __cplusplus
}
#endif

#endif /* GARNETAPU_ASIC_H */
