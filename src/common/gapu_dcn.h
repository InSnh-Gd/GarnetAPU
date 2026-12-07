/* SPDX-License-Identifier: MIT */
#ifndef GARNETAPU_DCN_H
#define GARNETAPU_DCN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Verified DCN 3.1.5 / 3.1.6 (Raphael / Granite Ridge / Mendocino) register
 * dword offsets relative to IP Discovery DMU segment 2 base (BASE_IDX = 2).
 * All offsets are identical between DCN 3.1.5 and DCN 3.1.6.
 */

#define GAPU_DCN_MAX_HEADS               2u
#define GAPU_DCN_SURFACE_ALIGN_BYTES     256u
#define GAPU_DCN_DMA_ADDR_LIMIT          (1ULL << 44)
#define GAPU_DCN_GAMMA_ENTRIES           256u
#define GAPU_DCN_MAX_EDID_BLOCKS         4u
#define GAPU_DCN_MAX_MODES               32u
#define GAPU_DCN_MAX_CEA_SADS            16u
#define GAPU_DCN_PWM_LEVEL_MAX           1024u
#define GAPU_DCN_DEFAULT_REFCLK_HZ       48000000u

/* OTG0 / OTG1 (stride 0x80 dwords, DMU seg2) */
#define GAPU_DCN_OTG_STRIDE                       0x0080u
#define GAPU_DCN_REG_OTG0_H_TOTAL                 0x1B2Au
#define GAPU_DCN_REG_OTG0_H_BLANK_START_END       0x1B2Bu
#define GAPU_DCN_REG_OTG0_H_SYNC_A                0x1B2Cu
#define GAPU_DCN_REG_OTG0_H_SYNC_A_CNTL           0x1B2Du
#define GAPU_DCN_REG_OTG0_V_TOTAL                 0x1B2Fu
#define GAPU_DCN_REG_OTG0_V_BLANK_START_END       0x1B36u
#define GAPU_DCN_REG_OTG0_V_SYNC_A                0x1B37u
#define GAPU_DCN_REG_OTG0_V_SYNC_A_CNTL           0x1B38u
#define GAPU_DCN_REG_OTG0_CONTROL                 0x1B41u
#define GAPU_DCN_REG_OTG0_STATUS                  0x1B49u
#define GAPU_DCN_REG_OTG0_STATUS_POSITION         0x1B4Au
#define GAPU_DCN_REG_OTG0_DOUBLE_BUFFER_CONTROL   0x1B5Bu
#define GAPU_DCN_REG_OTG0_V_INT0_POSITION         0x1B62u
#define GAPU_DCN_REG_OTG0_V_INT0_CONTROL          0x1B63u
#define GAPU_DCN_REG_OTG0_MASTER_UPDATE_LOCK      0x1B8Bu

#define GAPU_DCN_REG_OTG1_CONTROL                 (GAPU_DCN_REG_OTG0_CONTROL + GAPU_DCN_OTG_STRIDE)

/* OTG bitfields */
#define GAPU_DCN_OTG_CONTROL_MASTER_EN_MASK       0x00000001u
#define GAPU_DCN_OTG_CONTROL_CUR_MASTER_EN_MASK   0x00010000u
#define GAPU_DCN_OTG_STATUS_V_BLANK_MASK          0x00000001u
#define GAPU_DCN_OTG_V_INT0_ENABLE_MASK           0x00000100u
#define GAPU_DCN_OTG_V_INT0_STATUS_MASK           0x00010000u
#define GAPU_DCN_OTG_V_INT0_CLEAR_MASK            0x00100000u
#define GAPU_DCN_OTG_MASTER_UPDATE_LOCK_MASK      0x00000001u

/* HUBP0 / HUBP1 + HUBPREQ0 / HUBPREQ1 (stride 0xDC dwords, DMU seg2) */
#define GAPU_DCN_HUBP_STRIDE                      0x00DCu
#define GAPU_DCN_REG_HUBP0_SURFACE_CONFIG         0x05E5u
#define GAPU_DCN_REG_HUBP0_TILING_CONFIG          0x05E7u
#define GAPU_DCN_REG_HUBP0_PRI_VIEWPORT_START     0x05E9u
#define GAPU_DCN_REG_HUBP0_PRI_VIEWPORT_DIM       0x05EAu
#define GAPU_DCN_REG_HUBP0_DCHUBP_CNTL            0x05F3u
#define GAPU_DCN_REG_HUBP0_SURFACE_PITCH          0x0607u
#define GAPU_DCN_REG_HUBP0_PRIMARY_SURF_ADDR      0x060Au
#define GAPU_DCN_REG_HUBP0_PRIMARY_SURF_ADDR_HI   0x060Bu
#define GAPU_DCN_REG_HUBP0_FLIP_CONTROL           0x061Bu
#define GAPU_DCN_REG_HUBP0_FLIP_INTERRUPT         0x0620u
#define GAPU_DCN_REG_HUBP0_EARLIEST_INUSE         0x0625u

/* HUBP bitfields */
#define GAPU_DCN_HUBP_FLIP_UPDATE_LOCK_MASK       0x00000001u
#define GAPU_DCN_HUBP_FLIP_TYPE_IMMEDIATE_MASK    0x00000002u
#define GAPU_DCN_HUBP_FLIP_PENDING_MASK           0x00000100u
#define GAPU_DCN_SURF_FMT_ARGB8888                0x2Cu
#define GAPU_DCN_SURF_FMT_ABGR2101010             0x2Eu
#define GAPU_DCN_SURF_FMT_ARGB2101010             0x2Fu

/* DPP DSCL0 / DSCL1 & CM0 / CM1 GAMCOR (RGAM) (stride 0x16B dwords, DMU seg2) */
#define GAPU_DCN_DPP_STRIDE                       0x016Bu
#define GAPU_DCN_REG_DSCL0_SCL_MODE               0x0CFBu
#define GAPU_DCN_REG_DSCL0_SCL_TAP_CONTROL        0x0CFCu
#define GAPU_DCN_REG_DSCL0_HORZ_SCALE_RATIO       0x0D00u
#define GAPU_DCN_REG_DSCL0_HORZ_FILTER_INIT       0x0D01u
#define GAPU_DCN_REG_DSCL0_VERT_SCALE_RATIO       0x0D04u
#define GAPU_DCN_REG_DSCL0_VERT_FILTER_INIT       0x0D05u
#define GAPU_DCN_REG_DSCL0_EXT_OVERSCAN_LR        0x0D0Du
#define GAPU_DCN_REG_DSCL0_EXT_OVERSCAN_TB        0x0D0Eu
#define GAPU_DCN_REG_DSCL0_RECOUT_START           0x0D11u
#define GAPU_DCN_REG_DSCL0_RECOUT_SIZE            0x0D12u
#define GAPU_DCN_REG_DSCL0_MPC_SIZE               0x0D13u

#define GAPU_DCN_REG_CM0_GAMCOR_CONTROL           0x0D3Du
#define GAPU_DCN_REG_CM0_GAMCOR_LUT_INDEX         0x0D3Eu
#define GAPU_DCN_REG_CM0_GAMCOR_LUT_DATA          0x0D3Fu
#define GAPU_DCN_REG_CM0_GAMCOR_LUT_CONTROL       0x0D40u
#define GAPU_DCN_REG_CM0_GAMCOR_RAMB_END_CNTL1_B  0x0D6Du
#define GAPU_DCN_REG_CM0_GAMCOR_RAMB_REGION_0_1   0x0D76u

/* DP AUX0 / AUX1 (stride 0x1C dwords, DMU seg2) */
#define GAPU_DCN_AUX_STRIDE                       0x001Cu
#define GAPU_DCN_REG_DP_AUX0_CONTROL              0x1F50u
#define GAPU_DCN_REG_DP_AUX0_SW_CONTROL           0x1F51u
#define GAPU_DCN_REG_DP_AUX0_INTERRUPT_CONTROL    0x1F53u
#define GAPU_DCN_REG_DP_AUX0_SW_STATUS            0x1F54u
#define GAPU_DCN_REG_DP_AUX0_SW_DATA              0x1F56u

#define GAPU_DCN_AUX_SW_GO_MASK                   0x00000001u
#define GAPU_DCN_AUX_SW_WR_BYTES_SHIFT            16u
#define GAPU_DCN_AUX_SW_DONE_MASK                 0x00000001u
#define GAPU_DCN_AUX_SW_RX_TIMEOUT_MASK           0x00000080u
#define GAPU_DCN_AUX_SW_HPD_DISCON_MASK           0x00000200u
#define GAPU_DCN_AUX_SW_DATA_RW_MASK              0x00000001u
#define GAPU_DCN_AUX_SW_DATA_SHIFT                8u
#define GAPU_DCN_AUX_SW_DATA_INDEX_SHIFT          16u

/* DC I2C DDC engine (DMU seg2) */
#define GAPU_DCN_REG_DC_I2C_CONTROL               0x1E98u
#define GAPU_DCN_REG_DC_I2C_SW_STATUS             0x1E9Bu
#define GAPU_DCN_REG_DC_I2C_TRANSACTION0          0x1EAEu
#define GAPU_DCN_REG_DC_I2C_DATA                  0x1EB2u

#define GAPU_DCN_I2C_GO_MASK                      0x00000001u
#define GAPU_DCN_I2C_SOFT_RESET_MASK              0x00000002u
#define GAPU_DCN_I2C_SW_STATUS_RESET_MASK         0x00000008u
#define GAPU_DCN_I2C_SW_DONE_MASK                 0x00000004u
#define GAPU_DCN_I2C_SW_ABORTED_MASK              0x00000010u
#define GAPU_DCN_I2C_SW_TIMEOUT_MASK              0x00000020u
#define GAPU_DCN_I2C_SW_STOPPED_NACK_MASK         0x00000100u

/* HPD0 / HPD1 (stride 0x08 dwords, DMU seg2; verified in dcn_3_1_5/3_1_6_offset.h) */
#define GAPU_DCN_HPD_STRIDE                       0x0008u
#define GAPU_DCN_HPD_MAX_PINS                     6u
#define GAPU_DCN_REG_HPD_INTERRUPT_DEST           0x0161u
#define GAPU_DCN_REG_HPD0_INT_STATUS              0x1F14u
#define GAPU_DCN_REG_HPD0_INT_CONTROL             0x1F15u
#define GAPU_DCN_REG_HPD0_CONTROL                 0x1F16u

/* HPD0..5 DC_HPD_INT_STATUS bitfields (dcn_3_1_5/3_1_6_sh_mask.h) */
#define GAPU_DCN_HPD_INT_STATUS_MASK              0x00000001u
#define GAPU_DCN_HPD_SENSE_MASK                   0x00000002u
#define GAPU_DCN_HPD_SENSE_DELAYED_MASK           0x00000010u
#define GAPU_DCN_HPD_RX_INT_STATUS_MASK           0x00000100u

/* HPD0..5 DC_HPD_INT_CONTROL bitfields */
#define GAPU_DCN_HPD_INT_ACK_MASK                 0x00000001u
#define GAPU_DCN_HPD_INT_POLARITY_MASK            0x00000100u
#define GAPU_DCN_HPD_INT_EN_MASK                  0x00010000u
#define GAPU_DCN_HPD_RX_INT_ACK_MASK              0x00100000u
#define GAPU_DCN_HPD_RX_INT_EN_MASK               0x01000000u

/* HPD0..5 DC_HPD_CONTROL bitfields */
#define GAPU_DCN_HPD_CONTROL_EN_MASK              0x10000000u

/* IH 5.2 DCN 3.1.5 / 3.1.6 HPD IV identifiers (MIT irqsrcs_dcn_1_0.h) */
#define GAPU_DCN_IH_CLIENT_DCE                    0x04u
#define GAPU_DCN_IH_SRC_DC_HPD                    0x09u /* DCN_1_0__SRCID__DC_HPD1_INT (ctx 0..5 HPD, 6..11 RX) */
#define GAPU_DCN_IH_SRC_DC_HPD_LEGACY             0x2Au /* Legacy DCE HPD src_id compat */

/* DMCUB Region3 CW0..7, Region4, Inbox1/Outbox1 & Scratch Mailbox (DMU seg2; dcn_3_1_5/3_1_6) */
#define GAPU_DCN_DMCUB_CW_COUNT                   8u
#define GAPU_DCN_REG_DMCUB_REGION4_OFFSET         0x0196u
#define GAPU_DCN_REG_DMCUB_REGION4_OFFSET_HIGH    0x0197u
#define GAPU_DCN_REG_DMCUB_REGION4_TOP_ADDRESS    0x01A1u
#define GAPU_DCN_REG_DMCUB_REGION3_CW0_BASE       0x01A5u /* +cw (0..7) */
#define GAPU_DCN_REG_DMCUB_REGION3_CW0_TOP        0x01ADu /* +cw (0..7) */
#define GAPU_DCN_REG_DMCUB_REGION3_CW0_OFFSET     0x01B5u /* +cw*2 (0..7) */
#define GAPU_DCN_REG_DMCUB_REGION3_CW0_OFFSET_HI  0x01B6u /* +cw*2 (0..7) */
#define GAPU_DCN_REG_DMCUB_INBOX1_BASE            0x01D4u
#define GAPU_DCN_REG_DMCUB_INBOX1_SIZE            0x01D5u
#define GAPU_DCN_REG_DMCUB_INBOX1_WPTR            0x01D6u
#define GAPU_DCN_REG_DMCUB_INBOX1_RPTR            0x01D7u
#define GAPU_DCN_REG_DMCUB_OUTBOX1_BASE           0x01DCu
#define GAPU_DCN_REG_DMCUB_OUTBOX1_SIZE           0x01DDu
#define GAPU_DCN_REG_DMCUB_OUTBOX1_WPTR           0x01DEu
#define GAPU_DCN_REG_DMCUB_OUTBOX1_RPTR           0x01DFu
#define GAPU_DCN_REG_DMCUB_SCRATCH0               0x01E3u
#define GAPU_DCN_REG_DMCUB_SCRATCH1               0x01E4u
#define GAPU_DCN_REG_DMCUB_SCRATCH7               0x01EAu
#define GAPU_DCN_REG_DMCUB_SCRATCH14              0x01F1u
#define GAPU_DCN_REG_DMCUB_SCRATCH15              0x01F2u
#define GAPU_DCN_REG_DMCUB_CNTL                   0x01F6u
#define GAPU_DCN_REG_DMCUB_CNTL2                  0x0200u

/* Verified dcn_3_1_5/3_1_6_sh_mask.h DMCUB bitfields */
#define GAPU_DCN_DMCUB_CNTL_ENABLE_MASK           0x00010000u /* bit 16: DMCUB_ENABLE */
#define GAPU_DCN_DMCUB_CNTL2_SOFT_RESET_MASK      0x00000001u /* bit 0:  DMCUB_SOFT_RESET */
#define GAPU_DCN_DMCUB_BOOT_DAL_FW_MASK           0x00000001u
#define GAPU_DCN_DMCUB_BOOT_MAILBOX_RDY_MASK      0x00000002u
#define GAPU_DCN_DMCUB_CW_ADDR_MASK               0x1FFFFFFFu
#define GAPU_DCN_DMCUB_CW_ENABLE_MASK             0x80000000u
#define GAPU_DCN_DMCUB_CW_OFFSET_LO_MASK          0xFFFFFF00u
#define GAPU_DCN_DMCUB_CW_OFFSET_HI_MASK          0x0000FFFFu
#define GAPU_DCN_DMCUB_REGION3_PREFIX             0x60000000u
#define GAPU_DCN_DMCUB_REGION4_PREFIX             0x80000000u
#define GAPU_DCN_DMCUB_REGION_PREFIX_MASK         0xE0000000u
#define GAPU_DCN_DMCUB_INBOX1_MAX_SIZE            65536u

/* eDP Backlight PWM (PWRSEQ0/1_BL_PWM_*, stride 0x6C dwords, DMU seg2) */
#define GAPU_DCN_BL_STRIDE                        0x006Cu
#define GAPU_DCN_REG_BL0_PWM_CNTL                 0x2F19u
#define GAPU_DCN_REG_BL0_PWM_CNTL2                0x2F1Au
#define GAPU_DCN_REG_BL0_PWM_PERIOD_CNTL          0x2F1Bu
#define GAPU_DCN_REG_BL0_PWM_GRP1_REG_LOCK        0x2F1Cu
#define GAPU_DCN_BL_PWM_EN_MASK                   0x80000000u
#define GAPU_DCN_BL_PWM_FRAC_EN_MASK              0x40000000u

/* DIG / DP front-end & DPHY (stride 0x100 dwords, DMU seg2) */
#define GAPU_DCN_DIG_STRIDE                       0x0100u
#define GAPU_DCN_REG_DIG0_FE_CNTL                 0x208Bu
#define GAPU_DCN_REG_DIG0_BE_CNTL                 0x20B0u
#define GAPU_DCN_REG_DP0_VID_STREAM_CNTL          0x210Cu
#define GAPU_DCN_REG_DP0_DPHY_CNTL                0x2117u
#define GAPU_DCN_REG_DP0_DPHY_TRAINING_PAT_SEL    0x2118u

/* DSC0 / DSC1 (stride 0x5C dwords, DMU seg2) */
#define GAPU_DCN_DSC_STRIDE                       0x005Cu
#define GAPU_DCN_REG_DSC_TOP0_CONTROL             0x3000u
#define GAPU_DCN_REG_DSCC0_PPS_CONFIG0            0x300Eu
#define GAPU_DCN_DSC_PPS_REG_COUNT                23u
#define GAPU_DCN_DSC_TOP_CLOCK_EN_MASK            0x00000001u

/* Azalia / HDAU Endpoint 0/1 (stride 0x06 dwords, DMU seg2) */
#define GAPU_DCN_AZ_STRIDE                        0x0006u
#define GAPU_DCN_REG_AZ_EP0_INDEX                 0x0386u
#define GAPU_DCN_REG_AZ_EP0_DATA                  0x0387u
#define GAPU_DCN_AZ_IX_CHANNEL_SPEAKER            0x0025u
#define GAPU_DCN_AZ_IX_AUDIO_DESC0                0x0028u
#define GAPU_DCN_AZ_IX_SINK_INFO0                 0x003Au
#define GAPU_DCN_AZ_IX_HOT_PLUG_CTRL              0x0054u

/* HDMI 2.1 FRL / HPO (DMU seg3) */
#define GAPU_DCN_REG_HDMI_FRL_ENC_CONFIG          0x0965u
#define GAPU_DCN_REG_HDMI_FRL_ENC_CONFIG2         0x0966u
#define GAPU_DCN_REG_HPO_TOP_CLOCK_CONTROL        0x0E43u
#define GAPU_DCN_REG_HPO_TOP_HW_CONTROL           0x0E4Au

/* Register offset helpers */
bool gapu_dcn_reg_byte_offset(uint32_t dmu_seg2_base,
                              uint32_t reg_dword_offset,
                              uint32_t *out_byte_offset);
uint32_t gapu_dcn_otg_reg(uint32_t head, uint32_t otg0_off);
uint32_t gapu_dcn_hubp_reg(uint32_t head, uint32_t hubp0_off);
uint32_t gapu_dcn_dpp_reg(uint32_t head, uint32_t dpp0_off);
uint32_t gapu_dcn_aux_reg(uint32_t head, uint32_t aux0_off);
uint32_t gapu_dcn_hpd_reg(uint32_t head);
uint32_t gapu_dcn_hpd_ctrl_reg(uint32_t head);
uint32_t gapu_dcn_hpd_pin_ctrl_reg(uint32_t head);
uint32_t gapu_dcn_dmcub_cw_base_reg(uint32_t cw);
uint32_t gapu_dcn_dmcub_cw_top_reg(uint32_t cw);
uint32_t gapu_dcn_dmcub_cw_offset_reg(uint32_t cw);
uint32_t gapu_dcn_dmcub_cw_offset_hi_reg(uint32_t cw);
uint32_t gapu_dcn_bl_reg(uint32_t head, uint32_t bl0_off);
uint32_t gapu_dcn_dig_reg(uint32_t head, uint32_t dig0_off);
uint32_t gapu_dcn_dsc_reg(uint32_t head, uint32_t dsc0_off);
uint32_t gapu_dcn_az_reg(uint32_t head, uint32_t az0_off);

/* ---- HUBP primary surface & tiling ---- */
typedef enum {
    GAPU_DCN_TILE_LINEAR   = 0,
    GAPU_DCN_TILE_SW_64KB_S = 9, /* DCN 3.1.x SW_64KB_S */
} gapu_dcn_tiling_t;

typedef struct {
    uint32_t addr_lo;
    uint32_t addr_hi;
    uint32_t aligned_bytes_per_row;
    uint32_t pitch_reg;
    uint32_t surface_config_reg;
    uint32_t tiling_config_reg;
    uint32_t viewport_start_reg;
    uint32_t viewport_dim_reg;
    uint64_t surface_bytes;
} gapu_dcn_hubp_surface_t;

bool gapu_dcn_calc_hubp_surface(uint64_t                 mc_addr,
                                uint32_t                 width,
                                uint32_t                 height,
                                uint32_t                 bpp,
                                uint32_t                 pixel_format,
                                gapu_dcn_tiling_t        tiling,
                                uint32_t                 bytes_per_row,
                                gapu_dcn_hubp_surface_t *out);

bool gapu_dcn_is_mc_addr_in_lower_uma(uint64_t mc_addr,
                                      uint64_t surface_bytes,
                                      uint64_t uma_mc_base,
                                      uint64_t real_uma_bytes);

/* ---- DPP hardware scaler ---- */
typedef struct {
    bool     bypass;
    uint32_t scl_mode_reg;
    uint32_t tap_control_reg;
    uint32_t horz_ratio_reg;
    uint32_t vert_ratio_reg;
    uint32_t horz_init_reg;
    uint32_t vert_init_reg;
    uint32_t recout_start_reg;
    uint32_t recout_size_reg;
    uint32_t mpc_size_reg;
} gapu_dcn_dpp_scaler_t;

bool gapu_dcn_calc_dpp_scaler(uint32_t               src_w,
                              uint32_t               src_h,
                              uint32_t               dst_w,
                              uint32_t               dst_h,
                              bool                   preserve_aspect,
                              gapu_dcn_dpp_scaler_t *out);

bool gapu_dcn_can_use_dpp_scaling(uint32_t src_w,
                                  uint32_t src_h,
                                  uint32_t src_hz,
                                  uint32_t otg_w,
                                  uint32_t otg_h,
                                  uint32_t otg_hz);

/* ---- OTG CRTC timing ---- */
typedef struct {
    uint32_t h_active;
    uint32_t h_front_porch;
    uint32_t h_sync_width;
    uint32_t h_back_porch;
    uint32_t v_active;
    uint32_t v_front_porch;
    uint32_t v_sync_width;
    uint32_t v_back_porch;
    uint32_t pixel_clock_khz;
    uint32_t refresh_hz;
    bool     h_sync_positive;
    bool     v_sync_positive;
} gapu_dcn_timing_t;

typedef struct {
    uint32_t h_total_reg;
    uint32_t h_blank_start_end_reg;
    uint32_t h_sync_a_reg;
    uint32_t h_sync_a_cntl_reg;
    uint32_t v_total_reg;
    uint32_t v_blank_start_end_reg;
    uint32_t v_sync_a_reg;
    uint32_t v_sync_a_cntl_reg;
    uint32_t v_int0_pos_reg;
} gapu_dcn_otg_regs_t;

bool gapu_dcn_calc_otg_timing(const gapu_dcn_timing_t *timing,
                              gapu_dcn_otg_regs_t     *out_regs);

bool gapu_dcn_decode_otg_timing(const gapu_dcn_otg_regs_t *regs,
                                gapu_dcn_timing_t         *out_timing);

/* ---- Real MIT dmub_cmd.h VBIOS wire encoding & DMCUB CW translation ---- */
#define GAPU_DMUB_CMD_SIZE_BYTES                      64u
#define GAPU_DMUB_CMD_HEADER_BYTES                    4u
#define GAPU_DMUB_CMD_MAX_PAYLOAD_BYTES               60u

/*
 * Real MIT Linux dmub_cmd.h command type & VBIOS subtype ABI:
 *   DMUB_CMD__VBIOS = 128 (note: 66 is DMUB_CMD__ABM in upstream dmub_cmd.h)
 *   enum dmub_cmd_vbios_type:
 *     0 = DIGX_ENCODER_CONTROL, 1 = DIG1_TRANSMITTER_CONTROL,
 *     2 = SET_PIXEL_CLOCK, 3 = ENABLE_DISP_POWER_GATING,
 *     15 = LVTMA_CONTROL, 28 = DOMAIN_CONTROL.
 */
#define GAPU_DMUB_CMD_TYPE_VBIOS                      128u
#define GAPU_DMUB_VBIOS_DIGX_ENCODER_CONTROL          0u
#define GAPU_DMUB_VBIOS_DIG1_TRANSMITTER_CONTROL      1u
#define GAPU_DMUB_VBIOS_SET_PIXEL_CLOCK               2u
#define GAPU_DMUB_VBIOS_ENABLE_DISP_POWER_GATING      3u
#define GAPU_DMUB_VBIOS_LVTMA_CONTROL                 15u
#define GAPU_DMUB_VBIOS_DOMAIN_CONTROL                28u

/* dmub_cmd_header byte 2 flags */
#define GAPU_DMUB_HDR_FLAG_RET_STATUS                 0x01u
#define GAPU_DMUB_HDR_FLAG_MULTI_CMD_PENDING          0x02u
#define GAPU_DMUB_HDR_FLAG_IS_REG_BASED               0x04u

/* AtomBIOS set_pixel_clock_parameter_v1_7 encoder modes (atomfirmware.h) */
#define GAPU_ATOM_ENCODER_MODE_DP                     0u
#define GAPU_ATOM_ENCODER_MODE_DVI                    2u
#define GAPU_ATOM_ENCODER_MODE_HDMI                   3u
#define GAPU_ATOM_ENCODER_MODE_DP_MST                 5u

/* AtomBIOS set_pixel_clock_parameter_v1_7 deep_color_ratio */
#define GAPU_ATOM_PCLK_V7_DC_RATIO_DIS                0u /* 8 bpc */
#define GAPU_ATOM_PCLK_V7_DC_RATIO_5_4                1u /* 10 bpc */
#define GAPU_ATOM_PCLK_V7_DC_RATIO_3_2                2u /* 12 bpc */
#define GAPU_ATOM_PCLK_V7_DC_RATIO_2_1                3u /* 16 bpc */

/* AtomBIOS set_pixel_clock_parameter_v1_7 miscinfo flags */
#define GAPU_ATOM_PCLK_V7_MISC_FORCE_PROG_PPLL        0x01u
#define GAPU_ATOM_PCLK_V7_MISC_PROG_PHYPLL            0x02u
#define GAPU_ATOM_PCLK_V7_MISC_YUV420_MODE            0x04u
#define GAPU_ATOM_PCLK_V7_MISC_DVI_DUALLINK_EN        0x08u
#define GAPU_ATOM_PCLK_V7_MISC_ATOMIC_UPDATE          0x40u
#define GAPU_ATOM_PCLK_V7_MISC_FORCE_SS_DIS           0x80u

/* Exact 4-byte MIT dmub_cmd_header wire layout (little-endian). */
typedef struct __attribute__((packed)) {
    uint8_t type;          /* byte 0: enum dmub_cmd_type (DMUB_CMD__VBIOS = 128) */
    uint8_t sub_type;      /* byte 1: enum dmub_cmd_vbios_type (SET_PIXEL_CLOCK = 2) */
    uint8_t flags;         /* byte 2: bit0=ret_status, bit1=multi_cmd_pending, bit2=is_reg_based */
    uint8_t payload_bytes; /* byte 3: bits[5:0]=payload size excluding 4B header (<= 60) */
} gapu_dmub_cmd_header_t;

/* Exact 16-byte MIT atomfirmware.h set_pixel_clock_parameter_v1_7 payload. */
typedef struct __attribute__((packed)) {
    uint32_t pixclk_100hz;     /* Target pixel clock in units of 100 Hz (khz * 10) */
    uint8_t  pll_id;           /* ATOM_PPLL0 / ATOM_PHY_PLL0..n */
    uint8_t  encoder_obj_id;   /* ASIC encoder object id */
    uint8_t  encoder_mode;     /* GAPU_ATOM_ENCODER_MODE_* */
    uint8_t  misc_info;        /* GAPU_ATOM_PCLK_V7_MISC_* */
    uint8_t  crtc_id;          /* OTG/CRTC instance (0..1) */
    uint8_t  deep_color_ratio; /* GAPU_ATOM_PCLK_V7_DC_RATIO_* */
    uint8_t  reserved1[2];
    uint32_t reserved2;
} gapu_atom_set_pixel_clock_v1_7_t;

typedef struct __attribute__((packed)) {
    gapu_dmub_cmd_header_t           header;
    gapu_atom_set_pixel_clock_v1_7_t set_pixel_clock;
    uint8_t                          pad[GAPU_DMUB_CMD_SIZE_BYTES -
                                         sizeof(gapu_dmub_cmd_header_t) -
                                         sizeof(gapu_atom_set_pixel_clock_v1_7_t)];
} gapu_dmub_rb_cmd_set_pixel_clock_t;

typedef union {
    gapu_dmub_rb_cmd_set_pixel_clock_t vbios_pclk;
    uint8_t                            bytes[GAPU_DMUB_CMD_SIZE_BYTES];
    uint32_t                           dwords[GAPU_DMUB_CMD_SIZE_BYTES / 4u];
} gapu_dmcub_cmd_t;

#ifdef __cplusplus
static_assert(sizeof(gapu_dmub_cmd_header_t) == 4u,
              "gapu_dmub_cmd_header_t must be 4 bytes");
static_assert(sizeof(gapu_atom_set_pixel_clock_v1_7_t) == 16u,
              "gapu_atom_set_pixel_clock_v1_7_t must be 16 bytes");
static_assert(sizeof(gapu_dmub_rb_cmd_set_pixel_clock_t) == 64u,
              "gapu_dmub_rb_cmd_set_pixel_clock_t must be 64 bytes");
static_assert(sizeof(gapu_dmcub_cmd_t) == 64u,
              "gapu_dmcub_cmd_t must be 64 bytes");
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(gapu_dmub_cmd_header_t) == 4u,
               "gapu_dmub_cmd_header_t must be 4 bytes");
_Static_assert(sizeof(gapu_atom_set_pixel_clock_v1_7_t) == 16u,
               "gapu_atom_set_pixel_clock_v1_7_t must be 16 bytes");
_Static_assert(sizeof(gapu_dmub_rb_cmd_set_pixel_clock_t) == 64u,
               "gapu_dmub_rb_cmd_set_pixel_clock_t must be 64 bytes");
_Static_assert(sizeof(gapu_dmcub_cmd_t) == 64u,
               "gapu_dmcub_cmd_t must be 64 bytes");
#endif

typedef struct {
    uint32_t base_address; /* regDMCUB_REGION3_CWn_BASE_ADDRESS */
    uint32_t top_address;  /* regDMCUB_REGION3_CWn_TOP_ADDRESS (bit31 = ENABLE) */
    uint32_t offset_lo;    /* regDMCUB_REGION3_CWn_OFFSET */
    uint32_t offset_hi;    /* regDMCUB_REGION3_CWn_OFFSET_HIGH */
} gapu_dmcub_cw_regs_t;

typedef struct {
    uint32_t             cntl;           /* regDMCUB_CNTL */
    uint32_t             cntl2;          /* regDMCUB_CNTL2 */
    uint32_t             scratch0;       /* regDMCUB_SCRATCH0 */
    uint32_t             inbox1_base;    /* regDMCUB_INBOX1_BASE_ADDRESS */
    uint32_t             inbox1_size;    /* regDMCUB_INBOX1_SIZE */
    uint32_t             inbox1_wptr;    /* regDMCUB_INBOX1_WPTR */
    uint32_t             inbox1_rptr;    /* regDMCUB_INBOX1_RPTR */
    gapu_dmcub_cw_regs_t cw[GAPU_DCN_DMCUB_CW_COUNT];
    uint32_t             region4_top;    /* regDMCUB_REGION4_TOP_ADDRESS */
    uint32_t             region4_off_lo; /* regDMCUB_REGION4_OFFSET */
    uint32_t             region4_off_hi; /* regDMCUB_REGION4_OFFSET_HIGH */
} gapu_dmcub_hw_state_t;

typedef struct {
    bool     valid;
    bool     mapped_via_region4;
    uint8_t  cw_index;      /* 0..7 if Region 3 CW, 0xFF if Region 4 */
    uint64_t inbox1_mc_base;
    uint32_t inbox1_size;
    uint32_t inbox1_wptr;
    uint32_t inbox1_rptr;
} gapu_dmcub_inbox1_info_t;

typedef struct {
    uint32_t pixel_clock_10khz;
    uint8_t  crtc_id;
    uint8_t  bpc;
    uint8_t  encoder_mode; /* 0=DP, 1=HDMI, 2=eDP */
    uint8_t  flags;
    uint16_t h_total;
    uint16_t h_disp;
    uint16_t h_sync_start;
    uint16_t h_sync_width;
    uint16_t v_total;
    uint16_t v_disp;
    uint16_t v_sync_start;
    uint16_t v_sync_width;
} gapu_atombios_crtc_params_t;

bool gapu_dcn_build_dmcub_pclk_cmd(uint8_t           crtc_id,
                                   uint8_t           pll_id,
                                   uint8_t           encoder_obj_id,
                                   uint8_t           encoder_mode,
                                   uint32_t          pixel_clock_khz,
                                   uint8_t           bpc,
                                   uint8_t           misc_info,
                                   gapu_dmcub_cmd_t *out_cmd);

bool gapu_dcn_dmcub_translate_cw_to_mc(const gapu_dmcub_cw_regs_t cw[GAPU_DCN_DMCUB_CW_COUNT],
                                       uint32_t                   dmcub_addr,
                                       uint32_t                   span_bytes,
                                       uint64_t                  *out_mc_addr,
                                       uint8_t                   *out_cw_index);

bool gapu_dcn_dmcub_validate_inbox1(const gapu_dmcub_hw_state_t *hw,
                                    uint64_t                     uma_mc_base,
                                    uint64_t                     real_uma_bytes,
                                    gapu_dmcub_inbox1_info_t    *out_info);

uint32_t gapu_dcn_dmcub_next_wptr(uint32_t wptr, uint32_t inbox1_size);

bool gapu_dcn_build_atombios_crtc_params(uint8_t                      otg_inst,
                                         const gapu_dcn_timing_t     *timing,
                                         uint8_t                      bpc,
                                         uint8_t                      encoder_mode,
                                         gapu_atombios_crtc_params_t *out_params);

/* ---- DCN 3.1.5 / 3.1.6 HPD status, ack, IV decode & debounce helpers ---- */
#define GAPU_DCN_HPD_DEBOUNCE_MS_DEFAULT 100u

typedef struct {
    bool valid;         /* false on 0xFFFFFFFF dead bus */
    bool int_pending;   /* bit 0: DC_HPD_INT_STATUS */
    bool sense;         /* bit 1: DC_HPD_SENSE */
    bool sense_delayed; /* bit 4: DC_HPD_SENSE_DELAYED */
    bool rx_pending;    /* bit 8: DC_HPD_RX_INT_STATUS */
    bool connected;     /* true when sink HPD sense is asserted */
} gapu_dcn_hpd_status_t;

typedef struct {
    bool     initialized;
    bool     committed_connected;
    bool     pending;
    bool     pending_connected;
    bool     pending_rx;
    uint64_t deadline_ms;
    uint32_t debounce_ms;
    uint32_t irq_count;
} gapu_dcn_hpd_debounce_t;

bool gapu_dcn_hpd_parse_status(uint32_t raw_status, gapu_dcn_hpd_status_t *out);

uint32_t gapu_dcn_hpd_ack_control_value(uint32_t cur_ctrl,
                                        bool     ack_hpd,
                                        bool     ack_rx,
                                        bool     current_connected);

bool gapu_dcn_hpd_decode_iv(uint8_t   client_id,
                            uint8_t   src_id,
                            uint32_t  src_data0,
                            uint32_t *out_hpd_idx,
                            bool     *out_is_rx);

void gapu_dcn_hpd_debounce_init(gapu_dcn_hpd_debounce_t *st,
                                bool                     initial_connected,
                                uint32_t                 debounce_ms);

uint32_t gapu_dcn_hpd_debounce_on_irq(gapu_dcn_hpd_debounce_t *st,
                                      bool                     sense_high,
                                      bool                     is_rx_pulse,
                                      uint64_t                 now_ms);

bool gapu_dcn_hpd_debounce_complete(gapu_dcn_hpd_debounce_t *st,
                                    bool                     sense_high,
                                    uint64_t                 now_ms,
                                    bool                    *out_connected,
                                    bool                    *out_is_rx_only);

/* ---- 10-bit 256-entry Gamma LUT encoder ---- */
typedef struct {
    uint16_t r[GAPU_DCN_GAMMA_ENTRIES]; /* 10-bit [0..1023] */
    uint16_t g[GAPU_DCN_GAMMA_ENTRIES];
    uint16_t b[GAPU_DCN_GAMMA_ENTRIES];
    uint32_t hw_r[GAPU_DCN_GAMMA_ENTRIES]; /* 18-bit CM_GAMCOR_LUT_DATA encoded words */
    uint32_t hw_g[GAPU_DCN_GAMMA_ENTRIES];
    uint32_t hw_b[GAPU_DCN_GAMMA_ENTRIES];
} gapu_dcn_gamma_lut_t;

bool gapu_dcn_encode_gamma_lut(uint32_t              channel_count,
                               uint32_t              data_count,
                               uint32_t              data_width,
                               const void           *data,
                               gapu_dcn_gamma_lut_t *out_lut);

/* ---- eDP PWM Backlight converter ---- */
typedef struct {
    uint32_t period_cntl_reg;
    uint32_t pwm_cntl_reg;
    uint16_t period_val;
    uint16_t active_val;
} gapu_dcn_pwm_regs_t;

bool gapu_dcn_calc_pwm_backlight(uint32_t             level_0_1024,
                                 uint32_t             pwm_freq_hz,
                                 uint32_t             refclk_hz,
                                 gapu_dcn_pwm_regs_t *out_regs);

uint32_t gapu_dcn_decode_pwm_level(uint32_t period_cntl_reg,
                                   uint32_t pwm_cntl_reg);

/* ---- Full EDID 1.4 + CEA-861 + DisplayID 1.3 parser & mode ladder ---- */
typedef struct {
    uint32_t          mode_id;
    gapu_dcn_timing_t timing;
    bool              hidpi;
    bool              is_native;
    uint32_t          nominal_width;
    uint32_t          nominal_height;
} gapu_dcn_mode_entry_t;

typedef struct {
    uint8_t format_code;   /* Bits [6:3] of byte 0 (1=LPCM, 2=AC3, ...) */
    uint8_t max_channels;  /* 1..8 */
    uint8_t sample_rates;  /* Byte 1 bits [6:0] */
    uint8_t byte2;         /* Bit depths (LPCM) or max bitrate / profile */
    uint8_t raw[3];
} gapu_cea_sad_t;

typedef struct {
    bool                  valid;
    uint16_t              manufacturer_id;
    uint16_t              product_code;
    uint32_t              serial_number;
    uint8_t               bpc;
    uint8_t               digital_interface; /* 0=undef, 1=DVI, 2=HDMIa, 3=HDMIb, 5=DP */
    bool                  is_hdmi;
    bool                  is_dp;
    uint8_t               max_frl_rate;      /* HDMI Forum VSDB 0..6 */
    bool                  dsc_1p2_supported;
    uint32_t              max_tmds_mhz;
    uint32_t              image_width_mm;
    uint32_t              image_height_mm;
    uint8_t               min_v_hz;
    uint8_t               max_v_hz;
    char                  monitor_name[14];
    uint8_t               speaker_alloc;
    uint8_t               sad_count;
    gapu_cea_sad_t        sads[GAPU_DCN_MAX_CEA_SADS];
    uint32_t              mode_count;
    gapu_dcn_mode_entry_t modes[GAPU_DCN_MAX_MODES];
} gapu_dcn_edid_info_t;

bool gapu_dcn_parse_edid(const uint8_t        *edid,
                         size_t                len,
                         gapu_dcn_edid_info_t *out_info);

/* Build a fallback single-mode ladder from live GOP OTG timing when EDID is absent. */
bool gapu_dcn_build_fallback_ladder(const gapu_dcn_timing_t *gop_timing,
                                    gapu_dcn_edid_info_t    *out_info);

#ifdef __cplusplus
}
#endif

#endif /* GARNETAPU_DCN_H */
