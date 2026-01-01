/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * DisplayPort / eDP sink register (DPCD) addresses and bits used by the panel service: public
 * standard names (VESA DisplayPort 1.2, eDP 1.4; spec/edp/link_training.md cites the rows), and the
 * stream attribute units of the source side (Mvid / Nvid, transfer unit).
 */
#ifndef SILMA_LIB_DPCD_H
#define SILMA_LIB_DPCD_H

/* ---- addresses (20 bit; split into the three AUX request bytes by DPCD_ADDR_*) */
#define DPCD_RX_CAP_BASE            0x0000u
#define DPCD_MAX_LINK_RATE          0x0001u
#define DPCD_MAX_LANE_COUNT         0x0002u
#define DPCD_MAX_DOWNSPREAD         0x0003u
#define DPCD_DOWN_STREAM_PORT_COUNT 0x0007u
#define DPCD_EDP_CONFIGURATION_CAP  0x000Du
#define DPCD_LINK_BW_SET            0x0100u
#define DPCD_LANE_COUNT_SET         0x0101u
#define DPCD_TRAINING_PATTERN_SET   0x0102u
#define DPCD_TRAINING_LANE0_SET     0x0103u
#define DPCD_DOWNSPREAD_CTRL        0x0107u
#define DPCD_EDP_CONFIGURATION_SET  0x010Au
#define DPCD_SINK_COUNT             0x0200u
#define DPCD_LANE0_1_STATUS         0x0202u
#define DPCD_LANE23_STATUS          0x0203u
#define DPCD_ALIGN_STATUS           0x0204u
#define DPCD_SINK_STATUS            0x0205u
#define DPCD_ADJUST_REQUEST_LANE0_1 0x0206u
#define DPCD_TRAINING_AUX_RD        0x000Eu
#define DPCD_SET_POWER              0x0600u
#define DPCD_EDP_REV                0x0700u /* the panel's eDP version */
#define DPCD_EXT_REV                0x2200u /* the extended capabilities */
#define DPCD_EXT_TRAINING_AUX_RD    0x220Eu
#define DPCD_FEATURES               0x2210u
#define DPCD_ADDR_HI_MAX            0x0Fu /* bits 19:16 of a 20-bit address */
#define DPCD_ADDR_HI(a)             ((uint8_t)((uint32_t)(a) >> 16))
#define DPCD_ADDR_MID(a)            ((uint8_t)((uint16_t)(a) >> 8))
#define DPCD_ADDR_LO(a)             ((uint8_t)(a))

/* ---- block lengths read by the panel service */
#define DPCD_RX_CAP_LEN      16u /* receiver capability 0x000-0x00F */
#define DPCD_STATUS_LEN      8u  /* 0x200-0x207 */
#define DPCD_LT_STATUS_LEN   6u  /* 0x202-0x207: lane status, align, adjust requests */
#define DPCD_LINK_STATUS_LEN 3u  /* 0x202-0x204: lane status, align */
#define DPCD_ADJ_REQ_OFS     (DPCD_ADJUST_REQUEST_LANE0_1 - DPCD_LANE0_1_STATUS)

/* ---- receiver capability bits */
#define DPCD_MAX_LANE_COUNT_M       0x1Fu /* 0x002 bits 4:0 */
#define DPCD_ENHANCED_FRAME_CAP     0x80u /* 0x002 bit 7 */
#define DPCD_MAX_DOWNSPREAD_05      0x01u /* 0x003 bit 0: up to 0.5 % down-spread */
#define DPCD_MSA_TIMING_PAR_IGNORED 0x40u /* 0x007 bit 6 */
#define DPCD_OUI_SUPPORT            0x80u /* 0x007 bit 7 */
#define DPCD_EXT_CAP_PRESENT        0x80u /* 0x00E bit 7: 0x2200-0x22FF count (DP 1.4) */
#define DPCD_REV_1_2                0x12u
#define DPCD_REV_1_4                0x14u
#define DPCD_FEATURE_VSC_COLOUR     0x08u /* 0x2210 bit 3: colour format in the VSC packet */
#define DPCD_EDP_ASSR_CAP           0x01u /* 0x00D bit 0: alternate scrambler reset capable */
#define DPCD_EDP_FRAMING_CHANGE_CAP 0x02u /* 0x00D bit 1 */

/* ---- link configuration values */
#define DPCD_ENHANCED_FRAME_EN        0x80u /* 0x101 bit 7 */
#define DPCD_TP_OFF                   0x00u /* 0x102: training off */
#define DPCD_TP_1                     0x01u
#define DPCD_TP_2                     0x02u
#define DPCD_TP_SCRAMBLE_OFF          0x20u /* 0x102 bit 5: scrambling disabled */
#define DPCD_TPS1                     (DPCD_TP_1 | DPCD_TP_SCRAMBLE_OFF)
#define DPCD_TPS2                     (DPCD_TP_2 | DPCD_TP_SCRAMBLE_OFF)
#define DPCD_LANES_MAX                4u
#define DPCD_SWING_M                  0x03u /* lane set / adjust request bits 1:0 */
#define DPCD_LEVEL_MAX                3u    /* highest swing / pre-emphasis level */
#define DPCD_MAX_SWING_REACHED        0x04u /* lane set bit 2 */
#define DPCD_MAX_PREEMPH_REACHED      0x20u /* lane set bit 5 */
#define DPCD_ADJ_LANE_M               0x0Fu /* one lane's adjust request nibble */
#define DPCD_SPREAD_AMP               0x10u /* 0x107 bit 4 */
#define DPCD_SPREAD_AMP_CLR           0xEFu /* every bit but SPREAD_AMP */
#define DPCD_MSA_TIMING_PAR_IGNORE_EN 0x80u /* 0x107 bit 7 */
#define DPCD_MSA_IGNORE_CLR           0x7Fu /* every bit but MSA_TIMING_PAR_IGNORE_EN */
#define DPCD_EDP_ASSR_EN              0x01u /* 0x10A bit 0 */
#define DPCD_EDP_FRAMING_CHANGE_EN    0x02u /* 0x10A bit 1 */
#define DPCD_EDP_ASSR_FRAMING         (DPCD_EDP_ASSR_EN | DPCD_EDP_FRAMING_CHANGE_EN)
#define DPCD_POWER_D0                 0x01u /* 0x600: D0, normal operation */
#define DPCD_POWER_M                  0x03u /* 0x600: the power state bits */

/* ---- field positions in the lane-set (0x103-0x106) and adjust request (0x206, 0x207) bytes */
#define DPCD_ADJ_BYTE_SHIFT      1u /* two lanes per adjust byte: lane >> 1 = its byte */
#define DPCD_ADJ_HI_NIBBLE_SHIFT 4u /* the odd lane of an adjust byte: bits 7:4 */
#define DPCD_ADJ_PRE_SHIFT       2u /* adjust request nibble: pre-emphasis bits 3:2 */
#define DPCD_LANE_SET_PRE_SHIFT  3u /* lane set: pre-emphasis level bits 4:3 */

/*
 * ---- lane status (0x202 lanes 0-1): clock recovery done bits 0 / 4; CR, EQ, symbol lock bits
 * 2:0 / 6:4
 */
#define DPCD_LANE01_CLK_OK       0x11u
#define DPCD_LANE23_CLK_OK       0x11u /* 0x203: lanes 2 and 3, the bits of 0x202 */
#define DPCD_LANE01_DONE         0x77u
#define DPCD_LANE23_DONE         0x77u /* 0x203: lanes 2 and 3, the bits of 0x202 */
#define DPCD_LANES_ALIGNED       0x01u /* 0x204 bit 0: interlane alignment done */
#define DPCD_LINK_STATUS_UPDATED 0x80u /* 0x204 bit 7: status / adjust bytes updated */
#define DPCD_SINK_IN_SYNC        0x01u /* 0x205 bit 0: receive port 0 in synchronization */

/*
 * ---- receiver side (the DP input, lib/dp_sink.c): link rate codes of 0x001 / 0x100, the lane
 * count field of 0x101, the pattern field of 0x102 and the per-lane status bits of 0x202 / 0x203
 * (VESA DisplayPort 1.2 section 2.9.3.1, DPCD 0x100-0x207)
 */
#define DPCD_LINK_BW_1_62    0x06u /* RBR, 1.62 Gbit/s per lane */
#define DPCD_LINK_BW_2_7     0x0Au /* HBR, 2.7 Gbit/s per lane */
#define DPCD_LINK_BW_5_4     0x14u /* HBR2, 5.4 Gbit/s per lane */
#define DPCD_LANE_COUNT_M    0x1Fu /* 0x101 bits 4:0 */
#define DPCD_TP_M            0x03u /* 0x102 bits 1:0: the training pattern */
#define DPCD_TP_3            0x03u
#define DPCD_LANE_CR_DONE    0x01u /* 0x202 / 0x203 lane nibble bit 0: clock recovery done */
#define DPCD_LANE_EQ_DONE    0x02u /* bit 1: channel equalisation done */
#define DPCD_LANE_SYM_LOCKED 0x04u /* bit 2: symbol lock */
#define DPCD_LANE_ALL_DONE   (DPCD_LANE_CR_DONE | DPCD_LANE_EQ_DONE | DPCD_LANE_SYM_LOCKED)

/* ---- byte index of register @addr in a read buffer that starts at register @base */
#define DPCD_IDX(addr, base) ((uint8_t)((addr) - (base)))
/* a read of the receiver capability block from DPCD_RX_CAP_BASE */
#define DPCD_CAP_RATE_IDX       DPCD_IDX(DPCD_MAX_LINK_RATE, DPCD_RX_CAP_BASE)
#define DPCD_CAP_LANES_IDX      DPCD_IDX(DPCD_MAX_LANE_COUNT, DPCD_RX_CAP_BASE)
#define DPCD_CAP_SPREAD_IDX     DPCD_IDX(DPCD_MAX_DOWNSPREAD, DPCD_RX_CAP_BASE)
#define DPCD_EDP_CONFIG_CAP_OFS DPCD_IDX(DPCD_EDP_CONFIGURATION_CAP, DPCD_RX_CAP_BASE)
/* a read of the sink status from DPCD_SINK_COUNT (DPCD_STATUS_LEN) */
#define DPCD_ST_LANE01_IDX DPCD_IDX(DPCD_LANE0_1_STATUS, DPCD_SINK_COUNT)
#define DPCD_ST_LANE23_IDX DPCD_IDX(DPCD_LANE23_STATUS, DPCD_SINK_COUNT)
#define DPCD_ST_ALIGN_IDX  DPCD_IDX(DPCD_ALIGN_STATUS, DPCD_SINK_COUNT)
/* a read of the link status from DPCD_LANE0_1_STATUS (DPCD_LT_STATUS_LEN, DPCD_LINK_STATUS_LEN) */
#define DPCD_LT_LANE01_IDX DPCD_IDX(DPCD_LANE0_1_STATUS, DPCD_LANE0_1_STATUS)
#define DPCD_LT_LANE23_IDX DPCD_IDX(DPCD_LANE23_STATUS, DPCD_LANE0_1_STATUS)
#define DPCD_LT_ALIGN_IDX  DPCD_IDX(DPCD_ALIGN_STATUS, DPCD_LANE0_1_STATUS)
#define DPCD_LT_SINK_IDX   DPCD_IDX(DPCD_SINK_STATUS, DPCD_LANE0_1_STATUS)

/*
 * ---- stream attributes of the source (VESA DisplayPort 1.2 section 2.2.5;
 * spec/edp/display_timing.md)
 */
/* 1.2 2.2.5 / DPCD 0x100: link symbol clock per link rate code, kHz (0x0A = 270 MHz) */
#define DP_LS_UNIT_KHZ 27000UL
/* , (display_timing.md Nvid 0x008000): Nvid = 2^15 */
#define DP_NVID_BITS 15u
/* display_timing.Nvid: Nvid of the firmware M/N mode, Mvid / Nvid = DCLK / link clock */
#define DP_NVID (1UL << DP_NVID_BITS)
/*
 * a common factor of Nvid (2^15) and the 27 MHz unit (2^3 x 3375): Mvid = DCLK kHz x
 * (Nvid / 8) / (rate x 3375) then stays in 32 bits up to a 1 GHz display clock
 */
#define DP_MVID_REDUCE 8UL
/* Mvid is 24 bits: the top byte sits above two bytes */
#define DP_MVID_HI_SHIFT 16u
/* colour components per pixel (RGB) */
#define DP_COLOURS 3u
/* valid symbols per transfer unit are counted in eighths: 3 fraction bits */
#define DP_TU_FRAC_BITS 3u

#endif
