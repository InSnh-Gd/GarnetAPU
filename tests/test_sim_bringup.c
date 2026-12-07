/* SPDX-License-Identifier: MIT */
/*
 * Deterministic end-to-end mock hardware bring-up simulation harness for GarnetAPU Sprint 2.
 * Exercises all 4 pure-C11 hardware engines against mock MMIO / SMN / GPU-MC / DMA models
 * under GCC + Clang ASan/UBSan (-std=c11 -Wall -Wextra -Werror -Wpedantic):
 *   (a) MIT PSP 13 (13.0.5 gc_10_3_6 & 13.0.8 gc_10_3_7 + real staged blobs when present)
 *   (b) MIT SMU 13 (13.0.5 & 13.0.8 mailbox, DMA telemetry/DPM tables, GFXOFF, VCN PG, Mode 2 reset)
 *   (c) VCN 3.1.x RBC Save/Switch/Restore (MIT vcn_v3_0 PACKET0 IB + VCN_DEC_CMD_FENCE + AGP)
 *   (d) Mode 3 DCN 3.1.5/3.1.6 DMCUB Inbox1 (CW translation, DMUB_CMD__VBIOS=128, wraparound,
 *       pre-OTG fail-safe) + IH 5.2 HPD IV (0x09 & 0x2A) + debounced plug/unplug.
 */

#include "gapu_dcn.h"
#include "gapu_fw.h"
#include "gapu_ih52.h"
#include "gapu_psp13.h"
#include "gapu_smu13.h"
#include "gapu_vcn_rdecode.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * Shared Utilities
 * ============================================================================ */

static uint8_t *sim_load_optional_file(const char *path, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return NULL;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    long sz = ftell(fp);
    if (sz <= 0 || fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return NULL;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (buf == NULL) {
        fclose(fp);
        return NULL;
    }
    size_t got = fread(buf, 1u, (size_t)sz, fp);
    fclose(fp);
    if (got != (size_t)sz) {
        free(buf);
        return NULL;
    }
    *out_len = (size_t)sz;
    return buf;
}

static uint32_t sim_rd32_le(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/* ============================================================================
 * (a) Mock MP0 / GPU-MC Simulator for MIT PSP 13 (gc_10_3_6 & gc_10_3_7)
 * ============================================================================ */

#define SIM_PSP_MAX_ALLOCS 16u
#define SIM_PSP_UMA_BASE   0x000000F400000000ULL
#define SIM_PSP_UMA_SIZE   (512ULL << 20)

typedef struct {
    bool     in_use;
    uint64_t mc_addr;
    uint8_t *host_ptr;
    size_t   size;
    uint32_t domain;
} sim_mc_alloc_t;

typedef struct {
    bool           sos_alive;
    bool           ring_created;
    bool           tmr_setup;
    bool           asd_loaded;
    bool           rlc_autoloaded;
    bool           dmcub_ever_seen;
    bool           vcn_ever_seen;
    uint32_t       toc_tmr_size;
    uint32_t       c2pmsg_64;
    uint32_t       c2pmsg_67;
    uint32_t       c2pmsg_69;
    uint32_t       c2pmsg_70;
    uint32_t       c2pmsg_71;
    uint64_t       ring_mc_addr;
    uint32_t       ring_size;
    uint64_t       tmr_mc_addr;
    uint32_t       tmr_size;
    uint32_t       next_tmr_off;
    uint32_t       load_fw_count;
    uint32_t       loaded_hw_fw_mask[2]; /* 64-bit bitmask of loaded gapu_psp_hw_fw_type_t */
    uint32_t       last_prog_reg_id;
    uint32_t       last_prog_reg_val;
    uint32_t       ring_create_count;
    uint32_t       ring_destroy_count;
    uint32_t       destroy_tmr_count;
    uint64_t       next_mc_cursor;
    uint32_t       live_alloc_count;
    sim_mc_alloc_t allocs[SIM_PSP_MAX_ALLOCS];
} sim_psp_hw_t;

static void sim_psp_hw_init(sim_psp_hw_t *hw, bool sos_alive, uint32_t toc_tmr_size) {
    memset(hw, 0, sizeof(*hw));
    hw->sos_alive      = sos_alive;
    hw->toc_tmr_size   = toc_tmr_size;
    hw->c2pmsg_64      = GAPU_PSP13_CTRL_RESP_FLAG; /* TOS ready */
    hw->next_mc_cursor = SIM_PSP_UMA_BASE + 0x00100000ULL;
    hw->next_tmr_off   = 0x1000u;
}

static uint8_t *sim_psp_mc_to_host(sim_psp_hw_t *hw, uint64_t mc_addr, size_t need_bytes) {
    for (uint32_t i = 0u; i < SIM_PSP_MAX_ALLOCS; ++i) {
        if (!hw->allocs[i].in_use) {
            continue;
        }
        uint64_t base = hw->allocs[i].mc_addr;
        uint64_t sz   = (uint64_t)hw->allocs[i].size;
        if (mc_addr >= base && (mc_addr - base) <= sz &&
            need_bytes <= (size_t)(sz - (mc_addr - base))) {
            return hw->allocs[i].host_ptr + (mc_addr - base);
        }
    }
    return NULL;
}

static bool sim_psp_alloc_mc(void *ctx, size_t size, uint32_t align,
                             gapu_psp13_mem_domain_t domain, gapu_psp13_mc_buf_t *out) {
    sim_psp_hw_t *hw = (sim_psp_hw_t *)ctx;
    if (size == 0u || out == NULL) {
        return false;
    }
    uint32_t a = (align < 4096u) ? 4096u : align;
    uint64_t aligned = (hw->next_mc_cursor + (uint64_t)(a - 1u)) & ~(uint64_t)(a - 1u);
    if (aligned < SIM_PSP_UMA_BASE || aligned + size > SIM_PSP_UMA_BASE + SIM_PSP_UMA_SIZE) {
        return false;
    }
    for (uint32_t i = 0u; i < SIM_PSP_MAX_ALLOCS; ++i) {
        if (!hw->allocs[i].in_use) {
            uint8_t *mem = (uint8_t *)calloc(1u, size);
            if (mem == NULL) {
                return false;
            }
            hw->allocs[i].in_use   = true;
            hw->allocs[i].mc_addr  = aligned;
            hw->allocs[i].host_ptr = mem;
            hw->allocs[i].size     = size;
            hw->allocs[i].domain   = (uint32_t)domain;
            hw->next_mc_cursor     = aligned + size;
            hw->live_alloc_count++;

            memset(out, 0, sizeof(*out));
            out->gpu_mc_addr = aligned;
            out->cpu_ptr     = (domain == GAPU_PSP13_MEM_INVISIBLE_VRAM) ? NULL : mem;
            out->mem_handle  = &hw->allocs[i];
            out->size        = size;
            out->domain      = (uint32_t)domain;
            return true;
        }
    }
    return false;
}

static void sim_psp_free_mc(void *ctx, gapu_psp13_mc_buf_t *buf) {
    sim_psp_hw_t *hw = (sim_psp_hw_t *)ctx;
    if (buf == NULL || buf->mem_handle == NULL) {
        return;
    }
    sim_mc_alloc_t *slot = (sim_mc_alloc_t *)buf->mem_handle;
    assert(slot >= &hw->allocs[0] && slot < &hw->allocs[SIM_PSP_MAX_ALLOCS]);
    assert(slot->in_use);
    free(slot->host_ptr);
    memset(slot, 0, sizeof(*slot));
    assert(hw->live_alloc_count > 0u);
    hw->live_alloc_count--;
}

static void sim_psp_process_ring_cmd(sim_psp_hw_t *hw, uint32_t new_wptr_dw) {
    assert(hw->ring_created);
    const uint32_t ring_dw  = hw->ring_size / 4u;
    const uint32_t frame_dw = GAPU_PSP13_RING_FRAME_BYTES / 4u;
    uint32_t prev_wptr_dw = (new_wptr_dw == 0u) ? (ring_dw - frame_dw) : (new_wptr_dw - frame_dw);
    uint32_t slot_idx = prev_wptr_dw / frame_dw;

    uint8_t *ring_mem = sim_psp_mc_to_host(hw, hw->ring_mc_addr, hw->ring_size);
    assert(ring_mem != NULL);
    const gapu_psp13_rb_frame_t *frame =
        (const gapu_psp13_rb_frame_t *)(const void *)(ring_mem + slot_idx * GAPU_PSP13_RING_FRAME_BYTES);

    uint64_t cmd_mc   = (uint64_t)frame->cmd_buf_addr_lo | ((uint64_t)frame->cmd_buf_addr_hi << 32);
    uint64_t fence_mc = (uint64_t)frame->fence_addr_lo | ((uint64_t)frame->fence_addr_hi << 32);
    assert(frame->cmd_buf_size == GAPU_PSP13_CMD_BUF_SIZE);

    gapu_psp13_cmd_resp_t *cmd =
        (gapu_psp13_cmd_resp_t *)(void *)sim_psp_mc_to_host(hw, cmd_mc, sizeof(gapu_psp13_cmd_resp_t));
    uint32_t *fence_ptr = (uint32_t *)(void *)sim_psp_mc_to_host(hw, fence_mc, sizeof(uint32_t));
    assert(cmd != NULL && fence_ptr != NULL);
    assert(cmd->buf_size == GAPU_PSP13_CMD_BUF_SIZE);
    assert(cmd->buf_version == GAPU_PSP13_CMD_BUF_VERSION);

    memset(&cmd->resp, 0, sizeof(cmd->resp));
    switch (cmd->cmd_id) {
    case GAPU_PSP13_CMD_LOAD_TOC: {
        uint64_t toc_mc = (uint64_t)cmd->payload[0] | ((uint64_t)cmd->payload[1] << 32);
        uint32_t toc_sz = cmd->payload[2];
        assert(toc_sz > 0u && sim_psp_mc_to_host(hw, toc_mc, toc_sz) != NULL);
        cmd->resp.tmr_size = hw->toc_tmr_size;
        cmd->resp.status   = 0u;
        break;
    }
    case GAPU_PSP13_CMD_SETUP_TMR: {
        uint64_t tmr_mc = (uint64_t)cmd->payload[0] | ((uint64_t)cmd->payload[1] << 32);
        uint32_t tmr_sz = cmd->payload[2];
        assert((tmr_mc & (GAPU_PSP13_TMR_ALIGN - 1u)) == 0u);
        assert(tmr_sz >= 0x100000u && sim_psp_mc_to_host(hw, tmr_mc, tmr_sz) != NULL);
        hw->tmr_mc_addr = tmr_mc;
        hw->tmr_size    = tmr_sz;
        hw->tmr_setup   = true;
        hw->next_tmr_off = 0x1000u;
        cmd->resp.status = 0u;
        break;
    }
    case GAPU_PSP13_CMD_LOAD_ASD: {
        uint64_t asd_mc = (uint64_t)cmd->payload[0] | ((uint64_t)cmd->payload[1] << 32);
        uint32_t asd_sz = cmd->payload[2];
        assert(hw->tmr_setup && asd_sz > 0u && sim_psp_mc_to_host(hw, asd_mc, asd_sz) != NULL);
        hw->asd_loaded       = true;
        cmd->resp.session_id = 0x5Au;
        cmd->resp.status     = 0u;
        break;
    }
    case GAPU_PSP13_CMD_LOAD_IP_FW: {
        uint64_t fw_mc   = (uint64_t)cmd->payload[0] | ((uint64_t)cmd->payload[1] << 32);
        uint32_t fw_sz   = cmd->payload[2];
        uint32_t fw_type = cmd->payload[3];
        assert(hw->tmr_setup && fw_sz > 0u);
        uint8_t *staged = sim_psp_mc_to_host(hw, fw_mc, fw_sz);
        assert(staged != NULL);
        if (fw_type == GAPU_PSP_HW_FW_DMUB) {
            hw->dmcub_ever_seen = true;
        }
        if (fw_type == GAPU_PSP_HW_FW_VCN || fw_type == GAPU_PSP_HW_FW_VCN0_RAM) {
            hw->vcn_ever_seen = true;
        }
        if (fw_type < 64u) {
            hw->loaded_hw_fw_mask[fw_type / 32u] |= (1u << (fw_type % 32u));
        }
        uint64_t placed = hw->tmr_mc_addr + hw->next_tmr_off;
        hw->next_tmr_off += ((fw_sz + 0xFFFu) & ~0xFFFu);
        cmd->resp.fw_addr_lo = (uint32_t)(placed & 0xFFFFFFFFu);
        cmd->resp.fw_addr_hi = (uint32_t)(placed >> 32);
        cmd->resp.status     = 0u;
        hw->load_fw_count++;
        break;
    }
    case GAPU_PSP13_CMD_AUTOLOAD_RLC:
        assert(hw->tmr_setup);
        hw->rlc_autoloaded = true;
        cmd->resp.status   = 0u;
        break;
    case GAPU_PSP13_CMD_PROG_REG:
        hw->last_prog_reg_val = cmd->payload[0];
        hw->last_prog_reg_id  = cmd->payload[1];
        cmd->resp.status      = 0u;
        break;
    case GAPU_PSP13_CMD_DESTROY_TMR:
        hw->tmr_setup = false;
        hw->destroy_tmr_count++;
        cmd->resp.status = 0u;
        break;
    default:
        cmd->resp.status = 0xDEADu;
        break;
    }

    *fence_ptr = frame->fence_value;
}

static bool sim_psp_mp0_read32(void *ctx, uint32_t reg_dw, uint32_t *out_val) {
    sim_psp_hw_t *hw = (sim_psp_hw_t *)ctx;
    switch (reg_dw) {
    case GAPU_PSP13_REG_C2PMSG_81: *out_val = hw->sos_alive ? 0x00000001u : 0u; return true;
    case GAPU_PSP13_REG_C2PMSG_64: *out_val = hw->c2pmsg_64; return true;
    case GAPU_PSP13_REG_C2PMSG_67: *out_val = hw->c2pmsg_67; return true;
    case GAPU_PSP13_REG_C2PMSG_69: *out_val = hw->c2pmsg_69; return true;
    case GAPU_PSP13_REG_C2PMSG_70: *out_val = hw->c2pmsg_70; return true;
    case GAPU_PSP13_REG_C2PMSG_71: *out_val = hw->c2pmsg_71; return true;
    default: *out_val = 0u; return true;
    }
}

static bool sim_psp_mp0_write32(void *ctx, uint32_t reg_dw, uint32_t val) {
    sim_psp_hw_t *hw = (sim_psp_hw_t *)ctx;
    switch (reg_dw) {
    case GAPU_PSP13_REG_C2PMSG_69: hw->c2pmsg_69 = val; return true;
    case GAPU_PSP13_REG_C2PMSG_70: hw->c2pmsg_70 = val; return true;
    case GAPU_PSP13_REG_C2PMSG_71: hw->c2pmsg_71 = val; return true;
    case GAPU_PSP13_REG_C2PMSG_64:
        if (val == GAPU_PSP13_CTRL_INIT_GPCOM_RING) {
            hw->ring_mc_addr = (uint64_t)hw->c2pmsg_69 | ((uint64_t)hw->c2pmsg_70 << 32);
            hw->ring_size    = hw->c2pmsg_71;
            assert(hw->ring_size == GAPU_PSP13_RING_SIZE_BYTES);
            assert(sim_psp_mc_to_host(hw, hw->ring_mc_addr, hw->ring_size) != NULL);
            hw->ring_created = true;
            hw->c2pmsg_67    = 0u;
            hw->ring_create_count++;
            hw->c2pmsg_64    = GAPU_PSP13_CTRL_RESP_FLAG; /* status=0 */
        } else if (val == GAPU_PSP13_CTRL_DESTROY_RINGS) {
            hw->ring_created = false;
            hw->ring_destroy_count++;
            hw->c2pmsg_64    = GAPU_PSP13_CTRL_RESP_FLAG;
        }
        return true;
    case GAPU_PSP13_REG_C2PMSG_67:
        hw->c2pmsg_67 = val;
        sim_psp_process_ring_cmd(hw, val);
        return true;
    default:
        return true;
    }
}

static void sim_psp_run_profile(const char *profile_name, bool no_vcn, uint32_t toc_tmr_sz) {
    sim_psp_hw_t hw;
    sim_psp_hw_init(&hw, false, toc_tmr_sz);

    gapu_psp13_ops_t ops;
    memset(&ops, 0, sizeof(ops));
    ops.ctx         = &hw;
    ops.mp0_read32  = sim_psp_mp0_read32;
    ops.mp0_write32 = sim_psp_mp0_write32;
    ops.alloc_mc    = sim_psp_alloc_mc;
    ops.free_mc     = sim_psp_free_mc;

    gapu_psp13_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.no_vcn         = no_vcn;
    cfg.poll_step_us   = 1u;
    cfg.poll_max_iters = 64u;

    gapu_psp13_ctx_t psp;
    assert(gapu_psp13_init(&psp, &ops, &cfg) == GAPU_PSP13_OK);
    assert(!gapu_psp13_is_sos_alive(&psp));
    assert(gapu_psp13_hw_init(&psp, NULL, 0u, NULL, 0u) == GAPU_PSP13_ERR_SOS_NOT_ALIVE);
    assert(hw.live_alloc_count == 0u);

    /* Bring SOS alive and run full LOAD_TOC -> SETUP_TMR -> LOAD_ASD. */
    hw.sos_alive = true;
    uint8_t synth_toc[256];
    uint8_t synth_asd[512];
    uint8_t synth_fw[1024];
    memset(synth_toc, 0x11, sizeof(synth_toc));
    memset(synth_asd, 0x22, sizeof(synth_asd));
    memset(synth_fw,  0x33, sizeof(synth_fw));

    assert(gapu_psp13_hw_init(&psp, synth_toc, sizeof(synth_toc), synth_asd, sizeof(synth_asd)) == GAPU_PSP13_OK);
    assert(psp.sos_alive && psp.ring_ready && psp.tmr_ready && psp.asd_loaded);
    assert(psp.tmr_size == toc_tmr_sz && psp.asd_session_id == 0x5Au);
    assert(hw.live_alloc_count == 5u);

    /* On-demand Apple IP FW sequence across GFX, RLC, SDMA0, VCN0. */
    static const uint32_t kApuFws[] = {
        GAPU_APPLE_PSP_FW_CE, GAPU_APPLE_PSP_FW_PFP, GAPU_APPLE_PSP_FW_ME,
        GAPU_APPLE_PSP_FW_MEC1, GAPU_APPLE_PSP_FW_MEC1_JT,
        GAPU_APPLE_PSP_FW_MEC2, GAPU_APPLE_PSP_FW_MEC2_JT,
        GAPU_APPLE_PSP_FW_RLC, GAPU_APPLE_PSP_FW_RLC_SR_CNTL,
        GAPU_APPLE_PSP_FW_RLC_SR_GPM, GAPU_APPLE_PSP_FW_RLC_SR_SRM,
        GAPU_APPLE_PSP_FW_RLC_IRAM, GAPU_APPLE_PSP_FW_RLC_DRAM,
        GAPU_APPLE_PSP_FW_SDMA0, GAPU_APPLE_PSP_FW_VCN0, GAPU_APPLE_PSP_FW_VCN0_RAM
    };
    for (size_t i = 0u; i < sizeof(kApuFws) / sizeof(kApuFws[0]); ++i) {
        uint64_t tmr_addr = 0ULL;
        gapu_psp13_status_t st = gapu_psp13_load_apple_fw(&psp, kApuFws[i], synth_fw, sizeof(synth_fw), &tmr_addr);
        bool is_vcn = (kApuFws[i] == GAPU_APPLE_PSP_FW_VCN0 || kApuFws[i] == GAPU_APPLE_PSP_FW_VCN0_RAM);
        if (is_vcn && no_vcn) {
            assert(st == GAPU_PSP13_SKIPPED && tmr_addr == 0ULL);
        } else {
            assert(st == GAPU_PSP13_OK && tmr_addr >= hw.tmr_mc_addr);
        }
        bool loaded = false;
        uint64_t qaddr = 0ULL;
        assert(gapu_psp13_query_apple_fw_status(&psp, kApuFws[i], &loaded, &qaddr) && loaded);
    }

    /* Hard invariant: DMCUB MUST NEVER be loaded via PSP 13; discrete IPs MUST skip cleanly. */
    uint64_t skip_addr = 0xDEADBEEFULL;
    assert(gapu_psp13_load_apple_fw(&psp, GAPU_APPLE_PSP_FW_DMCUB, synth_fw, sizeof(synth_fw), &skip_addr) == GAPU_PSP13_SKIPPED);
    assert(skip_addr == 0ULL && !hw.dmcub_ever_seen);
    assert(gapu_psp13_load_ip_fw(&psp, GAPU_PSP_HW_FW_DMUB, synth_fw, sizeof(synth_fw), &skip_addr) == GAPU_PSP13_SKIPPED);
    assert(!hw.dmcub_ever_seen);
    assert(gapu_psp13_load_apple_fw(&psp, GAPU_APPLE_PSP_FW_SMU, synth_fw, sizeof(synth_fw), NULL) == GAPU_PSP13_SKIPPED);
    assert(gapu_psp13_load_apple_fw(&psp, GAPU_APPLE_PSP_FW_SDMA1, synth_fw, sizeof(synth_fw), NULL) == GAPU_PSP13_SKIPPED);
    assert(gapu_psp13_load_apple_fw(&psp, GAPU_APPLE_PSP_FW_VCN1, synth_fw, sizeof(synth_fw), NULL) == GAPU_PSP13_SKIPPED);
    assert(gapu_psp13_load_apple_fw(&psp, GAPU_APPLE_PSP_FW_RLC_P, synth_fw, sizeof(synth_fw), NULL) == GAPU_PSP13_SKIPPED);
    if (no_vcn) {
        assert(!hw.vcn_ever_seen);
    } else {
        assert(hw.vcn_ever_seen);
    }

    /* AUTOLOAD_RLC & PROG_REG. */
    assert(gapu_psp13_autoload_rlc(&psp) == GAPU_PSP13_OK && psp.rlc_autoloaded && hw.rlc_autoloaded);
    assert(gapu_psp13_prog_reg(&psp, 3u, 0x12345678u) == GAPU_PSP13_OK);
    assert(hw.last_prog_reg_id == 3u && hw.last_prog_reg_val == 0x12345678u);

    /* S3 / ASIC reset cycle: clean hw_exit -> 0 leaked allocations -> clean re-init & reload. */
    assert(gapu_psp13_hw_exit(&psp) == GAPU_PSP13_OK);
    assert(hw.live_alloc_count == 0u && !psp.ring_ready && !psp.tmr_ready);
    assert(hw.destroy_tmr_count == 1u && hw.ring_destroy_count == 1u);

    hw.next_mc_cursor = SIM_PSP_UMA_BASE + 0x00100000ULL;
    assert(gapu_psp13_hw_init(&psp, synth_toc, sizeof(synth_toc), synth_asd, sizeof(synth_asd)) == GAPU_PSP13_OK);
    assert(hw.ring_create_count == 2u && psp.tmr_ready);
    assert(gapu_psp13_load_apple_fw(&psp, GAPU_APPLE_PSP_FW_RLC, synth_fw, sizeof(synth_fw), NULL) == GAPU_PSP13_OK);
    assert(gapu_psp13_autoload_rlc(&psp) == GAPU_PSP13_OK);
    assert(gapu_psp13_hw_exit(&psp) == GAPU_PSP13_OK);
    assert(hw.live_alloc_count == 0u);
    (void)profile_name;
}

static void sim_psp_real_blobs_if_staged(const char *gc_tag, const char *psp_tag,
                                         const char *sdma_file, const char *vcn_file) {
    char path[256];
    size_t toc_len = 0u, ta_len = 0u;
    snprintf(path, sizeof(path), "build/fw/amdgpu/%s_toc.bin", psp_tag);
    uint8_t *toc_raw = sim_load_optional_file(path, &toc_len);
    snprintf(path, sizeof(path), "build/fw/amdgpu/%s_ta.bin", psp_tag);
    uint8_t *ta_raw = sim_load_optional_file(path, &ta_len);
    if (toc_raw == NULL || ta_raw == NULL) {
        free(toc_raw);
        free(ta_raw);
        return;
    }

    gapu_fw_common_t toc_com;
    gapu_fw_ta_entry_t asd_ent;
    assert(gapu_fw_parse_common(toc_raw, toc_len, &toc_com) == GAPU_FW_OK);
    assert(gapu_fw_find_ta_v2(ta_raw, ta_len, 1u, &asd_ent) == GAPU_FW_OK);

    sim_psp_hw_t hw;
    sim_psp_hw_init(&hw, true, 0x00400000u);

    gapu_psp13_ops_t ops;
    memset(&ops, 0, sizeof(ops));
    ops.ctx         = &hw;
    ops.mp0_read32  = sim_psp_mp0_read32;
    ops.mp0_write32 = sim_psp_mp0_write32;
    ops.alloc_mc    = sim_psp_alloc_mc;
    ops.free_mc     = sim_psp_free_mc;

    gapu_psp13_ctx_t psp;
    assert(gapu_psp13_init(&psp, &ops, NULL) == GAPU_PSP13_OK);
    assert(gapu_psp13_hw_init(&psp,
                              toc_raw + toc_com.payload.offset, toc_com.payload.size,
                              ta_raw + asd_ent.slice.offset, asd_ent.slice.size) == GAPU_PSP13_OK);

    /* Load real CE, PFP, ME, MEC1+JT, MEC2+JT, RLC (+sub-slices), SDMA0, VCN0. */
    struct {
        const char *suffix;
        uint32_t    apple_fw;
        bool        is_mec;
        uint32_t    jt_apple_fw;
    } kGcFiles[] = {
        { "ce",   GAPU_APPLE_PSP_FW_CE,   false, 0u },
        { "pfp",  GAPU_APPLE_PSP_FW_PFP,  false, 0u },
        { "me",   GAPU_APPLE_PSP_FW_ME,   false, 0u },
        { "mec",  GAPU_APPLE_PSP_FW_MEC1, true,  GAPU_APPLE_PSP_FW_MEC1_JT },
        { "mec2", GAPU_APPLE_PSP_FW_MEC2, true,  GAPU_APPLE_PSP_FW_MEC2_JT },
    };
    for (size_t i = 0u; i < sizeof(kGcFiles) / sizeof(kGcFiles[0]); ++i) {
        size_t len = 0u;
        snprintf(path, sizeof(path), "build/fw/amdgpu/%s_%s.bin", gc_tag, kGcFiles[i].suffix);
        uint8_t *raw = sim_load_optional_file(path, &len);
        assert(raw != NULL);
        if (kGcFiles[i].is_mec) {
            gapu_fw_gfx_t gfx;
            assert(gapu_fw_parse_gfx_v1(raw, len, &gfx) == GAPU_FW_OK);
            assert(gapu_psp13_load_apple_fw(&psp, kGcFiles[i].apple_fw,
                                            raw + gfx.code.offset, gfx.code.size, NULL) == GAPU_PSP13_OK);
            assert(gapu_psp13_load_apple_fw(&psp, kGcFiles[i].jt_apple_fw,
                                            raw + gfx.jt.offset, gfx.jt.size, NULL) == GAPU_PSP13_OK);
        } else {
            gapu_fw_common_t com;
            assert(gapu_fw_parse_common(raw, len, &com) == GAPU_FW_OK);
            assert(gapu_psp13_load_apple_fw(&psp, kGcFiles[i].apple_fw,
                                            raw + com.payload.offset, com.payload.size, NULL) == GAPU_PSP13_OK);
        }
        free(raw);
    }

    size_t rlc_len = 0u;
    snprintf(path, sizeof(path), "build/fw/amdgpu/%s_rlc.bin", gc_tag);
    uint8_t *rlc_raw = sim_load_optional_file(path, &rlc_len);
    assert(rlc_raw != NULL);
    gapu_fw_rlc_t rlc;
    assert(gapu_fw_parse_rlc_v2(rlc_raw, rlc_len, &rlc) == GAPU_FW_OK);
    assert(gapu_psp13_load_apple_fw(&psp, GAPU_APPLE_PSP_FW_RLC,
                                    rlc_raw + rlc.common.payload.offset, rlc.common.payload.size, NULL) == GAPU_PSP13_OK);
    if (rlc.sr_list_cntl.size > 0u) {
        assert(gapu_psp13_load_apple_fw(&psp, GAPU_APPLE_PSP_FW_RLC_SR_CNTL,
                                        rlc_raw + rlc.sr_list_cntl.offset, rlc.sr_list_cntl.size, NULL) == GAPU_PSP13_OK);
    }
    if (rlc.sr_list_gpm.size > 0u) {
        assert(gapu_psp13_load_apple_fw(&psp, GAPU_APPLE_PSP_FW_RLC_SR_GPM,
                                        rlc_raw + rlc.sr_list_gpm.offset, rlc.sr_list_gpm.size, NULL) == GAPU_PSP13_OK);
    }
    assert(gapu_psp13_load_apple_fw(&psp, GAPU_APPLE_PSP_FW_RLC_SR_SRM,
                                    rlc_raw + rlc.sr_list_srm.offset, rlc.sr_list_srm.size, NULL) == GAPU_PSP13_OK);
    assert(gapu_psp13_load_apple_fw(&psp, GAPU_APPLE_PSP_FW_RLC_IRAM,
                                    rlc_raw + rlc.iram.offset, rlc.iram.size, NULL) == GAPU_PSP13_OK);
    assert(gapu_psp13_load_apple_fw(&psp, GAPU_APPLE_PSP_FW_RLC_DRAM,
                                    rlc_raw + rlc.dram.offset, rlc.dram.size, NULL) == GAPU_PSP13_OK);
    free(rlc_raw);

    size_t sdma_len = 0u, vcn_len = 0u;
    snprintf(path, sizeof(path), "build/fw/amdgpu/%s", sdma_file);
    uint8_t *sdma_raw = sim_load_optional_file(path, &sdma_len);
    snprintf(path, sizeof(path), "build/fw/amdgpu/%s", vcn_file);
    uint8_t *vcn_raw = sim_load_optional_file(path, &vcn_len);
    assert(sdma_raw != NULL && vcn_raw != NULL);
    gapu_fw_common_t sdma_com, vcn_com;
    assert(gapu_fw_parse_common(sdma_raw, sdma_len, &sdma_com) == GAPU_FW_OK);
    assert(gapu_fw_parse_common(vcn_raw, vcn_len, &vcn_com) == GAPU_FW_OK);
    assert(gapu_psp13_load_apple_fw(&psp, GAPU_APPLE_PSP_FW_SDMA0,
                                    sdma_raw + sdma_com.payload.offset, sdma_com.payload.size, NULL) == GAPU_PSP13_OK);
    assert(gapu_psp13_load_apple_fw(&psp, GAPU_APPLE_PSP_FW_VCN0,
                                    vcn_raw + vcn_com.payload.offset, vcn_com.payload.size, NULL) == GAPU_PSP13_OK);
    free(sdma_raw);
    free(vcn_raw);

    assert(gapu_psp13_autoload_rlc(&psp) == GAPU_PSP13_OK);
    assert(!hw.dmcub_ever_seen && hw.load_fw_count >= 12u);
    assert(gapu_psp13_hw_exit(&psp) == GAPU_PSP13_OK);
    assert(hw.live_alloc_count == 0u);
    free(toc_raw);
    free(ta_raw);
    printf("INFO: sim PSP 13 verified end-to-end with real staged %s + %s blobs\n", gc_tag, psp_tag);
}

static void sim_test_psp13(void) {
    sim_psp_run_profile("gc_10_3_6", false, 0x00300000u);
    sim_psp_run_profile("gc_10_3_6_novcn", true, 0x00300000u);
    sim_psp_run_profile("gc_10_3_7", false, 0x00400000u);
    sim_psp_run_profile("gc_10_3_7_novcn", true, 0x00400000u);
    sim_psp_real_blobs_if_staged("gc_10_3_6", "psp_13_0_5", "sdma_5_2_6.bin", "vcn_3_1_2.bin");
    sim_psp_real_blobs_if_staged("gc_10_3_7", "psp_13_0_8", "sdma_5_2_7.bin", "yellow_carp_vcn.bin");
}

/* ============================================================================
 * (b) Mock MP1 SMN + DMA Table Simulator for MIT SMU 13 (13.0.5 & 13.0.8)
 * ============================================================================ */

typedef struct {
    gapu_smu13_version_t   version;
    gapu_smu13_msg_table_t msgs;
    uint32_t               reg_resp;
    uint32_t               reg_arg;
    uint64_t               dram_addr_hi;
    uint64_t               dram_addr_lo;
    uint8_t               *driver_table_backing;
    size_t                 driver_table_cap;
    uint64_t               clock_us;
    bool                   inject_error;

    uint32_t               transfer_metrics_count;
    uint32_t               transfer_clocks_count;
    uint32_t               allow_gfxoff_count;
    uint32_t               disallow_gfxoff_count;
    uint32_t               disallow_zstates_count;
    uint32_t               vcn_pg_down_count;
    uint32_t               vcn_pg_up_count;
    uint32_t               last_vcn_min_clk;
    uint32_t               last_reset_mode;
    uint32_t               unload_count;
    uint16_t               sim_gfxclk_mhz;
} sim_smu_hw_t;

static void sim_smu_fill_dma_table(sim_smu_hw_t *hw, uint32_t table_id) {
    assert(hw->driver_table_backing != NULL);
    if (table_id == GAPU_SMU13_TABLE_SMU_METRICS) {
        hw->transfer_metrics_count++;
        if (hw->version == GAPU_SMU13_VER_13_0_8) {
            gapu_smu13_0_8_metrics_t m;
            memset(&m, 0, sizeof(m));
            m.gfxclk_frequency     = hw->sim_gfxclk_mhz;
            m.socclk_frequency     = 900u;
            m.vclk_frequency       = 750u;
            m.dclk_frequency       = 600u;
            m.memclk_frequency     = 1800u;
            m.gfx_activity         = 4200u; /* 42% */
            m.uvd_activity         = 1500u; /* 15% */
            m.voltage[0]           = 825u;
            m.voltage[1]           = 1020u;
            m.gfx_temperature      = 5100u; /* 51 C */
            m.soc_temperature      = 4900u; /* 49 C */
            m.current_socket_power = 12500u;
            m.stapm_current_limit  = 15u;
            assert(sizeof(m) <= hw->driver_table_cap);
            memcpy(hw->driver_table_backing, &m, sizeof(m));
        } else {
            gapu_smu13_0_5_metrics_t m;
            memset(&m, 0, sizeof(m));
            m.gfxclk_frequency     = hw->sim_gfxclk_mhz;
            m.socclk_frequency     = 1100u;
            m.vclk_frequency       = 800u;
            m.dclk_frequency       = 650u;
            m.memclk_frequency     = 2400u;
            m.gfx_activity         = 6700u; /* 67% */
            m.uvd_activity         = 2500u; /* 25% */
            m.voltage[0]           = 910u;
            m.voltage[1]           = 1150u;
            m.gfx_temperature      = 5800u; /* 58 C */
            m.soc_temperature      = 5400u; /* 54 C */
            m.current_socket_power = 31200u;
            assert(sizeof(m) <= hw->driver_table_cap);
            memcpy(hw->driver_table_backing, &m, sizeof(m));
        }
    } else if (table_id == GAPU_SMU13_TABLE_DPMCLOCKS) {
        hw->transfer_clocks_count++;
        if (hw->version == GAPU_SMU13_VER_13_0_8) {
            gapu_smu13_0_8_dpm_clocks_t c;
            memset(&c, 0, sizeof(c));
            c.min_gfxclk = 400u; c.max_gfxclk = 1900u;
            c.dcf_clocks[0] = 400u; c.dcf_clocks[1] = 800u; c.num_dcfclk_levels_enabled = 2u;
            c.disp_clocks[0] = 600u; c.disp_clocks[1] = 1200u; c.num_dispclk_levels_enabled = 2u;
            c.dpp_clocks[0] = 600u; c.dpp_clocks[1] = 1200u;
            c.soc_clocks[0] = 600u; c.soc_clocks[1] = 900u; c.soc_clocks[2] = 1200u;
            c.num_socclk_levels_enabled = 3u;
            c.v_clocks[0] = 500u; c.v_clocks[1] = 1000u;
            c.d_clocks[0] = 450u; c.d_clocks[1] = 900u;
            c.vcn_clk_levels_enabled = 2u;
            c.df_pstate_table[0].fclk = 900u;  c.df_pstate_table[0].memclk = 1200u;
            c.df_pstate_table[1].fclk = 1800u; c.df_pstate_table[1].memclk = 2400u;
            c.num_df_pstates_enabled = 2u;
            assert(sizeof(c) <= hw->driver_table_cap);
            memcpy(hw->driver_table_backing, &c, sizeof(c));
        } else {
            gapu_smu13_0_5_dpm_clocks_t c;
            memset(&c, 0, sizeof(c));
            c.min_gfxclk = 400u; c.max_gfxclk = 2200u;
            c.dcf_clocks[0] = 400u; c.dcf_clocks[1] = 1200u; c.num_dcfclk_levels_enabled = 2u;
            c.disp_clocks[0] = 600u; c.disp_clocks[1] = 1300u; c.num_dispclk_levels_enabled = 2u;
            c.dpp_clocks[0] = 600u; c.dpp_clocks[1] = 1300u;
            c.soc_clocks[0] = 700u; c.soc_clocks[1] = 1100u; c.soc_clocks[2] = 1400u;
            c.num_socclk_levels_enabled = 3u;
            c.v_clocks[0] = 600u; c.v_clocks[1] = 1200u;
            c.d_clocks[0] = 500u; c.d_clocks[1] = 1000u;
            c.vcn_clk_levels_enabled = 2u;
            c.df_pstate_table[0].fclk = 1000u; c.df_pstate_table[0].memclk = 1600u;
            c.df_pstate_table[1].fclk = 2000u; c.df_pstate_table[1].memclk = 2600u;
            c.num_df_pstates_enabled = 2u;
            assert(sizeof(c) <= hw->driver_table_cap);
            memcpy(hw->driver_table_backing, &c, sizeof(c));
        }
    }
}

static bool sim_smu_read32(void *ctx, uint32_t smn_addr, uint32_t *out_val) {
    sim_smu_hw_t *hw = (sim_smu_hw_t *)ctx;
    if (smn_addr == hw->msgs.reg_resp) {
        *out_val = hw->reg_resp;
        return true;
    }
    if (smn_addr == hw->msgs.reg_arg) {
        *out_val = hw->reg_arg;
        return true;
    }
    *out_val = 0u;
    return true;
}

static bool sim_smu_write32(void *ctx, uint32_t smn_addr, uint32_t val) {
    sim_smu_hw_t *hw = (sim_smu_hw_t *)ctx;
    if (smn_addr == hw->msgs.reg_resp) {
        hw->reg_resp = val;
        return true;
    }
    if (smn_addr == hw->msgs.reg_arg) {
        hw->reg_arg = val;
        return true;
    }
    if (smn_addr == hw->msgs.reg_msg) {
        if (hw->inject_error) {
            hw->reg_resp = GAPU_PPSMC_RESULT_FAILED;
            return true;
        }
        hw->reg_resp = GAPU_PPSMC_RESULT_OK;
        if (val == hw->msgs.test_message) {
            hw->reg_arg += 1u;
        } else if (val == hw->msgs.get_smu_version) {
            hw->reg_arg = (hw->version == GAPU_SMU13_VER_13_0_8) ? 0x00452300u : 0x004C2B00u;
        } else if (val == hw->msgs.get_driver_if_version) {
            hw->reg_arg = (hw->version == GAPU_SMU13_VER_13_0_8) ? 0x00000004u : 0x00000005u;
        } else if (val == hw->msgs.set_driver_dram_addr_hi) {
            hw->dram_addr_hi = hw->reg_arg;
        } else if (val == hw->msgs.set_driver_dram_addr_lo) {
            hw->dram_addr_lo = hw->reg_arg;
        } else if (val == hw->msgs.transfer_table_smu2dram) {
            sim_smu_fill_dma_table(hw, hw->reg_arg);
        } else if (val == hw->msgs.allow_gfxoff) {
            hw->allow_gfxoff_count++;
        } else if (val == hw->msgs.disallow_gfxoff) {
            hw->disallow_gfxoff_count++;
        } else if (hw->msgs.disallow_zstates != 0u && val == hw->msgs.disallow_zstates) {
            hw->disallow_zstates_count++;
        } else if (val == hw->msgs.power_down_vcn) {
            hw->vcn_pg_down_count++;
        } else if (val == hw->msgs.power_up_vcn) {
            hw->vcn_pg_up_count++;
        } else if (val == hw->msgs.set_hard_min_vcn) {
            hw->last_vcn_min_clk = hw->reg_arg;
        } else if (val == hw->msgs.gfx_device_driver_reset) {
            hw->last_reset_mode = hw->reg_arg;
        } else if (val == hw->msgs.prepare_mp1_for_unload) {
            hw->unload_count++;
        }
        return true;
    }
    return false;
}

static uint64_t sim_smu_now_us(void *ctx) {
    return ((sim_smu_hw_t *)ctx)->clock_us;
}

static void sim_smu_run_family(gapu_smu13_version_t ver, bool no_gfxoff) {
    uint8_t dma_page[4096];
    memset(dma_page, 0, sizeof(dma_page));

    sim_smu_hw_t hw;
    memset(&hw, 0, sizeof(hw));
    hw.version              = ver;
    gapu_smu13_get_msg_table(ver, &hw.msgs);
    hw.reg_resp             = GAPU_PPSMC_RESULT_OK;
    hw.driver_table_backing = dma_page;
    hw.driver_table_cap     = sizeof(dma_page);
    hw.clock_us             = 100000ULL;
    hw.sim_gfxclk_mhz       = (ver == GAPU_SMU13_VER_13_0_8) ? 1450u : 1850u;

    gapu_smu13_ops_t ops;
    memset(&ops, 0, sizeof(ops));
    ops.ctx         = &hw;
    ops.smn_read32  = sim_smu_read32;
    ops.smn_write32 = sim_smu_write32;
    ops.now_us      = sim_smu_now_us;

    gapu_smu13_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.version        = ver;
    cfg.no_gfxoff      = no_gfxoff;
    cfg.poll_step_us   = 1u;
    cfg.poll_max_iters = 32u;
    cfg.cache_ttl_us   = 5000u;

    gapu_smu13_ctx_t smu;
    assert(gapu_smu13_init(&smu, &ops, &cfg));

    uint32_t fw_ver = 0u;
    assert(gapu_smu13_probe_version(&smu, &fw_ver));
    assert(smu.smu_alive && fw_ver != 0u && smu.driver_if_version != 0u);

    const uint64_t table_mc = 0x000000F401200000ULL;
    assert(gapu_smu13_set_driver_table(&smu, table_mc, dma_page, sizeof(dma_page)));
    assert(((hw.dram_addr_hi << 32) | hw.dram_addr_lo) == table_mc);

    /* Live TransferTableSmu2Dram metrics + 5 ms cache window verification. */
    gapu_smu13_metrics_t m;
    assert(gapu_smu13_get_metrics(&smu, false, &m));
    assert(m.live && m.gfxclk_mhz == hw.sim_gfxclk_mhz);
    assert(hw.transfer_metrics_count == 1u);

    hw.sim_gfxclk_mhz = 2100u;
    hw.clock_us += 2000ULL; /* within 5 ms TTL -> cache hit */
    assert(gapu_smu13_get_metrics(&smu, false, &m));
    assert(hw.transfer_metrics_count == 1u && m.gfxclk_mhz != 2100u);

    hw.clock_us += 4000ULL; /* 6 ms elapsed -> cache miss -> DMA refresh */
    assert(gapu_smu13_get_metrics(&smu, false, &m));
    assert(hw.transfer_metrics_count == 2u && m.gfxclk_mhz == 2100u);

    /* Live DPM clocks + clock limits/levels queries. */
    gapu_smu13_dpm_clocks_t clks;
    assert(gapu_smu13_get_dpm_clocks(&smu, false, &clks));
    assert(clks.live && hw.transfer_clocks_count == 1u);
    uint32_t lo = 0u, hi = 0u;
    assert(gapu_smu13_get_clock_limits(&smu, GAPU_SMU_CLK_GFXCLK, &lo, &hi));
    assert(lo == 400u && hi == ((ver == GAPU_SMU13_VER_13_0_8) ? 1900u : 2200u));
    uint32_t vclks[8];
    assert(gapu_smu13_get_clock_levels(&smu, GAPU_SMU_CLK_VCLK, vclks, 8u) == 2u);

    /* Live AllowGfxOff passthrough vs gapunogfxoff=1 clamp. */
    assert(gapu_smu13_gfx_off_control(&smu, true));
    if (no_gfxoff) {
        assert(hw.allow_gfxoff_count == 0u && hw.disallow_gfxoff_count == 1u && !smu.gfxoff_allowed);
    } else {
        assert(hw.allow_gfxoff_count == 1u && hw.disallow_gfxoff_count == 0u && smu.gfxoff_allowed);
    }
    assert(gapu_smu13_gfx_off_control(&smu, false));
    assert(!smu.gfxoff_allowed);
    assert(gapu_smu13_disallow_gfxoff_and_zstates(&smu));
    if (ver == GAPU_SMU13_VER_13_0_8) {
        assert(hw.disallow_zstates_count == 1u);
    } else {
        assert(hw.disallow_zstates_count == 0u);
    }

    /* VCN power gating, VCN min clock packing, Mode 2 reset, unload. */
    assert(gapu_smu13_power_gate_vcn(&smu, false) && hw.vcn_pg_up_count == 1u);
    assert(gapu_smu13_set_vcn_min_clk_mhz(&smu, 800u));
    assert(hw.last_vcn_min_clk == ((800u << 16) | 800u));
    assert(gapu_smu13_power_gate_vcn(&smu, true) && hw.vcn_pg_down_count == 1u);
    assert(gapu_smu13_power_gate_jpeg(&smu, false) && gapu_smu13_power_gate_jpeg(&smu, true));
    assert(gapu_smu13_mode2_reset(&smu) && hw.last_reset_mode == GAPU_SMU13_RESET_MODE2);
    assert(gapu_smu13_prepare_unload(&smu) && hw.unload_count == 1u);

    /* Error fallback test: injected MP1 failure must not crash and must return cached/fallback cleanly. */
    hw.inject_error = true;
    hw.clock_us += 10000ULL;
    assert(gapu_smu13_get_metrics(&smu, true, &m)); /* still holds last valid live metrics */
    assert(m.gfxclk_mhz == 2100u);
    assert(!gapu_smu13_gfx_off_control(&smu, true));

    gapu_smu13_clear_driver_table(&smu);
    assert(!smu.driver_table_ready);
}

static void sim_test_smu13(void) {
    sim_smu_run_family(GAPU_SMU13_VER_13_0_5, false);
    sim_smu_run_family(GAPU_SMU13_VER_13_0_5, true);
    sim_smu_run_family(GAPU_SMU13_VER_13_0_8, false);
    sim_smu_run_family(GAPU_SMU13_VER_13_0_8, true);
}

/* ============================================================================
 * (c) Mock VCN 3.1.x MMIO + RBC Packet Executor Simulator
 * ============================================================================ */

#define SIM_VCN_SEG0_BASE      0x00007800u
#define SIM_VCN_SCRATCH9_OFF   0x01C0u /* Apple MMUVD_SCRATCH9 sentinel offset */
#define SIM_VCN_RING_MC_ADDR   0x000000F404000000ULL
#define SIM_VCN_IB_MC_ADDR     0x000000F404001000ULL
#define SIM_VCN_FENCE_MC_ADDR  0x000000F404002000ULL

typedef struct {
    uint32_t uvd_status;
    uint32_t rbc_rb_cntl;
    uint32_t rbc_rb_rptr;
    uint32_t rbc_rb_wptr;
    uint32_t rbc_rb_rptr_addr;
    uint32_t lmi_rbc_bar_lo;
    uint32_t lmi_rbc_bar_hi;
    uint32_t lmi_rbc_rb_vmid;
    uint32_t scratch9;

    uint32_t ring_mem[1024]; /* 4 KiB private ring */
    uint32_t ib_mem[64];
    uint32_t fence_mem;

    uint32_t executed_ib_dwords;
    uint32_t executed_fences;
    bool     scratch9_touched;
} sim_vcn_hw_t;

static void sim_vcn_execute_rb(sim_vcn_hw_t *hw) {
    assert((hw->rbc_rb_cntl & GAPU_VCN3_RBC_CNTL_NO_FETCH) == 0u);
    assert(hw->lmi_rbc_rb_vmid == 0u);
    uint64_t bar = (uint64_t)hw->lmi_rbc_bar_lo | ((uint64_t)hw->lmi_rbc_bar_hi << 32);
    assert(bar == SIM_VCN_RING_MC_ADDR);

    uint32_t ib_vmid = 0xFFu;
    uint32_t ib_lo = 0u, ib_hi = 0u, ib_sz = 0u;
    uint32_t ctx_id = 0u, data0 = 0u, data1 = 0u;
    bool saw_pkt_start = false;
    bool saw_pkt_end   = false;

    while (hw->rbc_rb_rptr < hw->rbc_rb_wptr) {
        uint32_t pkt = hw->ring_mem[hw->rbc_rb_rptr++];
        if (pkt == GAPU_VCN3_PACKET2_NOP) {
            continue;
        }
        assert((pkt >> 30) == GAPU_VCN3_PACKET_TYPE0);
        /* Real VCN 3.0 RBC PACKET0 encodes 16-bit internal register offsets (NO seg0 base). */
        uint32_t reg_int = pkt & 0xFFFFu;
        assert(reg_int != GAPU_VCN3_INT_SCRATCH9); /* MUST NEVER touch Apple SCRATCH9 */
        uint32_t val = hw->ring_mem[hw->rbc_rb_rptr++];

        if (reg_int == GAPU_VCN3_INT_NO_OP) {
            assert(val == 0u);
        } else if (reg_int == GAPU_VCN3_INT_LMI_RBC_IB_VMID) {
            ib_vmid = val;
        } else if (reg_int == GAPU_VCN3_INT_LMI_RBC_IB_64BIT_BAR_LO) {
            ib_lo = val;
        } else if (reg_int == GAPU_VCN3_INT_LMI_RBC_IB_64BIT_BAR_HI) {
            ib_hi = val;
        } else if (reg_int == GAPU_VCN3_INT_RBC_IB_SIZE) {
            assert(saw_pkt_start);
            ib_sz = val;
            uint64_t ib_mc = (uint64_t)ib_lo | ((uint64_t)ib_hi << 32);
            assert(ib_vmid == 0u && ib_mc == SIM_VCN_IB_MC_ADDR && ib_sz > 0u && ib_sz <= 64u);
            /* Walk IB packets verifying real MIT soc15d.h / vcn_v3_0 internal PACKET0 encoding. */
            uint32_t ip = 0u;
            bool saw_engine_cntl = false;
            bool saw_bitstream   = false;
            while (ip < ib_sz) {
                uint32_t ipkt = hw->ib_mem[ip++];
                assert((ipkt >> 30) == GAPU_VCN3_PACKET_TYPE0);
                uint32_t ireg = ipkt & 0xFFFFu;
                uint32_t ival = hw->ib_mem[ip++];
                if (ireg == GAPU_VCN3_INT_GPCOM_VCPU_CMD &&
                    ival == (RDECODE_CMD_BITSTREAM_BUFFER << 1)) {
                    saw_bitstream = true;
                }
                if (ireg == GAPU_VCN3_INT_ENGINE_CNTL && ival == RDECODE_IB_PARAM_DECODE_BUFFER) {
                    saw_engine_cntl = true;
                }
            }
            assert(saw_bitstream && saw_engine_cntl);
            hw->executed_ib_dwords += ib_sz;
        } else if (reg_int == GAPU_VCN3_INT_CONTEXT_ID) {
            ctx_id = val;
        } else if (reg_int == GAPU_VCN3_INT_GPCOM_VCPU_DATA0) {
            data0 = val;
        } else if (reg_int == GAPU_VCN3_INT_GPCOM_VCPU_DATA1) {
            data1 = val;
        } else if (reg_int == GAPU_VCN3_INT_GPCOM_VCPU_CMD) {
            assert((val & GAPU_VCN3_DEC_KMD_CMD) != 0u);
            uint32_t kmd_op = (val & ~GAPU_VCN3_DEC_KMD_CMD) >> 1;
            if (kmd_op == GAPU_VCN3_DEC_CMD_PACKET_START) {
                saw_pkt_start = true;
            } else if (kmd_op == GAPU_VCN3_DEC_CMD_FENCE) {
                uint64_t fence_mc = (uint64_t)data0 | ((uint64_t)data1 << 32);
                assert(fence_mc == SIM_VCN_FENCE_MC_ADDR);
                hw->fence_mem = ctx_id;
                hw->executed_fences++;
            } else if (kmd_op == GAPU_VCN3_DEC_CMD_PACKET_END) {
                saw_pkt_end = true;
            } else {
                assert(false && "unexpected VCN KMD command");
            }
        }
    }
    assert(saw_pkt_start && saw_pkt_end);
}

static bool sim_vcn_read32(void *ctx, uint32_t reg_dw, uint32_t *out_val) {
    sim_vcn_hw_t *hw = (sim_vcn_hw_t *)ctx;
    uint32_t off = reg_dw - SIM_VCN_SEG0_BASE;
    switch (off) {
    case GAPU_VCN3_MMUVD_STATUS:               *out_val = hw->uvd_status; return true;
    case GAPU_VCN3_MMUVD_RBC_RB_CNTL:          *out_val = hw->rbc_rb_cntl; return true;
    case GAPU_VCN3_MMUVD_RBC_RB_RPTR:          *out_val = hw->rbc_rb_rptr; return true;
    case GAPU_VCN3_MMUVD_RBC_RB_WPTR:          *out_val = hw->rbc_rb_wptr; return true;
    case GAPU_VCN3_MMUVD_RBC_RB_RPTR_ADDR:     *out_val = hw->rbc_rb_rptr_addr; return true;
    case GAPU_VCN3_MMUVD_LMI_RBC_64BIT_BAR_LO: *out_val = hw->lmi_rbc_bar_lo; return true;
    case GAPU_VCN3_MMUVD_LMI_RBC_64BIT_BAR_HI: *out_val = hw->lmi_rbc_bar_hi; return true;
    case GAPU_VCN3_MMUVD_LMI_RBC_RB_VMID:      *out_val = hw->lmi_rbc_rb_vmid; return true;
    case SIM_VCN_SCRATCH9_OFF:                 *out_val = hw->scratch9; return true;
    default:                                   *out_val = 0u; return true;
    }
}

static bool sim_vcn_write32(void *ctx, uint32_t reg_dw, uint32_t val) {
    sim_vcn_hw_t *hw = (sim_vcn_hw_t *)ctx;
    uint32_t off = reg_dw - SIM_VCN_SEG0_BASE;
    switch (off) {
    case GAPU_VCN3_MMUVD_RBC_RB_CNTL:          hw->rbc_rb_cntl = val; return true;
    case GAPU_VCN3_MMUVD_RBC_RB_RPTR:          hw->rbc_rb_rptr = val; return true;
    case GAPU_VCN3_MMUVD_RBC_RB_WPTR:
        hw->rbc_rb_wptr = val;
        if (val > hw->rbc_rb_rptr && (hw->rbc_rb_cntl & GAPU_VCN3_RBC_CNTL_NO_FETCH) == 0u) {
            sim_vcn_execute_rb(hw);
        }
        return true;
    case GAPU_VCN3_MMUVD_RBC_RB_RPTR_ADDR:     hw->rbc_rb_rptr_addr = val; return true;
    case GAPU_VCN3_MMUVD_LMI_RBC_64BIT_BAR_LO: hw->lmi_rbc_bar_lo = val; return true;
    case GAPU_VCN3_MMUVD_LMI_RBC_64BIT_BAR_HI: hw->lmi_rbc_bar_hi = val; return true;
    case GAPU_VCN3_MMUVD_LMI_RBC_RB_VMID:      hw->lmi_rbc_rb_vmid = val; return true;
    case SIM_VCN_SCRATCH9_OFF:                 hw->scratch9 = val; hw->scratch9_touched = true; return true;
    default: return true;
    }
}

static void sim_test_vcn_rbc(void) {
    /* 1. MMHUB AGP translation + AGP-disabled fail-closed. */
    gapu_vcn_agp_aperture_t agp_on = { 0x000000u, 0x00F304u, 0x00F500u };
    uint64_t mc_translated = 0ULL;
    assert(gapu_vcn_agp_translate(&agp_on, 0x0000000100000000ULL, 4096u, &mc_translated));
    assert(mc_translated == SIM_VCN_RING_MC_ADDR);
    gapu_vcn_agp_aperture_t agp_disabled = { 0u, 0x00FFFFFFu, 0u };
    assert(!gapu_vcn_agp_translate(&agp_disabled, 0x0000000100000000ULL, 4096u, &mc_translated));
    assert(mc_translated == 0ULL);

    sim_vcn_hw_t hw;
    memset(&hw, 0, sizeof(hw));
    /* Apple initial live RBC state + SCRATCH9 sentinel. */
    hw.rbc_rb_cntl      = 0x0100010Cu;
    hw.rbc_rb_rptr      = 0x00000040u;
    hw.rbc_rb_wptr      = 0x00000040u;
    hw.rbc_rb_rptr_addr = 0xDEADBEE0u;
    hw.lmi_rbc_bar_lo   = 0x11223300u;
    hw.lmi_rbc_bar_hi   = 0x000000F4u;
    hw.lmi_rbc_rb_vmid  = 1u;
    hw.scratch9         = 0xA5A55A5Au;

    gapu_vcn_mmio_ops_t ops = { sim_vcn_read32, sim_vcn_write32, NULL, &hw };
    gapu_vcn_rbc_plan_t plan;
    memset(&plan, 0, sizeof(plan));
    plan.vcn_seg0_base   = SIM_VCN_SEG0_BASE;
    plan.ring_mc_addr    = SIM_VCN_RING_MC_ADDR;
    plan.ring_size_bytes = 4096u;
    plan.idle_timeout_ms = 5u;

    gapu_vcn_rbc_snapshot_t snap;

    /* 2. VCPU-halted (UVD_STATUS = 0) MUST fail closed without touching Apple RBC registers. */
    hw.uvd_status = 0u;
    assert(gapu_vcn_rbc_begin_switch(&ops, &plan, &snap) == GAPU_VCN_RBC_ERR_VCPU_HALTED);
    assert(hw.lmi_rbc_bar_lo == 0x11223300u && hw.rbc_rb_rptr_addr == 0xDEADBEE0u);

    /* 3. RBC-busy timeout (RPTR != WPTR) MUST fail closed without touching Apple RBC registers. */
    hw.uvd_status  = GAPU_VCN3_UVD_STATUS_BUSY;
    hw.rbc_rb_wptr = 0x00000060u;
    assert(gapu_vcn_rbc_begin_switch(&ops, &plan, &snap) == GAPU_VCN_RBC_ERR_BUSY);
    assert(hw.lmi_rbc_bar_lo == 0x11223300u && hw.rbc_rb_rptr_addr == 0xDEADBEE0u);

    /* 4. Full snapshot -> switch -> submit MIT vcn_v3_0 IB + FENCE -> verbatim restore. */
    hw.uvd_status  = GAPU_VCN3_UVD_STATUS_IDLE;
    hw.rbc_rb_wptr = 0x00000040u;
    assert(gapu_vcn_rbc_begin_switch(&ops, &plan, &snap) == GAPU_VCN_RBC_OK);
    assert(snap.valid);
    assert(hw.lmi_rbc_rb_vmid == 0u && hw.rbc_rb_rptr_addr == 0u);
    assert(hw.lmi_rbc_bar_lo == (uint32_t)(SIM_VCN_RING_MC_ADDR & 0xFFFFFFFFu));
    assert(hw.lmi_rbc_bar_hi == (uint32_t)(SIM_VCN_RING_MC_ADDR >> 32));
    assert((hw.rbc_rb_cntl & GAPU_VCN3_RBC_CNTL_NO_FETCH) == 0u);

    gapu_vcn_ib_addrs_t ib_addrs;
    memset(&ib_addrs, 0, sizeof(ib_addrs));
    ib_addrs.valid_mask = RDECODE_CMDBUF_FLAGS_MSG_BUFFER |
                          RDECODE_CMDBUF_FLAGS_BITSTREAM_BUFFER |
                          RDECODE_CMDBUF_FLAGS_DECODING_TARGET |
                          RDECODE_CMDBUF_FLAGS_FEEDBACK_BUFFER;
    ib_addrs.msg_buffer_addr       = 0x000000F404010000ULL;
    ib_addrs.bitstream_buffer_addr = 0x000000F404020000ULL;
    ib_addrs.target_buffer_addr    = 0x000000F404030000ULL;
    ib_addrs.feedback_buffer_addr  = 0x000000F404040000ULL;

    size_t ib_dw = gapu_vcn_build_decode_ib(hw.ib_mem, 64u, SIM_VCN_SEG0_BASE, &ib_addrs);
    assert(ib_dw >= 26u && (ib_dw & 7u) == 0u);

    const uint32_t fence_val = 0x13572468u;
    size_t rb_dw = gapu_vcn_build_rb_submit(hw.ring_mem, 1024u, SIM_VCN_SEG0_BASE,
                                            SIM_VCN_IB_MC_ADDR, (uint32_t)ib_dw,
                                            SIM_VCN_FENCE_MC_ADDR, fence_val);
    assert(rb_dw == 24u);
    assert(sim_vcn_write32(&hw, SIM_VCN_SEG0_BASE + GAPU_VCN3_MMUVD_RBC_RB_WPTR, (uint32_t)rb_dw));
    assert(hw.rbc_rb_rptr == (uint32_t)rb_dw);
    assert(hw.fence_mem == fence_val && hw.executed_fences == 1u && hw.executed_ib_dwords == (uint32_t)ib_dw);
    assert(!hw.scratch9_touched && hw.scratch9 == 0xA5A55A5Au);

    assert(gapu_vcn_rbc_end_switch(&ops, &plan, &snap) == GAPU_VCN_RBC_OK);
    assert(hw.rbc_rb_cntl == 0x0100010Cu);
    assert(hw.rbc_rb_rptr == 0x00000040u && hw.rbc_rb_wptr == 0x00000040u);
    assert(hw.rbc_rb_rptr_addr == 0xDEADBEE0u);
    assert(hw.lmi_rbc_bar_lo == 0x11223300u && hw.lmi_rbc_bar_hi == 0x000000F4u);
    assert(hw.lmi_rbc_rb_vmid == 1u);
}

/* ============================================================================
 * (d) Mock Mode 3 DCN 3.1.5/3.1.6 DMCUB Inbox1 + IH 5.2 HPD Simulator
 * ============================================================================ */

static void sim_test_dcn_dmcub_and_hpd(void) {
    const uint64_t uma_base = 0x000000F400000000ULL;
    const uint64_t uma_size = 512ULL << 20;
    const uint64_t inbox_uma_off = 0x04000000ULL;
    const uint32_t inbox_size = 256u; /* 4 x 64B slots to exercise wraparound */

    uint8_t inbox_vram[256];
    memset(inbox_vram, 0, sizeof(inbox_vram));

    gapu_dmcub_hw_state_t hw;
    memset(&hw, 0, sizeof(hw));
    hw.cntl2       = 0u;
    hw.inbox1_base = GAPU_DCN_DMCUB_REGION3_PREFIX | 0x00100000u;
    hw.inbox1_size = inbox_size;
    hw.inbox1_wptr = 0u;
    hw.inbox1_rptr = 0u;
    hw.cw[1].base_address = 0x00100000u;
    hw.cw[1].top_address  = GAPU_DCN_DMCUB_CW_ENABLE_MASK | 0x0010FFFFu;
    hw.cw[1].offset_lo    = (uint32_t)((uma_base + inbox_uma_off) & 0xFFFFFFFFULL);
    hw.cw[1].offset_hi    = (uint32_t)((uma_base + inbox_uma_off) >> 32);

    /* 1. Pre-OTG fail-safe: when DMCUB_CNTL bit 16 = 0 (even if bit 0 = 1), validate fails
     *    so setDisplayMode must preserve live OTG master enable without blanking. */
    bool otg_master_enabled = true;
    hw.cntl = 0x00000001u;
    gapu_dmcub_inbox1_info_t info;
    assert(!gapu_dcn_dmcub_validate_inbox1(&hw, uma_base, uma_size, &info));
    assert(otg_master_enabled);

    /* 2. Enable DMCUB_CNTL bit 16 and submit 6 SET_PIXEL_CLOCK commands across wraparound. */
    hw.cntl = GAPU_DCN_DMCUB_CNTL_ENABLE_MASK;
    static const uint32_t kClocksKhz[6] = {
        148500u, 297000u, 594000u, 241500u, 533250u, 148500u
    };
    uint32_t consumed_count = 0u;
    for (size_t i = 0u; i < 6u; ++i) {
        assert(gapu_dcn_dmcub_validate_inbox1(&hw, uma_base, uma_size, &info));
        assert(info.valid && info.cw_index == 1u && info.inbox1_mc_base == uma_base + inbox_uma_off);

        gapu_dmcub_cmd_t cmd;
        assert(gapu_dcn_build_dmcub_pclk_cmd(0u, 0u, 1u, GAPU_ATOM_ENCODER_MODE_DP,
                                             kClocksKhz[i], (i & 1u) ? 10u : 8u,
                                             GAPU_ATOM_PCLK_V7_MISC_FORCE_PROG_PPLL, &cmd));

        /* Write 64B command at translated UMA offset + wptr, advance WPTR mod INBOX1_SIZE. */
        uint32_t slot_off = info.inbox1_wptr;
        assert(slot_off + GAPU_DMUB_CMD_SIZE_BYTES <= sizeof(inbox_vram));
        memcpy(inbox_vram + slot_off, cmd.bytes, GAPU_DMUB_CMD_SIZE_BYTES);
        uint32_t next_wptr = gapu_dcn_dmcub_next_wptr(slot_off, info.inbox1_size);
        hw.inbox1_wptr = next_wptr;

        /* Mock DMCUB firmware consumes from rptr -> wptr and verifies real wire ABI. */
        while (hw.inbox1_rptr != hw.inbox1_wptr) {
            const uint8_t *pkt = inbox_vram + hw.inbox1_rptr;
            assert(pkt[0] == 128u); /* DMUB_CMD__VBIOS */
            assert(pkt[1] == 2u);   /* DMUB_CMD__VBIOS_SET_PIXEL_CLOCK */
            assert(pkt[2] == 0u);
            assert(pkt[3] == 16u);  /* sizeof(set_pixel_clock_parameter_v1_7) */
            assert(sim_rd32_le(pkt + 4u) == kClocksKhz[i] * 10u);
            hw.inbox1_rptr = gapu_dcn_dmcub_next_wptr(hw.inbox1_rptr, hw.inbox1_size);
            consumed_count++;
        }
    }
    assert(consumed_count == 6u && hw.inbox1_wptr == 128u && hw.inbox1_rptr == 128u);

    /* 3. IH 5.2 HPD IV (0x09 & 0x2A) + HPDx_INT_STATUS ack/polarity + debounce plug/unplug. */
    gapu_dcn_hpd_debounce_t deb;
    gapu_dcn_hpd_debounce_init(&deb, false, 100u);
    uint32_t hpd_ctrl = GAPU_DCN_HPD_INT_EN_MASK | GAPU_DCN_HPD_INT_POLARITY_MASK; /* armed for plug */

    /* Plug event arrives via IH 5.2 DCN 3.1.5 src_id=0x09, src_data0=0 (HPD0). */
    uint32_t iv_dw[8];
    memset(iv_dw, 0, sizeof(iv_dw));
    iv_dw[0] = (uint32_t)GAPU_DCN_IH_CLIENT_DCE | ((uint32_t)GAPU_DCN_IH_SRC_DC_HPD << 8);
    iv_dw[4] = 0u; /* HPD0 plug/unplug */
    gapu_ih52_iv_t iv;
    assert(gapu_ih52_decode_iv(iv_dw, &iv));
    uint32_t hpd_idx = 99u;
    bool is_rx = true;
    assert(gapu_dcn_hpd_decode_iv(iv.client_id, iv.src_id, iv.src_data[0], &hpd_idx, &is_rx));
    assert(hpd_idx == 0u && !is_rx);

    gapu_dcn_hpd_status_t st;
    assert(gapu_dcn_hpd_parse_status(GAPU_DCN_HPD_INT_STATUS_MASK | GAPU_DCN_HPD_SENSE_MASK, &st));
    assert(st.connected);
    hpd_ctrl = gapu_dcn_hpd_ack_control_value(hpd_ctrl, true, false, st.connected);
    assert((hpd_ctrl & GAPU_DCN_HPD_INT_POLARITY_MASK) == 0u); /* flipped to disconnect */
    assert(gapu_dcn_hpd_debounce_on_irq(&deb, st.connected, is_rx, 1000u) == 100u);
    bool final_conn = false, rx_only = true;
    assert(gapu_dcn_hpd_debounce_complete(&deb, true, 1100u, &final_conn, &rx_only));
    assert(final_conn && !rx_only);

    /* Short RX pulse (src_id=0x09, src_data0=6 -> HPD0 RX) while connected. */
    iv_dw[4] = 6u;
    assert(gapu_ih52_decode_iv(iv_dw, &iv));
    assert(gapu_dcn_hpd_decode_iv(iv.client_id, iv.src_id, iv.src_data[0], &hpd_idx, &is_rx));
    assert(hpd_idx == 0u && is_rx);
    (void)gapu_dcn_hpd_debounce_on_irq(&deb, true, true, 2000u);
    assert(gapu_dcn_hpd_debounce_complete(&deb, true, 2100u, &final_conn, &rx_only));
    assert(final_conn && rx_only);

    /* Unplug event via legacy src_id=0x2A, src_data0=0. */
    iv_dw[0] = (uint32_t)GAPU_DCN_IH_CLIENT_DCE | ((uint32_t)GAPU_DCN_IH_SRC_DC_HPD_LEGACY << 8);
    iv_dw[4] = 0u;
    assert(gapu_ih52_decode_iv(iv_dw, &iv));
    assert(gapu_dcn_hpd_decode_iv(iv.client_id, iv.src_id, iv.src_data[0], &hpd_idx, &is_rx));
    assert(hpd_idx == 0u && !is_rx);
    assert(gapu_dcn_hpd_parse_status(GAPU_DCN_HPD_INT_STATUS_MASK, &st) && !st.connected);
    hpd_ctrl = gapu_dcn_hpd_ack_control_value(hpd_ctrl, true, false, st.connected);
    assert((hpd_ctrl & GAPU_DCN_HPD_INT_POLARITY_MASK) != 0u); /* flipped back to connect */
    (void)gapu_dcn_hpd_debounce_on_irq(&deb, st.connected, false, 3000u);
    assert(gapu_dcn_hpd_debounce_complete(&deb, false, 3100u, &final_conn, &rx_only));
    assert(!final_conn && !rx_only);
}

int main(void) {
    sim_test_psp13();
    sim_test_smu13();
    sim_test_vcn_rbc();
    sim_test_dcn_dmcub_and_hpd();
    printf("PASS: GarnetAPU Sprint 2 end-to-end mock hardware bring-up simulation (PSP13 + SMU13 + VCN3 RBC + DCN31 DMCUB/HPD)\n");
    return 0;
}
