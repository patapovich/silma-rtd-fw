// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Firmware menu (spec/keys/README.md "Menu in the firmware"): the state machine lib/osd_menu over
 * the board's menu table (build/board/<board>/menu_cfg.c, generated from spec/osd/menu.tsv,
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
#include "ip/in/in.h"                 /* IN_VGA_AUTO_* */
#include "ip/osd/osd_tables.h"
#include "ip/osd/osd_tiles.h"
#include "kernel/k.h"
#include "lib/key_event.h"
#include "lib/key_timing.h"
#include "lib/osd_menu.h"
#include "lib/policy_limits.h"
#include "lib/records.h"
#include "lib/settings_log.h" /* SLOG_VALUES: SV_LED_MENU */
#include "lib/settings_values.h"
#include "svc/svc.h"
#include "svc/svc_calib.h" /* svc_calib_table() */
#include "svc/svc_start.h"
#include "svc/svc_vcp.h" /* svc_vcp_preset(), SV_IS_USER() */

STATIC_ASSERT(BOARD_MENU_SLOTS <= MENU_SLOTS, "the board's value slots fit lib/osd_menu");
STATIC_ASSERT(BOARD_MENU_PAGES <= MENU_PAGES_MAX, "the board's pages fit lib/osd_menu");

/* draw bits: OSD work waiting for a built page (interface codes) */
#define MENU_DRAW_EDIT (1u << 0u) /* the edit state of the selected row (svc_osd_redraw_edit()) */
#define MENU_DRAW_VALUES                                                         \
	(1u << 1u) /* every value row of the shown page (svc_osd_redraw_value()) \
		    */
/* the values of the rows a compact card hides: drawn once the card is gone */
#define MENU_DRAW_HIDDEN (1u << 2u)

/* the store value of a two-state row (spec/settings/values.tsv: 1 = on, 0 = off)
 */
#define STORE_OFF 0u
#define STORE_ON  1u

/*
 * the aspect setting id (design:aspect; the store keeps the id) of each choice of the row Picture
 * size, in the menu's choice order (spec/osd/menu.tsv)
 */
static const uint8_t CODE aspect_id[] = {
	[MENU_VAL_ASPECT_FIT] = POLICY_ASPECT_AUTO,
	[MENU_VAL_ASPECT_FILL] = POLICY_ASPECT_ZOOM,
	[MENU_VAL_ASPECT_STRETCH] = POLICY_ASPECT_FULL,
	[MENU_VAL_ASPECT_1_1] = POLICY_ASPECT_NATIVE,
	[MENU_VAL_ASPECT_INTEGER] = POLICY_ASPECT_INT,
	[MENU_VAL_ASPECT_SQUARE] = POLICY_ASPECT_INT_SQUARE,
};

/* the preset id (the store keeps it) of each choice of the row Colour mode, as aspect_id[] */
static const uint8_t CODE colour_id[] = {
	[MENU_VAL_COLOUR_NEUTRAL] = COLOUR_PRESET_NEUTRAL,
	[MENU_VAL_COLOUR_WARM] = COLOUR_PRESET_WARM,
	[MENU_VAL_COLOUR_COOL] = COLOUR_PRESET_COOL,
	[MENU_VAL_COLOUR_SRGB] = COLOUR_PRESET_SRGB,
	[MENU_VAL_COLOUR_NATIVE] = COLOUR_PRESET_NATIVE,
	[MENU_VAL_COLOUR_USER] = COLOUR_PRESET_USER,
	[MENU_VAL_COLOUR_CALIBRATED] = COLOUR_PRESET_CALIBRATED,
};

STATIC_ASSERT(MENU_VAL_SHARPNESS_OFF == SHARP_OFF && MENU_VAL_SHARPNESS_4 == SHARP_SETTING_MAX,
	      "the Sharpness choices are the setting codes");
STATIC_ASSERT(sizeof(colour_id) == COLOUR_PRESET_CALIBRATED + 1u,
	      "the menu offers every colour preset");
STATIC_ASSERT(sizeof(colour_id) == OSD_PG_LOAD_COUNT, "a name for every choice of Colour mode");
STATIC_ASSERT(BOARD_MENU_SLOT_COLOUR_TEMP - BOARD_MENU_SLOT_COLOUR < BOARD_MENU_SLOTS,
	      "svc_menu_values() has the Colour mode before the rows that need it");
STATIC_ASSERT(MENU_VAL_INPUT_RANGE_AUTO - RANGE_AUTO == 0u &&
		      MENU_VAL_INPUT_RANGE_LIMITED - RANGE_LIMITED == 0u &&
		      MENU_VAL_INPUT_RANGE_FULL - RANGE_FULL == 0u,
	      "the RGB range choices are the setting codes");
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
 * The page Status lights (spec/led_menu.md "Page and rows"): the store owns the values, the menu
 * keeps the choice indexes and passes them on unchanged (the same order,
 * tests/host/test_svc_menu.c) as the LED fields SV_LED_MENU + enum led_menu_field (svc/svc.h). A
 * board without LEDs has no LED consumer. A one-LED board (On | Off: tools/osd_design.py
 * board_rows) needs a choice map here first: this check stops its build.
 */
#define LED_ROWS MENU_HAS(MENU_USE_LED_PICTURE)
STATIC_ASSERT(!LED_ROWS || MENU_VAL_LED_PICTURE_OFF == LED_CH_OFF,
	      "a one-LED menu needs a choice map");

/*
 * the page Source of an interlaced input (spec/osd/README.md "Page of an interlaced input"): only
 * an image that shows such an input out of the frame memory opens it
 */
#if SILMA_FRAMEMEM
STATIC_ASSERT(MENU_HAS(MENU_USE_FIELDS_WAY), "a board with a frame memory has the row");
STATIC_ASSERT(MENU_HAS(MENU_USE_PICTURE_TURN), "a board with a frame memory has that row too");
STATIC_ASSERT(MENU_VAL_FIELDS_WAY_FAST == FIELDS_WAY_FAST, "Fast is the way of svc_fields.c");
STATIC_ASSERT(MENU_VAL_FIELDS_WAY_CLEAN == FIELDS_WAY_CLEAN, "Clean is the way of svc_fields.c");
/*
 * Motion start: in force from the next look of svc/svc_fields.c on; Turn picture: the path of the
 * picture (svc/svc_mem.c)
 */
#define MEM_ROWS_SET(use, v)                             \
	do {                                             \
		if ((use) == MENU_USE_FIELDS_WAY)        \
			svc_fields.way = (v);            \
		else if ((use) == MENU_USE_PICTURE_TURN) \
			svc_mem_turn(v);                 \
	} while (0)
#else
#define MEM_ROWS_SET(use, v) ((void)(use), (void)(v))
#endif

/*
 * the page Source of the analog input (spec/osd/README.md "Rows of the analog input"): its six
 * value rows are one block of slots, in the order SVC_VGA_ROW_*
 */
#if SILMA_VGA_IN
#if SILMA_FRAMEMEM
#error "one page can open in place of Source: no image has the analog input and a frame memory"
#endif
#define VGA_SLOT      BOARD_MENU_SLOT_VGA_AUTO
#define VGA_PUT(s, v) svc_vga_row_put((uint8_t)((s) - VGA_SLOT), v)
STATIC_ASSERT(BOARD_MENU_SLOT_VGA_COLOUR - (VGA_SLOT + SVC_VGA_ROW_COLOUR) == 0u &&
		      BOARD_MENU_SLOT_VGA_H - (VGA_SLOT + SVC_VGA_ROW_H) == 0u &&
		      BOARD_MENU_SLOT_VGA_V - (VGA_SLOT + SVC_VGA_ROW_V) == 0u &&
		      BOARD_MENU_SLOT_VGA_CLOCK - (VGA_SLOT + SVC_VGA_ROW_CLOCK) == 0u &&
		      BOARD_MENU_SLOT_VGA_PHASE - (VGA_SLOT + SVC_VGA_ROW_PHASE) == 0u,
	      "the rows of the analog input stand in the order of svc_vga_row()");
STATIC_ASSERT(MENU_VAL_VGA_AUTO_NONE - IN_VGA_AUTO_NONE == 0u &&
		      MENU_VAL_VGA_AUTO_ADJUSTING - IN_VGA_AUTO_RUNS == 0u &&
		      MENU_VAL_VGA_AUTO_DONE - IN_VGA_AUTO_DONE == 0u &&
		      MENU_VAL_VGA_AUTO_TOO_DARK - IN_VGA_AUTO_DARK == 0u &&
		      MENU_VAL_VGA_AUTO_NO_CHANGE - IN_VGA_AUTO_UNSURE == 0u &&
		      MENU_ACTION_RUNS - IN_VGA_AUTO_RUNS == 0u,
	      "the words of Auto adjust are the results in their order");
#else
#define VGA_SLOT      0u
#define VGA_PUT(s, v) ((void)(s), (void)(v), E_ARG) /* never reached: IS_VGA_S() */
#endif
#define IS_VGA_S(s)  (SILMA_VGA_IN && (uint8_t)((s) - VGA_SLOT) < SVC_VGA_ROWS)
#define IS_ACTION(k) (SILMA_VGA_IN && (k) == MENU_ROW_ACTION)

/* L12: the one state of the service; the bench reads it by symbol (DEBUG images) */
static struct {
	uint8_t err;    /* E_* of the start (a refused page table) */
	uint8_t oerr;   /* E_* of the last OSD verb that was not E_ORDER */
	uint8_t draw;   /* MENU_DRAW_* waiting */
	uint8_t omode;  /* enum svc_osd_edit_mode the OSD shows for erow */
	uint8_t erow;   /* menu row of that edit state */
	uint8_t steps;  /* events that changed the menu (wraps): the bench's key proof */
	uint8_t preset; /* svc_menu_values(): the colour preset of this pass */
	uint8_t up;     /* svc_menu_start() ran: the store's values may come in */
	uint8_t ev;     /* the key event of the last step (choice_put() steps it again) */
	struct menu_change ch;
	/*
	 * svc_menu_values(): the slot it looks at and its value before. Here, not in registers it
	 * would save round the consumer's call: a key change goes through it at its deepest
	 */
	uint8_t slot;
	uint8_t old;
#if SILMA_VGA_IN
	uint8_t vrow; /* SVC_VGA_ROW_* the next key sample looks at */
#endif
} XDATA menu_svc;

/* the time of each choice of the row Close after (spec/keys/timing.tsv idle_close*), 0 = none */
static const uint16_t CODE idle_time[] = {
	[MENU_VAL_MENU_TIME_10_S] = KEY_IDLE_CLOSE_SHORT_MS,
	[MENU_VAL_MENU_TIME_15_S] = KEY_IDLE_CLOSE_MS,
	[MENU_VAL_MENU_TIME_30_S] = KEY_IDLE_CLOSE_LONG_MS,
	[MENU_VAL_MENU_TIME_60_S] = KEY_IDLE_CLOSE_LONGEST_MS,
	[MENU_VAL_MENU_TIME_NEVER] = 0u,
};

/*
 * the idle time of the open menu now. On a dark display it is KEY_IDLE_CLOSE_MS at most: nobody
 * sees the menu, and the display clock stops only without one (svc_osd_at_rest())
 */
static uint16_t idle_now(void)
{
	uint16_t ms = idle_time[osd_menu_value(BOARD_MENU_SLOT_MENU_TIME)];

	if ((ms == 0u || ms > KEY_IDLE_CLOSE_MS) && !svc_panel_bl_lit())
		ms = KEY_IDLE_CLOSE_MS;
	return ms;
}

/* the OSD row number of menu row @r of the shown page (spec/osd/menu.tsv: title = row 0) */
static uint8_t osd_row(uint8_t r)
{
	return (uint8_t)(r + board_menu_osd_row0[osd_menu_page()]);
}

/* the LED field of the consumer @use of an LED row, LED_MF_COUNT for another consumer */
static uint8_t led_field(uint8_t use)
{
	if (use == MENU_USE_LED_BRIGHTNESS)
		return LED_MF_BRIGHTNESS;
	if (use == MENU_USE_LED_NO_PICTURE)
		return LED_MF_NO_PICTURE;
	if (use == MENU_USE_LED_PICTURE)
		return LED_MF_PICTURE;
	return LED_MF_COUNT;
}

/*
 * the store row (spec/settings/values.tsv) of value slot @s (column store of
 * spec/menu/consumers.tsv), SV_LED_MENU + field for an LED row; SV_NONE for a value the store does
 * not keep (MENU_USE_NONE, a confirm row, and the DP builds' input select: a request, not the
 * store's input index)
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
 * menu value @v of consumer @use as the store keeps it: the two-state rows keep 1 = on
 * (spec/settings/values.tsv), Picture size and Colour mode the setting id, Notifications its first
 * part (the second: values_put()), Transparency SVC_OSD_BLEND_*; Brightness and Contrast (per
 * cent), Rotation, Position, Close after, Rocker direction and Sharpness (the same choice order in
 * spec/osd/menu.tsv and spec/settings/values.tsv), Volume, Mute, VRR and AMD VRR keep the menu
 * value itself, like RGB range, Gamma and the numbers of the colour pages but Temperature
 * (TEMP_ROW_BASE); the sound output keeps its own On
 */
static uint8_t to_store(uint8_t use, uint8_t v)
{
	if (use == MENU_USE_SIGNAL_CARD)
		return v == MENU_VAL_SIGNAL_CARD_OFF ? STORE_OFF : STORE_ON;
	if (use == MENU_USE_POWER_SAVING)
		return v == MENU_VAL_POWER_SAVING_ON ? STORE_ON : STORE_OFF;
	if (use == MENU_USE_OSD_BLEND)
		/* choices High | Low | Off, the store has Off first */
		return v == MENU_VAL_OSD_BLEND_OFF ? SVC_OSD_BLEND_OFF : (uint8_t)(v + 1u);
	if (use == MENU_USE_ASPECT)
		return aspect_id[v]; /* v: a choice of the row (lib/osd_menu keeps it in range) */
	if (use == MENU_USE_COLOUR)
		return colour_id[v];
	if (use == MENU_USE_COLOUR_TEMP)
		return (uint8_t)(v - TEMP_ROW_BASE);
	if (MENU_HAS(MENU_USE_AUDIO) && use == MENU_USE_AUDIO)
		return v != 0u ? AUD_SET_ON : STORE_OFF; /* choices Off | On */
	if (MENU_HAS(MENU_USE_FIELDS_WAY) && use == MENU_USE_FIELDS_WAY)
		return (uint8_t)(v + SVC_FIELDS_STORE_FAST);
	return v;
}

/* the choice whose setting id is @x; the store range-checks the id, so one of the @n choices has it
 */
static uint8_t choice_of(const uint8_t CODE *id, uint8_t n, uint8_t x)
{
	uint8_t v;

	for (v = 0u; v < (uint8_t)(n - 1u); v++)
		if (id[v] == x)
			break;
	return v;
}

/* store value @x of consumer @use as the menu shows it (the reverse of to_store()) */
static uint8_t from_store(uint8_t use, uint8_t x)
{
	if (use == MENU_USE_SIGNAL_CARD) {
		if (x == STORE_OFF)
			return MENU_VAL_SIGNAL_CARD_OFF;
		return svc_set_get(SV_SIGNAL_DELAY) == STORE_ON ? MENU_VAL_SIGNAL_CARD_ON_DELAY :
								  MENU_VAL_SIGNAL_CARD_ON;
	}
	if (use == MENU_USE_POWER_SAVING)
		return x == STORE_ON ? MENU_VAL_POWER_SAVING_ON : MENU_VAL_POWER_SAVING_OFF;
	if (use == MENU_USE_OSD_BLEND)
		return x == SVC_OSD_BLEND_OFF ? MENU_VAL_OSD_BLEND_OFF : (uint8_t)(x - 1u);
	if (use == MENU_USE_ASPECT)
		return choice_of(aspect_id, sizeof(aspect_id), x);
	if (use == MENU_USE_COLOUR)
		return choice_of(colour_id, sizeof(colour_id), x);
	if (use == MENU_USE_COLOUR_TEMP)
		return (uint8_t)(x + TEMP_ROW_BASE);
	/* every store value but On works as Off (spec/settings/values.tsv audio) */
	if (MENU_HAS(MENU_USE_AUDIO) && use == MENU_USE_AUDIO)
		return x == AUD_SET_ON ? 1u : 0u;
	if (MENU_HAS(MENU_USE_FIELDS_WAY) && use == MENU_USE_FIELDS_WAY)
		return SVC_FIELDS_WAY(x);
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

	if (IS_VGA_S(s))
		return VGA_PUT(s, v);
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
	} else if (use == MENU_USE_OSD_BLEND) {
		svc_osd_blend(to_store(use, v));
	} else if (use == MENU_USE_SIGNAL_CARD) {
		svc_osd_card(v);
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
		 * two inputs: the choice index is the select code (svc/svc_input.c checks it), the
		 * request of C5 40 (C5 50 with a second HDMI connector) taken at the receiver's
		 * next pass; a one-input menu has no such row, so this branch is constant false
		 * there (spec/osd/README.md "Input rows in DP builds")
		 */
		svc_input_select(v);
	}
	MEM_ROWS_SET(use, v);
	/*
	 * MENU_USE_CONTRAST, MENU_USE_COLOUR, MENU_USE_SHARPNESS and the rows of the colour pages:
	 * the store hands the value to the display service, those of the page Sound, Volume, HDR,
	 * VRR and AMD VRR to the audio service (it has the served EDID), in an image without that
	 * one VRR and AMD VRR to the receiver service (SVC_RX_REPLUG); MENU_USE_ROCKER,
	 * MENU_USE_POWER_SAVING: the keys and the receiver service read the store when they need
	 * the value; MENU_USE_MENU_TIME: idle_now(); MENU_USE_NONE: disabled row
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
		if (use == MENU_USE_SIGNAL_CARD) /* Off keeps no delay row: On comes back without it
						  */
			(void)svc_set_put(SV_SIGNAL_DELAY,
					  osd_menu_value(s) == MENU_VAL_SIGNAL_CARD_ON_DELAY ?
						  STORE_ON :
						  STORE_OFF,
					  SV_SRC_KEY);
		/*
		 * the audio rows, VRR and AMD VRR, Rocker direction, Power saving, the rows of the
		 * colour pages and the LED rows: the store is their only consumer (the services
		 * read it), so its refusal keeps the old value
		 */
		if (!SV_IS_USER(row) && row != SV_COLOUR) {
			if (SVC_AUDIO_SETTING(row) || SVC_REPLUG_SETTING(row) || row == SV_ROCKER ||
			    row == SV_POWER_SAVING || row >= SV_INPUT_RANGE)
				return err;
			return E_OK;
		}
	} else {
		return err;
	}
	/*
	 * the rows of the page White balance follow each other: a user colour makes Colour mode
	 * User and starts from the preset in use, and another Colour mode brings the values of its
	 * preset. One call for all of them: a second one makes the deepest call chain 2 B longer
	 * (the stack bound, imgcheck G6)
	 */
	values_in();
	return err;
}

/*
 * confirm_put() - the second OK of the confirm row of slot @s (asked -> idle; lib/osd_menu
 * MENU_ROW_CONFIRM): its settings to their defaults, the menu rows follow from the store
 *
 * Reset white balance takes the values made by hand away: Colour mode leaves User for its default
 * and any other mode stays (each default put makes it User). Reset picture sets the values of the
 * page Picture and Colour mode.
 *
 * Return: E_OK, or E_BUSY before the store's load: the row stays asked.
 */
static uint8_t confirm_put(uint8_t s)
{
	uint8_t mode = svc_set_get(SV_COLOUR);
	uint8_t err;

	if (s == BOARD_MENU_SLOT_SETTINGS_RESET)
		return svc_set_reset(); /* [design:settings-reset] */
	(void)svc_set_defaults(SV_COLOUR_TEMP, SV_BLACK_BLUE);
	if (s == BOARD_MENU_SLOT_PICTURE_RESET) {
		(void)svc_set_defaults(SV_SATURATION, SV_GAMMA);
		(void)svc_set_defaults(SV_CONTRAST, SV_CONTRAST);
		(void)svc_set_defaults(SV_SHARPNESS, SV_SHARPNESS);
		mode = COLOUR_PRESET_USER; /* the default for it too */
	}
	if (mode == COLOUR_PRESET_USER)
		err = svc_set_defaults(SV_COLOUR, SV_COLOUR);
	else
		err = svc_set_put(SV_COLOUR, mode, SV_SRC_KEY);
	k_post(SVC_OSD, EV_OSD_VALUES);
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
	 * here and not behind values_put(): the reset is the deepest call of the main loop (the
	 * stack bound, imgcheck G6)
	 */
	if (d->kind == MENU_ROW_CONFIRM)
		return osd_menu_value(d->slot) == 0u ? confirm_put(d->slot) : E_OK;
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
	if ((menu_svc.draw & MENU_DRAW_HIDDEN) && menu_svc.omode != SVC_OSD_EDIT_COMPACT)
		menu_svc.draw = MENU_DRAW_VALUES;
	if (!(menu_svc.draw & MENU_DRAW_VALUES) || osd_menu_state() == MENU_ST_CLOSED ||
	    osd_menu_state() == MENU_ST_QUICK)
		return;
	pg = &board_menu_pages[osd_menu_page()];
	d = pg->rows;
	for (r = 0u; r < pg->count; r++, d++) {
		k = d->kind;
		if (k != MENU_ROW_NUMBER && k != MENU_ROW_ENUM && k != MENU_ROW_CONFIRM &&
		    !IS_ACTION(k))
			continue;
		/*
		 * the compact card hides the other rows' cells: their values wait for its end. Its
		 * own row is drawn once: each time starts the wait for its line again (line_rest)
		 */
		if (menu_svc.omode == SVC_OSD_EDIT_COMPACT && r != menu_svc.erow) {
			left = MENU_DRAW_HIDDEN;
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
 * on the rows With picture and No picture the LEDs show the look the row sets, everywhere else the
 * state the monitor is in (spec/led_menu.md "Page and rows")
 */
static void led_row_show(void)
{
	const struct menu_row CODE *d;
	uint8_t st = osd_menu_state();
	uint8_t look = SVC_LED_OWN;

	if ((st == MENU_ST_LIST || st == MENU_ST_EDIT) && osd_menu_page() == BOARD_MENU_PAGE_LED &&
	    osd_menu_row() != MENU_NO_ROW) {
		d = &board_menu_pages[BOARD_MENU_PAGE_LED].rows[osd_menu_row()];
		if (d->kind == MENU_ROW_ENUM) {
			st = board_menu_use[d->slot];
			if (st == MENU_USE_LED_PICTURE)
				look = SVC_LED_PICTURE;
			else if (st == MENU_USE_LED_NO_PICTURE)
				look = SVC_LED_NO_PICTURE;
		}
	}
	svc_led_look(look);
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

#if SILMA_FRAMEMEM
/*
 * a page Source that opens is the one for the input there is now, and without a memory that works
 * the plain one; @c is then of that page
 */
static void source_page(struct menu_change XDATA *c)
{
	uint8_t p = osd_menu_page();

	if ((c->bits & (MENU_CH_OPEN | MENU_CH_PAGE)) == 0u)
		return;
	if (p != BOARD_MENU_PAGE_COLOUR && p != BOARD_MENU_PAGE_FIELDS && p != BOARD_MENU_PAGE_TURN)
		return;
	p = BOARD_MENU_PAGE_COLOUR;
	if (svc_fields.state != FIELDS_OFF)
		p = BOARD_MENU_PAGE_FIELDS;
	else if (svc_mem_state == MEM_READY)
		p = BOARD_MENU_PAGE_TURN;
	osd_menu_stand_in(p);
	osd_menu_change(c);
}
#elif SILMA_VGA_IN
/* the value of row @n of the analog input's page as it is now */
static void vga_row_in(uint8_t n)
{
	uint8_t v = svc_vga_row(n);

	/* SV_NONE: the picture went, the page keeps what it shows and takes no key */
	if (v == SV_NONE || v == osd_menu_value((uint8_t)(VGA_SLOT + n)))
		return;
	(void)osd_menu_set_value((uint8_t)(VGA_SLOT + n), v);
	menu_svc.draw |= MENU_DRAW_VALUES;
}

/*
 * a page Source that opens is the analog input's while its picture stands, with the values of
 * now; @c is then of that page
 */
static void source_page(struct menu_change XDATA *c)
{
	uint8_t p = osd_menu_page();
	uint8_t n;

	if ((c->bits & (MENU_CH_OPEN | MENU_CH_PAGE)) == 0u)
		return;
	if (p != BOARD_MENU_PAGE_COLOUR && p != BOARD_MENU_PAGE_VGA)
		return;
	p = BOARD_MENU_PAGE_COLOUR;
	if (svc_vga_page() != 0u) {
		p = BOARD_MENU_PAGE_VGA;
		for (n = 0u; n < SVC_VGA_ROWS; n++)
			vga_row_in(n);
	}
	osd_menu_stand_in(p);
	osd_menu_change(c);
}

/*
 * the shown page follows the input: an automatic adjustment ends and moves the numbers, DDC/CI
 * sets them. One row at each key sample: the whole page in 6 of them
 */
static void vga_page_tick(void)
{
	if (osd_menu_page() != BOARD_MENU_PAGE_VGA || osd_menu_state() == MENU_ST_CLOSED ||
	    osd_menu_state() == MENU_ST_QUICK)
		return;
	vga_row_in(menu_svc.vrow);
	menu_svc.vrow++;
	if (menu_svc.vrow >= SVC_VGA_ROWS)
		menu_svc.vrow = 0u;
}
#else
#define source_page(c) ((void)(c))
#endif

#if !SILMA_VGA_IN
#define vga_page_tick() ((void)0)
#endif

/* one change record of lib/osd_menu to the consumers and the OSD */
static void react(void)
{
	struct menu_change XDATA *c = &menu_svc.ch;
	const struct menu_row CODE *d;

	osd_menu_change(c);
	source_page(c);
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
		led_row_show();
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
	s = BOARD_MENU_SLOT_SIGNAL_CARD;
	if (s < BOARD_MENU_SLOTS)
		(void)osd_menu_set_value(s, OSD_CARD_DEFAULT != 0u ? MENU_VAL_SIGNAL_CARD_ON :
								     MENU_VAL_SIGNAL_CARD_OFF);
	s = BOARD_MENU_SLOT_ORIENTATION;
	if (s < BOARD_MENU_SLOTS)
		(void)osd_menu_set_value(s, OSD_ORIENT_DEFAULT);
	q = &board_menu_pages[BOARD_MENU_QUICK_PAGE].rows[BOARD_MENU_QUICK_ROW];
	menu_svc.err = osd_menu_set_quick(q);
	menu_svc.up = true;
	/* the first start's cards; not the last statement: SDCC would jump to it (no such code) */
	svc_start_arm(SVC_START_BOOT);
	/*
	 * the values of a store loaded before RUN, else its defaults (they equal the values above):
	 * svc_menu_values() in a handler call of its own, for both together come near the 8 ms of a
	 * handler at the crystal's clock
	 */
	k_post(SVC_OSD, EV_OSD_VALUES);
}

uint8_t svc_menu_draws(void) BANKED
{
	return menu_svc.draw;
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
	if (svc_start_key(ev) != 0u)
		return; /* a card of the first start took it */
	menu_svc.ev = ev;
	if (osd_menu_step(ev) != 0u)
		react();
}

uint8_t svc_menu_early(void) BANKED
{
	uint8_t k;

	if (osd_menu_state() == MENU_ST_CLOSED)
		return KEY_EARLY_ALL;
	if (osd_menu_state() != MENU_ST_LIST || osd_menu_row() == MENU_NO_ROW)
		return KEY_EARLY_NO;
	k = board_menu_pages[osd_menu_page()].rows[osd_menu_row()].kind;
	return k == MENU_ROW_BACK || k == MENU_ROW_EXIT ? KEY_EARLY_BACK : KEY_EARLY_NO;
}

void svc_menu_tick(uint16_t now_ms) BANKED
{
	if (menu_svc.err != E_OK)
		return;
	svc_start_tick();
	/*
	 * two inputs: the Input value follows the select asked or in force, also one asked
	 * from outside the menu (C5 40, C5 50); the shown page draws it with the next flush. A
	 * one-input menu has no such slot, so this branch is constant false there
	 * (spec/osd/README.md "Input rows in DP builds")
	 */
	if (MENU_HAS(MENU_USE_INPUT_SEL) && osd_menu_pending() == 0u &&
	    osd_menu_value(BOARD_MENU_SLOT_INPUT_SEL) != svc_input_asked()) {
		(void)osd_menu_set_value(BOARD_MENU_SLOT_INPUT_SEL, svc_input_asked());
		menu_svc.draw |= MENU_DRAW_VALUES;
	}
	vga_page_tick();
	if (osd_menu_tick(now_ms, idle_now()) != 0u)
		react();
	else if (menu_svc.draw != 0u)
		draw_flush();
	open_ready();
}
