/* SPDX-License-Identifier: MIT */
#include "gapu_psp13.h"

#include <string.h>

typedef char gapu_psp13_check_rb_frame[sizeof(gapu_psp13_rb_frame_t) == 64u ? 1 : -1];
typedef char gapu_psp13_check_resp[sizeof(gapu_psp13_resp_t) == 96u ? 1 : -1];
typedef char gapu_psp13_check_cmd_resp[sizeof(gapu_psp13_cmd_resp_t) == 1024u ? 1 : -1];

static uint32_t psp13_poll_step(const gapu_psp13_ctx_t *ctx) {
    return (ctx->cfg.poll_step_us != 0u) ? ctx->cfg.poll_step_us : 200u;
}

static uint32_t psp13_poll_iters(const gapu_psp13_ctx_t *ctx) {
    return (ctx->cfg.poll_max_iters != 0u) ? ctx->cfg.poll_max_iters : 5000u;
}

static void psp13_delay(const gapu_psp13_ctx_t *ctx, uint32_t us) {
    if (ctx->ops.delay_us != NULL && us != 0u) {
        ctx->ops.delay_us(ctx->ops.ctx, us);
    }
}

static void psp13_flush(const gapu_psp13_ctx_t *ctx, const void *addr, size_t size) {
    if (ctx->ops.flush_mem != NULL && addr != NULL && size != 0u) {
        ctx->ops.flush_mem(ctx->ops.ctx, addr, size);
    }
}

static void psp13_invalidate(const gapu_psp13_ctx_t *ctx, const void *addr, size_t size) {
    if (ctx->ops.invalidate_mem != NULL && addr != NULL && size != 0u) {
        ctx->ops.invalidate_mem(ctx->ops.ctx, addr, size);
    }
}

static void psp13_free_buf(gapu_psp13_ctx_t *ctx, gapu_psp13_mc_buf_t *buf) {
    if (buf->gpu_mc_addr != 0u || buf->cpu_ptr != NULL || buf->mem_handle != NULL) {
        if (ctx->ops.free_mc != NULL) {
            ctx->ops.free_mc(ctx->ops.ctx, buf);
        }
        memset(buf, 0, sizeof(*buf));
    }
}

static gapu_psp13_status_t psp13_wait_c2p_mask(gapu_psp13_ctx_t *ctx,
                                               uint32_t          reg_dw,
                                               uint32_t          mask,
                                               uint32_t          expected,
                                               uint32_t         *out_val) {
    const uint32_t max_iters = psp13_poll_iters(ctx);
    const uint32_t step_us   = psp13_poll_step(ctx);
    uint32_t       val       = 0u;

    for (uint32_t i = 0u; i < max_iters; ++i) {
        if (!ctx->ops.mp0_read32(ctx->ops.ctx, reg_dw, &val)) {
            return GAPU_PSP13_ERR_IO;
        }
        if ((val & mask) == expected) {
            if (out_val != NULL) {
                *out_val = val;
            }
            return GAPU_PSP13_OK;
        }
        psp13_delay(ctx, step_us);
    }
    if (out_val != NULL) {
        *out_val = val;
    }
    return GAPU_PSP13_ERR_TIMEOUT;
}

static gapu_psp13_status_t psp13_ring_destroy_hw(gapu_psp13_ctx_t *ctx) {
    uint32_t resp = 0u;

    if (!ctx->ops.mp0_write32(ctx->ops.ctx, GAPU_PSP13_REG_C2PMSG_64,
                              GAPU_PSP13_CTRL_DESTROY_RINGS)) {
        return GAPU_PSP13_ERR_IO;
    }
    psp13_delay(ctx, 2000u);
    return psp13_wait_c2p_mask(ctx, GAPU_PSP13_REG_C2PMSG_64,
                               GAPU_PSP13_CTRL_RESP_FLAG,
                               GAPU_PSP13_CTRL_RESP_FLAG, &resp);
}

static gapu_psp13_status_t psp13_ring_create_hw(gapu_psp13_ctx_t *ctx) {
    uint32_t            resp = 0u;
    gapu_psp13_status_t st;

    /* Wait for TOS ready flag (bit 31 of C2PMSG_64). */
    st = psp13_wait_c2p_mask(ctx, GAPU_PSP13_REG_C2PMSG_64,
                             GAPU_PSP13_CTRL_RESP_FLAG,
                             GAPU_PSP13_CTRL_RESP_FLAG, &resp);
    if (st != GAPU_PSP13_OK) {
        return st;
    }

    if (!ctx->ops.mp0_write32(ctx->ops.ctx, GAPU_PSP13_REG_C2PMSG_69,
                              (uint32_t)(ctx->ring_buf.gpu_mc_addr & 0xFFFFFFFFu)) ||
        !ctx->ops.mp0_write32(ctx->ops.ctx, GAPU_PSP13_REG_C2PMSG_70,
                              (uint32_t)(ctx->ring_buf.gpu_mc_addr >> 32)) ||
        !ctx->ops.mp0_write32(ctx->ops.ctx, GAPU_PSP13_REG_C2PMSG_71,
                              (uint32_t)ctx->ring_buf.size) ||
        !ctx->ops.mp0_write32(ctx->ops.ctx, GAPU_PSP13_REG_C2PMSG_64,
                              GAPU_PSP13_CTRL_INIT_GPCOM_RING)) {
        return GAPU_PSP13_ERR_IO;
    }

    psp13_delay(ctx, 2000u);
    st = psp13_wait_c2p_mask(ctx, GAPU_PSP13_REG_C2PMSG_64,
                             GAPU_PSP13_CTRL_RESP_FLAG,
                             GAPU_PSP13_CTRL_RESP_FLAG, &resp);
    if (st != GAPU_PSP13_OK) {
        return st;
    }
    if ((resp & GAPU_PSP13_CTRL_STATUS_MASK) != 0u) {
        ctx->last_tos_status = resp & GAPU_PSP13_CTRL_STATUS_MASK;
        return GAPU_PSP13_ERR_TOS_STATUS;
    }
    return GAPU_PSP13_OK;
}

static gapu_psp13_status_t psp13_submit_cmd(gapu_psp13_ctx_t        *ctx,
                                            uint32_t                 cmd_id,
                                            uint32_t                 fw_type_tag,
                                            const uint32_t          *payload_words,
                                            size_t                   payload_word_count,
                                            gapu_psp13_resp_t       *out_resp) {
    if (!ctx->ring_ready || ctx->ring_buf.cpu_ptr == NULL ||
        ctx->cmd_buf.cpu_ptr == NULL || ctx->fence_buf.cpu_ptr == NULL) {
        return GAPU_PSP13_ERR_NOT_READY;
    }
    if (payload_word_count > 209u) {
        return GAPU_PSP13_ERR_INVALID_ARG;
    }

    gapu_psp13_cmd_resp_t *cmd = (gapu_psp13_cmd_resp_t *)ctx->cmd_buf.cpu_ptr;
    memset(cmd, 0, sizeof(*cmd));
    cmd->buf_size    = GAPU_PSP13_CMD_BUF_SIZE;
    cmd->buf_version = GAPU_PSP13_CMD_BUF_VERSION;
    cmd->cmd_id      = cmd_id;
    if (payload_words != NULL && payload_word_count > 0u) {
        memcpy(cmd->payload, payload_words, payload_word_count * sizeof(uint32_t));
    }
    psp13_flush(ctx, cmd, sizeof(*cmd));

    uint32_t wptr_dw = 0u;
    if (!ctx->ops.mp0_read32(ctx->ops.ctx, GAPU_PSP13_REG_C2PMSG_67, &wptr_dw)) {
        return GAPU_PSP13_ERR_IO;
    }

    const uint32_t ring_dw  = (uint32_t)(ctx->ring_buf.size / 4u);
    const uint32_t frame_dw = GAPU_PSP13_RING_FRAME_BYTES / 4u;
    if (ring_dw == 0u || (ring_dw % frame_dw) != 0u) {
        return GAPU_PSP13_ERR_NOT_READY;
    }

    const uint32_t slot_dw  = wptr_dw % ring_dw;
    const uint32_t slot_idx = slot_dw / frame_dw;
    gapu_psp13_rb_frame_t *ring_frames = (gapu_psp13_rb_frame_t *)ctx->ring_buf.cpu_ptr;
    gapu_psp13_rb_frame_t *frame       = &ring_frames[slot_idx];

    const uint32_t next_fence = ++ctx->fence_seq;
    memset(frame, 0, sizeof(*frame));
    frame->cmd_buf_addr_lo = (uint32_t)(ctx->cmd_buf.gpu_mc_addr & 0xFFFFFFFFu);
    frame->cmd_buf_addr_hi = (uint32_t)(ctx->cmd_buf.gpu_mc_addr >> 32);
    frame->cmd_buf_size    = GAPU_PSP13_CMD_BUF_SIZE;
    frame->fence_addr_lo   = (uint32_t)(ctx->fence_buf.gpu_mc_addr & 0xFFFFFFFFu);
    frame->fence_addr_hi   = (uint32_t)(ctx->fence_buf.gpu_mc_addr >> 32);
    frame->fence_value     = next_fence;
    psp13_flush(ctx, frame, sizeof(*frame));

    const uint32_t next_wptr_dw = (slot_dw + frame_dw) % ring_dw;
    if (!ctx->ops.mp0_write32(ctx->ops.ctx, GAPU_PSP13_REG_C2PMSG_67, next_wptr_dw)) {
        ctx->err_count++;
        ctx->last_cmd_id     = cmd_id;
        ctx->last_fw_type    = fw_type_tag;
        ctx->last_tos_status = 0xFFFFFFFFu;
        return GAPU_PSP13_ERR_IO;
    }

    /* Poll fence value in GPU-MC-mapped fence buffer. */
    volatile uint32_t *fence_ptr = (volatile uint32_t *)ctx->fence_buf.cpu_ptr;
    const uint32_t     max_iters = psp13_poll_iters(ctx);
    const uint32_t     step_us   = psp13_poll_step(ctx);
    bool               completed = false;

    for (uint32_t i = 0u; i < max_iters; ++i) {
        psp13_invalidate(ctx, ctx->fence_buf.cpu_ptr, sizeof(uint32_t));
        if (*fence_ptr == next_fence) {
            completed = true;
            break;
        }
        psp13_delay(ctx, step_us);
    }

    if (!completed) {
        ctx->err_count++;
        ctx->last_cmd_id     = cmd_id;
        ctx->last_fw_type    = fw_type_tag;
        ctx->last_tos_status = 0xFFFFFFFEu;
        return GAPU_PSP13_ERR_TIMEOUT;
    }

    psp13_invalidate(ctx, &cmd->resp, sizeof(cmd->resp));
    gapu_psp13_resp_t local_resp;
    memcpy(&local_resp, &cmd->resp, sizeof(local_resp));
    if (out_resp != NULL) {
        *out_resp = local_resp;
    }

    if (local_resp.status != 0u) {
        ctx->err_count++;
        ctx->last_cmd_id     = cmd_id;
        ctx->last_fw_type    = fw_type_tag;
        ctx->last_tos_status = local_resp.status;
        return GAPU_PSP13_ERR_TOS_STATUS;
    }

    ctx->ok_count++;
    return GAPU_PSP13_OK;
}

bool gapu_psp13_should_skip_hw_fw(gapu_psp_hw_fw_type_t hw_type, bool no_vcn) {
    switch (hw_type) {
    /* HARD INVARIANT: never load or overwrite live GOP DMCUB. */
    case GAPU_PSP_HW_FW_DMUB:
    /* Discrete-only or absent-on-610M IPs. */
    case GAPU_PSP_HW_FW_SMU:
    case GAPU_PSP_HW_FW_SDMA1:
    case GAPU_PSP_HW_FW_VCN1:
    case GAPU_PSP_HW_FW_VCN1_RAM:
    case GAPU_PSP_HW_FW_RLC_P:
        return true;
    case GAPU_PSP_HW_FW_VCN:
    case GAPU_PSP_HW_FW_VCN0_RAM:
        return no_vcn;
    default:
        return false;
    }
}

bool gapu_psp13_map_apple_fw_type(uint32_t               apple_fw_type,
                                  bool                   no_vcn,
                                  gapu_psp_hw_fw_type_t *out_hw_type,
                                  bool                  *out_skip) {
    if (out_hw_type != NULL) {
        *out_hw_type = GAPU_PSP_HW_FW_NONE;
    }
    if (out_skip != NULL) {
        *out_skip = false;
    }

    gapu_psp_hw_fw_type_t mapped = GAPU_PSP_HW_FW_NONE;
    switch (apple_fw_type) {
    case GAPU_APPLE_PSP_FW_SMU:
    case GAPU_APPLE_PSP_FW_SDMA1:
    case GAPU_APPLE_PSP_FW_RLC_P:
    case GAPU_APPLE_PSP_FW_VCN1:
    case GAPU_APPLE_PSP_FW_VCN1_RAM:
    case GAPU_APPLE_PSP_FW_TAP_GLOBAL:
    case GAPU_APPLE_PSP_FW_TAP_SE0:
    case GAPU_APPLE_PSP_FW_TAP_SE1:
    case GAPU_APPLE_PSP_FW_TAP_SE2:
    case GAPU_APPLE_PSP_FW_TAP_SE3:
    case GAPU_APPLE_PSP_FW_DMCUB:
        if (out_skip != NULL) {
            *out_skip = true;
        }
        return true;
    case GAPU_APPLE_PSP_FW_CE:          mapped = GAPU_PSP_HW_FW_CP_CE;       break;
    case GAPU_APPLE_PSP_FW_PFP:         mapped = GAPU_PSP_HW_FW_CP_PFP;      break;
    case GAPU_APPLE_PSP_FW_ME:          mapped = GAPU_PSP_HW_FW_CP_ME;       break;
    case GAPU_APPLE_PSP_FW_MEC1_JT:     mapped = GAPU_PSP_HW_FW_CP_MEC_ME1;  break;
    case GAPU_APPLE_PSP_FW_MEC2_JT:     mapped = GAPU_PSP_HW_FW_CP_MEC_ME2;  break;
    case GAPU_APPLE_PSP_FW_MEC1:        mapped = GAPU_PSP_HW_FW_CP_MEC;      break;
    case GAPU_APPLE_PSP_FW_MEC2:        mapped = GAPU_PSP_HW_FW_CP_MEC;      break;
    case GAPU_APPLE_PSP_FW_RLC:         mapped = GAPU_PSP_HW_FW_RLC_G;       break;
    case GAPU_APPLE_PSP_FW_SDMA0:       mapped = GAPU_PSP_HW_FW_SDMA0;       break;
    case GAPU_APPLE_PSP_FW_VCN0:        mapped = GAPU_PSP_HW_FW_VCN;         break;
    case GAPU_APPLE_PSP_FW_RLC_SR_GPM:  mapped = GAPU_PSP_HW_FW_RLC_SR_GPM;  break;
    case GAPU_APPLE_PSP_FW_RLC_SR_SRM:  mapped = GAPU_PSP_HW_FW_RLC_SR_SRM;  break;
    case GAPU_APPLE_PSP_FW_RLC_SR_CNTL: mapped = GAPU_PSP_HW_FW_RLC_SR_CNTL; break;
    case GAPU_APPLE_PSP_FW_RLC_IRAM:    mapped = GAPU_PSP_HW_FW_RLC_IRAM;    break;
    case GAPU_APPLE_PSP_FW_RLC_DRAM:    mapped = GAPU_PSP_HW_FW_RLC_DRAM;    break;
    case GAPU_APPLE_PSP_FW_VCN0_RAM:    mapped = GAPU_PSP_HW_FW_VCN0_RAM;    break;
    case GAPU_APPLE_PSP_FW_TOC:         mapped = GAPU_PSP_HW_FW_TOC;         break;
    default:
        return false;
    }

    if (out_hw_type != NULL) {
        *out_hw_type = mapped;
    }
    if (out_skip != NULL && gapu_psp13_should_skip_hw_fw(mapped, no_vcn)) {
        *out_skip = true;
    }
    return true;
}

gapu_psp13_status_t gapu_psp13_init(gapu_psp13_ctx_t          *ctx,
                                    const gapu_psp13_ops_t    *ops,
                                    const gapu_psp13_config_t *cfg) {
    if (ctx == NULL || ops == NULL ||
        ops->mp0_read32 == NULL || ops->mp0_write32 == NULL ||
        ops->alloc_mc == NULL || ops->free_mc == NULL) {
        return GAPU_PSP13_ERR_INVALID_ARG;
    }
    memset(ctx, 0, sizeof(*ctx));
    ctx->ops = *ops;
    if (cfg != NULL) {
        ctx->cfg = *cfg;
    }
    ctx->initialized = true;
    return GAPU_PSP13_OK;
}

bool gapu_psp13_is_sos_alive(gapu_psp13_ctx_t *ctx) {
    if (ctx == NULL || !ctx->initialized) {
        return false;
    }
    uint32_t sol = 0u;
    if (!ctx->ops.mp0_read32(ctx->ops.ctx, GAPU_PSP13_REG_C2PMSG_81, &sol)) {
        ctx->sos_alive = false;
        return false;
    }
    ctx->sos_alive = (sol != 0u);
    return ctx->sos_alive;
}

gapu_psp13_status_t gapu_psp13_hw_init(gapu_psp13_ctx_t *ctx,
                                       const uint8_t    *toc_data,
                                       size_t            toc_size,
                                       const uint8_t    *asd_data,
                                       size_t            asd_size) {
    if (ctx == NULL || !ctx->initialized) {
        return GAPU_PSP13_ERR_INVALID_ARG;
    }

    /* Reset any previous hardware state cleanly before re-init (e.g. post-reset/resume). */
    if (ctx->ring_ready || ctx->tmr_ready) {
        (void)gapu_psp13_hw_exit(ctx);
    }

    if (!gapu_psp13_is_sos_alive(ctx)) {
        return GAPU_PSP13_ERR_SOS_NOT_ALIVE;
    }

    /* Allocate GPU-MC-mapped KM ring, command buffer, fence page, and 1 MiB staging buffer. */
    if (!ctx->ops.alloc_mc(ctx->ops.ctx, GAPU_PSP13_RING_SIZE_BYTES, 4096u,
                           GAPU_PSP13_MEM_VISIBLE_VRAM, &ctx->ring_buf) ||
        ctx->ring_buf.gpu_mc_addr == 0u || ctx->ring_buf.cpu_ptr == NULL) {
        goto fail_alloc;
    }
    if (!ctx->ops.alloc_mc(ctx->ops.ctx, 4096u, 4096u,
                           GAPU_PSP13_MEM_VISIBLE_VRAM, &ctx->cmd_buf) ||
        ctx->cmd_buf.gpu_mc_addr == 0u || ctx->cmd_buf.cpu_ptr == NULL) {
        goto fail_alloc;
    }
    if (!ctx->ops.alloc_mc(ctx->ops.ctx, 4096u, 4096u,
                           GAPU_PSP13_MEM_VISIBLE_VRAM, &ctx->fence_buf) ||
        ctx->fence_buf.gpu_mc_addr == 0u || ctx->fence_buf.cpu_ptr == NULL) {
        goto fail_alloc;
    }
    if (!ctx->ops.alloc_mc(ctx->ops.ctx, GAPU_PSP13_STAGING_CAP, 4096u,
                           GAPU_PSP13_MEM_VISIBLE_VRAM, &ctx->staging_buf) ||
        ctx->staging_buf.gpu_mc_addr == 0u || ctx->staging_buf.cpu_ptr == NULL) {
        goto fail_alloc;
    }

    memset(ctx->ring_buf.cpu_ptr, 0, ctx->ring_buf.size);
    memset(ctx->cmd_buf.cpu_ptr, 0, ctx->cmd_buf.size);
    memset(ctx->fence_buf.cpu_ptr, 0, ctx->fence_buf.size);
    psp13_flush(ctx, ctx->ring_buf.cpu_ptr, ctx->ring_buf.size);
    psp13_flush(ctx, ctx->fence_buf.cpu_ptr, ctx->fence_buf.size);
    ctx->fence_seq = 0u;

    /* Create GPCOM KM ring. */
    gapu_psp13_status_t st = psp13_ring_create_hw(ctx);
    if (st != GAPU_PSP13_OK) {
        (void)gapu_psp13_hw_exit(ctx);
        return st;
    }
    ctx->ring_ready = true;

    /* Step 1: LOAD_TOC (optional; obtains firmware-requested TMR size). */
    uint32_t tmr_size = GAPU_PSP13_DEFAULT_TMR_SIZE;
    if (toc_data != NULL && toc_size > 0u) {
        if (toc_size > ctx->staging_buf.size) {
            (void)gapu_psp13_hw_exit(ctx);
            return GAPU_PSP13_ERR_TOO_LARGE;
        }
        memcpy(ctx->staging_buf.cpu_ptr, toc_data, toc_size);
        psp13_flush(ctx, ctx->staging_buf.cpu_ptr, toc_size);

        uint32_t payload[3];
        payload[0] = (uint32_t)(ctx->staging_buf.gpu_mc_addr & 0xFFFFFFFFu);
        payload[1] = (uint32_t)(ctx->staging_buf.gpu_mc_addr >> 32);
        payload[2] = (uint32_t)toc_size;

        gapu_psp13_resp_t resp;
        memset(&resp, 0, sizeof(resp));
        st = psp13_submit_cmd(ctx, GAPU_PSP13_CMD_LOAD_TOC, GAPU_PSP_HW_FW_TOC,
                              payload, 3u, &resp);
        if (st != GAPU_PSP13_OK) {
            (void)gapu_psp13_hw_exit(ctx);
            return st;
        }
        if (resp.tmr_size >= 0x100000u && resp.tmr_size <= 0x04000000u) {
            tmr_size = (resp.tmr_size + 0xFFFu) & ~0xFFFu;
        }
    }

    /* Step 2: Allocate TMR (prefer invisible VRAM, fall back to visible VRAM) and SETUP_TMR. */
    bool tmr_ok = ctx->ops.alloc_mc(ctx->ops.ctx, tmr_size, GAPU_PSP13_TMR_ALIGN,
                                    GAPU_PSP13_MEM_INVISIBLE_VRAM, &ctx->tmr_buf);
    if (!tmr_ok || ctx->tmr_buf.gpu_mc_addr == 0u) {
        tmr_ok = ctx->ops.alloc_mc(ctx->ops.ctx, tmr_size, GAPU_PSP13_TMR_ALIGN,
                                   GAPU_PSP13_MEM_VISIBLE_VRAM, &ctx->tmr_buf);
    }
    if (!tmr_ok || ctx->tmr_buf.gpu_mc_addr == 0u) {
        (void)gapu_psp13_hw_exit(ctx);
        return GAPU_PSP13_ERR_ALLOC;
    }
    ctx->tmr_size = tmr_size;

    {
        uint32_t payload[6];
        memset(payload, 0, sizeof(payload));
        payload[0] = (uint32_t)(ctx->tmr_buf.gpu_mc_addr & 0xFFFFFFFFu);
        payload[1] = (uint32_t)(ctx->tmr_buf.gpu_mc_addr >> 32);
        payload[2] = tmr_size;
        /* payload[3] = tmr_flags (0 on bare-metal APU), payload[4..5] = 0 */

        gapu_psp13_resp_t resp;
        memset(&resp, 0, sizeof(resp));
        st = psp13_submit_cmd(ctx, GAPU_PSP13_CMD_SETUP_TMR, 0u, payload, 6u, &resp);
        if (st != GAPU_PSP13_OK) {
            (void)gapu_psp13_hw_exit(ctx);
            return st;
        }
        ctx->tmr_ready = true;
    }

    /* Step 3: Optional LOAD_ASD (Trusted Application host driver). */
    if (asd_data != NULL && asd_size > 0u) {
        if (asd_size > ctx->staging_buf.size) {
            (void)gapu_psp13_hw_exit(ctx);
            return GAPU_PSP13_ERR_TOO_LARGE;
        }
        memcpy(ctx->staging_buf.cpu_ptr, asd_data, asd_size);
        psp13_flush(ctx, ctx->staging_buf.cpu_ptr, asd_size);

        uint32_t payload[6];
        memset(payload, 0, sizeof(payload));
        payload[0] = (uint32_t)(ctx->staging_buf.gpu_mc_addr & 0xFFFFFFFFu);
        payload[1] = (uint32_t)(ctx->staging_buf.gpu_mc_addr >> 32);
        payload[2] = (uint32_t)asd_size;

        gapu_psp13_resp_t resp;
        memset(&resp, 0, sizeof(resp));
        st = psp13_submit_cmd(ctx, GAPU_PSP13_CMD_LOAD_ASD, 0u, payload, 6u, &resp);
        if (st == GAPU_PSP13_OK) {
            ctx->asd_loaded     = true;
            ctx->asd_session_id = resp.session_id;
        }
        /* Non-fatal if ASD returns unsupported on a given BIOS; TMR + IP FW load still proceed. */
    }

    return GAPU_PSP13_OK;

fail_alloc:
    (void)gapu_psp13_hw_exit(ctx);
    return GAPU_PSP13_ERR_ALLOC;
}

gapu_psp13_status_t gapu_psp13_load_ip_fw(gapu_psp13_ctx_t      *ctx,
                                          gapu_psp_hw_fw_type_t  hw_fw_type,
                                          const uint8_t         *fw_data,
                                          size_t                 fw_size,
                                          uint64_t              *out_tmr_addr) {
    if (ctx == NULL || !ctx->initialized) {
        return GAPU_PSP13_ERR_INVALID_ARG;
    }
    if (gapu_psp13_should_skip_hw_fw(hw_fw_type, ctx->cfg.no_vcn)) {
        ctx->skip_count++;
        if (out_tmr_addr != NULL) {
            *out_tmr_addr = 0u;
        }
        return GAPU_PSP13_SKIPPED;
    }
    if (!ctx->ring_ready || !ctx->tmr_ready) {
        return GAPU_PSP13_ERR_NOT_READY;
    }
    if (fw_data == NULL || fw_size == 0u) {
        return GAPU_PSP13_ERR_INVALID_ARG;
    }
    if (fw_size > ctx->staging_buf.size) {
        return GAPU_PSP13_ERR_TOO_LARGE;
    }

    memcpy(ctx->staging_buf.cpu_ptr, fw_data, fw_size);
    psp13_flush(ctx, ctx->staging_buf.cpu_ptr, fw_size);

    uint32_t payload[4];
    payload[0] = (uint32_t)(ctx->staging_buf.gpu_mc_addr & 0xFFFFFFFFu);
    payload[1] = (uint32_t)(ctx->staging_buf.gpu_mc_addr >> 32);
    payload[2] = (uint32_t)fw_size;
    payload[3] = (uint32_t)hw_fw_type;

    gapu_psp13_resp_t resp;
    memset(&resp, 0, sizeof(resp));
    gapu_psp13_status_t st = psp13_submit_cmd(ctx, GAPU_PSP13_CMD_LOAD_IP_FW,
                                              (uint32_t)hw_fw_type,
                                              payload, 4u, &resp);
    if (st != GAPU_PSP13_OK) {
        return st;
    }
    if (out_tmr_addr != NULL) {
        *out_tmr_addr = (uint64_t)resp.fw_addr_lo | ((uint64_t)resp.fw_addr_hi << 32);
    }
    return GAPU_PSP13_OK;
}

gapu_psp13_status_t gapu_psp13_load_apple_fw(gapu_psp13_ctx_t *ctx,
                                             uint32_t          apple_fw_type,
                                             const uint8_t    *fw_data,
                                             size_t            fw_size,
                                             uint64_t         *out_tmr_addr) {
    if (ctx == NULL || !ctx->initialized) {
        return GAPU_PSP13_ERR_INVALID_ARG;
    }
    gapu_psp_hw_fw_type_t hw_type = GAPU_PSP_HW_FW_NONE;
    bool                  skip    = false;
    if (!gapu_psp13_map_apple_fw_type(apple_fw_type, ctx->cfg.no_vcn, &hw_type, &skip)) {
        return GAPU_PSP13_ERR_INVALID_ARG;
    }
    if (skip) {
        ctx->skip_count++;
        if (apple_fw_type < GAPU_PSP13_MAX_TRACKED_FW) {
            ctx->fw_records[apple_fw_type].loaded      = true;
            ctx->fw_records[apple_fw_type].fw_tmr_addr = 0u;
            ctx->fw_records[apple_fw_type].fw_size     = 0u;
        }
        if (out_tmr_addr != NULL) {
            *out_tmr_addr = 0u;
        }
        return GAPU_PSP13_SKIPPED;
    }

    uint64_t            tmr_addr = 0u;
    gapu_psp13_status_t st = gapu_psp13_load_ip_fw(ctx, hw_type, fw_data, fw_size, &tmr_addr);
    if (st == GAPU_PSP13_OK && apple_fw_type < GAPU_PSP13_MAX_TRACKED_FW) {
        ctx->fw_records[apple_fw_type].loaded      = true;
        ctx->fw_records[apple_fw_type].fw_tmr_addr = tmr_addr;
        ctx->fw_records[apple_fw_type].fw_size     = (uint32_t)fw_size;
    }
    if (out_tmr_addr != NULL) {
        *out_tmr_addr = tmr_addr;
    }
    return st;
}

gapu_psp13_status_t gapu_psp13_autoload_rlc(gapu_psp13_ctx_t *ctx) {
    if (ctx == NULL || !ctx->initialized) {
        return GAPU_PSP13_ERR_INVALID_ARG;
    }
    gapu_psp13_resp_t resp;
    memset(&resp, 0, sizeof(resp));
    gapu_psp13_status_t st = psp13_submit_cmd(ctx, GAPU_PSP13_CMD_AUTOLOAD_RLC,
                                              0u, NULL, 0u, &resp);
    if (st == GAPU_PSP13_OK) {
        ctx->rlc_autoloaded = true;
    }
    return st;
}

gapu_psp13_status_t gapu_psp13_prog_reg(gapu_psp13_ctx_t *ctx,
                                        uint32_t          reg_id,
                                        uint32_t          reg_value) {
    if (ctx == NULL || !ctx->initialized) {
        return GAPU_PSP13_ERR_INVALID_ARG;
    }
    uint32_t payload[2];
    payload[0] = reg_value;
    payload[1] = reg_id;

    gapu_psp13_resp_t resp;
    memset(&resp, 0, sizeof(resp));
    return psp13_submit_cmd(ctx, GAPU_PSP13_CMD_PROG_REG, reg_id, payload, 2u, &resp);
}

bool gapu_psp13_query_apple_fw_status(const gapu_psp13_ctx_t *ctx,
                                      uint32_t                apple_fw_type,
                                      bool                   *out_loaded,
                                      uint64_t               *out_tmr_addr) {
    if (ctx == NULL || apple_fw_type >= GAPU_PSP13_MAX_TRACKED_FW) {
        return false;
    }
    if (out_loaded != NULL) {
        *out_loaded = ctx->fw_records[apple_fw_type].loaded;
    }
    if (out_tmr_addr != NULL) {
        *out_tmr_addr = ctx->fw_records[apple_fw_type].fw_tmr_addr;
    }
    return true;
}

gapu_psp13_status_t gapu_psp13_hw_exit(gapu_psp13_ctx_t *ctx) {
    if (ctx == NULL || !ctx->initialized) {
        return GAPU_PSP13_ERR_INVALID_ARG;
    }
    gapu_psp13_status_t final_st = GAPU_PSP13_OK;

    if (ctx->ring_ready && ctx->tmr_ready) {
        gapu_psp13_resp_t resp;
        memset(&resp, 0, sizeof(resp));
        gapu_psp13_status_t st = psp13_submit_cmd(ctx, GAPU_PSP13_CMD_DESTROY_TMR,
                                                  0u, NULL, 0u, &resp);
        if (st != GAPU_PSP13_OK) {
            final_st = st;
        }
    }
    if (ctx->ring_ready) {
        gapu_psp13_status_t st = psp13_ring_destroy_hw(ctx);
        if (st != GAPU_PSP13_OK && final_st == GAPU_PSP13_OK) {
            final_st = st;
        }
    }

    ctx->tmr_ready      = false;
    ctx->ring_ready     = false;
    ctx->asd_loaded     = false;
    ctx->rlc_autoloaded = false;
    ctx->asd_session_id = 0u;
    memset(ctx->fw_records, 0, sizeof(ctx->fw_records));

    psp13_free_buf(ctx, &ctx->tmr_buf);
    psp13_free_buf(ctx, &ctx->staging_buf);
    psp13_free_buf(ctx, &ctx->fence_buf);
    psp13_free_buf(ctx, &ctx->cmd_buf);
    psp13_free_buf(ctx, &ctx->ring_buf);

    return final_st;
}
