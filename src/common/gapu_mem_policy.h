/* SPDX-License-Identifier: MIT */
#ifndef GARNETAPU_MEM_POLICY_H
#define GARNETAPU_MEM_POLICY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Mechanism B Shared-RAM policy & PTE encoding (verified in Tahoe 25G332
 * AMDRadeonX6000_AMDHWMemory + AMDGFX10VMM::getPTEValue).
 */
#define GAPU_DMA_ADDR_MASK_44BIT    0x00000FFFFFFFFFFFULL /* 16 TiB APU DMA limit */
#define GAPU_PTE_ADDR_MASK_48BIT    0x0000FFFFFFFFF000ULL
#define GAPU_SYSMEM_PA_SENTINEL_BIT (1ULL << 62)

/* VmMapFlags bits verified in AMDRadeonX6000_AMDGFX10VMM::getPTEValue (25G332). */
#define GAPU_VM_FLAG_READABLE       0x001u
#define GAPU_VM_FLAG_WRITEABLE      0x002u
#define GAPU_VM_FLAG_EXECUTABLE     0x004u
#define GAPU_VM_FLAG_SYSTEM         0x008u
#define GAPU_VM_FLAG_MTYPE_NC       0x010u /* 0 => MTYPE_UC (3<<48), 1 => MTYPE_NC (0) */
#define GAPU_VM_FLAG_SNOOPED        0x020u
#define GAPU_VM_FLAG_TMZ            0x100u

/* Hardware GFX10 PTE bits */
#define GAPU_PTE_VALID              (1ULL << 0)
#define GAPU_PTE_SYSTEM             (1ULL << 1)
#define GAPU_PTE_SNOOPED            (1ULL << 2)
#define GAPU_PTE_EXECUTABLE         (1ULL << 4)
#define GAPU_PTE_READABLE           (1ULL << 5)
#define GAPU_PTE_WRITEABLE          (1ULL << 6)
#define GAPU_PTE_MTYPE_UC           (3ULL << 48)
#define GAPU_PTE_TMZ                (1ULL << 58)

typedef struct {
    uint64_t real_uma_bytes;        /* CPU-visible lower pool (+0x48 / +0x68) */
    uint64_t virtual_vram_bytes;    /* Total reported VRAM (+0x40 / IOAccelConfig+0x20) */
    uint64_t upper_sysmem_bytes;    /* GPU-only upper pool (+0x70) */
    uint64_t fb_offset_bytes;       /* Non-zero aligned ATY,fb_offset inside real UMA */
    uint32_t fb_size_bytes;         /* Reserved scanout size inside real UMA */
    bool     mech_b_enabled;
} gapu_mem_plan_t;

/* Compute Mechanism B split-VRAM plan from BIOS UMA size and host DDR5 RAM size. */
void gapu_plan_shared_ram(uint64_t         real_uma_bytes,
                          uint64_t         host_ram_bytes,
                          bool             disable_gtt_flag,
                          gapu_mem_plan_t *out_plan);

/* Check if a virtual VRAM MC offset lies inside the Mechanism B upper invisible pool. */
bool gapu_is_upper_vram_addr(uint64_t mc_base,
                             uint64_t real_uma_bytes,
                             uint64_t virtual_vram_bytes,
                             uint64_t addr);

/* Tag/untag a 44-bit DMA physical address with the private Mechanism B sentinel bit. */
bool     gapu_tag_sysmem_dma_pa(uint64_t dma_pa, uint64_t *out_tagged);
bool     gapu_is_tagged_sysmem_pa(uint64_t addr);
uint64_t gapu_strip_sysmem_pa_tag(uint64_t addr);

/* Reference GFX10 PTE encoder matching Tahoe 25G332 AMDGFX10VMM::getPTEValue. */
uint64_t gapu_encode_gfx10_pte(uint64_t phys_addr,
                               uint32_t vm_map_flags,
                               uint32_t frag_size,
                               bool     pde_as_pte);

#ifdef __cplusplus
}
#endif

#endif /* GARNETAPU_MEM_POLICY_H */
