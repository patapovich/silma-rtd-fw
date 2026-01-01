// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Firmware menu (spec/keys/README.md "Menu in the firmware"): the state machine lib/osd_menu over
 * the board's menu table (board/<board>/menu_cfg.c, generated from spec/osd/menu.tsv,
 * spec/menu/values.tsv and spec/menu/consumers.tsv). The keys service hands it every logical
 * event and its sample time; the change record of each step goes to the OSD service (page, value,
 * edit state, quick card) and each changed value to its consumer and to the settings store
 * (svc/svc_set.c, spec/settings/README.md SL.SOURCE: values_put() is its one hook; the store's
 * load and DDC/CI changes come back through svc_menu_values()). Drawing that the OSD
 * refuses while a page builds or a state change plays (E_ORDER) waits in draw and is tried again
 * at the next key sample. Code bank 4; its caller, the keys
 * service, is in bank 7.
 */
#include "menu_cfg.h"
#include "ip/colour/colour_presets.h" /* COLOUR_PRESET_* */
#include "ip/colour/colour_range.h"   /* RANGE_* */
#include "ip/colour/colour_sharp.h"   /* SHARP_* settings */
#include "ip/colour/colour_srgb.h"    /* COLOUR_GAMMA_* */
#include "ip/colour/srgb.h"           /* COLOUR_SRGB_IMAGE */
#include "ip/osd/osd_tables.h"
#include "ip/osd/osd_tiles.h"
#include "kernel/k.h"
#include "lib/key_event.h"
#include "lib/osd_menu.h"
#include "lib/policy_limits.h"
#include "lib/records.h"
#include "lib/settings_log.h" /* SLOG_VALUES: SV_LED_MENU */
#include "lib/settings_values.h"
#include "svc/svc.h"
#include "svc/svc_calib.h" /* svc_calib_table() */
#include "svc/svc_vcp.h"   /* svc_vcp_preset(), SV_IS_USER() */

STATIC_ASSERT(BOARD_MENU_SLOTS <= MENU_SLOTS, "the board's value slots fit lib/osd_menu");
STATIC_ASSERT(BOARD_MENU_PAGES <= MENU_PAGES_MAX, "the board's pages fit lib/osd_menu");

/* draw bits: OSD work waiting for a built page (interface codes) */
#define MENU_DRAW_EDIT (1u << 0u) /* the edit state of the selected row (svc_osd_redraw_edit()) */
#define MENU_DRAW_VALUES                                                         \
	(1u << 1u) /* every value row of the shown page (svc_osd_redraw_value()) \
		    */

/* the store value of a two-state row (spec/settings/values.tsv: 1 = on / compact, 0 = off / full)
 */
#define STORE_OFF 0u
#define STORE_ON  1u

/*
 * the aspect setting id (design:aspect; the store keeps the id) of each choice of the Aspect row,
 * in the menu's choice order (spec/osd/menu.tsv)
 */
static const uint8_t CODE aspect_id[] = {
	[MENU_VAL_ASPECT_FULL] = POLICY_ASPECT_FULL,
	[MENU_VAL_ASPECT_KEEP] = POLICY_ASPECT_AUTO,
	[MENU_VAL_ASPECT_ZOOM] = POLICY_ASPECT_ZOOM,
	[MENU_VAL_ASPECT_1_1] = POLICY_ASPECT_NATIVE,
	[MENU_VAL_ASPECT_INTEGER] = POLICY_ASPECT_INT,
	[MENU_VAL_ASPECT_SQUARE] = POLICY_ASPECT_INT_SQUARE,
};

STATIC_ASSERT(MENU_VAL_SHARPNESS_OFF == SHARP_OFF && MENU_VAL_SHARPNESS_4 == SHARP_SETTING_MAX,
	      "the Sharpness choices are the setting codes");
STATIC_ASSERT(MENU_VAL_COLOUR_NATIVE - COLOUR_PRESET_NATIVE == 0u &&
		      MENU_VAL_COLOUR_NEUTRAL - COLOUR_PRESET_NEUTRAL == 0u &&
		      MENU_VAL_COLOUR_WARM - COLOUR_PRESET_WARM == 0u &&
		      MENU_VAL_COLOUR_COOL - COLOUR_PRESET_COOL == 0u &&
		      MENU_VAL_COLOUR_SRGB - COLOUR_PRESET_SRGB == 0u &&
		      MENU_VAL_COLOUR_USER - COLOUR_PRESET_USER == 0u &&
		      MENU_VAL_COLOUR_CALIBRATED - COLOUR_PRESET_CALIBRATED == 0u,
	      "the Colour choices are the preset ids, the stored calibration the last one");
STATIC_ASSERT(OSD_PG_LOAD_COUNT - MENU_VAL_COLOUR_CALIBRATED == 1u,
	      "a name for every Colour choice");
STATIC_ASSERT(BOARD_MENU_SLOT_COLOUR_TEMP - BOARD_MENU_SLOT_COLOUR < BOARD_MENU_SLOTS,
	      "svc_menu_values() has the Colour value before the rows that need it");
STATIC_ASSERT(MENU_VAL_INPUT_RANGE_AUTO - RANGE_AUTO == 0u &&
		      MENU_VAL_INPUT_RANGE_LIMITED - RANGE_LIMITED == 0u &&
		      MENU_VAL_INPUT_RANGE_FULL - RANGE_FULL == 0u,
	      "the Input range choices are the setting codes");
STATIC_ASSERT(MENU_VAL_GAMMA_NATIVE - COLOUR_GAMMA_NATIVE == 0u &&
		      MENU_VAL_GAMMA_2_0 - COLOUR_GAMMA_LOW == 0u &&
		      MENU_VAL_GAMMA_2_2 - COLOUR_GAMMA_MID == 0u &&
		      MENU_VAL_GAMMA_2_4 - COLOUR_GAMMA_HIGH == 0u &&
		      MENU_VAL_GAMMA_SRGB - COLOUR_GAMMA_SRGB == 0u,
	      "the Gamma choices are the setting codes");
/*
 * the row Temperature counts in steps of COLOUR_TEMP_INC from 0 K on, the store value
 * SV_COLOUR_TEMP from COLOUR_TEMP_BASE on
 */
#define TEMP_ROW_BASE (COLOUR_TEMP_BASE / COLOUR_TEMP_INC)
STATIC_ASSERT(COLOUR_TEMP_BASE % COLOUR_TEMP_INC == 0u, "the row shows whole steps");
STATIC_ASSERT(sizeof(aspect_id) == POLICY_ASPECT_COUNT, "the menu offers every aspect setting");

/*
 * a consumer with a row in this board's menu (a constant: tools/gen_keys.py names a consumer
 * without an enabled row MENU_USE_ABSENT, so its branch compiles to nothing)
 */
#define MENU_HAS(use) ((use) != MENU_USE_ABSENT)

/*
 * The LED page (spec/led_menu.md "Page and rows"): the store owns the values and the derived
 * Preset, the menu keeps the choice indexes and passes them on unchanged (the same order,
 * tests/host/test_svc_menu.c) as the LED fields SV_LED_MENU + enum led_menu_field (svc/svc.h). The
 * row State is the menu's own: it picks the state whose Colour, Style and Level the page shows. A
 * board without LEDs has no LED consumer. A one-LED board (Colour On | Off, no Swap row:
 * tools/osd_design.py board_rows) needs a choice map here first: this check stops its build.
 */
#define LED_ROWS MENU_HAS(MENU_USE_LED_STATE)
/* the choice State has when the page opens: Picture (spec/osd/menu.tsv) */
#define LED_STATE_FIRST 0u
STATIC_ASSERT(!LED_ROWS || MENU_HAS(MENU_USE_LED_SWAP), "a one-LED menu needs a choice map");
STATIC_ASSERT(LED_MF_PIC_LEVEL - LED_MF_PIC_COLOUR == LED_MF_NOSIG_LEVEL &&
		      LED_MF_SEARCH_LEVEL - LED_MF_SEARCH_COLOUR == LED_MF_NOSIG_LEVEL &&
		      LED_MF_PIC_STYLE - LED_MF_PIC_COLOUR == LED_MF_NOSIG_STYLE &&
		      LED_MF_SEARCH_STYLE - LED_MF_SEARCH_COLOUR == LED_MF_NOSIG_STYLE &&
		      LED_MF_NOSIG_COLOUR == 0,
	      "the three fields of every state in one order");
STATIC_ASSERT(SV_LED_SEARCH - SV_LED_PICTURE == 1u && SV_LED_NOSIGNAL - SV_LED_SEARCH == 1u,
	      "the states' store values in the order of the row State");

/* the first LED field of each choice of the row State (spec/osd/menu.tsv: Picture, Searching, ...)
 */
static const uint8_t CODE led_state_field[] = {
	LED_MF_PIC_COLOUR,
	LED_MF_SEARCH_COLOUR,
	LED_MF_NOSIG_COLOUR,
};

/* L12: the one state of the service; the bench reads it by symbol (DEBUG images) */
static struct {
	uint8_t err;    /* E_* of the start (a refused page table) */
	uint8_t oerr;   /* E_* of the last OSD verb that was not E_ORDER */
	uint8_t draw;   /* MENU_DRAW_* waiting */
	uint8_t omode;  /* enum svc_osd_edit_mode the OSD shows for erow */
	uint8_t erow;   /* menu row of that edit state */
	uint8_t steps;  /* events that changed the menu (wraps): the bench's key proof */
	uint8_t preset; /* svc_menu_values(): the Colour value of this pass */
	uint8_t up;     /* svc_menu_start() ran: the store's values may come in */
	uint8_t ev;     /* the key event of the last step (choice_put() steps it again) */
	uint8_t led;    /* the LEDs show the state of the LED page's row State (led_page()) */
	struct menu_change ch;
	/*
	 * svc_menu_values(): the slot it looks at and its value before. Here, not in registers it
	 * would save round the consumer's call: a key change goes through it at its deepest
	 */
	uint8_t slot;
	uint8_t old;
} XDATA menu_svc;

/* the OSD row number of menu row @r of the shown page (spec/osd/menu.tsv: title = row 0) */
static uint8_t osd_row(uint8_t r)
{
	return (uint8_t)(r + board_menu_osd_row0[osd_menu_page()]);
}

/* the value of slot @s (BOARD_MENU_SLOT_*), @dflt when this menu has no such row */
static uint8_t value_of(uint8_t s, uint8_t dflt)
{
	return s < BOARD_MENU_SLOTS ? osd_menu_value(s) : dflt;
}

/* the LED field of the consumer @use of an LED row, LED_MF_COUNT for another consumer */
static uint8_t led_field(uint8_t use)
{
	if (use == MENU_USE_LED_PRESET)
		return LED_MF_PRESET;
	if (use == MENU_USE_LED_SWAP)
		return LED_MF_SWAP;
	if (use == MENU_USE_LED_COLOUR)
		return led_state_field[value_of(BOARD_MENU_SLOT_LED_STATE, LED_STATE_FIRST)];
	if (use == MENU_USE_LED_LEVEL)
		return (uint8_t)(led_state_field[value_of(BOARD_MENU_SLOT_LED_STATE,
							  LED_STATE_FIRST)] +
				 LED_MF_NOSIG_LEVEL);
	if (use == MENU_USE_LED_STYLE)
		return (uint8_t)(led_state_field[value_of(BOARD_MENU_SLOT_LED_STATE,
							  LED_STATE_FIRST)] +
				 LED_MF_NOSIG_STYLE);
	return LED_MF_COUNT;
}

/*
 * the store row (spec/settings/values.tsv) of value slot @s (column store of
 * spec/menu/consumers.tsv), SV_LED_MENU + field for an LED row; SV_NONE for a value the store does
 * not keep (MENU_USE_NONE, the LED page's State, and the DP builds' input select: a request, not
 * the store's input index)
 */
static uint8_t store_row(uint8_t s)
{
	uint8_t f;

	if (LED_ROWS) {
		f = led_field(board_menu_use[s]);
		if (f != LED_MF_COUNT)
			return (uint8_t)(SV_LED_MENU + f);
	}
	return board_menu_store[s];
}

/*
 * menu value @v of consumer @use as the store keeps it: the two-state rows keep 1 = on / compact
 * (spec/settings/values.tsv), Aspect the setting id, Transparency SVC_OSD_BLEND_*; Brightness and
 * Contrast (per cent), Colour, Orientation, Position, Quick card, Rocker direction and Sharpness
 * (the same choice order in spec/osd/menu.tsv and spec/settings/values.tsv), Volume and Mute keep
 * the menu value itself, like Input range, Gamma and the numbers of the colour pages but
 * Temperature (TEMP_ROW_BASE); Audio keeps its own On
 */
static uint8_t to_store(uint8_t use, uint8_t v)
{
	if (use == MENU_USE_SIGNAL_INFO)
		return v == MENU_VAL_SIGNAL_INFO_ON ? STORE_ON : STORE_OFF;
	if (use == MENU_USE_SIGNAL_DELAY)
		return v == MENU_VAL_SIGNAL_DELAY_ON ? STORE_ON : STORE_OFF;
	if (use == MENU_USE_POWER_SAVING)
		return v == MENU_VAL_POWER_SAVING_ON ? STORE_ON : STORE_OFF;
	if (use == MENU_USE_PICTURE_EDIT)
		return v == MENU_VAL_PICTURE_EDIT_COMPACT ? STORE_ON : STORE_OFF;
	if (use == MENU_USE_OSD_BLEND)
		/* choices High | Low | Off, the store has Off first */
		return v == MENU_VAL_OSD_BLEND_OFF ? SVC_OSD_BLEND_OFF : (uint8_t)(v + 1u);
	if (use == MENU_USE_ASPECT)
		return aspect_id[v]; /* v: a choice of the row (lib/osd_menu keeps it in range) */
	if (use == MENU_USE_COLOUR_TEMP)
		return (uint8_t)(v - TEMP_ROW_BASE);
	if (MENU_HAS(MENU_USE_AUDIO) && use == MENU_USE_AUDIO)
		return v != 0u ? AUD_SET_ON : STORE_OFF; /* choices Off | On */
	return v;
}

/* store value @x of consumer @use as the menu shows it (the reverse of to_store()) */
static uint8_t from_store(uint8_t use, uint8_t x)
{
	uint8_t v;

	if (use == MENU_USE_SIGNAL_INFO)
		return x == STORE_ON ? MENU_VAL_SIGNAL_INFO_ON : MENU_VAL_SIGNAL_INFO_OFF;
	if (use == MENU_USE_SIGNAL_DELAY)
		return x == STORE_ON ? MENU_VAL_SIGNAL_DELAY_ON : MENU_VAL_SIGNAL_DELAY_OFF;
	if (use == MENU_USE_POWER_SAVING)
		return x == STORE_ON ? MENU_VAL_POWER_SAVING_ON : MENU_VAL_POWER_SAVING_OFF;
	if (use == MENU_USE_PICTURE_EDIT)
		return x == STORE_ON ? MENU_VAL_PICTURE_EDIT_COMPACT : MENU_VAL_PICTURE_EDIT_FULL;
	if (use == MENU_USE_OSD_BLEND)
		return x == SVC_OSD_BLEND_OFF ? MENU_VAL_OSD_BLEND_OFF : (uint8_t)(x - 1u);
	if (use == MENU_USE_ASPECT) {
		/* the store range-checks the id, so one choice has it */
		for (v = MENU_VAL_ASPECT_FULL; v < MENU_VAL_ASPECT_SQUARE; v++)
			if (aspect_id[v] == x)
				break;
		return v;
	}
	if (use == MENU_USE_COLOUR_TEMP)
		return (uint8_t)(x + TEMP_ROW_BASE);
	/* every store value but On works as Off (spec/settings/values.tsv audio) */
	if (MENU_HAS(MENU_USE_AUDIO) && use == MENU_USE_AUDIO)
		return x == AUD_SET_ON ? 1u : 0u;
	return x;
}

/*
 * values_apply() - a changed value to its consumer
 * @s: value slot
 *
 * Return: E_OK, or the consumer's refusal (the caller puts the old value back).
 */
static uint8_t values_apply(uint8_t s)
{
	uint8_t use = board_menu_use[s];
	uint8_t v = osd_menu_value(s);

	if (use == MENU_USE_BRIGHTNESS) {
		/* the quick card shows it, the backlight takes it */
		svc_osd_bright(v);
		svc_bl_brightness(v);
	} else if (use == MENU_USE_ORIENTATION) {
		/* the choice index = OSD orientation 0..3; the page builds again in it */
		menu_svc.omode = SVC_OSD_EDIT_OFF;
		menu_svc.draw |= MENU_DRAW_VALUES | MENU_DRAW_EDIT;
		return svc_osd_orient(v);
	} else if (use == MENU_USE_OSD_POSITION) {
		/* the choice index = the preset; the menu goes there now */
		return svc_osd_place(v);
	} else if (use == MENU_USE_QUICK_PLACE) {
		svc_osd_card_place(v); /* choices Bottom | At menu = 0, 1 */
	} else if (use == MENU_USE_OSD_BLEND) {
		svc_osd_blend(to_store(use, v));
	} else if (use == MENU_USE_SIGNAL_INFO || use == MENU_USE_SIGNAL_DELAY) {
		/* constant arguments: a computed bool would take an IRAM bit */
		if (value_of(BOARD_MENU_SLOT_SIGNAL_INFO, MENU_VAL_SIGNAL_INFO_OFF) ==
		    MENU_VAL_SIGNAL_INFO_ON) {
			if (value_of(BOARD_MENU_SLOT_SIGNAL_DELAY, MENU_VAL_SIGNAL_DELAY_OFF) ==
			    MENU_VAL_SIGNAL_DELAY_ON)
				svc_osd_card(true, true);
			else
				svc_osd_card(true, false);
		} else {
			svc_osd_card(false, false);
		}
	} else if (use == MENU_USE_ASPECT) {
		/* a shown picture is planned again (black for the set-up), the menu stays up */
		return svc_disp_aspect_set(aspect_id[v]);
	} else if (use == MENU_USE_COLOUR) {
		/* an image without the preset: refused, so a key goes on to the next choice */
		if ((!COLOUR_SRGB_IMAGE && v == MENU_VAL_COLOUR_SRGB) ||
		    (!SILMA_COLOUR_USER && v == MENU_VAL_COLOUR_USER))
			return E_ARG;
		/* the page names it; a page built again opens in its list state */
		if (svc_osd_choice(v) != 0u) {
			menu_svc.omode = SVC_OSD_EDIT_OFF;
			menu_svc.draw |= MENU_DRAW_VALUES | MENU_DRAW_EDIT;
		}
	} else if (MENU_HAS(MENU_USE_INPUT_SEL) && use == MENU_USE_INPUT_SEL) {
		/*
		 * DP builds: the choice index is the select code (svc/svc_input.c checks it), the
		 * request of C5 40 taken at the receiver's next pass; a one-input menu has no such
		 * row, so this branch is constant false there (spec/osd/README.md "Input rows in
		 * DP builds")
		 */
		svc_input_select(v);
	}
	/*
	 * MENU_USE_CONTRAST, MENU_USE_COLOUR, MENU_USE_SHARPNESS and the rows of the colour pages:
	 * the store hands the value to the display service, those of the page Audio to the audio
	 * service;
	 * MENU_USE_PICTURE_EDIT: lib/osd_menu reads its slot itself; MENU_USE_ROCKER,
	 * MENU_USE_POWER_SAVING: the keys and the receiver service read the store when they need
	 * the value; MENU_USE_NONE: disabled row
	 */
	return E_OK;
}

/* svc_menu_values() for this file: a plain call inside the bank */
static void values_in(void)
{
	uint8_t s;
	uint8_t use;
	uint8_t row;
	uint8_t x;

	if (!menu_svc.up || menu_svc.err != E_OK)
		return; /* svc_menu_start() asks for the values itself */
	for (menu_svc.slot = 0u; menu_svc.slot < BOARD_MENU_SLOTS; menu_svc.slot++) {
		s = menu_svc.slot;
		use = board_menu_use[s];
		row = store_row(s);
		if (row == SV_NONE)
			continue;
		menu_svc.old = osd_menu_value(s);
		x = svc_set_get(row);
		if (row == SV_COLOUR)
			menu_svc.preset = x; /* its slot comes before theirs */
		/* a user colour under a preset: the row shows what the preset has */
		if (SV_IS_USER(row)) {
			if (menu_svc.preset != COLOUR_PRESET_USER)
				x = svc_vcp_preset(row, menu_svc.preset);
		}
		(void)osd_menu_set_value(s, from_store(use, x));
		if (osd_menu_value(menu_svc.slot) == menu_svc.old)
			continue;
		/*
		 * never values_put(): a DDC/CI value is not saved (BLD.DDC). A refusal keeps the
		 * menu's value while the store keeps its own; the next EV_OSD_VALUES tries again
		 */
		if (values_apply(menu_svc.slot) != E_OK)
			(void)osd_menu_set_value(menu_svc.slot, menu_svc.old);
		else
			menu_svc.draw |= MENU_DRAW_VALUES; /* drawn at the next key sample */
	}
}

/*
 * values_put() - a key change to its consumer and to the settings store (the store's one hook)
 * @s: value slot
 *
 * The consumer takes the value first, so a store that is not read yet (E_BUSY: DEBUG before the
 * read arm, SL.ARM) changes nothing for the user; the load then brings the saved value. The
 * store calls svc_bl_brightness() again with the same value: no change.
 *
 * Return: E_OK, or the consumer's refusal (the caller puts the old value back).
 */
static uint8_t values_put(uint8_t s)
{
	uint8_t use = board_menu_use[s];
	uint8_t row = store_row(s);
	uint8_t err;

	/* the store of such an image keeps the value, but its picture has no use for it */
	if ((!SILMA_COLOUR_USER && row >= SV_COLOUR_TEMP && row <= SV_HUE) ||
	    (!SILMA_HDR_IN && row == SV_HDR))
		return E_ARG;
	/*
	 * the stored calibration is offered while the board has a table. Only a key is refused: a
	 * stored choice shows its name at a boot, before the table is checked
	 * [design:colour "Calibrated"]
	 */
	/* cppcheck-suppress knownConditionTrueFalse ; always true in an image without the table */
	if (use == MENU_USE_COLOUR && osd_menu_value(s) == MENU_VAL_COLOUR_CALIBRATED &&
	    svc_calib_table() == 0u)
		return E_ARG;
	err = values_apply(s);
	if (err != E_OK)
		return err;
	if (row != SV_NONE) {
		err = svc_set_put(row, to_store(use, osd_menu_value(s)), SV_SRC_KEY);
		/*
		 * the audio rows, Rocker direction, Power saving and the rows of the colour pages:
		 * the store is their only consumer (the services read it), so its refusal keeps the
		 * old value
		 */
		if (row < SV_LED_MENU && !SV_IS_USER(row) && row != SV_COLOUR) {
			if (SVC_AUDIO_SETTING(row) || row == SV_ROCKER || row == SV_POWER_SAVING ||
			    row >= SV_INPUT_RANGE)
				return err;
			return E_OK;
		}
	} else if (!LED_ROWS || use != MENU_USE_LED_STATE) {
		return err;
	}
	/*
	 * an LED row: the store is its consumer (a refusal counts: Custom with no custom set), and
	 * the other LED rows follow (a state row moves the Preset, a preset the state rows; State
	 * brings the Colour, Style and Level of its state). So do the rows of the page White
	 * balance: a user colour makes Colour User and starts from the preset in use, and another
	 * Colour brings the values of its preset. One call for all of them: a second one makes the
	 * deepest call chain 2 B longer (the stack bound, imgcheck G6)
	 */
	values_in();
	return err;
}

/*
 * choice_put() - the key change of row @d to its consumer, a refused choice skipped
 *
 * The menu never offers a choice that does nothing (spec/osd/STYLE.md "No silent choice"): when
 * the consumer refuses the new choice of an enum row (a choice its build does not take), the
 * same key event steps the row on from it (lib/osd_menu: same direction,
 * wrapping) to the next choice the consumer takes. A number row, or an enum row none of whose
 * other choices is taken, keeps its old value (the caller).
 *
 * Return: E_OK when a choice was taken, else the consumer's refusal.
 */
static uint8_t choice_put(const struct menu_row CODE *d)
{
	uint8_t n = d->max; /* tries: the other choices, so it ends at any old value */
	uint8_t err;

	/*
	 * the confirm row's second OK (asked -> idle; lib/osd_menu MENU_ROW_CONFIRM): every setting
	 * to its default, the menu rows follow from the store; E_BUSY (before the load) keeps the
	 * row asked [design:settings-reset]. Here and not behind values_put: the reset is
	 * the deepest call of the main loop (the stack bound, imgcheck G6)
	 */
	if (d->slot == BOARD_MENU_SLOT_SETTINGS_RESET)
		return osd_menu_value(d->slot) == 0u ? svc_set_reset() : E_OK;
	err = values_put(d->slot);
	/* a choice taken at the OK that ended the change has no next one: the old value stays */
	if ((d->flags & MENU_AT_PRESS) != 0u)
		return err;
	while (err != E_OK && d->kind == MENU_ROW_ENUM && n != 0u) {
		n--;
		(void)osd_menu_step(menu_svc.ev);
		if (osd_menu_value(d->slot) == menu_svc.ch.old_val)
			break;
		err = values_put(d->slot);
	}
	return err;
}

/* the result of an OSD verb: E_ORDER keeps the draw bit @bit, anything else clears it */
static void drawn(uint8_t err, uint8_t bit)
{
	if (err == E_ORDER)
		return;
	menu_svc.draw &= (uint8_t)~bit;
	if (err != E_OK)
		menu_svc.oerr = err;
}

/* the OSD edit state the menu state asks for: off, in place, or the compact card */
static uint8_t edit_mode(void)
{
	if (osd_menu_state() != MENU_ST_EDIT)
		return SVC_OSD_EDIT_OFF;
	return osd_menu_compact() ? SVC_OSD_EDIT_COMPACT : SVC_OSD_EDIT_ON;
}

/* one step of the edit state change: the old state ends first, then the wanted one starts */
static void edit_step(uint8_t want)
{
	uint8_t err;

	if (menu_svc.omode != SVC_OSD_EDIT_OFF) {
		/* also when another row's state comes next */
		err = svc_osd_redraw_edit(osd_row(menu_svc.erow), SVC_OSD_EDIT_OFF);
		if (err != E_ORDER)
			menu_svc.omode = SVC_OSD_EDIT_OFF;
		drawn(err, 0u);
		return;
	}
	err = svc_osd_redraw_edit(osd_row(osd_menu_row()), want);
	if (err == E_OK) {
		menu_svc.omode = want;
		menu_svc.erow = osd_menu_row();
	} else {
		drawn(err, MENU_DRAW_EDIT); /* no edit record: the list state stays */
	}
}

/*
 * the waiting draw work: first the edit state (it leaves the old row before another row's state
 * starts), then the values of the shown page; a page with no row that can enter value-edit state
 * in the OSD (E_ARG) shows the list state only
 */
static void draw_flush(void)
{
	const struct menu_page CODE *pg;
	const struct menu_row CODE *d;
	uint8_t want = edit_mode();
	uint8_t left = 0u;
	uint8_t k;
	uint8_t r;

	if (menu_svc.draw & MENU_DRAW_EDIT) {
		if (menu_svc.omode == want &&
		    (want == SVC_OSD_EDIT_OFF || menu_svc.erow == osd_menu_row())) {
			menu_svc.draw &= (uint8_t)~MENU_DRAW_EDIT;
		} else {
			edit_step(want);
			return; /* a state change plays now: the values wait for its end */
		}
	}
	if (!(menu_svc.draw & MENU_DRAW_VALUES) || osd_menu_state() == MENU_ST_CLOSED ||
	    osd_menu_state() == MENU_ST_QUICK)
		return;
	pg = &board_menu_pages[osd_menu_page()];
	d = pg->rows;
	for (r = 0u; r < pg->count; r++, d++) {
		k = d->kind;
		if (k != MENU_ROW_NUMBER && k != MENU_ROW_ENUM && k != MENU_ROW_CONFIRM)
			continue;
		/* the compact card hides the other rows' cells: their values wait for its end */
		if (menu_svc.omode == SVC_OSD_EDIT_COMPACT && r != menu_svc.erow) {
			left = MENU_DRAW_VALUES;
			continue;
		}
		/* E_ARG: a row with no value record in the page program shows its built value */
		if (svc_osd_redraw_value(osd_row(r), osd_menu_value(d->slot)) == E_ORDER)
			return;
	}
	menu_svc.draw = (uint8_t)(menu_svc.draw & (uint8_t)~MENU_DRAW_VALUES) | left;
}

/* the shown page of the open menu to the OSD; its values and edit state follow once it is built */
static void page_show(void)
{
	uint8_t p = board_menu_osd_page[osd_menu_page()];

	if (p == BOARD_MENU_NO_OSD) {
		menu_svc.oerr = E_ARG; /* not in the firmware table (tools/gen_keys.py fw_pages) */
		return;
	}
	menu_svc.omode = SVC_OSD_EDIT_OFF; /* a new page program opens in its list state */
	drawn(svc_osd_page(p), 0u);
	k_post(SVC_OSD, EV_OSD_SHOW);
	menu_svc.draw |= MENU_DRAW_VALUES | MENU_DRAW_EDIT;
}

/*
 * the menu cursor to the OSD: the selected row's look (select records of the page program); the
 * OSD keeps it over a build and an edit state change (svc_osd_select)
 */
static void select_show(void)
{
	if (osd_menu_state() != MENU_ST_CLOSED && osd_menu_state() != MENU_ST_QUICK)
		drawn(svc_osd_select(osd_row(osd_menu_row())), 0u);
}

/*
 * the LEDs show the state the row State names while the LED page is open, else the state the
 * monitor is in (spec/led_menu.md "Page and rows"); the page opens with State at Picture. @bits:
 * MENU_CH_* of the step: a cursor move leaves the LEDs alone (a style would start again).
 */
static void led_page(uint8_t bits)
{
	uint8_t s = BOARD_MENU_SLOT_LED_STATE;
	uint8_t st = osd_menu_state();
	uint8_t v;

	if ((st == MENU_ST_LIST || st == MENU_ST_EDIT) && osd_menu_page() == BOARD_MENU_PAGE_LED) {
		if (bits & (MENU_CH_PAGE | MENU_CH_VALUE)) {
			menu_svc.led = true;
			v = svc_set_get((uint8_t)(SV_LED_PICTURE + osd_menu_value(s)));
			svc_led_values(v, v, v, svc_set_get(SV_LED_SWAP));
		}
		return;
	}
	if (!menu_svc.led)
		return;
	menu_svc.led = false;
	svc_led_values(svc_set_get(SV_LED_PICTURE), svc_set_get(SV_LED_SEARCH),
		       svc_set_get(SV_LED_NOSIGNAL), svc_set_get(SV_LED_SWAP));
	(void)osd_menu_set_value(s, LED_STATE_FIRST);
	values_in();
}

/*
 * closed: the page the next OK opens is built meanwhile; a function of its own, because a BANKED
 * one may not end with a call to another bank (docs/banking.md)
 */
static void open_ready(void)
{
	if (osd_menu_state() == MENU_ST_CLOSED)
		svc_osd_prebuild(board_menu_osd_page[osd_menu_open_page()]);
}

/* one change record of lib/osd_menu to the consumers and the OSD */
static void react(void)
{
	struct menu_change XDATA *c = &menu_svc.ch;
	const struct menu_row CODE *d;

	osd_menu_change(c);
	menu_svc.steps++;
	/*
	 * the quick card changes the quick row's value; else the selected row's (the state getter
	 * each time, not a local: SDCC keeps that compare in an IRAM bit)
	 */
	d = &board_menu_pages[BOARD_MENU_QUICK_PAGE].rows[BOARD_MENU_QUICK_ROW];
	if (osd_menu_state() != MENU_ST_QUICK) {
		if (c->row != MENU_NO_ROW)
			d = &board_menu_pages[c->page].rows[c->row];
	} else if (c->bits & MENU_CH_QUICK) {
		if (svc_osd_quick_show() == E_ORDER) {
			/*
			 * another card is up (the signal card, or a hide still queued): the key
			 * changes nothing, as before the menu (the value only with its card)
			 */
			if (c->bits & MENU_CH_VALUE)
				(void)osd_menu_set_value(d->slot, c->old_val);
			(void)osd_menu_step(KEV_BACK); /* QUICK -> CLOSED; the card was never up */
			return;
		}
	}
	if (c->bits & MENU_CH_VALUE) {
		/* a value not in force yet (MENU_AT_PRESS) is for the drawer alone */
		if (osd_menu_pending() == 0u && choice_put(d) != E_OK) {
			(void)osd_menu_set_value(d->slot, c->old_val);
		} else if (osd_menu_state() != MENU_ST_QUICK) {
			/* E_ORDER: a state change plays, every row follows later */
			if (svc_osd_redraw_value(osd_row(c->row), osd_menu_value(d->slot)) ==
			    E_ORDER)
				menu_svc.draw |= MENU_DRAW_VALUES;
		}
	}
	if (osd_menu_state() != MENU_ST_QUICK) {
		/* BACK or the quick card's idle time (an open hides it with the page change) */
		if ((c->bits & (MENU_CH_QUICK | MENU_CH_OPEN)) == MENU_CH_QUICK)
			svc_osd_quick_end();
	}
	if (c->bits & (MENU_CH_OPEN | MENU_CH_PAGE)) {
		page_show();
		select_show();
	} else if (c->bits & MENU_CH_CLOSE) {
		/* the OSD leaves an edit state first, so the next open builds no stale state */
		menu_svc.draw = MENU_DRAW_EDIT;
		k_post(SVC_OSD, EV_OSD_HIDE);
	} else if (c->bits & (MENU_CH_EDIT | MENU_CH_COMPACT | MENU_CH_ROW)) {
		if (c->bits & MENU_CH_ROW) {
			select_show();
			/* an asked confirm row left behind is idle again, without a value record */
			if (board_menu_pages[c->page].rows[c->old_row].kind == MENU_ROW_CONFIRM)
				menu_svc.draw |= MENU_DRAW_VALUES;
		}
		/* a change left without its OK: the row shows the value in force again */
		if ((d->flags & MENU_AT_PRESS) != 0u)
			menu_svc.draw |= MENU_DRAW_VALUES;
		menu_svc.draw |= MENU_DRAW_EDIT;
	}
	if (LED_ROWS)
		led_page(c->bits);
	draw_flush();
}

void svc_menu_start(void) BANKED
{
	const struct menu_row CODE *q;
	uint8_t s;

	menu_svc.draw = 0u;
	menu_svc.omode = SVC_OSD_EDIT_OFF;
	menu_svc.oerr = E_OK;
	menu_svc.err = osd_menu_begin(board_menu_pages, BOARD_MENU_PAGES);
	if (menu_svc.err != E_OK)
		return;
	for (s = 0u; s < BOARD_MENU_SLOTS; s++)
		(void)osd_menu_set_value(s, board_menu_init[s]);
	/* the build defaults the services start with (spec/osd/driver.tsv, ip/osd/osd_tables.h) */
	s = BOARD_MENU_SLOT_SIGNAL_INFO;
	if (s < BOARD_MENU_SLOTS)
		(void)osd_menu_set_value(s, OSD_CARD_DEFAULT != 0u ? MENU_VAL_SIGNAL_INFO_ON :
								     MENU_VAL_SIGNAL_INFO_OFF);
	s = BOARD_MENU_SLOT_ORIENTATION;
	if (s < BOARD_MENU_SLOTS)
		(void)osd_menu_set_value(s, OSD_ORIENT_DEFAULT);
	s = BOARD_MENU_SLOT_PICTURE_EDIT;
	if (s < BOARD_MENU_SLOTS)
		(void)osd_menu_set_value(s, OSD_PG_COMPACT_DEFAULT != 0u ?
						    MENU_VAL_PICTURE_EDIT_COMPACT :
						    MENU_VAL_PICTURE_EDIT_FULL);
	q = &board_menu_pages[BOARD_MENU_QUICK_PAGE].rows[BOARD_MENU_QUICK_ROW];
	menu_svc.err = osd_menu_set_quick(q);
	if (menu_svc.err == E_OK)
		menu_svc.err = osd_menu_set_compact(BOARD_MENU_COMPACT_SLOT);
	menu_svc.up = true;
	/*
	 * the values of a store loaded before RUN, else its defaults (they equal the values above):
	 * svc_menu_values() in a handler call of its own, for both together come near the 8 ms of a
	 * handler at the crystal's clock
	 */
	k_post(SVC_OSD, EV_OSD_VALUES);
}

void svc_menu_values(void) BANKED
{
	values_in();
}

void svc_menu_key(uint8_t ev) BANKED
{
	if (menu_svc.err != E_OK)
		return;
	/*
	 * the backlight is off, whatever the reason: a key would change settings unseen
	 * (spec/power/power.md "Keys on a dark display"). The keys service gives
	 * no event then; this stops the bench's key command too. An open menu closes by its idle
	 * time.
	 */
	if (!svc_panel_bl_lit())
		return;
	svc_osd_key(); /* a key press ends a running fade; the redraws below leave fades alone */
	menu_svc.ev = ev;
	if (osd_menu_step(ev) != 0u)
		react();
}

uint8_t svc_menu_closed(void) BANKED
{
	return osd_menu_state() == MENU_ST_CLOSED ? 1u : 0u;
}

void svc_menu_tick(uint16_t now_ms) BANKED
{
	if (menu_svc.err != E_OK)
		return;
	/*
	 * DP builds: the Input value follows the select asked or in force, also one asked
	 * from outside the menu (C5 40); the shown page draws it with the next flush. A one-input
	 * menu has no such slot, so this branch is constant false there (spec/osd/README.md "Input
	 * rows in DP builds")
	 */
	if (MENU_HAS(MENU_USE_INPUT_SEL) && osd_menu_pending() == 0u &&
	    osd_menu_value(BOARD_MENU_SLOT_INPUT_SEL) != svc_input_asked()) {
		(void)osd_menu_set_value(BOARD_MENU_SLOT_INPUT_SEL, svc_input_asked());
		menu_svc.draw |= MENU_DRAW_VALUES;
	}
	if (osd_menu_tick(now_ms) != 0u)
		react();
	else if (menu_svc.draw != 0u)
		draw_flush();
	open_ready();
}
