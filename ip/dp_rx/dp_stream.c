// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The stream of a trained DP link (DP build only): the source's stream attributes into the mode
 * record (seq/dprx_mac_msa.tsv, check in lib/dp_msa), then the pixel clock, the made timing
 * and the video output towards the scaler (seq/dprx_stream.tsv, numbers in lib/dp_clk). Code
 * bank 7: calls the common area and BANKED entries only.
 */
#include "ip/dp_rx/dp_rx.h"
#include "ip/dp_rx/dp_stream.h"
#include "ip/dp_rx/dp_caps.h" /* dprx_caps_varies(), dprx_caps_vsc() */
#include "ip/dp_rx/dp_lane.h" /* dp_lane_errors() */
#include "ip/dp_rx/sclk_pll.h"
#include "chip/chip.h"
#include "chip_fields.h"
#include "hal/delay.h"
#include "hal/reg.h"
#include "ip/measure/measure.h" /* measure_input_dp(), measure_watch_dp() */
#include "kernel/k.h"           /* k_now16() */
#include "lib/deep_image.h"     /* HDMIRX_DEEP_IMAGE */
#include "lib/dp_clk.h"
#include "lib/dp_msa.h"
#include "lib/dp_sink.h"
#include "lib/long_div.h"

/* a 1-bit field off or on */
#define FIELD_OFF 0u
#define FIELD_ON  1u

#if SILMA_DEBUG
/*
 * DEBUG DP builds: what the stream does, read by the debug slave from RAM (spec/dp/README.md "Lane
 * errors"). Nothing in the receiver reads it back.
 */
static struct {
	uint16_t passes;   /* passes with a trained link */
	uint16_t no_video; /* those that read "no video" (VB-ID) */
	uint16_t errors; /* symbol errors of logical lane 0 between the last two attribute reads */
	uint8_t align;   /* DPRX_DESKEW at the last attribute read (bit 1 = the alignment fell) */
} XDATA strm_dbg;

/* the lanes at an attribute read */
static void dbg_lanes(void)
{
	strm_dbg.errors = dp_lane_errors();
	strm_dbg.align = reg_rd(DPRX_DESKEW_REG);
}

/* a pass with a trained link and its VB-ID */
static void dbg_vbid(uint8_t vbid)
{
	strm_dbg.passes++;
	if (REG_VTEST(DPRX_VBID_NO_VIDEO, vbid) != 0u)
		strm_dbg.no_video++;
}

/* the CRC over the pixels handed to the scaler and the place the capture sees them at, for the
 * debug slave (spec/dp/README.md)
 */
static void dbg_out_crc(void)
{
	measure_window_dbg();
	reg_fwr(DPRX_OUT_CRC_CTRL_CRC_START, FIELD_OFF);
	reg_fwr(DPRX_OUT_CRC_CTRL_CRC_START, FIELD_ON);
}
#else
#define dbg_lanes()    ((void)0)
#define dbg_vbid(vbid) ((void)(vbid))
#define dbg_out_crc()  ((void)0)
#endif

/*
 * The stream attributes as read (seq/dprx_mac_msa.tsv): MISC0 and MISC1, then the block from
 * the horizontal total to N in register order. AT(R) = the place of register R's byte.
 */
#define AT_MISC0  0u
#define AT_MISC1  (DPRX_MSA_MISC1_REG - DPRX_MSA_MISC0_REG)
#define MISC_LEN  (AT_MISC1 + 1u)
#define BLOCK_LEN (DPRX_MSA_NVID_LO_REG - DPRX_MSA_HTOTAL_HI_REG + 1u)
#define RAW_LEN   (MISC_LEN + BLOCK_LEN)
#define AT(R)     (MISC_LEN + (R##_REG - DPRX_MSA_HTOTAL_HI_REG))
/* a word of the block: register HI holds bits 15:8, LO bits 7:0 (see msa_decode()) */
#define WORD(b, HI, LO) U16((b)[AT(HI)], (b)[AT(LO)])
/*
 * M or N, a 24-bit value from its three bytes, byte by byte into the record: the image
 * and the host tests keep the low byte first (SDCC's 32-bit shifts take 90 bytes more)
 */
#define PUT_MN(to, HI, MID, LO)                                 \
	do {                                                    \
		((uint8_t XDATA *)&(to))[0] = msa_raw[AT(LO)];  \
		((uint8_t XDATA *)&(to))[1] = msa_raw[AT(MID)]; \
		((uint8_t XDATA *)&(to))[2] = msa_raw[AT(HI)];  \
		((uint8_t XDATA *)&(to))[3] = 0u;               \
	} while (0)

/*
 * how long the VB-ID says "no video" on every pass before an accepted stream ends. A wrong
 * bit made single passes read it 5 to 9 times a second on a stream that went on, and each one
 * started the picture anew. The factory firmware has no such time: its look at a
 * shown stream ends the picture at one such read
 */
#define NO_VIDEO_MS 50u
/*
 * a description counts when READ_N reads in a row agree, READ_MS apart: more than one
 * frame at 50 Hz and above, as the source sends its attributes once a frame. Of a
 * laptop's M values 45 % were right, 8 % were 0 and the others had one of about 20 wrong middle
 * bytes: three in a row take 0.2 s in the middle and are wrong in 1 of 100
 * cases. To change a shown picture READ_SHOWN reads must agree: that corrects such a wrong M, and
 * five equal wrong ones come once in hours.
 */
#define READ_MS    20u
#define READ_N     3u
#define READ_SHOWN 5u
/*
 * how far apart two M may be and still agree, in steps of their low 16 bits: a source with
 * its own pixel clock changes the last bits from frame to frame; a wrong middle byte is
 * 256 steps or more off
 */
#define M_TOL 63u

struct dprx_mode XDATA dprx_mode;
/* the reads of the running stream */
static struct {
	uint16_t m;       /* the low 16 bits of M in the first read of this run */
	uint16_t t_read;  /* tick of the last read */
	uint16_t t_video; /* tick of the last pass without "no video" */
	uint8_t agree;    /* reads in a row that agree, up to READ_SHOWN + 1; 0 = none yet */
	uint8_t vbid;     /* the VB-ID bits that every one of them saw */
} XDATA rd;
static uint8_t XDATA msa_raw[RAW_LEN]; /* the bytes of the last read (msa_read()) */

/*
 * The pop-up that copies the received attributes and M / N into their registers, which read 0
 * before it (a trained laptop stream, every byte 0 without it). The byte the
 * factory writes before each read: the three pop-ups, the automatic M / N
 * clear and the error check on (their reset values), the W1C flag left alone.
 */
#define MSA_POPUP                                                                                \
	(DPRX_MSA_CTRL_STRM_ATTR_POPUP_POPUP | DPRX_MSA_CTRL_MN_VIDEO_POPUP_POPUP |              \
	 DPRX_MSA_CTRL_MN_AUDIO_POPUP_POPUP | reg_fval(DPRX_MSA_CTRL_AUTO_CLR_MN_EN, FIELD_ON) | \
	 reg_fval(DPRX_MSA_CTRL_STRM_ATTR_ERRC_EN, FIELD_ON))

static uint8_t XDATA misc[MISC_LEN]; /* MISC0 and MISC1 of msa_read(), see misc_read() */

/* the matrix codes of YCbCr in the VSC packet from here on are BT.2020 (constant luminance too) */
#define VSC_MATRIX_2020 DPRX_VSC_FORMAT_COLORIMETRY_BT2020C

/*
 * MISC0 and MISC1. A source that names the colour format in the VSC packet (MISC1 bit 6)
 * leaves the format, range and matrix bits of MISC0 open: they come from the packet here, in the
 * codes of MISC0, so all that follows knows one form. The depth codes are the same in both. 4:2:0,
 * one component and raw become the reserved code: refused as before. A laptop sets the bit also for
 * a display that does not offer the packet, sends none and fills MISC0 as ever: without a packet
 * both registers read 0 and MISC0 stands. They may hold other bytes all the
 * same, for as long as no packet comes, so without the offer they do not count: a picture was
 * refused for its format and its good link cut.
 */
static void misc_read(void)
{
	uint8_t v;
	uint8_t f;
	uint8_t m;

	misc[AT_MISC0] = reg_rd(DPRX_MSA_MISC0_REG);
	misc[AT_MISC1] = reg_rd(DPRX_MSA_MISC1_REG) & (uint8_t)~DP_MSA_MISC1_BT2020;
	if ((misc[AT_MISC1] & DP_MSA_MISC1_VSC) == 0u)
		return;
	v = reg_rd(DPRX_VSC_DEPTH_REG);
	f = reg_rd(DPRX_VSC_FORMAT_REG);
	if ((v == 0u && f == 0u) || dprx_caps_vsc() == 0u)
		return;
	m = (uint8_t)(REG_VGET(DPRX_VSC_DEPTH_BPC, v) << DP_MSA_MISC0_DEPTH_SHIFT);
	if (REG_VTEST(DPRX_VSC_DEPTH_RANGE, v) != 0u)
		m |= DP_MSA_MISC0_CEA_M;
	switch (REG_VTEST(DPRX_VSC_FORMAT_ENCODING, f)) {
	case DPRX_VSC_FORMAT_ENCODING_RGB:
		misc[AT_MISC0] = m;
		return;
	case DPRX_VSC_FORMAT_ENCODING_YCC444:
		m |= DP_MSA_MISC0_YCC444;
		break;
	case DPRX_VSC_FORMAT_ENCODING_YCC422:
		m |= DP_MSA_MISC0_YCC422;
		break;
	default:
		m |= DP_MSA_MISC0_FMT_M;
		break;
	}
	v = REG_VTEST(DPRX_VSC_FORMAT_COLORIMETRY, f);
	if (v >= VSC_MATRIX_2020)
		misc[AT_MISC1] |= DP_MSA_MISC1_BT2020;
	else if ((v & DPRX_VSC_FORMAT_COLORIMETRY_BT709) != 0u) /* and xvYCC 709, code 3 */
		m |= DP_MSA_MISC0_BT709_M;
	misc[AT_MISC0] = m;
}

/* place i is not in the word whose first byte is register R */
#define OTHER_WORD(i, R) ((uint8_t)((i) - AT(R)) > 1u)

/*
 * a pop-up, then MISC and the attribute block into msa_raw; returns 1 when a byte differs from the
 * read before it, two words left out: the lower two bytes of M (msa_agree() compares them as a
 * number) and the vertical total of the odd field, which holds changing junk on a progressive
 * stream (it started the picture anew about once a second); not looked at
 * on an interlaced one either, where another odd total comes with another even one
 */
static uint8_t msa_read(void)
{
	uint8_t i;
	uint8_t v;
	uint8_t diff = 0u;

	reg_wr_byte(DPRX_MSA_CTRL, MSA_POPUP);
	misc_read();
	for (i = 0u; i < RAW_LEN; i++) {
		if (i < MISC_LEN)
			v = misc[i];
		else
			v = reg_rd(DPRX_MSA_HTOTAL_HI_REG - MISC_LEN + i);
		if (msa_raw[i] == v)
			continue;
		msa_raw[i] = v;
		if (OTHER_WORD(i, DPRX_MSA_MVID_MID) && OTHER_WORD(i, DPRX_MSA_VTOTAL_ODD_HI))
			diff = 1u;
	}
	return diff;
}

/* 1 = msa_decode() changed the record */
static uint8_t XDATA msa_new;

static void put_byte(uint8_t XDATA *to, uint8_t v)
{
	if (*to != v) {
		*to = v;
		msa_new = 1u;
	}
}

/* the words of the block, from the horizontal total to the vertical sync */
#define N_WORDS ((uint8_t)((uint8_t)(DPRX_MSA_MVID_HI_REG - DPRX_MSA_HTOTAL_HI_REG) >> 1u))
/* the words left at the odd field's vertical total, itself among them (junk, see msa_read()) */
#define ODD_LEFT ((uint8_t)((uint8_t)(DPRX_MSA_MVID_HI_REG - DPRX_MSA_VTOTAL_ODD_HI_REG) >> 1u))

/*
 * The read bytes into the record's attributes, M and N left out; msa_new = 1 when a size (not the
 * odd field's total), a sync, the format or the interlace mark is another than before. The words of
 * the block stand in the order of struct dp_msa. Byte order of the words: lower address = high byte
 * (spec rows PB6.08-PB6.1F)
 */
static void msa_decode(void)
{
	struct dp_msa XDATA *m = &dprx_mode.msa;
	const uint8_t XDATA *b = &msa_raw[MISC_LEN];
	uint16_t XDATA *to = &m->h_total;
	uint8_t hi;
	uint16_t v;
	uint8_t i;

	msa_new = 0u;
	for (i = N_WORDS; i != 0u; i--) {
		/* the top bit of a sync word is its polarity; no size reaches that bit */
		hi = REG_VGET(DPRX_MSA_HSYNC_HI_HSW, *b);
		b++;
		v = U16(hi, *b);
		b++;
		if (*to != v) {
			*to = v;
			if (i != ODD_LEFT)
				msa_new = 1u;
		}
		to++;
	}
	put_byte(&dprx_mode.vbid, (uint8_t)(rd.vbid & DPRX_VBID_INTERLACE_MD_MASK));
	put_byte(&m->misc0, msa_raw[AT_MISC0]);
	put_byte(&m->misc1, msa_raw[AT_MISC1]);
	/* a polarity bit of 1 = the sync pulse is active low */
	i = 0u;
	if (REG_VTEST(DPRX_MSA_HSYNC_HI_HSP, msa_raw[AT(DPRX_MSA_HSYNC_HI)]) == 0u)
		i = VIDEO_HSYNC_POSITIVE;
	if (REG_VTEST(DPRX_MSA_VSYNC_HI_VSP, msa_raw[AT(DPRX_MSA_VSYNC_HI)]) == 0u)
		i |= VIDEO_VSYNC_POSITIVE;
	put_byte(&m->polarity, i);
}

static void mode_drop(uint8_t state);

/*
 * The way of an accepted stream to the scaler's input (seq/dprx_stream.tsv). The receiver does
 * not hand its pixels on by itself: a PLL must make the pixel clock from the link clock, a timing
 * generator the syncs, and the R, G and B outputs are off after a reset (the
 * black picture). One step per look, STEP_MS apart: more than a frame at the
 * lowest rate the policy takes.
 */
#define STEP_OFF   0u /* no stream: output off */
#define STEP_FAST  1u /* the clock follows the source's lines with the fast codes */
#define STEP_FINE  2u /* the same with the settled codes */
#define STEP_FILL  3u /* the made timing runs, the video FIFO fills */
#define STEP_CHECK 4u /* its fault flags are cleared and watched */
#define STEP_ON    5u /* the picture is out */
#define STEP_DARK  6u /* a stream the receiver policy refuses: described, not made */
#define STEP_FIELD 7u /* images with bob: the fields of an interlaced stream are measured */

#define STEP_MS 50u /* see above */
/* looks at one step before the set-up starts again: the factory's number */
#define LOOKS_MAX 10u
/*
 * looks in a row with a FIFO fault under a shown picture before the set-up starts again: a stream
 * clock that was away for 1 ms left a wrong picture for good, the flags set in every look
 *. A source that trains its link again is seen by the link, not here.
 */
#define FAULTS_MAX 3u

static struct {
	uint16_t t_look; /* tick of the last look */
	uint8_t step;    /* STEP_* */
	uint8_t looks;   /* looks left of the running step */
} XDATA strm;
static struct dp_clk XDATA strm_clk; /* the numbers of the running stream */

/* a 16-bit value into the registers R_HI and R_LO */
#define PUT16(R, v)                         \
	do {                                \
		reg_wr(R##_HI_REG, HI8(v)); \
		reg_wr(R##_LO_REG, LO8(v)); \
	} while (0)

/* the R, G and B outputs: @v = REG_FIELDS_ON or REG_FIELDS_OFF */
static void out_rgb(uint8_t v)
{
	reg_upd(DPRX_VIDEO_OUT_REG,
		DPRX_VIDEO_OUT_ROUT_EN_MASK | DPRX_VIDEO_OUT_GOUT_EN_MASK |
			DPRX_VIDEO_OUT_BOUT_EN_MASK,
		v);
}

/*
 * HDMI deep colour makes its pixel clock by the same generator (ip/hdmi_rx/mac_deep.c).
 * path_away(): the receive path is that input's, no set-up here. sclk_taken(): the generator runs,
 * or ran last, from the TMDS clock.
 */
#if HDMIRX_DEEP_IMAGE
#define path_away()  (reg_ftest(SYS_RXPATH_SEL_HDMI) != 0u)
#define sclk_taken() (reg_ftest(DPRX_SCLK_CTRL_SCLKG_PLL_IN_SEL) == SCLK_TAKEN)
#define SCLK_TAKEN   reg_fval(DPRX_SCLK_CTRL_SCLKG_PLL_IN_SEL, SCLK_IN_TMDS)
#else
#define path_away()  false
#define sclk_taken() false
#endif

/* the output off */
static void strm_off(void)
{
	if (strm.step == STEP_OFF)
		return;
	strm.step = STEP_OFF;
	out_rgb(REG_FIELDS_OFF);
	reg_fwr(DPRX_SCLK_SDM_OCLK_EN, FIELD_OFF);
	reg_fwr(DPRX_GEN_CTRL_DISP_EN, FIELD_OFF);
	if (!sclk_taken())
		reg_fwr(DPRX_SCLK_PLL_PWR_REG_DPLL_PWDN, FIELD_ON);
}

static void strm_next(uint8_t step)
{
	strm.step = step;
	strm.looks = LOOKS_MAX;
	strm.t_look = k_now16();
}

/* from the format code in MISC0 (bits 2:1) to its place in the generator's control (bits 4:3) */
#define PIXGEN_FMT_SHIFT (DPRX_PIXGEN_CTRL_COMPONENT_FORMAT_SHIFT - DP_MSA_MISC0_FMT_SHIFT)

/* a pulse of the timing generator's reset, then the time the factory gives it */
#define GEN_RESET_US 90u

/* the depth code for dp_clk_plan() */
static uint8_t strm_depth(void)
{
	uint8_t depth = (uint8_t)(dprx_mode.msa.misc0 >> DP_MSA_MISC0_DEPTH_SHIFT);

	if ((dprx_mode.msa.misc0 & DP_MSA_MISC0_FMT_M) == DP_MSA_MISC0_YCC422)
		depth += DP_CLK_HALF;
	return depth;
}

#if POLICY_BOB
/* the made V start: the blank less the lines to the made V sync; the delay of the longer blank */
#define MADE_V_START(blank) ((blank) - dprx_mode.less)
#define LATE_HI(c)          ((c).vs_late_hi)
#define LATE(c)             ((c).vs_late)
#else
#define MADE_V_START(blank) ((blank) - DP_CLK_V_LESS(blank))
#define LATE_HI(c)          ((c).vs_delay_hi)
#define LATE(c)             ((c).vs_delay)
#endif

/* the made syncs of a fixed rate: V sync by the delay from the source's blank mark */
static void timing_fixed(void)
{
	const struct video_timing XDATA *t = &dprx_mode.t;
	uint16_t v;

	v = t->h_total - t->h_active - DP_CLK_H_START_LESS;
	PUT16(DPRX_GEN_HSTART, v);
	/* the source's H sync width, a byte of it and less than the made start */
	if (v > U8_MAX)
		v = U8_MAX;
	if (v > t->h_sync)
		v = t->h_sync;
	PUT16(DPRX_GEN_HSYNC, v);
	v = t->v_total - t->v_active;
	v = MADE_V_START(v);
	PUT16(DPRX_GEN_VSTART, v);
	v = DP_CLK_V_SYNC_LINES(v);
	PUT16(DPRX_GEN_VSYNC, v);
	reg_wr(DPRX_GEN_VSDLY_ODD_HI_REG, strm_clk.vs_delay_hi);
	reg_wr(DPRX_GEN_VSDLY_ODD_MID_REG, HI8(strm_clk.vs_delay));
	reg_wr(DPRX_GEN_VSDLY_ODD_LO_REG, LO8(strm_clk.vs_delay));
	reg_wr(DPRX_GEN_VSDLY_EVEN_HI_REG, LATE_HI(strm_clk));
	reg_wr(DPRX_GEN_VSDLY_EVEN_MID_REG, HI8(LATE(strm_clk)));
	reg_wr(DPRX_GEN_VSDLY_EVEN_LO_REG, LO8(LATE(strm_clk)));
	reg_fwr(DPRX_GEN_MODE_DRR_MODE, FIELD_OFF);
	reg_wr_byte(DPRX_GEN_CTRL, REG_FIELDS_OFF);
}

/*
 * and of a source with variable refresh (lib/dp_clk.h DP_CLK_VARY_*): the V sync before the first
 * active line, so the picture stands still behind it while the blank changes
 */
static void timing_vary(void)
{
	uint16_t v = dp_clk_vary(&dprx_mode.t, strm_depth());

	PUT16(DPRX_GEN_HSDLY, v);
	PUT16(DPRX_GEN_HSTART, DP_CLK_VARY_H_START);
	PUT16(DPRX_GEN_HSYNC, DP_CLK_VARY_H_SYNC);
	PUT16(DPRX_GEN_VSTART, DP_CLK_VARY_V_START);
	PUT16(DPRX_GEN_VSYNC, DP_CLK_VARY_V_SYNC);
	reg_wr_byte(DPRX_GEN_CTRL, reg_fval(DPRX_GEN_CTRL_DEONLY_MODE, FIELD_ON));
	reg_fwr(DPRX_GEN_MODE_DRR_MODE, FIELD_ON);
}

#if POLICY_BOB
/*
 * The fields of an interlaced stream (spec/dp/README.md "Interlaced streams").
 * One field is a line longer than the other: the receiver's count from one vertical blank mark to
 * the next gives the length of the field that just ended, and the field bit of the VB-ID behind
 * that mark is its own. FIELD_LOOKS looks, FIELD_MS apart, see both fields down to 25 Hz a field.
 */
#define FIELD_MS    6u
#define FIELD_LOOKS 16u
/* the time the count takes to its registers */
#define FIELD_POP_US 90u
/* a count is not below another when it is ahead of it by less than half the 16 bits */
#define LEN_AHEAD 0x7FFFu

static struct {
	uint16_t len_lo; /* the shorter field, low 16 bits of its 27 MHz clocks */
	uint16_t len_hi; /* the longer one */
	uint8_t bit_lo;  /* the field bit of the shorter one */
	uint8_t bit_hi;  /* and of the longer one */
	uint8_t none;    /* no length yet */
} XDATA fld;

static uint8_t field_bit(void)
{
	return REG_VTEST(DPRX_VBID_FIELD, reg_rd(DPRX_VBID_REG));
}

static void field_begin(void)
{
	reg_wr(DPRX_FIELD_CTRL_REG, REG_FIELDS_OFF);
	reg_fwr(DPRX_FIELD_MEAS_HI_MEAS_EN, FIELD_OFF);
	reg_fwr(DPRX_FIELD_MEAS_HI_MEAS_EN, FIELD_ON);
	fld.none = 1u;
	strm.step = STEP_FIELD;
	strm.looks = FIELD_LOOKS;
	strm.t_look = k_now16();
}

/* a look: the length of the last field with its bit, unless a field ended meanwhile */
static void field_look(void)
{
	uint8_t bit = field_bit();
	uint16_t len;

	if (reg_ftest(DPRX_FIELD_MEAS_HI_MEAS_DONE) == 0u)
		return;
	reg_fwr(DPRX_FIELD_MEAS_HI_MEAS_POPUP, FIELD_ON);
	hal_delay_us(FIELD_POP_US);
	len = U16(reg_rd(DPRX_FIELD_MEAS_MID_REG), reg_rd(DPRX_FIELD_MEAS_LO_REG));
	if (field_bit() != bit)
		return;
	if (fld.none != 0u || (uint16_t)(len - fld.len_hi) <= LEN_AHEAD) {
		fld.len_hi = len;
		fld.bit_hi = bit;
	}
	if (fld.none != 0u || (uint16_t)(fld.len_lo - len) <= LEN_AHEAD) {
		fld.len_lo = len;
		fld.bit_lo = bit;
	}
	fld.none = 0u;
}

/* the looks are over: who tells the fields apart, and the place of the made V sync */
static void field_end(void)
{
	const struct dp_msa XDATA *m = &dprx_mode.msa;

	reg_fwr(DPRX_FIELD_MEAS_HI_MEAS_EN, FIELD_OFF);
	/* two fields of one length: nothing to make even, shown as they come */
	if (fld.none != 0u || (uint16_t)(fld.len_hi - fld.len_lo) <= strm_clk.half_line)
		return;
	dprx_mode.field = DPRX_FIELD_COUNT;
	if (fld.bit_hi != fld.bit_lo && m->v_start > m->v_sync + DP_CLK_FIELD_ROOM) {
		dprx_mode.field = DPRX_FIELD_VBID;
		dprx_mode.field_inv = fld.bit_hi;
		dprx_mode.less =
			(uint8_t)DP_CLK_FIELD_LESS(m->v_total, m->v_active, m->v_start, m->v_sync);
	}
	dp_clk_field(&dprx_mode.t, dprx_mode.link_bw, strm_depth(), dprx_mode.less, &strm_clk);
}

/*
 * A description just accepted, or its looks just over (field_end()): one that is marked interlaced
 * waits for the looks at its fields, every other one has one V sync delay.
 *
 * Return: 1 while the looks run, 0 when the timing can be made.
 */
static uint8_t field_wait(void)
{
	uint16_t blank;

	if (strm.step == STEP_FIELD && strm.looks == 0u)
		return 0u;
	blank = dprx_mode.t.v_total - dprx_mode.t.v_active;
	dprx_mode.field = DPRX_FIELD_NONE;
	dprx_mode.field_inv = 0u;
	dprx_mode.less = DP_CLK_V_LESS(blank);
	strm_clk.vs_late = strm_clk.vs_delay;
	strm_clk.vs_late_hi = strm_clk.vs_delay_hi;
	if (dprx_mode.vbid == 0u)
		return 0u;
	field_begin();
	return 1u;
}

/* fields have V sync delays of their own, no variable rate; the delay an HDMI input left goes off
 */
static void field_fixed(void)
{
	if (dprx_mode.field != DPRX_FIELD_NONE)
		dprx_mode.vary = 0u;
	measure_field_delay(MEASURE_LATE_OFF);
}

/* the field signal of the made timing, and the delay of each field */
static void field_mode(void)
{
	uint8_t v = REG_FIELDS_OFF;

	if (dprx_mode.field != DPRX_FIELD_NONE)
		v = DPRX_FIELD_CTRL_INTERLACE_EN_MASK;
	if (dprx_mode.field == DPRX_FIELD_COUNT)
		v |= DPRX_FIELD_CTRL_INTERLACE_AUTO_MASK;
	if (dprx_mode.field_inv != 0u)
		v |= DPRX_FIELD_CTRL_FIELD_INV_MASK;
	reg_wr(DPRX_FIELD_CTRL_REG, v);
}
#else
#define field_mode()  ((void)0)
#define field_fixed() ((void)0)
#define field_wait()  0u
#endif

/*
 * The made timing: the source's totals and active sizes with syncs of its own (lib/dp_clk.h).
 */
static void strm_timing(void)
{
	const struct video_timing XDATA *t = &dprx_mode.t;

	reg_fwr(DPRX_MAC_RESET_DPF_RESET, FIELD_ON);
	reg_fwr(DPRX_MAC_RESET_DPF_RESET, FIELD_OFF);
	hal_delay_us(GEN_RESET_US);
	PUT16(DPRX_GEN_VHEIGHT, t->v_active);
	PUT16(DPRX_GEN_HWIDTH, t->h_active);
	PUT16(DPRX_GEN_HTOTAL, t->h_total);
	PUT16(DPRX_GEN_VTOTAL, t->v_total);
	field_mode();
	if (dprx_mode.vary != 0u)
		timing_vary();
	else
		timing_fixed();
	/* the generator's depth and format codes are the attributes' */
	reg_wr(DPRX_PIXGEN_CTRL_REG,
	       (uint8_t)((uint8_t)(dprx_mode.msa.misc0 & DP_MSA_MISC0_FMT_M) << PIXGEN_FMT_SHIFT) |
		       (uint8_t)(dprx_mode.msa.misc0 >> DP_MSA_MISC0_DEPTH_SHIFT));
	/* the blanking is black: 0 in RGB, Cr and Cb at mid-scale in YCbCr */
	if ((dprx_mode.msa.misc0 & DP_MSA_MISC0_FMT_M) == 0u) {
		reg_wr_byte(DPRX_BLANK_R_HI, REG_FIELDS_OFF);
		reg_wr_byte(DPRX_BLANK_G_HI, REG_FIELDS_OFF);
		reg_wr_byte(DPRX_BLANK_B_HI, REG_FIELDS_OFF);
	} else {
		reg_wr_byte(DPRX_BLANK_R_HI, DPRX_BLANK_R_HI_DPF_BG_RED_YCC);
		reg_wr_byte(DPRX_BLANK_G_HI, DPRX_BLANK_G_HI_DPF_BG_GRN_YCC);
		reg_wr_byte(DPRX_BLANK_B_HI, DPRX_BLANK_B_HI_DPF_BG_BLU_YCC);
	}
}

/* every write of the byte loads the PLL's codes */
#define SCLK_LOAD                                                  \
	(reg_fval(DPRX_SCLK_CTRL_SCLKG_PLL_IN_SEL, SCLK_IN_LINK) | \
	 reg_fval(DPRX_SCLK_CTRL_SCLKG_DBUF, FIELD_ON))
/* default VCO level; phase swallow and frequency tuning are on with it */
#define VCO_LEVEL 2u
/* the factory's time after each step of the PLL's start, in ms */
#define PLL_STEP_MS 2u
#define US_PER_MS   1000u /* the unit */
/* a spare bit of the PLL the factory clears, meaning open */
#define PLL_SPARE 0x02u

static void pll_wait(void)
{
	uint8_t n;

	for (n = PLL_STEP_MS; n != 0u; n--)
		hal_delay_us(US_PER_MS);
}

/* the stream clock's PLL set up from strm_clk and calibrated; N = the link rate code */
static void strm_pll(void)
{
	reg_wr(DPRX_SCLK_PLL_PWR_REG,
	       (uint8_t)(DPRX_SCLK_PLL_PWR_REG_DPLL_PWDN_MASK | strm_clk.div_o));
	reg_fwr(DPRX_SCLK_TRACK_CTRL_SCLKG_VS_EN, FIELD_OFF);
	reg_wr_byte(DPRX_SCLK_PLL_WD,
		    reg_fval(DPRX_SCLK_PLL_WD_REG_DPLL_VCOMD, VCO_LEVEL) |
			    reg_fval(DPRX_SCLK_PLL_WD_REG_DPLL_RESERVE, FIELD_ON) |
			    reg_fval(DPRX_SCLK_PLL_WD_REG_DPLL_STOP, FIELD_ON));
	reg_upd(DPRX_SCLK_PLL_RSV_REG, PLL_SPARE, REG_FIELDS_OFF);
	sclk_pll_load(&strm_clk.pll, (uint8_t)(dprx_mode.link_bw - SCLK_CODE_LESS), SCLK_LOAD);
	reg_fwr(DPRX_SCLK_PLL_PWR_REG_DPLL_PWDN, FIELD_OFF);
	pll_wait();
	reg_fwr(DPRX_SCLK_PLL_PWR_REG_DPLL_CMPEN, FIELD_ON);
	pll_wait();
	reg_fwr(DPRX_SCLK_PLL_PWR_REG_DPLL_CALLCH, FIELD_ON);
	pll_wait();
	sclk_pll_cal(strm_clk.pll.m, SCLK_PUMP_LINK);
}

/* the tracking codes: integral 4 and proportional 7FFF while it pulls in, then 2 and strm_clk's */
#define TRACK_I_FAST 4u
#define TRACK_I_FINE 2u
#define TRACK_P_FAST 0x7FFFu
/* phase error limits of the not-locked flag */
#define TRACK_LIMIT      0x3Fu
#define TRACK_LIMIT_SLOW 0x7Fu
#define TRACK_LIMIT_FINE 0x1Fu

static void track_codes(uint8_t i, uint16_t p)
{
	reg_wr_byte(DPRX_SCLK_TRACK_I_HI, REG_FIELDS_OFF);
	reg_wr_byte(DPRX_SCLK_TRACK_I_MID, REG_FIELDS_OFF);
	reg_wr(DPRX_SCLK_TRACK_I_LO_REG, i);
	reg_wr_byte(DPRX_SCLK_TRACK_P_HI, REG_FIELDS_OFF);
	reg_wr(DPRX_SCLK_TRACK_P_MID_REG, HI8(p));
	reg_wr(DPRX_SCLK_TRACK_P_LO_REG, LO8(p));
}

/* a new look at the tracking: the not-locked flag cleared, the phase error limit set */
static void track_look(uint8_t limit)
{
	reg_wr_byte(DPRX_SCLK_TRACK_PE, DPRX_SCLK_TRACK_PE_SCLKG_VS_PE_LOOK);
	reg_wr(DPRX_SCLK_TRACK_LOCK_REG,
	       (uint8_t)(DPRX_SCLK_TRACK_LOCK_SCLKG_VS_NLOCK_MASK | limit));
}

static void track_fast(void)
{
	reg_wr_byte(DPRX_SCLK_SDM, reg_fval(DPRX_SCLK_SDM_SDM_EN, FIELD_ON) |
					   reg_fval(DPRX_SCLK_SDM_HS_TRACKING_MODE, FIELD_ON));
	track_codes(TRACK_I_FAST, TRACK_P_FAST);
	reg_fwr_rt(DPRX_SCLK_TRACK_EVERY_SCLKG_VS_PERX_EN, strm_clk.every);
	/* by the H sync, single steps */
	reg_wr_byte(DPRX_SCLK_TRACK_CTRL,
		    reg_fval(DPRX_SCLK_TRACK_CTRL_SCLKG_VS_EN, FIELD_ON) |
			    reg_fval(DPRX_SCLK_TRACK_CTRL_VS_HS_SEL, FIELD_ON) |
			    reg_fval(DPRX_SCLK_TRACK_CTRL_PE_TRAIL_NEW_MODE, FIELD_ON));
	reg_wr_byte(DPRX_SCLK_CTRL, SCLK_LOAD);
	track_look(strm_clk.slow != 0u ? TRACK_LIMIT_SLOW : TRACK_LIMIT);
}

/* the made VB-ID's place, first and last count */
#define MADE_VBID_AT 2u

static void track_fine(void)
{
	track_codes(TRACK_I_FINE, strm_clk.track_p);
	PUT16(DPRX_SCLK_HALF_LINE, strm_clk.half_line);
	reg_fwr(DPRX_SCLK_VBID_MANUAL_VBID_SEL, FIELD_ON);
	reg_wr_byte(DPRX_MADE_VBID, reg_fval(DPRX_MADE_VBID_BE_START_NUM, MADE_VBID_AT) |
					    reg_fval(DPRX_MADE_VBID_BE_END_NUM, MADE_VBID_AT));
	reg_wr_byte(DPRX_SCLK_SDM, reg_fval(DPRX_SCLK_SDM_SDM_EN, FIELD_ON) |
					   reg_fval(DPRX_SCLK_SDM_HS_TRACKING_NEW_MODE, FIELD_ON));
	track_look(TRACK_LIMIT_FINE);
}

/* the video FIFO ran over or empty since the last fifo_clear() */
static bool fifo_fault(void)
{
	return (reg_rd(DPRX_PIXGEN_FIFO_REG) &
		(DPRX_PIXGEN_FIFO_VFIFO_UDFL_MASK | DPRX_PIXGEN_FIFO_VFIFO_OVFL_MASK)) != 0u;
}

/* a write of 1 clears the flags; the first-overflow bit with them, as the factory */
static void fifo_clear(void)
{
	reg_wr(DPRX_PIXGEN_FIFO_REG, DPRX_PIXGEN_FIFO_VFIFO_UDFL_MASK |
					     DPRX_PIXGEN_FIFO_VFIFO_OVFL_MASK |
					     DPRX_PIXGEN_FIFO_VFIFO_OVFL_PRI_MASK);
}

/* the record is a picture the scaler can take (or one the policy refuses): the service hears it */
static void strm_shown(uint8_t step)
{
	strm.step = step;
	strm.looks = FAULTS_MAX;
	dprx_mode.state = DPRX_MODE_OK;
	dprx_mode.err = E_OK;
	dprx_mode.gen++;
}

/* RGB or YCbCr of any depth: what the receiver hands on, the policy refuses the rest */
static bool strm_taken(void)
{
	return (dprx_mode.msa.misc1 & DP_MSA_MISC1_Y_ONLY) == 0u;
}

/*
 * dp_msa_check() of the description just read, and the numbers of its set-up in strm_clk: a stream
 * the receiver cannot make a timing for is refused with its reason (DP_MSA_MADE). One component
 * alone needs no numbers, the policy refuses it (in_dp_policy_in()).
 */
static uint8_t strm_check(void)
{
	uint8_t why =
		dp_msa_check(&dprx_mode.msa, dprx_mode.link_bw, dprx_mode.lanes, &dprx_mode.t);

	if (why == DP_MSA_OK && strm_taken() &&
	    !dp_clk_plan(&dprx_mode.t, dprx_mode.link_bw, strm_depth(), &strm_clk))
		return DP_MSA_MADE;
	return why;
}

/* the set-up of the description just accepted (dprx_mode.t), up to the first look */
static void strm_start(void)
{
	if (!strm_taken()) {
		strm_shown(STEP_DARK);
		return;
	}
	if (field_wait())
		return;
	strm_next(STEP_FAST);
	/* a FIFO fault is watched here (fifo_fault()): the chip does not switch the output off */
	reg_upd(DPRX_VIDEO_WD_REG,
		DPRX_VIDEO_WD_VWD_BY_VFIFO_OVF_EN_MASK | DPRX_VIDEO_WD_VWD_BY_VFIFO_UDF_EN_MASK,
		REG_FIELDS_OFF);
	measure_input_dp();
	/* the periods as the HDMI input's measure gives them: measure clocks of a line, lines */
	LDIV.n = (uint32_t)CHIP_MEAS_CLK_KHZ * dprx_mode.t.h_total;
	LDIV.d = dprx_mode.t.pixel_khz;
	long_div_far();
	dprx_mode.t.h_period = (uint16_t)LDIV.q;
	dprx_mode.t.v_period = dprx_mode.t.v_total;
	dprx_mode.vary = dprx_caps_varies();
	field_fixed();
	measure_watch_dp(&dprx_mode.t, dprx_mode.vary);
	strm_timing();
	strm_pll();
	track_fast();
}

#if POLICY_BOB
/*
 * The looks at the fields, and the set-up after the last one.
 *
 * Return: 1 when the pass is used up, 0 when no looks run.
 */
static uint8_t field_step(void)
{
	uint16_t tick = k_now16();

	if (strm.step != STEP_FIELD)
		return 0u;
	if ((uint16_t)(tick - strm.t_look) < FIELD_MS)
		return 1u;
	strm.t_look = tick;
	field_look();
	strm.looks--;
	if (strm.looks == 0u) {
		field_end();
		strm_start();
	}
	return 1u;
}
#else
#define field_step() 0u
#endif

/* one look less for the running step; after the last one the reads and the set-up start anew */
static void strm_again(void)
{
	strm.looks--;
	if (strm.looks == 0u)
		mode_drop(DPRX_MODE_NO_VIDEO);
}

/* a look at the running set-up, or at the shown picture, STEP_MS after the last */
static void strm_run(uint16_t tick)
{
	uint8_t locked;

	if (field_step())
		return;
	if (strm.step == STEP_OFF || strm.step > STEP_ON ||
	    (uint16_t)(tick - strm.t_look) < STEP_MS)
		return;
	strm.t_look = tick;
	locked = reg_ftest(DPRX_SCLK_TRACK_LOCK_SCLKG_VS_NLOCK) == 0u ? 1u : 0u;
	switch (strm.step) {
	case STEP_FAST:
		if (locked != 0u) {
			track_fine();
			strm_next(STEP_FINE);
			return;
		}
		track_look(strm_clk.slow != 0u ? TRACK_LIMIT_SLOW : TRACK_LIMIT);
		break;
	case STEP_FINE:
		if (locked != 0u) {
			reg_fwr(DPRX_GEN_CTRL_DISP_EN, FIELD_ON);
			strm_next(STEP_FILL);
			return;
		}
		track_look(TRACK_LIMIT_FINE);
		break;
	case STEP_FILL:
		fifo_clear();
		strm_next(STEP_CHECK);
		return;
	case STEP_ON:
		if (!fifo_fault()) {
			strm.looks = FAULTS_MAX;
			return;
		}
		fifo_clear();
		break;
	default: /* STEP_CHECK */
		if (!fifo_fault()) {
			out_rgb(REG_FIELDS_ON);
			reg_fwr(DPRX_SCLK_SDM_OCLK_EN, FIELD_ON);
			measure_watch_dp_go();
			dbg_out_crc();
			strm_shown(STEP_ON);
			return;
		}
		fifo_clear();
		break;
	}
	strm_again();
}

/*
 * no trained link (state NONE) or no picture of a stream yet (NO_VIDEO): the output off, the reads
 * start anew
 */
static void mode_drop(uint8_t state)
{
	strm_off();
	rd.agree = 0u;
	if (dprx_mode.state != state)
		dprx_mode.gen++;
	dprx_mode.state = state;
	dprx_mode.why = DP_MSA_OK;
	dprx_mode.err = E_VIDEO;
}

/* the low 16 bits of an M are not those of the running reads (rd.m) */
static bool m_other(uint16_t m)
{
	/* from -M_TOL to M_TOL, as one compare over the wrap */
	return (uint16_t)(m - rd.m + M_TOL) > M_TOL + M_TOL;
}

/*
 * one read of the attributes, READ_MS after the last: true when enough reads in a row agree (@need
 * of them), once for each such run
 */
static bool msa_agree(uint16_t tick, uint8_t vbid, uint8_t need)
{
	uint8_t diff;
	uint16_t m;

	if (rd.agree != 0u && (uint16_t)(tick - rd.t_read) < READ_MS)
		return false;
	rd.t_read = tick;
	dbg_lanes();
	diff = msa_read();
	m = WORD(msa_raw, DPRX_MSA_MVID_MID, DPRX_MSA_MVID_LO);
	if (rd.agree == 0u || diff != 0u || m_other(m)) {
		rd.agree = 0u;
		rd.m = m;
		rd.vbid = vbid;
	}
	rd.vbid &= vbid;
	if (rd.agree > READ_SHOWN)
		return false;
	rd.agree++;
	return rd.agree == need;
}

/*
 * The stream side, after the training answer of the pass (seq/dprx_mac_msa.tsv): the
 * attributes are read every READ_MS, and a description that READ_N reads agree on is checked by
 * lib/dp_msa; an accepted one becomes the record's mode when its picture is out (strm_start(),
 * strm_run()). It is held while the link stays, "no video" stands for less than
 * NO_VIDEO_MS and no READ_SHOWN reads agree on another size, format or M. A size, M or N of 0
 * before that is no description yet and no refusal: the VB-ID says video before the source's first
 * attributes are in; @why keeps that check. Each read starts with its own pop-up
 * (msa_read()).
 */
void dprx_stream_poll(void) BANKED
{
	uint16_t tick = k_now16();
	uint8_t vbid;
	uint8_t why;
	bool shown = strm.step != STEP_OFF; /* the picture, or its set-up */

	if (!dp_sink_trained()) {
		mode_drop(DPRX_MODE_NONE);
		return;
	}
	vbid = reg_rd(DPRX_VBID_REG);
	dbg_vbid(vbid);
	if (REG_VTEST(DPRX_VBID_NO_VIDEO, vbid) != 0u) {
		if (!shown || (uint16_t)(tick - rd.t_video) >= NO_VIDEO_MS)
			mode_drop(DPRX_MODE_NO_VIDEO);
		return;
	}
	rd.t_video = tick;
	if (path_away())
		return; /* a held description stays */
	if (shown && sclk_taken())
		mode_drop(DPRX_MODE_NO_VIDEO); /* the other input had the clock: from the start */
	strm_run(tick);
	shown = strm.step != STEP_OFF; /* a set-up that failed ends here */
	if (!msa_agree(tick, vbid, shown ? READ_SHOWN : READ_N))
		return;
	/* no description, or M of 0, says nothing about the held one */
	if (shown && rd.m == 0u)
		return;
	msa_decode();
	if (shown && msa_new == 0u && !m_other((uint16_t)dprx_mode.msa.mvid))
		return;
	PUT_MN(dprx_mode.msa.mvid, DPRX_MSA_MVID_HI, DPRX_MSA_MVID_MID, DPRX_MSA_MVID_LO);
	PUT_MN(dprx_mode.msa.nvid, DPRX_MSA_NVID_HI, DPRX_MSA_NVID_MID, DPRX_MSA_NVID_LO);
	dprx_mode.link_bw = dp_sink_rate();
	dprx_mode.lanes = dp_sink_lanes();
	why = strm_check();
	if (why == DP_MSA_OK) {
		mode_drop(DPRX_MODE_NO_VIDEO); /* no picture of it before its set-up */
		strm_start();
	} else if (why == DP_MSA_ZERO) {
		mode_drop(DPRX_MODE_NO_VIDEO);
	} else {
		strm_off();
		/* a refused record counts as new unless state, reason and sizes are the same */
		if (dprx_mode.state != DPRX_MODE_BAD || dprx_mode.why != why || msa_new != 0u)
			dprx_mode.gen++;
		dprx_mode.state = DPRX_MODE_BAD;
		dprx_mode.err = E_MEAS;
	}
	dprx_mode.why = why;
}

void dprx_stream_drop(void) BANKED
{
	/*
	 * the registers of the VSC packet keep the last source's: a stream that
	 * sends none would take another one's depth from them (misc_read())
	 */
	reg_fwr(DPRX_SDP_RESET_VSC, FIELD_ON);
	reg_fwr(DPRX_SDP_RESET_VSC, FIELD_OFF);
	mode_drop(DPRX_MODE_NONE);
}
