/* SPDX-License-Identifier: MIT */
#include "gapu_abi_probe.h"
#include "gapu_asic.h"
#include "gapu_atom.h"
#include "gapu_codec_parse.h"
#include "gapu_contract.h"
#include "gapu_dcn.h"
#include "gapu_dcn_adv.h"
#include "gapu_edid.h"
#include "gapu_fw.h"
#include "gapu_ih52.h"
#include "gapu_ip_norm.h"
#include "gapu_ipdisc.h"
#include "gapu_macho_scan.h"
#include "gapu_mem_policy.h"
#include "gapu_mode.h"
#include "gapu_pattern.h"
#include "gapu_psp13.h"
#include "gapu_smu13.h"
#include "gapu_vcn_rdecode.h"
#include "gapu_vcn_uapi.h"
#include "gapu_vfct.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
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
    assert(gapu_is_garnet_rdna4_pci(0x1002u, 0x7591u));
    assert(gapu_is_garnet_rdna4_pci(0x1002u, 0x7552u));
    assert(!gapu_is_garnet_rdna4_pci(0x1002u, 0x164Eu));
    assert(gapu_is_nullmoth_nvidia_pci(0x10DEu, vga));
    assert(gapu_is_nullmoth_nvidia_pci(0x10DEu, 0x030200u)); /* 3D controller (laptop RTX dGPU) */
    assert(!gapu_is_nullmoth_nvidia_pci(0x10DEu, 0x040300u));
    /* All Apple AMDRadeonX6000 discrete Navi 10/12/14/21/22/23/24 GPUs must be recognized. */
    assert(gapu_is_apple_navi2x_dgpu_pci(0x1002u, 0x731Fu)); /* Navi 10 RX 5700 XT */
    assert(gapu_is_apple_navi2x_dgpu_pci(0x1002u, 0x7340u)); /* Navi 14 RX 5500 XT */
    assert(gapu_is_apple_navi2x_dgpu_pci(0x1002u, 0x7360u)); /* Navi 12 Pro 5600M */
    assert(gapu_is_apple_navi2x_dgpu_pci(0x1002u, 0x73BFu)); /* Navi 21 RX 6800/6900 */
    assert(gapu_is_apple_navi2x_dgpu_pci(0x1002u, 0x73FFu)); /* Navi 23 RX 6600 */
    assert(gapu_is_apple_navi2x_dgpu_pci(0x1002u, 0x743Fu)); /* Navi 24 RX 6500 XT */
    assert(gapu_is_apple_navi2x_dgpu_pci(0x1002u, 0x744Cu)); /* RDNA 3 RX 7900 */
    assert(gapu_is_apple_navi2x_dgpu_pci(0x1002u, 0x7480u)); /* RDNA 3 RX 7600 */
    assert(!gapu_is_apple_navi2x_dgpu_pci(0x1002u, 0x164Eu));
    assert(!gapu_is_apple_navi2x_dgpu_pci(0x1002u, 0x13C0u));
    assert(!gapu_is_apple_navi2x_dgpu_pci(0x1002u, 0x1506u));
    assert(!gapu_is_apple_navi2x_dgpu_pci(0x1002u, 0x7550u));
    assert(!gapu_is_apple_navi2x_dgpu_pci(0x1002u, 0x7590u));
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

    /* Without built-in BootKC FB (-gapunobootkcfb), stay strictly Mode 1. */
    env.bootkc_fb_present = false;
    env.requested_mode = GAPU_REQ_MODE_VFB;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_HEADLESS);
    env.requested_mode = GAPU_REQ_MODE_DISPLAY;
    env.phase1b_display_enabled = true;
    env.physical_sink_present = true;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_HEADLESS);

    /* With BootKC FB + active Garnet RX 9060 XT -> auto picks Mode 1 & defers GVA. */
    env.bootkc_fb_present = true;
    env.phase1b_display_enabled = false;
    env.physical_sink_present = false;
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

    /* S4 Mode 3 opt-in guardrail: auto stays on Mode 1/2 even when phase1b/sink flags set. */
    env.phase1b_display_enabled = true;
    env.physical_sink_present = true;
    env.requested_mode = GAPU_REQ_MODE_AUTO;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_HEADLESS);

    /* Explicit gapumode=display enters Mode 3 when physical sink is present; fails closed when absent. */
    env.requested_mode = GAPU_REQ_MODE_DISPLAY;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_DISPLAY);

    env.physical_sink_present = false;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_HEADLESS);
    env.nvidia_pci_present = false;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_VFB);

    /* Fail-closed GVA suppression on VCN fault or -gapunovcn. */
    env.vcn_healthy = false;
    env.requested_gva = GAPU_REQ_GVA_PREFER;
    assert(gapu_resolve_gva(&env, GAPU_MODE_HEADLESS) == GAPU_GVA_OFF);

    /* Full-SIP 100% BootKC runtime FB resolves Mode 2 (auto) & Mode 3 (explicit display) cleanly. */
    memset(&env, 0, sizeof(env));
    env.vcn_healthy = true;
    env.bootkc_fb_present = true;
    env.requested_mode = GAPU_REQ_MODE_AUTO;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_VFB);
    assert(!gapu_should_quiesce_gop(&env, GAPU_MODE_VFB));

    /* NullMoth v3.2 nmhybrid=1..4 (NMGopFB active): yield 610M completely (GAPU_MODE_OFF,
     * unspoofed PCI IDs, zero BAR0/GOP touch, GVA off) even if -gapunobootkcfb or display req. */
    env.nvidia_pci_present = true;
    env.nmhybrid_gopfb_active = true;
    env.phase1b_display_enabled = true;
    env.physical_sink_present = true;
    env.requested_mode = GAPU_REQ_MODE_DISPLAY;
    assert(gapu_should_yield_to_nullmoth_gopfb(&env));
    assert(gapu_resolve_mode(&env) == GAPU_MODE_OFF);
    assert(gapu_resolve_gva(&env, GAPU_MODE_OFF) == GAPU_GVA_OFF);
    assert(!gapu_should_quiesce_gop(&env, GAPU_MODE_OFF));
    env.bootkc_fb_present = false;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_OFF);
    env.bootkc_fb_present = true;

    /* Stale nmhybrid=1 with NO NVIDIA GPU present: never yield; normal Mode 2/3 works. */
    env.nvidia_pci_present = false;
    env.requested_mode = GAPU_REQ_MODE_AUTO;
    assert(!gapu_should_yield_to_nullmoth_gopfb(&env));
    assert(gapu_resolve_mode(&env) == GAPU_MODE_VFB);
    env.nvidia_pci_present = true;

    /* NullMoth disabled (-nvoff / nullmoth-remove / nullmoth-nv-starts>=2 / root latch):
     * reclaim 610M and fail over cleanly to Mode 3 (if requested) or Mode 2 vfb (auto). */
    env.boot_arg_nv_off = true;
    env.requested_mode = GAPU_REQ_MODE_DISPLAY;
    assert(!gapu_should_yield_to_nullmoth_gopfb(&env));
    assert(gapu_resolve_mode(&env) == GAPU_MODE_DISPLAY);
    assert(gapu_resolve_gva(&env, GAPU_MODE_DISPLAY) == GAPU_GVA_ACTIVE);
    env.requested_mode = GAPU_REQ_MODE_AUTO;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_VFB);
    env.phase1b_display_enabled = false;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_VFB);

    /* Desktop RTX + 610M (or nmhybrid=1 -nmgopfboff): Mode 1 headless + GVA active + GOP quiesce. */
    env.boot_arg_nv_off = false;
    env.nmhybrid_gopfb_active = false;
    assert(!gapu_should_yield_to_nullmoth_gopfb(&env));
    assert(gapu_resolve_mode(&env) == GAPU_MODE_HEADLESS);
    assert(gapu_resolve_gva(&env, GAPU_MODE_HEADLESS) == GAPU_GVA_ACTIVE);
    assert(gapu_should_quiesce_gop(&env, GAPU_MODE_HEADLESS));

    /* NullMoth v3.2 nmhybrid level parser (strictly 1..4 without -nmgopfboff). */
    assert(!gapu_nm_is_hybrid_level_active(false, 1, false));
    assert(!gapu_nm_is_hybrid_level_active(true, 0, false));
    assert(!gapu_nm_is_hybrid_level_active(true, -1, false));
    assert(!gapu_nm_is_hybrid_level_active(true, 5, false));
    assert(gapu_nm_is_hybrid_level_active(true, 1, false));
    assert(gapu_nm_is_hybrid_level_active(true, 2, false));
    assert(gapu_nm_is_hybrid_level_active(true, 3, false));
    assert(gapu_nm_is_hybrid_level_active(true, 4, false));
    assert(!gapu_nm_is_hybrid_level_active(true, 1, true)); /* -nmgopfboff reclaims 610M */

    /* NullMoth v3.2 boot guard parser (raw 1-byte nullmoth-nv-starts + root latch precedence). */
    const uint8_t nm_s0[1] = {0u};
    const uint8_t nm_s1[1] = {1u};
    const uint8_t nm_s2[1] = {2u};
    const uint8_t nm_s3[1] = {3u};
    assert(!gapu_nm_parse_guard_tripped(false, false, NULL, 0u));
    assert(!gapu_nm_parse_guard_tripped(false, false, nm_s0, 0u));
    assert(!gapu_nm_parse_guard_tripped(false, false, nm_s0, 1u));
    assert(!gapu_nm_parse_guard_tripped(false, false, nm_s1, 1u));
    assert(gapu_nm_parse_guard_tripped(false, false, nm_s2, 1u));
    assert(gapu_nm_parse_guard_tripped(false, false, nm_s3, 1u));
    /* Root latch nullmoth-guard-off-this-boot=false MUST win even when starts was incremented to 2! */
    assert(!gapu_nm_parse_guard_tripped(true, false, nm_s2, 1u));
    /* Root latch nullmoth-guard-off-this-boot=true MUST win even when starts is absent/0! */
    assert(gapu_nm_parse_guard_tripped(true, true, NULL, 0u));
    assert(gapu_nm_parse_guard_tripped(true, true, nm_s0, 1u));

    /* Regression guard: stale NullMoth flags must NEVER affect Standalone 610M or Garnet RDNA 4. */
    memset(&env, 0, sizeof(env));
    env.vcn_healthy = true;
    env.bootkc_fb_present = true;
    env.phase1b_display_enabled = true;
    env.physical_sink_present = true;
    env.nmhybrid_gopfb_active = true; /* stale boot-arg with no NVIDIA GPU */
    env.boot_arg_nv_off = true;       /* stale NVRAM/boot-arg residue */
    /* Standalone 610M: auto -> Mode 2 vfb + GVA active; display -> Mode 3 + GVA active. */
    env.requested_mode = GAPU_REQ_MODE_AUTO;
    env.requested_gva = GAPU_REQ_GVA_AUTO;
    assert(!gapu_should_yield_to_nullmoth_gopfb(&env));
    assert(gapu_resolve_mode(&env) == GAPU_MODE_VFB);
    assert(gapu_resolve_gva(&env, GAPU_MODE_VFB) == GAPU_GVA_ACTIVE);
    env.requested_mode = GAPU_REQ_MODE_DISPLAY;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_DISPLAY);
    assert(gapu_resolve_gva(&env, GAPU_MODE_DISPLAY) == GAPU_GVA_ACTIVE);
    /* Garnet RDNA 4 + 610M: Mode 1 headless + GVA deferred, even with stale nmhybrid=1/!nvOff. */
    env.garnet_pci_present = true;
    env.boot_arg_nv_off = false;
    env.requested_mode = GAPU_REQ_MODE_AUTO;
    assert(!gapu_should_yield_to_nullmoth_gopfb(&env));
    assert(gapu_resolve_mode(&env) == GAPU_MODE_HEADLESS);
    assert(gapu_resolve_gva(&env, GAPU_MODE_HEADLESS) == GAPU_GVA_OFF);
    assert(gapu_should_quiesce_gop(&env, GAPU_MODE_HEADLESS));
    /* Garnet GVA disabled (garnet-gva=0) -> 610M GVA active while staying Mode 1 headless. */
    env.boot_arg_garnet_gva_off = true;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_HEADLESS);
    assert(gapu_resolve_gva(&env, GAPU_MODE_HEADLESS) == GAPU_GVA_ACTIVE);
    /* Garnet disabled (-garnetoff / watchdog parked) -> Mode 2 vfb + GVA active. */
    env.boot_arg_garnet_gva_off = false;
    env.boot_arg_garnet_off = true;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_VFB);
    assert(gapu_resolve_gva(&env, GAPU_MODE_VFB) == GAPU_GVA_ACTIVE);

    /* Zero-wear Full-SIP NVRAM watchdog state machine (D22). */
    assert(gapu_watchdog_parse_count((const uint8_t *)" 1\n", 3u) == 1u);
    assert(gapu_watchdog_parse_count((const uint8_t *)"2\0", 2u) == 2u);
    assert(gapu_watchdog_parse_count((const uint8_t *)"123", 3u) == 0u);
    assert(gapu_watchdog_parse_count((const uint8_t *)"abc", 3u) == 0u);
    char wd_buf[8];
    assert(gapu_watchdog_format_count(0u, wd_buf, sizeof(wd_buf)) == 1u && strcmp(wd_buf, "0") == 0);
    assert(gapu_watchdog_format_count(2u, wd_buf, sizeof(wd_buf)) == 1u && strcmp(wd_buf, "2") == 0);
    assert(gapu_watchdog_format_count(12u, wd_buf, sizeof(wd_buf)) == 2u && strcmp(wd_buf, "12") == 0);
    assert(!gapu_watchdog_should_write_on_start(0u, false, false)); /* zero-wear healthy boot */
    assert(gapu_watchdog_should_write_on_start(0u, true, false));   /* eager arm */
    assert(gapu_watchdog_should_write_on_start(1u, false, false));  /* prior pending -> trip to 2 */
    assert(!gapu_watchdog_should_write_on_start(2u, true, false));  /* already parked */
    assert(!gapu_watchdog_is_parked(1u, false));
    assert(gapu_watchdog_is_parked(2u, false));
    assert(!gapu_watchdog_is_parked(2u, true));                     /* -gapunowatchdog bypass */
    assert(gapu_watchdog_next_count(1u) == 2u);
}

static void test_vfct_parser(void) {
    /* Build a valid 2-entry VFCT table: first entry is another GPU, second is 610M 1002:164E. */
    uint8_t buf[2048];
    memset(buf, 0, sizeof(buf));

    const size_t img_start = 76u;  /* 0x4C: standard AMD UEFI_ACPI_VFCT header size */
    const size_t hdr_size  = 28u;  /* 0x1C: VFCT_IMAGE_HEADER size */
    const size_t rom1_len  = 512u;
    const size_t rom2_len  = 512u;
    const size_t total_len = img_start + hdr_size + rom1_len + hdr_size + rom2_len;

    memcpy(buf, "VFCT", 4u);
    wr32(buf + 4u, (uint32_t)total_len);
    wr32(buf + 52u, (uint32_t)img_start); /* VBIOSImageOffset at 0x34 */

    /* Entry 0: unrelated GPU (1002:7590) */
    uint8_t *e0 = buf + img_start;
    wr16(e0 + 12u, 0x1002u);
    wr16(e0 + 14u, 0x7590u);
    wr32(e0 + 24u, (uint32_t)rom1_len);

    /* Entry 1: Raphael 610M (1002:164E) with valid Option ROM + ATOM header */
    uint8_t *e1 = e0 + hdr_size + rom1_len;
    wr32(e1 + 0u, 0x75u); /* bus */
    wr32(e1 + 4u, 0x00u); /* dev */
    wr32(e1 + 8u, 0x00u); /* func */
    wr16(e1 + 12u, 0x1002u);
    wr16(e1 + 14u, 0x164Eu);
    wr32(e1 + 24u, (uint32_t)rom2_len);

    uint8_t *rom2 = e1 + hdr_size;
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

    /* OEM BIOS fallback: single valid AMD ATOM ROM with header device=0x0000 or 0xFFFF. */
    wr16(e0 + 12u, 0x1002u);
    wr16(e0 + 14u, 0x7590u);
    wr16(e1 + 12u, 0x1002u);
    wr16(e1 + 14u, 0x0000u);
    wr32(e1 + 24u, (uint32_t)rom2_len);
    fix_acpi_checksum(buf, total_len);
    assert(gapu_vfct_extract_vbios(buf, total_len, 0x1002u, 0x164Eu, &img) == GAPU_VFCT_OK);
    assert(img.rom_offset == (size_t)(rom2 - buf));

    wr16(e1 + 14u, 0xFFFFu);
    fix_acpi_checksum(buf, total_len);
    assert(gapu_vfct_extract_vbios(buf, total_len, 0x1002u, 0x13C0u, &img) == GAPU_VFCT_OK);
    assert(img.rom_offset == (size_t)(rom2 - buf));

    /* Ambiguous multi-wildcard OEM VFCT (2 valid wildcard ROMs) must fail closed. */
    uint8_t *rom1 = e0 + hdr_size;
    rom1[0] = 0x55u;
    rom1[1] = 0xAAu;
    wr16(rom1 + 0x48u, 0x0100u);
    memcpy(rom1 + 0x0100u + 4u, "ATOM", 4u);
    wr16(e0 + 14u, 0x0000u);
    fix_acpi_checksum(buf, total_len);
    assert(gapu_vfct_extract_vbios(buf, total_len, 0x1002u, 0x164Eu, &img) == GAPU_VFCT_ERR_NO_MATCH);
}

static void test_fw_slicer_synthetic_and_bounds(void) {
    /* Valid common header: 256-byte header area + 128-byte payload. */
    uint8_t buf[512];
    memset(buf, 0, sizeof(buf));
    wr32(buf + 0u, 384u);   /* size_bytes */
    wr32(buf + 4u, 44u);    /* header_size_bytes */
    wr16(buf + 8u, 1u);     /* header_ver_major */
    wr16(buf + 10u, 0u);    /* header_ver_minor */
    wr16(buf + 12u, 10u);   /* ip_ver_major */
    wr16(buf + 14u, 3u);    /* ip_ver_minor */
    wr32(buf + 16u, 0x1Cu); /* ucode_version */
    wr32(buf + 20u, 128u);  /* ucode_size_bytes */
    wr32(buf + 24u, 256u);  /* ucode_array_offset_bytes */
    wr32(buf + 28u, 0xCAFEBABEu);

    gapu_fw_common_t com;
    assert(gapu_fw_parse_common(buf, sizeof(buf), &com) == GAPU_FW_OK);
    assert(com.header_ver_major == 1u && com.ip_ver_major == 10u && com.ip_ver_minor == 3u);
    assert(com.ucode_version == 0x1Cu);
    assert(com.payload.offset == 256u && com.payload.size == 128u);

    /* Reject truncated buffer, header overlapping payload, and u32 overflow. */
    assert(gapu_fw_parse_common(buf, 31u, &com) == GAPU_FW_ERR_TRUNCATED);
    assert(gapu_fw_parse_common(buf, 300u, &com) == GAPU_FW_ERR_TRUNCATED);
    wr32(buf + 24u, 16u); /* payload starts inside 32-byte common header */
    assert(gapu_fw_parse_common(buf, sizeof(buf), &com) == GAPU_FW_ERR_BAD_HEADER);
    wr32(buf + 24u, 0xFFFFFFF0u); /* offset + size overflow */
    assert(gapu_fw_parse_common(buf, sizeof(buf), &com) == GAPU_FW_ERR_TRUNCATED);

    /* Synthetic TA v2.0 bundle with 2 sub-images. */
    uint8_t ta[512];
    memset(ta, 0, sizeof(ta));
    wr32(ta + 0u, 512u);  /* size_bytes */
    wr32(ta + 4u, 36u);   /* header_size_bytes */
    wr16(ta + 8u, 2u);    /* v2.0 */
    wr16(ta + 10u, 0u);
    wr16(ta + 12u, 13u);
    wr16(ta + 14u, 0u);
    wr32(ta + 20u, 256u); /* ucode_size_bytes */
    wr32(ta + 24u, 256u); /* ucode_array_offset_bytes */
    wr32(ta + 32u, 2u);   /* num_entries */
    /* Entry 0: type=1, ver=0x10, offset=0, size=192 */
    wr32(ta + 36u, 1u);
    wr32(ta + 40u, 0x10u);
    wr32(ta + 44u, 0u);
    wr32(ta + 48u, 192u);
    /* Entry 1: type=4, ver=0x20, offset=192, size=64 */
    wr32(ta + 52u, 4u);
    wr32(ta + 56u, 0x20u);
    wr32(ta + 60u, 192u);
    wr32(ta + 64u, 64u);

    assert(gapu_fw_ta_v2_count(ta, sizeof(ta)) == 2u);
    gapu_fw_ta_entry_t ent;
    assert(gapu_fw_find_ta_v2(ta, sizeof(ta), 4u, &ent) == GAPU_FW_OK);
    assert(ent.ta_version == 0x20u && ent.slice.offset == 256u + 192u && ent.slice.size == 64u);
    assert(gapu_fw_find_ta_v2(ta, sizeof(ta), 99u, &ent) == GAPU_FW_ERR_NOT_FOUND);

    /* OOB TA entry must be rejected. */
    wr32(ta + 64u, 128u); /* 192 + 128 > 256 */
    assert(gapu_fw_find_ta_v2(ta, sizeof(ta), 4u, &ent) == GAPU_FW_ERR_TRUNCATED);

    /* Synthetic RLC v2.2 with all sub-slices. */
    uint8_t rlc[1024];
    memset(rlc, 0, sizeof(rlc));
    wr32(rlc + 0u, 1024u);
    wr32(rlc + 4u, 172u);
    wr16(rlc + 8u, 2u);
    wr16(rlc + 10u, 2u);
    wr16(rlc + 12u, 10u);
    wr16(rlc + 14u, 3u);
    wr32(rlc + 16u, 0x1Fu);
    wr32(rlc + 20u, 128u); /* main RLC ucode: [256..384) */
    wr32(rlc + 24u, 256u);
    wr32(rlc + 32u, 1u);   /* feature_version */
    wr32(rlc + 116u, 64u);  wr32(rlc + 120u, 384u); /* cntl */
    wr32(rlc + 132u, 64u);  wr32(rlc + 136u, 448u); /* gpm */
    wr32(rlc + 148u, 128u); wr32(rlc + 152u, 512u); /* srm */
    wr32(rlc + 156u, 192u); wr32(rlc + 160u, 640u); /* iram */
    wr32(rlc + 164u, 192u); wr32(rlc + 168u, 832u); /* dram */

    gapu_fw_rlc_t rlc_out;
    assert(gapu_fw_parse_rlc_v2(rlc, sizeof(rlc), &rlc_out) == GAPU_FW_OK);
    assert(rlc_out.sr_list_cntl.offset == 384u && rlc_out.sr_list_cntl.size == 64u);
    assert(rlc_out.iram.offset == 640u && rlc_out.iram.size == 192u);
    assert(rlc_out.dram.offset == 832u && rlc_out.dram.size == 192u);

    /* OOB dram slice rejected. */
    wr32(rlc + 164u, 256u);
    assert(gapu_fw_parse_rlc_v2(rlc, sizeof(rlc), &rlc_out) == GAPU_FW_ERR_TRUNCATED);

    /* Synthetic GFX v1.0 (MEC with code + jump table). */
    uint8_t gfx[512];
    memset(gfx, 0, sizeof(gfx));
    wr32(gfx + 0u, 512u);   /* size_bytes */
    wr32(gfx + 4u, 44u);    /* header_size_bytes */
    wr16(gfx + 8u, 1u);     /* v1.0 */
    wr16(gfx + 10u, 0u);
    wr16(gfx + 12u, 10u);
    wr16(gfx + 14u, 3u);
    wr32(gfx + 20u, 256u);  /* payload = 256B = 64 dwords */
    wr32(gfx + 24u, 256u);
    wr32(gfx + 32u, 7u);    /* feature_version */
    wr32(gfx + 36u, 48u);   /* jt_offset = 48 dwords = 192B */
    wr32(gfx + 40u, 16u);   /* jt_size   = 16 dwords = 64B */

    gapu_fw_gfx_t gfx_out;
    assert(gapu_fw_parse_gfx_v1(gfx, sizeof(gfx), &gfx_out) == GAPU_FW_OK);
    assert(gfx_out.feature_version == 7u);
    assert(gfx_out.code.offset == 256u && gfx_out.code.size == 192u);
    assert(gfx_out.jt.offset == 256u + 192u && gfx_out.jt.size == 64u);

    /* No jump table (jt_off=0, jt_sz=0) -> full payload is code, jt.size == 0. */
    wr32(gfx + 36u, 0u);
    wr32(gfx + 40u, 0u);
    assert(gapu_fw_parse_gfx_v1(gfx, sizeof(gfx), &gfx_out) == GAPU_FW_OK);
    assert(gfx_out.code.offset == 256u && gfx_out.code.size == 256u && gfx_out.jt.size == 0u);

    /* OOB jump table offset / size rejected without overflow. */
    wr32(gfx + 36u, 65u);
    wr32(gfx + 40u, 1u);
    assert(gapu_fw_parse_gfx_v1(gfx, sizeof(gfx), &gfx_out) == GAPU_FW_ERR_TRUNCATED);
    wr32(gfx + 36u, 48u);
    wr32(gfx + 40u, 17u);
    assert(gapu_fw_parse_gfx_v1(gfx, sizeof(gfx), &gfx_out) == GAPU_FW_ERR_TRUNCATED);
    wr32(gfx + 36u, 0x40000000u);
    wr32(gfx + 40u, 0x40000000u);
    assert(gapu_fw_parse_gfx_v1(gfx, sizeof(gfx), &gfx_out) == GAPU_FW_ERR_TRUNCATED);
}

static uint8_t *load_optional_file(const char *path, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return NULL;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    long sz = ftell(fp);
    if (sz <= 0 || fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return NULL;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (buf == NULL) {
        fclose(fp);
        return NULL;
    }
    size_t got = fread(buf, 1u, (size_t)sz, fp);
    fclose(fp);
    if (got != (size_t)sz) {
        free(buf);
        return NULL;
    }
    *out_len = (size_t)sz;
    return buf;
}

static void test_fw_slicer_real_blobs_if_staged(void) {
    static const char *const kCommonBlobs[] = {
        "build/fw/amdgpu/gc_10_3_6_ce.bin",
        "build/fw/amdgpu/gc_10_3_6_pfp.bin",
        "build/fw/amdgpu/gc_10_3_6_me.bin",
        "build/fw/amdgpu/gc_10_3_6_mec.bin",
        "build/fw/amdgpu/gc_10_3_6_mec2.bin",
        "build/fw/amdgpu/psp_13_0_5_toc.bin",
        "build/fw/amdgpu/sdma_5_2_6.bin",
        "build/fw/amdgpu/vcn_3_1_2.bin",
        "build/fw/amdgpu/gc_10_3_7_ce.bin",
        "build/fw/amdgpu/gc_10_3_7_pfp.bin",
        "build/fw/amdgpu/gc_10_3_7_me.bin",
        "build/fw/amdgpu/gc_10_3_7_mec.bin",
        "build/fw/amdgpu/gc_10_3_7_mec2.bin",
        "build/fw/amdgpu/psp_13_0_8_toc.bin",
        "build/fw/amdgpu/sdma_5_2_7.bin",
        "build/fw/amdgpu/yellow_carp_vcn.bin",
    };

    size_t probed = 0u;
    for (size_t i = 0; i < sizeof(kCommonBlobs) / sizeof(kCommonBlobs[0]); ++i) {
        size_t len = 0u;
        uint8_t *buf = load_optional_file(kCommonBlobs[i], &len);
        if (buf == NULL) {
            continue;
        }
        gapu_fw_common_t com;
        assert(gapu_fw_parse_common(buf, len, &com) == GAPU_FW_OK);
        assert(com.payload.offset == 256u && com.payload.offset + com.payload.size == len);
        if (strstr(kCommonBlobs[i], "_mec") != NULL) {
            gapu_fw_gfx_t gfx;
            assert(gapu_fw_parse_gfx_v1(buf, len, &gfx) == GAPU_FW_OK);
            assert(gfx.code.size > 0x200u && gfx.jt.size > 0x200u);
            assert(gfx.code.offset == 256u);
            assert(gfx.jt.offset == gfx.code.offset + gfx.code.size);
            assert(gfx.jt.offset + gfx.jt.size == len);
            /* Both MEC code and MEC jump-table sub-images must carry valid $PS1 headers. */
            assert(memcmp(buf + gfx.code.offset + 0x10u, "$PS1", 4u) == 0);
            assert(memcmp(buf + gfx.jt.offset + 0x10u, "$PS1", 4u) == 0);
        }
        free(buf);
        ++probed;
    }

    static const char *const kRlcBlobs[] = {
        "build/fw/amdgpu/gc_10_3_6_rlc.bin",
        "build/fw/amdgpu/gc_10_3_7_rlc.bin",
    };
    for (size_t i = 0; i < sizeof(kRlcBlobs) / sizeof(kRlcBlobs[0]); ++i) {
        size_t len = 0u;
        uint8_t *buf = load_optional_file(kRlcBlobs[i], &len);
        if (buf == NULL) {
            continue;
        }
        gapu_fw_rlc_t rlc;
        assert(gapu_fw_parse_rlc_v2(buf, len, &rlc) == GAPU_FW_OK);
        assert(rlc.common.payload.offset == 256u && rlc.common.payload.size > 0u);
        assert(rlc.sr_list_srm.size > 0u && rlc.iram.size > 0u && rlc.dram.size > 0u);
        assert(rlc.dram.offset + rlc.dram.size == len);
        free(buf);
        ++probed;
    }

    static const char *const kTaBlobs[] = {
        "build/fw/amdgpu/psp_13_0_5_ta.bin",
        "build/fw/amdgpu/psp_13_0_8_ta.bin",
    };
    for (size_t i = 0; i < sizeof(kTaBlobs) / sizeof(kTaBlobs[0]); ++i) {
        size_t len = 0u;
        uint8_t *buf = load_optional_file(kTaBlobs[i], &len);
        if (buf == NULL) {
            continue;
        }
        assert(gapu_fw_ta_v2_count(buf, len) == 3u);
        gapu_fw_ta_entry_t ent;
        assert(gapu_fw_find_ta_v2(buf, len, 1u, &ent) == GAPU_FW_OK && ent.slice.size > 0u);
        assert(gapu_fw_find_ta_v2(buf, len, 4u, &ent) == GAPU_FW_OK && ent.slice.size > 0u);
        assert(gapu_fw_find_ta_v2(buf, len, 5u, &ent) == GAPU_FW_OK && ent.slice.size > 0u);
        free(buf);
        ++probed;
    }

    static const char *const kDmcubBlobs[] = {
        "build/fw/amdgpu/dcn_3_1_5_dmcub.bin",
        "build/fw/amdgpu/dcn_3_1_6_dmcub.bin",
    };
    for (size_t i = 0; i < sizeof(kDmcubBlobs) / sizeof(kDmcubBlobs[0]); ++i) {
        size_t len = 0u;
        uint8_t *buf = load_optional_file(kDmcubBlobs[i], &len);
        if (buf == NULL) {
            continue;
        }
        gapu_fw_dmcub_t dm;
        assert(gapu_fw_parse_dmcub(buf, len, &dm) == GAPU_FW_OK);
        assert(dm.inst_const_bytes == dm.common.payload.size);
        free(buf);
        ++probed;
    }

    if (probed > 0u) {
        assert(probed == 22u);
        printf("INFO: verified firmware header slicer against all %zu real staged blobs\n", probed);
    }
}

static uint16_t sum16_bytes(const uint8_t *p, size_t len) {
    uint16_t s = 0u;
    for (size_t i = 0u; i < len; ++i) {
        s = (uint16_t)(s + p[i]);
    }
    return s;
}

static void test_pattern_matcher(void) {
    const uint8_t code[] = {0x55u, 0x48u, 0x89u, 0xE5u, 0x41u, 0x57u, 0x0Du, 0x00u, 0x42u, 0x80u, 0x30u};
    const uint8_t pat[]  = {0x55u, 0x48u, 0x89u, 0xE5u};
    const uint8_t mask[] = {0xFFu, 0xFFu, 0x00u, 0xFFu};
    const uint8_t pat2[] = {0x55u, 0x48u, 0x00u, 0xE5u};

    assert(gapu_pattern_match(code, sizeof(code), pat, NULL, sizeof(pat)));
    assert(gapu_pattern_match(code, sizeof(code), pat2, mask, sizeof(pat2)));
    assert(!gapu_pattern_match(code, 3u, pat, NULL, sizeof(pat)));
    assert(!gapu_pattern_match(code, sizeof(code), pat2, NULL, sizeof(pat2)));

    const uint8_t needle[] = {0x0Du, 0x00u, 0x42u, 0x80u, 0x30u};
    size_t found_off = 0u;
    assert(gapu_pattern_find(code, sizeof(code), needle, NULL, sizeof(needle), &found_off));
    assert(found_off == 6u);
    const uint8_t absent[] = {0xDEu, 0xADu, 0xBEu};
    assert(!gapu_pattern_find(code, sizeof(code), absent, NULL, sizeof(absent), &found_off));
}

static void test_ipdisc_parser(void) {
    /* Build a minimal valid v2 IP Discovery blob containing GC 10.3.6 and DMU 3.1.5. */
    uint8_t buf[512];
    memset(buf, 0, sizeof(buf));

    const uint16_t ipds_off  = 64u;
    const uint16_t die0_off  = 160u;
    const uint16_t total_sz  = 256u;
    const uint16_t ipds_size = (uint16_t)(total_sz - ipds_off);

    /* binary_header (v2, 1 table entry at +16) */
    wr32(buf + 0u, GAPU_IPDISC_BINARY_SIG);
    wr16(buf + 4u, 2u); /* ver_major */
    wr16(buf + 6u, 0u); /* ver_minor */
    wr16(buf + 10u, total_sz);
    wr16(buf + 12u, 1u); /* num_tables */
    /* table_info[0]: IPDS */
    wr16(buf + 16u, ipds_off);
    wr16(buf + 20u, ipds_size);

    /* ip_discovery_header at ipds_off */
    uint8_t *ipd = buf + ipds_off;
    memcpy(ipd + 0u, "IPDS", 4u);
    wr16(ipd + 4u, 3u); /* ipds_ver = 3 (32-bit dword bases) */
    wr16(ipd + 6u, ipds_size);
    wr16(ipd + 12u, 1u); /* num_dies = 1 */
    wr16(ipd + 14u, 0u); /* die_info[0].die_id = 0 */
    wr16(ipd + 16u, die0_off);

    /* die_header at die0_off: die_id=0, num_ips=2 */
    uint8_t *die = buf + die0_off;
    wr16(die + 0u, 0u);
    wr16(die + 2u, 2u);

    /* IP 0: GC 10.3.6, inst 0, 1 base (seg0 = 0x1260 dwords) */
    uint8_t *r0 = die + 4u;
    wr16(r0 + 0u, GAPU_HWID_GC);
    r0[2] = 0u; /* instance */
    r0[3] = 1u; /* num_bases */
    r0[4] = 10u; r0[5] = 3u; r0[6] = 6u;
    wr32(r0 + 8u, 0x00001260u);

    /* IP 1: DMU/DCN 3.1.5, inst 0, 3 bases (seg2 = 0x00000040 dwords) */
    uint8_t *r1 = r0 + 12u;
    wr16(r1 + 0u, GAPU_HWID_DMU);
    r1[2] = 0u;
    r1[3] = 3u;
    r1[4] = 3u; r1[5] = 1u; r1[6] = 5u;
    wr32(r1 + 8u, 0x00000010u);
    wr32(r1 + 12u, 0x00000020u);
    wr32(r1 + 16u, 0x00000040u);

    /* Compute IPDS table checksum, then outer binary checksum over [10..total_sz). */
    wr16(buf + 18u, sum16_bytes(buf + ipds_off, ipds_size));
    wr16(buf + 8u, sum16_bytes(buf + 10u, (size_t)total_sz - 10u));

    gapu_ipdisc_view_t view;
    assert(gapu_ipdisc_parse(buf, sizeof(buf), &view) == GAPU_IPDISC_OK);
    assert(view.die0_ip_count == 2u && !view.wide_bases);

    gapu_ip_entry_t gc;
    assert(gapu_ipdisc_find_ip(buf, sizeof(buf), &view, GAPU_HWID_GC, 0u, &gc) == GAPU_IPDISC_OK);
    assert(gc.major == 10u && gc.minor == 3u && gc.revision == 6u && gc.bases[0] == 0x1260u);

    uint32_t fb_off_bytes = 0u;
    assert(gapu_ipdisc_reg_byte_offset(buf, sizeof(buf), &view, GAPU_HWID_GC, 0u, 0u, 0x16E7u, &fb_off_bytes));
    assert(fb_off_bytes == (0x1260u + 0x16E7u) * 4u);

    uint32_t otg0_bytes = 0u;
    assert(gapu_ipdisc_reg_byte_offset(buf, sizeof(buf), &view, GAPU_HWID_DMU, 0u, 2u, 0x1B41u, &otg0_bytes));
    assert(otg0_bytes == (0x40u + 0x1B41u) * 4u);

    /* Missing IP / bad checksum rejected. */
    assert(gapu_ipdisc_find_ip(buf, sizeof(buf), &view, GAPU_HWID_VCN, 0u, &gc) == GAPU_IPDISC_ERR_NOT_FOUND);
    buf[ipds_off + 20u] ^= 0x55u;
    assert(gapu_ipdisc_parse(buf, sizeof(buf), &view) == GAPU_IPDISC_ERR_BAD_CHECKSUM);
}

static void test_atom_augmenter(void) {
    uint8_t rom[1024];
    memset(rom, 0, sizeof(rom));
    rom[0] = 0x55u;
    rom[1] = 0xAAu;
    rom[2] = 2u; /* 2 * 512 = 1024 */
    wr16(rom + 0x48u, 0x0100u);
    /* ATOM header at 0x100: signature "ATOM" at +4, master_cmd at +30, master_data at +32 */
    wr16(rom + 0x0100u + 0u, 36u);
    memcpy(rom + 0x0100u + 4u, "ATOM", 4u);
    wr16(rom + 0x0100u + 30u, 0x0200u);
    wr16(rom + 0x0100u + 32u, 0x0240u);

    /* Deliberately leave checksum wrong; augment should fix it and preserve ATOM layout. */
    uint8_t out[1024];
    size_t out_len = 0u;
    assert(gapu_atom_augment_vbios(rom, 900u, out, sizeof(out), &out_len) == GAPU_ATOM_OK);
    assert(out_len == 1024u); /* rounded up to 512-byte PCI Option ROM block */
    assert(out[2] == 2u);

    gapu_atom_info_t info;
    assert(gapu_atom_inspect(out, out_len, &info) == GAPU_ATOM_OK);
    assert(info.atom_header_off == 0x0100u);
    assert(info.master_cmd_off == 0x0200u && info.master_data_off == 0x0240u);
    assert(info.checksum_valid);

    /* Undersized output buffer rejected without OOB write. */
    assert(gapu_atom_augment_vbios(rom, 900u, out, 512u, &out_len) == GAPU_ATOM_ERR_TRUNCATED);
    /* Corrupt signature rejected. */
    rom[0] = 0x00u;
    assert(gapu_atom_inspect(rom, sizeof(rom), &info) == GAPU_ATOM_ERR_BAD_ROM);
}

static void test_ip_norm_and_mmhub23(void) {
    /* Verify canonical AMD IP Discovery HWIDs (soc15_hw_ip.h) and Tahoe hw_block_type mapping. */
    assert(GAPU_HWID_THM == 3u && GAPU_HWID_SMUIO == 4u && GAPU_HWID_ATHUB == 35u);
    assert(gapu_apple_hwblock_to_hwid(7u) == GAPU_HWID_SMUIO);
    assert(gapu_apple_hwblock_to_hwid(11u) == GAPU_HWID_GC);
    assert(gapu_apple_hwblock_to_hwid(12u) == GAPU_HWID_VCN);
    assert(gapu_apple_hwblock_to_hwid(16u) == GAPU_HWID_DMU);
    assert(gapu_apple_hwblock_to_hwid(27u) == GAPU_HWID_MMHUB);
    assert(gapu_apple_hwblock_to_hwid(28u) == GAPU_HWID_ATHUB);
    assert(gapu_apple_hwblock_to_hwid(35u) == GAPU_HWID_SDMA0);
    assert(gapu_apple_hwblock_to_hwid(66u) == GAPU_HWID_NBIF);
    assert(gapu_apple_hwblock_to_hwid(70u) == GAPU_HWID_UMC);
    assert(gapu_apple_hwblock_to_hwid(75u) == GAPU_HWID_MP0);
    assert(gapu_apple_hwblock_to_hwid(999u) == 0u);

    uint8_t maj = 10, min = 3, rev = 6;
    assert(gapu_normalize_ip_version(GAPU_HWID_GC, &maj, &min, &rev));
    assert(maj == 10 && min == 3 && rev == 3);
    assert(gapu_normalize_gc_hw_version(0x0A0306u) == 0x0A0304u);
    assert(gapu_normalize_gc_hw_version(0x0A0307u) == 0x0A0304u);
    assert(gapu_normalize_gc_hw_version(0x0A0300u) == 0x0A0300u);

    maj = 13; min = 0; rev = 5;
    assert(gapu_normalize_ip_version(GAPU_HWID_MP0, &maj, &min, &rev));
    assert(maj == 11 && min == 0 && rev == 11);

    maj = 7; min = 7; rev = 0;
    assert(gapu_normalize_ip_version(GAPU_HWID_NBIF, &maj, &min, &rev));
    assert(maj == 7 && min == 2 && rev == 0);

    maj = 5; min = 2; rev = 6;
    assert(gapu_normalize_ip_version(GAPU_HWID_SDMA0, &maj, &min, &rev));
    assert(maj == 5 && min == 2 && rev == 3);

    maj = 3; min = 1; rev = 2;
    assert(gapu_normalize_ip_version(GAPU_HWID_VCN, &maj, &min, &rev));
    assert(maj == 3 && min == 1 && rev == 1);

    maj = 13; min = 0; rev = 10;
    assert(gapu_normalize_ip_version(GAPU_HWID_SMUIO, &maj, &min, &rev));
    assert(maj == 13 && min == 0 && rev == 1);

    maj = 2; min = 4; rev = 1;
    assert(gapu_normalize_ip_version(GAPU_HWID_ATHUB, &maj, &min, &rev));
    assert(maj == 2 && min == 4 && rev == 0);

    /* Verify exact 214-dword Tahoe 25G332 struct size (0x358 bytes) & MMHUB 2.3/2.4 offsets. */
    assert(sizeof(gapu_gfx10_vm_hub_regs_t) == 0x358u);
    gapu_gfx10_vm_hub_regs_t regs;
    const uint32_t seg1 = 0x1A000u;
    gapu_fill_mmhub23_vm_regs(seg1, &regs);
    assert(regs.l1_tlb_cntl == seg1 + 0x8F3u);
    assert(regs.l2_cntl == seg1 + 0x700u);
    assert(regs.l2_cntl4 == seg1 + 0x718u);
    assert(regs.vmid[0].pt_base_lo == seg1 + 0x940u);
    assert(regs.vmid[1].pt_base_lo == seg1 + 0x948u);
    assert(regs.vmid[15].cntl == seg1 + 0x74Fu);
    assert(regs.inv_eng[0].sem == seg1 + 0xA00u);
    assert(regs.inv_eng[0].req == seg1 + 0xA01u);
    assert(regs.inv_eng[0].addr_range_lo == seg1 + 0xA03u);
    assert(regs.inv_eng[17].addr_range_hi == seg1 + 0xA04u + 17u * 8u);
}

static void test_mem_policy_and_pte_math(void) {
    gapu_mem_plan_t plan;
    const uint64_t uma_512m = 512ULL << 20;
    const uint64_t ram_32g  = 32ULL << 30;
    gapu_plan_shared_ram(uma_512m, ram_32g, false, &plan);
    assert(plan.mech_b_enabled);
    assert(plan.real_uma_bytes == uma_512m);
    assert(plan.virtual_vram_bytes == (8ULL << 30));
    assert(plan.upper_sysmem_bytes == (8ULL << 30) - uma_512m);
    assert(plan.fb_offset_bytes > 0u && (plan.fb_offset_bytes % GAPU_FB_OFFSET_ALIGN_BYTES) == 0u);
    assert(plan.fb_offset_bytes + plan.fb_size_bytes <= uma_512m);

    /* -gapunogtt disables upper virtual pool cleanly. */
    gapu_plan_shared_ram(uma_512m, ram_32g, true, &plan);
    assert(!plan.mech_b_enabled);
    assert(plan.virtual_vram_bytes == uma_512m && plan.upper_sysmem_bytes == 0u);

    /* Upper VRAM range classification. */
    const uint64_t fb_base = 0xF400000000ULL;
    assert(!gapu_is_upper_vram_addr(fb_base, uma_512m, 8ULL << 30, fb_base + (64ULL << 20)));
    assert(gapu_is_upper_vram_addr(fb_base, uma_512m, 8ULL << 30, fb_base + uma_512m));
    assert(!gapu_is_upper_vram_addr(fb_base, uma_512m, 8ULL << 30, fb_base + (8ULL << 30)));

    /* 44-bit DMA mask enforcement & sentinel tagging. */
    uint64_t tagged = 0u;
    assert(gapu_tag_sysmem_dma_pa(0x0000012345678000ULL, &tagged));
    assert(gapu_is_tagged_sysmem_pa(tagged));
    assert(gapu_strip_sysmem_pa_tag(tagged) == 0x0000012345678000ULL);
    assert(!gapu_tag_sysmem_dma_pa(0x0000100000000000ULL, &tagged)); /* >= 16 TiB rejected */
    assert(!gapu_tag_sysmem_dma_pa(0x0000000012345123ULL, &tagged)); /* unaligned rejected */

    /* GFX10 PTE bit math matches Tahoe 25G332 AMDGFX10VMM::getPTEValue. */
    uint64_t pte = gapu_encode_gfx10_pte(
        0x0000000234567000ULL,
        GAPU_VM_FLAG_READABLE | GAPU_VM_FLAG_WRITEABLE | GAPU_VM_FLAG_EXECUTABLE |
            GAPU_VM_FLAG_SYSTEM | GAPU_VM_FLAG_SNOOPED,
        0u, false);
    assert((pte & GAPU_PTE_ADDR_MASK_48BIT) == 0x0000000234567000ULL);
    assert((pte & (GAPU_PTE_VALID | GAPU_PTE_SYSTEM | GAPU_PTE_SNOOPED |
                   GAPU_PTE_EXECUTABLE | GAPU_PTE_READABLE | GAPU_PTE_WRITEABLE)) == 0x77ULL);
    assert((pte & GAPU_PTE_MTYPE_UC) == GAPU_PTE_MTYPE_UC);
}

static void test_vfb_edid_and_modes(void) {
    size_t nmodes = 0u;
    const gapu_vfb_mode_t *modes = gapu_vfb_get_modes(&nmodes);
    assert(modes != NULL && nmodes >= 6u);

    uint8_t edid[GAPU_EDID_BLOCK_SIZE];
    gapu_edid_build_vfb(edid, 0u);
    assert(gapu_edid_validate(edid, sizeof(edid)));

    uint32_t w = 0u, h = 0u;
    assert(gapu_edid_preferred_size(edid, sizeof(edid), &w, &h));
    assert(w == 3840u && h == 2160u);

    /* Corrupt checksum rejected. */
    edid[127] ^= 0x01u;
    assert(!gapu_edid_validate(edid, sizeof(edid)));
}

static void test_abi_probes(void) {
    /* 1. AmdTtlServices icmCallbacks offset cross-validation (icmRegister + icmUnregister). */
    const uint8_t icm_reg_25g[] = {
        0x55, 0x48, 0x89, 0xe5, 0x48, 0x85, 0xff, 0x74, 0x10,
        0x4d, 0x8b, 0xbf, 0x78, 0x05, 0x00, 0x00, /* mov r15, [r15+0x578] */
        0x4d, 0x85, 0xff, 0x5d, 0xc3
    };
    const uint8_t icm_unreg_25g[] = {
        0x55, 0x48, 0x89, 0xe5, 0x48, 0x85, 0xff, 0x74, 0x10,
        0x4d, 0x8b, 0xb6, 0x78, 0x05, 0x00, 0x00, /* mov r14, [r14+0x578] */
        0x4d, 0x85, 0xf6, 0x5d, 0xc3
    };
    const uint8_t icm_unreg_mismatch[] = {
        0x55, 0x48, 0x89, 0xe5, 0x48, 0x85, 0xff, 0x74, 0x10,
        0x4d, 0x8b, 0xb6, 0x80, 0x05, 0x00, 0x00, /* mov r14, [r14+0x580] */
        0x4d, 0x85, 0xf6, 0x5d, 0xc3
    };
    uint32_t off = 0u;
    assert(gapu_probe_ttl_icm_offset(icm_reg_25g, sizeof(icm_reg_25g),
                                     icm_unreg_25g, sizeof(icm_unreg_25g), &off));
    assert(off == 0x578u);
    assert(!gapu_probe_ttl_icm_offset(icm_reg_25g, sizeof(icm_reg_25g),
                                      icm_unreg_mismatch, sizeof(icm_unreg_mismatch), &off));
    assert(!gapu_probe_ttl_icm_offset(icm_reg_25g, 8u, icm_unreg_25g, sizeof(icm_unreg_25g), &off));

    /* Shifted future-macOS icmCallbacks offset (0x620). */
    const uint8_t icm_reg_future[] = {
        0x55, 0x48, 0x89, 0xe5, 0x90, 0x90, 0x90, 0x90,
        0x48, 0x8b, 0x87, 0x20, 0x06, 0x00, 0x00, 0x5d, 0xc3
    };
    const uint8_t icm_unreg_future[] = {
        0x55, 0x48, 0x89, 0xe5, 0x90, 0x90, 0x90, 0x90,
        0x48, 0x8b, 0x9f, 0x20, 0x06, 0x00, 0x00, 0x5d, 0xc3
    };
    assert(gapu_probe_ttl_icm_offset(icm_reg_future, sizeof(icm_reg_future),
                                     icm_unreg_future, sizeof(icm_unreg_future), &off));
    assert(off == 0x620u);

    /* 2. _psp_asic_type_init enum store offset (including REX.B single-store non-double-count). */
    const uint8_t psp_25g[] = {
        0x55, 0x48, 0x89, 0xe5, 0x90, 0x90, 0x90, 0x90,
        0xc7, 0x83, 0x94, 0x7d, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
        0xeb, 0x0a,
        0xc7, 0x83, 0x94, 0x7d, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
        0x5d, 0xc3
    };
    assert(gapu_probe_psp_asic_offset(psp_25g, sizeof(psp_25g), &off) && off == 0x7d94u);

    const uint8_t psp_single_rex[] = {
        0x55, 0x48, 0x89, 0xe5, 0x90, 0x90, 0x90, 0x90,
        0x41, 0xc7, 0x83, 0x00, 0x81, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
        0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x5d, 0xc3
    };
    assert(!gapu_probe_psp_asic_offset(psp_single_rex, sizeof(psp_single_rex), &off));

    const uint8_t psp_double_rex[] = {
        0x55, 0x48, 0x89, 0xe5, 0x90, 0x90, 0x90, 0x90,
        0x41, 0xc7, 0x83, 0x00, 0x81, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
        0x41, 0xc7, 0x83, 0x00, 0x81, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00,
        0x5d, 0xc3
    };
    assert(gapu_probe_psp_asic_offset(psp_double_rex, sizeof(psp_double_rex), &off) && off == 0x8100u);

    /* 2b. _psp_allocate_private_mem staging buffer offsets (mc +0xb38, cpu +0xb48 on 25G332). */
    const uint8_t psp_stage_25g[] = {
        0x55, 0x48, 0x89, 0xe5, 0x53, 0x48, 0x89, 0xfb,
        0x4c, 0x8d, 0x83, 0x38, 0x0b, 0x00, 0x00, /* lea 0xb38(%rbx), %r8 */
        0x4c, 0x8d, 0x8b, 0x48, 0x0b, 0x00, 0x00, /* lea 0xb48(%rbx), %r9 */
        0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x5b, 0x5d, 0xc3
    };
    uint32_t mc_off = 0u, cpu_off = 0u;
    assert(gapu_probe_psp_staging_offsets(psp_stage_25g, sizeof(psp_stage_25g), &mc_off, &cpu_off));
    assert(mc_off == 0xb38u && cpu_off == 0xb48u);

    const uint8_t psp_stage_future[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x54, 0x90, 0x90,
        0x4d, 0x8d, 0x8c, 0x10, 0x0d, 0x00, 0x00, /* (invalid SIB rm=4, skipped) */
        0x4d, 0x8d, 0x86, 0x00, 0x0d, 0x00, 0x00, /* lea 0xd00(%r14), %r8 */
        0x4d, 0x8d, 0x8e, 0x10, 0x0d, 0x00, 0x00, /* lea 0xd10(%r14), %r9 */
        0x90, 0x90, 0x5d, 0xc3
    };
    assert(gapu_probe_psp_staging_offsets(psp_stage_future, sizeof(psp_stage_future), &mc_off, &cpu_off));
    assert(mc_off == 0xd00u && cpu_off == 0xd10u);

    /* Reject mismatched base register, reversed offsets, or truncated input. */
    const uint8_t psp_stage_mismatch[] = {
        0x55, 0x48, 0x89, 0xe5, 0x90, 0x90, 0x90, 0x90,
        0x4c, 0x8d, 0x83, 0x38, 0x0b, 0x00, 0x00, /* lea 0xb38(%rbx), %r8 */
        0x4d, 0x8d, 0x8e, 0x48, 0x0b, 0x00, 0x00, /* lea 0xb48(%r14), %r9 (different base) */
        0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x5d, 0xc3
    };
    assert(!gapu_probe_psp_staging_offsets(psp_stage_mismatch, sizeof(psp_stage_mismatch), &mc_off, &cpu_off));
    assert(!gapu_probe_psp_staging_offsets(psp_stage_25g, 16u, &mc_off, &cpu_off));

    /* 2c. _psp_sw_init layout (25G332 ctx=0x7e50 in=0x278 out=0x10 + shifted future layout). */
    const uint8_t psp_sw_25g[80] = {
        0x55, 0x48, 0x89, 0xe5,
        0xbe, 0x50, 0x7e, 0x00, 0x00,             /* mov esi, 0x7e50 */
        0x41, 0x81, 0x3e, 0x78, 0x02, 0x00, 0x00, /* cmp dword [r14], 0x278 */
        0x75, 0x20,
        0x83, 0x3b, 0x10,                         /* cmp dword [rbx], 0x10 */
        0x75, 0x1b,
        0xba, 0x50, 0x7e, 0x00, 0x00,             /* mov edx, 0x7e50 */
        0x5d, 0xc3
    };
    gapu_psp_sw_layout_t psp_sw;
    assert(gapu_probe_psp_sw_layout(psp_sw_25g, sizeof(psp_sw_25g), &psp_sw));
    assert(psp_sw.ctx_size == 0x7e50u && psp_sw.init_in_size == 0x278u && psp_sw.init_out_size == 0x10u);
    assert(!gapu_probe_psp_sw_layout(psp_sw_25g, 32u, &psp_sw));

    const uint8_t psp_sw_future[80] = {
        0x55, 0x48, 0x89, 0xe5,
        0xbe, 0x00, 0x82, 0x00, 0x00,             /* mov esi, 0x8200 */
        0x81, 0x3f, 0x90, 0x02, 0x00, 0x00,       /* cmp dword [rdi], 0x290 */
        0x75, 0x20,
        0x41, 0x83, 0x3c, 0x20,                   /* invalid SIB rm=4, skipped */
        0x83, 0x3e, 0x18,                         /* cmp dword [rsi], 0x18 */
        0xba, 0x00, 0x82, 0x00, 0x00,             /* mov edx, 0x8200 */
        0x5d, 0xc3
    };
    assert(gapu_probe_psp_sw_layout(psp_sw_future, sizeof(psp_sw_future), &psp_sw));
    assert(psp_sw.ctx_size == 0x8200u && psp_sw.init_in_size == 0x290u && psp_sw.init_out_size == 0x18u);

    /* 2d. _psp_hw_init hwOut callback table range (+0x08..+0x120, 35 slots) + next-prologue stop. */
    uint8_t psp_hw[512];
    memset(psp_hw, 0x90, sizeof(psp_hw));
    size_t ppos = 0u;
    psp_hw[ppos++] = 0x55; psp_hw[ppos++] = 0x48; psp_hw[ppos++] = 0x89; psp_hw[ppos++] = 0xe5;
    for (uint32_t k = 0u; k < 35u; ++k) {
        uint32_t slot = 0x08u + k * 8u;
        psp_hw[ppos++] = 0x48; psp_hw[ppos++] = 0x8d; psp_hw[ppos++] = 0x05;
        wr32(psp_hw + ppos, 0x100u + k * 4u); ppos += 4u;
        if (slot < 0x80u) {
            psp_hw[ppos++] = 0x48; psp_hw[ppos++] = 0x89; psp_hw[ppos++] = 0x43;
            psp_hw[ppos++] = (uint8_t)slot;
        } else {
            psp_hw[ppos++] = 0x48; psp_hw[ppos++] = 0x89; psp_hw[ppos++] = 0x83;
            wr32(psp_hw + ppos, slot); ppos += 4u;
        }
    }
    psp_hw[ppos++] = 0x5d; psp_hw[ppos++] = 0xc3;
    /* Next function with bogus +0x1f0 store must NOT bleed into count/max_off. */
    psp_hw[ppos++] = 0x55; psp_hw[ppos++] = 0x48; psp_hw[ppos++] = 0x89; psp_hw[ppos++] = 0xe5;
    psp_hw[ppos++] = 0x48; psp_hw[ppos++] = 0x8d; psp_hw[ppos++] = 0x05; wr32(psp_hw + ppos, 0x400u); ppos += 4u;
    psp_hw[ppos++] = 0x48; psp_hw[ppos++] = 0x89; psp_hw[ppos++] = 0x83; wr32(psp_hw + ppos, 0x1f0u); ppos += 4u;
    uint32_t phw_min = 0u, phw_max = 0u, phw_cnt = 0u;
    assert(gapu_probe_psp_hw_table(psp_hw, ppos, &phw_min, &phw_max, &phw_cnt));
    assert(phw_min == 0x08u && phw_max == 0x118u && phw_cnt == 35u);
    assert(!gapu_probe_psp_hw_table(psp_hw, 48u, &phw_min, &phw_max, &phw_cnt));

    /* 3. _smu_sw_init layout (25G332 imm8 out_size AND future imm32 out_size >= 0x80). */
    const uint8_t smu_sw_25g[80] = {
        0x55, 0x48, 0x89, 0xe5,
        0xbe, 0xb0, 0x07, 0x00, 0x00,             /* mov esi, 0x7b0 */
        0x41, 0x81, 0x3e, 0xc0, 0x02, 0x00, 0x00, /* cmp dword [r14], 0x2c0 */
        0x75, 0x20,
        0x83, 0x3b, 0x50,                         /* cmp dword [rbx], 0x50 */
        0x75, 0x1b,
        0xba, 0xb0, 0x07, 0x00, 0x00,             /* mov edx, 0x7b0 */
        0x5d, 0xc3
    };
    gapu_smu_sw_layout_t smu_sw;
    assert(gapu_probe_smu_sw_layout(smu_sw_25g, sizeof(smu_sw_25g), &smu_sw));
    assert(smu_sw.ctx_size == 0x7b0u && smu_sw.init_in_size == 0x2c0u && smu_sw.init_out_size == 0x50u);

    const uint8_t smu_sw_future[80] = {
        0x55, 0x48, 0x89, 0xe5,
        0xbe, 0x40, 0x08, 0x00, 0x00,             /* mov esi, 0x840 */
        0x41, 0x81, 0x3e, 0x10, 0x03, 0x00, 0x00, /* cmp dword [r14], 0x310 */
        0x75, 0x20,
        0x81, 0x3b, 0x90, 0x00, 0x00, 0x00,       /* cmp dword [rbx], 0x90 */
        0x75, 0x18,
        0xbe, 0x40, 0x08, 0x00, 0x00,             /* mov esi, 0x840 */
        0x5d, 0xc3
    };
    assert(gapu_probe_smu_sw_layout(smu_sw_future, sizeof(smu_sw_future), &smu_sw));
    assert(smu_sw.ctx_size == 0x840u && smu_sw.init_in_size == 0x310u && smu_sw.init_out_size == 0x90u);
    assert(!gapu_probe_smu_sw_layout(smu_sw_25g, 16u, &smu_sw));

    /* 4. _smu_hw_init callback table range + stop before next function prologue. */
    uint8_t smu_hw[256];
    memset(smu_hw, 0x90, sizeof(smu_hw));
    size_t pos = 0u;
    smu_hw[pos++] = 0x55; smu_hw[pos++] = 0x48; smu_hw[pos++] = 0x89; smu_hw[pos++] = 0xe5;
    for (uint32_t k = 0u; k < 10u; ++k) {
        uint32_t slot = 0x10u + k * 8u;
        smu_hw[pos++] = 0x48; smu_hw[pos++] = 0x8d; smu_hw[pos++] = 0x05;
        wr32(smu_hw + pos, 0x100u + k * 4u); pos += 4u;
        smu_hw[pos++] = 0x48; smu_hw[pos++] = 0x89; smu_hw[pos++] = 0x43;
        smu_hw[pos++] = (uint8_t)slot;
    }
    smu_hw[pos++] = 0x5d; smu_hw[pos++] = 0xc3;
    /* Next function with bogus +0x180 store must NOT bleed into count/max_off. */
    smu_hw[pos++] = 0x55; smu_hw[pos++] = 0x48; smu_hw[pos++] = 0x89; smu_hw[pos++] = 0xe5;
    smu_hw[pos++] = 0x48; smu_hw[pos++] = 0x8d; smu_hw[pos++] = 0x05; wr32(smu_hw + pos, 0x200u); pos += 4u;
    smu_hw[pos++] = 0x48; smu_hw[pos++] = 0x89; smu_hw[pos++] = 0x83; wr32(smu_hw + pos, 0x180u); pos += 4u;
    uint32_t hw_min = 0u, hw_max = 0u, hw_cnt = 0u;
    assert(gapu_probe_smu_hw_table(smu_hw, pos, &hw_min, &hw_max, &hw_cnt));
    assert(hw_min == 0x10u && hw_max == 0x58u && hw_cnt == 10u);
    assert(!gapu_probe_smu_hw_table(smu_hw, 32u, &hw_min, &hw_max, &hw_cnt));

    /* 5. _ipconfig_get_ip_discovery_info layout (25G332 + shifted lea/add r64). */
    const uint8_t ipcfg_25g[] = {
        0x55, 0x48, 0x89, 0xe5,
        0x8b, 0x4f, 0x1c,                         /* mov ecx, [rdi+0x1c] */
        0x48, 0x89, 0xf8,
        0x48, 0x83, 0xc0, 0x20,                   /* add rax, 0x20 */
        0x48, 0x05, 0x60, 0x02, 0x00, 0x00,       /* add rax, 0x260 */
        0x5d, 0xc3, 0x90, 0x90
    };
    gapu_ipconfig_layout_t ipcfg;
    assert(gapu_probe_ipconfig_layout(ipcfg_25g, sizeof(ipcfg_25g), &ipcfg));
    assert(ipcfg.num_slots_off == 0x1cu && ipcfg.array_start_off == 0x20u && ipcfg.slot_stride == 0x260u);

    const uint8_t ipcfg_future[] = {
        0x55, 0x48, 0x89, 0xe5,
        0x8b, 0x4f, 0x24,                         /* mov ecx, [rdi+0x24] */
        0x48, 0x8d, 0x47, 0x28,                   /* lea rax, [rdi+0x28] */
        0x48, 0x81, 0xc3, 0x80, 0x02, 0x00, 0x00, /* add rbx, 0x280 */
        0x5d, 0xc3, 0x90, 0x90, 0x90, 0x90
    };
    assert(gapu_probe_ipconfig_layout(ipcfg_future, sizeof(ipcfg_future), &ipcfg));
    assert(ipcfg.num_slots_off == 0x24u && ipcfg.array_start_off == 0x28u && ipcfg.slot_stride == 0x280u);
    assert(!gapu_probe_ipconfig_layout(ipcfg_25g, 10u, &ipcfg));

    /* 6. _vm_10_1_get_uma_physical_fb_offset store after shlq $24, %rax. */
    const uint8_t vm_fb_25g[] = {
        0x55, 0x48, 0x89, 0xe5, 0x25, 0xff, 0xff, 0xff, 0x00,
        0x48, 0xc1, 0xe0, 0x18,                   /* shl rax, 24 */
        0x48, 0x89, 0x83, 0x10, 0x02, 0x00, 0x00, /* mov [rbx+0x210], rax */
        0x5d, 0xc3
    };
    assert(gapu_probe_vm_fb_offset(vm_fb_25g, sizeof(vm_fb_25g), &off) && off == 0x210u);
    const uint8_t vm_fb_future[] = {
        0x55, 0x48, 0x89, 0xe5, 0x90, 0x90, 0x90, 0x90,
        0x48, 0xc1, 0xe0, 0x18,
        0x49, 0x89, 0x86, 0x48, 0x02, 0x00, 0x00, /* mov [r14+0x248], rax */
        0x5d, 0xc3
    };
    assert(gapu_probe_vm_fb_offset(vm_fb_future, sizeof(vm_fb_future), &off) && off == 0x248u);
    assert(!gapu_probe_vm_fb_offset(ipcfg_25g, sizeof(ipcfg_25g), &off));

    /* 7. AMDHWMemory::initVRAMInfo (including r8..r10 REX.R variant). */
    const uint8_t hwmem_future[64] = {
        0x55, 0x48, 0x89, 0xe5,
        0x48, 0x8b, 0x7f, 0x18,                   /* mov rdi, [rdi+0x18] (hw_iface) */
        0x90, 0x90, 0x90, 0x90,
        0x4c, 0x8b, 0x45, 0xa8,                   /* mov r8, [rbp-0x58] (S) */
        0x4c, 0x89, 0x43, 0x60,                   /* mov [rbx+0x60], r8 (mc_base) */
        0x4c, 0x8b, 0x4d, 0xb0,                   /* mov r9, [rbp-0x50] (S+8) */
        0x4c, 0x89, 0x4b, 0x50,                   /* mov [rbx+0x50], r9 (total) */
        0x4c, 0x8b, 0x55, 0xb8,                   /* mov r10, [rbp-0x48] (S+16) */
        0x4c, 0x89, 0x53, 0x58,                   /* mov [rbx+0x58], r10 (visible) */
        0x5d, 0xc3
    };
    gapu_hwmem_vram_layout_t hwmem;
    assert(gapu_probe_hwmem_vram_layout(hwmem_future, sizeof(hwmem_future), &hwmem));
    assert(hwmem.hw_iface_off == 0x18u && hwmem.mc_base_off == 0x60u &&
           hwmem.total_off == 0x50u && hwmem.visible_off == 0x58u);
    assert(!gapu_probe_hwmem_vram_layout(hwmem_future, 24u, &hwmem));

    /* 8. AMDAccelVidMemory::getPhysicalSegment layout. */
    const uint8_t vidmem_future[48] = {
        0x55, 0x48, 0x89, 0xe5, 0x90, 0x90, 0x90, 0x90,
        0x4c, 0x8b, 0x6f, 0x48,                   /* mov r13, [rdi+0x48] (size_off) */
        0x90, 0x90, 0x90, 0x90,
        0x49, 0x8b, 0xbf, 0x38, 0x01, 0x00, 0x00, /* mov rdi, [r15+0x138] (hw_mem_off) */
        0x49, 0x8d, 0xb7, 0x40, 0x01, 0x00, 0x00, /* lea rsi, [r15+0x140] (+8) */
        0x5d, 0xc3
    };
    gapu_vidmem_layout_t vidmem;
    assert(gapu_probe_vidmem_layout(vidmem_future, sizeof(vidmem_future), &vidmem));
    assert(vidmem.size_off == 0x48u && vidmem.hw_mem_off == 0x138u);
    assert(!gapu_probe_vidmem_layout(vidmem_future, 16u, &vidmem));

    /* 9. Sequoia (macOS 15.x) shifted ABI probe matrix. */
    const uint8_t icm_reg_seq[] = {
        0x55, 0x48, 0x89, 0xe5, 0x90, 0x90, 0x90, 0x90,
        0x48, 0x8b, 0x87, 0x40, 0x05, 0x00, 0x00, 0x5d, 0xc3
    };
    const uint8_t icm_unreg_seq[] = {
        0x55, 0x48, 0x89, 0xe5, 0x90, 0x90, 0x90, 0x90,
        0x48, 0x8b, 0x9f, 0x40, 0x05, 0x00, 0x00, 0x5d, 0xc3
    };
    assert(gapu_probe_ttl_icm_offset(icm_reg_seq, sizeof(icm_reg_seq),
                                     icm_unreg_seq, sizeof(icm_unreg_seq), &off) && off == 0x540u);

    const uint8_t psp_seq[] = {
        0x55, 0x48, 0x89, 0xe5, 0x90, 0x90, 0x90, 0x90,
        0xc7, 0x83, 0x80, 0x7c, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
        0xeb, 0x0a,
        0xc7, 0x83, 0x80, 0x7c, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00,
        0x5d, 0xc3
    };
    assert(gapu_probe_psp_asic_offset(psp_seq, sizeof(psp_seq), &off) && off == 0x7c80u);

    const uint8_t smu_sw_seq[80] = {
        0x55, 0x48, 0x89, 0xe5,
        0xbe, 0x60, 0x07, 0x00, 0x00,             /* mov esi, 0x760 */
        0x41, 0x81, 0x3e, 0xa0, 0x02, 0x00, 0x00, /* cmp dword [r14], 0x2a0 */
        0x75, 0x20,
        0x83, 0x3b, 0x48,                         /* cmp dword [rbx], 0x48 */
        0x75, 0x1b,
        0xba, 0x60, 0x07, 0x00, 0x00,
        0x5d, 0xc3
    };
    assert(gapu_probe_smu_sw_layout(smu_sw_seq, sizeof(smu_sw_seq), &smu_sw));
    assert(smu_sw.ctx_size == 0x760u && smu_sw.init_in_size == 0x2a0u && smu_sw.init_out_size == 0x48u);

    const uint8_t ipcfg_seq[] = {
        0x55, 0x48, 0x89, 0xe5,
        0x8b, 0x4f, 0x18,
        0x48, 0x83, 0xc0, 0x20,
        0x48, 0x05, 0x50, 0x02, 0x00, 0x00,
        0x5d, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90
    };
    assert(gapu_probe_ipconfig_layout(ipcfg_seq, sizeof(ipcfg_seq), &ipcfg));
    assert(ipcfg.num_slots_off == 0x18u && ipcfg.array_start_off == 0x20u && ipcfg.slot_stride == 0x250u);

    const uint8_t vm_fb_seq[] = {
        0x55, 0x48, 0x89, 0xe5, 0x90, 0x90, 0x90, 0x90,
        0x48, 0xc1, 0xe0, 0x18,
        0x48, 0x89, 0x83, 0xf8, 0x01, 0x00, 0x00,
        0x5d, 0xc3
    };
    assert(gapu_probe_vm_fb_offset(vm_fb_seq, sizeof(vm_fb_seq), &off) && off == 0x1f8u);

    const uint8_t hwmem_seq[64] = {
        0x55, 0x48, 0x89, 0xe5,
        0x48, 0x8b, 0x7f, 0x10,                   /* hw_iface +0x10 */
        0x90, 0x90, 0x90, 0x90,
        0x48, 0x8b, 0x45, 0xa8,                   /* mc_base */
        0x48, 0x89, 0x43, 0x58,
        0x48, 0x8b, 0x4d, 0xb0,                   /* total */
        0x48, 0x89, 0x4b, 0x48,
        0x48, 0x8b, 0x55, 0xb8,                   /* visible */
        0x48, 0x89, 0x53, 0x50,
        0x5d, 0xc3
    };
    assert(gapu_probe_hwmem_vram_layout(hwmem_seq, sizeof(hwmem_seq), &hwmem));
    assert(hwmem.hw_iface_off == 0x10u && hwmem.total_off == 0x48u &&
           hwmem.visible_off == 0x50u && hwmem.mc_base_off == 0x58u);

    const uint8_t vidmem_seq[48] = {
        0x55, 0x48, 0x89, 0xe5, 0x90, 0x90, 0x90, 0x90,
        0x4c, 0x8b, 0x6f, 0x40,                   /* size_off +0x40 */
        0x90, 0x90, 0x90, 0x90,
        0x49, 0x8b, 0xbf, 0x20, 0x01, 0x00, 0x00, /* hw_mem_off +0x120 */
        0x49, 0x8d, 0xb7, 0x28, 0x01, 0x00, 0x00,
        0x5d, 0xc3
    };
    assert(gapu_probe_vidmem_layout(vidmem_seq, sizeof(vidmem_seq), &vidmem));
    assert(vidmem.size_off == 0x40u && vidmem.hw_mem_off == 0x120u);
}

static void wr64(uint8_t *p, uint64_t v) {
    wr32(p, (uint32_t)(v & 0xFFFFFFFFu));
    wr32(p + 4u, (uint32_t)(v >> 32));
}

static void test_ih52_icm(void) {
    uint32_t byte_off = 0u;
    assert(gapu_ih52_reg_byte_offset(0x1000u, GAPU_REG_IH_RB_WPTR, &byte_off));
    assert(byte_off == (0x1000u + GAPU_REG_IH_RB_WPTR) * 4u);
    assert(!gapu_ih52_reg_byte_offset(0x50000000u, 0x00000001u, &byte_off)); /* byte overflow */

    uint32_t lo = 0u, hi = 0u;
    assert(gapu_ih52_encode_ring_base(0x00000ABCDE123400ULL, &lo, &hi));
    assert(lo == 0xBCDE1234u && hi == 0x0000000Au);
    assert(!gapu_ih52_encode_ring_base(0x0000000012345678ULL, &lo, &hi)); /* misaligned */
    assert(!gapu_ih52_encode_ring_base(0x0000100000000000ULL, &lo, &hi)); /* >= 44-bit */

    uint32_t cntl = 0u;
    assert(gapu_ih52_build_rb_cntl(GAPU_IH52_RING_SIZE_DEFAULT, true, true, true, &cntl));
    assert((cntl & GAPU_IH_RB_CNTL_ENABLE) != 0u);
    assert((cntl & GAPU_IH_RB_CNTL_ENABLE_INTR) != 0u);
    assert((cntl & GAPU_IH_RB_CNTL_WPTR_WRITEBACK_ENABLE) != 0u);
    assert(!gapu_ih52_build_rb_cntl(65535u, true, true, false, &cntl)); /* non-power-of-two */
    assert(!gapu_ih52_build_rb_cntl(128u, true, true, false, &cntl));   /* below min */

    /* Decode 32-byte IV entry for SDMA0 ring 0 trap. */
    uint32_t dw[8];
    memset(dw, 0, sizeof(dw));
    dw[0] = (uint32_t)GAPU_IH_CLIENT_SDMA0 |
            ((uint32_t)GAPU_IH_SRC_SDMA_TRAP << 8) |
            (0u << 16) |
            (2u << 24) |
            (1u << 28);
    dw[1] = 0x11223344u;
    dw[2] = 0x0055ABCDu; /* ts_hi = 0xABCD, pasid = 0x0055 */
    dw[3] = 0x12345678u;
    dw[4] = 0xCAFE0001u;
    dw[5] = 0xCAFE0002u;
    dw[6] = 0xCAFE0003u;
    dw[7] = 0xCAFE0004u;

    gapu_ih52_iv_t iv;
    assert(gapu_ih52_decode_iv(dw, &iv));
    assert(iv.client_id == GAPU_IH_CLIENT_SDMA0 && iv.src_id == GAPU_IH_SRC_SDMA_TRAP);
    assert(iv.ring_id == 0u && iv.vmid == 2u && iv.vmid_src == 1u && iv.pasid == 0x55u);
    assert(iv.timestamp == 0x0000ABCD11223344ULL);
    assert(iv.src_data[0] == 0xCAFE0001u && iv.src_data[3] == 0xCAFE0004u);

    uint8_t raw[GAPU_IH52_IV_BYTES];
    for (size_t i = 0u; i < 8u; ++i) {
        wr32(raw + i * 4u, dw[i]);
    }
    gapu_ih52_iv_t iv_b;
    assert(gapu_ih52_decode_iv_bytes(raw, &iv_b));
    assert(memcmp(&iv, &iv_b, sizeof(iv)) == 0);

    uint32_t apple_ids[2] = {0u, 0u};
    size_t n_ids = gapu_ih52_iv_to_apple_irqs(&iv, apple_ids);
    assert(n_ids >= 1u);
    assert(apple_ids[0] == GAPU_APPLE_IRQ_SDMA0_TRAP_GFX || apple_ids[0] == GAPU_APPLE_IRQ_SDMA0_TRAP);

    /* Reverse lookup & CP EOP / VCN / VM fault routing. */
    uint8_t cid = 0u, sid = 0u;
    assert(gapu_ih52_apple_irq_to_hw(GAPU_APPLE_IRQ_CP_EOP_RING0, &cid, &sid));
    assert(cid == GAPU_IH_CLIENT_GRBM_CP && sid == GAPU_IH_SRC_CP_EOP);
    assert(gapu_ih52_apple_irq_to_hw(GAPU_APPLE_IRQ_UVD_TRAP, &cid, &sid));
    assert(cid == GAPU_IH_CLIENT_VCN && sid == GAPU_IH_SRC_VCN_UVD_TRAP);
    assert(!gapu_ih52_apple_irq_to_hw(0x12345678u, &cid, &sid));

    /* DCN VBL & HPD extraction. */
    memset(&iv, 0, sizeof(iv));
    iv.client_id = GAPU_IH_CLIENT_DCE;
    iv.src_id = GAPU_IH_SRC_DC_D2_VBLANK;
    uint32_t head = 99u;
    assert(gapu_ih52_iv_to_vbl_head(&iv, &head) && head == 1u);

    iv.src_id = GAPU_IH_SRC_DC_HPD;
    iv.src_data[0] = 2u;
    uint32_t hpd = 99u;
    assert(gapu_ih52_iv_to_hpd_index(&iv, &hpd) && hpd == 2u);

    size_t rcnt = 0u;
    const gapu_ih52_route_entry_t *rt = gapu_ih52_route_table(&rcnt);
    assert(rt != NULL && rcnt >= 20u);
}

static void test_macho_and_dyld_scanner(void) {
    /* Synthetic 64-bit x86_64 Mach-O header + LC_SEGMENT_64("__TEXT"). */
    uint8_t mh[256];
    memset(mh, 0, sizeof(mh));
    wr32(mh + 0u, GAPU_MH_MAGIC_64);
    wr32(mh + 4u, GAPU_CPU_TYPE_X86_64);
    wr32(mh + 12u, 6u);  /* MH_DYLIB */
    wr32(mh + 16u, 1u);  /* ncmds */
    wr32(mh + 20u, GAPU_SEG64_CMD_SIZE);

    uint8_t *lc = mh + GAPU_MACHO_HEADER64_SIZE;
    wr32(lc + 0u, GAPU_LC_SEGMENT_64);
    wr32(lc + 4u, GAPU_SEG64_CMD_SIZE);
    memcpy(lc + 8u, "__TEXT", 6u);
    wr64(lc + 24u, 0x00007FFB110D4000ULL); /* vmaddr */
    wr64(lc + 32u, 0x00000000004E8570ULL); /* vmsize */
    wr64(lc + 40u, 0ULL);                  /* fileoff */
    wr64(lc + 48u, 0x00000000004E8570ULL); /* filesize */

    uint32_t ncmds = 0u, sizeofcmds = 0u;
    size_t total_hdr = 0u;
    assert(gapu_macho64_parse_header(mh, GAPU_MACHO_HEADER64_SIZE, &ncmds, &sizeofcmds, &total_hdr));
    assert(ncmds == 1u && sizeofcmds == GAPU_SEG64_CMD_SIZE && total_hdr == GAPU_MACHO_HEADER64_SIZE + GAPU_SEG64_CMD_SIZE);

    gapu_macho_text_bounds_t bounds;
    const uint64_t load_addr = 0x00007FFB11104000ULL;
    assert(gapu_macho64_find_text_segment(mh, sizeof(mh), load_addr, &bounds));
    assert(bounds.text_vmaddr == 0x00007FFB110D4000ULL);
    assert(bounds.text_vmsize == 0x4E8570ULL);
    assert(bounds.slide == 0x30000LL);
    assert(bounds.text_runtime_va == load_addr);
    assert(bounds.text_runtime_end == load_addr + 0x4E8570ULL);

    /* Reject overflow load_addr + vmsize, bad magic, and truncated buffer. */
    assert(!gapu_macho64_find_text_segment(mh, sizeof(mh), UINT64_MAX - 0x100ULL, &bounds));
    assert(!gapu_macho64_find_text_segment(mh, 40u, load_addr, &bounds));
    mh[0] ^= 0xFFu;
    assert(!gapu_macho64_parse_header(mh, GAPU_MACHO_HEADER64_SIZE, &ncmds, &sizeofcmds, &total_hdr));

    /* dyld_all_image_infos + dyld_image_info parsing. */
    uint8_t dyld_hdr[24];
    memset(dyld_hdr, 0, sizeof(dyld_hdr));
    wr32(dyld_hdr + 0u, 17u); /* version */
    wr32(dyld_hdr + 4u, 2u);  /* infoArrayCount */
    wr64(dyld_hdr + 8u, 0x00007FF812340000ULL);
    gapu_dyld_infos_header_t dh;
    assert(gapu_dyld_parse_all_image_infos(dyld_hdr, sizeof(dyld_hdr), &dh));
    assert(dh.version == 17u && dh.info_array_count == 2u && dh.info_array_addr == 0x00007FF812340000ULL);

    /* Reject invalid zero address with count > 0 and absurd count. */
    wr64(dyld_hdr + 8u, 0ULL);
    assert(!gapu_dyld_parse_all_image_infos(dyld_hdr, sizeof(dyld_hdr), &dh));
    wr64(dyld_hdr + 8u, 0x10000ULL);
    wr32(dyld_hdr + 4u, GAPU_DYLD_MAX_IMAGES + 1u);
    assert(!gapu_dyld_parse_all_image_infos(dyld_hdr, sizeof(dyld_hdr), &dh));

    uint8_t entries[GAPU_DYLD_IMAGE_INFO_SIZE * 2u];
    memset(entries, 0, sizeof(entries));
    wr64(entries + GAPU_DYLD_IMAGE_INFO_SIZE + 0u, 0x7FFB10B00000ULL);
    wr64(entries + GAPU_DYLD_IMAGE_INFO_SIZE + 8u, 0x7FFB10B00100ULL);
    gapu_dyld_image_entry_t ent;
    assert(gapu_dyld_parse_image_entry(entries, sizeof(entries), 1u, &ent));
    assert(ent.image_load_address == 0x7FFB10B00000ULL && ent.image_file_path_addr == 0x7FFB10B00100ULL);
    assert(!gapu_dyld_parse_image_entry(entries, sizeof(entries), 2u, &ent));

    /* Path matcher component-boundary tests. */
    assert(gapu_umd_match_image_path("/System/Library/Extensions/AMDRadeonX6000GLDriver.bundle/Contents/MacOS/AMDRadeonX6000GLDriver", 128u) == GAPU_UMD_IMAGE_GL);
    assert(gapu_umd_match_image_path("/System/Library/Extensions/AMDRadeonX6000MTLDriver.bundle/Contents/MacOS/AMDRadeonX6000MTLDriver", 128u) == GAPU_UMD_IMAGE_MTL);
    assert(gapu_umd_match_image_path("/System/Library/Extensions/AMDRadeonVADriver2.bundle/Contents/MacOS/AMDRadeonVADriver2", 128u) == GAPU_UMD_IMAGE_VA2);
    assert(gapu_umd_match_image_path("AMDRadeonVADriver2", 32u) == GAPU_UMD_IMAGE_VA2);
    assert(gapu_umd_match_image_path("/tmp/FakeAMDRadeonX6000GLDriver", 64u) == GAPU_UMD_IMAGE_NONE);
    assert(gapu_umd_match_image_path("/tmp/AMDRadeonX6000GLDriver2", 64u) == GAPU_UMD_IMAGE_NONE);
}

static void fix_edid_block_checksum(uint8_t blk[128]) {
    uint8_t sum = 0u;
    for (size_t i = 0u; i < 127u; ++i) {
        sum = (uint8_t)(sum + blk[i]);
    }
    blk[127] = (uint8_t)(0u - sum);
}

static void test_dcn_core(void) {
    /* Register offset helpers & strides. */
    uint32_t boff = 0u;
    assert(gapu_dcn_reg_byte_offset(0x40u, GAPU_DCN_REG_OTG0_CONTROL, &boff));
    assert(boff == (0x40u + GAPU_DCN_REG_OTG0_CONTROL) * 4u);
    assert(gapu_dcn_otg_reg(1u, GAPU_DCN_REG_OTG0_CONTROL) == GAPU_DCN_REG_OTG1_CONTROL);
    assert(gapu_dcn_hubp_reg(1u, GAPU_DCN_REG_HUBP0_PRIMARY_SURF_ADDR) == GAPU_DCN_REG_HUBP0_PRIMARY_SURF_ADDR + GAPU_DCN_HUBP_STRIDE);
    assert(gapu_dcn_dpp_reg(1u, GAPU_DCN_REG_CM0_GAMCOR_CONTROL) == GAPU_DCN_REG_CM0_GAMCOR_CONTROL + GAPU_DCN_DPP_STRIDE);
    assert(gapu_dcn_aux_reg(1u, GAPU_DCN_REG_DP_AUX0_CONTROL) == GAPU_DCN_REG_DP_AUX0_CONTROL + GAPU_DCN_AUX_STRIDE);
    assert(gapu_dcn_hpd_reg(1u) == GAPU_DCN_REG_HPD0_INT_STATUS + GAPU_DCN_HPD_STRIDE);
    assert(gapu_dcn_bl_reg(1u, GAPU_DCN_REG_BL0_PWM_CNTL) == GAPU_DCN_REG_BL0_PWM_CNTL + GAPU_DCN_BL_STRIDE);
    assert(gapu_dcn_dig_reg(1u, GAPU_DCN_REG_DIG0_FE_CNTL) == GAPU_DCN_REG_DIG0_FE_CNTL + GAPU_DCN_DIG_STRIDE);
    assert(gapu_dcn_dsc_reg(1u, GAPU_DCN_REG_DSC_TOP0_CONTROL) == GAPU_DCN_REG_DSC_TOP0_CONTROL + GAPU_DCN_DSC_STRIDE);
    assert(gapu_dcn_az_reg(1u, GAPU_DCN_REG_AZ_EP0_INDEX) == GAPU_DCN_REG_AZ_EP0_INDEX + GAPU_DCN_AZ_STRIDE);

    /* HUBP surface math + lower-UMA scanout bounds. */
    gapu_dcn_hubp_surface_t surf;
    assert(gapu_dcn_calc_hubp_surface(0x000000F400200000ULL, 1920u, 1080u, 4u,
                                      GAPU_DCN_SURF_FMT_ARGB8888, GAPU_DCN_TILE_LINEAR, 0u, &surf));
    assert(surf.aligned_bytes_per_row >= 1920u * 4u);
    assert((surf.aligned_bytes_per_row % GAPU_DCN_SURFACE_ALIGN_BYTES) == 0u);
    assert(surf.addr_lo == 0x00200000u && surf.addr_hi == 0x000000F4u);
    assert(!gapu_dcn_calc_hubp_surface(GAPU_DCN_DMA_ADDR_LIMIT, 1920u, 1080u, 4u,
                                       GAPU_DCN_SURF_FMT_ARGB8888, GAPU_DCN_TILE_LINEAR, 0u, &surf));
    assert(!gapu_dcn_calc_hubp_surface(0x000000F400200004ULL, 1920u, 1080u, 4u,
                                       GAPU_DCN_SURF_FMT_ARGB8888, GAPU_DCN_TILE_LINEAR, 0u, &surf));

    const uint64_t uma_base = 0x000000F400000000ULL;
    const uint64_t uma_512m = 512ULL << 20;
    assert(gapu_dcn_is_mc_addr_in_lower_uma(uma_base + 0x200000ULL, surf.surface_bytes, uma_base, uma_512m));
    assert(!gapu_dcn_is_mc_addr_in_lower_uma(uma_base + uma_512m, surf.surface_bytes, uma_base, uma_512m));
    assert(!gapu_dcn_is_mc_addr_in_lower_uma(uma_base + uma_512m - 4096ULL, 8192ULL, uma_base, uma_512m));

    /* DPP scaler bypass vs upscale & scaling eligibility. */
    gapu_dcn_dpp_scaler_t scl;
    assert(gapu_dcn_calc_dpp_scaler(3840u, 2160u, 3840u, 2160u, true, &scl) && scl.bypass);
    assert(gapu_dcn_calc_dpp_scaler(1920u, 1080u, 3840u, 2160u, true, &scl) && !scl.bypass);
    assert(scl.horz_ratio_reg > 0u && scl.vert_ratio_reg > 0u);
    assert(gapu_dcn_can_use_dpp_scaling(1920u, 1080u, 60u, 3840u, 2160u, 60u));
    assert(!gapu_dcn_can_use_dpp_scaling(1920u, 1080u, 120u, 3840u, 2160u, 60u));

    /* OTG timing encode/decode round-trip. */
    gapu_dcn_timing_t t1080;
    memset(&t1080, 0, sizeof(t1080));
    t1080.h_active = 1920u; t1080.h_front_porch = 88u; t1080.h_sync_width = 44u; t1080.h_back_porch = 148u;
    t1080.v_active = 1080u; t1080.v_front_porch = 4u;  t1080.v_sync_width = 5u;  t1080.v_back_porch = 36u;
    t1080.pixel_clock_khz = 148500u; t1080.refresh_hz = 60u;
    t1080.h_sync_positive = true; t1080.v_sync_positive = true;

    gapu_dcn_otg_regs_t otg_regs;
    assert(gapu_dcn_calc_otg_timing(&t1080, &otg_regs));
    gapu_dcn_timing_t t_dec;
    assert(gapu_dcn_decode_otg_timing(&otg_regs, &t_dec));
    assert(t_dec.h_active == 1920u && t_dec.v_active == 1080u);
    assert(t_dec.h_front_porch == 88u && t_dec.h_sync_width == 44u && t_dec.h_back_porch == 148u);
    assert(t_dec.v_front_porch == 4u && t_dec.v_sync_width == 5u && t_dec.v_back_porch == 36u);

    /* Real MIT dmub_cmd.h VBIOS SET_PIXEL_CLOCK packet, DMCUB CW translation, & HPD helpers. */
    gapu_dmcub_cmd_t dm_cmd;
    assert(gapu_dcn_build_dmcub_pclk_cmd(0u, 0u, 1u, GAPU_ATOM_ENCODER_MODE_HDMI, 148500u,
                                         8u, GAPU_ATOM_PCLK_V7_MISC_FORCE_PROG_PPLL, &dm_cmd));
    assert(dm_cmd.vbios_pclk.header.type == GAPU_DMUB_CMD_TYPE_VBIOS);
    assert(dm_cmd.vbios_pclk.header.type == 128u);
    assert(dm_cmd.vbios_pclk.header.sub_type == GAPU_DMUB_VBIOS_SET_PIXEL_CLOCK);
    assert(dm_cmd.vbios_pclk.header.sub_type == 2u);
    assert(dm_cmd.vbios_pclk.header.flags == 0u);
    assert(dm_cmd.vbios_pclk.header.payload_bytes == sizeof(gapu_atom_set_pixel_clock_v1_7_t));
    assert(dm_cmd.vbios_pclk.set_pixel_clock.pixclk_100hz == 1485000u);
    assert(dm_cmd.vbios_pclk.set_pixel_clock.crtc_id == 0u);
    assert(dm_cmd.vbios_pclk.set_pixel_clock.encoder_mode == GAPU_ATOM_ENCODER_MODE_HDMI);
    assert(dm_cmd.vbios_pclk.set_pixel_clock.deep_color_ratio == GAPU_ATOM_PCLK_V7_DC_RATIO_DIS);
    assert(gapu_dcn_build_dmcub_pclk_cmd(1u, 1u, 2u, GAPU_ATOM_ENCODER_MODE_DP, 594000u,
                                         10u, 0u, &dm_cmd));
    assert(dm_cmd.vbios_pclk.set_pixel_clock.deep_color_ratio == GAPU_ATOM_PCLK_V7_DC_RATIO_5_4);
    assert(!gapu_dcn_build_dmcub_pclk_cmd(0u, 0u, 1u, GAPU_ATOM_ENCODER_MODE_DP, 148500u,
                                          6u, 0u, &dm_cmd)); /* invalid bpc */
    assert(!gapu_dcn_build_dmcub_pclk_cmd(2u, 0u, 1u, GAPU_ATOM_ENCODER_MODE_DP, 148500u,
                                          8u, 0u, &dm_cmd)); /* invalid crtc_id */

    /* DMCUB CW register offsets, Region3 CW translation, Region4 fallback, Inbox1 validator. */
    assert(gapu_dcn_dmcub_cw_base_reg(3u) == GAPU_DCN_REG_DMCUB_REGION3_CW0_BASE + 3u);
    assert(gapu_dcn_dmcub_cw_top_reg(3u) == GAPU_DCN_REG_DMCUB_REGION3_CW0_TOP + 3u);
    assert(gapu_dcn_dmcub_cw_offset_reg(3u) == GAPU_DCN_REG_DMCUB_REGION3_CW0_OFFSET + 6u);
    assert(gapu_dcn_dmcub_cw_offset_hi_reg(3u) == GAPU_DCN_REG_DMCUB_REGION3_CW0_OFFSET_HI + 6u);
    assert(GAPU_DCN_DMCUB_CNTL_ENABLE_MASK == 0x00010000u);

    gapu_dmcub_hw_state_t dmcub_hw;
    memset(&dmcub_hw, 0, sizeof(dmcub_hw));
    dmcub_hw.cntl        = GAPU_DCN_DMCUB_CNTL_ENABLE_MASK;
    dmcub_hw.cntl2       = 0u;
    dmcub_hw.inbox1_base = GAPU_DCN_DMCUB_REGION3_PREFIX | 0x00100000u;
    dmcub_hw.inbox1_size = 4096u;
    dmcub_hw.inbox1_wptr = 128u;
    dmcub_hw.inbox1_rptr = 128u;
    dmcub_hw.cw[2].base_address = 0x00100000u;
    dmcub_hw.cw[2].top_address  = GAPU_DCN_DMCUB_CW_ENABLE_MASK | 0x001FFFFFu;
    dmcub_hw.cw[2].offset_lo    = 0x01000000u;
    dmcub_hw.cw[2].offset_hi    = 0x000000F4u;

    uint64_t cw_mc = 0ULL;
    uint8_t  cw_idx = 0xFFu;
    assert(gapu_dcn_dmcub_translate_cw_to_mc(dmcub_hw.cw, dmcub_hw.inbox1_base, 4096u, &cw_mc, &cw_idx));
    assert(cw_idx == 2u && cw_mc == uma_base + 0x01000000ULL);
    assert(!gapu_dcn_dmcub_translate_cw_to_mc(dmcub_hw.cw, GAPU_DCN_DMCUB_REGION4_PREFIX | 0x1000u,
                                              4096u, &cw_mc, &cw_idx));

    gapu_dmcub_inbox1_info_t ib1_info;
    assert(gapu_dcn_dmcub_validate_inbox1(&dmcub_hw, uma_base, uma_512m, &ib1_info));
    assert(ib1_info.valid && !ib1_info.mapped_via_region4 && ib1_info.cw_index == 2u);
    assert(ib1_info.inbox1_mc_base == uma_base + 0x01000000ULL);
    assert(gapu_dcn_dmcub_next_wptr(4032u, 4096u) == 0u); /* wraparound */
    assert(gapu_dcn_dmcub_next_wptr(64u, 4096u) == 128u);

    /* Fail closed when DMCUB_CNTL bit 16 = 0 (bit 0 alone must NOT pass). */
    dmcub_hw.cntl = 0x00000001u;
    assert(!gapu_dcn_dmcub_validate_inbox1(&dmcub_hw, uma_base, uma_512m, &ib1_info));
    dmcub_hw.cntl  = GAPU_DCN_DMCUB_CNTL_ENABLE_MASK;
    dmcub_hw.cntl2 = GAPU_DCN_DMCUB_CNTL2_SOFT_RESET_MASK;
    assert(!gapu_dcn_dmcub_validate_inbox1(&dmcub_hw, uma_base, uma_512m, &ib1_info));
    dmcub_hw.cntl2 = 0u;

    /* Region 4 fallback validation. */
    dmcub_hw.inbox1_base    = GAPU_DCN_DMCUB_REGION4_PREFIX | 0x00002000u;
    dmcub_hw.region4_top    = GAPU_DCN_DMCUB_CW_ENABLE_MASK | 0x000FFFFFu;
    dmcub_hw.region4_off_lo = 0x02000000u;
    dmcub_hw.region4_off_hi = 0x000000F4u;
    assert(gapu_dcn_dmcub_validate_inbox1(&dmcub_hw, uma_base, uma_512m, &ib1_info));
    assert(ib1_info.valid && ib1_info.mapped_via_region4 && ib1_info.cw_index == 0xFFu);
    assert(ib1_info.inbox1_mc_base == uma_base + 0x02002000ULL);

    /* DCN HPD register offsets, status parser, ack polarity flip, IV decode, & debounce. */
    assert(gapu_dcn_hpd_ctrl_reg(1u) == GAPU_DCN_REG_HPD0_INT_CONTROL + GAPU_DCN_HPD_STRIDE);
    assert(gapu_dcn_hpd_pin_ctrl_reg(1u) == GAPU_DCN_REG_HPD0_CONTROL + GAPU_DCN_HPD_STRIDE);

    gapu_dcn_hpd_status_t hst;
    assert(!gapu_dcn_hpd_parse_status(0xFFFFFFFFu, &hst));
    assert(gapu_dcn_hpd_parse_status(GAPU_DCN_HPD_INT_STATUS_MASK | GAPU_DCN_HPD_SENSE_MASK, &hst));
    assert(hst.valid && hst.int_pending && hst.sense && hst.connected && !hst.rx_pending);

    uint32_t ack_conn = gapu_dcn_hpd_ack_control_value(GAPU_DCN_HPD_INT_EN_MASK | GAPU_DCN_HPD_INT_POLARITY_MASK,
                                                       true, false, true);
    assert((ack_conn & GAPU_DCN_HPD_INT_ACK_MASK) != 0u);
    assert((ack_conn & GAPU_DCN_HPD_INT_POLARITY_MASK) == 0u); /* armed for disconnect */
    uint32_t ack_disc = gapu_dcn_hpd_ack_control_value(GAPU_DCN_HPD_INT_EN_MASK, true, true, false);
    assert((ack_disc & GAPU_DCN_HPD_INT_POLARITY_MASK) != 0u); /* armed for connect */
    assert((ack_disc & GAPU_DCN_HPD_RX_INT_ACK_MASK) != 0u);

    uint32_t hpd_idx = 99u;
    bool is_rx = true;
    assert(gapu_dcn_hpd_decode_iv(GAPU_DCN_IH_CLIENT_DCE, GAPU_DCN_IH_SRC_DC_HPD, 1u, &hpd_idx, &is_rx));
    assert(hpd_idx == 1u && !is_rx);
    assert(gapu_dcn_hpd_decode_iv(GAPU_DCN_IH_CLIENT_DCE, GAPU_DCN_IH_SRC_DC_HPD, 7u, &hpd_idx, &is_rx));
    assert(hpd_idx == 1u && is_rx);
    assert(gapu_dcn_hpd_decode_iv(GAPU_DCN_IH_CLIENT_DCE, GAPU_DCN_IH_SRC_DC_HPD_LEGACY, 0u, &hpd_idx, &is_rx));
    assert(hpd_idx == 0u && !is_rx);
    assert(!gapu_dcn_hpd_decode_iv(0x14u, GAPU_DCN_IH_SRC_DC_HPD, 0u, &hpd_idx, &is_rx));

    gapu_dcn_hpd_debounce_t deb;
    gapu_dcn_hpd_debounce_init(&deb, false, 100u);
    assert(gapu_dcn_hpd_debounce_on_irq(&deb, true, false, 1000u) == 100u);
    bool deb_conn = false, deb_rx = false;
    assert(!gapu_dcn_hpd_debounce_complete(&deb, true, 1050u, &deb_conn, &deb_rx)); /* too early */
    assert(gapu_dcn_hpd_debounce_complete(&deb, true, 1100u, &deb_conn, &deb_rx));
    assert(deb_conn && !deb_rx);
    /* Transient glitch back to connected -> suppressed. */
    (void)gapu_dcn_hpd_debounce_on_irq(&deb, false, false, 2000u);
    assert(!gapu_dcn_hpd_debounce_complete(&deb, true, 2100u, &deb_conn, &deb_rx));
    /* Short RX pulse while still connected -> delivered as rx_only. */
    (void)gapu_dcn_hpd_debounce_on_irq(&deb, true, true, 3000u);
    assert(gapu_dcn_hpd_debounce_complete(&deb, true, 3100u, &deb_conn, &deb_rx));
    assert(deb_conn && deb_rx);

    gapu_atombios_crtc_params_t atom_crtc;
    assert(gapu_dcn_build_atombios_crtc_params(0u, &t1080, 8u, 1u, &atom_crtc));
    assert(atom_crtc.pixel_clock_10khz == 14850u && atom_crtc.h_disp == 1920u && atom_crtc.v_disp == 1080u);

    /* 10-bit 256-entry Gamma LUT encoder (8-bit and 16-bit inputs). */
    uint8_t gamma8[256];
    for (size_t i = 0u; i < 256u; ++i) {
        gamma8[i] = (uint8_t)i;
    }
    gapu_dcn_gamma_lut_t lut;
    assert(gapu_dcn_encode_gamma_lut(1u, 256u, 8u, gamma8, &lut));
    assert(lut.r[0] == 0u && lut.r[255] == 1023u && lut.g[128] == lut.r[128] && lut.b[128] == lut.r[128]);
    assert(!gapu_dcn_encode_gamma_lut(2u, 256u, 8u, gamma8, &lut));

    /* eDP PWM backlight encode/decode round-trip. */
    gapu_dcn_pwm_regs_t pwm;
    assert(gapu_dcn_calc_pwm_backlight(512u, 1000u, GAPU_DCN_DEFAULT_REFCLK_HZ, &pwm));
    uint32_t dec_lvl = gapu_dcn_decode_pwm_level(pwm.period_cntl_reg, pwm.pwm_cntl_reg);
    assert(dec_lvl >= 510u && dec_lvl <= 514u);
    assert(gapu_dcn_calc_pwm_backlight(0u, 1000u, GAPU_DCN_DEFAULT_REFCLK_HZ, &pwm));
    assert(gapu_dcn_decode_pwm_level(pwm.period_cntl_reg, pwm.pwm_cntl_reg) == 0u);
    assert(gapu_dcn_calc_pwm_backlight(1024u, 1000u, GAPU_DCN_DEFAULT_REFCLK_HZ, &pwm));
    assert(gapu_dcn_decode_pwm_level(pwm.period_cntl_reg, pwm.pwm_cntl_reg) == 1024u);

    /* Full EDID 1.4 + CEA-861 extension (SAD + Speaker Alloc + HDMI Forum VSDB). */
    uint8_t edid256[256];
    memset(edid256, 0, sizeof(edid256));
    gapu_edid_build_vfb(edid256, 0u);
    edid256[126] = 1u; /* 1 extension block */
    fix_edid_block_checksum(edid256);

    uint8_t *cea = edid256 + 128u;
    cea[0] = 0x02u; /* CEA-861 tag */
    cea[1] = 0x03u; /* rev 3 */
    size_t cpos = 4u;
    /* Audio Data Block (tag=1, len=3): LPCM 2ch, 48kHz, 16/24-bit */
    cea[cpos++] = (1u << 5) | 3u;
    cea[cpos++] = (1u << 3) | 1u;
    cea[cpos++] = 0x07u;
    cea[cpos++] = 0x05u;
    /* Video Data Block (tag=2, len=2): VIC 97 (4K60), VIC 16 (1080p60) */
    cea[cpos++] = (2u << 5) | 2u;
    cea[cpos++] = 97u;
    cea[cpos++] = 16u;
    /* Speaker Allocation Data Block (tag=4, len=3) */
    cea[cpos++] = (4u << 5) | 3u;
    cea[cpos++] = 0x01u; /* FL/FR */
    cea[cpos++] = 0x00u;
    cea[cpos++] = 0x00u;
    /* HDMI Forum VSDB (OUI 0xC45DD8, len=11): max_tmds=600MHz, FRL=5 (4x10G), DSC 1.2 */
    cea[cpos++] = (3u << 5) | 11u;
    cea[cpos++] = 0xD8u; cea[cpos++] = 0x5Du; cea[cpos++] = 0xC4u;
    cea[cpos++] = 0x01u; /* version */
    cea[cpos++] = 120u;  /* 600 MHz */
    cea[cpos++] = 0x00u;
    cea[cpos++] = 0x00u;
    cea[cpos++] = (5u << 4); /* max_frl_rate = 5 */
    cea[cpos++] = 0x00u;
    cea[cpos++] = 0x00u;
    cea[cpos++] = 0x80u; /* DSC 1.2 supported */
    cea[2] = (uint8_t)cpos;
    fix_edid_block_checksum(cea);

    gapu_dcn_edid_info_t einfo;
    assert(gapu_dcn_parse_edid(edid256, sizeof(edid256), &einfo));
    assert(einfo.valid && einfo.is_hdmi && einfo.max_frl_rate == 5u && einfo.dsc_1p2_supported);
    assert(einfo.sad_count == 1u && einfo.sads[0].format_code == 1u && einfo.speaker_alloc == 0x01u);
    assert(einfo.mode_count >= 2u);

    /* DisplayID 1.3 extension block (Type I detailed timing). */
    uint8_t edid_did[256];
    memcpy(edid_did, edid256, 128u);
    uint8_t *did = edid_did + 128u;
    memset(did, 0, 128u);
    did[0] = 0x70u; /* DisplayID extension tag */
    did[1] = 0x13u; /* DisplayID v1.3 */
    did[2] = 23u;   /* payload bytes: 3-byte block hdr + 20-byte Type I timing */
    did[3] = 0x03u; /* primary use */
    did[4] = 0x00u; /* ext count */
    did[5] = 0x03u; /* Type I Detailed Timing block tag */
    did[6] = 0x00u;
    did[7] = 20u;
    /* 2560x1440@120Hz synthetic timing: pclk=(497750/10)-1 = 49774 */
    uint32_t pclk_did = 49774u;
    did[8]  = (uint8_t)(pclk_did & 0xFFu);
    did[9]  = (uint8_t)((pclk_did >> 8) & 0xFFu);
    did[10] = (uint8_t)((pclk_did >> 16) & 0xFFu);
    did[11] = 0x80u; /* preferred */
    wr16(did + 12u, 2559u); /* h_active - 1 */
    wr16(did + 14u, 159u);  /* h_blank - 1 */
    wr16(did + 16u, 47u | 0x8000u); /* h_fp - 1 + pos sync */
    wr16(did + 18u, 31u);   /* h_sw - 1 */
    wr16(did + 20u, 1439u); /* v_active - 1 */
    wr16(did + 22u, 80u);   /* v_blank - 1 */
    wr16(did + 24u, 2u);    /* v_fp - 1 */
    wr16(did + 26u, 4u);    /* v_sw - 1 */
    /* DisplayID section checksum at byte 5 + 23 = 28 */
    uint8_t dsum = 0u;
    for (size_t i = 1u; i < 28u; ++i) {
        dsum = (uint8_t)(dsum + did[i]);
    }
    did[28] = (uint8_t)(0u - dsum);
    fix_edid_block_checksum(did);

    gapu_dcn_edid_info_t did_info;
    assert(gapu_dcn_parse_edid(edid_did, sizeof(edid_did), &did_info));
    bool found_1440 = false;
    for (uint32_t i = 0u; i < did_info.mode_count; ++i) {
        if (did_info.modes[i].timing.h_active == 2560u && did_info.modes[i].timing.v_active == 1440u) {
            found_1440 = true;
        }
    }
    assert(found_1440);

    /* Fallback GOP ladder. */
    gapu_dcn_edid_info_t fb_info;
    assert(gapu_dcn_build_fallback_ladder(&t1080, &fb_info));
    assert(fb_info.mode_count >= 1u && fb_info.modes[0].timing.h_active == 1920u);
}

static void test_dcn_advanced(void) {
    /* 1. DSC 1.2a PPS & DCN register packing. */
    gapu_dsc_input_t din;
    memset(&din, 0, sizeof(din));
    din.pic_width = 3840u;
    din.pic_height = 2160u;
    din.bpc = 10u;
    din.target_bpp_x16 = 128u; /* 8.0 bpp */
    din.block_pred_enable = true;

    gapu_dsc_config_t dcfg;
    assert(gapu_dsc_calc_params(&din, &dcfg));
    assert(dcfg.dsc_version_major == 1u && dcfg.dsc_version_minor == 2u);
    assert(dcfg.slice_count >= 2u && (3840u % dcfg.slice_count) == 0u);
    assert(dcfg.chunk_size > 0u);

    uint8_t pps[GAPU_DSC_PPS_SIZE];
    assert(gapu_dsc_build_pps(&dcfg, pps));
    assert(pps[0] == 0x12u); /* DSC 1.2 */
    assert(((uint16_t)pps[6] << 8 | pps[7]) == 2160u);
    assert(((uint16_t)pps[8] << 8 | pps[9]) == 3840u);

    uint32_t pps_regs[GAPU_DCN_DSC_PPS_REG_COUNT];
    assert(gapu_dsc_pack_dcn_pps_regs(pps, pps_regs));
    assert((pps_regs[0] & 0xFFu) == 0x12u);

    /* 2. HDMI 2.1 FRL rate/lane selector & SCDC table. */
    gapu_frl_mode_req_t freq;
    memset(&freq, 0, sizeof(freq));
    freq.pixel_clock_khz = 1188000u; /* 4K@120Hz 10bpc (~35.6 Gbps -> fits uncompressed in FRL 6 4x12G) */
    freq.bpc = 10u;
    freq.max_sink_frl_rate = 6u; /* 4x12 Gbps */
    freq.max_ffe_levels = 3u;
    freq.dsc_allowed = true;
    freq.dsc_bpp_x16 = 128u;

    gapu_frl_config_t fcfg;
    assert(gapu_frl_select_config(&freq, &fcfg));
    assert(fcfg.frl_rate >= 4u && fcfg.lane_count == 4u && !fcfg.requires_dsc);

    /* High-bandwidth 8K60 requiring DSC when allowed, rejected when disallowed. */
    freq.pixel_clock_khz = 2376000u;
    freq.max_sink_frl_rate = 6u;
    freq.dsc_allowed = false;
    assert(!gapu_frl_select_config(&freq, &fcfg));
    freq.dsc_allowed = true;
    assert(gapu_frl_select_config(&freq, &fcfg) && fcfg.requires_dsc);

    gapu_scdc_write_t scdc[GAPU_SCDC_MAX_WRITES];
    size_t scdc_cnt = 0u;
    assert(gapu_frl_build_scdc_table(&fcfg, scdc, GAPU_SCDC_MAX_WRITES, &scdc_cnt));
    assert(scdc_cnt >= 2u);

    /* 3. DP 1.4 CR + EQ link-training state machine. */
    gapu_dp_lt_state_t lt;
    assert(gapu_dp_lt_init(&lt, GAPU_DP_RATE_HBR3, 4u, true, true, true));
    gapu_dp_lt_action_t act;
    assert(gapu_dp_lt_step(&lt, NULL, &act));
    assert(act.next_phase == GAPU_DP_LT_CR && act.training_pattern == GAPU_DP_TPS1 && act.write_link_cfg);

    /* Simulate CR achieved across all 4 lanes -> transitions to EQ with TPS4. */
    const uint8_t cr_ok[6] = { 0x11u, 0x11u, 0x00u, 0x00u, 0x00u, 0x00u };
    assert(gapu_dp_lt_step(&lt, cr_ok, &act));
    assert(act.next_phase == GAPU_DP_LT_EQ && act.training_pattern == GAPU_DP_TPS4);

    /* Simulate EQ + symbol lock + interlane align achieved -> DONE with TPS_DISABLE. */
    const uint8_t eq_ok[6] = { 0x77u, 0x77u, 0x01u, 0x00u, 0x00u, 0x00u };
    assert(gapu_dp_lt_step(&lt, eq_ok, &act));
    assert(act.next_phase == GAPU_DP_LT_DONE && act.training_pattern == GAPU_DP_TPS_DISABLE);

    /* Simulate persistent CR failure -> bounded fallback down to FAILED. */
    assert(gapu_dp_lt_init(&lt, GAPU_DP_RATE_RBR, 2u, false, false, true));
    assert(gapu_dp_lt_step(&lt, NULL, &act));
    const uint8_t cr_fail[6] = { 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u };
    for (int step = 0; step < 32 && lt.phase != GAPU_DP_LT_FAILED; ++step) {
        (void)gapu_dp_lt_step(&lt, cr_fail, &act);
    }
    assert(lt.phase == GAPU_DP_LT_FAILED);

    /* 4. HDAU / Azalia ELD v2 packet builder. */
    gapu_dcn_edid_info_t einfo;
    memset(&einfo, 0, sizeof(einfo));
    einfo.valid = true;
    einfo.manufacturer_id = 0x1E6Du;
    einfo.product_code = 0x5B99u;
    memcpy(einfo.monitor_name, "GAPU-HDR", 8u);
    einfo.speaker_alloc = 0x01u;
    einfo.sad_count = 1u;
    einfo.sads[0].raw[0] = 0x09u;
    einfo.sads[0].raw[1] = 0x07u;
    einfo.sads[0].raw[2] = 0x05u;

    uint8_t eld[GAPU_ELD_MAX_SIZE];
    size_t eld_len = 0u;
    assert(gapu_hdau_build_eld_v2(&einfo, 0x0102030405060708ULL, GAPU_ELD_CONN_DP, eld, &eld_len));
    assert(eld_len >= 20u && (eld_len % 4u) == 0u);
    assert(((eld[0] >> 3) & 0x1Fu) == 2u); /* ELD v2 */
    assert(((eld[5] >> 4) & 0x0Fu) == 1u); /* SAD count = 1 */
    assert(((eld[5] >> 2) & 0x03u) == GAPU_ELD_CONN_DP);
}

typedef struct {
    uint8_t *buf;
    size_t   cap;
    size_t   bit_pos;
} test_bw_t;

static void bw_write(test_bw_t *bw, uint32_t val, unsigned nbits) {
    for (unsigned i = 0u; i < nbits; ++i) {
        size_t byte_i = bw->bit_pos >> 3;
        unsigned bit_i = 7u - (unsigned)(bw->bit_pos & 7u);
        assert(byte_i < bw->cap);
        uint32_t bit = (val >> (nbits - 1u - i)) & 1u;
        if (bit) {
            bw->buf[byte_i] |= (uint8_t)(1u << bit_i);
        }
        bw->bit_pos++;
    }
}

static size_t bw_byte_len(const test_bw_t *bw) {
    return (bw->bit_pos + 7u) >> 3;
}

static void test_codec_parse_and_vcn_rdecode(void) {
    /* 1. AV1 LEB128 + OBU_SEQUENCE_HEADER + av1C + OBU_FRAME keyframe + tile group. */
    const uint8_t leb_bytes[] = { 0x80u, 0x02u }; /* 256 */
    uint32_t leb_val = 0u;
    size_t leb_used = 0u;
    assert(gapu_av1_read_leb128(leb_bytes, sizeof(leb_bytes), &leb_val, &leb_used) == GAPU_CODEC_OK);
    assert(leb_val == 256u && leb_used == 2u);

    /* Construct minimal valid AV1 OBU_SEQUENCE_HEADER payload (reduced_still_picture_header=1, 640x360, 8-bit 4:2:0). */
    uint8_t seq_payload[32];
    memset(seq_payload, 0, sizeof(seq_payload));
    test_bw_t bw = { seq_payload, sizeof(seq_payload), 0u };
    bw_write(&bw, 0u, 3u);   /* seq_profile = 0 (Main) */
    bw_write(&bw, 1u, 1u);   /* still_picture = 1 */
    bw_write(&bw, 1u, 1u);   /* reduced_still_picture_header = 1 */
    bw_write(&bw, 4u, 5u);   /* seq_level_idx[0] = 4 */
    bw_write(&bw, 9u, 4u);   /* frame_width_bits_minus_1 = 9 -> 10 bits */
    bw_write(&bw, 8u, 4u);   /* frame_height_bits_minus_1 = 8 -> 9 bits */
    bw_write(&bw, 639u, 10u);/* max_frame_width_minus_1 */
    bw_write(&bw, 359u, 9u); /* max_frame_height_minus_1 */
    bw_write(&bw, 0u, 1u);   /* use_128x128_superblock = 0 (64x64) */
    bw_write(&bw, 0u, 1u);   /* enable_filter_intra */
    bw_write(&bw, 0u, 1u);   /* enable_intra_edge_filter */
    bw_write(&bw, 0u, 1u);   /* enable_superres */
    bw_write(&bw, 1u, 1u);   /* enable_cdef */
    bw_write(&bw, 0u, 1u);   /* enable_restoration */
    /* color_config (profile 0): high_bitdepth=0, mono_chrome=0, color_desc=0, range=0, chroma_pos=0, sep_uv=0 */
    bw_write(&bw, 0u, 1u);
    bw_write(&bw, 0u, 1u);
    bw_write(&bw, 0u, 1u);
    bw_write(&bw, 0u, 1u);
    bw_write(&bw, 0u, 2u);
    bw_write(&bw, 0u, 1u);
    bw_write(&bw, 0u, 1u);   /* film_grain_params_present = 0 */
    bw_write(&bw, 1u, 1u);   /* trailing bit */
    const size_t seq_len = bw_byte_len(&bw);

    gapu_av1_seq_hdr_t av1_seq;
    assert(gapu_av1_parse_seq_header(seq_payload, seq_len, &av1_seq) == GAPU_CODEC_OK);
    assert(av1_seq.valid && av1_seq.seq_profile == 0u && av1_seq.bit_depth == 8u);
    assert(av1_seq.max_frame_width == 640u && av1_seq.max_frame_height == 360u && av1_seq.enable_cdef);

    /* Wrap inside ISO-BMFF av1C box. */
    uint8_t av1c[64];
    av1c[0] = 0x81u; /* marker=1, version=1 */
    av1c[1] = 0x04u; /* profile=0, level=4 */
    av1c[2] = 0x0Cu; /* 8-bit 4:2:0 */
    av1c[3] = 0x00u;
    av1c[4] = (uint8_t)((GAPU_AV1_OBU_SEQUENCE_HEADER << 3) | 0x02u); /* has_size=1 */
    av1c[5] = (uint8_t)seq_len;
    memcpy(av1c + 6u, seq_payload, seq_len);
    gapu_av1_seq_hdr_t av1c_seq;
    assert(gapu_av1_parse_av1c_config(av1c, 6u + seq_len, &av1c_seq) == GAPU_CODEC_OK);
    assert(av1c_seq.max_frame_width == 640u && av1c_seq.max_frame_height == 360u);

    /* Construct matching OBU_FRAME (keyframe, reduced still header, 1x1 tile + 8-byte tile data). */
    uint8_t frm_payload[64];
    memset(frm_payload, 0, sizeof(frm_payload));
    test_bw_t fbw = { frm_payload, sizeof(frm_payload), 0u };
    bw_write(&fbw, 0u, 1u);   /* render_and_frame_size_different = 0 */
    bw_write(&fbw, 0u, 1u);   /* allow_intrabc = 0 (still_picture sets allow_screen_content_tools=0? wait: seq_force_screen_content_tools=2 -> read 1 bit? No, reduced_still skips to frame_size, then tile_info) */
    /* Wait: for reduced_still_picture_header=1, seq_force_screen_content_tools=0 so allow_screen_content_tools=0,
       so allow_intrabc is NOT coded! Let's build exact bit sequence directly below. */
    memset(frm_payload, 0, sizeof(frm_payload));
    fbw.bit_pos = 0u;
    bw_write(&fbw, 0u, 1u);   /* render_and_frame_size_different = 0 */
    /* tile_info: 640x360 with 64x64 SB => 10x6 SBs -> uniform=1, col_inc=0, row_inc=0 */
    bw_write(&fbw, 1u, 1u);   /* uniform_tile_spacing_flag = 1 */
    bw_write(&fbw, 0u, 1u);   /* tile_cols_log2 increment = 0 */
    bw_write(&fbw, 0u, 1u);   /* tile_rows_log2 increment = 0 */
    /* quantization_params: base_q_idx=40, diff_uv_delta=0, delta_q_y_dc=0, delta_q_u_dc=0, delta_q_u_ac=0, using_qmatrix=0 */
    bw_write(&fbw, 40u, 8u);
    bw_write(&fbw, 0u, 1u);   /* DeltaQYDc present=0 */
    bw_write(&fbw, 0u, 1u);   /* diff_uv_delta=0 */
    bw_write(&fbw, 0u, 1u);   /* DeltaQUDc present=0 */
    bw_write(&fbw, 0u, 1u);   /* DeltaQUAc present=0 */
    bw_write(&fbw, 0u, 1u);   /* using_qmatrix=0 */
    /* segmentation_params: enabled=0 */
    bw_write(&fbw, 0u, 1u);
    /* delta_q_params (base_q_idx > 0): delta_q_present=0 */
    bw_write(&fbw, 0u, 1u);
    /* loop_filter_params: level[0]=10, level[1]=10, level[2]=8, level[3]=8, sharpness=1, delta_enabled=0 */
    bw_write(&fbw, 10u, 6u);
    bw_write(&fbw, 10u, 6u);
    bw_write(&fbw, 8u, 6u);
    bw_write(&fbw, 8u, 6u);
    bw_write(&fbw, 1u, 3u);
    bw_write(&fbw, 0u, 1u);
    /* cdef_params (enable_cdef=1, !coded_lossless): damping_minus_3=2, bits=0, y_pri=3, y_sec=1, uv_pri=2, uv_sec=0 */
    bw_write(&fbw, 2u, 2u);
    bw_write(&fbw, 0u, 2u);
    bw_write(&fbw, 3u, 4u);
    bw_write(&fbw, 1u, 2u);
    bw_write(&fbw, 2u, 4u);
    bw_write(&fbw, 0u, 2u);
    /* tx_mode: tx_mode_select=1 */
    bw_write(&fbw, 1u, 1u);
    /* reduced_tx_set=0 */
    bw_write(&fbw, 0u, 1u);
    /* byte-align before tile group payload */
    const size_t fhdr_bytes = bw_byte_len(&fbw);
    memset(frm_payload + fhdr_bytes, 0xA5u, 8u);
    const size_t frm_total = fhdr_bytes + 8u;

    /* Assemble full AV1 temporal unit: OBU_SEQUENCE_HEADER + OBU_FRAME. */
    uint8_t av1_pkt[128];
    size_t p = 0u;
    av1_pkt[p++] = (uint8_t)((GAPU_AV1_OBU_SEQUENCE_HEADER << 3) | 0x02u);
    av1_pkt[p++] = (uint8_t)seq_len;
    memcpy(av1_pkt + p, seq_payload, seq_len); p += seq_len;
    av1_pkt[p++] = (uint8_t)((GAPU_AV1_OBU_FRAME << 3) | 0x02u);
    av1_pkt[p++] = (uint8_t)frm_total;
    memcpy(av1_pkt + p, frm_payload, frm_total); p += frm_total;

    gapu_av1_seq_hdr_t pkt_seq;
    memset(&pkt_seq, 0, sizeof(pkt_seq));
    gapu_av1_frame_hdr_t av1_frm;
    assert(gapu_av1_parse_packet(av1_pkt, p, &pkt_seq, NULL, &av1_frm) == GAPU_CODEC_OK);
    assert(av1_frm.valid && av1_frm.frame_width == 640u && av1_frm.frame_height == 360u);
    assert(av1_frm.base_q_idx == 40u && av1_frm.cdef_damping == 5u && av1_frm.tile_count == 1u);
    assert(av1_frm.tiles[0].size == 8u);

    /* 2. VP9 keyframe + 2-frame superframe parser. */
    uint8_t vp9_kf[64];
    memset(vp9_kf, 0, sizeof(vp9_kf));
    test_bw_t vbw = { vp9_kf, sizeof(vp9_kf), 0u };
    bw_write(&vbw, 2u, 2u);    /* frame_marker = 2 */
    bw_write(&vbw, 0u, 1u);    /* profile_low = 0 */
    bw_write(&vbw, 0u, 1u);    /* profile_high = 0 (Profile 0) */
    bw_write(&vbw, 0u, 1u);    /* show_existing_frame = 0 */
    bw_write(&vbw, 0u, 1u);    /* frame_type = 0 (KEY_FRAME) */
    bw_write(&vbw, 1u, 1u);    /* show_frame = 1 */
    bw_write(&vbw, 0u, 1u);    /* error_resilient_mode = 0 */
    /* sync code 0x49 0x83 0x42 */
    bw_write(&vbw, 0x49u, 8u);
    bw_write(&vbw, 0x83u, 8u);
    bw_write(&vbw, 0x42u, 8u);
    /* color_config (profile 0): color_space=1 (BT.601), color_range=0 */
    bw_write(&vbw, 1u, 3u);
    bw_write(&vbw, 0u, 1u);
    /* frame_size: 1280x720 */
    bw_write(&vbw, 1279u, 16u);
    bw_write(&vbw, 719u, 16u);
    bw_write(&vbw, 0u, 1u);    /* render_and_frame_size_different = 0 */
    /* refresh_frame_context=0, frame_parallel_decoding_mode=0, frame_context_idx=0 */
    bw_write(&vbw, 0u, 1u);
    bw_write(&vbw, 0u, 1u);
    bw_write(&vbw, 0u, 2u);
    /* loop_filter_params: level=12, sharpness=2, delta_enabled=0 */
    bw_write(&vbw, 12u, 6u);
    bw_write(&vbw, 2u, 3u);
    bw_write(&vbw, 0u, 1u);
    /* quantization_params: base_q_idx=50, delta_q_y_dc=0, uv_dc=0, uv_ac=0 */
    bw_write(&vbw, 50u, 8u);
    bw_write(&vbw, 0u, 1u);
    bw_write(&vbw, 0u, 1u);
    bw_write(&vbw, 0u, 1u);
    /* segmentation_params: enabled=0 */
    bw_write(&vbw, 0u, 1u);
    /* tile_info (1280px -> min_log2=0, max_log2=2): cols_inc=0, rows_inc=0 */
    bw_write(&vbw, 0u, 1u);
    bw_write(&vbw, 0u, 1u);
    /* header_size_in_bytes = 4 */
    bw_write(&vbw, 4u, 16u);
    const size_t vp9_hdr_len = bw_byte_len(&vbw);
    const size_t vp9_kf_len = vp9_hdr_len + 8u;

    gapu_vp9_frame_hdr_t vp9_hdr;
    assert(gapu_vp9_parse_frame_header(vp9_kf, vp9_kf_len, NULL, &vp9_hdr) == GAPU_CODEC_OK);
    assert(vp9_hdr.valid && vp9_hdr.keyframe && vp9_hdr.profile == 0u);
    assert(vp9_hdr.width == 1280u && vp9_hdr.height == 720u && vp9_hdr.bit_depth == 8u);
    assert(vp9_hdr.loop_filter_level == 12u && vp9_hdr.base_q_idx == 50u);

    /* Wrap 2 frames into a VP9 superframe (bytes_per_framesize=1, frames_in_superframe_minus_1=1 -> marker 0xC1). */
    uint8_t vp9_sf[128];
    size_t sp = 0u;
    memcpy(vp9_sf + sp, vp9_kf, vp9_kf_len); sp += vp9_kf_len;
    memcpy(vp9_sf + sp, vp9_kf, 12u);        sp += 12u;
    vp9_sf[sp++] = 0xC1u; /* marker */
    vp9_sf[sp++] = (uint8_t)vp9_kf_len;
    vp9_sf[sp++] = 12u;
    vp9_sf[sp++] = 0xC1u; /* trailing marker */

    gapu_vp9_superframe_t sf;
    assert(gapu_vp9_parse_superframe(vp9_sf, sp, &sf) == GAPU_CODEC_OK);
    assert(sf.is_superframe && sf.num_frames == 2u);
    assert(sf.frame_offsets[0] == 0u && sf.frame_sizes[0] == vp9_kf_len);
    assert(sf.frame_offsets[1] == vp9_kf_len && sf.frame_sizes[1] == 12u);

    /* 3. VCN 3.x RDECODE DPB manager, message builders, and IB/RB command emitters. */
    assert(gapu_vcn_align_pitch(1920u, 1u) == 2048u);
    assert(gapu_vcn_align_height(1080u) == 1088u);

    gapu_vcn_dpb_t dpb;
    gapu_vcn_dpb_init(&dpb);
    assert(gapu_vcn_dpb_bind_surface(&dpb, 0u, 100u, 0x0000001000000000ULL, 2048u, 2048u * 1088u, 4u * 1024u * 1024u));
    assert(gapu_vcn_dpb_bind_surface(&dpb, 1u, 101u, 0x0000001000400000ULL, 2048u, 2048u * 1088u, 4u * 1024u * 1024u));
    gapu_vcn_dpb_apply_refresh(&dpb, 0u, 0xFFu, 640u, 360u, 1u, 1u);

    uint8_t ref_surf = 0xFFu;
    uint64_t ref_dma = 0ULL;
    assert(gapu_vcn_dpb_lookup_ref(&dpb, 0u, &ref_surf, &ref_dma));
    assert(ref_surf == 0u && ref_dma == 0x0000001000000000ULL);

    gapu_ref_frame_info_t exported_refs[GAPU_VCN_MAX_DPB_SLOTS];
    gapu_vcn_dpb_export_ref_info(&dpb, exported_refs);
    assert(exported_refs[0].valid && exported_refs[0].width == 640u && exported_refs[0].height == 360u);

    uint8_t msg_buf[16384];
    size_t n = gapu_vcn_build_create_msg(msg_buf, sizeof(msg_buf), 1u, 1u, GAPU_VCN_CODEC_AV1, 640u, 360u);
    assert(n >= sizeof(rvcn_dec_message_header_t) + sizeof(rvcn_dec_message_create_t));
    assert(gapu_vcn_build_create_msg(msg_buf, 16u, 1u, 1u, GAPU_VCN_CODEC_AV1, 640u, 360u) == 0u);

    gapu_vcn_decode_params_t dparams;
    memset(&dparams, 0, sizeof(dparams));
    dparams.stream_handle = 1u;
    dparams.feedback_number = 2u;
    dparams.bitstream_size = (uint32_t)p;
    dparams.output_width = 640u;
    dparams.output_height = 360u;
    dparams.output_luma_pitch = gapu_vcn_align_pitch(640u, 1u);
    dparams.output_chroma_offset = dparams.output_luma_pitch * gapu_vcn_align_height(360u);
    dparams.output_total_size = dparams.output_chroma_offset + dparams.output_chroma_offset / 2u;
    dparams.output_dma_addr = 0x0000001000800000ULL;
    dparams.curr_pic_idx = 0u;
    dparams.output_p010 = false;

    n = gapu_vcn_build_av1_decode_msg(msg_buf, sizeof(msg_buf), &pkt_seq, &av1_frm, &dpb, &dparams);
    assert(n > sizeof(rvcn_dec_message_header_t) + sizeof(rvcn_dec_message_av1_t));
    const rvcn_dec_message_header_t *hdr = (const rvcn_dec_message_header_t *)msg_buf;
    assert(hdr->msg_type == RDECODE_MSG_DECODE && hdr->num_buffers >= 3u);

    n = gapu_vcn_build_vp9_decode_msg(msg_buf, sizeof(msg_buf), &vp9_hdr, &dpb, &dparams);
    assert(n > sizeof(rvcn_dec_message_header_t) + sizeof(rvcn_dec_message_vp9_t));

    n = gapu_vcn_build_destroy_msg(msg_buf, sizeof(msg_buf), 1u, 3u);
    assert(n >= sizeof(rvcn_dec_message_header_t));

    /* Real MIT vcn_v3_0 PACKET0 IB + RB submit + VCN_DEC_CMD_FENCE + MMHUB AGP translation. */
    const uint32_t vcn_seg0 = 0x00007800u;
    gapu_vcn_ib_addrs_t ib_addrs;
    memset(&ib_addrs, 0, sizeof(ib_addrs));
    ib_addrs.valid_mask = RDECODE_CMDBUF_FLAGS_MSG_BUFFER | RDECODE_CMDBUF_FLAGS_BITSTREAM_BUFFER |
                          RDECODE_CMDBUF_FLAGS_DECODING_TARGET | RDECODE_CMDBUF_FLAGS_FEEDBACK_BUFFER;
    ib_addrs.msg_buffer_addr       = 0x000000F401000000ULL;
    ib_addrs.bitstream_buffer_addr = 0x000000F401010000ULL;
    ib_addrs.target_buffer_addr    = 0x000000F401020000ULL;
    ib_addrs.feedback_buffer_addr  = 0x000000F401030000ULL;

    uint32_t ib_dw[64];
    size_t ib_len = gapu_vcn_build_decode_ib(ib_dw, 64u, vcn_seg0, &ib_addrs);
    assert(ib_len >= 26u && (ib_len & 7u) == 0u);
    /* Verify VCN 3.0 internal register PACKET0 encoding (soc15d.h + vcn_v3_0.c, NO vcn_seg0). */
    assert(ib_dw[0] == GAPU_VCN3_PACKET0(GAPU_VCN3_INT_GPCOM_VCPU_DATA0, 0u));
    assert((ib_dw[0] >> 30) == 0u && (ib_dw[0] & 0xFFFFu) == GAPU_VCN3_INT_GPCOM_VCPU_DATA0);
    /* Verify Mesa ac_vcn_dec.h RDECODE_CMD_BITSTREAM_BUFFER = 0x100 << 1 = 0x200. */
    assert(ib_dw[17] == (RDECODE_CMD_BITSTREAM_BUFFER << 1) && RDECODE_CMD_BITSTREAM_BUFFER == 0x100u);
    assert(RDECODE_CODEC_AV1 == 0x13u && RDECODE_CODEC_VP9 == 0x11u && RDECODE_MESSAGE_VP9 == 0x0Eu);
    /* Verify internal ENGINE_CNTL (0x026D) trigger + internal NO_OP (0x0029) padding. */
    assert(ib_dw[24] == GAPU_VCN3_PACKET0(GAPU_VCN3_INT_ENGINE_CNTL, 0u) && ib_dw[25] == 1u);
    assert(ib_dw[ib_len - 2u] == GAPU_VCN3_PACKET0(GAPU_VCN3_INT_NO_OP, 0u) && ib_dw[ib_len - 1u] == 0u);
    /* Reject invalid seg0 base exceeding SOC15 ceiling. */
    assert(gapu_vcn_build_decode_ib(ib_dw, 64u, GAPU_VCN3_MAX_SEG_BASE + 1u, &ib_addrs) == 0u);

    uint32_t rb_dw[32];
    size_t rb_len = gapu_vcn_build_rb_submit(rb_dw, 32u, vcn_seg0,
                                             0x000000F402000000ULL, (uint32_t)ib_len,
                                             0x000000F402001000ULL, 42u);
    assert(rb_len == 24u);
    /* PACKET_START bracket (vcn_v2_0_dec_ring_insert_start). */
    assert(rb_dw[0] == GAPU_VCN3_PACKET0(GAPU_VCN3_INT_GPCOM_VCPU_DATA0, 0u) && rb_dw[1] == 0u);
    assert(rb_dw[2] == GAPU_VCN3_PACKET0(GAPU_VCN3_INT_GPCOM_VCPU_CMD, 0u));
    assert(rb_dw[3] == (GAPU_VCN3_DEC_KMD_CMD | (GAPU_VCN3_DEC_CMD_PACKET_START << 1)));
    /* IB emit (VCN 3.0 internal offsets). */
    assert(rb_dw[4] == GAPU_VCN3_PACKET0(GAPU_VCN3_INT_LMI_RBC_IB_VMID, 0u) && rb_dw[5] == 0u);
    assert(rb_dw[6] == GAPU_VCN3_PACKET0(GAPU_VCN3_INT_LMI_RBC_IB_64BIT_BAR_LO, 0u));
    assert(rb_dw[10] == GAPU_VCN3_PACKET0(GAPU_VCN3_INT_RBC_IB_SIZE, 0u) && rb_dw[11] == (uint32_t)ib_len);
    /* Fence emit with VCN_DEC_KMD_CMD bit 31 set (never collides with RDECODE_CMD_MSG_BUFFER=0). */
    assert(rb_dw[12] == GAPU_VCN3_PACKET0(GAPU_VCN3_INT_CONTEXT_ID, 0u) && rb_dw[13] == 42u);
    assert(rb_dw[18] == GAPU_VCN3_PACKET0(GAPU_VCN3_INT_GPCOM_VCPU_CMD, 0u));
    assert(rb_dw[19] == (GAPU_VCN3_DEC_KMD_CMD | (GAPU_VCN3_DEC_CMD_FENCE << 1)));
    /* PACKET_END bracket + NO_OP pad. */
    assert(rb_dw[20] == GAPU_VCN3_PACKET0(GAPU_VCN3_INT_GPCOM_VCPU_CMD, 0u));
    assert(rb_dw[21] == (GAPU_VCN3_DEC_KMD_CMD | (GAPU_VCN3_DEC_CMD_PACKET_END << 1)));
    assert(rb_dw[22] == GAPU_VCN3_PACKET0(GAPU_VCN3_INT_NO_OP, 0u) && rb_dw[23] == 0u);
    /* Reject >48-bit GPU MC address and misaligned fence address. */
    assert(gapu_vcn_build_rb_submit(rb_dw, 32u, vcn_seg0, 1ULL << 48, (uint32_t)ib_len,
                                    0x000000F402001000ULL, 42u) == 0u);
    assert(gapu_vcn_build_rb_submit(rb_dw, 32u, vcn_seg0, 0x000000F402000000ULL, (uint32_t)ib_len,
                                    0x000000F402001001ULL, 42u) == 0u);

    /* MMHUB AGP aperture translation + disabled/OOB fail-closed checks. */
    gapu_vcn_agp_aperture_t agp = { 0x000000u, 0x000400u, 0x0007FFu }; /* base=0, bot=16GiB, size=16GiB */
    uint64_t mc_out = 0ULL;
    assert(gapu_vcn_agp_translate(&agp, 0x0000000100200000ULL, 4096u, &mc_out));
    assert(mc_out == (((uint64_t)0x400u << 24) + 0x0000000100200000ULL));
    /* Disabled AGP (Apple default BOT=0xFFFFFF > TOP=0) must fail closed. */
    gapu_vcn_agp_aperture_t agp_off = { 0u, 0x00FFFFFFu, 0u };
    assert(!gapu_vcn_agp_translate(&agp_off, 0x0000000100200000ULL, 4096u, &mc_out) && mc_out == 0ULL);
    /* Dead bus 0xFFFFFFFF and out-of-aperture range fail closed. */
    gapu_vcn_agp_aperture_t agp_dead = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
    assert(!gapu_vcn_agp_translate(&agp_dead, 0x100000ULL, 4096u, &mc_out));
    assert(!gapu_vcn_agp_translate(&agp, 0x0000000400000000ULL, 4096u, &mc_out));

    /* RBC plan validation. */
    gapu_vcn_rbc_plan_t rplan;
    memset(&rplan, 0, sizeof(rplan));
    rplan.vcn_seg0_base   = vcn_seg0;
    rplan.ring_mc_addr    = 0x000000F403000000ULL;
    rplan.ring_size_bytes = 4096u;
    rplan.idle_timeout_ms = 25u;
    uint32_t bufsz = 0u;
    assert(gapu_vcn_rbc_plan_valid(&rplan, &bufsz) && bufsz == 12u);
    rplan.ring_size_bytes = 3000u; /* non-power-of-two rejected */
    assert(!gapu_vcn_rbc_plan_valid(&rplan, &bufsz));

    uint8_t evicted = 0xFFu;
    assert(gapu_vcn_dpb_evict_lru(&dpb, &evicted) && evicted == 1u);
    gapu_vcn_dpb_unbind_handle(&dpb, 100u);
}

static bool dummy_mp0_r(void *ctx, uint32_t reg, uint32_t *out) {
    (void)ctx; (void)reg; *out = 0u; return true;
}
static bool dummy_mp0_w(void *ctx, uint32_t reg, uint32_t val) {
    (void)ctx; (void)reg; (void)val; return true;
}
static bool dummy_alloc_mc(void *ctx, size_t sz, uint32_t align,
                           gapu_psp13_mem_domain_t dom, gapu_psp13_mc_buf_t *out) {
    (void)ctx; (void)sz; (void)align; (void)dom; (void)out; return false;
}
static void dummy_free_mc(void *ctx, gapu_psp13_mc_buf_t *buf) {
    (void)ctx; (void)buf;
}

static void test_psp13_and_smu13_unit(void) {
    /* 1. PSP 13 Apple FW enum mapping & hard skip invariants. */
    gapu_psp_hw_fw_type_t hw = GAPU_PSP_HW_FW_NONE;
    bool skip = false;

    /* DMCUB is ALWAYS hard-skipped regardless of no_vcn. */
    assert(gapu_psp13_should_skip_hw_fw(GAPU_PSP_HW_FW_DMUB, false));
    assert(gapu_psp13_should_skip_hw_fw(GAPU_PSP_HW_FW_DMUB, true));
    assert(gapu_psp13_map_apple_fw_type(GAPU_APPLE_PSP_FW_DMCUB, false, &hw, &skip) && skip);

    /* VCN0 / VCN0_RAM load normally when no_vcn=false, skip when no_vcn=true. */
    assert(gapu_psp13_map_apple_fw_type(GAPU_APPLE_PSP_FW_VCN0, false, &hw, &skip));
    assert(hw == GAPU_PSP_HW_FW_VCN && !skip);
    assert(gapu_psp13_map_apple_fw_type(GAPU_APPLE_PSP_FW_VCN0, true, &hw, &skip));
    assert(hw == GAPU_PSP_HW_FW_VCN && skip);
    assert(gapu_psp13_map_apple_fw_type(GAPU_APPLE_PSP_FW_VCN0_RAM, true, &hw, &skip) && skip);

    /* Discrete-only IPs always skipped cleanly. */
    static const uint32_t kDiscreteSkip[] = {
        GAPU_APPLE_PSP_FW_SMU, GAPU_APPLE_PSP_FW_SDMA1, GAPU_APPLE_PSP_FW_RLC_P,
        GAPU_APPLE_PSP_FW_VCN1, GAPU_APPLE_PSP_FW_VCN1_RAM, GAPU_APPLE_PSP_FW_TAP_GLOBAL,
        GAPU_APPLE_PSP_FW_TAP_SE0, GAPU_APPLE_PSP_FW_TAP_SE3
    };
    for (size_t i = 0u; i < sizeof(kDiscreteSkip) / sizeof(kDiscreteSkip[0]); ++i) {
        assert(gapu_psp13_map_apple_fw_type(kDiscreteSkip[i], false, &hw, &skip) && skip);
    }

    /* Core APU GFX/SDMA/RLC/TOC enums map cleanly without skip. */
    assert(gapu_psp13_map_apple_fw_type(GAPU_APPLE_PSP_FW_CE, false, &hw, &skip) &&
           hw == GAPU_PSP_HW_FW_CP_CE && !skip);
    assert(gapu_psp13_map_apple_fw_type(GAPU_APPLE_PSP_FW_MEC1_JT, false, &hw, &skip) &&
           hw == GAPU_PSP_HW_FW_CP_MEC_ME1 && !skip);
    assert(gapu_psp13_map_apple_fw_type(GAPU_APPLE_PSP_FW_RLC_DRAM, false, &hw, &skip) &&
           hw == GAPU_PSP_HW_FW_RLC_DRAM && !skip);
    assert(gapu_psp13_map_apple_fw_type(GAPU_APPLE_PSP_FW_SDMA0, false, &hw, &skip) &&
           hw == GAPU_PSP_HW_FW_SDMA0 && !skip);
    assert(!gapu_psp13_map_apple_fw_type(0x999u, false, &hw, &skip));

    /* PSP 13 context init & SOS-dead fail-closed check. */
    gapu_psp13_ctx_t pctx;
    gapu_psp13_ops_t pops;
    memset(&pops, 0, sizeof(pops));
    assert(gapu_psp13_init(&pctx, &pops, NULL) == GAPU_PSP13_ERR_INVALID_ARG);
    pops.mp0_read32  = dummy_mp0_r;
    pops.mp0_write32 = dummy_mp0_w;
    pops.alloc_mc    = dummy_alloc_mc;
    pops.free_mc     = dummy_free_mc;
    assert(gapu_psp13_init(&pctx, &pops, NULL) == GAPU_PSP13_OK);
    assert(!gapu_psp13_is_sos_alive(&pctx)); /* C2PMSG_81 == 0 */
    assert(gapu_psp13_hw_init(&pctx, NULL, 0u, NULL, 0u) == GAPU_PSP13_ERR_SOS_NOT_ALIVE);

    /* 2. SMU 13.0.5 & 13.0.8 wire sizes, message tables, & fallback clocks/metrics. */
    assert(sizeof(gapu_smu13_0_5_metrics_t) == 36u);
    assert(sizeof(gapu_smu13_0_5_dpm_clocks_t) == 176u);
    assert(sizeof(gapu_smu13_0_8_metrics_t) == 116u);
    assert(sizeof(gapu_smu13_0_8_dpm_clocks_t) == 304u);

    gapu_smu13_msg_table_t t05, t08;
    gapu_smu13_get_msg_table(GAPU_SMU13_VER_13_0_5, &t05);
    gapu_smu13_get_msg_table(GAPU_SMU13_VER_13_0_8, &t08);
    assert(t05.reg_msg == GAPU_SMU13_0_5_REG_MSG && t05.reg_resp == GAPU_SMU13_0_5_REG_RESP);
    assert(t05.allow_gfxoff == 0x16u && t05.disallow_gfxoff == 0x17u);
    assert(t05.set_driver_dram_addr_hi == 0x0Bu && t05.transfer_table_smu2dram == 0x0Du);
    assert(t08.reg_msg == GAPU_SMU13_0_8_REG_MSG && t08.reg_resp == GAPU_SMU13_0_8_REG_RESP);
    assert(t08.allow_gfxoff == 0x19u && t08.disallow_gfxoff == 0x1Au);
    assert(t08.set_driver_dram_addr_hi == 0x0Du && t08.transfer_table_smu2dram == 0x0Fu);
    assert(t08.disallow_zstates == 0x26u && t05.disallow_zstates == 0u);

    gapu_smu13_ctx_t sctx;
    gapu_smu13_ops_t sops;
    memset(&sops, 0, sizeof(sops));
    assert(!gapu_smu13_init(&sctx, &sops, NULL));
    sops.smn_read32  = dummy_mp0_r;
    sops.smn_write32 = dummy_mp0_w;
    gapu_smu13_config_t scfg;
    memset(&scfg, 0, sizeof(scfg));
    scfg.version = GAPU_SMU13_VER_13_0_5;
    assert(gapu_smu13_init(&sctx, &sops, &scfg));

    gapu_smu13_metrics_t smet;
    assert(!gapu_smu13_get_metrics(&sctx, false, &smet)); /* not alive -> fallback */
    assert(!smet.live && smet.gfxclk_mhz == 400u && smet.power_limit_w == 65u);

    uint32_t clk_lo = 0u, clk_hi = 0u;
    assert(gapu_smu13_get_clock_limits(&sctx, GAPU_SMU_CLK_GFXCLK, &clk_lo, &clk_hi));
    assert(clk_lo == 400u && clk_hi == 2200u);
    uint32_t levels[8];
    assert(gapu_smu13_get_clock_levels(&sctx, GAPU_SMU_CLK_SOCCLK, levels, 8u) == 4u);
    assert(levels[0] == 600u && levels[3] == 1200u);
}

int main(void) {
    test_asic_and_multigpu_isolation();
    test_mode_and_gva_arbitration();
    test_vfct_parser();
    test_fw_slicer_synthetic_and_bounds();
    test_fw_slicer_real_blobs_if_staged();
    test_pattern_matcher();
    test_ipdisc_parser();
    test_atom_augmenter();
    test_ip_norm_and_mmhub23();
    test_mem_policy_and_pte_math();
    test_vfb_edid_and_modes();
    test_abi_probes();
    test_ih52_icm();
    test_macho_and_dyld_scanner();
    test_dcn_core();
    test_dcn_advanced();
    test_codec_parse_and_vcn_rdecode();
    test_psp13_and_smu13_unit();
    printf("PASS: GarnetAPU Phase 0 + 1A + 1B + 2 + Sprint 2 host common tests\n");
    return 0;
}
