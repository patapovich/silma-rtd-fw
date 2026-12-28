// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * OSD block verbs (ip/osd/osd.h). Writer of the OSD_* registers and of COLOR_OVERLAY_CTRL.osd_en.
 * Facts: spec/osd/README.md (ports, formats), write_sets.md (order), sram_map.tsv; generated data
 * and sizes: ip/osd/osd_tables.h (tools/gen_osd.py) and the page programs of ip/osd/osd_tiles.h
 * (tools/gen_osd_page.py). Main context only.
 */
#include "ip/osd/osd.h"
#include "ip/osd/osd_bar.h"
#include "ip/osd/osd_port.h"
#include "ip/osd/osd_tables.h"
#include "ip/osd/osd_text.h"
#include "ip/osd/osd_tiles.h"
#include "hal/reg.h"
#include "chip_fields.h"

/*
 * Values cut over several fields (REG_VFROM): the bit of the value where each upper field starts =
 * the widths of the fields below it. Font base 14 bits = top : mid : lo, map base 12 bits = hi : lo
 * [spec/osd/sram_map.tsv]; position H 12 bits = top : mid : lo, V 11
 * bits = hi : lo [spec/osd/write_sets.md "Minimal show", position].
 */
#define FONT_BASE_MID_AT OSD_BASES_FONT_BASE_LO_WIDTH
#define FONT_BASE_TOP_AT (OSD_BASES_FONT_BASE_LO_WIDTH + OSD_FONT_BASE_FONT_BASE_MID_WIDTH)
#define MAP_BASE_HI_AT   OSD_MAP_BASE_LO_MAP_BASE_LO_WIDTH
#define HPOS_MID_AT      OSD_POS_EN_HPOS_LO_WIDTH
#define HPOS_TOP_AT      (OSD_POS_EN_HPOS_LO_WIDTH + OSD_POS_H_HPOS_MID_WIDTH)
#define VPOS_HI_AT       OSD_POS_EN_VPOS_LO_WIDTH

/*
 * Byte offsets of the directory's section entries and of the value records, the bank 2 read size
 * and the register sink window come from tools/gen_osd_page.py (ip/osd/osd_tiles.h OSD_PG_SEC_AT_*,
 * OSD_PG_VAL_AT_*, OSD_PG_READ_BYTES, OSD_PG_REGS_*), the writer of the stream.
 */
/*
 * colour table bytes from entry 0: every entry the index field names, R, G, B each
 * [three data writes per entry]
 */
#define OSD_LUT_RGB_BYTES 3u
#define LUT_BYTES         ((uint16_t)(REG_FMAX(OSD_LUT_ADDR_INDEX) + 1u) * OSD_LUT_RGB_BYTES)
/*
 * the tile buffer holds the old cells, the new cells and the words of one value change, then the
 * value record in use (value_rec), in this order [OSD_PG_VALUE_CELLS cells each; 2 = old
 * and new blocks before the words; the record shares the buffer because the value path never runs
 * while a program plays, the only other writer of the tile buffer (XDATA of the DEBUG DP image,
 * osd3 p2c)]
 */
#define VAL_OLD_AT   0u
#define VAL_NEW_AT   (OSD_PG_VALUE_CELLS * OSD_WORD_BYTES)
#define VAL_WORDS_AT (2u * OSD_PG_VALUE_CELLS * OSD_WORD_BYTES)
#define VAL_REC_AT   (VAL_WORDS_AT + OSD_PG_VALUE_CELLS * OSD_PG_VAL_WORD_BYTES)
/* sink of a section the player refuses: its bytes are read and dropped [no sink code] */
#define SINK_NONE 0xFFu
#define EDIT_NONE 0xFFu /* no range item in value-edit state */
/*
 * a state change could not read its section list: no edit until osd_page_open [a byte
 * no menu row number reaches, beside EDIT_NONE: rows stay under 64 and a compact record row is
 * row | OSD_PG_ROW_COMPACT, also under this byte (tools/gen_osd_page.py card_compact refuses
 * rows from 0x40)]
 */
#define EDIT_BROKEN 0xFEu
/*
 * sink of a section a cursor move reads ahead (osd_page_select_lists): its bytes go into the tile
 * buffer, not to the port [a byte no OSD_PG_SINK_* reaches, below SINK_NONE]
 */
#define SINK_CAP 0xFEu
#define XOR_OFF  0xFFu /* no byte number of a word (osd_st.xi) */
/* bytes of an entry of the sinks TEXT: a text tile shares its step with no more than its entry */
#define TEXT_ENTRY 2u /* (tools/gen_osd_page.py TextStore.entries) */
/*
 * A cursor move made ready in the tile buffer (osd3 p4b): a block per row, the old row first: its
 * cell count (0 = no value record), the stream offset of its SRAM words and its cells in the look
 * after the move; then the two select lists unpacked (`off` of the old row, `on` of the new one),
 * OSD_PG_SELECT_CAP_HEAD bytes (write option, word address, count) before each section's data.
 * The value record (VREC) is read behind the row blocks while they are made; the lists overwrite
 * it afterwards
 */
#define MV_ROW_AT_N     0u
#define MV_ROW_AT_WORDS 1u
#define MV_ROW_AT_CELLS 3u
#define MV_ROW_BYTES    (MV_ROW_AT_CELLS + OSD_PG_VALUE_CELLS * OSD_WORD_BYTES)
#define MV_CAP_AT       (2u * MV_ROW_BYTES) /* two row blocks, the old and the new row */
/* the head of a read section: write option, word address high, low, byte count */
#define MV_CAP_AT_WOPT 0u
#define MV_CAP_AT_HI   1u
#define MV_CAP_AT_LO   2u
#define MV_CAP_AT_N    3u
#define MV_CAP_ROOM    (OSD_TILE_BYTES - MV_CAP_AT)
/* the move's state (osd_st.mv) [interface codes] */
#define MV_NONE  0u /* no move made ready */
#define MV_ROWS  1u /* rows made (osd_page_select_prep): the lists come next */
#define MV_LISTS 2u /* lists read too (osd_page_select_lists): osd_page_select_put() writes */

STATIC_ASSERT(OSD_ORIENT_COUNT == OSD_PG_ORIENTS, "the stream holds one program per orientation");
STATIC_ASSERT(VAL_REC_AT + OSD_PG_VALUE_REC <= OSD_TILE_BYTES,
	      "one value change and its value record fit the tile buffer");
STATIC_ASSERT(OSD_PG_VALUE_REC <= OSD_PG_READ_BYTES, "a value record fits the stream buffer");
STATIC_ASSERT(OSD_PG_DIR_HEAD + OSD_PG_SEC_MAX * OSD_PG_SEC_BYTES <= OSD_PG_DIR_BYTES,
	      "the most sections of a program fit its directory");
STATIC_ASSERT(OSD_PG_VALUE_CELLS < OSD_PG_VAL_MENU, "a value index never equals the menu marker");
STATIC_ASSERT(MV_CAP_AT <= VAL_REC_AT, "the row blocks of a move end before the value record");
STATIC_ASSERT(OSD_PG_SELECT_CAP <= MV_CAP_ROOM, "the lists of every move fit behind its rows");
STATIC_ASSERT(MV_CAP_ROOM <= UINT8_MAX, "a byte counts the lists of a move");
STATIC_ASSERT(VAL_REC_AT - VAL_WORDS_AT <= OSD_PG_READ_BYTES,
	      "the SRAM words of one value record fit the stream buffer");
STATIC_ASSERT(MV_CAP_AT_N + 1u == OSD_PG_SELECT_CAP_HEAD,
	      "the head of a read section ends in its count");
STATIC_ASSERT(OSD_PG_SINK_SRAM_TURN < SINK_CAP && OSD_PG_SINK_REGS < SINK_CAP &&
		      OSD_PG_SINK_LUT < SINK_CAP && OSD_PG_SINK_SRAM_MAP < SINK_CAP,
	      "no stream sink is the read-ahead sink");

/* L12: the work the other banks do for the player: reads and tiles (ip/osd/osd_tiles.h) */
struct osd_rd XDATA osd_rd;

/* L12: the one state of the block: the page program in progress */
static struct {
	uint8_t dir[OSD_PG_DIR_BYTES]; /* directory of the opened page program */
	uint8_t bi;                    /* next byte of osd_rd.buf */
	uint8_t xw[OSD_WORD_BYTES];    /* the word before, of a section of the sink SRAM_MAP */
	uint8_t xi;                    /* its next byte, XOR_OFF = a section of another sink */
	uint8_t orient;                /* orientation of the opened program */
	uint8_t rot;                   /* the OSD_ROT_CTRL value of osd_orientation() */
	uint8_t sec;                   /* section being played */
	uint8_t sink;                  /* its sink, OSD_PG_SINK_* */
	uint8_t bank;                  /* code bank of its bytes, OSD_TILE_*_BANK */
	uint8_t lit;                   /* literal bytes left of the current run */
	uint16_t list;                 /* stream entries of the loaded list, 0 = none */
	uint16_t end;                  /* stream end of the section */
	uint16_t reg;                  /* next register / colour table byte of a counted sink */
	uint16_t lim;                  /* end of that sink's window (register sink, colour table) */
	uint8_t ti;   /* bytes in osd_rd.tile (sink SRAM_TURN), of a text entry (TEXT) */
	uint8_t left; /* its tiles left, 0 = the next entry comes */
	uint8_t vcur[OSD_PG_VALUE_ROWS]; /* value index shown per range item, OSD_PG_VAL_MENU */
	uint8_t edit;                    /* menu row in value-edit state, EDIT_NONE, EDIT_BROKEN */
	uint8_t walk;  /* map rows the 90 / 270 remap walks in that state, 0 = every row */
	uint8_t swap;  /* row whose edit cells go in once the `on` list played, EDIT_NONE */
	uint8_t back;  /* next value row of values_back() */
	uint8_t bars;  /* 1 = the bars are drawn in the next step, the last one of a list */
	uint8_t err;   /* E_OK, E_ARG: the program played had a section the player refused */
	uint8_t pick;  /* map byte of one preset: h index << 4 | v index */
	uint8_t want;  /* choice of the loaded row (OSD_PG_LOAD_ROW) the menu shows, kept over pages
			*/
	uint8_t have;  /* choice in the list page's glyph slots, LOAD_NONE = a page without the row
			*/
	uint8_t due;   /* 1 = a list state's first end is not reached yet (load_start) */
	uint8_t built; /* menu row the program builds selected, OSD_PG_SELECT_NONE */
	uint8_t sel;   /* menu row the page shows selected (osd_page_select), OSD_PG_SELECT_NONE */
	uint8_t whole; /* what the last osd_blend() mixed, OSD_BLEND_* */
	uint8_t mv;    /* MV_*: the cursor move made ready in the tile buffer */
	uint8_t mn;    /* bytes of its lists read so far */
	uint8_t mh; /* tile buffer offset (from MV_CAP_AT) of the head of the section being read */
	uint16_t mon;  /* stream offset of the new row's `on` list */
	uint16_t moff; /* stream offset of the old row's `off` list */
} XDATA osd_st;

#define LOAD_NONE 0xFFu /* above every choice of the loaded row (OSD_PG_LOAD_COUNT) */

/*
 * the place record of osd_page_move(), in the section entries behind the first: free once the
 * program has played, a section list uses the first entry only (sec_begin) and a move never comes
 * while the program plays [XDATA of the DEBUG DP image]
 */
#define PLACE (&osd_st.dir[OSD_PG_DIR_HEAD + OSD_PG_SEC_BYTES])
STATIC_ASSERT(OSD_PG_PLACE_REC <= (OSD_PG_SEC_MAX - 1u) * OSD_PG_SEC_BYTES,
	      "a place record fits the section entries behind the first");

/* the value record in use (value_rec), in the tile buffer (VAL_REC_AT) */
#define VREC (&osd_rd.tile[VAL_REC_AT])

/* the data port at a word (ip/osd/osd_port.h), one copy of the code */
static void port_at(uint8_t wopt, uint16_t addr)
{
	OSD_PORT_AT(wopt, addr);
}

/* data port parked: window-control target, no byte selected [spec/osd/write_sets.md "Off"] */
static void port_park(void)
{
	reg_wr_byte(OSD_PORT_WOPT, OSD_PORT_WOPT_TARGET_WINCTRL);
}

void osd_setup(void)
{
	/*
	 * Write set "Off" of spec/osd/write_sets.md: hide first, park the port, then the engine
	 * off, in the reference order. Before the first page (release too)
	 * these are reset values except OSD_PORT_MISC.dbuf, which the reference build also clears
	 * at boot (spec/osd/driver.tsv boot_nonreset_writes). The overlay bit
	 * is a read-modify-write (reg_fwr_name keeps COLOR_OVERLAY_CTRL.bgacc of ip/scaler; owner
	 * split in spec/video/owners.tsv).
	 */
	reg_fwr_name(COLOR_OVERLAY_CTRL_OSD_EN, COLOR_OVERLAY_CTRL_OSD_EN_OFF);
	port_park();
	reg_fwr_name(OSD_POS_EN_RUN, OSD_POS_EN_RUN_OFF);
	/*
	 * plain font path: decoder and raw pass-through off [spec/osd/README.md "Formats";
	 *]
	 */
	reg_fwr_name(OSD_FONT_LOAD_DECOMP, OSD_FONT_LOAD_DECOMP_OFF);
	reg_fwr_name(OSD_FONT_LOAD_RAW_DECODE, OSD_FONT_LOAD_RAW_DECODE_OFF);
	reg_fwr_name(OSD_PORT_MISC_DBUF, OSD_PORT_MISC_DBUF_OFF);
	/*
	 * the slider bar windows and the handle are drawn over the characters; the one-colour
	 * fields of this register stay at their reset value 0, one-colour blending is not used
	 * (osd_blend) [spec/osd/README.md "Windows over the characters";
	 *]
	 */
	reg_wr_byte(OSD_BLEND_SEL, OSD_BLEND_SEL_WIN2_OVER_ON | OSD_BLEND_SEL_WIN8_OVER_ON |
					   OSD_BLEND_SEL_WIN9_OVER_ON);
}

/*
 * SRAM bases, in the order of the bases write of spec/osd/write_sets.md "Minimal show": font base
 * 14 bits over three fields, map base 12 bits, one-map mode with the second map base = the map
 *. Two-map mode stays at its reset value (off).
 */
static void bases(uint16_t map_base, uint16_t glyph_base)
{
	reg_fwr_rt(OSD_FONT_LOAD_FONT_BASE_TOP, REG_VFROM(glyph_base, FONT_BASE_TOP_AT));
	reg_fwr_rt(OSD_FONT_BASE_FONT_BASE_MID, REG_VFROM(glyph_base, FONT_BASE_MID_AT));
	reg_fwr_rt(OSD_BASES_MAP_BASE_HI, REG_VFROM(map_base, MAP_BASE_HI_AT));
	reg_fwr_rt(OSD_BASES_FONT_BASE_LO, LO8(glyph_base));
	reg_fwr_rt(OSD_MAP_BASE_LO_MAP_BASE_LO, LO8(map_base));
	reg_fwr(OSD_ROW_BASE_ROW_BASE, OSD_ROWCMD_BASE);
	reg_fwr_rt(OSD_MAP2_BASE_HI_MAPA_BASE_HI, REG_VFROM(map_base, MAP_BASE_HI_AT));
	reg_fwr_rt(OSD_MAP2_BASE_LO_MAPA_BASE_LO, LO8(map_base));
}

/*
 * lines the display timing stands lower than in the free run; outside osd_st, for it outlives a
 * page; 0 after a start, the free run
 */
static uint8_t XDATA win_drop;

/*
 * The OSD counts its lines from the display vertical sync. The panel's first line comes later, by
 * the back porch and win_drop. The global offset takes both, so no page has to know of them
 * (spec/osd/README.md "Fixed alignment offsets").
 */
static void line_offset(void)
{
	reg_fwr_rt(OSD_GLOBAL_VOFF_VOFF, OSD_FIX_GLOBAL_VOFF + win_drop);
}

void osd_shift(uint8_t lines)
{
	win_drop = lines;
	line_offset();
}

void osd_origin(uint16_t h, uint16_t v)
{
	/*
	 * Fixed controls the reference build writes before its first show, copied as hardware facts
	 * (open fact OF-OSD-OFFSETS; spec/osd/driver.tsv); vertical start on
	 * the display vertical sync. Rotation stays at its reset value (off): no verb until
	 * OF-OSD-ROTATE closes.
	 */
	line_offset();
	reg_fwr(OSD_GLOBAL_HOFF_HOFF, OSD_FIX_GLOBAL_HOFF);
	/* window offset H 11 at 90 / 270, 10 at 0 / 180 [spec/osd/driver.tsv win_hoff_rot]
	 */
	if (osd_st.orient == OSD_ORIENT_90 || osd_st.orient == OSD_ORIENT_270)
		reg_wr_byte(OSD_WIN_OFFSET,
			    reg_fval(OSD_WIN_OFFSET_WIN_VOFF, OSD_FIX_WIN_VOFF) |
				    reg_fval(OSD_WIN_OFFSET_WIN_HOFF, OSD_FIX_WIN_HOFF_ROT));
	else
		reg_wr_byte(OSD_WIN_OFFSET,
			    reg_fval(OSD_WIN_OFFSET_WIN_VOFF, OSD_FIX_WIN_VOFF) |
				    reg_fval(OSD_WIN_OFFSET_WIN_HOFF, OSD_FIX_WIN_HOFF));
	reg_fwr_name(OSD_FONT_MODE_VWIN_ALIGN, OSD_FONT_MODE_VWIN_ALIGN_ON);
	reg_fwr_name(OSD_VSTART_VSTART_SEL, OSD_VSTART_VSTART_SEL_DVS);
	/*
	 * position: H 12 bits in 4-pixel steps over three fields, V 11 bits in lines over two
	 * [spec/osd/write_sets.md "Minimal show", position]
	 */
	reg_fwr_name(OSD_POS_STEP_STEP, OSD_POS_STEP_STEP_PX4);
	reg_fwr_rt(OSD_POS_STEP_HPOS_TOP, REG_VFROM(h, HPOS_TOP_AT));
	reg_fwr_rt(OSD_POS_H_HPOS_MID, REG_VFROM(h, HPOS_MID_AT));
	reg_fwr_rt(OSD_POS_V_VPOS_HI, REG_VFROM(v, VPOS_HI_AT));
	reg_fwr_rt(OSD_POS_EN_HPOS_LO, LO8(h));
	reg_fwr_rt(OSD_POS_EN_VPOS_LO, LO8(v));
}

void osd_double(bool on)
{
	/*
	 * both axes (spec/osd/write_sets.md "Double size"). The transparency type
	 * in the same register belongs to osd_blend(): a blend set before the page stays.
	 */
	if (on) {
		reg_fwr_name(OSD_SIZE_BLEND_DBL_W, OSD_SIZE_BLEND_DBL_W_ON);
		reg_fwr_name(OSD_SIZE_BLEND_DBL_H, OSD_SIZE_BLEND_DBL_H_ON);
	} else {
		reg_fwr_name(OSD_SIZE_BLEND_DBL_W, OSD_SIZE_BLEND_DBL_W_OFF);
		reg_fwr_name(OSD_SIZE_BLEND_DBL_H, OSD_SIZE_BLEND_DBL_H_OFF);
	}
}

/*
 * the blend bit of the windows beside the card, for what osd_blend() mixes. The pill shows on a
 * page built with a selected row, in its list state only [spec/osd/STYLE.md "Highlight only in the
 * menu"]
 */
static void windows_blend(void)
{
	osd_windows_blend(osd_st.whole,
			  osd_st.built != OSD_PG_SELECT_NONE && osd_st.edit == EDIT_NONE ? 1u : 0u);
}

void osd_blend(uint8_t level, uint8_t what)
{
	/*
	 * The global level L (8 bits, osd_level_hi : level_lo) is the
	 * video's weight in 256ths: out = osd + floor((video - osd) x L / 256), L = 0 opaque
	 * [whole-plane window over Pi white at L 38 / 128 / 255, D
	 * CRC equal to the window painted in the computed colour]. What mixes is set by the
	 * transparency type: WINDOW mixes only the windows whose record blend
	 * bit is 1 (the generator sets it on the panel-colour windows) and leaves characters opaque
	 * under every level; ALL mixes the whole OSD, characters too (the see-through text the USER
	 * reported on 2026-12-15 came from ALL); WINDOW_CHARBG mixes the cell backgrounds too
	 *. The reference build reference build
	 * runs type WINDOW with blending windows.
	 * One-colour blending (OSD_VSTART.onecol_on) is not used: a blend-bit window mixed the same
	 * with it on or off, reference build keeps it off, so it stays off.
	 */
	reg_fwr_rt(COLOR_OVERLAY_CTRL_OSD_LEVEL_HI, REG_VFROM(level, OSD_LEVEL_LO_LEVEL_LO_WIDTH));
	reg_fwr_rt(OSD_LEVEL_LO_LEVEL_LO, level);
	reg_fwr_name(OSD_VSTART_ONECOL_ON, OSD_VSTART_ONECOL_ON_OFF);
	if (level == 0u)
		reg_fwr_name(OSD_SIZE_BLEND_TRANS_TYPE, OSD_SIZE_BLEND_TRANS_TYPE_NONE);
	else if (what == OSD_BLEND_WHOLE)
		reg_fwr_name(OSD_SIZE_BLEND_TRANS_TYPE, OSD_SIZE_BLEND_TRANS_TYPE_ALL);
	else /* OSD_BLEND_CARD (any other value too) */
		reg_fwr_name(OSD_SIZE_BLEND_TRANS_TYPE, OSD_SIZE_BLEND_TRANS_TYPE_WINDOW);
	/*
	 * a window without the record blend bit stays opaque under type ALL too, so the pill, the
	 * slider bars and the handle have it while the whole OSD fades, and not at rest, where they
	 * are opaque on the see-through card. The port is the player's while
	 * a page program or a state change list plays: its last step sets them (osd_page_step)
	 */
	osd_st.whole = what;
	if (osd_st.sec >= osd_st.dir[OSD_PG_AT_NSEC])
		windows_blend();
}

void osd_engine(bool on)
{
	/*
	 * engine run bit; the port is parked before the engine goes off (spec/osd/write_sets.md
	 * engine on and "Off")
	 */
	if (on) {
		reg_fwr_name(OSD_POS_EN_RUN, OSD_POS_EN_RUN_ON);
	} else {
		port_park();
		reg_fwr_name(OSD_POS_EN_RUN, OSD_POS_EN_RUN_OFF);
	}
}

void osd_visible(bool on)
{
	/*
	 * overlay mix of the OSD plane [on, off]: a
	 * read-modify-write of osd_en only, COLOR_OVERLAY_CTRL.bgacc (ip/scaler) is kept
	 * (COLOR_OVERLAY_CTRL_OSD_EN_KEEP; spec/video/owners.tsv)
	 */
	if (on)
		reg_fwr_name(COLOR_OVERLAY_CTRL_OSD_EN, COLOR_OVERLAY_CTRL_OSD_EN_ON);
	else
		reg_fwr_name(COLOR_OVERLAY_CTRL_OSD_EN, COLOR_OVERLAY_CTRL_OSD_EN_OFF);
}

/*
 * Bytes of the section being played from the code bank its entry names: the bank 2 part of the
 * page stream (osd_tile_read), the tile pool part of bank 3 (osd_pool_read) or of bank 4
 * (osd_pool4_read) or of bank 7 (osd_pool7_read, the large map images too); off counts inside
 * that bank's part, so the pool may grow past the 16-bit offsets [docs/banking.md "Bank 4"].
 * A bank the stream does not use reads nothing (the section ends). Every
 * other read of the player is a bank 2 read (osd_tile_read).
 */
static uint8_t sec_read(void)
{
	if (osd_st.bank == OSD_TILE_POOL7_BANK)
		return osd_pool7_read();
	if (osd_st.bank == OSD_TILE_POOL4_BANK)
		return osd_pool4_read();
	if (osd_st.bank == OSD_TILE_POOL_BANK)
		return osd_pool_read();
	if (osd_st.bank == OSD_TILE_STREAM_BANK)
		return osd_tile_read(osd_rd.off, osd_rd.buf, osd_rd.n);
	return 0u;
}

static uint16_t dir16(uint8_t at)
{
	return U16(osd_st.dir[at], osd_st.dir[at + 1u]);
}

/*
 * the head of a section a cursor move reads ahead, at the end of its lists in the tile buffer: the
 * write option of the sink, the word address, the byte count (cap_put counts). A move writes map
 * words and windows only (tools/gen_osd_page.py select_rows); any other sink, or no room (the
 * generator sizes OSD_PG_SELECT_CAP), is refused like a corrupt stream: nothing of it is kept
 */
static void cap_head(uint16_t addr)
{
	uint8_t XDATA *h = &osd_rd.tile[MV_CAP_AT + osd_st.mn];
	uint8_t w = OSD_PORT_WOPT_BYTESEL_ALL | OSD_PORT_WOPT_TARGET_WINCTRL;

	if (osd_st.sink == OSD_PG_SINK_SRAM)
		w = OSD_PORT_WOPT_BYTESEL_ALL | OSD_PORT_WOPT_TARGET_SRAM;
	else if (osd_st.sink == OSD_PG_SINK_WINCTRL_B0)
		w = OSD_PORT_WOPT_BYTESEL_B0 | OSD_PORT_WOPT_TARGET_WINCTRL;
	if ((osd_st.sink != OSD_PG_SINK_SRAM && osd_st.sink != OSD_PG_SINK_WINCTRL &&
	     osd_st.sink != OSD_PG_SINK_WINCTRL_B0) ||
	    osd_st.mn > MV_CAP_ROOM - OSD_PG_SELECT_CAP_HEAD) {
		osd_st.sink = SINK_NONE;
		osd_st.err = E_ARG;
		return;
	}
	h[MV_CAP_AT_WOPT] = w;
	h[MV_CAP_AT_HI] = HI8(addr);
	h[MV_CAP_AT_LO] = LO8(addr);
	osd_st.mh = osd_st.mn;
	osd_st.mn += OSD_PG_SELECT_CAP_HEAD;
	osd_st.sink = SINK_CAP;
}

/*
 * the target of section osd_st.sec: port address, colour table entry or first register. A
 * loaded section list keeps its entries in the stream: the entry of the section comes into the
 * directory's first entry (list_load checked that the whole list reads)
 */
static void sec_begin(void)
{
	uint8_t e = (uint8_t)(OSD_PG_DIR_HEAD + osd_st.sec * OSD_PG_SEC_BYTES);
	uint16_t addr;

	if (osd_st.list != 0u) {
		e = OSD_PG_DIR_HEAD;
		(void)osd_tile_read(osd_st.list + (uint16_t)osd_st.sec * OSD_PG_SEC_BYTES,
				    &osd_st.dir[OSD_PG_DIR_HEAD], OSD_PG_SEC_BYTES);
	}
	addr = dir16((uint8_t)(e + OSD_PG_SEC_AT_ADDR));
	osd_st.sink = osd_st.dir[e + OSD_PG_SEC_AT_WHAT] & OSD_PG_SEC_SINK_MASK;
	osd_st.bank = osd_st.dir[e + OSD_PG_SEC_AT_WHAT] >> OSD_PG_SEC_BANK_SHIFT;
	osd_rd.off = dir16((uint8_t)(e + OSD_PG_SEC_AT_OFF));
	osd_st.end = osd_rd.off + dir16((uint8_t)(e + OSD_PG_SEC_AT_LEN));
	osd_st.lit = 0u;
	osd_st.bi = 0u;
	osd_rd.n = 0u;
	osd_st.ti = 0u;
	osd_st.left = 0u;
	/* SRAM words, each XORed with the word before it: from here on the sink is SRAM (sink_put)
	 */
	osd_st.xi = XOR_OFF;
	if (osd_st.sink == OSD_PG_SINK_SRAM_MAP) {
		osd_st.sink = OSD_PG_SINK_SRAM;
		osd_st.xi = 0u;
		osd_st.xw[0] = 0u;
		osd_st.xw[1] = 0u;
		osd_st.xw[2] = 0u;
	}
	if (osd_st.mv == MV_ROWS) {
		cap_head(addr); /* a cursor move reads its lists ahead: nothing to the port */
		return;
	}
	if (osd_st.sink == OSD_PG_SINK_SRAM || osd_st.sink == OSD_PG_SINK_SRAM_TURN ||
	    osd_st.sink == OSD_PG_SINK_TEXT || osd_st.sink == OSD_PG_SINK_TEXT_TURN) {
		port_at(OSD_PORT_WOPT_BYTESEL_ALL | OSD_PORT_WOPT_TARGET_SRAM, addr);
	} else if (osd_st.sink == OSD_PG_SINK_WINCTRL) {
		port_at(OSD_PORT_WOPT_BYTESEL_ALL | OSD_PORT_WOPT_TARGET_WINCTRL, addr);
	} else if (osd_st.sink == OSD_PG_SINK_WINCTRL_B0) {
		/* rounded-corner byte: byte 0 only [spec/osd/window_fields.tsv round_word]
		 */
		port_at(OSD_PORT_WOPT_BYTESEL_B0 | OSD_PORT_WOPT_TARGET_WINCTRL, addr);
	} else if (osd_st.sink == OSD_PG_SINK_LUT && addr <= REG_FMAX(OSD_LUT_ADDR_INDEX)) {
		/*
		 * colour table opened once: entries follow each other, R, G, B each, up to the
		 * last entry the index field names
		 */
		reg_wr(OSD_LUT_ADDR_REG,
		       (uint8_t)(OSD_LUT_ADDR_ACC_ON | reg_fval_rt(OSD_LUT_ADDR_INDEX, LO8(addr))));
		osd_st.reg = addr * OSD_LUT_RGB_BYTES;
		osd_st.lim = LUT_BYTES;
	} else if (osd_st.sink == OSD_PG_SINK_REGS && addr >= OSD_PG_REGS_FIRST &&
		   addr < OSD_PG_REGS_FIRST + OSD_PG_REGS_BYTES) {
		/* only the generated register window (corner profiles), checked per byte too */
		osd_st.reg = addr;
		osd_st.lim = OSD_PG_REGS_FIRST + OSD_PG_REGS_BYTES;
	} else {
		/*
		 * unknown sink, colour table start past the last entry or register target
		 * outside the window: a corrupt stream writes nothing, osd_page_err() tells
		 */
		osd_st.sink = SINK_NONE;
		osd_st.err = E_ARG;
	}
}

static void sec_close(void)
{
	if (osd_st.sink == OSD_PG_SINK_LUT)
		reg_wr_byte(OSD_LUT_ADDR, OSD_LUT_ADDR_ACC_OFF);
	else if (osd_st.sink == SINK_CAP) /* a section read ahead: its byte count into its head */
		osd_rd.tile[MV_CAP_AT + osd_st.mh + MV_CAP_AT_N] =
			(uint8_t)(osd_st.mn - osd_st.mh - OSD_PG_SELECT_CAP_HEAD);
}

static void sink_put(uint8_t b)
{
	uint8_t k = osd_st.xi;

	if (k != XOR_OFF) {
		b ^= osd_st.xw[k];
		osd_st.xw[k] = b;
		k++;
		osd_st.xi = k == OSD_WORD_BYTES ? 0u : k;
	}
	if (osd_st.sink == OSD_PG_SINK_TEXT || osd_st.sink == OSD_PG_SINK_TEXT_TURN) {
		/* an entry: the text number, then its first tile and tiles - 1 (text_step) */
		if (osd_st.ti == 0u) {
			osd_rd.text = b;
			osd_st.ti = 1u;
		} else {
			osd_rd.piece = (uint8_t)(b >> OSD_PG_TEXT_FIRST_SHIFT);
			osd_st.left = (uint8_t)((b & OSD_PG_TEXT_RUN_MASK) + 1u);
			osd_st.ti = 0u;
		}
	} else if (osd_st.sink == OSD_PG_SINK_SRAM_TURN) {
		/*
		 * the 180 page plays the upright tiles: each whole tile is turned in bank 2, then
		 * written (no stored turned tile set; AUTO osd flash 2026-12-14)
		 */
		osd_rd.tile[osd_st.ti] = b;
		osd_st.ti++;
		if (osd_st.ti == OSD_TILE_BYTES) {
			osd_tile_turn();
			for (k = 0u; k < OSD_TILE_BYTES; k++)
				reg_fwr_rt(OSD_PORT_DATA_DATA, osd_rd.tile[k]);
			osd_st.ti = 0u;
		}
	} else if (osd_st.sink == OSD_PG_SINK_LUT || osd_st.sink == OSD_PG_SINK_REGS) {
		if (osd_st.reg >= osd_st.lim)
			return;
		if (osd_st.sink == OSD_PG_SINK_LUT)
			reg_fwr_rt(OSD_LUT_DATA_DATA, b);
		else
			/*
			 * corner profiles, one register per byte, inside OSD_PG_REGS_FIRST ..
			 * + OSD_PG_REGS_BYTES only [spec/osd/README.md "Window corners and
			 * blending"]; live, power-on values = these bytes
			 */
			reg_wr(osd_st.reg, b);
		osd_st.reg++;
	} else if (osd_st.sink < SINK_CAP) {
		reg_fwr_rt(OSD_PORT_DATA_DATA, b);
	} else if (osd_st.sink == SINK_CAP) {
		/* a byte of a cursor move's list into the tile buffer (sec_close counts) */
		if (osd_st.mn < MV_CAP_ROOM) {
			osd_rd.tile[MV_CAP_AT + osd_st.mn] = b;
			osd_st.mn++;
		} else {
			osd_st.err = E_ARG;
		}
	}
}

/* the next tile of the text entry, put together from its letters in code bank 3 */
static void text_step(void)
{
	osd_text_tile(osd_st.sink == OSD_PG_SINK_TEXT_TURN);
	osd_rd.piece++;
	osd_st.left--;
}

/* true when osd_rd.buf holds a byte of the section; reads code bank 2 when empty */
static bool fill(void)
{
	uint16_t n;

	if (osd_st.bi != osd_rd.n)
		return true;
	if (osd_rd.off >= osd_st.end)
		return false;
	n = osd_st.end - osd_rd.off;
	if (n > OSD_PG_READ_BYTES)
		n = OSD_PG_READ_BYTES;
	osd_rd.n = (uint8_t)n;
	osd_rd.n = sec_read();
	osd_rd.off += osd_rd.n;
	osd_st.bi = 0u;
	return osd_rd.n != 0u;
}

uint8_t osd_page_open(uint8_t page, uint8_t orient)
{
	uint16_t at = (uint16_t)((uint16_t)page * OSD_PG_ORIENTS + orient) * OSD_PG_DIR_BYTES;
	uint8_t i;

	if (page >= OSD_PG_PAGES || orient >= OSD_ORIENT_COUNT ||
	    osd_tile_read(at, osd_st.dir, OSD_PG_DIR_BYTES) != OSD_PG_DIR_BYTES ||
	    osd_st.dir[OSD_PG_AT_NSEC] > OSD_PG_SEC_MAX) {
		osd_st.dir[OSD_PG_AT_NSEC] = 0u;
		return E_ARG;
	}
	osd_st.orient = orient;
	osd_st.sec = 0u;
	osd_st.list = 0u;
	osd_st.edit = EDIT_NONE;
	osd_st.walk = 0u;
	osd_st.swap = EDIT_NONE;
	osd_st.back = 0u;
	osd_st.bars = 0u;
	osd_st.err = E_OK;
	osd_st.mv = MV_NONE;
	osd_st.have = OSD_PG_LOAD_BUILT;
	osd_st.due = 1u;
	for (i = 0u; i < OSD_PG_VALUE_ROWS; i++)
		osd_st.vcur[i] = OSD_PG_VAL_MENU;
	/* the row the program builds selected: the select table head (none: no table) */
	osd_st.built = OSD_PG_SELECT_NONE;
	at = dir16(OSD_PG_AT_SELECT);
	if (at != 0u && osd_tile_read(at, osd_rd.buf, OSD_PG_SELECT_HEAD) == OSD_PG_SELECT_HEAD)
		osd_st.built = osd_rd.buf[OSD_PG_SELECT_AT_BUILT];
	osd_st.sel = osd_st.built;
	osd_bars_open(dir16(OSD_PG_AT_VALUES));
	if (osd_st.dir[OSD_PG_AT_NSEC] != 0u)
		sec_begin();
	return E_OK;
}

static void value_swap(uint8_t row);
static bool values_back(void);
static void bars_draw(void);
static uint8_t load_start(void);

/*
 * The section list at stream offset @list (a count byte, at most OSD_PG_LIST_MAX, then the section
 * entries) replaces the opened program's sections; its entries stay in the stream (sec_begin reads
 * one per section, so the directory holds only the most sections of a program and a list may be
 * longer: tools/gen_osd_page.py list_max); the directory head (bases, origin, value,
 * edit and select tables) stays, so osd_page_value() keeps working. The generator keeps every
 * tile in the list page's glyph slots and every map cell at its word (tools/gen_osd_page.py
 * edit_rows, select_rows): the OSD memory never holds more than the list page
 * (spec/osd/style.tsv sram_headroom_words). A list that does not read whole: the section entries
 * of the opened program may be overwritten, nothing was played, so the page shows the state
 * before; every later state change is refused until the page is opened again (false).
 */
static bool list_load(uint16_t list)
{
	/*
	 * the count stays in buf[0]; the last entry read into the directory's first entry: when it
	 * reads, every entry before it does too (one stream, osd_tile_read)
	 */
	if (osd_tile_read(list, osd_rd.buf, 1u) == 1u && osd_rd.buf[0] <= OSD_PG_LIST_MAX &&
	    (osd_rd.buf[0] == 0u ||
	     osd_tile_read(list + 1u + (uint16_t)(uint8_t)(osd_rd.buf[0] - 1u) * OSD_PG_SEC_BYTES,
			   &osd_st.dir[OSD_PG_DIR_HEAD], OSD_PG_SEC_BYTES) == OSD_PG_SEC_BYTES)) {
		osd_st.dir[OSD_PG_AT_NSEC] = osd_rd.buf[0];
		osd_st.list = list + 1u;
		return true;
	}
	osd_st.dir[OSD_PG_AT_NSEC] = 0u;
	osd_st.edit = EDIT_BROKEN;
	return false;
}

/* play the loaded list from its first section (osd_page_step) */
static void list_start(void)
{
	osd_st.sec = 0u;
	osd_st.lit = 0u;
	osd_st.err = E_OK;
	if (osd_st.dir[OSD_PG_AT_NSEC] != 0u)
		sec_begin();
	else
		(void)osd_page_step();
}

bool osd_page_step(void)
{
	uint16_t out = 0u;
	uint8_t c;

	/*
	 * zero-run stream: c < OSD_TILE_ZR_RUN = c + 1 literals follow, else c - 0x7F zeros. The
	 * output count is checked at the loop top, so a step ends at most one zero run (128 B)
	 * past OSD_PG_STEP_BYTES; spec/osd/driver.tsv page_step_bytes counts that run. A tile
	 * of a text is a step of its own (driver.tsv text_step_us).
	 */
	while (osd_st.sec < osd_st.dir[OSD_PG_AT_NSEC]) {
		if (out >= OSD_PG_STEP_BYTES)
			return false;
		if (osd_st.left != 0u) {
			if (out <= TEXT_ENTRY)
				text_step();
			return false;
		}
		if (!fill()) {
			sec_close();
			osd_st.sec++;
			if (osd_st.sec < osd_st.dir[OSD_PG_AT_NSEC])
				sec_begin();
			else if (osd_st.mv == MV_NONE) /* the lists write the pill as at rest */
				windows_blend();
			continue;
		}
		c = osd_rd.buf[osd_st.bi];
		osd_st.bi++;
		if (osd_st.lit != 0u) {
			sink_put(c);
			osd_st.lit--;
			out++;
		} else if (c >= OSD_TILE_ZR_RUN) {
			c = (uint8_t)(c - OSD_TILE_ZR_RUN);
			do {
				sink_put(0u);
				out++;
			} while (c-- != 0u);
		} else {
			osd_st.lit = (uint8_t)(c + 1u);
		}
	}
	if (osd_st.swap != EDIT_NONE) {
		if (out != 0u)
			return false; /* in a step of its own */
		/*
		 * the `on` list played: the row takes its not-selected look; this step
		 * stays under 2.4 ms (L6) [spec/osd/driver.tsv
		 * edit_step_us]. A compact card's `off` list (the whole list page) played: the
		 * range items take their shown values again [gen_osd_page.py card_compact]
		 */
		if (osd_st.edit != EDIT_NONE)
			value_swap(osd_st.swap);
		else if (values_back())
			return false; /* the next row in the next step */
		osd_st.swap = EDIT_NONE;
		osd_st.bars = 1u; /* no list holds a bar or the handle */
		return false;
	}
	if (osd_st.bars != 0u) {
		osd_st.bars = 0u;
		bars_draw();
		out = 1u;
	}
	/* the list state is whole but for the name of the loaded row: in steps of their own */
	if (osd_st.due != 0u && out != 0u)
		return false;
	return load_start() == 0u;
}

void osd_page_place(void)
{
	bases(dir16(OSD_PG_AT_MAP_BASE), dir16(OSD_PG_AT_FONT_BASE));
	osd_cell_mode((osd_st.dir[OSD_PG_AT_FLAGS] & OSD_PG_FLAG_BIG) != 0u);
	osd_orientation(osd_st.orient);
	osd_origin(dir16(OSD_PG_AT_POS_H), dir16(OSD_PG_AT_POS_V));
	osd_double((osd_st.dir[OSD_PG_AT_FLAGS] & OSD_PG_FLAG_DOUBLE) != 0u);
}

uint8_t osd_page_move(uint8_t preset)
{
	uint8_t hi;
	uint8_t vi;

	/*
	 * spec/osd/STYLE.md "Position": the windows, row commands and map cells are all relative to
	 * the OSD origin (spec/osd/window_fields.tsv, page_hash.md), so a preset change writes only
	 * the position registers of osd_origin - no tile, map or window write. Its cost
	 * is two reads from code bank 2 (the place record, one map byte) and the register writes of
	 * osd_origin(): under 300 us with the code-line rule, measured in emu2, so it runs inside
	 * one event (L6) [spec/osd/driver.tsv move_us]. Whether a write in the middle of a
	 * frame shows the card torn for that one frame (position double buffer, OSD_PORT_MISC) is
	 * open (spec/osd/README.md "Position").
	 */
	if (preset >= OSD_PG_PLACES || osd_st.dir[OSD_PG_AT_NSEC] == 0u ||
	    osd_tile_read(dir16(OSD_PG_AT_PLACES), PLACE, OSD_PG_PLACE_REC) != OSD_PG_PLACE_REC ||
	    osd_tile_read(U16(PLACE[OSD_PG_PLACE_AT_MAP], PLACE[OSD_PG_PLACE_AT_MAP + 1u]) + preset,
			  &osd_st.pick, 1u) != 1u)
		return E_ARG;
	hi = (uint8_t)(osd_st.pick >> OSD_PG_PLACE_H_SHIFT);
	vi = (uint8_t)(osd_st.pick & OSD_PG_PLACE_V_MASK);
	if (hi >= OSD_PG_PLACE_VALS || vi >= OSD_PG_PLACE_VALS)
		return E_ARG;
	hi = (uint8_t)(OSD_PG_PLACE_AT_H + hi * OSD_PG_PLACE_VAL_BYTES);
	vi = (uint8_t)(OSD_PG_PLACE_AT_V + vi * OSD_PG_PLACE_VAL_BYTES);
	osd_origin(U16(PLACE[hi], PLACE[hi + 1u]), U16(PLACE[vi], PLACE[vi + 1u]));
	return E_OK;
}

void osd_cell_mode(bool big)
{
	/* 24 x 36 cells for the whole OSD [spec/osd/limits.tsv] */
	if (big)
		reg_fwr_name(OSD_CELL_MODE_BIG_CELL, OSD_CELL_MODE_BIG_CELL_ON);
	else
		reg_fwr_name(OSD_CELL_MODE_BIG_CELL, OSD_CELL_MODE_BIG_CELL_OFF);
}

void osd_orientation(uint8_t orient)
{
	uint8_t v = OSD_ROT_CTRL_MAPA_REMAP_ON;
	/* the row commands fill SRAM words 0 .. map base - 2, the end word is map base - 1 */
	uint8_t rows = (uint8_t)(dir16(OSD_PG_AT_MAP_BASE) - 1u);

	/*
	 * spec/osd/README.md "Rotation": at 90 / 270 the map remap
	 * walks the map as a grid (the generator writes one: every row the same count of one-cell
	 * words), map row r becomes a panel column as wide as its row height, word c a band as high
	 * as the cell width. The walk covers the row total of 0x3A3E (0 = nothing drawn; read live
	 * every frame). Direction CW puts row 0 at the panel right, CCW at the left: Silma's 90
	 * turns the viewer top to the panel left (gen_osd_page.py turn_window), so 90 = CCW and
	 * 270 = CW (the reference names CW "90"). One map: map B remap and its total stay 0.
	 * 0 / 180 keep the map remap of the reference build with the totals
	 * at their reset value 0, the state of every 0-degree bench proof. The glyphs turn later,
	 * after their upload: osd_font_turn().
	 */
	if (orient == OSD_ORIENT_90 || orient == OSD_ORIENT_270) {
		/* a compact card at 270 ends the walk below its row */
		if (osd_st.walk != 0u)
			rows = osd_st.walk;
		v |= OSD_ROT_CTRL_AUTO_ROT_ON;
		v |= orient == OSD_ORIENT_270 ? OSD_ROT_CTRL_ROT_DIR_CW : OSD_ROT_CTRL_ROT_DIR_CCW;
		reg_fwr_name(OSD_ROTATE_MAP_ROT, OSD_ROTATE_MAP_ROT_ON);
	} else {
		rows = 0u;
		reg_fwr_name(OSD_ROTATE_MAP_ROT, OSD_ROTATE_MAP_ROT_OFF);
	}
	reg_wr(OSD_REMAP_ROWS_REG, rows);
	reg_wr(OSD_REMAP_MAPA_REG, rows);
	reg_fwr_name(OSD_REMAP_MAPB_MAPB_ROWS, OSD_REMAP_MAPB_MAPB_ROWS_NONE);
	reg_wr(OSD_ROT_CTRL_REG, v);
	osd_st.rot = v;
}

void osd_font_turn(uint8_t back)
{
	/*
	 * the whole font library turns in SRAM by the direction of osd_orientation(): a 24 x 36
	 * glyph becomes its 36 x 24 turn, the turn the map remap expects. Upright tiles under the
	 * remap without it draw scrambled. It runs only while the
	 * engine runs, and the hardware clears the bit when done.
	 * Every build uploads its tiles upright again; a state list with tile uploads runs between
	 * a turn back and the next turn (svc_osd). Back: the exact inverse is map turn off, then
	 * the turn bit with the SAME direction bits and auto rotation and remap off; the other
	 * direction gives other glyphs.
	 */
	if (back) {
		reg_fwr_name(OSD_ROTATE_MAP_ROT, OSD_ROTATE_MAP_ROT_OFF);
		reg_wr(OSD_ROT_CTRL_REG, (uint8_t)((osd_st.rot & OSD_ROT_CTRL_ROT_DIR_MASK) |
						   OSD_ROT_CTRL_FONT_BACK_ON));
		return;
	}
	reg_wr(OSD_ROT_CTRL_REG, (uint8_t)(osd_st.rot | OSD_ROT_CTRL_FONT_BACK_ON));
}

uint8_t osd_font_turn_busy(void)
{
	/* a uint8_t, not a bool: no bit variable (the LAB image's internal RAM is full) */
	return reg_frd(OSD_ROT_CTRL_FONT_BACK);
}

#if SILMA_DEBUG /* the DEBUG commands C5 17-1B (svc/svc_dbg.c) only */
uint8_t XDATA osd_sram_rd[OSD_SRAM_RD_SEQ + 1u];

#ifdef OSD_PORT_MISC_RD_SEL_REG
#define SRAM_RD_SEL_ON()  reg_fwr_name(OSD_PORT_MISC_RD_SEL, OSD_PORT_MISC_RD_SEL_ON)
#define SRAM_RD_SEL_OFF() reg_fwr_name(OSD_PORT_MISC_RD_SEL, OSD_PORT_MISC_RD_SEL_OFF)
#else /* a chip without the read select: its port reads as it is */
#define SRAM_RD_SEL_ON()  ((void)0)
#define SRAM_RD_SEL_OFF() ((void)0)
#endif

void osd_sram_read(uint16_t word)
{
	uint8_t i;
	uint8_t mode = (uint8_t)(HI8(word) >> OSD_SRAM_RD_MODE_SHIFT);
	uint8_t tgt = OSD_PORT_WOPT_TARGET_WINCTRL;

	/*
	 * DEBUG read-back probe (OF-OSD-READBACK): read select on, the address in the space of the
	 * mode, 12 data port reads. The window-control space reads its records back (mode 3); the
	 * glyph / map SRAM reads zeros in every mode. Modes: 0
	 * target 1, 1 target 3, 2 target 2 with the engine stopped for the reads, 3 window control
	 */
	word &= OSD_SRAM_RD_WORD_MASK;
	if (mode == OSD_SRAM_RD_MODE_T1)
		tgt = OSD_PORT_WOPT_TARGET_T1;
	else if (mode == OSD_SRAM_RD_MODE_T3)
		tgt = OSD_PORT_WOPT_TARGET_T3;
	else if (mode == OSD_SRAM_RD_MODE_STOPPED)
		tgt = OSD_PORT_WOPT_TARGET_SRAM;
	if (mode == OSD_SRAM_RD_MODE_STOPPED)
		reg_fwr_name(OSD_POS_EN_RUN, OSD_POS_EN_RUN_OFF);
	SRAM_RD_SEL_ON();
	port_at(OSD_PORT_WOPT_BYTESEL_ALL | tgt, word);
	for (i = 0u; i < OSD_SRAM_RD_SEQ; i++)
		osd_sram_rd[i] = reg_frd(OSD_PORT_DATA_DATA);
	SRAM_RD_SEL_OFF();
	port_park();
	if (mode == OSD_SRAM_RD_MODE_STOPPED)
		reg_fwr_name(OSD_POS_EN_RUN, OSD_POS_EN_RUN_ON);
	osd_sram_rd[OSD_SRAM_RD_SEQ]++;
}

static uint16_t XDATA dbg_wp;
static uint8_t XDATA dbg_b0;
static uint8_t XDATA dbg_b1;

void osd_dbg_poke(uint8_t op, uint8_t a, uint8_t b)
{
	/*
	 * DEBUG word writes for the bench format tests (D CRC against blank-cell pictures,
	 *): op PTR sets the word pointer (bit 15 = window control), op STAGE
	 * holds bytes 0 and 1, any other op writes the word (staged bytes, byte 2 = @a) @b times
	 */
	if (op == OSD_DBG_POKE_PTR) {
		dbg_wp = U16(a, b);
	} else if (op == OSD_DBG_POKE_STAGE) {
		dbg_b0 = a;
		dbg_b1 = b;
	} else if (op == OSD_DBG_POKE_REG) {
		/*
		 * the rotation remap row totals and rotation control, the map rotation and window
		 * offset, the corner profiles: the registers of the bench tests T3 / T4
		 * (osd-review2); the blend select, one-colour and transparency type registers of
		 * the OF-OSD-ALPHA / OF-OSD-TRANSP tests; nothing else
		 */
		if ((a >= LO8(OSD_REMAP_ROWS_REG) && a <= LO8(OSD_ROT_CTRL_REG)) ||
		    (a >= LO8(OSD_BLEND_SEL_REG) && a <= LO8(OSD_SIZE_BLEND_REG)) ||
		    a == LO8(OSD_ROTATE_REG) || a == LO8(OSD_WIN_OFFSET_REG) ||
		    (a >= LO8(OSD_PG_REGS_FIRST) &&
		     a < (uint8_t)(LO8(OSD_PG_REGS_FIRST) + OSD_PG_REGS_BYTES)))
			reg_wr(U16(HI8(OSD_ROT_CTRL_REG), a), b);
	} else if (op == OSD_DBG_POKE_LUT) {
		/* one colour table entry, the page program's write order (R, G, B data writes) */
		if (a <= REG_FMAX(OSD_LUT_ADDR_INDEX)) {
			reg_wr(OSD_LUT_ADDR_REG,
			       (uint8_t)(OSD_LUT_ADDR_ACC_ON | reg_fval_rt(OSD_LUT_ADDR_INDEX, a)));
			reg_fwr_rt(OSD_LUT_DATA_DATA, dbg_b0);
			reg_fwr_rt(OSD_LUT_DATA_DATA, dbg_b1);
			reg_fwr_rt(OSD_LUT_DATA_DATA, b);
			reg_wr_byte(OSD_LUT_ADDR, OSD_LUT_ADDR_ACC_OFF);
		}
	} else if (op == OSD_DBG_POKE_LEVEL) {
		/* blend level sweep: level @a, @b = 0 the blend-bit windows, 1 the whole OSD */
		if (b <= OSD_BLEND_WHOLE)
			osd_blend(a, b);
	} else {
		port_at(OSD_PORT_WOPT_BYTESEL_ALL |
				((dbg_wp & OSD_WPTR_WINCTRL) != 0u ? OSD_PORT_WOPT_TARGET_WINCTRL :
								     OSD_PORT_WOPT_TARGET_SRAM),
			(uint16_t)(dbg_wp & OSD_SRAM_RD_WORD_MASK));
		dbg_wp = (uint16_t)(dbg_wp + b);
		while (b != 0u) {
			reg_fwr_rt(OSD_PORT_DATA_DATA, dbg_b0);
			reg_fwr_rt(OSD_PORT_DATA_DATA, dbg_b1);
			reg_fwr_rt(OSD_PORT_DATA_DATA, a);
			b--;
		}
		port_park();
	}
	osd_sram_rd[OSD_SRAM_RD_SEQ]++;
}
#endif

void osd_cells_write(uint16_t map_word, const uint8_t XDATA *cells, uint8_t n)
{
	uint16_t k = (uint16_t)n * OSD_WORD_BYTES;

	/* map cells are plain SRAM words [spec/osd/char_cmd.tsv; spec/osd/driver.tsv
	 * page_value_us]
	 */
	port_at(OSD_PORT_WOPT_BYTESEL_ALL | OSD_PORT_WOPT_TARGET_SRAM, map_word);
	while (k != 0u) {
		reg_fwr_rt(OSD_PORT_DATA_DATA, *cells);
		cells++;
		k--;
	}
}

/*
 * the value record in VREC draws its row in the look the page shows: the record's data
 * block is the look the program builds, its alt block the other one; alt while the row's
 * selection differs from the built one (tools/gen_osd_page.py select_rows; 0 = no other look).
 * While a row is in value-edit state or on its compact card no row counts as selected: no pill
 * outside the menu list, every row in its not-selected look (spec/osd/STYLE.md "Highlight
 * only in the menu")
 */
static void vrec_look(void)
{
	uint8_t row = VREC[OSD_PG_VAL_AT_ROW];
	uint8_t sel = osd_st.sel;

	/* a value-edit state or a compact card is up: no row shows selected */
	if (osd_st.edit < EDIT_BROKEN)
		sel = EDIT_NONE;
	/*
	 * the row is selected but not built so, or built so but not selected; nested tests, no
	 * bool (SDCC keeps a compare result in an IRAM bit)
	 */
	if (row == sel) {
		if (row == osd_st.built)
			return;
	} else if (row != osd_st.built) {
		return;
	}
	if ((VREC[OSD_PG_VAL_AT_ALT] | VREC[OSD_PG_VAL_AT_ALT + 1u]) == 0u)
		return;
	VREC[OSD_PG_VAL_AT_DATA] = VREC[OSD_PG_VAL_AT_ALT];
	VREC[OSD_PG_VAL_AT_DATA + 1u] = VREC[OSD_PG_VAL_AT_ALT + 1u];
}

/*
 * the value record of menu row @row of the opened program into VREC, data block in the
 * shown look (vrec_look); returns its index, or OSD_PG_VALUE_ROWS when the program has none for
 * that row
 */
static uint8_t value_rec(uint8_t row)
{
	uint16_t at = dir16(OSD_PG_AT_VALUES);
	uint8_t i;
	uint8_t n;

	if (at == 0u || osd_tile_read(at, osd_rd.buf, 1u) != 1u)
		return OSD_PG_VALUE_ROWS;
	n = osd_rd.buf[0];
	for (i = 0u; i < n && i < OSD_PG_VALUE_ROWS; i++) {
		if (osd_tile_read(at + 1u + (uint16_t)i * OSD_PG_VALUE_REC, VREC,
				  OSD_PG_VALUE_REC) != OSD_PG_VALUE_REC)
			break;
		if (VREC[OSD_PG_VAL_AT_ROW] == row) {
			vrec_look();
			return i;
		}
	}
	return OSD_PG_VALUE_ROWS;
}

/*
 * Write the cells of the value record in VREC whose words differ between value index @fi
 * (OSD_PG_VAL_MENU = every cell, a look change) and value index @ti: these are the cells
 * osd_design.value_change() lists (USER Amendment 5: map writes, no tile upload; host test
 * test_value_table of tests/host/test_gen_osd_page.py). The cells of a value come from
 * osd_value_cells() in code bank 2, beside the stream it reads. The round ends of a track are drawn
 * as its bar shows them now, so a value change writes digits only: the bar moves from frame to
 * frame (osd_page_bars).
 */
static void cells_put(uint8_t fi, uint8_t ti)
{
	uint8_t XDATA *old = &osd_rd.tile[VAL_OLD_AT];
	uint8_t XDATA *nw = &osd_rd.tile[VAL_NEW_AT];
	uint8_t XDATA *wd = &osd_rd.tile[VAL_WORDS_AT];
	uint8_t n = VREC[OSD_PG_VAL_AT_CELLS];
	uint8_t k = osd_bar_caps(VREC[OSD_PG_VAL_AT_ROW]);
	uint8_t b;

	(void)osd_tile_read(U16(VREC[OSD_PG_VAL_AT_WORDS], VREC[OSD_PG_VAL_AT_WORDS + 1u]), wd,
			    (uint8_t)(n * OSD_PG_VAL_WORD_BYTES));
	if (fi != OSD_PG_VAL_MENU)
		osd_value_cells(old, VREC, k, fi);
	osd_value_cells(nw, VREC, k, ti);
	for (k = 0u; k < n; k++) {
		for (b = 0u; b < OSD_WORD_BYTES && fi != OSD_PG_VAL_MENU; b++) {
			if (old[k * OSD_WORD_BYTES + b] != nw[k * OSD_WORD_BYTES + b])
				break;
		}
		if (b != OSD_WORD_BYTES)
			osd_cells_write(U16(wd[k * OSD_PG_VAL_WORD_BYTES],
					    wd[k * OSD_PG_VAL_WORD_BYTES + 1u]),
					&nw[k * OSD_WORD_BYTES], 1u);
	}
}

/* a value record the player can show: cells within its buffers, track cells within the cells */
static bool vrec_ok(void)
{
	if (VREC[OSD_PG_VAL_AT_CELLS] > OSD_PG_VALUE_CELLS ||
	    VREC[OSD_PG_VAL_AT_TRACK] > VREC[OSD_PG_VAL_AT_CELLS])
		return false;
	if (VREC[OSD_PG_VAL_AT_TRACK] != 0u && VREC[OSD_PG_VAL_AT_SPAN] == 0u)
		return false;
	return true;
}

/* 1 when the value record in VREC is the loaded row's: an index record with a load table */
static uint8_t vrec_loads(void)
{
	if (VREC[OSD_PG_VAL_AT_TRACK] != 0u)
		return 0u;
	return (VREC[OSD_PG_VAL_AT_BAR] | VREC[OSD_PG_VAL_AT_BAR + 1u]) != 0u ? 1u : 0u;
}

/*
 * The end of a page program or of a list that brings the list state back, once: when the glyph
 * slots of the loaded row hold another name than the menu shows, the section list of that name
 * starts (spec/osd/README.md "Loaded names"). At 90 / 270 it plays while the library is upright,
 * before the turn. Returns 1 when more steps follow. A list that does not read: the page keeps
 * the old name and refuses state changes, as after every broken list (list_load).
 */
static uint8_t load_start(void)
{
	uint16_t at;

	if (osd_st.due == 0u || osd_st.edit != EDIT_NONE)
		return 0u;
	osd_st.due = 0u;
	if (value_rec(OSD_PG_LOAD_ROW) >= OSD_PG_VALUE_ROWS || vrec_loads() == 0u) {
		osd_st.have = LOAD_NONE;
		return 0u;
	}
	if (osd_st.want == osd_st.have)
		return 0u;
	at = U16(VREC[OSD_PG_VAL_AT_BAR], VREC[OSD_PG_VAL_AT_BAR + 1u]);
	if (osd_tile_read(at + (uint8_t)(osd_st.want * OSD_PG_LOAD_AT_BYTES), osd_rd.buf,
			  OSD_PG_LOAD_AT_BYTES) != OSD_PG_LOAD_AT_BYTES ||
	    !list_load(U16(osd_rd.buf[0], osd_rd.buf[1])))
		return 0u;
	osd_st.have = osd_st.want;
	osd_st.sec = 0u;
	sec_begin();
	return 1u;
}

uint8_t osd_page_choice(uint8_t choice)
{
	if (choice < OSD_PG_LOAD_COUNT)
		osd_st.want = choice;
	/*
	 * due: the end of what plays now loads the name; a state of its own (value-edit, a compact
	 * card): the end of its `off` list does
	 */
	if (osd_st.due != 0u || osd_st.edit != EDIT_NONE || osd_st.have == LOAD_NONE)
		return 0u;
	return osd_st.want != osd_st.have ? 1u : 0u;
}

uint8_t osd_page_value(uint8_t row, uint8_t value)
{
	uint8_t i;
	uint8_t k;
	uint8_t cur;
	uint8_t idx;

	/*
	 * the value path shares buf and tile with the upload: not while a program plays, nor while
	 * a cursor move waits in the tile buffer
	 */
	if (osd_st.sec < osd_st.dir[OSD_PG_AT_NSEC] || osd_st.mv != MV_NONE)
		return E_ORDER;
	i = value_rec(row);
	if (i >= OSD_PG_VALUE_ROWS || value < VREC[OSD_PG_VAL_AT_FIRST] ||
	    VREC[OSD_PG_VAL_AT_STEP] == 0u || !vrec_ok())
		return E_ARG;
	k = (uint8_t)(value - VREC[OSD_PG_VAL_AT_FIRST]);
	idx = (uint8_t)(k / VREC[OSD_PG_VAL_AT_STEP]);
	if (k % VREC[OSD_PG_VAL_AT_STEP] != 0u || idx > VREC[OSD_PG_VAL_AT_LAST])
		return E_ARG;
	if (vrec_loads() != 0u) {
		/*
		 * the loaded row: on the list page its cells stay (their tiles are the name), on
		 * its card the cells of the wanted name (osd_page_choice), all of them
		 */
		if (osd_st.edit == (uint8_t)(row | OSD_PG_ROW_COMPACT))
			cells_put(OSD_PG_VAL_MENU, osd_st.want);
		return E_OK;
	}
	cur = osd_st.vcur[i] == OSD_PG_VAL_MENU ? VREC[OSD_PG_VAL_AT_MENU] : osd_st.vcur[i];
	osd_st.vcur[i] = idx;
	if (cur == idx)
		return E_OK;
	osd_bar_to(row, idx); /* a number item: its fill end goes there, osd_page_bars() */
	cells_put(cur, idx);
	return E_OK;
}

STATIC_ASSERT(OSD_PAGE_BARS_JUMP == OSD_BARS_JUMP, "osd.h and osd_bar.h agree on the jump");

uint8_t osd_page_bars(uint8_t n)
{
	/* the port is the player's while a program or a state change list plays */
	if (osd_st.sec < osd_st.dir[OSD_PG_AT_NSEC])
		return 0u;
	/* a cursor move holds both rows' cells, round ends too: the bars go on after it */
	if (osd_st.mv != MV_NONE)
		return 1u;
	return osd_bars_step(n);
}

/* every bar (and the handle) whole, as the page state shows it, its fill end at its value */
static void bars_draw(void)
{
	(void)osd_bars_step(OSD_BARS_JUMP);
	if (osd_st.edit < EDIT_BROKEN)
		osd_bars_draw(EDIT_NONE, osd_st.built, osd_st.edit);
	else
		osd_bars_draw(osd_st.sel, osd_st.built, OSD_BARS_LIST);
}

/* digit path buffers in osd_rd.tile: the cells' SRAM words, then the cell word of every code */
#define DIG_WORDS_AT 0u
#define DIG_CODES_AT (OSD_PG_DIGIT_CELLS * OSD_PG_VAL_WORD_BYTES)
STATIC_ASSERT(DIG_CODES_AT + OSD_PG_DIGIT_CODES * OSD_WORD_BYTES <= OSD_TILE_BYTES,
	      "the digit words and codes fit the tile buffer");

/* the digit record of live row @row of the opened program into osd_rd.buf; false when none */
static bool digit_rec(uint8_t row)
{
	uint16_t at = dir16(OSD_PG_AT_DIGITS);
	uint8_t i;
	uint8_t n;

	if (at == 0u || osd_tile_read(at, osd_rd.buf, 1u) != 1u)
		return false;
	n = osd_rd.buf[0];
	for (i = 0u; i < n; i++) {
		if (osd_tile_read(at + 1u + (uint16_t)i * OSD_PG_DIGIT_REC, osd_rd.buf,
				  OSD_PG_DIGIT_REC) != OSD_PG_DIGIT_REC)
			return false;
		if (osd_rd.buf[OSD_PG_DIG_AT_ROW] == row)
			return true;
	}
	return false;
}

uint8_t osd_page_digits(uint8_t row, const uint8_t XDATA *codes)
{
	uint8_t XDATA *wd = &osd_rd.tile[DIG_WORDS_AT];
	uint8_t XDATA *cw = &osd_rd.tile[DIG_CODES_AT];
	uint8_t n;
	uint8_t k;
	uint8_t c;
	uint8_t nw;
	uint8_t nc;

	/* shares buf and tile with the upload and a cursor move, like osd_page_value */
	if (osd_st.sec < osd_st.dir[OSD_PG_AT_NSEC] || osd_st.mv != MV_NONE)
		return E_ORDER;
	if (!digit_rec(row))
		return E_ARG;
	n = osd_rd.buf[OSD_PG_DIG_AT_CELLS];
	if (n > OSD_PG_DIGIT_CELLS)
		return E_ARG;
	nc = osd_rd.buf[OSD_PG_DIG_AT_NCODES];
	if (nc > OSD_PG_DIGIT_CODES)
		return E_ARG;
	nw = (uint8_t)(n * OSD_PG_VAL_WORD_BYTES);
	nc = (uint8_t)(nc * OSD_WORD_BYTES);
	if (osd_tile_read(U16(osd_rd.buf[OSD_PG_DIG_AT_WORDS],
			      osd_rd.buf[OSD_PG_DIG_AT_WORDS + 1u]),
			  wd, nw) != nw ||
	    osd_tile_read(U16(osd_rd.buf[OSD_PG_DIG_AT_CODES],
			      osd_rd.buf[OSD_PG_DIG_AT_CODES + 1u]),
			  cw, nc) != nc)
		return E_ARG;
	for (k = 0u; k < n; k++) {
		c = codes[k];
		if (c >= osd_rd.buf[OSD_PG_DIG_AT_NCODES])
			return E_ARG;
		osd_cells_write(U16(wd[k * OSD_PG_VAL_WORD_BYTES],
				    wd[k * OSD_PG_VAL_WORD_BYTES + 1u]),
				&cw[c * OSD_WORD_BYTES], 1u);
	}
	return E_OK;
}

/*
 * the edit record of menu row @row of the opened program into osd_rd.buf; false when the program
 * has none for that row
 */
static bool edit_rec(uint8_t row)
{
	uint16_t at = dir16(OSD_PG_AT_EDITS);
	uint8_t i;
	uint8_t n;

	if (at == 0u || osd_tile_read(at, osd_rd.buf, 1u) != 1u)
		return false;
	n = osd_rd.buf[0];
	for (i = 0u; i < n; i++) {
		if (osd_tile_read(at + 1u + (uint16_t)i * OSD_PG_EDIT_REC, osd_rd.buf,
				  OSD_PG_EDIT_REC) != OSD_PG_EDIT_REC)
			return false;
		if (osd_rd.buf[OSD_PG_EDIT_AT_ROW] == row)
			return true;
	}
	return false;
}

/*
 * The cells of range or choice row @row at the value it shows, every one: the row changes its look
 * with the value-edit state or its compact card (vrec_look reads osd_st.edit). Its bar and handle
 * follow in bars_draw().
 */
static void value_swap(uint8_t row)
{
	uint8_t i = value_rec((uint8_t)(row & (uint8_t)~OSD_PG_ROW_COMPACT));

	/* no record, or no other look (the signal card's hidden row) */
	if (i >= OSD_PG_VALUE_ROWS || !vrec_ok() ||
	    (VREC[OSD_PG_VAL_AT_ALT] | VREC[OSD_PG_VAL_AT_ALT + 1u]) == 0u)
		return;
	if (osd_st.vcur[i] != OSD_PG_VAL_MENU)
		i = osd_st.vcur[i];
	else if (vrec_loads() != 0u && osd_st.edit == row && (row & OSD_PG_ROW_COMPACT) != 0u)
		i = osd_st.want; /* the loaded row's card: every name is there */
	else
		i = VREC[OSD_PG_VAL_AT_MENU];
	cells_put(OSD_PG_VAL_MENU, i);
}

/*
 * after a list that wrote the list page's map at the menu values: every range item that shows
 * another value takes its cells of that value again, one row per call (L6) from row osd_st.back on.
 * Returns false after the last one. The value records of hidden rows (OSD_PG_ROW_OFF /
 * OSD_PG_ROW_ON) take the same loop.
 */
static bool values_back(void)
{
	uint16_t at = dir16(OSD_PG_AT_VALUES);
	uint8_t i;

	while (at != 0u && osd_st.back < OSD_PG_VALUE_ROWS) {
		i = osd_st.back;
		osd_st.back++;
		if (osd_st.vcur[i] == OSD_PG_VAL_MENU ||
		    osd_tile_read(at + 1u + (uint16_t)i * OSD_PG_VALUE_REC, VREC,
				  OSD_PG_VALUE_REC) != OSD_PG_VALUE_REC ||
		    !vrec_ok())
			continue;
		vrec_look();
		cells_put(OSD_PG_VAL_MENU, osd_st.vcur[i]);
		return true;
	}
	osd_st.back = 0u;
	return false;
}

uint8_t osd_page_edit_ask(uint8_t row, bool on)
{
	/*
	 * the edit path shares buf and the directory with the upload: not while a program plays,
	 * nor while a cursor move waits in the tile buffer
	 */
	if (osd_st.sec < osd_st.dir[OSD_PG_AT_NSEC] || osd_st.edit == EDIT_BROKEN ||
	    osd_st.mv != MV_NONE)
		return E_ORDER;
	if (!edit_rec(row))
		return E_ARG;
	if (on ? osd_st.edit == row : osd_st.edit != row)
		return E_OK;
	if (on && osd_st.edit != EDIT_NONE)
		return E_ORDER;
	/*
	 * the value-edit lists change the page as built: its row must show selected as built (a
	 * compact card writes its whole image, any selection)
	 */
	if (on && (row & OSD_PG_ROW_COMPACT) == 0u && osd_st.sel != osd_st.built)
		return E_ORDER;
	return E_OK;
}

uint8_t osd_page_edit(uint8_t row, bool on)
{
	uint8_t at = on ? OSD_PG_EDIT_AT_ON : OSD_PG_EDIT_AT_OFF;
	uint8_t pat = on ? OSD_PG_EDIT_AT_PON : OSD_PG_EDIT_AT_POFF;
	uint16_t list;
	uint16_t place;
	uint8_t walk;
	uint8_t err = osd_page_edit_ask(row, on);

	/* the record stays in buf (edit_rec) when the request is taken */
	if (err != E_OK || (on ? osd_st.edit == row : osd_st.edit != row))
		return err;
	if (!on && (row & OSD_PG_ROW_COMPACT) == 0u) {
		/*
		 * the row's cells, its bar and the handle go back in the look the row shows after
		 * the state (vrec_look and bars_draw read edit). A compact card's `off` list writes
		 * the whole list page; values_back() and bars_draw() follow it.
		 */
		osd_st.edit = EDIT_NONE;
		value_swap(row);
		bars_draw();
		osd_st.edit = row;
		(void)edit_rec(row);
	}
	/* the section list of the state change replaces the program's sections (list_load) */
	list = U16(osd_rd.buf[at], osd_rd.buf[at + 1u]);
	place = U16(osd_rd.buf[pat], osd_rd.buf[pat + 1u]);
	walk = on ? osd_rd.buf[OSD_PG_EDIT_AT_WALK] : 0u;
	if (!list_load(list))
		return E_ARG;
	osd_st.walk = walk; /* in force with the next osd_orientation(), after the list */
	/*
	 * a card of two heights (the hidden row's record): the place record of the state entered
	 * replaces the program's, so osd_page_move() puts the card by its own height
	 * [gen_osd_page.py card_short]
	 */
	if (place != 0u) {
		osd_st.dir[OSD_PG_AT_PLACES] = (uint8_t)(place >> 8);
		osd_st.dir[OSD_PG_AT_PLACES + 1u] = (uint8_t)place;
	}
	/* the lists draw the selection as built (a compact `off` list: the whole list image) */
	osd_st.sel = osd_st.built;
	osd_st.edit = on ? row : EDIT_NONE;
	osd_st.due = on ? 0u : 1u; /* the list state comes back: its name again (load_start) */
	osd_st.swap = (on || (row & OSD_PG_ROW_COMPACT) != 0u) ? row : EDIT_NONE;
	list_start();
	return E_OK;
}

/*
 * the select record of menu row @row into osd_rd.buf; false when the opened program has none
 * (no select table, or the row cannot be selected)
 */
static bool select_rec(uint8_t row)
{
	uint16_t at = dir16(OSD_PG_AT_SELECT);
	uint8_t i;
	uint8_t n;

	if (at == 0u || osd_tile_read(at, osd_rd.buf, OSD_PG_SELECT_HEAD) != OSD_PG_SELECT_HEAD)
		return false;
	n = osd_rd.buf[OSD_PG_SELECT_AT_COUNT];
	for (i = 0u; i < n; i++) {
		if (osd_tile_read(at + OSD_PG_SELECT_HEAD + (uint16_t)i * OSD_PG_SELECT_REC,
				  osd_rd.buf, OSD_PG_SELECT_REC) != OSD_PG_SELECT_REC)
			return false;
		if (osd_rd.buf[OSD_PG_SEL_AT_ROW] == row)
			return true;
	}
	return false;
}

/* the loaded list (list_load) played to its end in this call */
static void list_finish(void)
{
	list_start();
	while (!osd_page_step())
		;
}

/*
 * the row block at tile buffer offset @at for row @row: its value record's cells at the value it
 * shows, in the look after the move (vrec_look reads osd_st.sel), and where its SRAM words are;
 * a count of 0 for a row without a value record. Every cell: the look changes the colours of all
 */
static void move_row(uint8_t at, uint8_t row)
{
	uint8_t XDATA *r = &osd_rd.tile[at];
	uint8_t i = value_rec(row);

	r[MV_ROW_AT_N] = 0u;
	if (i >= OSD_PG_VALUE_ROWS || !vrec_ok())
		return;
	r[MV_ROW_AT_N] = VREC[OSD_PG_VAL_AT_CELLS];
	r[MV_ROW_AT_WORDS] = VREC[OSD_PG_VAL_AT_WORDS];
	r[MV_ROW_AT_WORDS + 1u] = VREC[OSD_PG_VAL_AT_WORDS + 1u];
	osd_value_cells(&r[MV_ROW_AT_CELLS], VREC, osd_bar_caps(row),
			osd_st.vcur[i] == OSD_PG_VAL_MENU ? VREC[OSD_PG_VAL_AT_MENU] :
							    osd_st.vcur[i]);
}

uint8_t osd_page_select_prep(uint8_t row)
{
	uint8_t old = osd_st.sel;

	/* shares buf, tile and the directory with the upload; the list state only */
	if (osd_st.sec < osd_st.dir[OSD_PG_AT_NSEC] || osd_st.edit != EDIT_NONE ||
	    osd_st.mv != MV_NONE)
		return E_ORDER;
	if (row == old)
		return E_OK;
	if (!select_rec(row))
		return E_ARG;
	osd_st.mon = U16(osd_rd.buf[OSD_PG_SEL_AT_ON], osd_rd.buf[OSD_PG_SEL_AT_ON + 1u]);
	if (!select_rec(old))
		return E_ARG;
	osd_st.moff = U16(osd_rd.buf[OSD_PG_SEL_AT_OFF], osd_rd.buf[OSD_PG_SEL_AT_OFF + 1u]);
	osd_st.sel = row;
	move_row(0u, old);
	move_row(MV_ROW_BYTES, row);
	osd_bars_select_prep(row, osd_st.built);
	osd_st.mv = MV_ROWS;
	return E_OK;
}

uint8_t osd_page_select_lists(void)
{
	if (osd_st.mv != MV_ROWS)
		return E_ORDER;
	/*
	 * the old row's `off` before the new row's `on`: both write the pill window, the last
	 * write wins (tools/gen_osd_page.py select_rows; host test test_select_table). sec_begin
	 * and sink_put read them into the tile buffer (MV_ROWS), no port write [the
	 * generator refuses tiles in a select list]
	 */
	osd_st.mn = 0u;
	if (list_load(osd_st.moff)) {
		list_finish();
		if (osd_st.err == E_OK && list_load(osd_st.mon)) {
			list_finish();
			if (osd_st.err == E_OK) {
				osd_st.mv = MV_LISTS;
				return E_OK;
			}
		}
	}
	/* a list that does not read or does not fit: nothing written, no state change after it */
	osd_st.dir[OSD_PG_AT_NSEC] = 0u;
	osd_st.edit = EDIT_BROKEN;
	osd_st.mv = MV_NONE;
	return E_ARG;
}

/* the cells of the row block at tile buffer offset @at to their SRAM words (as cells_put) */
static void put_row(uint8_t at)
{
	const uint8_t XDATA *r = &osd_rd.tile[at];
	uint8_t n = r[MV_ROW_AT_N];
	uint8_t k;

	if (n == 0u || osd_tile_read(U16(r[MV_ROW_AT_WORDS], r[MV_ROW_AT_WORDS + 1u]), osd_rd.buf,
				     (uint8_t)(n * OSD_PG_VAL_WORD_BYTES)) !=
			       (uint8_t)(n * OSD_PG_VAL_WORD_BYTES))
		return;
	for (k = 0u; k < n; k++)
		osd_cells_write(U16(osd_rd.buf[k * OSD_PG_VAL_WORD_BYTES],
				    osd_rd.buf[k * OSD_PG_VAL_WORD_BYTES + 1u]),
				&r[MV_ROW_AT_CELLS + k * OSD_WORD_BYTES], 1u);
}

void osd_page_select_put(void)
{
	const uint8_t XDATA *c = &osd_rd.tile[MV_CAP_AT];
	uint8_t i = 0u;
	uint8_t n;

	if (osd_st.mv != MV_LISTS)
		return;
	/* the lists first (the old look of both rows' words and the pill), then the value cells */
	while (i < osd_st.mn) {
		port_at(c[i + MV_CAP_AT_WOPT], U16(c[i + MV_CAP_AT_HI], c[i + MV_CAP_AT_LO]));
		n = c[i + MV_CAP_AT_N];
		i += OSD_PG_SELECT_CAP_HEAD;
		while (n != 0u) {
			reg_fwr_rt(OSD_PORT_DATA_DATA, c[i]);
			i++;
			n--;
		}
	}
	put_row(0u);
	put_row(MV_ROW_BYTES);
	osd_bars_select_put();
	if (osd_st.whole != OSD_BLEND_CARD)
		windows_blend(); /* the lists write the pill as at rest */
	osd_st.mv = MV_NONE;
}

uint8_t osd_page_select(uint8_t row)
{
	uint8_t err = osd_page_select_prep(row);

	/* E_OK with no move made ready: the row is shown already */
	if (err != E_OK || osd_st.mv == MV_NONE)
		return err;
	err = osd_page_select_lists();
	osd_page_select_put();
	return err;
}

uint8_t osd_page_selected(void)
{
	return osd_st.sel;
}

uint8_t osd_page_err(void)
{
	return osd_st.err;
}
