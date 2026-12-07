/* SPDX-License-Identifier: MIT */
#include "gapu_smu13.h"

#include <string.h>

/* Verify exact wire sizes against AMD MIT smu13_driver_if_v13_0_5.h & yellow_carp.h. */
typedef char gapu_smu13_chk_m05[sizeof(gapu_smu13_0_5_metrics_t) == 36u ? 1 : -1];
typedef char gapu_smu13_chk_c05[sizeof(gapu_smu13_0_5_dpm_clocks_t) == 176u ? 1 : -1];
typedef char gapu_smu13_chk_m08[sizeof(gapu_smu13_0_8_metrics_t) == 116u ? 1 : -1];
typedef char gapu_smu13_chk_c08[sizeof(gapu_smu13_0_8_dpm_clocks_t) == 304u ? 1 : -1];

void gapu_smu13_get_msg_table(gapu_smu13_version_t    version,
                              gapu_smu13_msg_table_t *out) {
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (version == GAPU_SMU13_VER_13_0_8) {
        /* SMU 13.0.8 (Mendocino, gc_10_3_7) — MIT smu_v13_0_1_ppsmc.h */
        out->reg_msg                  = GAPU_SMU13_0_8_REG_MSG;
        out->reg_resp                 = GAPU_SMU13_0_8_REG_RESP;
        out->reg_arg                  = GAPU_SMU13_0_8_REG_ARG;
        out->test_message             = 0x01u;
        out->get_smu_version          = 0x02u;
        out->get_driver_if_version    = 0x03u;
        out->power_down_vcn           = 0x06u;
        out->power_up_vcn             = 0x07u;
        out->set_hard_min_vcn         = 0x08u;
        out->set_soft_min_gfxclk      = 0x09u;
        out->prepare_mp1_for_unload   = 0x0Cu;
        out->set_driver_dram_addr_hi  = 0x0Du;
        out->set_driver_dram_addr_lo  = 0x0Eu;
        out->transfer_table_smu2dram  = 0x0Fu;
        out->transfer_table_dram2smu  = 0x10u;
        out->gfx_device_driver_reset  = 0x11u;
        out->get_enabled_smu_features = 0x12u;
        out->set_hard_min_socclk      = 0x13u;
        out->set_soft_min_vcn         = 0x15u;
        out->get_gfxclk_frequency     = 0x17u;
        out->get_fclk_frequency       = 0x18u;
        out->allow_gfxoff             = 0x19u;
        out->disallow_gfxoff          = 0x1Au;
        out->set_soft_max_gfxclk      = 0x1Bu;
        out->set_hard_min_gfxclk      = 0x1Cu;
        out->set_soft_max_vcn         = 0x1Fu;
        out->power_down_jpeg          = 0x21u;
        out->power_up_jpeg            = 0x22u;
        out->set_hard_min_fclk        = 0x23u;
        out->allow_zstates            = 0x25u;
        out->disallow_zstates         = 0x26u;
    } else {
        /* SMU 13.0.5 (Raphael / Granite Ridge, gc_10_3_6) — MIT smu_v13_0_5_ppsmc.h */
        out->reg_msg                  = GAPU_SMU13_0_5_REG_MSG;
        out->reg_resp                 = GAPU_SMU13_0_5_REG_RESP;
        out->reg_arg                  = GAPU_SMU13_0_5_REG_ARG;
        out->test_message             = 0x01u;
        out->get_smu_version          = 0x02u;
        out->power_down_vcn           = 0x05u;
        out->power_up_vcn             = 0x06u;
        out->set_hard_min_vcn         = 0x07u;
        out->set_soft_min_gfxclk      = 0x08u;
        out->gfx_device_driver_reset  = 0x0Au;
        out->set_driver_dram_addr_hi  = 0x0Bu;
        out->set_driver_dram_addr_lo  = 0x0Cu;
        out->transfer_table_smu2dram  = 0x0Du;
        out->transfer_table_dram2smu  = 0x0Eu;
        out->get_gfxclk_frequency     = 0x0Fu;
        out->get_enabled_smu_features = 0x10u;
        out->set_soft_max_vcn         = 0x11u;
        out->power_down_jpeg          = 0x12u;
        out->power_up_jpeg            = 0x13u;
        out->set_soft_max_gfxclk      = 0x14u;
        out->set_hard_min_gfxclk      = 0x15u;
        out->allow_gfxoff             = 0x16u;
        out->disallow_gfxoff          = 0x17u;
        out->set_soft_min_vcn         = 0x18u;
        out->get_driver_if_version    = 0x19u;
        out->prepare_mp1_for_unload   = 0x1Au;
    }
}

static void smu13_fill_fallback_clocks(gapu_smu13_version_t     ver,
                                       gapu_smu13_dpm_clocks_t *out) {
    memset(out, 0, sizeof(*out));
    out->min_gfxclk_mhz = 400u;
    out->max_gfxclk_mhz = (ver == GAPU_SMU13_VER_13_0_8) ? 1900u : 2200u;

    out->dcfclk[0] = 400u;  out->dcfclk[1] = 800u;  out->dcfclk[2] = 1200u; out->num_dcfclk = 3u;
    out->dispclk[0] = 400u; out->dispclk[1] = 800u; out->dispclk[2] = 1200u; out->num_dispclk = 3u;
    out->dppclk[0] = 400u;  out->dppclk[1] = 800u;  out->dppclk[2] = 1200u;
    out->socclk[0] = 600u;  out->socclk[1] = 800u;  out->socclk[2] = 1000u; out->socclk[3] = 1200u;
    out->num_socclk = 4u;
    out->vclk[0] = 400u;    out->vclk[1] = 800u;    out->vclk[2] = 1200u;
    out->dclk[0] = 400u;    out->dclk[1] = 800u;    out->dclk[2] = 1000u;
    out->num_vcn = 3u;

    out->fclk[0] = 800u;    out->fclk[1] = 1200u;   out->fclk[2] = 1600u;   out->fclk[3] = 2000u;
    out->uclk[0] = 800u;    out->uclk[1] = 1600u;   out->uclk[2] = 2400u;   out->uclk[3] = 2600u;
    out->num_df_pstates = 4u;
    out->live = false;
}

static void smu13_fill_fallback_metrics(gapu_smu13_version_t  ver,
                                        gapu_smu13_metrics_t *out) {
    memset(out, 0, sizeof(*out));
    out->gfxclk_mhz       = 400u;
    out->socclk_mhz       = 800u;
    out->vclk_mhz         = 400u;
    out->dclk_mhz         = 400u;
    out->uclk_mhz         = 1600u;
    out->fclk_mhz         = 1600u;
    out->vdd_gfx_mv       = 800u;
    out->vdd_soc_mv       = 1050u;
    out->gfx_temp_c       = 45u;
    out->soc_temp_c       = 45u;
    out->socket_power_mw  = (ver == GAPU_SMU13_VER_13_0_8) ? 10000u : 25000u;
    out->power_limit_w    = (ver == GAPU_SMU13_VER_13_0_8) ? 15u : 65u;
    out->live             = false;
}

static uint32_t smu13_poll_step(const gapu_smu13_ctx_t *ctx) {
    return (ctx->cfg.poll_step_us != 0u) ? ctx->cfg.poll_step_us : 50u;
}

static uint32_t smu13_poll_iters(const gapu_smu13_ctx_t *ctx) {
    return (ctx->cfg.poll_max_iters != 0u) ? ctx->cfg.poll_max_iters : 1000u;
}

static uint32_t smu13_cache_ttl(const gapu_smu13_ctx_t *ctx) {
    return (ctx->cfg.cache_ttl_us != 0u) ? ctx->cfg.cache_ttl_us : 5000u;
}

static void smu13_delay(const gapu_smu13_ctx_t *ctx, uint32_t us) {
    if (ctx->ops.delay_us != NULL && us != 0u) {
        ctx->ops.delay_us(ctx->ops.ctx, us);
    }
}

static uint64_t smu13_now_us(const gapu_smu13_ctx_t *ctx) {
    return (ctx->ops.now_us != NULL) ? ctx->ops.now_us(ctx->ops.ctx) : 0u;
}

static uint32_t smu13_copy_nonzero_clks(const uint32_t *src,
                                        uint32_t        src_count,
                                        uint32_t        src_cap,
                                        uint32_t       *dst,
                                        uint32_t        dst_cap) {
    uint32_t limit = src_count;
    if (limit == 0u || limit > src_cap) {
        limit = src_cap;
    }
    uint32_t n = 0u;
    for (uint32_t i = 0u; i < limit && n < dst_cap; ++i) {
        if (src[i] != 0u) {
            dst[n++] = src[i];
        }
    }
    return n;
}

bool gapu_smu13_init(gapu_smu13_ctx_t          *ctx,
                     const gapu_smu13_ops_t    *ops,
                     const gapu_smu13_config_t *cfg) {
    if (ctx == NULL || ops == NULL ||
        ops->smn_read32 == NULL || ops->smn_write32 == NULL) {
        return false;
    }
    memset(ctx, 0, sizeof(*ctx));
    ctx->ops = *ops;
    if (cfg != NULL) {
        ctx->cfg = *cfg;
    }
    gapu_smu13_get_msg_table(ctx->cfg.version, &ctx->msgs);
    smu13_fill_fallback_clocks(ctx->cfg.version, &ctx->clocks);
    smu13_fill_fallback_metrics(ctx->cfg.version, &ctx->metrics);
    ctx->gfxoff_allowed = !ctx->cfg.no_gfxoff;
    ctx->initialized    = true;
    return true;
}

bool gapu_smu13_send_msg(gapu_smu13_ctx_t *ctx,
                         uint32_t          msg_id,
                         uint32_t          param,
                         uint32_t         *out_arg) {
    if (ctx == NULL || !ctx->initialized || msg_id == 0u) {
        return false;
    }
    const uint32_t max_iters = smu13_poll_iters(ctx);
    const uint32_t step_us   = smu13_poll_step(ctx);
    uint32_t       resp      = 0u;

    /* Wait for any previous transaction to finish. */
    for (uint32_t i = 0u; i < max_iters; ++i) {
        if (!ctx->ops.smn_read32(ctx->ops.ctx, ctx->msgs.reg_resp, &resp)) {
            ctx->msg_err_count++;
            return false;
        }
        if (resp != 0u) {
            break;
        }
        smu13_delay(ctx, step_us);
    }

    if (!ctx->ops.smn_write32(ctx->ops.ctx, ctx->msgs.reg_resp, 0u) ||
        !ctx->ops.smn_write32(ctx->ops.ctx, ctx->msgs.reg_arg, param) ||
        !ctx->ops.smn_write32(ctx->ops.ctx, ctx->msgs.reg_msg, msg_id)) {
        ctx->msg_err_count++;
        return false;
    }

    resp = 0u;
    for (uint32_t i = 0u; i < max_iters; ++i) {
        if (!ctx->ops.smn_read32(ctx->ops.ctx, ctx->msgs.reg_resp, &resp)) {
            ctx->msg_err_count++;
            return false;
        }
        if (resp != 0u) {
            break;
        }
        smu13_delay(ctx, step_us);
    }

    ctx->last_resp = resp;
    if (resp != GAPU_PPSMC_RESULT_OK) {
        ctx->msg_err_count++;
        return false;
    }
    if (out_arg != NULL) {
        (void)ctx->ops.smn_read32(ctx->ops.ctx, ctx->msgs.reg_arg, out_arg);
    }
    ctx->msg_ok_count++;
    return true;
}

bool gapu_smu13_probe_version(gapu_smu13_ctx_t *ctx, uint32_t *out_ver) {
    if (ctx == NULL || !ctx->initialized) {
        return false;
    }
    uint32_t echo = 0u;
    if (!gapu_smu13_send_msg(ctx, ctx->msgs.test_message, 0x55AAu, &echo)) {
        ctx->smu_alive = false;
        return false;
    }
    uint32_t ver = 0u;
    if (!gapu_smu13_send_msg(ctx, ctx->msgs.get_smu_version, 0u, &ver)) {
        ctx->smu_alive = false;
        return false;
    }
    ctx->smu_alive   = true;
    ctx->smu_version = ver;
    if (ctx->msgs.get_driver_if_version != 0u) {
        uint32_t if_ver = 0u;
        if (gapu_smu13_send_msg(ctx, ctx->msgs.get_driver_if_version, 0u, &if_ver)) {
            ctx->driver_if_version = if_ver;
        }
    }
    if (out_ver != NULL) {
        *out_ver = ver;
    }
    return true;
}

bool gapu_smu13_set_driver_table(gapu_smu13_ctx_t *ctx,
                                 uint64_t          gpu_mc_addr,
                                 void             *cpu_ptr,
                                 size_t            size) {
    if (ctx == NULL || !ctx->initialized || gpu_mc_addr == 0u ||
        cpu_ptr == NULL || size < sizeof(gapu_smu13_0_8_dpm_clocks_t)) {
        return false;
    }
    if (ctx->msgs.set_driver_dram_addr_hi == 0u || ctx->msgs.set_driver_dram_addr_lo == 0u) {
        return false;
    }

    const uint32_t hi = (uint32_t)(gpu_mc_addr >> 32);
    const uint32_t lo = (uint32_t)(gpu_mc_addr & 0xFFFFFFFFu);
    if (!gapu_smu13_send_msg(ctx, ctx->msgs.set_driver_dram_addr_hi, hi, NULL) ||
        !gapu_smu13_send_msg(ctx, ctx->msgs.set_driver_dram_addr_lo, lo, NULL)) {
        ctx->driver_table_ready = false;
        return false;
    }

    ctx->driver_table_mc    = gpu_mc_addr;
    ctx->driver_table_cpu   = cpu_ptr;
    ctx->driver_table_size  = size;
    ctx->driver_table_ready = true;
    return true;
}

void gapu_smu13_clear_driver_table(gapu_smu13_ctx_t *ctx) {
    if (ctx == NULL) {
        return;
    }
    ctx->driver_table_mc    = 0u;
    ctx->driver_table_cpu   = NULL;
    ctx->driver_table_size  = 0u;
    ctx->driver_table_ready = false;
}

static bool smu13_transfer_table_to_dram(gapu_smu13_ctx_t *ctx,
                                         uint32_t          table_id,
                                         void             *dst,
                                         size_t            dst_size) {
    if (!ctx->driver_table_ready || ctx->driver_table_cpu == NULL ||
        dst_size > ctx->driver_table_size || ctx->msgs.transfer_table_smu2dram == 0u) {
        return false;
    }
    if (!gapu_smu13_send_msg(ctx, ctx->msgs.transfer_table_smu2dram, table_id, NULL)) {
        return false;
    }
    if (ctx->ops.invalidate_mem != NULL) {
        ctx->ops.invalidate_mem(ctx->ops.ctx, ctx->driver_table_cpu, dst_size);
    }
    memcpy(dst, ctx->driver_table_cpu, dst_size);
    return true;
}

bool gapu_smu13_get_metrics(gapu_smu13_ctx_t     *ctx,
                            bool                  force_refresh,
                            gapu_smu13_metrics_t *out_metrics) {
    if (ctx == NULL || !ctx->initialized) {
        return false;
    }

    const uint64_t now = smu13_now_us(ctx);
    const uint32_t ttl = smu13_cache_ttl(ctx);
    bool use_cache = !force_refresh && ctx->metrics_valid &&
                     (now >= ctx->metrics_ts_us) && ((now - ctx->metrics_ts_us) < ttl);

    if (!use_cache && ctx->smu_alive) {
        bool refreshed = false;
        if (ctx->driver_table_ready) {
            if (ctx->cfg.version == GAPU_SMU13_VER_13_0_8) {
                gapu_smu13_0_8_metrics_t raw;
                memset(&raw, 0, sizeof(raw));
                if (smu13_transfer_table_to_dram(ctx, GAPU_SMU13_TABLE_SMU_METRICS,
                                                 &raw, sizeof(raw))) {
                    ctx->metrics.gfxclk_mhz       = raw.gfxclk_frequency;
                    ctx->metrics.socclk_mhz       = raw.socclk_frequency;
                    ctx->metrics.vclk_mhz         = raw.vclk_frequency;
                    ctx->metrics.dclk_mhz         = raw.dclk_frequency;
                    ctx->metrics.uclk_mhz         = raw.memclk_frequency;
                    ctx->metrics.fclk_mhz         = raw.memclk_frequency;
                    ctx->metrics.gfx_activity_pct = (uint32_t)(raw.gfx_activity / 100u);
                    ctx->metrics.vcn_activity_pct = (uint32_t)(raw.uvd_activity / 100u);
                    ctx->metrics.vdd_gfx_mv       = raw.voltage[0];
                    ctx->metrics.vdd_soc_mv       = raw.voltage[1];
                    ctx->metrics.gfx_temp_c       = (uint32_t)(raw.gfx_temperature / 100u);
                    ctx->metrics.soc_temp_c       = (uint32_t)(raw.soc_temperature / 100u);
                    ctx->metrics.socket_power_mw  = raw.current_socket_power;
                    ctx->metrics.power_limit_w    = (raw.stapm_current_limit != 0u)
                                                        ? raw.stapm_current_limit
                                                        : ((raw.stapm_opn_limit != 0u) ? raw.stapm_opn_limit : 15u);
                    ctx->metrics.throttler_status = raw.throttler_status;
                    ctx->metrics.live             = true;
                    refreshed                     = true;
                }
            } else {
                gapu_smu13_0_5_metrics_t raw;
                memset(&raw, 0, sizeof(raw));
                if (smu13_transfer_table_to_dram(ctx, GAPU_SMU13_TABLE_SMU_METRICS,
                                                 &raw, sizeof(raw))) {
                    ctx->metrics.gfxclk_mhz       = raw.gfxclk_frequency;
                    ctx->metrics.socclk_mhz       = raw.socclk_frequency;
                    ctx->metrics.vclk_mhz         = raw.vclk_frequency;
                    ctx->metrics.dclk_mhz         = raw.dclk_frequency;
                    ctx->metrics.uclk_mhz         = raw.memclk_frequency;
                    ctx->metrics.fclk_mhz         = raw.memclk_frequency;
                    ctx->metrics.gfx_activity_pct = (uint32_t)(raw.gfx_activity / 100u);
                    ctx->metrics.vcn_activity_pct = (uint32_t)(raw.uvd_activity / 100u);
                    ctx->metrics.vdd_gfx_mv       = raw.voltage[0];
                    ctx->metrics.vdd_soc_mv       = raw.voltage[1];
                    ctx->metrics.gfx_temp_c       = (uint32_t)(raw.gfx_temperature / 100u);
                    ctx->metrics.soc_temp_c       = (uint32_t)(raw.soc_temperature / 100u);
                    ctx->metrics.socket_power_mw  = raw.current_socket_power;
                    ctx->metrics.power_limit_w    = 65u;
                    ctx->metrics.throttler_status = raw.throttler_status;
                    ctx->metrics.live             = true;
                    refreshed                     = true;
                }
            }
        }

        if (!refreshed && ctx->msgs.get_gfxclk_frequency != 0u) {
            uint32_t gfxclk = 0u;
            if (gapu_smu13_send_msg(ctx, ctx->msgs.get_gfxclk_frequency, 0u, &gfxclk) &&
                gfxclk != 0u) {
                ctx->metrics.gfxclk_mhz = gfxclk;
                ctx->metrics.live       = true;
                refreshed               = true;
            }
            if (ctx->msgs.get_fclk_frequency != 0u) {
                uint32_t fclk = 0u;
                if (gapu_smu13_send_msg(ctx, ctx->msgs.get_fclk_frequency, 0u, &fclk) &&
                    fclk != 0u) {
                    ctx->metrics.fclk_mhz = fclk;
                }
            }
        }

        if (refreshed) {
            ctx->metrics_ts_us = now;
            ctx->metrics_valid = true;
        }
    }

    if (out_metrics != NULL) {
        *out_metrics = ctx->metrics;
    }
    return ctx->metrics.live;
}

bool gapu_smu13_get_dpm_clocks(gapu_smu13_ctx_t        *ctx,
                               bool                     force_refresh,
                               gapu_smu13_dpm_clocks_t *out_clocks) {
    if (ctx == NULL || !ctx->initialized) {
        return false;
    }

    if ((!ctx->clocks_valid || force_refresh) && ctx->smu_alive && ctx->driver_table_ready) {
        gapu_smu13_dpm_clocks_t parsed;
        smu13_fill_fallback_clocks(ctx->cfg.version, &parsed);
        bool ok = false;

        if (ctx->cfg.version == GAPU_SMU13_VER_13_0_8) {
            gapu_smu13_0_8_dpm_clocks_t raw;
            memset(&raw, 0, sizeof(raw));
            if (smu13_transfer_table_to_dram(ctx, GAPU_SMU13_TABLE_DPMCLOCKS,
                                             &raw, sizeof(raw))) {
                if (raw.min_gfxclk != 0u) parsed.min_gfxclk_mhz = raw.min_gfxclk;
                if (raw.max_gfxclk >= parsed.min_gfxclk_mhz) parsed.max_gfxclk_mhz = raw.max_gfxclk;

                uint32_t n;
                n = smu13_copy_nonzero_clks(raw.dcf_clocks, raw.num_dcfclk_levels_enabled, 8u, parsed.dcfclk, 8u);
                if (n > 0u) parsed.num_dcfclk = n;
                n = smu13_copy_nonzero_clks(raw.disp_clocks, raw.num_dispclk_levels_enabled, 8u, parsed.dispclk, 8u);
                if (n > 0u) parsed.num_dispclk = n;
                (void)smu13_copy_nonzero_clks(raw.dpp_clocks, raw.num_dispclk_levels_enabled, 8u, parsed.dppclk, 8u);
                n = smu13_copy_nonzero_clks(raw.soc_clocks, raw.num_socclk_levels_enabled, 8u, parsed.socclk, 8u);
                if (n > 0u) parsed.num_socclk = n;
                n = smu13_copy_nonzero_clks(raw.v_clocks, raw.vcn_clk_levels_enabled, 8u, parsed.vclk, 8u);
                if (n > 0u) parsed.num_vcn = n;
                (void)smu13_copy_nonzero_clks(raw.d_clocks, raw.vcn_clk_levels_enabled, 8u, parsed.dclk, 8u);

                uint32_t df_lim = raw.num_df_pstates_enabled;
                if (df_lim == 0u || df_lim > 4u) df_lim = 4u;
                uint32_t df_n = 0u;
                for (uint32_t i = 0u; i < df_lim; ++i) {
                    if (raw.df_pstate_table[i].fclk != 0u || raw.df_pstate_table[i].memclk != 0u) {
                        parsed.fclk[df_n] = raw.df_pstate_table[i].fclk;
                        parsed.uclk[df_n] = raw.df_pstate_table[i].memclk;
                        df_n++;
                    }
                }
                if (df_n > 0u) parsed.num_df_pstates = df_n;
                parsed.live = true;
                ok = true;
            }
        } else {
            gapu_smu13_0_5_dpm_clocks_t raw;
            memset(&raw, 0, sizeof(raw));
            if (smu13_transfer_table_to_dram(ctx, GAPU_SMU13_TABLE_DPMCLOCKS,
                                             &raw, sizeof(raw))) {
                if (raw.min_gfxclk != 0u) parsed.min_gfxclk_mhz = raw.min_gfxclk;
                if (raw.max_gfxclk >= parsed.min_gfxclk_mhz) parsed.max_gfxclk_mhz = raw.max_gfxclk;

                uint32_t n;
                n = smu13_copy_nonzero_clks(raw.dcf_clocks, raw.num_dcfclk_levels_enabled, 4u, parsed.dcfclk, 8u);
                if (n > 0u) parsed.num_dcfclk = n;
                n = smu13_copy_nonzero_clks(raw.disp_clocks, raw.num_dispclk_levels_enabled, 4u, parsed.dispclk, 8u);
                if (n > 0u) parsed.num_dispclk = n;
                (void)smu13_copy_nonzero_clks(raw.dpp_clocks, raw.num_dispclk_levels_enabled, 4u, parsed.dppclk, 8u);
                n = smu13_copy_nonzero_clks(raw.soc_clocks, raw.num_socclk_levels_enabled, 4u, parsed.socclk, 8u);
                if (n > 0u) parsed.num_socclk = n;
                n = smu13_copy_nonzero_clks(raw.v_clocks, raw.vcn_clk_levels_enabled, 4u, parsed.vclk, 8u);
                if (n > 0u) parsed.num_vcn = n;
                (void)smu13_copy_nonzero_clks(raw.d_clocks, raw.vcn_clk_levels_enabled, 4u, parsed.dclk, 8u);

                uint32_t df_lim = raw.num_df_pstates_enabled;
                if (df_lim == 0u || df_lim > 4u) df_lim = 4u;
                uint32_t df_n = 0u;
                for (uint32_t i = 0u; i < df_lim; ++i) {
                    if (raw.df_pstate_table[i].fclk != 0u || raw.df_pstate_table[i].memclk != 0u) {
                        parsed.fclk[df_n] = raw.df_pstate_table[i].fclk;
                        parsed.uclk[df_n] = raw.df_pstate_table[i].memclk;
                        df_n++;
                    }
                }
                if (df_n > 0u) parsed.num_df_pstates = df_n;
                parsed.live = true;
                ok = true;
            }
        }

        if (ok) {
            ctx->clocks       = parsed;
            ctx->clocks_valid = true;
        }
    }

    if (out_clocks != NULL) {
        *out_clocks = ctx->clocks;
    }
    return ctx->clocks.live;
}

static void smu13_array_minmax(const uint32_t *arr,
                               uint32_t        count,
                               uint32_t       *out_min,
                               uint32_t       *out_max) {
    uint32_t lo = 0xFFFFFFFFu;
    uint32_t hi = 0u;
    for (uint32_t i = 0u; i < count; ++i) {
        if (arr[i] == 0u) continue;
        if (arr[i] < lo) lo = arr[i];
        if (arr[i] > hi) hi = arr[i];
    }
    if (lo == 0xFFFFFFFFu) {
        lo = 0u;
    }
    *out_min = lo;
    *out_max = hi;
}

bool gapu_smu13_get_clock_limits(gapu_smu13_ctx_t *ctx,
                                 uint32_t          clk_id,
                                 uint32_t         *out_min_mhz,
                                 uint32_t         *out_max_mhz) {
    if (ctx == NULL || !ctx->initialized || out_min_mhz == NULL || out_max_mhz == NULL) {
        return false;
    }
    gapu_smu13_dpm_clocks_t clks;
    (void)gapu_smu13_get_dpm_clocks(ctx, false, &clks);

    uint32_t lo = 0u;
    uint32_t hi = 0u;
    switch (clk_id) {
    case GAPU_SMU_CLK_GFXCLK:
        lo = clks.min_gfxclk_mhz;
        hi = clks.max_gfxclk_mhz;
        break;
    case GAPU_SMU_CLK_UCLK:
        smu13_array_minmax(clks.uclk, clks.num_df_pstates, &lo, &hi);
        break;
    case GAPU_SMU_CLK_SOCCLK:
        smu13_array_minmax(clks.socclk, clks.num_socclk, &lo, &hi);
        break;
    case GAPU_SMU_CLK_DCFCLK:
        smu13_array_minmax(clks.dcfclk, clks.num_dcfclk, &lo, &hi);
        break;
    case GAPU_SMU_CLK_VCLK:
        smu13_array_minmax(clks.vclk, clks.num_vcn, &lo, &hi);
        break;
    case GAPU_SMU_CLK_DCLK:
        smu13_array_minmax(clks.dclk, clks.num_vcn, &lo, &hi);
        break;
    case GAPU_SMU_CLK_FCLK:
        smu13_array_minmax(clks.fclk, clks.num_df_pstates, &lo, &hi);
        break;
    case GAPU_SMU_CLK_DISPCLK:
        smu13_array_minmax(clks.dispclk, clks.num_dispclk, &lo, &hi);
        break;
    case GAPU_SMU_CLK_DPPCLK:
        smu13_array_minmax(clks.dppclk, clks.num_dispclk, &lo, &hi);
        break;
    default:
        return false;
    }
    *out_min_mhz = lo;
    *out_max_mhz = hi;
    return true;
}

uint32_t gapu_smu13_get_clock_levels(gapu_smu13_ctx_t *ctx,
                                     uint32_t          clk_id,
                                     uint32_t         *out_levels_mhz,
                                     uint32_t          max_levels) {
    if (ctx == NULL || !ctx->initialized || out_levels_mhz == NULL || max_levels == 0u) {
        return 0u;
    }
    gapu_smu13_dpm_clocks_t clks;
    (void)gapu_smu13_get_dpm_clocks(ctx, false, &clks);

    const uint32_t *src = NULL;
    uint32_t        cnt = 0u;
    switch (clk_id) {
    case GAPU_SMU_CLK_GFXCLK:
        if (max_levels >= 1u) out_levels_mhz[0] = clks.min_gfxclk_mhz;
        if (max_levels >= 2u && clks.max_gfxclk_mhz > clks.min_gfxclk_mhz) {
            out_levels_mhz[1] = clks.max_gfxclk_mhz;
            return 2u;
        }
        return 1u;
    case GAPU_SMU_CLK_UCLK:    src = clks.uclk;    cnt = clks.num_df_pstates; break;
    case GAPU_SMU_CLK_SOCCLK:  src = clks.socclk;  cnt = clks.num_socclk;     break;
    case GAPU_SMU_CLK_DCFCLK:  src = clks.dcfclk;  cnt = clks.num_dcfclk;     break;
    case GAPU_SMU_CLK_VCLK:    src = clks.vclk;    cnt = clks.num_vcn;        break;
    case GAPU_SMU_CLK_DCLK:    src = clks.dclk;    cnt = clks.num_vcn;        break;
    case GAPU_SMU_CLK_FCLK:    src = clks.fclk;    cnt = clks.num_df_pstates; break;
    case GAPU_SMU_CLK_DISPCLK: src = clks.dispclk; cnt = clks.num_dispclk;    break;
    case GAPU_SMU_CLK_DPPCLK:  src = clks.dppclk;  cnt = clks.num_dispclk;    break;
    default: return 0u;
    }

    if (cnt > max_levels) {
        cnt = max_levels;
    }
    for (uint32_t i = 0u; i < cnt; ++i) {
        out_levels_mhz[i] = src[i];
    }
    return cnt;
}

bool gapu_smu13_gfx_off_control(gapu_smu13_ctx_t *ctx, bool allow) {
    if (ctx == NULL || !ctx->initialized) {
        return false;
    }
    /* Honor gapunogfxoff=1 kill-switch by clamping AllowGfxOff -> DisallowGfxOff. */
    const bool effective_allow = allow && !ctx->cfg.no_gfxoff;
    const uint32_t msg = effective_allow ? ctx->msgs.allow_gfxoff : ctx->msgs.disallow_gfxoff;
    bool ok = gapu_smu13_send_msg(ctx, msg, 0u, NULL);
    if (ok) {
        ctx->gfxoff_allowed = effective_allow;
    }
    return ok;
}

bool gapu_smu13_disallow_gfxoff_and_zstates(gapu_smu13_ctx_t *ctx) {
    if (ctx == NULL || !ctx->initialized) {
        return false;
    }
    bool ok = gapu_smu13_send_msg(ctx, ctx->msgs.disallow_gfxoff, 0u, NULL);
    if (ok) {
        ctx->gfxoff_allowed = false;
    }
    if (ctx->msgs.disallow_zstates != 0u) {
        (void)gapu_smu13_send_msg(ctx, ctx->msgs.disallow_zstates, 0u, NULL);
    }
    return ok;
}

bool gapu_smu13_power_gate_vcn(gapu_smu13_ctx_t *ctx, bool gate) {
    if (ctx == NULL || !ctx->initialized) {
        return false;
    }
    return gapu_smu13_send_msg(ctx, gate ? ctx->msgs.power_down_vcn : ctx->msgs.power_up_vcn,
                               0u, NULL);
}

bool gapu_smu13_power_gate_jpeg(gapu_smu13_ctx_t *ctx, bool gate) {
    if (ctx == NULL || !ctx->initialized) {
        return false;
    }
    return gapu_smu13_send_msg(ctx, gate ? ctx->msgs.power_down_jpeg : ctx->msgs.power_up_jpeg,
                               0u, NULL);
}

bool gapu_smu13_set_vcn_min_clk_mhz(gapu_smu13_ctx_t *ctx, uint32_t mhz) {
    if (ctx == NULL || !ctx->initialized) {
        return false;
    }
    /* MIT smu_v13_0_5_ppt.c / yellow_carp_ppt.c: VCLK in [31:16], DCLK in [15:0]. */
    const uint32_t packed = (mhz == 0u) ? 0u : ((mhz << 16) | (mhz & 0xFFFFu));
    return gapu_smu13_send_msg(ctx, ctx->msgs.set_hard_min_vcn, packed, NULL);
}

bool gapu_smu13_set_hard_min_gfxclk(gapu_smu13_ctx_t *ctx, uint32_t mhz) {
    if (ctx == NULL || !ctx->initialized || ctx->msgs.set_hard_min_gfxclk == 0u) {
        return false;
    }
    return gapu_smu13_send_msg(ctx, ctx->msgs.set_hard_min_gfxclk, mhz, NULL);
}

bool gapu_smu13_set_soft_max_gfxclk(gapu_smu13_ctx_t *ctx, uint32_t mhz) {
    if (ctx == NULL || !ctx->initialized || ctx->msgs.set_soft_max_gfxclk == 0u) {
        return false;
    }
    return gapu_smu13_send_msg(ctx, ctx->msgs.set_soft_max_gfxclk, mhz, NULL);
}

bool gapu_smu13_set_hard_min_socclk(gapu_smu13_ctx_t *ctx, uint32_t mhz) {
    if (ctx == NULL || !ctx->initialized || ctx->msgs.set_hard_min_socclk == 0u) {
        return false;
    }
    return gapu_smu13_send_msg(ctx, ctx->msgs.set_hard_min_socclk, mhz, NULL);
}

bool gapu_smu13_set_hard_min_fclk(gapu_smu13_ctx_t *ctx, uint32_t mhz) {
    if (ctx == NULL || !ctx->initialized || ctx->msgs.set_hard_min_fclk == 0u) {
        return false;
    }
    return gapu_smu13_send_msg(ctx, ctx->msgs.set_hard_min_fclk, mhz, NULL);
}

bool gapu_smu13_mode2_reset(gapu_smu13_ctx_t *ctx) {
    if (ctx == NULL || !ctx->initialized || ctx->msgs.gfx_device_driver_reset == 0u) {
        return false;
    }
    return gapu_smu13_send_msg(ctx, ctx->msgs.gfx_device_driver_reset,
                               GAPU_SMU13_RESET_MODE2, NULL);
}

bool gapu_smu13_prepare_unload(gapu_smu13_ctx_t *ctx) {
    if (ctx == NULL || !ctx->initialized || ctx->msgs.prepare_mp1_for_unload == 0u) {
        return false;
    }
    return gapu_smu13_send_msg(ctx, ctx->msgs.prepare_mp1_for_unload, 0u, NULL);
}
