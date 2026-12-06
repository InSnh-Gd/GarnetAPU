/* SPDX-License-Identifier: MIT */
#include "gapu_abi_probe.h"
#include "gapu_asic.h"
#include "gapu_atom.h"
#include "gapu_contract.h"
#include "gapu_edid.h"
#include "gapu_fw.h"
#include "gapu_ip_norm.h"
#include "gapu_ipdisc.h"
#include "gapu_mem_policy.h"
#include "gapu_mode.h"
#include "gapu_pattern.h"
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
    assert(!gapu_is_nullmoth_nvidia_pci(0x10DEu, 0x040300u));
    /* All Apple AMDRadeonX6000 discrete Navi 10/12/14/21/22/23/24 GPUs must be recognized. */
    assert(gapu_is_apple_navi2x_dgpu_pci(0x1002u, 0x731Fu)); /* Navi 10 RX 5700 XT */
    assert(gapu_is_apple_navi2x_dgpu_pci(0x1002u, 0x7340u)); /* Navi 14 RX 5500 XT */
    assert(gapu_is_apple_navi2x_dgpu_pci(0x1002u, 0x7360u)); /* Navi 12 Pro 5600M */
    assert(gapu_is_apple_navi2x_dgpu_pci(0x1002u, 0x73BFu)); /* Navi 21 RX 6800/6900 */
    assert(gapu_is_apple_navi2x_dgpu_pci(0x1002u, 0x73FFu)); /* Navi 23 RX 6600 */
    assert(!gapu_is_apple_navi2x_dgpu_pci(0x1002u, 0x164Eu));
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

    /* Full-SIP BootKC runtime FB (zero AuxKC) resolves Mode 2 & Mode 3 cleanly (D20). */
    memset(&env, 0, sizeof(env));
    env.vcn_healthy = true;
    env.bootkc_fb_present = true;
    env.requested_mode = GAPU_REQ_MODE_AUTO;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_VFB);
    assert(!gapu_should_quiesce_gop(&env, GAPU_MODE_VFB));

    /* NullMoth nmhybrid=1 (NMGopFB active): force Mode 1 headless and skip GOP quiesce! */
    env.nvidia_pci_present = true;
    env.nmhybrid_gopfb_active = true;
    env.phase1b_display_enabled = true;
    env.physical_sink_present = true;
    env.requested_mode = GAPU_REQ_MODE_DISPLAY;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_HEADLESS);
    assert(!gapu_should_quiesce_gop(&env, GAPU_MODE_HEADLESS));

    /* NullMoth disabled (-nvoff / nv_disable=1 / NullMothSafe.efi): fail over cleanly. */
    env.boot_arg_nv_off = true;
    env.requested_mode = GAPU_REQ_MODE_AUTO;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_DISPLAY);
    env.phase1b_display_enabled = false;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_VFB);
    env.boot_arg_nv_off = false;
    env.nmhybrid_gopfb_active = false;
    assert(gapu_resolve_mode(&env) == GAPU_MODE_HEADLESS);
    assert(gapu_should_quiesce_gop(&env, GAPU_MODE_HEADLESS));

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
    printf("PASS: GarnetAPU Phase 0 + 1A host common tests\n");
    return 0;
}
