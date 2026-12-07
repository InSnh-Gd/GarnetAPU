/* SPDX-License-Identifier: MIT */
#ifndef GARNETAPU_PSP13_H
#define GARNETAPU_PSP13_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * MIT-licensed pure C11 PSP 13.0.5 (Raphael / Granite Ridge) and PSP 13.0.8
 * (Mendocino) KM ring and firmware loader core.
 *
 * Register offsets and ring/command wire formats are derived from AMD's
 * MIT-licensed Linux amdgpu headers (psp_gfx_if.h, mp_13_0_5_offset.h,
 * mp_13_0_8_offset.h, psp_v13_0.c).
 *
 * Hardware invariants enforced in this layer:
 *  - NEVER load or overwrite DMCUB (GFX_FW_TYPE_DMUB / Apple 0x23).
 *  - NEVER pass untranslated host physical addresses to MP0 (GPU MC only).
 *  - Skip discrete-only IPs (SMU, SDMA1, VCN1, RLC_P, tap delays) cleanly.
 *  - Honor no_vcn policy by skipping VCN0 and VCN0_RAM loads cleanly.
 */

/* MP0_BASE__INST0_SEG0 default dword base on PSP 13.0.5 / 13.0.8. */
#define GAPU_PSP13_MP0_SEG0_DEFAULT_DW 0x00016000u

/* MP0 C2PMSG register dword offsets relative to MP0_BASE__INST0_SEG0. */
#define GAPU_PSP13_REG_C2PMSG_64 0x0080u /* Ring control cmd / TOS ready/resp */
#define GAPU_PSP13_REG_C2PMSG_67 0x0083u /* GPCOM (KM) ring write ptr (dwords) */
#define GAPU_PSP13_REG_C2PMSG_69 0x0085u /* KM ring GPU MC addr [31:0] */
#define GAPU_PSP13_REG_C2PMSG_70 0x0086u /* KM ring GPU MC addr [63:32] */
#define GAPU_PSP13_REG_C2PMSG_71 0x0087u /* KM ring size in bytes */
#define GAPU_PSP13_REG_C2PMSG_81 0x0091u /* SOS sign-of-life (!= 0 => alive) */

/* C2PMSG_64 ring control commands and response flags (psp_gfx_if.h). */
#define GAPU_PSP13_CTRL_INIT_GPCOM_RING 0x00020000u
#define GAPU_PSP13_CTRL_DESTROY_RINGS   0x00030000u
#define GAPU_PSP13_CTRL_RESP_FLAG       0x80000000u
#define GAPU_PSP13_CTRL_STATUS_MASK     0x0000FFFFu

/* GPCOM ring command IDs (enum psp_gfx_cmd_id in psp_gfx_if.h). */
#define GAPU_PSP13_CMD_LOAD_TA      0x00000001u
#define GAPU_PSP13_CMD_UNLOAD_TA    0x00000002u
#define GAPU_PSP13_CMD_LOAD_ASD     0x00000004u
#define GAPU_PSP13_CMD_SETUP_TMR    0x00000005u
#define GAPU_PSP13_CMD_LOAD_IP_FW   0x00000006u
#define GAPU_PSP13_CMD_DESTROY_TMR  0x00000007u
#define GAPU_PSP13_CMD_PROG_REG     0x0000000Bu
#define GAPU_PSP13_CMD_LOAD_TOC     0x00000020u
#define GAPU_PSP13_CMD_AUTOLOAD_RLC 0x00000021u

#define GAPU_PSP13_CMD_BUF_VERSION  0x00000001u
#define GAPU_PSP13_CMD_BUF_SIZE     1024u
#define GAPU_PSP13_RING_SIZE_BYTES  4096u
#define GAPU_PSP13_RING_FRAME_BYTES 64u
#define GAPU_PSP13_STAGING_CAP      0x00100000u /* 1 MiB firmware staging buffer */
#define GAPU_PSP13_DEFAULT_TMR_SIZE 0x00400000u /* 4 MiB fallback TMR size */
#define GAPU_PSP13_TMR_ALIGN        0x00100000u /* 1 MiB TMR alignment */

/* Hardware MP0 firmware type IDs (enum psp_gfx_fw_type in psp_gfx_if.h). */
typedef enum {
    GAPU_PSP_HW_FW_NONE         = 0u,
    GAPU_PSP_HW_FW_CP_ME        = 1u,
    GAPU_PSP_HW_FW_CP_PFP       = 2u,
    GAPU_PSP_HW_FW_CP_CE        = 3u,
    GAPU_PSP_HW_FW_CP_MEC       = 4u,
    GAPU_PSP_HW_FW_CP_MEC_ME1   = 5u,
    GAPU_PSP_HW_FW_CP_MEC_ME2   = 6u,
    GAPU_PSP_HW_FW_RLC_G        = 8u,
    GAPU_PSP_HW_FW_SDMA0        = 9u,
    GAPU_PSP_HW_FW_SDMA1        = 10u,
    GAPU_PSP_HW_FW_VCN          = 13u,
    GAPU_PSP_HW_FW_SMU          = 18u,
    GAPU_PSP_HW_FW_RLC_SR_GPM   = 20u,
    GAPU_PSP_HW_FW_RLC_SR_SRM   = 21u,
    GAPU_PSP_HW_FW_RLC_SR_CNTL  = 22u,
    GAPU_PSP_HW_FW_TOC          = 24u,
    GAPU_PSP_HW_FW_RLC_P        = 25u,
    GAPU_PSP_HW_FW_RLC_IRAM     = 26u,
    GAPU_PSP_HW_FW_RLC_DRAM     = 48u,
    GAPU_PSP_HW_FW_VCN0_RAM     = 49u,
    GAPU_PSP_HW_FW_VCN1_RAM     = 50u,
    GAPU_PSP_HW_FW_DMUB         = 51u,
    GAPU_PSP_HW_FW_VCN1         = 58u,
} gapu_psp_hw_fw_type_t;

/* Apple AMDRadeonX6000HWLibs PSP firmware enum (verified on Tahoe 25G332). */
typedef enum {
    GAPU_APPLE_PSP_FW_SMU         = 0x01u,
    GAPU_APPLE_PSP_FW_CE          = 0x02u,
    GAPU_APPLE_PSP_FW_PFP         = 0x03u,
    GAPU_APPLE_PSP_FW_ME          = 0x04u,
    GAPU_APPLE_PSP_FW_MEC1_JT     = 0x05u,
    GAPU_APPLE_PSP_FW_MEC2_JT     = 0x06u,
    GAPU_APPLE_PSP_FW_MEC1        = 0x07u,
    GAPU_APPLE_PSP_FW_MEC2        = 0x08u,
    GAPU_APPLE_PSP_FW_RLC         = 0x0Bu,
    GAPU_APPLE_PSP_FW_SDMA0       = 0x0Cu,
    GAPU_APPLE_PSP_FW_SDMA1       = 0x0Du,
    GAPU_APPLE_PSP_FW_VCN0        = 0x0Eu,
    GAPU_APPLE_PSP_FW_RLC_P       = 0x16u,
    GAPU_APPLE_PSP_FW_RLC_SR_GPM  = 0x17u,
    GAPU_APPLE_PSP_FW_RLC_SR_SRM  = 0x18u,
    GAPU_APPLE_PSP_FW_RLC_SR_CNTL = 0x19u,
    GAPU_APPLE_PSP_FW_RLC_IRAM    = 0x1Au,
    GAPU_APPLE_PSP_FW_RLC_DRAM    = 0x1Bu,
    GAPU_APPLE_PSP_FW_VCN0_RAM    = 0x1Cu,
    GAPU_APPLE_PSP_FW_VCN1_RAM    = 0x1Du,
    GAPU_APPLE_PSP_FW_TAP_GLOBAL  = 0x1Eu,
    GAPU_APPLE_PSP_FW_TAP_SE0     = 0x1Fu,
    GAPU_APPLE_PSP_FW_TAP_SE1     = 0x20u,
    GAPU_APPLE_PSP_FW_TAP_SE2     = 0x21u,
    GAPU_APPLE_PSP_FW_TAP_SE3     = 0x22u,
    GAPU_APPLE_PSP_FW_DMCUB       = 0x23u,
    GAPU_APPLE_PSP_FW_VCN1        = 0x2Au,
    GAPU_APPLE_PSP_FW_TOC         = 0x37u,
} gapu_apple_psp_fw_type_t;

typedef enum {
    GAPU_PSP13_OK = 0,
    GAPU_PSP13_SKIPPED,           /* Intentionally skipped (DMCUB, no_vcn, discrete-only IP) */
    GAPU_PSP13_ERR_INVALID_ARG,
    GAPU_PSP13_ERR_SOS_NOT_ALIVE,
    GAPU_PSP13_ERR_ALLOC,
    GAPU_PSP13_ERR_TIMEOUT,
    GAPU_PSP13_ERR_IO,
    GAPU_PSP13_ERR_RING_FULL,
    GAPU_PSP13_ERR_TOS_STATUS,
    GAPU_PSP13_ERR_NOT_READY,
    GAPU_PSP13_ERR_TOO_LARGE,
} gapu_psp13_status_t;

/* Allocation domain hint for GPU MC memory callback. */
typedef enum {
    GAPU_PSP13_MEM_VISIBLE_VRAM   = 1u,
    GAPU_PSP13_MEM_INVISIBLE_VRAM = 2u,
    GAPU_PSP13_MEM_GART           = 3u,
} gapu_psp13_mem_domain_t;

/* GPU MC allocation descriptor owned by caller/callback. */
typedef struct {
    uint64_t gpu_mc_addr; /* Translated GPU MC address (NEVER raw host PA) */
    void    *cpu_ptr;     /* Kernel virtual pointer (may be NULL for invisible TMR) */
    void    *mem_handle;  /* Opaque allocator handle */
    size_t   size;
    uint32_t domain;      /* gapu_psp13_mem_domain_t */
    bool     is_carveout; /* True when backed by validated lower-UMA carveout */
} gapu_psp13_mc_buf_t;

/* Wire-format 64-byte GPCOM ring frame (struct psp_gfx_rb_frame). */
typedef struct {
    uint32_t cmd_buf_addr_lo;
    uint32_t cmd_buf_addr_hi;
    uint32_t cmd_buf_size;
    uint32_t fence_addr_lo;
    uint32_t fence_addr_hi;
    uint32_t fence_value;
    uint32_t sid_lo;
    uint32_t sid_hi;
    uint8_t  vmid;
    uint8_t  frame_type;
    uint8_t  reserved1[2];
    uint32_t reserved2[7];
} gapu_psp13_rb_frame_t;

/* Wire-format 96-byte GPCOM response block (struct psp_gfx_resp). */
typedef struct {
    uint32_t status;
    uint32_t session_id;
    uint32_t fw_addr_lo;
    uint32_t fw_addr_hi;
    uint32_t tmr_size;
    uint32_t reserved[11];
    uint32_t uresp[8];
} gapu_psp13_resp_t;

/* Wire-format 1024-byte GPCOM command/response buffer (struct psp_gfx_cmd_resp). */
typedef struct {
    uint32_t          buf_size;
    uint32_t          buf_version;
    uint32_t          cmd_id;
    uint32_t          resp_buf_addr_lo;
    uint32_t          resp_buf_addr_hi;
    uint32_t          resp_offset;
    uint32_t          resp_buf_size;
    uint32_t          payload[209]; /* 836 bytes: offset 28..864 */
    gapu_psp13_resp_t resp;         /* 96 bytes:  offset 864..960 */
    uint8_t           reserved_tail[64]; /* offset 960..1024 */
} gapu_psp13_cmd_resp_t;

/* Platform HAL callbacks decoupling pure C11 PSP core from XNU / host mocks. */
typedef struct {
    void *ctx;
    /* Read/write MP0 register at dword offset relative to MP0_BASE__INST0_SEG0. */
    bool (*mp0_read32)(void *ctx, uint32_t reg_dw_off, uint32_t *out_val);
    bool (*mp0_write32)(void *ctx, uint32_t reg_dw_off, uint32_t val);
    /* Allocate/free GPU-MC-mapped buffer (must return valid GPU MC address). */
    bool (*alloc_mc)(void                   *ctx,
                     size_t                  size,
                     uint32_t                align,
                     gapu_psp13_mem_domain_t domain,
                     gapu_psp13_mc_buf_t    *out_buf);
    void (*free_mc)(void *ctx, gapu_psp13_mc_buf_t *buf);
    /* Flush CPU writes to GPU-visible memory / invalidate CPU view of GPU writes. */
    void (*flush_mem)(void *ctx, const void *addr, size_t size);
    void (*invalidate_mem)(void *ctx, const void *addr, size_t size);
    /* Bounded busy-wait delay in microseconds. */
    void (*delay_us)(void *ctx, uint32_t us);
} gapu_psp13_ops_t;

typedef struct {
    bool     no_vcn;         /* Skip VCN0 / VCN0_RAM loads when true */
    uint32_t poll_step_us;   /* Delay per poll iteration (0 => default 200 us) */
    uint32_t poll_max_iters; /* Max iterations for ring/fence poll (0 => default 5000) */
} gapu_psp13_config_t;

#define GAPU_PSP13_MAX_TRACKED_FW 64u

typedef struct {
    bool     loaded;
    uint64_t fw_tmr_addr;
    uint32_t fw_size;
} gapu_psp13_fw_record_t;

typedef struct {
    gapu_psp13_ops_t       ops;
    gapu_psp13_config_t    cfg;
    bool                   initialized;
    bool                   sos_alive;
    bool                   ring_ready;
    bool                   tmr_ready;
    bool                   asd_loaded;
    bool                   rlc_autoloaded;
    uint32_t               fence_seq;
    uint32_t               tmr_size;
    uint32_t               asd_session_id;
    uint32_t               last_cmd_id;
    uint32_t               last_fw_type;
    uint32_t               last_tos_status;
    uint32_t               ok_count;
    uint32_t               err_count;
    uint32_t               skip_count;

    gapu_psp13_mc_buf_t    ring_buf;
    gapu_psp13_mc_buf_t    cmd_buf;
    gapu_psp13_mc_buf_t    fence_buf;
    gapu_psp13_mc_buf_t    staging_buf;
    gapu_psp13_mc_buf_t    tmr_buf;

    gapu_psp13_fw_record_t fw_records[GAPU_PSP13_MAX_TRACKED_FW];
} gapu_psp13_ctx_t;

/* Map Apple PSP firmware enum -> hardware enum psp_gfx_fw_type.
 * Sets *out_skip=true for DMCUB (hard invariant), VCN0/VCN0_RAM under no_vcn,
 * and discrete-only IPs (SMU, SDMA1, VCN1, VCN1_RAM, RLC_P, tap delays).
 */
bool gapu_psp13_map_apple_fw_type(uint32_t               apple_fw_type,
                                  bool                   no_vcn,
                                  gapu_psp_hw_fw_type_t *out_hw_type,
                                  bool                  *out_skip);

/* Check whether a hardware psp_gfx_fw_type must be skipped on 610M APUs. */
bool gapu_psp13_should_skip_hw_fw(gapu_psp_hw_fw_type_t hw_type, bool no_vcn);

/* Initialize PSP 13 context with HAL callbacks and config (no HW touches yet). */
gapu_psp13_status_t gapu_psp13_init(gapu_psp13_ctx_t          *ctx,
                                    const gapu_psp13_ops_t    *ops,
                                    const gapu_psp13_config_t *cfg);

/* Check MP0_SMN_C2PMSG_81 != 0 (APU SOS sign-of-life). */
bool gapu_psp13_is_sos_alive(gapu_psp13_ctx_t *ctx);

/*
 * Full hardware bring-up sequence:
 *   1. Verify SOS alive (C2PMSG_81 != 0)
 *   2. Allocate ring, cmd_resp, fence, and 1 MiB staging GPU-MC buffers
 *   3. Create GPCOM KM ring (C2PMSG_69/70/71/64)
 *   4. Optional LOAD_TOC (obtains authoritative tmr_size when toc_data != NULL)
 *   5. Allocate TMR (invisible VRAM with visible VRAM fallback) & SETUP_TMR
 *   6. Optional LOAD_ASD (when asd_data != NULL)
 */
gapu_psp13_status_t gapu_psp13_hw_init(gapu_psp13_ctx_t *ctx,
                                       const uint8_t    *toc_data,
                                       size_t            toc_size,
                                       const uint8_t    *asd_data,
                                       size_t            asd_size);

/* Submit a single hardware IP firmware blob via GFX_CMD_ID_LOAD_IP_FW.
 * Enforces hard DMCUB skip, no_vcn skip, and discrete-only IP skip.
 */
gapu_psp13_status_t gapu_psp13_load_ip_fw(gapu_psp13_ctx_t      *ctx,
                                          gapu_psp_hw_fw_type_t  hw_fw_type,
                                          const uint8_t         *fw_data,
                                          size_t                 fw_size,
                                          uint64_t              *out_tmr_addr);

/* Convenience wrapper accepting Apple HWLibs PSP firmware enum directly. */
gapu_psp13_status_t gapu_psp13_load_apple_fw(gapu_psp13_ctx_t *ctx,
                                             uint32_t          apple_fw_type,
                                             const uint8_t    *fw_data,
                                             size_t            fw_size,
                                             uint64_t         *out_tmr_addr);

/* Trigger GFX_CMD_ID_AUTOLOAD_RLC after graphics IP firmwares are loaded. */
gapu_psp13_status_t gapu_psp13_autoload_rlc(gapu_psp13_ctx_t *ctx);

/* Program a PSP-protected register via GFX_CMD_ID_PROG_REG. */
gapu_psp13_status_t gapu_psp13_prog_reg(gapu_psp13_ctx_t *ctx,
                                        uint32_t          reg_id,
                                        uint32_t          reg_value);

/* Query tracked load status for an Apple PSP firmware enum. */
bool gapu_psp13_query_apple_fw_status(const gapu_psp13_ctx_t *ctx,
                                      uint32_t                apple_fw_type,
                                      bool                   *out_loaded,
                                      uint64_t               *out_tmr_addr);

/* Tear down TMR, destroy KM ring, and release all GPU-MC allocations. */
gapu_psp13_status_t gapu_psp13_hw_exit(gapu_psp13_ctx_t *ctx);

#ifdef __cplusplus
}
#endif

#endif /* GARNETAPU_PSP13_H */
