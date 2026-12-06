/* SPDX-License-Identifier: MIT */
#include "gapu_ip_norm.h"
#include "gapu_ipdisc.h"

#include <string.h>

/* Inverse of Tahoe 25G332 AMDRadeonX6000HWLibs _get_hw_block_type(amd_hwid). */
uint16_t gapu_apple_hwblock_to_hwid(uint32_t apple_hw_block_type) {
    switch (apple_hw_block_type) {
    case 4u:  return GAPU_HWID_MP1;
    case 6u:  return GAPU_HWID_THM;
    case 7u:  return GAPU_HWID_SMUIO;
    case 11u: return GAPU_HWID_GC;
    case 12u: return GAPU_HWID_VCN;
    case 16u: return GAPU_HWID_DMU;
    case 27u: return GAPU_HWID_MMHUB;
    case 28u: return GAPU_HWID_ATHUB;
    case 33u: return GAPU_HWID_OSSSYS;
    case 34u: return GAPU_HWID_HDP;
    case 35u: return GAPU_HWID_SDMA0;
    case 66u: return GAPU_HWID_NBIF;
    case 70u: return GAPU_HWID_UMC;
    case 75u: return GAPU_HWID_MP0;
    default:  return 0u;
    }
}

bool gapu_normalize_ip_version(uint16_t hw_id,
                               uint8_t *major,
                               uint8_t *minor,
                               uint8_t *rev) {
    if (major == NULL || minor == NULL || rev == NULL) {
        return false;
    }

    uint8_t mj = *major;
    uint8_t mn = *minor;
    uint8_t rv = *rev;

    switch (hw_id) {
    case GAPU_HWID_GC:
        /* GC 10.3.6 (Raphael/Granite Ridge) & 10.3.7 (Mendocino) -> 10.3.3 (HWLibs APU path). */
        if (mj == 10u && mn == 3u && (rv == 6u || rv == 7u)) {
            *rev = 3u;
            return true;
        }
        return false;

    case GAPU_HWID_MP0:
        /* PSP 13.0.5 / 13.0.8 -> 11.0.11 (HWLibs Navi2x PSP table entry). */
        if (mj == 13u) {
            *major = 11u;
            *minor = 0u;
            *rev   = 11u;
            return true;
        }
        return false;

    case GAPU_HWID_SDMA0:
        /* SDMA 5.2.6 / 5.2.7 -> 5.2.3 (HWLibs dormant Rembrandt slot). */
        if (mj == 5u && mn == 2u && (rv == 6u || rv == 7u)) {
            *rev = 3u;
            return true;
        }
        return false;

    case GAPU_HWID_NBIF:
        /* NBIO 7.7.0 (desktop AM5), 7.3.0 (Dragon Range), 7.5.1 (Mendocino) -> 7.2.0. */
        if (mj == 7u && (mn == 7u || mn == 3u || mn == 5u)) {
            *minor = 2u;
            *rev   = 0u;
            return true;
        }
        return false;

    case GAPU_HWID_MMHUB:
        /* MMHUB 2.4.0 / 2.4.1 -> 2.3.0 (triggers _mmhub_2_3_0_initialize_registers in HWLibs). */
        if (mj == 2u && mn == 4u) {
            *minor = 3u;
            *rev   = 0u;
            return true;
        }
        return false;

    case GAPU_HWID_ATHUB:
        if (mj == 2u && mn == 4u && rv != 0u) {
            *rev = 0u;
            return true;
        }
        return false;

    case GAPU_HWID_UMC:
        if (mj == 9u && mn == 5u) {
            *major = 8u;
            *minor = 11u;
            *rev   = 0u;
            return true;
        }
        return false;

    case GAPU_HWID_SMUIO:
        if (mj == 13u && mn == 0u && (rv == 5u || rv == 9u || rv == 10u)) {
            *rev = 1u;
            return true;
        }
        return false;

    case GAPU_HWID_VCN:
        /* VCN 3.1.2 -> 3.1.1 (maps to ativvaxy_vcn3_1.dat in HWLibs). */
        if (mj == 3u && mn == 1u && rv == 2u) {
            *rev = 1u;
            return true;
        }
        return false;

    case GAPU_HWID_DMU:
        /* DCN 3.1.5 / 3.1.6 -> 3.1.2. */
        if (mj == 3u && mn == 1u && (rv == 5u || rv == 6u)) {
            *rev = 2u;
            return true;
        }
        return false;

    default:
        return false;
    }
}

uint32_t gapu_normalize_gc_hw_version(uint32_t gc_ver_word) {
    /* Map GC 10.3.3 / 10.3.6 / 10.3.7 -> Navi 23 (10.3.4 = 0x0A0304). */
    if (gc_ver_word == 0x0A0303u || gc_ver_word == 0x0A0306u || gc_ver_word == 0x0A0307u) {
        return 0x0A0304u;
    }
    return gc_ver_word;
}

void gapu_fill_mmhub23_vm_regs(uint32_t                  mmhub_seg1_base_dwords,
                               gapu_gfx10_vm_hub_regs_t *out_regs) {
    if (out_regs == NULL) {
        return;
    }
    memset(out_regs, 0, sizeof(*out_regs));

    const uint32_t b = mmhub_seg1_base_dwords;

    /* Verified Tahoe 25G332 MMHUB 2.3/2.4 layout (segment 1, +0x80 shift over MMHUB 2.1.1). */
    out_regs->l1_tlb_cntl = b + 0x8F3u;
    out_regs->l2_cntl     = b + 0x700u;
    out_regs->l2_cntl2    = b + 0x701u;
    out_regs->l2_cntl3    = b + 0x702u;
    out_regs->l2_cntl4    = b + 0x718u;

    for (uint32_t i = 0u; i < 7u; ++i) {
        out_regs->fault_regs[i] = b + 0x708u + i;
    }

    for (uint32_t i = 0u; i < 16u; ++i) {
        out_regs->vmid[i].pt_base_lo  = b + 0x940u + i * 8u;
        out_regs->vmid[i].pt_base_hi  = b + 0x941u + i * 8u;
        out_regs->vmid[i].pt_start_lo = b + 0x942u + i * 8u;
        out_regs->vmid[i].pt_start_hi = b + 0x943u + i * 8u;
        out_regs->vmid[i].pt_end_lo   = b + 0x944u + i * 8u;
        out_regs->vmid[i].pt_end_hi   = b + 0x945u + i * 8u;
        out_regs->vmid[i].cntl        = b + 0x740u + i;
    }

    for (uint32_t e = 0u; e < 18u; ++e) {
        out_regs->inv_eng[e].addr_range_lo = b + 0xA03u + e * 8u;
        out_regs->inv_eng[e].addr_range_hi = b + 0xA04u + e * 8u;
        out_regs->inv_eng[e].req           = b + 0xA01u + e * 8u;
        out_regs->inv_eng[e].ack           = b + 0xA02u + e * 8u;
        out_regs->inv_eng[e].sem           = b + 0xA00u + e * 8u;
    }
}
