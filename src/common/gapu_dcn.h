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

/* HPD0 / HPD1 (stride 0x08 dwords, DMU seg2) */
#define GAPU_DCN_HPD_STRIDE                       0x0008u
#define GAPU_DCN_REG_HPD0_INT_STATUS              0x1F14u
#define GAPU_DCN_HPD_SENSE_MASK                   0x00000002u

/* DMCUB Inbox1 / Outbox1 & Scratch Mailbox (DMU seg2) */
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

#define GAPU_DCN_DMCUB_CNTL_ENABLE_MASK           0x00000001u
#define GAPU_DCN_DMCUB_CNTL2_SOFT_RESET_MASK      0x00000001u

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

/* ---- DMCUB & AtomBIOS pixel-clock / CRTC command descriptors ---- */
#define GAPU_DMUB_CMD_SIZE_BYTES         64u
#define GAPU_DMUB_CMD_TYPE_VBIOS         66u
#define GAPU_DMUB_SUB_SET_PIXEL_CLOCK    1u
#define GAPU_DMUB_SUB_SET_CRTC_TIMING    2u

typedef struct {
    uint8_t bytes[GAPU_DMUB_CMD_SIZE_BYTES];
} gapu_dmcub_cmd_t;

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

bool gapu_dcn_build_dmcub_pclk_cmd(uint8_t                  otg_inst,
                                   uint32_t                 pixel_clock_khz,
                                   uint8_t                  bpc,
                                   uint8_t                  encoder_mode,
                                   uint8_t                  seq_num,
                                   gapu_dmcub_cmd_t        *out_cmd);

bool gapu_dcn_build_dmcub_crtc_cmd(uint8_t                  otg_inst,
                                   const gapu_dcn_timing_t *timing,
                                   uint8_t                  seq_num,
                                   gapu_dmcub_cmd_t        *out_cmd);

bool gapu_dcn_build_atombios_crtc_params(uint8_t                      otg_inst,
                                         const gapu_dcn_timing_t     *timing,
                                         uint8_t                      bpc,
                                         uint8_t                      encoder_mode,
                                         gapu_atombios_crtc_params_t *out_params);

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
