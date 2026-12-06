/* SPDX-License-Identifier: MIT */
#include "gapu_mem_policy.h"
#include "gapu_contract.h"

#include <string.h>

#define GAPU_MIN_VIRTUAL_VRAM (2ULL << 30) /* 2 GiB floor when host RAM allows */
#define GAPU_MAX_VIRTUAL_VRAM (8ULL << 30) /* 8 GiB cap for Mechanism B upper pool */
#define GAPU_VFB_RESERVE_4K   (32u * 1024u * 1024u) /* 3840*2160*4 ~= 31.6 MiB */
#define GAPU_VFB_RESERVE_MIN  (8u * 1024u * 1024u)

void gapu_plan_shared_ram(uint64_t         real_uma_bytes,
                          uint64_t         host_ram_bytes,
                          bool             disable_gtt_flag,
                          gapu_mem_plan_t *out_plan) {
    if (out_plan == NULL) {
        return;
    }
    memset(out_plan, 0, sizeof(*out_plan));

    out_plan->real_uma_bytes     = real_uma_bytes;
    out_plan->virtual_vram_bytes = real_uma_bytes;

    /* Pick a strictly non-zero 2 MiB-aligned ATY,fb_offset inside real UMA floor. */
    if (real_uma_bytes >= (64ULL << 20)) {
        out_plan->fb_offset_bytes = 16ULL << 20; /* Leave first 16 MiB clear of FW/PT roots */
        out_plan->fb_size_bytes   = GAPU_VFB_RESERVE_4K;
    } else if (real_uma_bytes >= (16ULL << 20)) {
        out_plan->fb_offset_bytes = GAPU_FB_OFFSET_ALIGN_BYTES;
        out_plan->fb_size_bytes   = GAPU_VFB_RESERVE_MIN;
    }

    if (disable_gtt_flag || real_uma_bytes == 0u || host_ram_bytes < (4ULL << 30)) {
        out_plan->mech_b_enabled = false;
        return;
    }

    /* Target 25% of host DDR5 RAM, clamped to [2 GiB, 8 GiB], aligned to 256 MiB. */
    uint64_t target = host_ram_bytes / 4ULL;
    if (target < GAPU_MIN_VIRTUAL_VRAM) {
        target = GAPU_MIN_VIRTUAL_VRAM;
    }
    if (target > GAPU_MAX_VIRTUAL_VRAM) {
        target = GAPU_MAX_VIRTUAL_VRAM;
    }
    target &= ~((256ULL << 20) - 1ULL);

    if (target <= real_uma_bytes) {
        out_plan->mech_b_enabled = false;
        return;
    }

    out_plan->virtual_vram_bytes = target;
    out_plan->upper_sysmem_bytes = target - real_uma_bytes;
    out_plan->mech_b_enabled     = true;
}

bool gapu_is_upper_vram_addr(uint64_t mc_base,
                             uint64_t real_uma_bytes,
                             uint64_t virtual_vram_bytes,
                             uint64_t addr) {
    if (virtual_vram_bytes <= real_uma_bytes) {
        return false;
    }
    uint64_t upper_lo = mc_base + real_uma_bytes;
    uint64_t upper_hi = mc_base + virtual_vram_bytes;
    if (upper_lo < mc_base || upper_hi < upper_lo) {
        return false;
    }
    return addr >= upper_lo && addr < upper_hi;
}

bool gapu_tag_sysmem_dma_pa(uint64_t dma_pa, uint64_t *out_tagged) {
    if (out_tagged == NULL) {
        return false;
    }
    /* Must be page-aligned (4 KiB) and within 610M's 44-bit DMA mask (< 16 TiB). */
    if ((dma_pa & 0xFFFULL) != 0u || (dma_pa & ~GAPU_DMA_ADDR_MASK_44BIT) != 0u) {
        return false;
    }
    *out_tagged = dma_pa | GAPU_SYSMEM_PA_SENTINEL_BIT;
    return true;
}

bool gapu_is_tagged_sysmem_pa(uint64_t addr) {
    return (addr & GAPU_SYSMEM_PA_SENTINEL_BIT) != 0u;
}

uint64_t gapu_strip_sysmem_pa_tag(uint64_t addr) {
    return addr & ~GAPU_SYSMEM_PA_SENTINEL_BIT;
}

uint64_t gapu_encode_gfx10_pte(uint64_t phys_addr,
                               uint32_t vm_map_flags,
                               uint32_t frag_size,
                               bool     pde_as_pte) {
    uint64_t pte = (phys_addr & GAPU_PTE_ADDR_MASK_48BIT) | GAPU_PTE_VALID;

    if ((vm_map_flags & GAPU_VM_FLAG_SYSTEM) != 0u) {
        pte |= GAPU_PTE_SYSTEM;
    }
    if ((vm_map_flags & GAPU_VM_FLAG_SNOOPED) != 0u) {
        pte |= GAPU_PTE_SNOOPED;
    }
    if ((vm_map_flags & GAPU_VM_FLAG_EXECUTABLE) != 0u) {
        pte |= GAPU_PTE_EXECUTABLE;
    }
    if ((vm_map_flags & GAPU_VM_FLAG_READABLE) != 0u) {
        pte |= GAPU_PTE_READABLE;
    }
    if ((vm_map_flags & GAPU_VM_FLAG_WRITEABLE) != 0u) {
        pte |= GAPU_PTE_WRITEABLE;
    }
    pte |= ((uint64_t)(frag_size & 0x1Fu) << 7);

    if ((vm_map_flags & GAPU_VM_FLAG_MTYPE_NC) == 0u) {
        pte |= GAPU_PTE_MTYPE_UC;
    }
    if (pde_as_pte) {
        pte |= (1ULL << 54);
    }
    if ((vm_map_flags & GAPU_VM_FLAG_TMZ) != 0u) {
        pte |= GAPU_PTE_TMZ;
    }
    return pte;
}
