// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The audio settings and the served EDID (spec/audio/README.md S10): Audio On puts the audio blocks
 * into the EDID and brings the output up with the stored volume and mute, Audio Off takes both
 * away; HDR On puts the HDR blocks there (design:hdr), variable refresh On its own (design:vrr).
 * The source reads a changed EDID after a hot-plug pulse. The pulse starts while the settings store
 * leaves the flash alone, and never before the receiver service has raised the line: until then the
 * new bytes are there for the first read. Main context, code bank 5 (bank 7 holds the output, the
 * tile pool and the updater); the images of svc/svc_audio_run.c, whose step runs
 * svc_audio_edid_step().
 */
#include "ip/ddc/ddc.h"
#include "kernel/k.h"
#include "lib/colour_image.h" /* SILMA_HDR_IN */
#include "lib/edid_feat.h"
#include "lib/settings_values.h"
#include "svc/svc.h"
#include "svc/svc_audio.h"

/*
 * a DP image serves a copy to the USB-C input (ip/ddc/ddc_dp.c). Its source is told HPD low first;
 * the high follows in a later pass of svc/svc_dp.c, so never before the copy is done, and a
 * read that met the copy is made again after it
 */
#if SILMA_DP
#define AUD_EDID_DP(vary)          \
	do {                       \
		svc_dp_replug();   \
		ddc_dp_edid(vary); \
	} while (0)
#else
#define AUD_EDID_DP(vary) ((void)(vary))
#endif

/* hot-plug low before it rises: as the receiver's start (svc/svc_hdmi.c RX_HPD_LOW_MS) */
#define AUD_HPD_LOW_MS 200u /* over the 100 ms */

/* in the linker area: cleared at boot, when the EDID is the table without a feature */
static struct {
	uint8_t set;    /* EDID_FEAT_* the settings ask for */
	uint8_t want;   /* EDID_FEAT_* the EDID shall have */
	uint8_t have;   /* EDID_FEAT_* it has */
	uint8_t low;    /* 1 = the hot-plug line is held low here */
	uint16_t t_low; /* since then */
} XDATA aud_set;

/**
 * svc_audio_edid_step() - bring the served EDID to the wanted features, end the hot-plug pulse
 * @see: AUD_SEE_* bits of svc_audio_tick()
 *
 * A copy that does not read back leaves the EDID not served, with the EDID error bit set
 * (ip/ddc/ddc_feat.c).
 *
 * The pulse: the line goes low, the next step writes the copy, the line rises AUD_HPD_LOW_MS later.
 *
 * Context: main (svc/svc_audio_run.c, code bank 7); BANKED: code bank 5.
 * Return: AUD_DO_* bits
 */
uint8_t svc_audio_edid_step(uint8_t see) BANKED
{
	if (aud_set.want != aud_set.have && svc_set_writing() == 0u) {
		if ((see & AUD_SEE_HPD) != 0u && aud_set.low == 0u) {
			aud_set.low = 1u;
			/* asked back before the copy: the line still stays low for its time */
			aud_set.t_low = k_now16();
			return AUD_DO_HPD_LOW | AUD_DO_STEP;
		}
		aud_set.have = aud_set.want;
		/* cppcheck-suppress knownConditionTrueFalse ; the read-back can fail */
		if (ddc_edid_features(aud_set.have) != 0u)
			AUD_EDID_DP(aud_set.have & EDID_FEAT_VRR);
		/* a change inside a pulse starts its low time again */
		aud_set.t_low = k_now16();
	} else if (aud_set.low != 0u && aud_set.want == aud_set.have &&
		   (uint16_t)(k_now16() - aud_set.t_low) >= AUD_HPD_LOW_MS) {
		aud_set.low = 0u;
		return AUD_DO_HPD_HIGH;
	}
	return (aud_set.low != 0u || aud_set.want != aud_set.have) ? AUD_DO_STEP : 0u;
}

/**
 * svc_audio_edid() - ask for an EDID with these features
 * @feat: EDID_FEAT_* bits
 *
 * Context: main; BANKED: code bank 5.
 */
void svc_audio_edid(uint8_t feat) BANKED
{
	aud_set.want = feat;
	k_timer_start(TMR_AUDIO, AUD_STEP_MS);
}

void svc_audio_values(const uint8_t XDATA *live) BANKED
{
	uint8_t feat = live[SV_AUDIO] == AUD_SET_ON ? EDID_FEAT_AUDIO : 0u;
	uint8_t vol = live[SV_VOLUME];

	if (SILMA_HDR_IN && live[SV_HDR] != 0u)
		feat |= EDID_FEAT_HDR;
	/*
	 * no block in the HDMI EDID yet: the pulse makes the source start anew, that lock takes the
	 * setting. In a DP image it is for the source of the USB-C input alone
	 */
	if ((live[SV_VRR] | live[SV_FREESYNC]) != 0u)
		feat |= EDID_FEAT_VRR;
	if (feat != aud_set.set) {
		svc_audio_edid(feat);
		if (((feat ^ aud_set.set) & EDID_FEAT_AUDIO) != 0u)
			svc_audio_out((feat & EDID_FEAT_AUDIO) != 0u ? 1u : 0u);
	}
	if ((feat & EDID_FEAT_AUDIO) != 0u) {
		if (live[SV_AUDIO_MUTE] != 0u)
			vol |= AUD_VOL_MUTE;
		(void)svc_audio_vol(vol);
	}
	/* last: a BANKED function that ends with a BANKED call does not link (sdcc_banked_jump) */
	aud_set.set = feat;
}
