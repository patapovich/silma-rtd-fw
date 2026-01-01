// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The transfer function of a DP source (design:hdr), as svc/svc_hdmi_glitch.c does it for the HDMI
 * input: with the setting HDR On the source's DRM InfoFrame is looked at every PKT_WATCH_MS and its
 * answer goes to svc_in_dp.hdr, and to svc_in.hdr while the DP input is shown. A change is no
 * glitch: the picture stays and svc_disp_pic changes its colour stages (EV_SET_PICTURE). DP images
 * with the setting HDR (lib/colour_image.h). Main context, code bank 7 with ip/dp_rx/dp_sdp.c.
 */
#include "ip/dp_rx/dp_sdp.h"
#include "ip/in/in.h"
#include "kernel/k.h"
#include "lib/colour_image.h" /* SILMA_HDR_IN */
#include "lib/settings_values.h"
#include "svc/rx_timing.h"
#include "svc/svc.h"

#if SILMA_HDR_IN
STATIC_ASSERT(DPRX_HDR_SDR == SVC_HDR_NONE && DPRX_HDR_PQ == SVC_HDR_PQ &&
		      DPRX_HDR_HLG == SVC_HDR_HLG,
	      "the codes of the receiver are those of svc_in");

static struct {
	uint16_t t_look; /* tick of the last look */
	uint16_t t_seen; /* tick of the last look that found the InfoFrame */
} XDATA dp_hdr;

/*
 * The transfer function now; the one in force stays HDR_KEEP_MS without an InfoFrame. The setting
 * Off counts as none: its new EDID makes the source train again at once, and tables that change at
 * that time held the answers to it up (the source took the last training's)
 */
static uint8_t hdr_now(uint16_t tick)
{
	uint8_t v = DPRX_HDR_NO_PACKET;

	if (svc_set_get(SV_HDR) != 0u)
		v = dprx_sdp_hdr();
	else
		dprx_sdp_forget(); /* no packet of now counts at the next On */
	if (v != DPRX_HDR_NO_PACKET) {
		dp_hdr.t_seen = tick;
		return v;
	}
	if ((uint16_t)(tick - dp_hdr.t_seen) < HDR_KEEP_MS)
		return svc_in_dp.hdr;
	return SVC_HDR_NONE;
}

/* no function, and the last packet of this source is not the next one's */
static void hdr_forget(void)
{
	svc_in_dp.hdr = SVC_HDR_NONE;
	dprx_sdp_forget();
}

/**
 * svc_dp_hdr() - one main loop pass of the DP input's transfer function
 * @st: IN_ST_* of the pass; IN_ST_NONE while an HPD low is told: the source trains again soon
 *
 * Nothing is told without a stream: the colour stages take some ms to change, and a source that
 * trains in that time reads the answers of its last training. An input that is lost, or whose
 * stream ends with the setting Off (the pulse of the new EDID), forgets its function in silence:
 * the next picture brings the one of its own record (svc/svc_dp.c dp_feed()).
 *
 * Context: main (svc_dp_pass(), while the receiver runs); BANKED: code bank 7.
 */
void svc_dp_hdr(uint8_t st) BANKED
{
	uint16_t tick = k_now16();
	uint8_t v;

	if (!svc_in_dp.known) {
		hdr_forget();
		return;
	}
	if (st != IN_ST_VIDEO) {
		if (svc_set_get(SV_HDR) == 0u)
			hdr_forget();
		return;
	}
	if ((uint16_t)(tick - dp_hdr.t_look) < PKT_WATCH_MS)
		return;
	dp_hdr.t_look = tick;
	v = hdr_now(tick);
	svc_in_dp.hdr = v;
	if (svc_input_named() != SVC_NAMED_DP || svc_in.hdr == v)
		return;
	svc_in.hdr = v;
	k_post(SVC_SET, EV_SET_PICTURE);
}
#endif
