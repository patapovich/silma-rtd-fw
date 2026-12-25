// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Power saving and key wake of the receiver service (spec/power/power.md P2-P4, KW2-KW7). The
 * receiver (svc/svc_hdmi.c) calls svc_hdmi_pwr_look() and svc_hdmi_pwr_step() at each of its
 * steps, svc_hdmi_pwr_wake() at a published timing or a measure start while saving and
 * svc_hdmi_pwr_key() at EV_KEY; it takes its clock wait from svc_hdmi_pwr_left(). Large model: no
 * parameter and no local kept over a call (each would be a lasting XDATA byte; DEBUG DP has none).
 * No register is written here. Code bank 5 in release images (bank 0 relief, BL-164): every call
 * out of the bank goes to the common area or to a BANKED entry; HICODE in DEBUG images, where the
 * HR writers (svc/svc_hdmi_hr.c, HICODE) are called.
 */
#include "kernel/k.h"
#include "lib/settings_values.h"
#include "svc/hr_pwr.h"
#include "svc/pwr_timing.h"
#include "svc/svc.h"
#include "svc/svc_hdmi_hr.h"
#include "svc/svc_hdmi_pwr.h"

/* (BL-164 KW4): look for the lit backlight of a key wake this often (the card's delay) */
#define RX_KEY_LOOK_MS 20u

/* ms from @since (ms since the no-signal origin) to @due, at least RX_NEXT_TICK_MS */
#define PWR_REST(since, due) ((since) >= (due) ? RX_NEXT_TICK_MS : (uint16_t)((due) - (since)))

struct rx_pwr XDATA rxp;

static uint16_t pwr_since(void)
{
	return (uint16_t)(k_now16() - rxp.t_nosig);
}

/*
 * the end of the saving, rxp.st holds the state after it: RXPW_KEYED = a key wake (power.md KW2),
 * else a source or a shown input (P4). A plain call inside the bank: no BANKED call ends a BANKED
 * entry.
 */
static void pwr_wake(void)
{
	svc_disp_wake(); /* P8, before the display service plans a published timing */
	hr_flags(0u, HRF_NOSIGNAL);
	hr_inc8(HR_PWR_WAKES);
	hr_time(HR_PWR_T_WAKE);
	if (rxp.st == RXPW_KEYED) {
		hr_put8(HR_PWR_STATE, HR_PWR_KEYWAKE);
		hr_inc8(HR_PWR_KEYWAKES);
		k_post(SVC_PANEL, EV_PNL_KEYWAKE);
	} else {
		hr_put8(HR_PWR_STATE, HR_PWR_AWAKE);
		k_post(SVC_PANEL, EV_PNL_WAKE);
		k_post(SVC_LED, EV_RUN); /* searching until the picture (P4): it may be refused */
	}
}

/* a timing or a shown input ends the saving (P4) or the key wake (KW7) */
static void pwr_end(void)
{
	uint8_t st = rxp.st;

	rxp.st = 0u; /* a later loss shows its own card */
	if (st & RXPW_SAVING) {
		pwr_wake();
	} else if (st & RXPW_KEYED) {
		hr_put8(HR_PWR_STATE, HR_PWR_AWAKE);
		k_post(SVC_LED, EV_RUN); /* the key wake kept the no-signal look */
	}
}

/**
 * svc_hdmi_pwr_left() - ms until the next no-signal step without a published timing
 *
 * The card and then the power saving; RX_KEY_LOOK_MS while a key wake waits for the backlight
 * (KW4), then keywake after the newest key (KW6).
 *
 * Context: main (svc_hdmi).
 * Return: ms, at least RX_NEXT_TICK_MS; RX_NOSIGNAL_MS once saving.
 */
uint16_t svc_hdmi_pwr_left(void) BANKED
{
	uint16_t since = pwr_since();

	if (rxp.st & RXPW_SAVING)
		return RX_NOSIGNAL_MS;
	if (rxp.st == RXPW_KEYED)
		return RX_KEY_LOOK_MS;
	if (rxp.st & RXPW_KEYED)
		return PWR_REST(since, PWR_KEYWAKE_MS);
	if (rxp.st != 0u)
		return PWR_REST(since, PWR_NOSIGNAL_MS);
	return PWR_REST(since, PWR_NOSIGNAL_CARD_MS);
}

/**
 * svc_hdmi_pwr_look() - the part of a no-signal step before the receiver's own state
 *
 * DP build (power.md "Two inputs"): a shown input is a published timing (no saving; a saving panel
 * wakes at the input service's EV_IN_PWR), the no-signal time counts from the shown input's going
 * (svc_input_nosig() keeps rxp.t_nosig); a select without a picture ends when the other input
 * holds one (power.md D4). Other builds: the constants 0, these tests compile to nothing.
 *
 * Context: main (svc_hdmi).
 * Return: true = the step ends here (also while saving), false = svc_hdmi_pwr_step() unless the
 * receiver still has a timing or tries left.
 */
bool svc_hdmi_pwr_look(void) BANKED
{
	if (svc_input_nosig(&rxp.t_nosig) != 0u) {
		pwr_end();
		return true;
	}
	if (((rxp.st & RXPW_SAVING) != 0u || pwr_since() >= PWR_NOSIGNAL_MS) &&
	    svc_input_nopic() != 0u)
		return true;
	if ((rxp.st & RXPW_SAVING) == 0u)
		return false;
	if (svc_disp_sleep() && RX_CAN_SLEEP) /* P7 */
		rxp.st |= RXPW_DARK;          /* P9 */
	return true;
}

/**
 * svc_hdmi_pwr_step() - the card and the saving of a no-signal step (power.md P2a, P2, KW4, KW6)
 *
 * No published timing PWR_NOSIGNAL_CARD_MS after HPD on or a loss: the OSD's no signal card, once;
 * PWR_NOSIGNAL_MS after it: power saving. A key wake: the card once the backlight is on, saving
 * PWR_KEYWAKE_MS after the newest key. With the setting Power saving off (P2b) the panel stays on
 * as after a key whose time starts again each time it is over, so the setting back on saves
 * PWR_KEYWAKE_MS after that key, not at once.
 *
 * Context: main (svc_hdmi, after svc_hdmi_pwr_look() returned false and with no timing or tries
 * of the receiver left).
 */
void svc_hdmi_pwr_step(void) BANKED
{
	if (rxp.st & RXPW_KEYED) {
		/* KW4: the card once the backlight is on; KW6: saving keywake after the last key */
		if (rxp.st == RXPW_KEYED && svc_panel_bl_lit()) {
			rxp.st = RXPW_KEYED | RXPW_CARDED;
			k_post(SVC_OSD, EV_OSD_KEYWAKE);
		}
		if (pwr_since() < PWR_KEYWAKE_MS)
			return;
		rxp.st = RXPW_CARDED;
	} else if (rxp.st == 0u && pwr_since() >= PWR_NOSIGNAL_CARD_MS) {
		rxp.st = RXPW_CARDED;
		k_post(SVC_OSD, EV_OSD_NOSIG);
	}
	if (pwr_since() < PWR_NOSIGNAL_MS)
		return;
	if (!RX_STANDBY && svc_set_get(SV_POWER_SAVING) == 0u) { /* a Standby is an order: C1 */
		/* P2b; a start without a source is still dark here: the card waits for the light */
		rxp.st = RXPW_KEYED;
		if (svc_panel_bl_lit())
			rxp.st = RXPW_KEYED | RXPW_CARDED;
		rxp.t_nosig = k_now16();
		return;
	}
	rxp.st |= RXPW_SAVING;
	hr_flags(HRF_NOSIGNAL, 0u);
	hr_put8(HR_PWR_STATE, HR_PWR_SAVING);
	hr_inc8(HR_PWR_SAVES);
	hr_time(HR_PWR_T_SAVE);
	k_post(SVC_PANEL, EV_PNL_SAVE);
	k_post(SVC_LED, EV_LED_SAVE);
}

/**
 * svc_hdmi_pwr_wake() - a published timing, or video at the measure start while saving
 *
 * spec/power/power.md P4, P4a: the panel's power-on while saving; KW7: the end of a key wake. The
 * LED searches until the picture is on.
 *
 * Context: main (svc_hdmi).
 */
void svc_hdmi_pwr_wake(void) BANKED
{
	pwr_end(); /* the card may come again (P4a) */
}

/**
 * svc_hdmi_pwr_key() - a press in the dark or a key event (spec/power/power.md KW2, KW5)
 *
 * While saving: the key wake (the panel's power-on without the boot backlight hold, the card once
 * lit); while awake by a key: the panel stays on keywake from now. Else nothing (the receiver owns
 * no key).
 *
 * Context: main (svc_hdmi, EV_KEY).
 * Return: true = awake by a key (the receiver looks again at once: its clock wait took the time
 * left before this key).
 */
bool svc_hdmi_pwr_key(void) BANKED
{
	if (rxp.st & RXPW_SAVING) {
		rxp.st = RXPW_KEYED;
		rxp.t_nosig = k_now16();
		pwr_wake();
		return true;
	}
	if ((rxp.st & RXPW_KEYED) == 0u)
		return false;
	rxp.t_nosig = k_now16();
	return true;
}

#if SVC_STANDBY_IMAGE
/**
 * svc_hdmi_pwr_standby() - a CEC Standby or the POWER key (spec/power/power.md C1, OF1)
 *
 * Power saving now, whatever the source sends and the setting Power saving says: the same step as
 * at the end of the no-signal time. While saving already: nothing.
 *
 * Context: main (svc_hdmi, EV_CEC, EV_POWER_KEY).
 */
void svc_hdmi_pwr_standby(void) BANKED
{
	if (rxp.st & RXPW_SAVING)
		return;
	rxp.st = RXPW_CARDED | RXPW_STANDBY; /* no card */
	rxp.t_nosig = (uint16_t)(k_now16() - PWR_NOSIGNAL_MS);
	svc_hdmi_pwr_step();
	rxp.t_nosig = k_now16();
}

/**
 * svc_hdmi_pwr_view() - a source asks for its picture, or a key after a Standby (C4, C5, OF3)
 *
 * While saving: the panel's power-on as for a source (P4: the backlight waits for the picture, or
 * the boot hold), the panel then stays on for keywake without a timing, the card once it is lit.
 * Awake: the no-signal time starts again.
 *
 * Context: main (svc_hdmi, EV_CEC, EV_KEY).
 * Return: true = woken, the receiver looks for the source at once.
 */
bool svc_hdmi_pwr_view(void) BANKED
{
	rxp.t_nosig = k_now16();
	if ((rxp.st & RXPW_SAVING) == 0u)
		return false;
	rxp.st = 0u;
	pwr_wake();
	rxp.st = RXPW_KEYED;
	return true;
}
#endif
