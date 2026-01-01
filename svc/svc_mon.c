// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The state of the display over DDC/CI (spec/ddcci/README.md "Status codes"): what is shown, and
 * the link of the USB-C input as this end sees it. Reads only what the other blocks keep: a host
 * that asks changes nothing. Images with the USB-C input. Main context only.
 */
#include "svc/svc_mon.h"
#include "ip/ddc/ddc.h"
#include "ip/typec/typec.h"
#include "lib/dp_sink.h"
#include "lib/info_calc.h"
#include "lib/mccs.h" /* MCCS_TIMING_* */
#include "lib/pd.h"
#include "lib/settings_values.h" /* VCP_STATUS_* */
#include "svc/svc.h"

#define MON_VERSION 1u /* the meaning of these codes; a changed one counts up */

/* VCP_STATUS_PICTURE, low byte */
#define MON_PIC_NONE    0u /* no input with a known timing */
#define MON_PIC_TAKEN   1u /* a timing the display takes */
#define MON_PIC_REFUSED 2u /* a signal it refuses, the high byte says why */

#define MON_HDR_SHIFT  4u    /* VCP_STATUS_USB_C_FORMAT: SVC_HDR_**/
#define MON_INTERLACED 0x40u /* the same code */

#define MON_LINK_SHIFT 4u    /* VCP_STATUS_USB_C_LINK: IN_ST_**/
#define MON_ATTACHED   0x80u /* the same code */

#define MON_EDID_READ 0x01u /* VCP_STATUS_USB_C_SOURCE */
#define MON_ALT_MODE  0x02u /* the same code */

static uint16_t picture(void)
{
	uint8_t st = svc_hdmi_ddcci_state();

	if (st == 0u)
		return MON_PIC_TAKEN;
	if ((st & MCCS_TIMING_OUT_OF_RANGE) == 0u)
		return MON_PIC_NONE;
	st = 0u; /* the receiver gave up before a timing: no reason of the policy */
	if (svc_disp_refused())
		st = (uint8_t)svc_disp_refusal()->reason;
	return U16(st, MON_PIC_REFUSED);
}

static uint16_t lines(void)
{
	if (svc_in.field != SVC_FIELD_NONE)
		return svc_in.t.v_active * SVC_FIELDS_OF_PICTURE;
	return svc_in.t.v_active;
}

static uint16_t format(void)
{
	uint8_t v = svc_mon_dp.info.colour;

	if (svc_mon_dp.info.interlaced)
		v |= MON_INTERLACED;
	v |= (uint8_t)(svc_in_dp.hdr << MON_HDR_SHIFT);
	return U16(svc_mon_dp.info.depth, v);
}

static uint16_t link(void)
{
	uint8_t v = (uint8_t)(svc_mon_dp.status << MON_LINK_SHIFT);
	uint8_t rate = 0u;

	if (svc_mon_dp.status != IN_ST_NONE) {
		v |= dp_sink_lanes();
		rate = dp_sink_rate();
	}
	if (typec_state() == TYPEC_ATTACHED)
		v |= MON_ATTACHED;
	return U16(rate, v);
}

static uint16_t source(void)
{
	uint8_t v = 0u;

	if (ddc_dp_edid_seen() != 0u)
		v = MON_EDID_READ;
	if (pd_sink_dp(0) == PD_DP_CONFIGURED)
		v |= MON_ALT_MODE;
	return v;
}

uint16_t svc_mon_get(uint8_t code) BANKED
{
	switch (code) {
	case VCP_STATUS_VERSION:
		return MON_VERSION;
	case VCP_STATUS_PICTURE:
		return picture();
	case VCP_STATUS_USB_C_FORMAT:
		return format();
	case VCP_STATUS_USB_C_LINK:
		return link();
	case VCP_STATUS_USB_C_COUNTS:
		return U16(svc_mon_dp.links, svc_mon_dp.lost);
	case VCP_STATUS_USB_C_SOURCE:
		return source();
	default:
		break;
	}
	/* the size and the rate: of the timing there is now, a refused one too */
	if (!svc_in.known)
		return 0u;
	if (code == VCP_STATUS_WIDTH)
		return svc_in.t.h_active;
	if (code == VCP_STATUS_HEIGHT)
		return lines();
	return info_refresh_x100(svc_in.t.pixel_khz, svc_in.t.h_total, svc_in.t.v_total);
}
