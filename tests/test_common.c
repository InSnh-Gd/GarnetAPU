/* SPDX-License-Identifier: MIT */
#include "gapu_asic.h"
#include "gapu_contract.h"
#include "gapu_fw.h"
#include "gapu_ipdisc.h"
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

int main(void) {
    test_asic_and_multigpu_isolation();
    test_mode_and_gva_arbitration();
    test_vfct_parser();
    test_fw_slicer_synthetic_and_bounds();
    test_fw_slicer_real_blobs_if_staged();
    test_pattern_matcher();
    test_ipdisc_parser();
    printf("PASS: GarnetAPU Phase 0 host common tests\n");
    return 0;
}
