/* SPDX-License-Identifier: MIT */
#ifndef GARNETAPU_IP_NORM_H
#define GARNETAPU_IP_NORM_H

#include "gapu_asic.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Exact 214-dword AMD_GFX10_VM_REGS_PER_HUB layout verified in Tahoe 25G332
 * AMDRadeonX6000_AMDMMHub_2_1_1::fillVMRegisters (0x358 bytes).
 */
typedef struct {
    uint32_t pt_base_lo;
    uint32_t pt_base_hi;
    uint32_t pt_start_lo;
    uint32_t pt_start_hi;
    uint32_t pt_end_lo;
    uint32_t pt_end_hi;
    uint32_t cntl;
} gapu_vm_context_regs_t;

typedef struct {
    uint32_t addr_range_lo;
    uint32_t addr_range_hi;
    uint32_t req;
    uint32_t ack;
    uint32_t sem;
} gapu_vm_inv_eng_regs_t;

typedef struct {
    uint32_t               l1_tlb_cntl;     /* +0x000: MMMC_VM_MX_L1_TLB_CNTL */
    uint32_t               l2_cntl;         /* +0x004 */
    uint32_t               l2_cntl2;        /* +0x008 */
    uint32_t               l2_cntl3;        /* +0x00c */
    uint32_t               l2_cntl4;        /* +0x010 */
    uint32_t               fault_regs[7];   /* +0x014..+0x02c */
    gapu_vm_context_regs_t vmid[16];        /* +0x030..+0x1ec */
    gapu_vm_inv_eng_regs_t inv_eng[18];     /* +0x1f0..+0x354 */
} gapu_gfx10_vm_hub_regs_t;

/* Map Apple AMDRadeonX6000HWLibs internal hw_block_type -> AMD IP Discovery HWID (0 if unknown). */
uint16_t gapu_apple_hwblock_to_hwid(uint32_t apple_hw_block_type);

/*
 * Normalize an APU IP Discovery version tuple (hw_id, major, minor, rev) to the
 * Rembrandt/Navi 23 tuple recognized by Apple's AMDRadeonX6000HWLibs, while
 * leaving MMIO base addresses untouched. Returns true if the tuple was rewritten.
 */
bool gapu_normalize_ip_version(uint16_t hw_id,
                               uint8_t *major,
                               uint8_t *minor,
                               uint8_t *rev);

/* Map GC 10.3.6 / 10.3.7 (0xa0306 / 0xa0307) HW version word -> Navi 23 (0xa0304). */
uint32_t gapu_normalize_gc_hw_version(uint32_t gc_ver_word);

/* Populate all 214 MMHUB 2.3/2.4 VM registers anchored at MMHUB IP Discovery segment 1. */
void gapu_fill_mmhub23_vm_regs(uint32_t mmhub_seg1_base_dwords,
                               gapu_gfx10_vm_hub_regs_t *out_regs);

#ifdef __cplusplus
}
#endif

#endif /* GARNETAPU_IP_NORM_H */
