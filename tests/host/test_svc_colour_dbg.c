// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the DEBUG colour proof command svc/svc_colour_dbg.c, its frame-synced writes
 * (BL-255): the matrix and input gamma enables are written only right
 * after a display enable stop (or at once when no stop comes for SYNC_SEEK_MAX_MS), the tables
 * load at once, an input gamma that is on is turned off and loaded in one blank and turned on in
 * the next, and any other operation first writes what is left. The colour verbs and the scaler
 * are fakes that log the calls.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "port/compiler.h"
#include "tests/host/expect.h"

#include "svc/svc_colour_dbg.c"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

struct svc_in_timing svc_in;

static char log_buf[512]; /* the calls, one word each, in order */
static uint16_t now;      /* ms */
static bool edge;         /* the next den stop wait sees an edge */
static unsigned int waits, posts, leaves;
static size_t left_at; /* length of the log at the last scaler_blank_leave() */
static bool ig_on, mx_on;
static bool port_dead; /* the matrix port reset never ends (colour_matrix_load refuses) */
static bool8_t gamma_on, fills_ok = 1u; /* the output gamma fakes: not constant (cppcheck) */

static void put(const char *w)
{
	if (strlen(log_buf) + strlen(w) + 2u < sizeof(log_buf)) {
		strcat(log_buf, w);
		strcat(log_buf, " ");
	}
}

static void clear(void)
{
	log_buf[0] = '\0';
	posts = 0u;
	waits = 0u;
	leaves = 0u;
}

uint16_t k_now16(void)
{
	return now;
}

void k_post(uint8_t svc, uint8_t ev)
{
	EXPECT((svc == SVC_DBG && ev == EV_COLOUR_SYNC) || (svc == SVC_SET && ev == EV_SET_PICTURE),
	       "post %u %u", svc, ev);
	posts++;
}

bool scaler_blank_enter(uint8_t ms)
{
	EXPECT(ms < 5u, "edge wait %u ms under the handler limit", ms);
	waits++;
	if (edge) {
		put("EDGE");
		return true;
	}
	now = (uint16_t)(now + ms);
	return false;
}

void scaler_blank_show(void)
{
	EXPECT(waits != 0u, "%s", "the display stop without the input stop before it");
}

void scaler_blank_leave(void)
{
	leaves++;
	left_at = strlen(log_buf);
}

void scaler_background(bool on)
{
	put(on ? "bg1" : "bg0");
}

/* the colour verbs */
void colour_gamma_off(void)
{
	put("goff");
}

void colour_gamma_on(void)
{
	put("gon");
}

bool8_t colour_gamma_is_on(void)
{
	return gamma_on;
}

bool8_t colour_gamma_fill(uint8_t channel, uint8_t table)
{
	(void)channel;
	(void)table;
	put("gfill");
	return fills_ok;
}

bool8_t colour_gamma_curve(uint8_t channel, uint8_t curve)
{
	char w[16];

	EXPECT(channel == COLOUR_ALL, "curve on channel %u", channel);
	if (curve >= COLOUR_CURVES)
		return 0u;
	/* the real verb turns the stage off and leaves it off */
	snprintf(w, sizeof(w), "goff curve%u", curve);
	put(w);
	return 1u;
}

bool8_t colour_gamma_lin(uint8_t curve)
{
	char w[16];

	if (curve >= COLOUR_CURVES)
		return 0u;
	snprintf(w, sizeof(w), "goff glin%u", curve);
	put(w);
	return 1u;
}

void colour_gamma_open_probe(uint8_t form, uint16_t start)
{
	(void)form;
	(void)start;
}

void colour_gamma_node(uint16_t v)
{
	(void)v;
}

void colour_gamma_close(void)
{
}

uint16_t colour_table_node(uint8_t table, uint16_t k)
{
	(void)table;
	return k;
}

/* one code on all three channels, in hex */
static void put_code(const char *what, uint16_t r, uint16_t g, uint16_t b)
{
	char w[16];

	EXPECT(r == g && g == b, "%s %x %x %x: one code", what, r, g, b);
	snprintf(w, sizeof(w), "%s%x", what, r);
	put(w);
}

void colour_set_gain(uint16_t r, uint16_t g, uint16_t b)
{
	put_code("gain", r, g, b);
}

void colour_set_offset(uint16_t r, uint16_t g, uint16_t b)
{
	put_code("ofs", r, g, b);
}

void colour_stages(bool8_t gain, bool8_t offset)
{
	put(gain ? (offset ? "st:go" : "st:g") : (offset ? "st:o" : "st:-"));
}

void colour_cb_index(uint8_t idx)
{
	char w[8];

	snprintf(w, sizeof(w), "ix%x", idx);
	put(w);
}

void colour_cb_byte(uint8_t v)
{
	char w[8];

	snprintf(w, sizeof(w), "by%x", v);
	put(w);
}

uint8_t colour_ig_ctrl(void)
{
	return 0x5Au;
}

void colour_ig_off(void)
{
	put("igoff");
	ig_on = false;
}

bool8_t colour_ig_is_on(void)
{
	return ig_on;
}

void colour_ig_on(void)
{
	put("igon");
	ig_on = true;
}

bool8_t colour_ig_fill(uint8_t table)
{
	char w[16];

	if (table >= COLOUR_IG_TABLES)
		return 0u;
	ig_on = false;
	snprintf(w, sizeof(w), "igfill%u", table);
	put(w);
	return 1u;
}

void colour_ig_fill_dial(uint8_t node1)
{
	char w[16];

	ig_on = false;
	snprintf(w, sizeof(w), "igdial%u", node1);
	put(w);
}

bool8_t colour_ig_lin(uint8_t curve)
{
	char w[16];

	if (curve >= COLOUR_CURVES)
		return 0u;
	ig_on = false;
	snprintf(w, sizeof(w), "iglin%u", curve);
	put(w);
	return 1u;
}

void colour_pcm_mode(bool8_t on)
{
	/* a change of the mode while the input gamma is on would show at once */
	EXPECT(!ig_on, "PCM mode %u with the input gamma on", on);
	put(on ? "pcm1" : "pcm0");
}

bool8_t colour_latch_fill(uint8_t table)
{
	(void)table;
	return fills_ok;
}

void colour_matrix_off(void)
{
	put("mxoff");
	mx_on = false;
}

bool8_t colour_matrix_load(uint8_t table)
{
	char w[16];

	if (table >= COLOUR_MATRIXES || port_dead)
		return 0u;
	snprintf(w, sizeof(w), "load%u", table);
	put(w);
	return 1u;
}

void colour_matrix_commit(uint8_t table)
{
	char w[16];

	snprintf(w, sizeof(w), "commit%u", table);
	put(w);
}

void colour_matrix_on(void)
{
	put("mxon");
	mx_on = true;
}

bool8_t colour_matrix_is_on(void)
{
	return mx_on;
}

void colour_pg_off(void)
{
}

bool8_t colour_pg_fill(uint8_t pat)
{
	(void)pat;
	return fills_ok;
}

void colour_pg_level(uint8_t ch, uint16_t v)
{
	(void)ch;
	(void)v;
	put("lvl");
}

void colour_shp_set(uint8_t v)
{
	(void)v;
}

void colour_shp_gain(uint8_t v)
{
	(void)v;
}

static uint8_t store[SV_COUNT]; /* the settings store */
static bool store_busy;         /* the log is not read yet */

uint8_t svc_set_get(uint8_t id)
{
	return id < SV_COUNT ? store[id] : 0u;
}

uint8_t svc_set_put(uint8_t id, uint8_t v, uint8_t src)
{
	char w[16];

	if (id >= SV_COUNT || (id == SV_COLOUR && v > 5u) || (id == SV_GAMMA && v > 4u) ||
	    (id == SV_HDR && v > 1u) || (id >= SV_SATURATION && v > 100u))
		return E_ARG;
	if (store_busy)
		return E_BUSY;
	store[id] = v;
	snprintf(w, sizeof(w), "%s%u=%u", src == SV_SRC_KEY ? "key" : "ddc", id, v);
	put(w);
	return E_OK;
}

void svc_disp_setting(uint8_t id, uint8_t v)
{
	char w[16];

	snprintf(w, sizeof(w), "disp%u=%u", id, v);
	put(w);
}

#define CHECK(c)  EXPECT(c, "%s", #c)
#define LOG_IS(s) EXPECT(strcmp(log_buf, s) == 0, "log '%s', want '%s'", log_buf, s)

/* run the seek like the scheduler: one call per posted event, an edge after @misses waits */
static void run_seek(unsigned int misses)
{
	unsigned int n = 0u, calls = 0u, before;

	while (posts > 0u && calls < 1000u) {
		posts--;
		edge = n >= misses;
		before = leaves;
		svc_colour_sync();
		if (edge && waits != 0u)
			EXPECT(leaves == before || left_at == strlen(log_buf), "%s",
			       "a write after the blank was left");
		n++;
		calls++;
	}
	edge = false;
}

static void test_matrix_on_off(void)
{
	now = 100u;
	clear();
	svc_colour_dbg(DBG_COLOUR_MATRIX, 4u);
	LOG_IS("load3 commit3 "); /* stage off: the table and its apply flag at once */
	CHECK(posts == 1u && colour_matrix_res == DBG_COLOUR_MATRIX_LOADED);
	run_seek(3u);
	LOG_IS("load3 commit3 EDGE mxon ");
	CHECK(waits == 4u && posts == 0u && leaves == 1u);

	/* stage on: the scale and the apply flag go with the enable, in the blank */
	clear();
	svc_colour_dbg(DBG_COLOUR_MATRIX, 3u);
	LOG_IS("load2 ");
	run_seek(1u);
	LOG_IS("load2 EDGE commit2 mxon ");

	clear();
	svc_colour_dbg(DBG_COLOUR_MATRIX, DBG_COLOUR_MATRIX_OFF);
	LOG_IS("");
	run_seek(0u);
	LOG_IS("EDGE mxoff ");

	/* a refused table: nothing written, nothing left */
	clear();
	svc_colour_dbg(DBG_COLOUR_MATRIX, (uint8_t)(COLOUR_MATRIXES + 1u));
	LOG_IS("");
	CHECK(posts == 0u && colour_matrix_res == DBG_COLOUR_MATRIX_REFUSED);
	svc_colour_sync(); /* a stray event: nothing */
	CHECK(waits == 0u);
}

static void test_ig(void)
{
	/* off now: the table at once, on in the blank */
	ig_on = false;
	clear();
	svc_colour_dbg(DBG_COLOUR_IG, 3u);
	LOG_IS("igfill2 ");
	run_seek(1u);
	LOG_IS("igfill2 EDGE igon ");
	CHECK(ig_on);

	/* on now: off and loaded in one blank, on in the next */
	clear();
	svc_colour_dbg(DBG_COLOUR_IG, 5u);
	LOG_IS("");
	run_seek(0u);
	LOG_IS("EDGE igoff igfill4 EDGE igon ");

	/* the dial while on */
	clear();
	svc_colour_dbg(DBG_COLOUR_IG, DBG_COLOUR_IG_DIAL);
	run_seek(0u);
	LOG_IS("EDGE igoff igdial16 EDGE igon ");

	/* off in the blank; a table sent before that blank replaces the off with a load */
	clear();
	svc_colour_dbg(DBG_COLOUR_IG, DBG_COLOUR_IG_OFF);
	svc_colour_dbg(DBG_COLOUR_IG, 2u);
	LOG_IS("");
	posts = 1u;
	run_seek(0u);
	LOG_IS("EDGE igoff igfill1 EDGE igon ");

	clear();
	svc_colour_dbg(DBG_COLOUR_IG, DBG_COLOUR_IG_OFF);
	run_seek(2u);
	LOG_IS("EDGE igoff ");
	CHECK(!ig_on);

	/* an unknown table: nothing done */
	clear();
	svc_colour_dbg(DBG_COLOUR_IG, (uint8_t)(COLOUR_IG_TABLES + 1u));
	LOG_IS("");
	CHECK(posts == 0u);
}

static void test_no_frames(void)
{
	/* no display enable stop: the writes at once after SYNC_SEEK_MAX_MS */
	now = 65500u; /* across the wrap of the 16-bit ms count */
	clear();
	svc_colour_dbg(DBG_COLOUR_MATRIX, 1u);
	run_seek(1000u);
	LOG_IS("load0 commit0 mxon ");
	EXPECT(waits == SYNC_SEEK_MAX_MS / SYNC_EDGE_WAIT_MS, "%u waits", waits);
	CHECK(posts == 0u);
	/* an input gamma that is on: off, load, on, each after its own seek */
	ig_on = true;
	clear();
	svc_colour_dbg(DBG_COLOUR_IG, 2u);
	run_seek(1000u);
	LOG_IS("igoff igfill1 igon ");
	CHECK(ig_on && posts == 0u);
	/* matrix on then off before the edge: off */
	clear();
	svc_colour_dbg(DBG_COLOUR_MATRIX, 2u);
	svc_colour_dbg(DBG_COLOUR_MATRIX, DBG_COLOUR_MATRIX_OFF);
	posts = 1u;
	run_seek(0u);
	LOG_IS("load1 EDGE mxoff "); /* on: no commit before the off */
}

static void test_flush(void)
{
	/* an operation that is not synced writes what is left first */
	ig_on = true;
	clear();
	svc_colour_dbg(DBG_COLOUR_MATRIX, 2u);
	svc_colour_dbg(DBG_COLOUR_IG, 1u);
	svc_colour_dbg(DBG_COLOUR_GAIN, 0x80u);
	LOG_IS("load1 commit1 mxon igoff igfill0 igon ");
	run_seek(0u);
	LOG_IS("load1 commit1 mxon igoff igfill0 igon EDGE gain800 st:g ");
	clear();
	svc_colour_sync(); /* the posted events find nothing left */
	CHECK(waits == 0u && posts == 0u);

	/* COLOUR_OFF: gain / offset, output gamma and matrix off in one blank */
	clear();
	svc_colour_dbg(DBG_COLOUR_OFF, 0u);
	LOG_IS("");
	run_seek(0u);
	LOG_IS("EDGE st:- goff mxoff ");

	/* an output gamma table the fill refuses is not turned on; a written one is */
	clear();
	fills_ok = 0u;
	svc_colour_dbg(DBG_COLOUR_IDENTITY, 0u);
	LOG_IS("gfill ");
	fills_ok = 1u;
	svc_colour_dbg(DBG_COLOUR_IDENTITY, 0u);
	LOG_IS("gfill gfill ");
	run_seek(0u);
	LOG_IS("gfill gfill EDGE gon ");

	/* the generator level after a matrix load: the enable first, at once */
	clear();
	svc_colour_dbg(DBG_COLOUR_MATRIX, 3u);
	svc_colour_dbg(DBG_COLOUR_PG_LEVEL_R, 0x40u);
	LOG_IS("load2 commit2 mxon lvl ");
	posts = 0u;
}

/* the half BT.2020 preset: the table number C5 49 COLOUR_MATRIX loads for it */
#define HALF ((unsigned int)(COLOUR_MATRIX_PRESET + COLOUR_MATRIX_PRESET_UHD_HALF))

static void test_hdr(void)
{
	char want[96];

	/* matrix off: the curve and the half matrix at once, both enables in one blank */
	mx_on = false;
	now = 200u;
	clear();
	svc_colour_dbg(DBG_COLOUR_HDR, DBG_COLOUR_CURVE_PQ);
	snprintf(want, sizeof(want), "goff curve0 load%u commit%u ", HALF, HALF);
	LOG_IS(want);
	CHECK(posts == 1u && colour_matrix_res == DBG_COLOUR_MATRIX_LOADED);
	run_seek(2u);
	snprintf(want, sizeof(want), "goff curve0 load%u commit%u EDGE gon mxon ", HALF, HALF);
	LOG_IS(want);
	CHECK(posts == 0u && mx_on);

	/* matrix on (the half one): the scale and the apply flag go with the enables */
	clear();
	svc_colour_dbg(DBG_COLOUR_HDR, DBG_COLOUR_CURVE_HLG);
	snprintf(want, sizeof(want), "goff curve1 load%u ", HALF);
	LOG_IS(want);
	run_seek(0u);
	snprintf(want, sizeof(want), "goff curve1 load%u EDGE gon commit%u mxon ", HALF, HALF);
	LOG_IS(want);

	/* no such curve: nothing done, nothing left */
	clear();
	svc_colour_dbg(DBG_COLOUR_HDR, (uint8_t)(DBG_COLOUR_CURVE_HLG + 1u));
	LOG_IS("");
	CHECK(posts == 0u);

	/* a pending output gamma enable is written first by an operation that is not synced */
	clear();
	svc_colour_dbg(DBG_COLOUR_HDR, DBG_COLOUR_CURVE_PQ);
	svc_colour_dbg(DBG_COLOUR_OFF, 0u);
	snprintf(want, sizeof(want), "goff curve0 load%u gon commit%u mxon ", HALF, HALF);
	LOG_IS(want);
	run_seek(0u);
	snprintf(want, sizeof(want), "goff curve0 load%u gon commit%u mxon EDGE st:- goff mxoff ",
		 HALF, HALF);
	LOG_IS(want);

	/* the matrix port does not answer: the curve alone, its enable in the blank */
	port_dead = true;
	clear();
	svc_colour_dbg(DBG_COLOUR_HDR, DBG_COLOUR_CURVE_HLG);
	LOG_IS("goff curve1 ");
	CHECK(posts == 1u && colour_matrix_res == DBG_COLOUR_MATRIX_REFUSED);
	run_seek(1u);
	LOG_IS("goff curve1 EDGE gon ");
	CHECK(posts == 0u && !mx_on);
	port_dead = false;
}

/* the full BT.2020 preset */
#define FULL ((unsigned int)(COLOUR_MATRIX_PRESET + COLOUR_MATRIX_PRESET_UHD))

static void test_hdr_lin(void)
{
	char want[160];

	/* every stage off: the three tables at once, the three enables in one blank */
	mx_on = false;
	ig_on = false;
	now = 300u;
	clear();
	svc_colour_dbg(DBG_COLOUR_HDR_LIN, DBG_COLOUR_CURVE_PQ);
	snprintf(want, sizeof(want), "goff glin0 iglin0 pcm1 load%u commit%u ", FULL, FULL);
	LOG_IS(want);
	CHECK(posts == 1u && !mx_on && !ig_on);
	run_seek(2u);
	snprintf(want, sizeof(want), "goff glin0 iglin0 pcm1 load%u commit%u EDGE gon mxon igon ",
		 FULL, FULL);
	LOG_IS(want);
	CHECK(posts == 0u && mx_on && ig_on);

	/* the chain on, the other curve: input gamma off in a blank, all enables in the next */
	clear();
	svc_colour_dbg(DBG_COLOUR_HDR_LIN, DBG_COLOUR_CURVE_HLG);
	snprintf(want, sizeof(want), "goff glin1 load%u ", FULL);
	LOG_IS(want);
	run_seek(0u);
	snprintf(want, sizeof(want),
		 "goff glin1 load%u EDGE igoff iglin1 pcm1 EDGE gon commit%u mxon igon ", FULL,
		 FULL);
	LOG_IS(want);
	CHECK(posts == 0u && mx_on && ig_on);

	/* no such curve: nothing done, nothing left */
	clear();
	svc_colour_dbg(DBG_COLOUR_HDR_LIN, (uint8_t)(DBG_COLOUR_CURVE_HLG + 1u));
	LOG_IS("");
	CHECK(posts == 0u);

	/* the reload left waiting: an operation that is not synced writes all of it first */
	svc_colour_dbg(DBG_COLOUR_HDR_LIN, DBG_COLOUR_CURVE_PQ);
	svc_colour_dbg(DBG_COLOUR_GAIN, 0x80u);
	snprintf(want, sizeof(want),
		 "goff glin0 load%u igoff iglin0 pcm1 gon commit%u mxon igon EDGE gain800 st:g ",
		 FULL, FULL);
	run_seek(0u);
	LOG_IS(want);

	/* C5 49 COLOUR_IG 0 before the blank: the chain without its input gamma, then off */
	clear();
	svc_colour_dbg(DBG_COLOUR_HDR_LIN, DBG_COLOUR_CURVE_PQ);
	svc_colour_dbg(DBG_COLOUR_IG, DBG_COLOUR_IG_OFF);
	posts = 1u;
	run_seek(0u);
	snprintf(want, sizeof(want), "goff glin0 load%u EDGE gon commit%u mxon igoff ", FULL, FULL);
	LOG_IS(want);
	CHECK(!ig_on);

	/* the matrix port does not answer: the two curves, their enables in one blank */
	port_dead = true;
	mx_on = false;
	clear();
	svc_colour_dbg(DBG_COLOUR_HDR_LIN, DBG_COLOUR_CURVE_HLG);
	LOG_IS("goff glin1 iglin1 pcm1 ");
	CHECK(posts == 1u && colour_matrix_res == DBG_COLOUR_MATRIX_REFUSED);
	run_seek(0u);
	LOG_IS("goff glin1 iglin1 pcm1 EDGE gon igon ");
	CHECK(posts == 0u && !mx_on);
	port_dead = false;
}

/*
 * the settings, C5 49 COLOUR_SHARP and COLOUR_CONTRAST .. COLOUR_HUE: to the store as DDC/CI sets
 * them, before the load to the display service alone; COLOUR_SAVE: as a key. No register write
 */
static void test_store_values(void)
{
	static const struct {
		uint8_t op, id, v, bad;
	} c[] = {
		{ DBG_COLOUR_SHARP, SV_SHARPNESS, 2u, 0u },
		{ DBG_COLOUR_CONTRAST, SV_CONTRAST, 70u, 0u },
		{ DBG_COLOUR_PRESET, SV_COLOUR, 5u, 6u },
		{ DBG_COLOUR_GAMMA, SV_GAMMA, 4u, 5u },
		{ DBG_COLOUR_SAT, SV_SATURATION, 75u, 101u },
		{ DBG_COLOUR_HUE, SV_HUE, 0u, 101u },
		{ DBG_COLOUR_HDR_SET, SV_HDR, 1u, 2u },
	};
	char want[32];
	uint8_t i;

	for (i = 0u; i < 2u * ARRAY_SIZE(c); i++) {
		uint8_t k = i / 2u;

		store_busy = (i & 1u) != 0u;
		clear();
		svc_colour_dbg(c[k].op, c[k].v);
		snprintf(want, sizeof(want), "%s%u=%u ", store_busy ? "disp" : "ddc", c[k].id,
			 c[k].v);
		LOG_IS(want);
		clear();
		if (c[k].bad != 0u)
			svc_colour_dbg(c[k].op, c[k].bad);
		LOG_IS("");
	}
	store_busy = false;
	clear();
	svc_colour_dbg(DBG_COLOUR_SAVE, SV_SATURATION);
	snprintf(want, sizeof(want), "key%u=75 ", SV_SATURATION);
	LOG_IS(want);
	clear();
	svc_colour_dbg(DBG_COLOUR_SAVE, SV_COUNT);
	LOG_IS("");
}

/* C5 49 COLOUR_HDR_IN: the published transfer function by hand, held until it is freed */
static void test_hdr_in(void)
{
	static const uint8_t c[][3] = {
		{ SVC_HDR_PQ, SVC_HDR_PQ, 1u },
		{ SVC_HDR_HLG, SVC_HDR_HLG, 1u },
		{ SVC_HDR_NONE, SVC_HDR_NONE, 1u },
		{ SVC_HDR_PQ, SVC_HDR_PQ, 1u },
		{ DBG_COLOUR_HDR_IN_FREE, SVC_HDR_NONE, 0u },
		{ SVC_HDR_HLG + 1u, SVC_HDR_NONE, 0u },
	};
	uint8_t i;

	for (i = 0u; i < ARRAY_SIZE(c); i++) {
		clear();
		svc_colour_dbg(DBG_COLOUR_HDR_IN, c[i][0]);
		EXPECT(svc_in.hdr == c[i][1] && svc_in.hdr_held == c[i][2] &&
			       posts == (i + 1u < ARRAY_SIZE(c) ? 1u : 0u),
		       "value %u: %u held %u, %u events", c[i][0], svc_in.hdr, svc_in.hdr_held,
		       posts);
	}
}

/* the gain / offset codes and enables, and the output gamma enable, in the blank */
static void test_gain_offset(void)
{
	clear();
	svc_colour_dbg(DBG_COLOUR_GAIN, 0x90u);
	LOG_IS("");
	CHECK(posts == 1u);
	run_seek(2u);
	LOG_IS("EDGE gain900 st:g ");
	CHECK(posts == 0u);

	clear();
	svc_colour_dbg(DBG_COLOUR_OFFSET, 0x70u);
	run_seek(0u);
	LOG_IS("EDGE ofs1c0 st:o ");

	/* gain then both without a blank between: the gain codes are not lost */
	clear();
	svc_colour_dbg(DBG_COLOUR_GAIN, 0xFFu);
	svc_colour_dbg(DBG_COLOUR_BOTH, 0x00u);
	LOG_IS("gainff0 st:g ");
	run_seek(0u);
	LOG_IS("gainff0 st:g EDGE ofs0 st:go ");

	/* a matrix table after the gain: both in one blank */
	clear();
	svc_colour_dbg(DBG_COLOUR_GAIN, 0x80u);
	svc_colour_dbg(DBG_COLOUR_MATRIX, DBG_COLOUR_MATRIX_OFF);
	run_seek(0u);
	LOG_IS("EDGE gain800 st:g mxoff ");

	/* no frames: at once after the seek */
	clear();
	svc_colour_dbg(DBG_COLOUR_GAIN, 0x80u);
	run_seek(1000u);
	LOG_IS("gain800 st:g ");

	/* the raw port bytes at once, what is left for the blank before them */
	clear();
	svc_colour_dbg(DBG_COLOUR_CB_IDX, 0x21u);
	svc_colour_dbg(DBG_COLOUR_CB_BYTE, 0x5Au);
	LOG_IS("ix21 by5a ");
	CHECK(posts == 0u);
	clear();
	svc_colour_dbg(DBG_COLOUR_OFFSET, 0x80u);
	svc_colour_dbg(DBG_COLOUR_CB_BYTE, 1u);
	LOG_IS("ofs200 st:o by1 ");
	posts = 0u;
}

int main(void)
{
	test_matrix_on_off();
	test_ig();
	test_no_frames();
	test_flush();
	test_hdr();
	test_hdr_lin();
	test_store_values();
	test_hdr_in();
	test_gain_offset();
	return expect_summary("test_svc_colour_dbg");
}
