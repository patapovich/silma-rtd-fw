/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * What the learner and its host agree on (spec/learn/README.md): the request, the table of pins and
 * the block a host reads. The one source of these numbers: tools/learner.py reads this file. Plain
 * numbers only.
 */
#ifndef SILMA_LEARN_PROT_H
#define SILMA_LEARN_PROT_H

/*
 * a request is one write to the debug slave 0x35: LN_CMD, the request LO_*, its arguments,
 * the sum of the bytes between LN_CMD and it
 */
#define LN_CMD      0x4Cu /* 'L' */
#define LN_ARGS_MIN 2u    /* a request without arguments, and the sum */
#define LN_ARGS_MAX 16u   /* request, arguments and sum: the depth of the slave's buffer */

/* the requests; times are in LN_TIME_MS */
#define LO_PUT     0x10u /* place, bytes: a part of the table */
#define LO_TAKE    0x11u /* number of pins, sum high, sum low: check the table */
#define LO_HOLD    0x12u /* every pin of the table as it was read without a picture */
#define LO_LET     0x13u /* pin, time: let one pin go, then back */
#define LO_SHOW    0x14u /* pin, time: one pin as it was read with a picture, then back */
#define LO_ON      0x15u /* pin: the same, kept while the host is heard */
#define LO_OFF     0x16u /* pin: back */
#define LO_FREE    0x17u /* every pin let go, the table forgotten */
#define LO_ALIVE   0x18u /* nothing: the host is still there */
#define LO_ASK     0x20u /* pin or LN_NO_PIN: with it as with a picture, ask the panel who it is */
#define LO_DATA    0x21u /* place, bytes: a part of the panel's data, LD_* */
#define LO_SETUP   0x22u /* number of bytes, sum high, sum low: check the data and take it */
#define LO_LINK    0x23u /* pin or LN_NO_PIN: it as with a picture, link trained, black picture */
#define LO_COLOUR  0x24u /* red, green, blue: the whole picture in it, then what the panel says */
#define LO_DARK    0x25u /* nothing: the picture and the link off, every kept pin back */
#define LO_KEYS    0x26u /* lines, a bit each: their pins on the key converter, which runs */
#define LN_NO_PIN  0xFFu
#define LN_TIME_MS 10u

/* how a request ended (LB_ERR) */
#define LE_OK     0u
#define LE_ARG    1u  /* an argument is out of range, or no such request */
#define LE_STATE  2u  /* not in this state */
#define LE_SUM    3u  /* the table is not what the host sent */
#define LE_PIN    4u  /* a pin of the table is refused, LB_PIN says which */
#define LE_CLOCK  5u  /* no RUN clock */
#define LE_POWER  6u  /* the display side did not come up */
#define LE_SILENT 7u  /* the panel did not answer */
#define LE_DATA   8u  /* the panel's data is out of range, LB_PIN says which place */
#define LE_TRAIN  9u  /* the link did not train, LB_TRAIN says why */
#define LE_FRAME  10u /* the display side gives no frames */

/* the block, XDATA D900-D97F, cleared at every start */
#define LB_BASE    0xD900u
#define LB_MAGIC   0x00u /* 2: LB_MAGIC0_V, LB_MAGIC1_V */
#define LB_VERSION 0x02u
#define LB_STATE   0x03u /* LS_* */
#define LB_SEQ     0x04u /* one more after every request that ended */
#define LB_OP      0x05u /* the request */
#define LB_ERR     0x06u /* LE_* */
#define LB_BUSY    0x07u /* 1: it is under way */
#define LB_PIN     0x08u /* the pin a request moved or refused, LN_NO_PIN = none */
#define LB_N       0x09u /* pins of the table */
#define LB_ON      0x0Au /* pins that are kept as with a picture */
#define LB_LOST    0x0Bu /* times the host was not heard and those pins went back */
#define LB_START   0x0Cu /* 1: this start found its table and put the pins back */
#define LB_CLOCK   0x0Du /* 1: RUN clock */
#define LB_MS      0x0Eu /* 2: how long the last move lasted */
#define LB_SIDE    0x10u /* the display side: LB_SIDE_*; LB_SIDE_BAD comes with its error */
#define LB_PROBES  0x11u /* tries until it was ready */
#define LB_HPD     0x12u /* the panel's hot plug, bit 0 before the pin moved, bit 1 at the end */
#define LB_HPD_END 0x02u /* that bit 1 */
#define LB_RISE    0x13u /* 2: ms from the move until the hot plug rose, FFFF = it did not */
#define LB_ANSWER  0x15u /* 2: ms from the move until the panel answered, FFFF = it did not */
#define LB_CAPS    0x17u /* FL_* of the DPCD reads: 000 */
#define LB_STATUS  0x18u /* and 200 */
#define LB_EDID    0x19u /* FL_* of the EDID read */
#define LB_EDID_N  0x1Au /* parts of 16 bytes it gave */
#define LB_EFUSE   0x1Bu /* 2: state and byte of the drive value of this chip */
#define LB_LINK    0x1Du /* LK_*: the panel's data and the link */
#define LB_TRAIN   0x1Eu /* how the last training ended: DP_LT_*, or FL_* + LB_TRAIN_AUX */
#define LB_TRIES   0x1Fu /* trainings it took */
#define LB_CMU     0x20u /* the link clock's state with the lanes on, bit 7 = ready */
#define LB_PHY     0x21u /* edptx_phy_check() with the lanes on, 0 = as written */
#define LB_FIFO    0x22u /* the pixel FIFO's flags since the colour before */
#define LB_PATTERN 0x23u /* what the lanes carry */
#define LB_FRAMES  0x24u /* ms ten frames took */
#define LB_LINKPIN 0x25u /* the pin that was put on for the link */
#define LB_KEYS    0x26u /* the lines of the converter whose pins are on it */
#define LB_PINS    0x40u /* 64: what each pin of the table does now, LP_* */
#define LB_LEN     0x80u

/* 'L', 'N', version 1 */
#define LB_MAGIC0_V   0x4Cu
#define LB_MAGIC1_V   0x4Eu
#define LB_VERSION_V  0x01u
#define LB_SIDE_UP    0x01u /* AUX works */
#define LB_SIDE_POWER 0x02u /* it has power, its clock is the crystal */
#define LB_SIDE_BAD   0x80u

/* LB_LINK */
#define LK_NONE  0u /* no data of the panel */
#define LK_READY 1u /* the data was taken, the link is off */
#define LK_ON    2u /* the link is trained and carries a picture */

#define LB_TRAIN_AUX 0x80u /* LB_TRAIN: a request to the panel failed */

/* LB_STATE */
#define LS_EMPTY 0u /* no table */
#define LS_READY 1u /* a table, no pin touched */
#define LS_HELD  2u /* the pins are held */

/* LB_PINS */
#define LP_FOUND 0u /* not touched yet */
#define LP_OFF   1u /* as read without a picture */
#define LP_ON    2u /* as read with a picture */
#define LP_LET   3u /* let go: an input, as a reset leaves it */

/*
 * what the panel answered, XDATA DA00-DABF: DPCD 000-00F, 200-20F, EDID block 0; for the
 * colour last asked for DPCD 200-207, 210-217 and the display CRC; the levels the link trained with
 */
#define LR_BASE   0xDA00u
#define LR_CAPS   0x00u
#define LR_STATUS 0x10u
#define LR_EDID   0x20u
#define LR_SINK   0xA0u
#define LR_ERRORS 0xA8u
#define LR_CRC    0xB0u
#define LR_LEVELS 0xB8u
#define LR_LEN    0xC0u

/*
 * the table of the pins, XDATA DB00-DBC7. No start clears it: after a crash the learner
 * puts the pins back by it. A pin = its function register 1000 + number, then what was read of it
 * without a picture and with one: the function LT_FN, and LT_HIGH when it was held high
 */
#define LT_BASE   0xDB00u
#define LT_MAGIC  0x00u /* 2: LT_MAGIC0_V, LT_MAGIC1_V: the table was checked */
#define LT_N      0x02u
#define LT_SUM    0x03u /* 2 */
#define LT_HELD   0x05u /* LT_HELD_V: the pins are held by it */
#define LT_PINS   0x08u
#define LT_SIZE   3u /* number, without a picture, with one */
#define LT_MAX    64u
#define LT_LEN    0xC8u
#define LT_LAST   0x40u /* the last pin of the chip */
#define LT_FN     0x03u /* 0 input, 1 push-pull, 2 open drain; nothing else is taken */
#define LT_FN_MAX 0x02u
#define LT_HIGH   0x10u

/* what the first bytes of a table have: 'L', 'T'; a table that holds its pins */
#define LT_MAGIC0_V 0x4Cu
#define LT_MAGIC1_V 0x54u
#define LT_HELD_V   0xA5u

/*
 * the panel's data, XDATA DC00-DC9F: struct panel_profile of lib/panel.h, its bytes as
 * the compiler lays them out, then how the board wires the lanes
 */
#define LD_BASE  0xDC00u
#define LD_PORT  111u /* the size of the struct, checked by loader/learn_link.c */
#define LD_SWAP  111u /* a bit a lane, set = P and N swapped */
#define LD_SEL32 112u /* the lanes 3 and 2 come from */
#define LD_SEL10 113u /* the lanes 1 and 0 come from */
#define LD_ORDER 114u /* the same in the packet stage */
#define LD_USED  115u
#define LD_LEN   160u

/* as SAR_ADC_LINES of ip/sar_adc/sar_adc.h; the host reads the results itself */
#define LN_LINES 4u

/*
 * the limits a request can not get round. A move ends by itself; a pin that is kept goes
 * back when no request came for LN_HEARD_MS; and between two times that a pin is as with a picture
 * lie LN_REST_MS, because it may be the panel's supply (seq/panel_on.tsv step 2)
 */
#define LN_LET_MAX  100u /* 1 s */
#define LN_SHOW_MAX 100u /* 1 s */
#define LN_HEARD_MS 30000u
#define LN_REST_MS  600u

#endif /* SILMA_LEARN_PROT_H */
