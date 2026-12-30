// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Settings service (spec/settings/README.md): the value store (live values and the saved image,
 * SL.SOURCE), the load at boot (SL.LOAD), debounced saves (SL.DEBOUNCE) and the tidy erase of the
 * spare sector in a dark window (SL.ERASE), one flash step per handler call (L6); DEBUG builds load
 * and write only after the bench's arms (SL.ARM). The log rules are lib/settings_log (pure,
 * host-fuzzed); the flash engine is ip/flash. code bank 6.
 */
#include <stddef.h>
#include "lib/records.h"
#include "lib/settings_log.h"
#include "lib/settings_values.h"
#include "lib/vga_store.h"
#include "ip/colour/colour_presets.h" /* COLOUR_PRESET_USER, COLOUR_PRESETS */
#include "ip/flash/flash.h"
#include "hal/bl_pwm.h"
#include "hal/led_soft.h"
#include "flash_layout.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "svc/svc.h"
#include "svc/svc_cec.h"
#include "svc/svc_vcp.h"

/* SL.DEBOUNCE: key changes saved once the value stays still for 2 s (hand-off) */
#define SET_DEBOUNCE_MS 2000u
/* a waiting save (no dark window) or a failed step tries again after this */
#define SET_RETRY_MS 1000u
/* twice the longest erase (FLASH_ERASE_MAX_MS): past it the flash is stuck */
#define SET_BUSY_MAX_MS (2u * FLASH_ERASE_MAX_MS)
/* the spare sector is checked for its tidy erase this often while the PWM runs */
#define SET_TIDY_MS 10000u
/* slots read per handler call: 2 x (32 port reads + one CRC-16 of 28 bytes) */
#define SET_SCAN_SLOTS 2u
/* erase read-back bytes per handler call (FL.VERIFY) */
#define SET_CHECK_BYTES 128u
/*
 * BLD.FLASH: a port byte starts only with this much time before the next PWM interrupt:
 * the FL.STALL belief for one byte program (typical 30 us, OF-FL-PORT) more than three times
 * over, for the code between the check and the write (about 3 us per uncached code line)
 */
#define SET_PIECE_QUIET_US 150u
/* failed flash steps in a row after which saves stop until the next change */
#define SET_FAILS_MAX 3u

STATIC_ASSERT(SLOG_PAYLOAD + SLOG_PAYLOAD == SLOG_VALUES,
	      "a save = an extension slot and a record slot");
STATIC_ASSERT(SV_COUNT <= SLOG_VALUES, "every value has its byte in the save");
STATIC_ASSERT(SV_COUNT > SLOG_PAYLOAD, "the extension holds a value");
STATIC_ASSERT(EV_SET_PICTURE < EV_SET_STEP, "a save does not hold a changed Contrast back");
STATIC_ASSERT(SLOG_SECTOR_BYTES == FLASH_SECTOR_BYTES, "the log's sector is the flash sector");
STATIC_ASSERT(SLOG_PIECE_BYTES <= FLASH_PIECE_BYTES, "a log piece is a flash piece (FL.PIECE)");
STATIC_ASSERT(FLASH_SECTOR_BYTES % SET_CHECK_BYTES == 0u, "the erase check ends at the sector end");

enum set_phase {
	SET_PH_IDLE,        /* nothing runs; EV_TIMER: debounce, retry or tidy check */
	SET_PH_SCAN,        /* reading both sectors, SET_SCAN_SLOTS per call */
	SET_PH_LOAD,        /* the newest record and its extension become the values */
	SET_PH_PIECE,       /* the next program piece of the slot in buf */
	SET_PH_PIECE_WAIT,  /* the piece programs; then its read-back */
	SET_PH_ERASE_WAIT,  /* the sector erases */
	SET_PH_ERASE_CHECK, /* the read-back of the erased sector */
};

/* what the slot being written is (set_svc.part), in the order of a save */
enum set_part {
	SET_W_EXT,    /* the extension of a save (SL.EXT) */
	SET_W_RECORD, /* its record, in the next slot */
	SET_W_HEADER, /* a sector header, after an erase */
	SET_W_VGA,    /* before the extension: what the analog input keeps (SL.VGA) */
};

/**
 * struct set_svc - settings service state
 * @phase: enum set_phase
 * @err: the last error (E_*), E_OK after a good save
 * @loaded: the load at boot has ended
 * @want: a save is due (the debounce ended)
 * @load: the scan running is the load at boot
 * @part: enum set_part: what the slot being written is
 * @gen: changes of the saved image
 * @gen_flash: @gen of the newest record in flash
 * @gen_write: @gen of the record being written
 * @fails: failed flash steps in a row
 * @sector: scan position, then the sector written
 * @slot: scan position, then the slot written
 * @piece: piece index of the slot write
 * @p_off: offset of the piece in the slot
 * @p_len: its length
 * @check: erase read-back offset
 * @t0: k_now16() when the program or erase started (SET_BUSY_MAX_MS)
 * @at: flash address of the piece
 * @src: its bytes in @buf
 * @saves: records written since boot
 * @waits: saves that waited for a dark window
 * @live: live values (SV_*)
 * @img: the saved image: the values of the next save
 * @buf: the slot being written, or a slot read
 * @scan: what the last scan found (updated after each write)
 * @plan: the step being done
 * @rescan: a flash step failed: the next EV_TIMER reads the log again before it plans
 * @p_done: bytes of the piece programmed so far (one port byte per step, FL.PIECE)
 */
struct set_svc {
	uint8_t phase;
	uint8_t err;
	bool loaded;
	bool want;
	bool load;
	uint8_t part;
	uint16_t gen;
	uint16_t gen_flash;
	uint16_t gen_write;
	uint8_t fails;
	uint8_t sector;
	uint8_t slot;
	uint8_t piece;
	uint8_t p_off;
	uint8_t p_len;
	uint16_t check;
	uint16_t t0;
	uint32_t at;
	uint8_t XDATA *src;
	uint16_t saves;
	uint16_t waits;
	uint8_t live[SV_COUNT];
	uint8_t img[SV_COUNT];
	uint8_t buf[SLOG_SLOT_BYTES];
	struct slog_scan scan;
	struct slog_plan plan;
	bool rescan;    /* the emu2 / bench scripts read the members up to here by offset */
	uint8_t p_done; /* bytes of the piece programmed (FL.PIECE: one byte per step) */
};

/* fixed XDATA X_SET_SVC (spec/settings/README.md "State block"): on_start() clears it first */
static struct set_svc XDATA __at(X_SET_SVC) set_svc;
STATIC_ASSERT(sizeof(struct set_svc) <= X_DDCCI_SVC - X_SET_SVC, "settings state fits its block");

#if SILMA_VGA_IN
STATIC_ASSERT(sizeof(struct vga_store) == SLOG_VGA_SLOTS * SLOG_PAYLOAD, "its slots are full");
STATIC_ASSERT(SLOG_PAYLOAD % VGA_STORE_ENTRY == 0u, "a mode is in one slot");
static uint8_t XDATA set_vga_gen; /* vga_store_gen at the start of the save being written */
#define SET_W_FIRST  SET_W_VGA
#define VGA_FORGET() vga_store_clear() /* not 0 when something was kept */
#else
#define SET_W_FIRST  SET_W_EXT
#define VGA_FORGET() 0u
#endif

#if SILMA_DEBUG
/*
 * The power-cut hook of bench B3.2 (spec/settings/README.md "Power-cut hook", DEBUG builds only):
 * fixed XDATA X_SET_CUT, outside the linker window so the debug slave may poke it (debug_poke_allow
 * PO.RAM.FIXED). Byte 0 trigger (1-8: save defaults with OSD position = it), byte 1 busy (a record
 * write runs), byte 2 the pause before each piece in 50 ms units (0: 300 ms), bytes 3-4 the flash
 * status SR1 / SR2 read at the read arm (FL.BP.READ, OF-FL-BP), byte 5 the read arm, byte 6 the
 * write arm (SL.ARM), bytes 8-31 the values 0-23 of the saved image (the record's; the others have
 * no room here, the bench reads set_svc.img). crt0 does not clear the block: EV_START does.
 *
 * SL.ARM (m3-3 2026-12-15: the first M3 debug image erased settings sector A at its first
 * boot and 0x35 went silent): a DEBUG boot does nothing on the flash controller until the bench
 * arms it. The read arm starts the status read and the load (and the DDC/CI slave, svc_ddcci);
 * the write arm lets plan_next() erase and program. EV_START clears both at every boot.
 */
#define CUT_TRIGGER   0u    /* hook layout */
#define CUT_BUSY      1u    /* hook layout */
#define CUT_GAP       2u    /* hook layout; the pause in 50 ms units, 0 = CUT_GAP_MS */
#define CUT_SR1       3u    /* hook layout; FL.BP.READ */
#define CUT_SR2       4u    /* hook layout; FL.BP.READ */
#define CUT_ARM_READ  5u    /* hook layout; SL.ARM read arm */
#define CUT_ARM_WRITE 6u    /* hook layout; SL.ARM write arm */
#define CUT_ARM_KEY   0xA5u /* the poke that arms (no cold RAM or stray poke value) */
#define CUT_ARM_TAKEN 1u    /* what an arm byte reads once taken */
/* read arm pokes A1..A5 = the last step to take (DB65 row); the low nibble is the step */
#define CUT_ARM_STEP_KEY  0xA0u
#define CUT_ARM_KEY_MASK  0xF0u
#define CUT_ARM_STEP_MASK 0x0Fu
#define CUT_GAP_STEP_MS   50u  /* unit of the poked pause */
#define CUT_BLOCK         8u   /* hook layout */
#define CUT_SIZE          32u  /* hook layout, 8 + SLOG_PAYLOAD */
#define CUT_GAP_MS        300u /* a pause before each piece: the plug cut lands inside the record */
STATIC_ASSERT(CUT_BLOCK + SLOG_PAYLOAD <= CUT_SIZE, "the image fits the hook block");
STATIC_ASSERT(CUT_ARM_WRITE < CUT_BLOCK, "the arm bytes sit before the image");
static volatile uint8_t XDATA __at(X_SET_CUT) set_cut[CUT_SIZE];
static bool XDATA cut_slow;
static uint16_t XDATA cut_gap;
static uint8_t XDATA cut_read; /* read-arm steps taken, 0..SET_ARM_STEPS (svc.h) */
static uint8_t XDATA cut_goal; /* the last read-arm step the bench asked for */
/* scratch of cut_read_step(): XDATA, not a local (the DEBUG LAB link has no overlay RAM left) */
static uint8_t XDATA cut_key;
static bool XDATA cut_write; /* the write arm is taken: the log may erase and program */

static void cut_export(void)
{
	uint8_t i;

	for (i = 0u; i < SLOG_PAYLOAD; i++)
		set_cut[CUT_BLOCK + i] = set_svc.img[i];
}

static void cut_reset(void)
{
	uint8_t i;

	/* SL.ARM: both arms cleared, so every boot (a watchdog reset, a power cut) starts safe */
	for (i = 0u; i < CUT_SIZE; i++)
		set_cut[i] = 0u;
	cut_slow = false;
	cut_read = 0u;
	cut_goal = 0u;
	cut_write = false;
}

/* SL.ARM: no erase or program before the write arm; the step waits and is planned again */
static bool cut_hold(void)
{
	if (cut_write)
		return false;
	set_svc.phase = SET_PH_IDLE;
	k_timer_start(TMR_SET, SET_RETRY_MS);
	return true;
}

#define CUT_MARK(v) (set_cut[CUT_BUSY] = (v))
#define CUT_END()   (cut_slow = false)
#define CUT_START() (set_svc.t0 = k_now16(), CUT_MARK(1u))
/* the pause holds the record's pieces only (a sector roll's header goes at full speed) */
#define CUT_WAIT() \
	(cut_slow && set_svc.part != SET_W_HEADER && (uint16_t)(k_now16() - set_svc.t0) < cut_gap)
/* SL.ARM: the read arm loads (svc_set_cut_poll), not the boot */
#define boot_load() ((void)0)
#else
#define cut_export() ((void)0)
#define cut_reset()  ((void)0)
#define cut_hold()   false
#define CUT_MARK(v)  ((void)(v))
#define CUT_END()    ((void)0)
#define CUT_START()  ((void)0)
#define CUT_WAIT()   false
#define boot_load()  scan_start(true)
#endif

/* the first address of log sector @s (0 = A, 1 = B) */
static uint32_t sector_base(uint8_t s)
{
	return s != 0u ? FLASH_SETTINGS_B_START : FLASH_SETTINGS_A_START;
}

static uint32_t slot_addr(void)
{
	return sector_base(set_svc.sector) + (uint16_t)set_svc.slot * SLOG_SLOT_BYTES;
}

/* a dark window: no PWM edge to disturb (backlight off, steady on, or no PWM in this image) */
static bool dark(void)
{
	/* cppcheck-suppress duplicateExpression ; a constant without SILMA_BL_PWM */
	if (bl_pwm_quiet() == BL_PWM_QUIET_ALL)
		return true;
	return false;
}

static void step(uint8_t phase)
{
	set_svc.phase = phase;
	k_post(SVC_SET, EV_SET_STEP);
}

static void scan_start(bool load)
{
	slog_scan_begin(&set_svc.scan);
	set_svc.sector = 0u;
	set_svc.slot = 0u;
	set_svc.load = load;
	step(SET_PH_SCAN);
}

/*
 * a flash step failed: window closed, the log read again after the retry time (SL.LOAD rules
 * see a torn slot as used)
 */
static void fail(uint8_t e)
{
	flash_close();
	CUT_MARK(0u);
	CUT_END();
	set_svc.p_done = 0u;
	set_svc.err = e;
	if (set_svc.fails < SET_FAILS_MAX)
		set_svc.fails++;
	if (set_svc.fails == SET_FAILS_MAX)
		set_svc.want = false;
	set_svc.phase = SET_PH_IDLE;
	set_svc.rescan = true; /* EV_TIMER: scan again before the next plan */
	k_timer_start(TMR_SET, SET_RETRY_MS);
}

/*
 * The LED menu rows (spec/led_menu.md "Pages and rows"): the user states Picture, Searching and
 * No signal are the store values SV_LED_PICTURE + state; a colour, level or style row changes one
 * part of its state's value (LED_V())
 */
enum led_user_state {
	LED_ST_PIC,
	LED_ST_SEARCH,
	LED_ST_NOSIG,
	LED_STATES
};

STATIC_ASSERT(SV_LED_SEARCH - SV_LED_PICTURE == LED_ST_SEARCH &&
		      SV_LED_NOSIGNAL - SV_LED_PICTURE == LED_ST_NOSIG,
	      "the three LED states are store values next to each other");
/* unsigned: a store index at or above SV_LED_MENU wraps the difference above SV_LED_MENU */
STATIC_ASSERT(SV_LED_MENU - SV_COUNT <= SV_LED_MENU, "the LED menu ids are no store index");

enum led_part {
	LED_PART_COLOUR,
	LED_PART_LEVEL,
	LED_PART_STYLE,
	LED_PARTS
};

/* table code of a row = state x LED_PARTS + part; Preset and Swap have none */
#define LED_MF(st, part) ((uint8_t)((st) * LED_PARTS + (part)))
#define LED_MF_NONE      U8_MAX

/* per enum led_menu_field (svc/svc.h) */
static const uint8_t CODE set_led_mf[LED_MF_COUNT] = {
	LED_MF(LED_ST_NOSIG, LED_PART_COLOUR),
	LED_MF(LED_ST_NOSIG, LED_PART_LEVEL),
	LED_MF(LED_ST_NOSIG, LED_PART_STYLE),
	LED_MF(LED_ST_PIC, LED_PART_COLOUR),
	LED_MF(LED_ST_PIC, LED_PART_LEVEL),
	LED_MF(LED_ST_PIC, LED_PART_STYLE),
	LED_MF_NONE,
	LED_MF(LED_ST_SEARCH, LED_PART_COLOUR),
	LED_MF(LED_ST_SEARCH, LED_PART_LEVEL),
	LED_MF(LED_ST_SEARCH, LED_PART_STYLE),
	LED_MF_NONE,
};

/*
 * spec/led_menu.md "Row Lit": the colour of Picture, Searching and No signal per preset
 * (a lit state is Steady at 100 %); index preset x LED_STATES + state
 */
static const uint8_t CODE set_led_pre[LED_PRE_CUSTOM * LED_STATES] = {
	LED_COL_GREEN, LED_COL_RED, LED_COL_RED, /* Factory */
	LED_COL_OFF,   LED_COL_RED, LED_COL_RED, /* No signal */
	LED_COL_GREEN, LED_COL_OFF, LED_COL_OFF, /* Picture */
	LED_COL_OFF,   LED_COL_OFF, LED_COL_OFF, /* Off */
};

/* the last custom set of this power-on (live only, never saved) for the Preset row's Custom */
static struct {
	uint8_t v[LED_STATES]; /* the three state values */
	uint8_t have;          /* 1 = v holds a custom set */
	uint8_t hold;          /* 1 = a preset writes the states: no set in between is kept */
} XDATA set_led;

/* the preset the three states match (an Off state matches whatever its style and level are) */
static uint8_t led_preset(void)
{
	uint8_t p;
	uint8_t st;
	uint8_t c;
	uint8_t v;

	for (p = 0u; p < LED_PRE_CUSTOM; p++) {
		for (st = 0u; st < LED_STATES; st++) {
			c = set_led_pre[p * LED_STATES + st];
			v = set_svc.live[SV_LED_PICTURE + st];
			if (c == LED_COL_OFF) {
				if (LED_V_COLOUR(v) != LED_COL_OFF)
					break;
			} else if (v != LED_V(LED_LV_100, c, LED_STY_STEADY)) {
				break;
			}
		}
		if (st == LED_STATES)
			break;
	}
	return p;
}

/*
 * the LED settings to the LED service (spec/led_menu.md "What the firmware does"); a custom set is
 * kept for the Preset row
 */
static void led_out(void)
{
	uint8_t st;

	svc_led_values(set_svc.live[SV_LED_PICTURE], set_svc.live[SV_LED_SEARCH],
		       set_svc.live[SV_LED_NOSIGNAL], set_svc.live[SV_LED_SWAP]);
	if (set_led.hold != 0u || led_preset() != LED_PRE_CUSTOM)
		return;
	for (st = 0u; st < LED_STATES; st++)
		set_led.v[st] = set_svc.live[SV_LED_PICTURE + st];
	set_led.have = 1u;
}

/*
 * spec/led_menu.md "Migration of the old rows": the choices of the retired rows led_active
 * (On, Off, Dim) and led_save (Off, Breathing, Steady), spec/settings/values.tsv
 */
#define OLD_ACTIVE_OFF  1u
#define OLD_ACTIVE_DIM  2u
#define OLD_SAVE_OFF    0u
#define OLD_SAVE_BREATH 1u

/*
 * led_migrate() - the new LED values of a record written before them (spec/led_menu.md
 * "Migration of the old rows")
 *
 * An older record has 0xFF (above every maximum) in the new bytes: where led_picture /
 * led_nosignal came back out of range and the retired byte is in its old range, the new value
 * comes from the old one; the range check after this gives the rest their defaults (led_search
 * Red Steady 100 %, Swap Off). Dim was On until now: the user asked for a dim LED, it becomes Green
 * at 50 %. The two old bytes hold Volume and Audio mute now: the old value is no volume, so the
 * byte of such a record becomes 0xFF, which the range check turns into the default
 * (spec/settings/README.md "A retired byte used again").
 */
static void led_migrate(void)
{
	uint8_t old = set_svc.img[SV_RETIRED_LED_ACTIVE];

	if (set_svc.img[SV_LED_PICTURE] > sv_max[SV_LED_PICTURE]) {
		set_svc.img[SV_RETIRED_LED_ACTIVE] = SLOG_ERASED;
		if (old == OLD_ACTIVE_OFF)
			set_svc.img[SV_LED_PICTURE] =
				LED_V(LED_LV_100, LED_COL_OFF, LED_STY_STEADY);
		else if (old == OLD_ACTIVE_DIM)
			set_svc.img[SV_LED_PICTURE] =
				LED_V(LED_LV_50, LED_COL_GREEN, LED_STY_STEADY);
		else if (old <= SV_RETIRED_LED_ACTIVE_MAX)
			set_svc.img[SV_LED_PICTURE] = LED_V_FACTORY_PICTURE;
	}
	old = set_svc.img[SV_RETIRED_LED_SAVE];
	if (set_svc.img[SV_LED_NOSIGNAL] > sv_max[SV_LED_NOSIGNAL]) {
		set_svc.img[SV_RETIRED_LED_SAVE] = SLOG_ERASED;
		if (old == OLD_SAVE_OFF)
			set_svc.img[SV_LED_NOSIGNAL] =
				LED_V(LED_LV_100, LED_COL_OFF, LED_STY_STEADY);
		else if (old == OLD_SAVE_BREATH)
			set_svc.img[SV_LED_NOSIGNAL] =
				LED_V(LED_LV_100, LED_COL_RED, LED_STY_BREATH);
		else if (old <= SV_RETIRED_LED_SAVE_MAX)
			set_svc.img[SV_LED_NOSIGNAL] = LED_V_FACTORY_NOSIGNAL;
	}
}

#if SVC_RX_REPLUG
/*
 * the image is about to become the live values: only a change of variable refresh or of Turn
 * picture makes the source start anew, most loads have them all Off
 */
static void replug_look(void)
{
	if (set_svc.live[SV_VRR] != set_svc.img[SV_VRR] ||
	    set_svc.live[SV_FREESYNC] != set_svc.img[SV_FREESYNC] ||
	    set_svc.live[SV_PICTURE_TURN] != set_svc.img[SV_PICTURE_TURN])
		k_post(SVC_HDMI, EV_REPLUG);
}
#else
#define replug_look() ((void)0)
#endif

/*
 * the image becomes the live values (over a DDC/CI change that is not saved), and every one goes
 * to the side that applies it: backlight, LEDs, display, audio, OSD (a load, a new image, a reset).
 * The aspect setting goes to the display here, not only through the menu (EV_OSD_VALUES): the keys
 * start later, and the first picture would be planned twice
 */
static void values_out(void)
{
	uint8_t i;

	replug_look();
	for (i = 0u; i < SV_COUNT; i++)
		set_svc.live[i] = set_svc.img[i];
	svc_bl_brightness(set_svc.live[SV_BRIGHTNESS]);
	led_out();
	(void)svc_disp_aspect_set(set_svc.live[SV_ASPECT]); /* E_ARG: never, sv_max = the last id */
	svc_disp_values(set_svc.live);                      /* the picture's values */
	svc_audio_values(set_svc.live);                     /* Audio, Volume, Audio mute */
	svc_cec_setting(set_svc.live[SV_CEC]);
	k_post(SVC_OSD, EV_OSD_VALUES);
}

/* the slot set_svc.sector / slot into buf */
static void slot_read(void)
{
	flash_read(slot_addr(), set_svc.buf, SLOG_SLOT_BYTES);
}

#if SILMA_VGA_IN
/*
 * SL.VGA: what the analog input kept, from the slots before the extension in set_svc.slot. A part
 * that is not there, as after a save of an image without the input, is empty
 */
static void load_vga(void)
{
	uint8_t part = SLOG_VGA_SLOTS;
	uint8_t i;

	(void)vga_store_clear();
	while (part != 0u && set_svc.slot > 1u) {
		part--;
		set_svc.slot--;
		slot_read();
		if (!slog_vga_ok(set_svc.buf, part, set_svc.scan.seq))
			return;
		for (i = 0u; i < SLOG_PAYLOAD; i++)
			((uint8_t XDATA *)&vga_store)[part * SLOG_PAYLOAD + i] =
				set_svc.buf[SLOG_R_PAYLOAD + i];
	}
}
#else
#define load_vga() ((void)0)
#endif

/*
 * the newest record's values into the image. SL.EXT: the values from 24 on are in the slot before
 * it; a record of version 1 has none, and one whose extension does not match gives none: 0xFF,
 * which the range check turns into the defaults
 */
static void load_image(void)
{
	uint8_t i;

	set_svc.sector = set_svc.scan.sector;
	set_svc.slot = set_svc.scan.slot;
	slot_read();
	for (i = 0u; i < SLOG_PAYLOAD; i++)
		set_svc.img[i] = set_svc.buf[SLOG_R_PAYLOAD + i];
	for (; i < SV_COUNT; i++)
		set_svc.img[i] = SLOG_ERASED;
	if (set_svc.scan.version < SLOG_VERSION_V)
		return;
	set_svc.slot--; /* slot 0, a header, when a version 2 record is in slot 1: no extension */
	slot_read();
	if (!slog_ext_ok(set_svc.buf, set_svc.scan.seq))
		return;
	for (i = SLOG_PAYLOAD; i < SV_COUNT; i++)
		set_svc.img[i] = set_svc.buf[SLOG_R_PAYLOAD - SLOG_PAYLOAD + i];
	load_vga();
}

/* the values of the image into the live store and to the other sides (SL.LOAD) */
static void load_apply(void)
{
	uint8_t i;

	if (set_svc.scan.have)
		load_image();
	led_migrate();
	for (i = 0u; i < SV_COUNT; i++) {
		/* a byte keeps its meaning (led_migrate()); out of range = default */
		if (set_svc.img[i] < sv_min[i] || set_svc.img[i] > sv_max[i])
			set_svc.img[i] = sv_default[i];
	}
	set_svc.loaded = true;
	cut_export();
	values_out();
}

/*
 * the defaults of every value into the saved image (SL.RESET); 1 when the image changed (a byte,
 * not a bool: bool returns cost the DEBUG LAB link IRAM bits it does not have)
 */
static uint8_t img_defaults(void)
{
	uint8_t i;
	uint8_t v;
	uint8_t changed = 0u;

	for (i = 0u; i < SV_COUNT; i++) {
		v = sv_default[i];
		if (set_svc.img[i] != v)
			changed = 1u;
		set_svc.img[i] = v;
	}
	return changed;
}

static void plan_next(void);

/* the image goes live and to the other sides and is saved at once (SL.RESET) */
static void img_take(void)
{
	values_out();
	cut_export();
	set_svc.gen++;
	set_svc.fails = 0u;
	set_svc.want = true;
	/* a scan or a write running plans the save when it ends (write_done(), scan_step()) */
	if (set_svc.phase == SET_PH_IDLE)
		plan_next();
}

/* the bytes of the slot @part of the save into buf, and its writing from the first piece on */
#if SILMA_VGA_IN
/* SL.VGA: the slot of @part when it is one of the analog input's: the next piece of what it keeps
 */
static bool vga_slot(uint8_t part)
{
	if (part != SET_W_VGA)
		return false;
	part = set_svc.slot - set_svc.plan.slot;
	if (part == 0u)
		set_vga_gen = vga_store_gen;
	slog_vga(set_svc.buf, part, set_svc.plan.seq,
		 (const uint8_t XDATA *)&vga_store + part * SLOG_PAYLOAD);
	return true;
}

/* what is in its slots is what the input keeps now */
#define vga_fits() (set_vga_gen == vga_store_gen)
#else
#define vga_slot(part) ((void)(part), false)
#define vga_fits()     true
#endif

static void part_start(uint8_t part)
{
	set_svc.part = part;
	set_svc.piece = 0u;
	set_svc.p_done = 0u;
	if (vga_slot(part))
		; /* it is in buf */
	else if (part == SET_W_HEADER)
		slog_header(set_svc.buf, set_svc.plan.erases);
	else
		slog_record(set_svc.buf, part == SET_W_EXT ? SLOG_KIND_EXT_V : SLOG_KIND_V,
			    set_svc.plan.seq, set_svc.img, SV_COUNT);
	step(SET_PH_PIECE);
}

static void write_start(uint8_t sector, uint8_t slot)
{
	uint8_t e = flash_open();

	if (e != E_OK) {
		fail(e);
		return;
	}
	set_svc.sector = sector;
	set_svc.slot = slot;
	CUT_START();
	part_start(SET_W_FIRST);
}

/* the next step of the log: a save when one is due, else a tidy erase in a dark window */
static void plan_next(void)
{
	uint8_t want = 0u;
	uint8_t e;

	/* SET_FAILS_MAX failed steps: no more writes or erases until the next key change */
	if (set_svc.fails == SET_FAILS_MAX) {
		set_svc.phase = SET_PH_IDLE;
		return;
	}
	if (set_svc.want && set_svc.gen != set_svc.gen_flash)
		want = SLOG_WANT_SAVE;
	else
		set_svc.want = false;
	/* cppcheck-suppress knownConditionTrueFalse ; always dark without SILMA_BL_PWM */
	if (dark())
		want |= SLOG_WANT_DARK;
	switch (slog_plan(&set_svc.scan, want, &set_svc.plan)) {
	case SLOG_OP_WRITE:
		/* cppcheck-suppress knownConditionTrueFalse ; false without SILMA_DEBUG */
		if (cut_hold())
			break;
		set_svc.gen_write = set_svc.gen;
		write_start(set_svc.plan.sector, set_svc.plan.slot);
		break;
	case SLOG_OP_ERASE:
		/* cppcheck-suppress knownConditionTrueFalse ; false without SILMA_DEBUG */
		if (cut_hold())
			break;
		if (!svc_cec_quiet()) { /* the core stands still in an erase: not with a CEC frame
					 */
			k_timer_start(TMR_SET, SET_RETRY_MS);
			set_svc.phase = SET_PH_IDLE;
			break;
		}
		e = flash_open();
		if (e == E_OK) {
			/* a dimmed green LED dark over the erase stall (spec/led.md "Green LED") */
			led_soft_erase_begin();
			e = flash_erase(sector_base(set_svc.plan.sector));
			led_soft_erase_end();
		}
		if (e != E_OK) {
			fail(e);
			break;
		}
		set_svc.t0 = k_now16();
		step(SET_PH_ERASE_WAIT);
		break;
	case SLOG_OP_WAIT:
		set_svc.waits++;
		k_timer_start(TMR_SET, SET_RETRY_MS);
		set_svc.phase = SET_PH_IDLE;
		break;
	default:
		set_svc.phase = SET_PH_IDLE;
		/* a spare sector that still needs its erase: look again later (SL.SPARE) */
		if ((want & SLOG_WANT_DARK) == 0u &&
		    slog_plan(&set_svc.scan, SLOG_WANT_DARK, &set_svc.plan) == SLOG_OP_ERASE)
			k_timer_start(TMR_SET, SET_TIDY_MS);
		break;
	}
}

static void scan_done(void)
{
	set_svc.phase = SET_PH_IDLE;
	set_svc.rescan = false;
	plan_next();
}

static void load_step(void)
{
	load_apply();
	set_svc.gen_flash = set_svc.gen;
	scan_done();
}

static void scan_step(void)
{
	uint8_t k;

	for (k = 0u; k < SET_SCAN_SLOTS; k++) {
		slot_read();
		slog_scan_slot(&set_svc.scan, set_svc.sector, set_svc.slot, set_svc.buf);
		if (++set_svc.slot == SLOG_SLOTS) {
			set_svc.slot = 0u;
			if (++set_svc.sector == SLOG_SECTORS) {
				if (set_svc.load) {
					step(SET_PH_LOAD); /* a call of its own: two more slots */
					return;
				}
				scan_done();
				return;
			}
		}
	}
	k_post(SVC_SET, EV_SET_STEP);
}

/* the extension just written still has the values of the image */
static bool ext_fits(void)
{
	uint8_t i;

	if (!vga_fits())
		return false;
	for (i = SLOG_PAYLOAD; i < SV_COUNT; i++) {
		if (set_svc.buf[SLOG_R_PAYLOAD - SLOG_PAYLOAD + i] != set_svc.img[i])
			return false;
	}
	return true;
}

#if SILMA_VGA_IN
/* a slot of the analog input is written: the next one, or the extension */
static bool vga_slot_done(void)
{
	if (set_svc.part != SET_W_VGA)
		return false;
	slog_scan_slot(&set_svc.scan, set_svc.sector, set_svc.slot, set_svc.buf);
	set_svc.slot++;
	part_start((uint8_t)(set_svc.slot - set_svc.plan.slot) < SLOG_VGA_SLOTS ? SET_W_VGA :
										  SET_W_EXT);
	return true;
}
#else
#define vga_slot_done() false
#endif

/*
 * all pieces of the slot are in: after the extension comes its record, which makes the save count;
 * a header asks for a new scan
 */
static void write_done(void)
{
	if (vga_slot_done())
		return;
	if (set_svc.part == SET_W_EXT) {
		slog_scan_slot(&set_svc.scan, set_svc.sector, set_svc.slot, set_svc.buf);
		if (ext_fits()) {
			/* with the values as they are now: both slots hold one state (SL.EXT) */
			set_svc.gen_write = set_svc.gen;
			set_svc.slot++;
			part_start(SET_W_RECORD);
			return;
		}
		/* a value of it changed meanwhile: no record follows, the change has its own save
		 */
		flash_close();
		CUT_MARK(0u);
		CUT_END();
		set_svc.phase = SET_PH_IDLE;
		plan_next();
		return;
	}
	flash_close();
	set_svc.fails = 0u;
	set_svc.err = E_OK;
	if (set_svc.part == SET_W_HEADER) {
		scan_start(false);
		return;
	}
	CUT_MARK(0u); /* DEBUG hook: the record is committed (a header is not the hook's record) */
	CUT_END();
	slog_scan_slot(&set_svc.scan, set_svc.sector, set_svc.slot, set_svc.buf);
	set_svc.gen_flash = set_svc.gen_write;
	set_svc.saves++;
	if (set_svc.gen == set_svc.gen_flash)
		set_svc.want = false; /* else the debounce of the newer change sets it (EV_TIMER) */
	set_svc.phase = SET_PH_IDLE;
	plan_next();
}

/* the flash address and the bytes of the piece, in the state: plain call arguments, no spill */
static void piece_at(void)
{
	set_svc.at = slot_addr();
	set_svc.at += set_svc.p_off;
	set_svc.src = set_svc.buf + set_svc.p_off;
}

static void piece_step(void)
{
	uint8_t e;

	if (set_svc.p_done == 0u) {
		if (!slog_piece(set_svc.piece, &set_svc.p_off, &set_svc.p_len)) {
			write_done();
			return;
		}
		/* DEBUG hook: a pause before each piece */
		/* cppcheck-suppress knownConditionTrueFalse ; false without SILMA_DEBUG */
		if (CUT_WAIT()) {
			k_post(SVC_SET, EV_SET_STEP);
			return;
		}
	}
	/* BLD.FLASH: the stall of one port byte (FL.PIECE) ends before the next PWM edge; else the
	 * next pass
	 */
	if (bl_pwm_quiet() < BL_PWM_US(SET_PIECE_QUIET_US)) {
		k_post(SVC_SET, EV_SET_STEP);
		return;
	}
	piece_at();
	set_svc.at += set_svc.p_done;
	set_svc.src += set_svc.p_done;
	e = flash_program(set_svc.at, set_svc.src, 1u);
	if (e != E_OK) {
		fail(e);
		return;
	}
	set_svc.t0 = k_now16();
	step(SET_PH_PIECE_WAIT);
}

/* the flash is still busy: the next pass, or a failure past SET_BUSY_MAX_MS (a stuck flash) */
static void busy_wait(void)
{
	if ((uint16_t)(k_now16() - set_svc.t0) > SET_BUSY_MAX_MS)
		fail(E_BUSY);
	else
		k_post(SVC_SET, EV_SET_STEP);
}

static void piece_wait(void)
{
	uint8_t e;

	if (flash_busy()) {
		busy_wait();
		return;
	}
	/* the next byte of the piece, or the read-back of the whole piece */
	if (++set_svc.p_done < set_svc.p_len) {
		step(SET_PH_PIECE);
		return;
	}
	set_svc.p_done = 0u;
	piece_at();
	e = flash_verify(set_svc.at, set_svc.src, set_svc.p_len);
	if (e != E_OK) {
		fail(e);
		return;
	}
	set_svc.piece++;
	step(SET_PH_PIECE);
}

static void erase_step(void)
{
	uint8_t e;

	if (set_svc.phase == SET_PH_ERASE_WAIT) {
		if (flash_busy()) {
			busy_wait();
			return;
		}
		set_svc.check = 0u;
		step(SET_PH_ERASE_CHECK);
		return;
	}
	set_svc.at = sector_base(set_svc.plan.sector);
	set_svc.at += set_svc.check;
	e = flash_verify(set_svc.at, NULL, SET_CHECK_BYTES);
	if (e != E_OK) {
		fail(e);
		return;
	}
	set_svc.check += SET_CHECK_BYTES;
	if (set_svc.check < FLASH_SECTOR_BYTES) {
		k_post(SVC_SET, EV_SET_STEP);
		return;
	}
	/* erased and blank: its header in slot 0, the window still open (SL.HEADER) */
	set_svc.sector = set_svc.plan.sector;
	set_svc.slot = 0u;
	part_start(SET_W_HEADER);
}

static void on_start(void)
{
	uint8_t i;

	/* crt0 does not clear the state block (spec/settings/README.md "State block") */
	for (i = 0u; i < sizeof(set_svc); i++)
		((uint8_t XDATA *)&set_svc)[i] = 0u;
	for (i = 0u; i < SV_COUNT; i++) {
		set_svc.img[i] = sv_default[i];
		set_svc.live[i] = sv_default[i];
	}
	/* the LED service keeps no copy of the defaults: they come from here (svc_led EV_START) */
	led_out();
	cut_reset();
	boot_load(); /* DEBUG: nothing here, the read arm loads (SL.ARM) */
}

/* a plain helper: a BANKED function must not end with a BANKED call (docs/banking.md) */
static void picture_seek(void)
{
	svc_disp_pic_sync();
}

/* the debounce or a retry ended: a save is due; a scan or a write running picks it up */
static void save_due(void)
{
	if (set_svc.gen != set_svc.gen_flash && set_svc.fails < SET_FAILS_MAX)
		set_svc.want = true;
	if (set_svc.phase != SET_PH_IDLE || !set_svc.loaded)
		return;
	if (set_svc.rescan)
		scan_start(false); /* after a failed step */
	else
		plan_next();
}

void svc_set_run(uint8_t ev) BANKED
{
	if (ev == EV_START) {
		on_start();
		return;
	}
	if (ev == EV_TIMER) {
		save_due();
		return;
	}
	if (ev == EV_SET_PICTURE) {
		picture_seek();
		return;
	}
	/* if chain: SDCC makes a switch an ljmp table, refused in a code bank (gate xbank X4) */
	if (set_svc.phase == SET_PH_SCAN)
		scan_step();
	else if (set_svc.phase == SET_PH_LOAD)
		load_step();
	else if (set_svc.phase == SET_PH_PIECE)
		piece_step();
	else if (set_svc.phase == SET_PH_PIECE_WAIT)
		piece_wait();
	else if (set_svc.phase == SET_PH_ERASE_WAIT || set_svc.phase == SET_PH_ERASE_CHECK)
		erase_step();
}

static uint8_t set_put_value(uint8_t id, uint8_t v, uint8_t src);

#if SILMA_AUDIO_OUT
uint8_t svc_set_writing(void) BANKED
{
	return set_svc.phase != SET_PH_IDLE ? 1u : 0u;
}
#endif

#ifdef SILMA_UPD
uint8_t svc_set_flush(void) BANKED
{
	if (set_svc.phase == SET_PH_IDLE &&
	    (set_svc.gen == set_svc.gen_flash || set_svc.fails == SET_FAILS_MAX))
		return 0u;
	save_due();
	return 1u;
}
#endif

#if SILMA_VGA_IN
/* a new value of the analog input is saved as a key change is (SL.DEBOUNCE) */
void svc_set_vga(void) BANKED
{
	if (!set_svc.loaded)
		return; /* the load brings the saved ones */
	set_svc.gen++;
	set_svc.fails = 0u;
	set_svc.want = false;
	k_timer_start(TMR_SET, SET_DEBOUNCE_MS);
}
#endif

uint8_t svc_set_reset(void) BANKED
{
	if (!set_svc.loaded)
		return E_BUSY; /* the log is not read yet: its values would replace the defaults */
	if ((img_defaults() | VGA_FORGET()) != 0u)
		img_take();
	else
		values_out(); /* the saved image is the defaults: the live values follow, no record
			       */
	/*
	 * after the defaults reached the LED and OSD services: the LED blink is over the new look,
	 * the "Settings reset" card (the no signal card's second form) answers the user
	 */
	k_post(SVC_LED, EV_LED_WINK);
	k_post(SVC_OSD, EV_OSD_RESET);
	return E_OK;
}

/* the menu value of LED row @f (enum led_menu_field, svc/svc.h SV_LED_MENU) */
static uint8_t set_led_get(uint8_t f)
{
	uint8_t m;
	uint8_t v;

	if (f == LED_MF_PRESET)
		return led_preset();
	if (f == LED_MF_SWAP)
		return set_svc.live[SV_LED_SWAP];
	if (f >= LED_MF_COUNT)
		return 0u;
	m = set_led_mf[f];
	v = set_svc.live[SV_LED_PICTURE + m / LED_PARTS];
	m %= LED_PARTS;
	if (m == LED_PART_COLOUR)
		return LED_V_COLOUR(v);
	if (m == LED_PART_LEVEL)
		return LED_V_LEVEL(v);
	return LED_V_STYLE(v);
}

uint8_t svc_set_get(uint8_t id) BANKED
{
	if (id >= SV_LED_MENU)
		return set_led_get((uint8_t)(id - SV_LED_MENU));
	return id < SV_COUNT ? set_svc.live[id] : 0u;
}

/*
 * a preset's three state values (spec/led_menu.md "Row Lit"): a lit state Steady at 100 %, an
 * Off state keeps its style and level; Custom = the kept custom set
 */
static uint8_t led_preset_put(uint8_t p)
{
	uint8_t st;
	uint8_t c;
	uint8_t v;
	uint8_t err = E_OK;

	if (p >= LED_PRE_COUNT || (p == LED_PRE_CUSTOM && set_led.have == 0u))
		return E_ARG;
	if (!set_svc.loaded)
		return E_BUSY;
	set_led.hold = 1u;
	for (st = 0u; st < LED_STATES; st++) {
		v = set_svc.live[SV_LED_PICTURE + st];
		if (p == LED_PRE_CUSTOM) {
			v = set_led.v[st];
		} else {
			c = set_led_pre[p * LED_STATES + st];
			if (c != LED_COL_OFF)
				v = LED_V(LED_LV_100, c, LED_STY_STEADY);
			else
				v = LED_V(LED_V_LEVEL(v), LED_COL_OFF, LED_V_STYLE(v));
		}
		if (err == E_OK)
			err = set_put_value(SV_LED_PICTURE + st, v, SV_SRC_KEY);
	}
	set_led.hold = 0u;
	return err;
}

/* LED row @f takes choice @v: one part of a state value, Swap, or a preset (a key change) */
static uint8_t set_led_put(uint8_t f, uint8_t v)
{
	uint8_t m;
	uint8_t x;

	if (f == LED_MF_PRESET)
		return led_preset_put(v);
	if (f == LED_MF_SWAP)
		return set_put_value(SV_LED_SWAP, v, SV_SRC_KEY);
	if (f >= LED_MF_COUNT)
		return E_ARG;
	m = set_led_mf[f];
	x = set_svc.live[SV_LED_PICTURE + m / LED_PARTS];
	m %= LED_PARTS;
	if (m == LED_PART_COLOUR && v < LED_V_COLOURS)
		x = LED_V(LED_V_LEVEL(x), v, LED_V_STYLE(x));
	else if (m == LED_PART_LEVEL && v < LED_V_LEVELS)
		x = LED_V(v, LED_V_COLOUR(x), LED_V_STYLE(x));
	else if (m == LED_PART_STYLE && v < LED_V_STYLES)
		x = LED_V(LED_V_LEVEL(x), LED_V_COLOUR(x), v);
	else
		return E_ARG;
	return set_put_value(SV_LED_PICTURE + set_led_mf[f] / LED_PARTS, x, SV_SRC_KEY);
}

/*
 * the brightness: the backlight follows a changed value. Told here, not in set_put_value(): the
 * way to the PWM is the deepest of the firmware, and the LED rows' way to set_put_value() on top
 * of it was the worst case of the stack (gate imgcheck G6)
 */
static uint8_t set_bright_put(uint8_t v, uint8_t src)
{
	uint8_t old = set_svc.live[SV_BRIGHTNESS];
	uint8_t err = set_put_value(SV_BRIGHTNESS, v, src);

	if (set_svc.live[SV_BRIGHTNESS] != old)
		svc_bl_brightness(v);
	return err;
}

uint8_t svc_set_put(uint8_t id, uint8_t v, uint8_t src) BANKED
{
	if (id >= SV_LED_MENU && src <= SV_SRC_DDC)
		return set_led_put((uint8_t)(id - SV_LED_MENU), v);
	if (id == SV_BRIGHTNESS)
		return set_bright_put(v, src);
	return set_put_value(id, v, src);
}

uint8_t svc_set_defaults(uint8_t from, uint8_t to) BANKED
{
	uint8_t err = E_OK;

	for (; from <= to; from++)
		err = set_put_value(from, sv_default[from], SV_SRC_KEY);
	return err;
}

STATIC_ASSERT(SV_COUNT - 1u == SV_PICTURE_TURN && SV_HDR - 1u == SV_GAMMA,
	      "the values from the input range to the gamma are the picture's");

/* the live value @id into the saved image; 1 when that changed it (as img_defaults()) */
static uint8_t img_one(uint8_t id)
{
	if (set_svc.img[id] == set_svc.live[id])
		return 0u;
	set_svc.img[id] = set_svc.live[id];
	return 1u;
}

/*
 * img_one() for a key change. The user colours are one picture: a key change of one of them, or
 * the choice of them as the preset, saves them all as they are now, what DDC/CI set among them
 */
static uint8_t img_put(uint8_t id)
{
	uint8_t i;
	uint8_t changed = img_one(id);

	if (!SV_IS_USER(id) && (id != SV_COLOUR || set_svc.live[SV_COLOUR] != COLOUR_PRESET_USER))
		return changed;
	changed |= img_one(SV_COLOUR);
	for (i = SV_COLOUR_TEMP; i <= SV_BLACK_BLUE; i++)
		changed |= img_one(i);
	return changed;
}

/* svc_set_put() of a store value; the backlight is told by svc_set_put() */
static uint8_t set_put_value(uint8_t id, uint8_t v, uint8_t src)
{
	if (id >= SV_COUNT || v < sv_min[id] || v > sv_max[id] || src > SV_SRC_DDC)
		return E_ARG;
	if (!set_svc.loaded)
		return E_BUSY; /* the log is not read yet: its values would replace this one */
	/* a user colour under a colour preset is a change whatever the value */
	if (set_svc.live[id] != v ||
	    (SV_IS_USER(id) && set_svc.live[SV_COLOUR] != COLOUR_PRESET_USER)) {
		if (SV_IS_USER(id))
			svc_vcp_user(set_svc.live, id, v);
		else
			set_svc.live[id] = v;
		if (id == SV_CONTRAST || id == SV_COLOUR || id == SV_SHARPNESS ||
		    (id >= SV_INPUT_RANGE && id <= SV_GAMMA))
			svc_disp_values(set_svc.live);
		else if (id == SV_LED_PICTURE || id == SV_LED_SEARCH || id == SV_LED_NOSIGNAL ||
			 id == SV_LED_SWAP)
			led_out();
		else if (SVC_AUDIO_SETTING(id))
			svc_audio_values(set_svc.live);
		else if (SVC_REPLUG_SETTING(id))
			k_post(SVC_HDMI, EV_REPLUG);
		else if (id == SV_CEC)
			svc_cec_setting(v);
		/* the OSD shows a change it did not make (a key change comes from the OSD itself)
		 */
		if (src != SV_SRC_KEY)
			k_post(SVC_OSD, EV_OSD_VALUES);
	}
	/* BLD.DDC: only a key change is saved; the debounce starts again with every change */
	if (src == SV_SRC_KEY && sv_saved[id] != 0u && img_put(id) != 0u) {
		cut_export();
		set_svc.gen++;
		set_svc.fails = 0u;
		/* SL.DEBOUNCE: saved when the timer ends, not by a save already running */
		set_svc.want = false;
		k_timer_start(TMR_SET, SET_DEBOUNCE_MS);
	}
	return E_OK;
}

#if SILMA_DEBUG
/* SL.ARM: an arm byte poked to CUT_ARM_KEY is taken once (it then reads CUT_ARM_TAKEN) */
static bool cut_arm(uint8_t at)
{
	if (set_cut[at] != CUT_ARM_KEY)
		return false;
	set_cut[at] = CUT_ARM_TAKEN;
	return true;
}

/*
 * SL.ARM read arm, one step per tick (DB65 row; m3-3c 2026-12-15: the three steps in one
 * tick silenced 0x35, so each step now gets its own tick and read-back)
 */
static void cut_read_step(void)
{
	cut_key = set_cut[CUT_ARM_READ];
	if ((cut_key & CUT_ARM_KEY_MASK) == CUT_ARM_STEP_KEY &&
	    (cut_key & CUT_ARM_STEP_MASK) != 0u && (cut_key & CUT_ARM_STEP_MASK) <= SET_ARM_STEPS) {
		cut_key &= CUT_ARM_STEP_MASK;
		if (cut_key > cut_goal)
			cut_goal = cut_key;
		set_cut[CUT_ARM_READ] = cut_read; /* the key is taken; a lower one is dropped */
	}
	if (cut_read >= cut_goal)
		return;
	cut_read++;
	if (cut_read == SET_ARM_STATUS) {
		/* FL.BP.READ: the status the board powered up with, before any write window */
		set_cut[CUT_SR1] = flash_status(false);
		set_cut[CUT_SR2] = flash_status(true);
	} else if (cut_read == SET_ARM_LOAD) {
		scan_start(true); /* SL.LOAD */
	}
	set_cut[CUT_ARM_READ] = cut_read; /* the last one, the share, is the caller's (svc_ddcci) */
}

uint8_t svc_set_cut_poll(void) BANKED
{
	uint8_t k;

	if (!cut_write && cut_arm(CUT_ARM_WRITE))
		cut_write = true; /* a waiting step runs at its next retry (SET_RETRY_MS) */
	cut_read_step();
	if (cut_read < SET_ARM_LOAD)
		return cut_read;
	k = set_cut[CUT_TRIGGER];
	if (k == 0u)
		return cut_read;
	if (k > sv_max[SV_OSD_POSITION]) {
		set_cut[CUT_TRIGGER] = 0u;
		return cut_read;
	}
	/* kept until the store is idle (the boot tidy of an empty log takes ~0.2 s) */
	if (!set_svc.loaded || set_svc.phase != SET_PH_IDLE)
		return cut_read;
	set_cut[CUT_TRIGGER] = 0u;
	/*
	 * a known image: the defaults with OSD position k (the suite knows its bytes); HDMI CEC in
	 * the extension is On for an odd k, so a load tells an extension of another save
	 */
	(void)img_defaults();
	set_svc.img[SV_OSD_POSITION] = k;
	set_svc.img[SV_CEC] = k & 1u;
	cut_gap = set_cut[CUT_GAP]; /* one read of the poked byte */
	cut_gap *= CUT_GAP_STEP_MS;
	if (cut_gap == 0u)
		cut_gap = CUT_GAP_MS;
	cut_slow = true;
	img_take(); /* before the write arm the save waits (cut_hold) */
	return cut_read;
}
#endif
