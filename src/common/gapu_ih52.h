/* SPDX-License-Identifier: MIT */
#ifndef GARNETAPU_IH52_H
#define GARNETAPU_IH52_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * AMD OSSSYS 5.0 / 5.2 Interrupt Handler (IH) pure-C core.
 *
 * Register dword offsets (relative to IP Discovery OSSSYS seg0 base),
 * 32-byte IV entry layout, and Apple TTL interruptId routing table
 * verified against macOS 26 Tahoe (25G332) AMDRadeonX6000Framebuffer
 * and MIT Linux amdgpu osssys_5_0_0 / navi10_ih definitions.
 */

#define GAPU_IH52_IV_BYTES             32u
#define GAPU_IH52_RING_SIZE_DEFAULT    65536u /* 64 KiB = 2048 * 32B IV entries */
#define GAPU_IH52_RING_ENTRIES_DEFAULT (GAPU_IH52_RING_SIZE_DEFAULT / GAPU_IH52_IV_BYTES)
#define GAPU_IH52_RING_SIZE_MIN        256u
#define GAPU_IH52_RING_SIZE_MAX        (4u * 1024u * 1024u)
#define GAPU_IH52_DMA_ADDR_MASK        0x00000FFFFFFFFFFFULL /* 44-bit APU DMA limit */

/* OSSSYS 5.0/5.2 register dword offsets relative to IP Discovery OSSSYS seg0 base. */
#define GAPU_REG_IH_RB_CNTL            0x0080u
#define GAPU_REG_IH_RB_BASE            0x0081u
#define GAPU_REG_IH_RB_BASE_HI         0x0082u
#define GAPU_REG_IH_RB_RPTR            0x0083u
#define GAPU_REG_IH_RB_WPTR            0x0084u
#define GAPU_REG_IH_RB_WPTR_ADDR_HI    0x0085u
#define GAPU_REG_IH_RB_WPTR_ADDR_LO    0x0086u
#define GAPU_REG_IH_DOORBELL_RPTR      0x0087u
#define GAPU_REG_IH_RB_CNTL_RING1      0x0088u
#define GAPU_REG_IH_RB_CNTL_RING2      0x0090u
#define GAPU_REG_IH_CNTL               0x00C0u
#define GAPU_REG_IH_CNTL2              0x00C1u

/* IH_RB_CNTL bitfields (OSSSYS 5.0 / 5.2). */
#define GAPU_IH_RB_CNTL_ENABLE                (1u << 0)
#define GAPU_IH_RB_CNTL_RB_SIZE_SHIFT         1u
#define GAPU_IH_RB_CNTL_RB_SIZE_MASK          (0x1Fu << 1)
#define GAPU_IH_RB_CNTL_WPTR_WRITEBACK_ENABLE (1u << 8)
#define GAPU_IH_RB_CNTL_WPTR_OVERFLOW_ENABLE  (1u << 16)
#define GAPU_IH_RB_CNTL_ENABLE_INTR           (1u << 17)
#define GAPU_IH_RB_CNTL_MC_SPACE_SHIFT        20u
#define GAPU_IH_RB_CNTL_MC_SPACE_SYSMEM       (1u << 20)
#define GAPU_IH_RB_CNTL_MC_SNOOP              (1u << 28)
#define GAPU_IH_RB_CNTL_GPU_TS_ENABLE         (1u << 30)
#define GAPU_IH_RB_CNTL_WPTR_OVERFLOW_CLEAR   (1u << 31)

/* IH_RB_WPTR overflow indicator bit. */
#define GAPU_IH_RB_WPTR_OVERFLOW_BIT          (1u << 31)

/* IH_DOORBELL_RPTR enable bit. */
#define GAPU_IH_DOORBELL_RPTR_ENABLE          (1u << 28)

/* Disabled secondary ring default value (matches OSSSYS 5.x reset). */
#define GAPU_IH_RB_CNTL_RING_DISABLED         0x10410000u

/* SOC15 / GFX10.3 IH Client IDs (MIT Linux soc15_ih_clientid.h). */
#define GAPU_IH_CLIENT_IH                     0x00u
#define GAPU_IH_CLIENT_ATHUB                  0x02u
#define GAPU_IH_CLIENT_BIF                    0x03u
#define GAPU_IH_CLIENT_DCE                    0x04u
#define GAPU_IH_CLIENT_RLC                    0x07u
#define GAPU_IH_CLIENT_SDMA0                  0x08u
#define GAPU_IH_CLIENT_SDMA1                  0x09u
#define GAPU_IH_CLIENT_SE0SH                  0x0Au
#define GAPU_IH_CLIENT_SE1SH                  0x0Bu
#define GAPU_IH_CLIENT_SE2SH                  0x0Cu
#define GAPU_IH_CLIENT_SE3SH                  0x0Du
#define GAPU_IH_CLIENT_UTCL2                  0x12u
#define GAPU_IH_CLIENT_GRBM_CP                0x14u
#define GAPU_IH_CLIENT_MP0                    0x15u
#define GAPU_IH_CLIENT_VCN                    0x16u
#define GAPU_IH_CLIENT_MP1                    0x17u
#define GAPU_IH_CLIENT_VMC                    0x19u
#define GAPU_IH_CLIENT_VMC1                   0x1Bu

/* Hardware IV source IDs (MIT Linux irqsrcs_*). */
#define GAPU_IH_SRC_VM_FAULT                  0x00u
#define GAPU_IH_SRC_DC_D1_VBLANK              0x01u
#define GAPU_IH_SRC_DC_D2_VBLANK              0x02u
#define GAPU_IH_SRC_DC_D3_VBLANK              0x03u
#define GAPU_IH_SRC_DC_D4_VBLANK              0x04u
#define GAPU_IH_SRC_DC_D1_VUPDATE             0x07u
#define GAPU_IH_SRC_DC_D2_VUPDATE             0x09u
#define GAPU_IH_SRC_DC_D1_VSYNC               0x13u
#define GAPU_IH_SRC_DC_D2_VSYNC               0x14u
#define GAPU_IH_SRC_DC_HPD                    0x2Au
#define GAPU_IH_SRC_VCN_UVD_TRAP              0x72u
#define GAPU_IH_SRC_VCN_ENC_GEN_PURP          0x77u
#define GAPU_IH_SRC_VCN_ENC_LOW_LAT           0x78u
#define GAPU_IH_SRC_VCN_SYS_MSG               0x7Cu
#define GAPU_IH_SRC_VCN_JPEG_DECODE           0x7Eu
#define GAPU_IH_SRC_VCN_JRBC                  0x8Cu
#define GAPU_IH_SRC_CP_COMPUTE_QUERY          0xB1u
#define GAPU_IH_SRC_CP_EOP                    0xB5u
#define GAPU_IH_SRC_SDMA_TRAP                 0xE0u
#define GAPU_IH_SRC_SQ_INTERRUPT_MSG          0xEFu

/* Verified Apple TTL / AMDRadeonX6000Framebuffer interruptId constants (25G332). */
#define GAPU_APPLE_IRQ_DC1_VBLANK             0x00000001u
#define GAPU_APPLE_IRQ_DC1_VSYNC              0x08000000u
#define GAPU_APPLE_IRQ_DC_HPD1                0x10000000u
#define GAPU_APPLE_IRQ_DC2_VSYNC              0x20001000u
#define GAPU_APPLE_IRQ_DC2_VBLANK             0x20004000u
#define GAPU_APPLE_IRQ_DC_HPD2                0x20008000u
#define GAPU_APPLE_IRQ_CP_EOP_RING0           0x60000400u
#define GAPU_APPLE_IRQ_UVD_TRAP               0xFF000013u
#define GAPU_APPLE_IRQ_DC_HPD3                0xFF00002Fu
#define GAPU_APPLE_IRQ_DC_HPD4                0xFF000032u
#define GAPU_APPLE_IRQ_SMC_TO_HOST            0xFF000063u
#define GAPU_APPLE_IRQ_DC1_VUPDATE            0xFF00007Bu
#define GAPU_APPLE_IRQ_DC2_VUPDATE            0xFF00007Cu
#define GAPU_APPLE_IRQ_DC3_VBLANK             0xFF000088u
#define GAPU_APPLE_IRQ_DC4_VBLANK             0xFF00009Fu
#define GAPU_APPLE_IRQ_VM_CONTEXT0_ALL        0xFF0000E9u
#define GAPU_APPLE_IRQ_VM_CONTEXT1_ALL        0xFF0000EAu
#define GAPU_APPLE_IRQ_CP_EOP_RING1           0xFF0000F5u
#define GAPU_APPLE_IRQ_CP_EOP_RING2           0xFF0000FEu
#define GAPU_APPLE_IRQ_SQ_INTERRUPT_MSG       0xFF00011Fu
#define GAPU_APPLE_IRQ_SDMA0_TRAP             0xFF000121u
#define GAPU_APPLE_IRQ_SDMA1_TRAP             0xFF000127u
#define GAPU_APPLE_IRQ_CP_ME1_PIPE0_EOP       0xFF000152u
#define GAPU_APPLE_IRQ_CP_ME1_PIPE1_EOP       0xFF000153u
#define GAPU_APPLE_IRQ_CP_ME1_PIPE2_EOP       0xFF000154u
#define GAPU_APPLE_IRQ_CP_ME1_PIPE3_EOP       0xFF000155u
#define GAPU_APPLE_IRQ_CP_ME2_PIPE0_EOP       0xFF000156u
#define GAPU_APPLE_IRQ_CP_ME2_PIPE1_EOP       0xFF000157u
#define GAPU_APPLE_IRQ_CP_ME2_PIPE2_EOP       0xFF000158u
#define GAPU_APPLE_IRQ_CP_ME2_PIPE3_EOP       0xFF000159u
#define GAPU_APPLE_IRQ_CP_ME1_PIPE0_CQS       0xFF000179u
#define GAPU_APPLE_IRQ_CP_ME1_PIPE1_CQS       0xFF00017Au
#define GAPU_APPLE_IRQ_CP_ME1_PIPE2_CQS       0xFF00017Bu
#define GAPU_APPLE_IRQ_CP_ME1_PIPE3_CQS       0xFF00017Cu
#define GAPU_APPLE_IRQ_CP_ME2_PIPE0_CQS       0xFF00017Du
#define GAPU_APPLE_IRQ_CP_ME2_PIPE1_CQS       0xFF00017Eu
#define GAPU_APPLE_IRQ_CP_ME2_PIPE2_CQS       0xFF00017Fu
#define GAPU_APPLE_IRQ_CP_ME2_PIPE3_CQS       0xFF000180u
#define GAPU_APPLE_IRQ_PSP_TRAP_USER          0xFF00032Cu
#define GAPU_APPLE_IRQ_VCN_JPEG_DECODE        0xFF00033Cu
#define GAPU_APPLE_IRQ_UVD_ENC_GEN_PURP       0xFF00033Eu
#define GAPU_APPLE_IRQ_UVD_ENC_LOW_LAT        0xFF00033Fu
#define GAPU_APPLE_IRQ_PSP_TRAP_KERNEL        0xFF0003B5u
#define GAPU_APPLE_IRQ_VCN_JRBC               0xFF0003BBu
#define GAPU_APPLE_IRQ_SDMA0_TRAP_GFX         0xFF0003DEu
#define GAPU_APPLE_IRQ_SDMA0_TRAP_PAGE        0xFF0003DFu
#define GAPU_APPLE_IRQ_SDMA1_TRAP_GFX         0xFF0003E8u
#define GAPU_APPLE_IRQ_SDMA1_TRAP_PAGE        0xFF0003E9u

/* Decoded 32-byte AMD IH 5.x IV ring entry. */
typedef struct {
    uint8_t  client_id;
    uint8_t  src_id;
    uint8_t  ring_id;
    uint8_t  vmid;
    uint8_t  vmid_src;   /* 0 = GFXHUB, 1 = MMHUB */
    uint16_t pasid;
    uint64_t timestamp;  /* 48-bit GPU timestamp */
    uint32_t dw3_raw;
    uint32_t src_data[4];
} gapu_ih52_iv_t;

/* Static routing table entry mapping Apple TTL interruptId <-> HW (client_id, src_id). */
typedef struct {
    uint32_t apple_irq_id;
    uint8_t  client_id;
    uint8_t  src_id;
    uint8_t  ring_id;    /* 0xFF = wildcard / non-ring-specific */
    uint8_t  flags;
} gapu_ih52_route_entry_t;

#define GAPU_IH52_ROUTE_RING_ANY 0xFFu

/* Compute MMIO byte offset for an OSSSYS 5.x register relative to OSSSYS seg0 base (dwords). */
bool gapu_ih52_reg_byte_offset(uint32_t  osssys_seg0_base,
                               uint32_t  reg_dword_offset,
                               uint32_t *out_byte_offset);

/* Encode a 256-byte-aligned 44-bit physical address into IH_RB_BASE / IH_RB_BASE_HI values. */
bool gapu_ih52_encode_ring_base(uint64_t  phys_addr,
                                uint32_t *out_base_lo,
                                uint32_t *out_base_hi);

/* Build an OSSSYS 5.x IH_RB_CNTL register value for a power-of-two byte ring size. */
bool gapu_ih52_build_rb_cntl(uint32_t  ring_bytes,
                             bool      enable_rb,
                             bool      enable_intr,
                             bool      enable_wptr_wb,
                             uint32_t *out_cntl);

/* Decode a 32-byte IH 5.x IV entry from 8 little-endian dwords or 32 raw bytes. */
bool gapu_ih52_decode_iv(const uint32_t raw_dw[8], gapu_ih52_iv_t *out_iv);
bool gapu_ih52_decode_iv_bytes(const uint8_t raw[GAPU_IH52_IV_BYTES], gapu_ih52_iv_t *out_iv);

/*
 * Map a decoded IH 5.x IV entry to 0, 1, or 2 Apple TTL interruptId values.
 * Returns the number of matching IDs written to out_ids[0..1] (e.g., SDMA0 emits
 * both ring-specific TRAP_GFX/TRAP_PAGE and generic SDMA0_TRAP).
 */
size_t gapu_ih52_iv_to_apple_irqs(const gapu_ih52_iv_t *iv, uint32_t out_ids[2]);

/* Reverse-lookup Apple TTL interruptId -> primary HW (client_id, src_id). */
bool gapu_ih52_apple_irq_to_hw(uint32_t apple_irq_id,
                               uint8_t *out_client_id,
                               uint8_t *out_src_id);

/* Extract DCN VBLANK head index (0..3) if iv is a DCN OTG VBLANK interrupt. */
bool gapu_ih52_iv_to_vbl_head(const gapu_ih52_iv_t *iv, uint32_t *out_head_idx);

/* Extract DCN HPD connector index (0..5) if iv is a DCN HPD interrupt. */
bool gapu_ih52_iv_to_hpd_index(const gapu_ih52_iv_t *iv, uint32_t *out_hpd_idx);

/* Return pointer to the verified Apple TTL <-> IH 5.2 static routing table. */
const gapu_ih52_route_entry_t *gapu_ih52_route_table(size_t *out_count);

#ifdef __cplusplus
}
#endif

#endif /* GARNETAPU_IH52_H */
