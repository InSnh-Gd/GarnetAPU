/* SPDX-License-Identifier: MIT */
/*
 * Deterministic PRNG + structured-mutation ASan/UBSan fuzz harness for all
 * GarnetAPU binary parsers (VFCT, ATOM, IP Discovery, EDID/CEA/DisplayID,
 * Mach-O/dyld scanner, IH 5.2 IV decoder, AV1 OBU, VP9, FW slicer, ABI probes).
 *
 * Usage: build/fuzz_parsers [--iters N] [--seed U64]
 */

#include "gapu_abi_probe.h"
#include "gapu_atom.h"
#include "gapu_codec_parse.h"
#include "gapu_dcn.h"
#include "gapu_dcn_adv.h"
#include "gapu_edid.h"
#include "gapu_fw.h"
#include "gapu_ih52.h"
#include "gapu_ipdisc.h"
#include "gapu_macho_scan.h"
#include "gapu_psp13.h"
#include "gapu_vcn_rdecode.h"
#include "gapu_vfct.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint64_t state;
} prng_t;

static uint64_t prng_next(prng_t *rng) {
    uint64_t x = rng->state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    rng->state = x;
    return x * 0x2545F4914F6CDD1DULL;
}

static uint32_t prng_u32(prng_t *rng, uint32_t bound) {
    return bound ? (uint32_t)(prng_next(rng) % (uint64_t)bound) : 0u;
}

static void fill_random(prng_t *rng, uint8_t *buf, size_t len) {
    size_t i = 0u;
    while (i + 8u <= len) {
        uint64_t v = prng_next(rng);
        memcpy(buf + i, &v, 8u);
        i += 8u;
    }
    while (i < len) {
        buf[i++] = (uint8_t)(prng_next(rng) & 0xFFu);
    }
}

static void mutate_buffer(prng_t *rng, uint8_t *buf, size_t *io_len, size_t cap) {
    static const uint32_t kInteresting[] = {
        0u, 1u, 2u, 4u, 7u, 8u, 16u, 32u, 64u, 127u, 128u, 255u,
        256u, 512u, 1024u, 0x7FFFu, 0x8000u, 0xFFFFu, 0x7FFFFFFFu, 0xFFFFFFFFu
    };

    size_t len = *io_len;
    if (len == 0u) {
        len = 1u + (size_t)prng_u32(rng, (uint32_t)(cap > 64u ? 64u : cap));
        fill_random(rng, buf, len);
        *io_len = len;
        return;
    }

    uint32_t ops = 1u + prng_u32(rng, 4u);
    for (uint32_t k = 0u; k < ops; ++k) {
        uint32_t mode = prng_u32(rng, 6u);
        if (mode == 0u) {
            /* Single-bit flip */
            size_t pos = (size_t)prng_u32(rng, (uint32_t)len);
            buf[pos] ^= (uint8_t)(1u << prng_u32(rng, 8u));
        } else if (mode == 1u) {
            /* Byte overwrite */
            size_t pos = (size_t)prng_u32(rng, (uint32_t)len);
            buf[pos] = (uint8_t)prng_next(rng);
        } else if (mode == 2u && len >= 4u) {
            /* Interesting 32-bit integer injection */
            size_t pos = (size_t)prng_u32(rng, (uint32_t)(len - 3u));
            uint32_t v = kInteresting[prng_u32(rng, (uint32_t)(sizeof(kInteresting) / sizeof(kInteresting[0])))];
            buf[pos + 0u] = (uint8_t)(v & 0xFFu);
            buf[pos + 1u] = (uint8_t)((v >> 8) & 0xFFu);
            buf[pos + 2u] = (uint8_t)((v >> 16) & 0xFFu);
            buf[pos + 3u] = (uint8_t)((v >> 24) & 0xFFu);
        } else if (mode == 3u && len >= 2u) {
            /* Truncate */
            len = 1u + (size_t)prng_u32(rng, (uint32_t)len);
        } else if (mode == 4u && len < cap) {
            /* Extend with random tail */
            size_t add = 1u + (size_t)prng_u32(rng, (uint32_t)((cap - len) > 64u ? 64u : (cap - len)));
            fill_random(rng, buf + len, add);
            len += add;
        } else if (len >= 8u) {
            /* Splice/copy internal slice */
            size_t src = (size_t)prng_u32(rng, (uint32_t)(len - 4u));
            size_t dst = (size_t)prng_u32(rng, (uint32_t)(len - 4u));
            size_t n   = 1u + (size_t)prng_u32(rng, 4u);
            memmove(buf + dst, buf + src, n);
        }
    }
    *io_len = len;
}

static void seed_vfct(uint8_t *buf, size_t *len) {
    memset(buf, 0, 256u);
    memcpy(buf, "VFCT", 4u);
    buf[4] = 0x00u; buf[5] = 0x01u; /* len = 256 */
    buf[52] = 76u;                  /* VBIOSImageOffset */
    buf[76 + 12] = 0x02u; buf[76 + 13] = 0x10u; /* 0x1002 */
    buf[76 + 14] = 0x4Eu; buf[76 + 15] = 0x16u; /* 0x164E */
    buf[76 + 24] = 128u;
    buf[76 + 28] = 0x55u; buf[76 + 29] = 0xAAu;
    uint8_t sum = 0u;
    for (size_t i = 0u; i < 256u; ++i) {
        sum = (uint8_t)(sum + buf[i]);
    }
    buf[9] = (uint8_t)(0u - sum);
    *len = 256u;
}

static void seed_atom(uint8_t *buf, size_t *len) {
    memset(buf, 0, 512u);
    buf[0] = 0x55u; buf[1] = 0xAAu; buf[2] = 1u;
    buf[0x48] = 0x80u;
    buf[0x80] = 36u;
    memcpy(buf + 0x84, "ATOM", 4u);
    *len = 512u;
}

static void seed_ipdisc(uint8_t *buf, size_t *len) {
    memset(buf, 0, 256u);
    buf[0] = 0x45u; buf[1] = 0x45u; buf[2] = 0x50u; buf[3] = 0x28u; /* GAPU_IPDISC_BINARY_SIG */
    buf[4] = 2u;
    buf[10] = 0x00u; buf[11] = 0x01u; /* total = 256 */
    buf[12] = 1u;
    buf[16] = 64u;
    buf[20] = 192u;
    memcpy(buf + 64u, "IPDS", 4u);
    buf[68] = 3u;
    buf[70] = 192u;
    buf[76] = 1u;
    buf[80] = 128u;
    *len = 256u;
}

static void seed_edid(uint8_t *buf, size_t *len) {
    gapu_edid_build_vfb(buf, 0u);
    memset(buf + 128u, 0, 128u);
    buf[126] = 1u;
    buf[128] = 0x02u;
    buf[129] = 0x03u;
    buf[130] = 4u;
    *len = 256u;
}

static void seed_macho(uint8_t *buf, size_t *len) {
    memset(buf, 0, 256u);
    buf[0] = 0xCFu; buf[1] = 0xFAu; buf[2] = 0xEDu; buf[3] = 0xFEu;
    buf[4] = 0x07u; buf[7] = 0x01u;
    buf[16] = 1u;
    buf[20] = 72u;
    buf[32] = 0x19u; buf[36] = 72u;
    memcpy(buf + 40u, "__TEXT", 6u);
    *len = 128u;
}

static void seed_av1(uint8_t *buf, size_t *len) {
    static const uint8_t kAv1[] = {
        0x0Au, 0x0Bu, 0x00u, 0x00u, 0x00u, 0x42u, 0xABu, 0xBFu, 0xC3u, 0x77u, 0x6Bu, 0xE4u, 0x40u,
        0x32u, 0x08u, 0x10u, 0x00u, 0x00u, 0x00u, 0xAAu, 0xBBu, 0xCCu, 0xDDu
    };
    memcpy(buf, kAv1, sizeof(kAv1));
    *len = sizeof(kAv1);
}

static void seed_vp9(uint8_t *buf, size_t *len) {
    static const uint8_t kVp9[] = {
        0x82u, 0x49u, 0x83u, 0x42u, 0x00u, 0x01u, 0x3Fu, 0x00u, 0xEFu, 0x00u,
        0x00u, 0x00u, 0x00u, 0x00u, 0x04u, 0x11u, 0x22u, 0x33u, 0x44u
    };
    memcpy(buf, kVp9, sizeof(kVp9));
    *len = sizeof(kVp9);
}

int main(int argc, char **argv) {
    uint64_t iters = 20000u;
    uint64_t seed  = 0x610A610A5EEDULL;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--iters") == 0 && i + 1 < argc) {
            iters = strtoull(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            seed = strtoull(argv[++i], NULL, 0);
        } else {
            fprintf(stderr, "Usage: %s [--iters N] [--seed U64]\n", argv[0]);
            return 2;
        }
    }

    prng_t rng = { seed ? seed : 1ULL };
    uint8_t buf[1024];
    uint8_t aux_out[1024];

    for (uint64_t iter = 0u; iter < iters; ++iter) {
        uint32_t target = (uint32_t)(iter % 8u);
        size_t len = 0u;
        bool structured = ((iter & 3u) != 3u);

        if (!structured) {
            len = (size_t)prng_u32(&rng, (uint32_t)sizeof(buf) + 1u);
            if (len > 0u) {
                fill_random(&rng, buf, len);
            }
        } else {
            switch (target) {
            case 0u: seed_vfct(buf, &len);   break;
            case 1u: seed_atom(buf, &len);   break;
            case 2u: seed_ipdisc(buf, &len); break;
            case 3u: seed_edid(buf, &len);   break;
            case 4u: seed_macho(buf, &len);  break;
            case 5u:
                len = GAPU_IH52_IV_BYTES;
                fill_random(&rng, buf, len);
                break;
            case 6u: seed_av1(buf, &len);    break;
            case 7u: seed_vp9(buf, &len);    break;
            default: break;
            }
            mutate_buffer(&rng, buf, &len, sizeof(buf));
        }

        switch (target) {
        case 0u: {
            gapu_vfct_image_t img;
            (void)gapu_vfct_extract_vbios(buf, len, 0x1002u, 0x164Eu, &img);
            (void)gapu_vfct_extract_vbios(buf, len, 0x1002u, 0u, &img);
            break;
        }
        case 1u: {
            gapu_atom_info_t info;
            size_t out_len = 0u;
            (void)gapu_atom_inspect(buf, len, &info);
            (void)gapu_atom_augment_vbios(buf, len, aux_out, sizeof(aux_out), &out_len);
            /* Also exercise firmware header slicers on arbitrary buffers. */
            gapu_fw_common_t com;
            gapu_fw_rlc_t rlc;
            gapu_fw_ta_entry_t ta;
            gapu_fw_gfx_t gfx;
            gapu_fw_dmcub_t dm;
            (void)gapu_fw_parse_common(buf, len, &com);
            (void)gapu_fw_parse_rlc_v2(buf, len, &rlc);
            (void)gapu_fw_ta_v2_count(buf, len);
            (void)gapu_fw_find_ta_v2(buf, len, 1u, &ta);
            (void)gapu_fw_parse_gfx_v1(buf, len, &gfx);
            (void)gapu_fw_parse_dmcub(buf, len, &dm);
            break;
        }
        case 2u: {
            gapu_ipdisc_view_t view;
            if (gapu_ipdisc_parse(buf, len, &view) == GAPU_IPDISC_OK) {
                gapu_ip_entry_t ip;
                uint32_t reg_off = 0u;
                (void)gapu_ipdisc_find_ip(buf, len, &view, GAPU_HWID_GC, 0u, &ip);
                (void)gapu_ipdisc_reg_byte_offset(buf, len, &view, GAPU_HWID_DMU, 0u, 2u, 0x1B41u, &reg_off);
            }
            /* Also exercise x86_64 ABI instruction probes on arbitrary bytes. */
            uint32_t off = 0u, a = 0u, b = 0u, c = 0u;
            gapu_psp_sw_layout_t psp_sw;
            gapu_smu_sw_layout_t smu_sw;
            gapu_ipconfig_layout_t ipcfg;
            gapu_hwmem_vram_layout_t hwmem;
            gapu_vidmem_layout_t vidmem;
            (void)gapu_probe_ttl_icm_offset(buf, len, buf, len, &off);
            (void)gapu_probe_psp_asic_offset(buf, len, &off);
            (void)gapu_probe_psp_staging_offsets(buf, len, &a, &b);
            (void)gapu_probe_psp_sw_layout(buf, len, &psp_sw);
            (void)gapu_probe_psp_hw_table(buf, len, &a, &b, &c);
            (void)gapu_probe_smu_sw_layout(buf, len, &smu_sw);
            (void)gapu_probe_smu_hw_table(buf, len, &a, &b, &c);
            (void)gapu_probe_ipconfig_layout(buf, len, &ipcfg);
            (void)gapu_probe_vm_fb_offset(buf, len, &off);
            (void)gapu_probe_hwmem_vram_layout(buf, len, &hwmem);
            (void)gapu_probe_vidmem_layout(buf, len, &vidmem);
            break;
        }
        case 3u: {
            uint32_t w = 0u, h = 0u;
            (void)gapu_edid_validate(buf, len);
            (void)gapu_edid_preferred_size(buf, len, &w, &h);
            gapu_dcn_edid_info_t einfo;
            if (gapu_dcn_parse_edid(buf, len, &einfo)) {
                uint8_t eld[GAPU_ELD_MAX_SIZE];
                size_t eld_len = 0u;
                (void)gapu_hdau_build_eld_v2(&einfo, 0x1234ULL, GAPU_ELD_CONN_HDMI, eld, &eld_len);
            }
            /* Fuzz DCN DMCUB CW translation, Inbox1 validation, and HPD decoders. */
            gapu_dmcub_hw_state_t dmhw;
            memset(&dmhw, 0, sizeof(dmhw));
            if (len > 0u) {
                memcpy(&dmhw, buf, len < sizeof(dmhw) ? len : sizeof(dmhw));
            }
            uint64_t mc_addr = 0ULL;
            uint8_t  cw_idx  = 0u;
            gapu_dmcub_inbox1_info_t ib1;
            (void)gapu_dcn_dmcub_translate_cw_to_mc(dmhw.cw, dmhw.inbox1_base, dmhw.inbox1_size,
                                                    &mc_addr, &cw_idx);
            (void)gapu_dcn_dmcub_validate_inbox1(&dmhw, prng_next(&rng), prng_next(&rng), &ib1);
            gapu_dcn_hpd_status_t hst;
            uint32_t hidx = 0u;
            bool is_rx = false;
            (void)gapu_dcn_hpd_parse_status(dmhw.cntl, &hst);
            (void)gapu_dcn_hpd_decode_iv((uint8_t)(dmhw.cntl & 0xFFu),
                                         (uint8_t)((dmhw.cntl >> 8) & 0xFFu),
                                         dmhw.cntl2, &hidx, &is_rx);
            break;
        }
        case 4u: {
            uint32_t ncmds = 0u, szcmds = 0u;
            size_t total = 0u;
            gapu_macho_text_bounds_t bounds;
            gapu_dyld_infos_header_t dh;
            gapu_dyld_image_entry_t de;
            (void)gapu_macho64_parse_header(buf, len, &ncmds, &szcmds, &total);
            (void)gapu_macho64_find_text_segment(buf, len, prng_next(&rng), &bounds);
            (void)gapu_dyld_parse_all_image_infos(buf, len, &dh);
            (void)gapu_dyld_parse_image_entry(buf, len, (size_t)prng_u32(&rng, 16u), &de);
            (void)gapu_umd_match_image_path((const char *)buf, len);
            break;
        }
        case 5u: {
            uint8_t iv_raw[GAPU_IH52_IV_BYTES];
            memset(iv_raw, 0, sizeof(iv_raw));
            if (len > 0u) {
                memcpy(iv_raw, buf, len < sizeof(iv_raw) ? len : sizeof(iv_raw));
            }
            gapu_ih52_iv_t iv;
            if (gapu_ih52_decode_iv_bytes(iv_raw, &iv)) {
                uint32_t ids[2];
                uint32_t idx = 0u;
                (void)gapu_ih52_iv_to_apple_irqs(&iv, ids);
                (void)gapu_ih52_iv_to_vbl_head(&iv, &idx);
                (void)gapu_ih52_iv_to_hpd_index(&iv, &idx);
            }
            /* Fuzz VCN MMHUB AGP translation and PSP 13 FW mapping. */
            gapu_vcn_agp_aperture_t agp;
            agp.agp_base = (uint32_t)prng_next(&rng);
            agp.agp_bot  = (uint32_t)prng_next(&rng);
            agp.agp_top  = (uint32_t)prng_next(&rng);
            uint64_t agp_mc = 0ULL;
            (void)gapu_vcn_agp_translate(&agp, prng_next(&rng), prng_next(&rng), &agp_mc);
            gapu_psp_hw_fw_type_t psp_hw = GAPU_PSP_HW_FW_NONE;
            bool psp_skip = false;
            uint32_t fw_id = (len >= 4u)
                                 ? ((uint32_t)buf[0] | ((uint32_t)buf[1] << 8) |
                                    ((uint32_t)buf[2] << 16) | ((uint32_t)buf[3] << 24))
                                 : (uint32_t)prng_next(&rng);
            (void)gapu_psp13_map_apple_fw_type(fw_id, (iter & 1u) != 0u, &psp_hw, &psp_skip);
            (void)gapu_psp13_should_skip_hw_fw((gapu_psp_hw_fw_type_t)(fw_id & 0xFFu), (iter & 1u) != 0u);
            break;
        }
        case 6u: {
            uint32_t leb = 0u;
            size_t used = 0u;
            gapu_av1_obu_header_t oh;
            gapu_av1_seq_hdr_t seq;
            gapu_av1_frame_hdr_t frm;
            memset(&seq, 0, sizeof(seq));
            (void)gapu_av1_read_leb128(buf, len, &leb, &used);
            (void)gapu_av1_read_obu_header(buf, len, &oh);
            (void)gapu_av1_parse_seq_header(buf, len, &seq);
            (void)gapu_av1_parse_av1c_config(buf, len, &seq);
            (void)gapu_av1_parse_packet(buf, len, &seq, NULL, &frm);
            break;
        }
        case 7u: {
            gapu_vp9_superframe_t sf;
            gapu_vp9_frame_hdr_t vhdr;
            if (gapu_vp9_parse_superframe(buf, len, &sf) == GAPU_CODEC_OK) {
                for (uint8_t f = 0u; f < sf.num_frames; ++f) {
                    if ((size_t)sf.frame_offsets[f] <= len &&
                        (size_t)sf.frame_sizes[f] <= len - (size_t)sf.frame_offsets[f]) {
                        (void)gapu_vp9_parse_frame_header(buf + sf.frame_offsets[f],
                                                          sf.frame_sizes[f], NULL, &vhdr);
                    }
                }
            }
            (void)gapu_vp9_parse_frame_header(buf, len, NULL, &vhdr);
            break;
        }
        default:
            break;
        }
    }

    printf("PASS: GarnetAPU deterministic parser fuzzer (%llu iterations, seed=0x%llx)\n",
           (unsigned long long)iters, (unsigned long long)seed);
    return 0;
}
