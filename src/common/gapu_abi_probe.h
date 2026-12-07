/* SPDX-License-Identifier: MIT */
#ifndef GARNETAPU_ABI_PROBE_H
#define GARNETAPU_ABI_PROBE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Runtime x86_64 instruction-level ABI offset extractors for Apple AMDRadeonX6000*
 * and AMDRadeonX6000HWLibs kexts. Allows GarnetAPU to dynamically adapt across macOS
 * sub-versions (15.x / 26.0..26.x+) and fail closed instead of blind-writing shifted
 * struct fields.
 */

typedef struct {
    uint32_t ctx_size;
    uint32_t init_in_size;
    uint32_t init_out_size;
} gapu_smu_sw_layout_t;

typedef struct {
    uint32_t ctx_size;
    uint32_t init_in_size;
    uint32_t init_out_size;
} gapu_psp_sw_layout_t;

typedef struct {
    uint32_t num_slots_off;
    uint32_t array_start_off;
    uint32_t slot_stride;
} gapu_ipconfig_layout_t;

typedef struct {
    uint32_t hw_iface_off;
    uint32_t total_off;
    uint32_t visible_off;
    uint32_t mc_base_off;
} gapu_hwmem_vram_layout_t;

typedef struct {
    uint32_t size_off;
    uint32_t hw_mem_off;
} gapu_vidmem_layout_t;

/* Cross-validate AmdTtlServices::icmCallbacks offset from icmRegisterInterrupt + icmUnregisterInterrupt. */
bool gapu_probe_ttl_icm_offset(const uint8_t *reg_code,
                               size_t         reg_len,
                               const uint8_t *unreg_code,
                               size_t         unreg_len,
                               uint32_t      *out_offset);

/* Extract pspCtx::asicType dword offset from _psp_asic_type_init (>=2 enum stores to same offset). */
bool gapu_probe_psp_asic_offset(const uint8_t *code,
                                size_t         len,
                                uint32_t      *out_offset);

/* Extract pspCtx staging buffer (mc_addr, cpu_ptr) offsets from _psp_allocate_private_mem. */
bool gapu_probe_psp_staging_offsets(const uint8_t *code,
                                    size_t         len,
                                    uint32_t      *out_mc_off,
                                    uint32_t      *out_cpu_off);

/* Extract pspCtx allocation size and initIn/initOut struct sizes from _psp_sw_init. */
bool gapu_probe_psp_sw_layout(const uint8_t        *code,
                              size_t                len,
                              gapu_psp_sw_layout_t *out);

/* Extract hwOut callback pointer range [min_off..max_off] from _psp_hw_init. */
bool gapu_probe_psp_hw_table(const uint8_t *code,
                             size_t         len,
                             uint32_t      *out_min_off,
                             uint32_t      *out_max_off,
                             uint32_t      *out_count);

/* Extract smuCtx allocation size and initIn/initOut struct sizes from _smu_sw_init. */
bool gapu_probe_smu_sw_layout(const uint8_t        *code,
                              size_t                len,
                              gapu_smu_sw_layout_t *out);

/* Extract fnTableOut callback pointer range [min_off..max_off] from _smu_hw_init. */
bool gapu_probe_smu_hw_table(const uint8_t *code,
                             size_t         len,
                             uint32_t      *out_min_off,
                             uint32_t      *out_max_off,
                             uint32_t      *out_count);

/* Extract ipConfig numSlots/arrayStart/slotStride from _ipconfig_get_ip_discovery_info. */
bool gapu_probe_ipconfig_layout(const uint8_t          *code,
                                size_t                  len,
                                gapu_ipconfig_layout_t *out);

/* Extract vmCtx UMA fb_offset store offset following (reg << 24) in _vm_10_1_get_uma_physical_fb_offset. */
bool gapu_probe_vm_fb_offset(const uint8_t *code,
                             size_t         len,
                             uint32_t      *out_offset);

/* Extract AMDRadeonX6000_AMDHWMemory offsets from initVRAMInfo(). */
bool gapu_probe_hwmem_vram_layout(const uint8_t            *code,
                                  size_t                    len,
                                  gapu_hwmem_vram_layout_t *out);

/* Extract AMDRadeonX6000_AMDAccelVidMemory offsets from getPhysicalSegment(). */
bool gapu_probe_vidmem_layout(const uint8_t        *code,
                              size_t                len,
                              gapu_vidmem_layout_t *out);

#ifdef __cplusplus
}
#endif

#endif /* GARNETAPU_ABI_PROBE_H */
