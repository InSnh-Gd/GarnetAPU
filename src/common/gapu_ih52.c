/* SPDX-License-Identifier: MIT */
#include "gapu_ih52.h"

#include <string.h>

/*
 * Verified 3x4 CP EOP table (ME 0..2, Pipe 0..3) extracted from
 * macOS 26 Tahoe (25G332) AMDRadeonX6000Framebuffer IRQLib.
 */
static const uint32_t kCpEopTable[3][4] = {
    {
        GAPU_APPLE_IRQ_CP_EOP_RING0,
        GAPU_APPLE_IRQ_CP_EOP_RING1,
        GAPU_APPLE_IRQ_CP_EOP_RING2,
        0u,
    },
    {
        GAPU_APPLE_IRQ_CP_ME1_PIPE0_EOP,
        GAPU_APPLE_IRQ_CP_ME1_PIPE1_EOP,
        GAPU_APPLE_IRQ_CP_ME1_PIPE2_EOP,
        GAPU_APPLE_IRQ_CP_ME1_PIPE3_EOP,
    },
    {
        GAPU_APPLE_IRQ_CP_ME2_PIPE0_EOP,
        GAPU_APPLE_IRQ_CP_ME2_PIPE1_EOP,
        GAPU_APPLE_IRQ_CP_ME2_PIPE2_EOP,
        GAPU_APPLE_IRQ_CP_ME2_PIPE3_EOP,
    },
};

static const uint32_t kCpCqsTable[3][4] = {
    { 0u, 0u, 0u, 0u },
    {
        GAPU_APPLE_IRQ_CP_ME1_PIPE0_CQS,
        GAPU_APPLE_IRQ_CP_ME1_PIPE1_CQS,
        GAPU_APPLE_IRQ_CP_ME1_PIPE2_CQS,
        GAPU_APPLE_IRQ_CP_ME1_PIPE3_CQS,
    },
    {
        GAPU_APPLE_IRQ_CP_ME2_PIPE0_CQS,
        GAPU_APPLE_IRQ_CP_ME2_PIPE1_CQS,
        GAPU_APPLE_IRQ_CP_ME2_PIPE2_CQS,
        GAPU_APPLE_IRQ_CP_ME2_PIPE3_CQS,
    },
};

/*
 * Static reverse/inspection routing table covering all verified Navi 2 / 610M
 * EOP, SDMA, VCN, VM-fault, SQ, PSP, SMU, and DCN VBL/HPD interrupt sources.
 */
static const gapu_ih52_route_entry_t kRouteTable[] = {
    /* CP End-of-Pipe (GRBM_CP = 0x14, src_id = 0xB5) */
    { GAPU_APPLE_IRQ_CP_EOP_RING0,     GAPU_IH_CLIENT_GRBM_CP, GAPU_IH_SRC_CP_EOP,           0x00u, 0u },
    { GAPU_APPLE_IRQ_CP_EOP_RING1,     GAPU_IH_CLIENT_GRBM_CP, GAPU_IH_SRC_CP_EOP,           0x01u, 0u },
    { GAPU_APPLE_IRQ_CP_EOP_RING2,     GAPU_IH_CLIENT_GRBM_CP, GAPU_IH_SRC_CP_EOP,           0x02u, 0u },
    { GAPU_APPLE_IRQ_CP_ME1_PIPE0_EOP, GAPU_IH_CLIENT_GRBM_CP, GAPU_IH_SRC_CP_EOP,           0x04u, 0u },
    { GAPU_APPLE_IRQ_CP_ME1_PIPE1_EOP, GAPU_IH_CLIENT_GRBM_CP, GAPU_IH_SRC_CP_EOP,           0x05u, 0u },
    { GAPU_APPLE_IRQ_CP_ME1_PIPE2_EOP, GAPU_IH_CLIENT_GRBM_CP, GAPU_IH_SRC_CP_EOP,           0x06u, 0u },
    { GAPU_APPLE_IRQ_CP_ME1_PIPE3_EOP, GAPU_IH_CLIENT_GRBM_CP, GAPU_IH_SRC_CP_EOP,           0x07u, 0u },
    { GAPU_APPLE_IRQ_CP_ME2_PIPE0_EOP, GAPU_IH_CLIENT_GRBM_CP, GAPU_IH_SRC_CP_EOP,           0x08u, 0u },
    { GAPU_APPLE_IRQ_CP_ME2_PIPE1_EOP, GAPU_IH_CLIENT_GRBM_CP, GAPU_IH_SRC_CP_EOP,           0x09u, 0u },
    { GAPU_APPLE_IRQ_CP_ME2_PIPE2_EOP, GAPU_IH_CLIENT_GRBM_CP, GAPU_IH_SRC_CP_EOP,           0x0Au, 0u },
    { GAPU_APPLE_IRQ_CP_ME2_PIPE3_EOP, GAPU_IH_CLIENT_GRBM_CP, GAPU_IH_SRC_CP_EOP,           0x0Bu, 0u },

    /* CP Compute Query Status (GRBM_CP = 0x14, src_id = 0xB1) */
    { GAPU_APPLE_IRQ_CP_ME1_PIPE0_CQS, GAPU_IH_CLIENT_GRBM_CP, GAPU_IH_SRC_CP_COMPUTE_QUERY, 0x04u, 0u },
    { GAPU_APPLE_IRQ_CP_ME1_PIPE1_CQS, GAPU_IH_CLIENT_GRBM_CP, GAPU_IH_SRC_CP_COMPUTE_QUERY, 0x05u, 0u },
    { GAPU_APPLE_IRQ_CP_ME1_PIPE2_CQS, GAPU_IH_CLIENT_GRBM_CP, GAPU_IH_SRC_CP_COMPUTE_QUERY, 0x06u, 0u },
    { GAPU_APPLE_IRQ_CP_ME1_PIPE3_CQS, GAPU_IH_CLIENT_GRBM_CP, GAPU_IH_SRC_CP_COMPUTE_QUERY, 0x07u, 0u },
    { GAPU_APPLE_IRQ_CP_ME2_PIPE0_CQS, GAPU_IH_CLIENT_GRBM_CP, GAPU_IH_SRC_CP_COMPUTE_QUERY, 0x08u, 0u },
    { GAPU_APPLE_IRQ_CP_ME2_PIPE1_CQS, GAPU_IH_CLIENT_GRBM_CP, GAPU_IH_SRC_CP_COMPUTE_QUERY, 0x09u, 0u },
    { GAPU_APPLE_IRQ_CP_ME2_PIPE2_CQS, GAPU_IH_CLIENT_GRBM_CP, GAPU_IH_SRC_CP_COMPUTE_QUERY, 0x0Au, 0u },
    { GAPU_APPLE_IRQ_CP_ME2_PIPE3_CQS, GAPU_IH_CLIENT_GRBM_CP, GAPU_IH_SRC_CP_COMPUTE_QUERY, 0x0Bu, 0u },

    /* SDMA0 / SDMA1 Trap (client 0x08 / 0x09, src_id = 0xE0) */
    { GAPU_APPLE_IRQ_SDMA0_TRAP,       GAPU_IH_CLIENT_SDMA0,   GAPU_IH_SRC_SDMA_TRAP,        GAPU_IH52_ROUTE_RING_ANY, 0u },
    { GAPU_APPLE_IRQ_SDMA0_TRAP_GFX,   GAPU_IH_CLIENT_SDMA0,   GAPU_IH_SRC_SDMA_TRAP,        0x00u, 0u },
    { GAPU_APPLE_IRQ_SDMA0_TRAP_PAGE,  GAPU_IH_CLIENT_SDMA0,   GAPU_IH_SRC_SDMA_TRAP,        0x01u, 0u },
    { GAPU_APPLE_IRQ_SDMA1_TRAP,       GAPU_IH_CLIENT_SDMA1,   GAPU_IH_SRC_SDMA_TRAP,        GAPU_IH52_ROUTE_RING_ANY, 0u },
    { GAPU_APPLE_IRQ_SDMA1_TRAP_GFX,   GAPU_IH_CLIENT_SDMA1,   GAPU_IH_SRC_SDMA_TRAP,        0x00u, 0u },
    { GAPU_APPLE_IRQ_SDMA1_TRAP_PAGE,  GAPU_IH_CLIENT_SDMA1,   GAPU_IH_SRC_SDMA_TRAP,        0x01u, 0u },

    /* VCN 3.1.x / UVD / JPEG (client 0x16) */
    { GAPU_APPLE_IRQ_UVD_TRAP,         GAPU_IH_CLIENT_VCN,     GAPU_IH_SRC_VCN_UVD_TRAP,     GAPU_IH52_ROUTE_RING_ANY, 0u },
    { GAPU_APPLE_IRQ_UVD_ENC_GEN_PURP, GAPU_IH_CLIENT_VCN,     GAPU_IH_SRC_VCN_ENC_GEN_PURP, GAPU_IH52_ROUTE_RING_ANY, 0u },
    { GAPU_APPLE_IRQ_UVD_ENC_LOW_LAT,  GAPU_IH_CLIENT_VCN,     GAPU_IH_SRC_VCN_ENC_LOW_LAT,  GAPU_IH52_ROUTE_RING_ANY, 0u },
    { GAPU_APPLE_IRQ_VCN_JPEG_DECODE,  GAPU_IH_CLIENT_VCN,     GAPU_IH_SRC_VCN_JPEG_DECODE,  GAPU_IH52_ROUTE_RING_ANY, 0u },
    { GAPU_APPLE_IRQ_VCN_JRBC,         GAPU_IH_CLIENT_VCN,     GAPU_IH_SRC_VCN_JRBC,         GAPU_IH52_ROUTE_RING_ANY, 0u },

    /* VM Faults (UTCL2 = 0x12, VMC/MMHUB = 0x19, VMC1 = 0x1B, src_id = 0x00) */
    { GAPU_APPLE_IRQ_VM_CONTEXT0_ALL,  GAPU_IH_CLIENT_UTCL2,   GAPU_IH_SRC_VM_FAULT,         GAPU_IH52_ROUTE_RING_ANY, 0u },
    { GAPU_APPLE_IRQ_VM_CONTEXT1_ALL,  GAPU_IH_CLIENT_UTCL2,   GAPU_IH_SRC_VM_FAULT,         GAPU_IH52_ROUTE_RING_ANY, 0u },

    /* Shader / SQ interrupt message (SE0SH..SE3SH, src_id = 0xEF) */
    { GAPU_APPLE_IRQ_SQ_INTERRUPT_MSG, GAPU_IH_CLIENT_SE0SH,   GAPU_IH_SRC_SQ_INTERRUPT_MSG, GAPU_IH52_ROUTE_RING_ANY, 0u },

    /* PSP (MP0 = 0x15) and SMU (MP1 = 0x17) */
    { GAPU_APPLE_IRQ_PSP_TRAP_KERNEL,  GAPU_IH_CLIENT_MP0,     0x00u,                        GAPU_IH52_ROUTE_RING_ANY, 0u },
    { GAPU_APPLE_IRQ_PSP_TRAP_USER,    GAPU_IH_CLIENT_MP0,     0x01u,                        GAPU_IH52_ROUTE_RING_ANY, 0u },
    { GAPU_APPLE_IRQ_SMC_TO_HOST,      GAPU_IH_CLIENT_MP1,     0x00u,                        GAPU_IH52_ROUTE_RING_ANY, 0u },

    /* DCN / DCE Display VBLANK, VSYNC, VUPDATE, HPD (client 0x04) */
    { GAPU_APPLE_IRQ_DC1_VBLANK,       GAPU_IH_CLIENT_DCE,     GAPU_IH_SRC_DC_D1_VBLANK,     GAPU_IH52_ROUTE_RING_ANY, 0u },
    { GAPU_APPLE_IRQ_DC2_VBLANK,       GAPU_IH_CLIENT_DCE,     GAPU_IH_SRC_DC_D2_VBLANK,     GAPU_IH52_ROUTE_RING_ANY, 0u },
    { GAPU_APPLE_IRQ_DC3_VBLANK,       GAPU_IH_CLIENT_DCE,     GAPU_IH_SRC_DC_D3_VBLANK,     GAPU_IH52_ROUTE_RING_ANY, 0u },
    { GAPU_APPLE_IRQ_DC4_VBLANK,       GAPU_IH_CLIENT_DCE,     GAPU_IH_SRC_DC_D4_VBLANK,     GAPU_IH52_ROUTE_RING_ANY, 0u },
    { GAPU_APPLE_IRQ_DC1_VSYNC,        GAPU_IH_CLIENT_DCE,     GAPU_IH_SRC_DC_D1_VSYNC,      GAPU_IH52_ROUTE_RING_ANY, 0u },
    { GAPU_APPLE_IRQ_DC2_VSYNC,        GAPU_IH_CLIENT_DCE,     GAPU_IH_SRC_DC_D2_VSYNC,      GAPU_IH52_ROUTE_RING_ANY, 0u },
    { GAPU_APPLE_IRQ_DC1_VUPDATE,      GAPU_IH_CLIENT_DCE,     GAPU_IH_SRC_DC_D1_VUPDATE,    GAPU_IH52_ROUTE_RING_ANY, 0u },
    { GAPU_APPLE_IRQ_DC2_VUPDATE,      GAPU_IH_CLIENT_DCE,     GAPU_IH_SRC_DC_D2_VUPDATE,    GAPU_IH52_ROUTE_RING_ANY, 0u },
    { GAPU_APPLE_IRQ_DC_HPD1,          GAPU_IH_CLIENT_DCE,     GAPU_IH_SRC_DC_HPD,           0x00u, 0u },
    { GAPU_APPLE_IRQ_DC_HPD2,          GAPU_IH_CLIENT_DCE,     GAPU_IH_SRC_DC_HPD,           0x01u, 0u },
    { GAPU_APPLE_IRQ_DC_HPD3,          GAPU_IH_CLIENT_DCE,     GAPU_IH_SRC_DC_HPD,           0x02u, 0u },
    { GAPU_APPLE_IRQ_DC_HPD4,          GAPU_IH_CLIENT_DCE,     GAPU_IH_SRC_DC_HPD,           0x03u, 0u },
};

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

bool gapu_ih52_reg_byte_offset(uint32_t  osssys_seg0_base,
                               uint32_t  reg_dword_offset,
                               uint32_t *out_byte_offset) {
    if (out_byte_offset == NULL || osssys_seg0_base == 0u) {
        return false;
    }
    if (osssys_seg0_base > 0x3FFFFFFFu || reg_dword_offset > (0x3FFFFFFFu - osssys_seg0_base)) {
        return false;
    }
    *out_byte_offset = (osssys_seg0_base + reg_dword_offset) * 4u;
    return true;
}

bool gapu_ih52_encode_ring_base(uint64_t  phys_addr,
                                uint32_t *out_base_lo,
                                uint32_t *out_base_hi) {
    if (out_base_lo == NULL || out_base_hi == NULL) {
        return false;
    }
    if (phys_addr == 0u || (phys_addr & 0xFFu) != 0u || phys_addr > GAPU_IH52_DMA_ADDR_MASK) {
        return false;
    }
    *out_base_lo = (uint32_t)((phys_addr >> 8) & 0xFFFFFFFFu);
    *out_base_hi = (uint32_t)((phys_addr >> 40) & 0xFFu);
    return true;
}

bool gapu_ih52_build_rb_cntl(uint32_t  ring_bytes,
                             bool      enable_rb,
                             bool      enable_intr,
                             bool      enable_wptr_wb,
                             uint32_t *out_cntl) {
    if (out_cntl == NULL) {
        return false;
    }
    if (ring_bytes < GAPU_IH52_RING_SIZE_MIN || ring_bytes > GAPU_IH52_RING_SIZE_MAX) {
        return false;
    }
    if ((ring_bytes & (ring_bytes - 1u)) != 0u) {
        return false;
    }

    uint32_t dwords = ring_bytes / 4u;
    uint32_t rb_size_log2 = 0u;
    while ((1u << rb_size_log2) < dwords) {
        rb_size_log2++;
    }
    if (rb_size_log2 > 0x1Fu) {
        return false;
    }

    uint32_t cntl = ((rb_size_log2 << GAPU_IH_RB_CNTL_RB_SIZE_SHIFT) & GAPU_IH_RB_CNTL_RB_SIZE_MASK) |
                    GAPU_IH_RB_CNTL_WPTR_OVERFLOW_ENABLE |
                    GAPU_IH_RB_CNTL_MC_SPACE_SYSMEM |
                    GAPU_IH_RB_CNTL_MC_SNOOP;
    if (enable_wptr_wb) {
        cntl |= GAPU_IH_RB_CNTL_WPTR_WRITEBACK_ENABLE;
    }
    if (enable_rb) {
        cntl |= GAPU_IH_RB_CNTL_ENABLE;
    }
    if (enable_intr) {
        cntl |= GAPU_IH_RB_CNTL_ENABLE_INTR;
    }

    *out_cntl = cntl;
    return true;
}

bool gapu_ih52_decode_iv(const uint32_t raw_dw[8], gapu_ih52_iv_t *out_iv) {
    if (raw_dw == NULL || out_iv == NULL) {
        return false;
    }
    memset(out_iv, 0, sizeof(*out_iv));

    const uint32_t dw0 = raw_dw[0];
    const uint32_t dw1 = raw_dw[1];
    const uint32_t dw2 = raw_dw[2];

    out_iv->client_id   = (uint8_t)(dw0 & 0xFFu);
    out_iv->src_id      = (uint8_t)((dw0 >> 8) & 0xFFu);
    out_iv->ring_id     = (uint8_t)((dw0 >> 16) & 0xFFu);
    out_iv->vmid        = (uint8_t)((dw0 >> 24) & 0x0Fu);
    out_iv->vmid_src    = (uint8_t)((dw0 >> 28) & 0x0Fu);
    out_iv->timestamp   = (uint64_t)dw1 | (((uint64_t)(dw2 & 0xFFFFu)) << 32);
    out_iv->pasid       = (uint16_t)((dw2 >> 16) & 0xFFFFu);
    out_iv->dw3_raw     = raw_dw[3];
    out_iv->src_data[0] = raw_dw[4];
    out_iv->src_data[1] = raw_dw[5];
    out_iv->src_data[2] = raw_dw[6];
    out_iv->src_data[3] = raw_dw[7];
    return true;
}

bool gapu_ih52_decode_iv_bytes(const uint8_t raw[GAPU_IH52_IV_BYTES], gapu_ih52_iv_t *out_iv) {
    if (raw == NULL || out_iv == NULL) {
        return false;
    }
    uint32_t dw[8];
    for (size_t i = 0u; i < 8u; ++i) {
        dw[i] = read_le32(raw + (i * 4u));
    }
    return gapu_ih52_decode_iv(dw, out_iv);
}

size_t gapu_ih52_iv_to_apple_irqs(const gapu_ih52_iv_t *iv, uint32_t out_ids[2]) {
    if (iv == NULL || out_ids == NULL) {
        return 0u;
    }
    out_ids[0] = 0u;
    out_ids[1] = 0u;

    switch (iv->client_id) {
    case GAPU_IH_CLIENT_GRBM_CP: {
        const uint32_t me   = ((uint32_t)iv->ring_id >> 2) & 0x3u;
        const uint32_t pipe = (uint32_t)iv->ring_id & 0x3u;
        if (iv->src_id == GAPU_IH_SRC_CP_EOP && me < 3u) {
            const uint32_t id = kCpEopTable[me][pipe];
            if (id != 0u) {
                out_ids[0] = id;
                return 1u;
            }
        } else if (iv->src_id == GAPU_IH_SRC_CP_COMPUTE_QUERY && me < 3u) {
            const uint32_t id = kCpCqsTable[me][pipe];
            if (id != 0u) {
                out_ids[0] = id;
                return 1u;
            }
        }
        return 0u;
    }

    case GAPU_IH_CLIENT_SDMA0:
        if (iv->src_id == GAPU_IH_SRC_SDMA_TRAP) {
            const uint32_t ring = (uint32_t)iv->ring_id & 0xFu;
            if (ring == 0u) {
                out_ids[0] = GAPU_APPLE_IRQ_SDMA0_TRAP_GFX;
                out_ids[1] = GAPU_APPLE_IRQ_SDMA0_TRAP;
                return 2u;
            }
            if (ring == 1u) {
                out_ids[0] = GAPU_APPLE_IRQ_SDMA0_TRAP_PAGE;
                out_ids[1] = GAPU_APPLE_IRQ_SDMA0_TRAP;
                return 2u;
            }
            out_ids[0] = GAPU_APPLE_IRQ_SDMA0_TRAP;
            return 1u;
        }
        return 0u;

    case GAPU_IH_CLIENT_SDMA1:
        if (iv->src_id == GAPU_IH_SRC_SDMA_TRAP) {
            const uint32_t ring = (uint32_t)iv->ring_id & 0xFu;
            if (ring == 0u) {
                out_ids[0] = GAPU_APPLE_IRQ_SDMA1_TRAP_GFX;
                out_ids[1] = GAPU_APPLE_IRQ_SDMA1_TRAP;
                return 2u;
            }
            if (ring == 1u) {
                out_ids[0] = GAPU_APPLE_IRQ_SDMA1_TRAP_PAGE;
                out_ids[1] = GAPU_APPLE_IRQ_SDMA1_TRAP;
                return 2u;
            }
            out_ids[0] = GAPU_APPLE_IRQ_SDMA1_TRAP;
            return 1u;
        }
        return 0u;

    case GAPU_IH_CLIENT_VCN:
        switch (iv->src_id) {
        case GAPU_IH_SRC_VCN_UVD_TRAP:
        case GAPU_IH_SRC_VCN_SYS_MSG:
            out_ids[0] = GAPU_APPLE_IRQ_UVD_TRAP;
            return 1u;
        case GAPU_IH_SRC_VCN_ENC_GEN_PURP:
            out_ids[0] = GAPU_APPLE_IRQ_UVD_ENC_GEN_PURP;
            return 1u;
        case GAPU_IH_SRC_VCN_ENC_LOW_LAT:
            out_ids[0] = GAPU_APPLE_IRQ_UVD_ENC_LOW_LAT;
            return 1u;
        case GAPU_IH_SRC_VCN_JPEG_DECODE:
            out_ids[0] = GAPU_APPLE_IRQ_VCN_JPEG_DECODE;
            return 1u;
        case GAPU_IH_SRC_VCN_JRBC:
            out_ids[0] = GAPU_APPLE_IRQ_VCN_JRBC;
            return 1u;
        default:
            return 0u;
        }

    case GAPU_IH_CLIENT_UTCL2:
    case GAPU_IH_CLIENT_VMC:
    case GAPU_IH_CLIENT_VMC1:
        if (iv->src_id == GAPU_IH_SRC_VM_FAULT) {
            out_ids[0] = (iv->vmid == 0u) ? GAPU_APPLE_IRQ_VM_CONTEXT0_ALL
                                          : GAPU_APPLE_IRQ_VM_CONTEXT1_ALL;
            return 1u;
        }
        return 0u;

    case GAPU_IH_CLIENT_SE0SH:
    case GAPU_IH_CLIENT_SE1SH:
    case GAPU_IH_CLIENT_SE2SH:
    case GAPU_IH_CLIENT_SE3SH:
        if (iv->src_id == GAPU_IH_SRC_SQ_INTERRUPT_MSG) {
            out_ids[0] = GAPU_APPLE_IRQ_SQ_INTERRUPT_MSG;
            return 1u;
        }
        return 0u;

    case GAPU_IH_CLIENT_MP0:
        if (iv->src_id == 0x00u) {
            out_ids[0] = GAPU_APPLE_IRQ_PSP_TRAP_KERNEL;
            return 1u;
        }
        if (iv->src_id == 0x01u) {
            out_ids[0] = GAPU_APPLE_IRQ_PSP_TRAP_USER;
            return 1u;
        }
        return 0u;

    case GAPU_IH_CLIENT_MP1:
        if (iv->src_id == 0x00u) {
            out_ids[0] = GAPU_APPLE_IRQ_SMC_TO_HOST;
            return 1u;
        }
        return 0u;

    case GAPU_IH_CLIENT_DCE:
        switch (iv->src_id) {
        case GAPU_IH_SRC_DC_D1_VBLANK:
            out_ids[0] = GAPU_APPLE_IRQ_DC1_VBLANK;
            return 1u;
        case GAPU_IH_SRC_DC_D2_VBLANK:
            out_ids[0] = GAPU_APPLE_IRQ_DC2_VBLANK;
            return 1u;
        case GAPU_IH_SRC_DC_D3_VBLANK:
            out_ids[0] = GAPU_APPLE_IRQ_DC3_VBLANK;
            return 1u;
        case GAPU_IH_SRC_DC_D4_VBLANK:
            out_ids[0] = GAPU_APPLE_IRQ_DC4_VBLANK;
            return 1u;
        case GAPU_IH_SRC_DC_D1_VSYNC:
            out_ids[0] = GAPU_APPLE_IRQ_DC1_VSYNC;
            return 1u;
        case GAPU_IH_SRC_DC_D2_VSYNC:
            out_ids[0] = GAPU_APPLE_IRQ_DC2_VSYNC;
            return 1u;
        case GAPU_IH_SRC_DC_D1_VUPDATE:
            out_ids[0] = GAPU_APPLE_IRQ_DC1_VUPDATE;
            return 1u;
        case GAPU_IH_SRC_DC_D2_VUPDATE:
            out_ids[0] = GAPU_APPLE_IRQ_DC2_VUPDATE;
            return 1u;
        case GAPU_IH_SRC_DC_HPD:
            switch (iv->src_data[0]) {
            case 0u: out_ids[0] = GAPU_APPLE_IRQ_DC_HPD1; return 1u;
            case 1u: out_ids[0] = GAPU_APPLE_IRQ_DC_HPD2; return 1u;
            case 2u: out_ids[0] = GAPU_APPLE_IRQ_DC_HPD3; return 1u;
            case 3u: out_ids[0] = GAPU_APPLE_IRQ_DC_HPD4; return 1u;
            default: return 0u;
            }
        default:
            return 0u;
        }

    default:
        return 0u;
    }
}

bool gapu_ih52_apple_irq_to_hw(uint32_t apple_irq_id,
                               uint8_t *out_client_id,
                               uint8_t *out_src_id) {
    const size_t count = sizeof(kRouteTable) / sizeof(kRouteTable[0]);
    for (size_t i = 0u; i < count; ++i) {
        if (kRouteTable[i].apple_irq_id == apple_irq_id) {
            if (out_client_id != NULL) {
                *out_client_id = kRouteTable[i].client_id;
            }
            if (out_src_id != NULL) {
                *out_src_id = kRouteTable[i].src_id;
            }
            return true;
        }
    }
    return false;
}

bool gapu_ih52_iv_to_vbl_head(const gapu_ih52_iv_t *iv, uint32_t *out_head_idx) {
    if (iv == NULL || out_head_idx == NULL) {
        return false;
    }
    if (iv->client_id != GAPU_IH_CLIENT_DCE) {
        return false;
    }
    switch (iv->src_id) {
    case GAPU_IH_SRC_DC_D1_VBLANK: *out_head_idx = 0u; return true;
    case GAPU_IH_SRC_DC_D2_VBLANK: *out_head_idx = 1u; return true;
    case GAPU_IH_SRC_DC_D3_VBLANK: *out_head_idx = 2u; return true;
    case GAPU_IH_SRC_DC_D4_VBLANK: *out_head_idx = 3u; return true;
    default: return false;
    }
}

bool gapu_ih52_iv_to_hpd_index(const gapu_ih52_iv_t *iv, uint32_t *out_hpd_idx) {
    if (iv == NULL || out_hpd_idx == NULL) {
        return false;
    }
    if (iv->client_id != GAPU_IH_CLIENT_DCE || iv->src_id != GAPU_IH_SRC_DC_HPD) {
        return false;
    }
    if (iv->src_data[0] >= 6u) {
        return false;
    }
    *out_hpd_idx = iv->src_data[0];
    return true;
}

const gapu_ih52_route_entry_t *gapu_ih52_route_table(size_t *out_count) {
    if (out_count != NULL) {
        *out_count = sizeof(kRouteTable) / sizeof(kRouteTable[0]);
    }
    return kRouteTable;
}
