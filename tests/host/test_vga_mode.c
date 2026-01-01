// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/vga_mode: every row of the table finds itself from its own syncs, also with the
 * errors a measure has; the pairs that share line rate and lines; the formulas against timings of
 * the VESA list; signs a source gets wrong; what is no timing.
 */
#include <stdio.h>
#include <string.h>

#include "lib/vga_mode.h"
#include "lib/video_timing.h"
#include "tests/host/expect.h"

#define TAB_MAX 100u

/* the columns of spec/vga/modes.tsv */
struct vga_tab {
	char key[32];
	char signs[4];
	unsigned int width, height, h_total, v_total, pixel_khz, h_sync, v_sync, h_start, v_start;
	unsigned int pol;
};

static struct vga_tab tab[TAB_MAX];
static unsigned int tab_n;

static void read_tab(const char *path)
{
	char row_text[512];
	FILE *f = fopen(path, "r");

	tab_n = 0u;
	EXPECT(f, "no %s", path);
	if (!f)
		return;
	while (fgets(row_text, sizeof(row_text), f) && tab_n < TAB_MAX) {
		struct vga_tab *t = &tab[tab_n];

		if (sscanf(row_text, "%31s %u %u %u %u %u %u %u %u %u %3s", t->key, &t->width,
			   &t->height, &t->h_total, &t->v_total, &t->pixel_khz, &t->h_sync,
			   &t->v_sync, &t->h_start, &t->v_start, t->signs) != 11)
			continue;
		t->pol = (t->signs[0] == '+' ? VIDEO_HSYNC_POSITIVE : 0u) |
			 (t->signs[1] == '+' ? VIDEO_VSYNC_POSITIVE : 0u);
		tab_n++;
	}
	fclose(f);
	EXPECT(tab_n > 15u && tab_n < TAB_MAX, "%s: %u rows", path, tab_n);
}

static struct vga_meas m;
static struct vga_mode o;

static uint8_t find(unsigned int hf, unsigned int lines, unsigned int hs, unsigned int vs,
		    unsigned int pol)
{
	m.hf = (uint16_t)hf;
	m.lines = (uint16_t)lines;
	m.h_sync = (uint16_t)hs;
	m.v_sync = (uint8_t)vs;
	m.polarity = (uint8_t)pol;
	memset(&o, 0xA5, sizeof(o));
	return vga_mode_find(&m, &o);
}

static void want(const struct vga_tab *t, const char *what)
{
	EXPECT(o.width == t->width && o.height == t->height && o.h_total == t->h_total &&
		       o.h_start == t->h_start && o.v_start == t->v_start,
	       "%s %s: %ux%u of %u at %u,%u", t->key, what, o.width, o.height, o.h_total, o.h_start,
	       o.v_start);
}

static unsigned int hf_of(const struct vga_tab *t)
{
	return (10u * t->pixel_khz + t->h_total / 2u) / t->h_total;
}

static unsigned int hs_of(const struct vga_tab *t)
{
	return (t->h_sync * 27000u + t->pixel_khz / 2u) / t->pixel_khz;
}

/* 640x400 and 720x400 at 85 Hz differ by one line and nothing else: they need the exact count */
static bool twin(const struct vga_tab *t)
{
	return t->height == 400u && t->v_total < 449u;
}

static void test_rows(void)
{
	unsigned int i;
	int dh, dl, ds;

	read_tab("spec/vga/modes.tsv");
	for (i = 0u; i < tab_n; i++) {
		const struct vga_tab *t = &tab[i];

		(void)find(hf_of(t), t->v_total, hs_of(t), t->v_sync, t->pol);
		EXPECT(o.from == VGA_FROM_TABLE, "%s: from %u", t->key, o.from);
		want(t, "exact");
		for (dh = -3; dh <= 3; dh += 3)
			for (dl = twin(t) ? 0 : -1; dl <= !twin(t); dl++)
				for (ds = -2; ds <= 2; ds += 2) {
					(void)find(hf_of(t) + dh, t->v_total + dl, hs_of(t) + ds,
						   t->v_sync, t->pol);
					want(t, "with a measuring error");
				}
	}
}

/* the VESA list by the formulas alone */
static void test_formula(void)
{
	unsigned int i;

	read_tab("tests/host/vga_formula.tsv");
	for (i = 0u; i < tab_n; i++) {
		const struct vga_tab *t = &tab[i];

		(void)find(hf_of(t), t->v_total, hs_of(t), t->v_sync, t->pol);
		EXPECT(o.from == VGA_FROM_FORMULA, "%s: from %u", t->key, o.from);
		want(t, "formula");
	}
}

static void test_other(void)
{
	/* 640x480 at 60 Hz with positive syncs is that mode still */
	(void)find(315u, 525u, 103u, 2u, VIDEO_HSYNC_POSITIVE | VIDEO_VSYNC_POSITIVE);
	EXPECT(o.from == VGA_FROM_TABLE && o.width == 640u, "signs: %u", o.width);
	/* no source, a TV line rate, a count of lines nobody sends */
	EXPECT(find(315u, 0u, 103u, 2u, 0u) == VGA_FROM_NONE, "no lines");
	EXPECT(find(157u, 262u, 127u, 3u, 0u) == VGA_FROM_NONE, "a TV signal");
	EXPECT(find(480u, 100u, 40u, 3u, VIDEO_VSYNC_POSITIVE) == VGA_FROM_NONE, "100 lines");
	EXPECT(find(480u, 20u, 40u, 3u, VIDEO_VSYNC_POSITIVE) == VGA_FROM_NONE, "20 lines");
	EXPECT(find(480u, 800u, 40u, 12u, VIDEO_VSYNC_POSITIVE) != VGA_FROM_FORMULA, "aspect 12");
}

int main(void)
{
	test_rows();
	test_formula();
	test_other();
	return expect_summary("vga_mode");
}
