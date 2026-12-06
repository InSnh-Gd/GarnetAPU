/* SPDX-License-Identifier: MIT */
#include "gapu_asic.h"
#include "gapu_mode.h"
#include "gapu_vfct.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void wr16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void fix_acpi_checksum(uint8_t *buf, size_t len) {
    buf[9] = 0;
    uint8_t sum = 0;
    for (size_t i = 0; i < len; ++i) {
        sum = (uint8_t)(sum + buf[i]);
    }
    buf[9] = (uint8_t)(0u - sum);
}

static void test_asic_and_multigpu_isolation(void) {
    const uint32_t vga = 0x030000u;
    const gapu_asic_profile_t *rpl = gapu_match_pci_device(0x1002u, 0x164Eu, vga);
    const gapu_asic_profile_t *gnr = gapu_match_pci_device(0x1002u, 0x13C0u, vga);
    const gapu_asic_profile_t *mdn = gapu_match_pci_device(0x1002u, 0x1506u, vga);

    assert(rpl != NULL && rpl->family == GAPU_FAMILY_RAPHAEL);
    assert(rpl->gc.major == 10 && rpl->gc.minor == 3 && rpl->gc.rev == 6);
    assert(rpl->vcn.major == 3 && rpl->vcn.minor == 1 && rpl->vcn.rev == 2);
    assert(rpl->gb_addr_config == 0x42u && rpl->dma_mask_bits == 44);
    assert(rpl->skip_gc1031_utcl2_bypass);

    assert(gnr != NULL && gnr->family == GAPU_FAMILY_GRANITE_RIDGE);
    assert(mdn != NULL && mdn->family == GAPU_FAMILY_MENDOCINO);
    assert(mdn->vcn_smu_if == 1 && mdn->tmz_default_on);

    /* Never claim Garnet RDNA 4, NullMoth NVIDIA, native Navi 21/23, or non-display AMD functions. */
    assert(gapu_match_pci_device(0x1002u, 0x7590u, vga) == NULL);
    assert(gapu_match_pci_device(0x1002u, 0x7550u, vga) == NULL);
    assert(gapu_match_pci_device(0x10DEu, 0x2D04u, vga) == NULL);
    assert(gapu_match_pci_device(0x1002u, 0x73FFu, vga) == NULL);
    assert(gapu_match_pci_device(0x1002u, 0x164Eu, 0x040300u) == NULL); /* HDA audio func */

    assert(gapu_is_garnet_rdna4_pci(0x1002u, 0x7590u));
    assert(!gapu_is_garnet_rdna4_pci(0x1002u, 0x164Eu));
    assert(gapu_is_nullmoth_nvidia_pci(0x10DEu, vga));
    assert(!gapu_is_nullmoth_nvidia_pci(0x10DEu, 0x040300u));
    assert(gapu_is_apple_navi2x_dgpu_pci(0x1002u, 0x73BFu));
    assert(gapu_is_apple_navi2x_dgpu_pci(0x1002u, 0x73FFu));
    assert(!gapu_is_apple_navi2x_dgpu_pci(0x1002u, 0x164Eu));
}

static void test_mode_and_gva_arbitration(void) {
    gapu_boot_env_t env;
    memset(&env, 0, sizeof(env));
    env.vcn_healthy = true;

    /* Safety gates: Recovery, -gapuoff, watchdog disarm must force OFF. */
    env.recovery_or_installer = true;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_OFF);
    assert(gapu_resolve_gva(&env, GAPU_MODE_OFF) == GAPU_GVA_OFF);
    env.recovery_or_installer = false;

    env.boot_arg_off = true;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_OFF);
    env.boot_arg_off = false;

    env.watchdog_disarmed = true;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_OFF);
    env.watchdog_disarmed = false;

    /* D15: EFI-only Mode 1 (no AuxKC FB) always resolves Mode 1. */
    env.auxkc_fb_present = false;
    env.requested_mode = GAPU_REQ_MODE_VFB;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_HEADLESS);

    /* With AuxKC FB + active Garnet RX 9060 XT -> auto picks Mode 1 & defers GVA. */
    env.auxkc_fb_present = true;
    env.requested_mode = GAPU_REQ_MODE_AUTO;
    env.requested_gva = GAPU_REQ_GVA_AUTO;
    env.garnet_pci_present = true;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_HEADLESS);
    assert(gapu_resolve_gva(&env, GAPU_MODE_HEADLESS) == GAPU_GVA_OFF);

    /* gapugva=prefer enables 610M GVA even alongside Garnet. */
    env.requested_gva = GAPU_REQ_GVA_PREFER;
    assert(gapu_resolve_gva(&env, GAPU_MODE_HEADLESS) == GAPU_GVA_ACTIVE);

    /* D12/D16: -garnetoff switches auto straight to Mode 2 (vfb) and activates 610M GVA. */
    env.requested_gva = GAPU_REQ_GVA_AUTO;
    env.boot_arg_garnet_off = true;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_VFB);
    assert(gapu_resolve_gva(&env, GAPU_MODE_VFB) == GAPU_GVA_ACTIVE);

    /* Alongside NullMoth NVIDIA (no Garnet) -> auto picks Mode 1 + 610M GVA ACTIVE! */
    env.garnet_pci_present = false;
    env.boot_arg_garnet_off = false;
    env.nvidia_pci_present = true;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_HEADLESS);
    assert(gapu_resolve_gva(&env, GAPU_MODE_HEADLESS) == GAPU_GVA_ACTIVE);

    /* Phase 1B physical sink connected -> Mode 3 display; missing sink fails closed. */
    env.phase1b_display_enabled = true;
    env.physical_sink_present = true;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_DISPLAY);

    env.physical_sink_present = false;
    env.requested_mode = GAPU_REQ_MODE_DISPLAY;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_HEADLESS);

    /* Fail-closed GVA suppression on VCN fault or -gapunovcn. */
    env.vcn_healthy = false;
    env.requested_gva = GAPU_REQ_GVA_PREFER;
    assert(gapu_resolve_gva(&env, GAPU_MODE_HEADLESS) == GAPU_GVA_OFF);
}

static void test_vfct_parser(void) {
    /* Build a valid 2-entry VFCT table: first entry is another GPU, second is 610M 1002:164E. */
    uint8_t buf[2048];
    memset(buf, 0, sizeof(buf));

    const size_t img_start = 84u;
    const size_t rom1_len  = 512u;
    const size_t rom2_len  = 512u;
    const size_t total_len = img_start + 48u + rom1_len + 48u + rom2_len;

    memcpy(buf, "VFCT", 4u);
    wr32(buf + 4u, (uint32_t)total_len);
    wr32(buf + 80u, (uint32_t)img_start);

    /* Entry 0: unrelated GPU (1002:7590) */
    uint8_t *e0 = buf + img_start;
    wr16(e0 + 12u, 0x1002u);
    wr16(e0 + 14u, 0x7590u);
    wr32(e0 + 24u, (uint32_t)rom1_len);
    e0[28u] = 1u;

    /* Entry 1: Raphael 610M (1002:164E) with valid Option ROM + ATOM header */
    uint8_t *e1 = e0 + 48u + rom1_len;
    wr32(e1 + 0u, 0x75u); /* bus */
    wr32(e1 + 4u, 0x00u); /* dev */
    wr32(e1 + 8u, 0x00u); /* func */
    wr16(e1 + 12u, 0x1002u);
    wr16(e1 + 14u, 0x164Eu);
    wr32(e1 + 24u, (uint32_t)rom2_len);
    e1[28u] = 1u;

    uint8_t *rom2 = e1 + 48u;
    rom2[0] = 0x55u;
    rom2[1] = 0xAAu;
    wr16(rom2 + 0x48u, 0x0100u);
    memcpy(rom2 + 0x0100u + 4u, "ATOM", 4u);

    fix_acpi_checksum(buf, total_len);

    gapu_vfct_image_t img;
    assert(gapu_vfct_extract_vbios(buf, total_len, 0x1002u, 0x164Eu, &img) == GAPU_VFCT_OK);
    assert(img.rom_offset == (size_t)(rom2 - buf));
    assert(img.rom_length == rom2_len);
    assert(img.device_id == 0x164Eu && img.pci_bus == 0x75u);

    /* Wildcard target_device == 0 should match supported 610M and skip 7590. */
    assert(gapu_vfct_extract_vbios(buf, total_len, 0x1002u, 0u, &img) == GAPU_VFCT_OK);
    assert(img.device_id == 0x164Eu);

    /* Bad checksum rejected. */
    buf[10] ^= 0xFFu;
    assert(gapu_vfct_extract_vbios(buf, total_len, 0x1002u, 0x164Eu, &img) == GAPU_VFCT_ERR_BAD_CHECKSUM);
    buf[10] ^= 0xFFu;

    /* Bad ROM magic rejected. */
    rom2[0] = 0x00u;
    fix_acpi_checksum(buf, total_len);
    assert(gapu_vfct_extract_vbios(buf, total_len, 0x1002u, 0x164Eu, &img) == GAPU_VFCT_ERR_BAD_ROM);
    rom2[0] = 0x55u;
    fix_acpi_checksum(buf, total_len);

    /* Integer-overflow image length rejected without OOB read. */
    wr32(e1 + 24u, 0xFFFFFFFFu);
    fix_acpi_checksum(buf, total_len);
    assert(gapu_vfct_extract_vbios(buf, total_len, 0x1002u, 0x164Eu, &img) == GAPU_VFCT_ERR_TRUNCATED);

    /* Truncated buffer rejected. */
    assert(gapu_vfct_extract_vbios(buf, 40u, 0x1002u, 0x164Eu, &img) == GAPU_VFCT_ERR_TRUNCATED);
}

int main(void) {
    test_asic_and_multigpu_isolation();
    test_mode_and_gva_arbitration();
    test_vfct_parser();
    printf("PASS: GarnetAPU Phase 0 host common tests\n");
    return 0;
}
