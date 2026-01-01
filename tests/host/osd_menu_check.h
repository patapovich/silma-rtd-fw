/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef TEST_OSD_MENU_CHECK_H
#define TEST_OSD_MENU_CHECK_H

/*
 * The check of a page set for lib/osd_menu. A page set is a constant of the image, so the host
 * tests check it and the firmware does not: over every row of every page it took over 5 ms at the
 * start of a build on the crystal clock, more with each new page. test_svc_menu.c checks the
 * board's page set of every image kind, test_osd_menu.c checks this check.
 */
#include "lib/osd_menu.h"

/* bit of page p in a page set (a table: no shift loop) */
static const uint16_t CODE menu_page_bit[MENU_PAGES_MAX] = {
	0x0001u, 0x0002u, 0x0004u, 0x0008u, 0x0010u, 0x0020u, 0x0040u, 0x0080u,
	0x0100u, 0x0200u, 0x0400u, 0x0800u, 0x1000u, 0x2000u, 0x4000u, 0x8000u,
};

/* the pages that the n rows from d open (page rows of one page; osd_menu_row_ok() checked them) */
static uint16_t menu_links(const struct menu_row CODE *d, uint8_t n)
{
	uint16_t m = 0u;

	for (; n; n--, d++) {
		if (d->kind == MENU_ROW_PAGE)
			m |= menu_page_bit[d->page];
	}
	return m;
}

/* the pages that the pages of set `level` open */
static uint16_t menu_level_links(const struct menu_page CODE *pg, uint8_t count, uint16_t level)
{
	uint16_t next = 0u;
	uint8_t p;

	for (p = 0u; p < count; p++, pg++) {
		if (level & menu_page_bit[p])
			next |= menu_links(pg->rows, pg->count);
	}
	return next;
}

/* page links from page 0 never open more than MENU_DEPTH_MAX pages in a row (no cycle either) */
static bool menu_depth_ok(const struct menu_page CODE *pages, uint8_t count)
{
	uint16_t level = 1u; /* pages reached with d opens, one bit per page; d = 0: page 0 */
	uint8_t d;

	for (d = 0u; d < MENU_DEPTH_MAX + 1u && level; d++)
		level = menu_level_links(pages, count, level);
	if (level)
		return false;
	return true;
}

/* the n rows from d are valid data */
static bool menu_rows_ok(const struct menu_row CODE *d, uint8_t n, uint8_t count)
{
	for (; n; n--, d++) {
		if (!osd_menu_row_ok(d, count))
			return false;
	}
	return true;
}

/*
 * E_OK, or E_ARG for no pages, too many pages, a page with no row table or MENU_NO_ROW or more
 * rows, a row with a bad slot, range, step or page index, or page links that open more than
 * MENU_DEPTH_MAX pages in a row (a cycle included)
 */
static uint8_t osd_menu_check(const struct menu_page CODE *pages, uint8_t count)
{
	uint8_t p;

	if (!pages || !count || count > MENU_PAGES_MAX)
		return E_ARG;
	for (p = 0u; p < count; p++) {
		if (pages[p].count >= MENU_NO_ROW || (pages[p].count && !pages[p].rows))
			return E_ARG;
		if (!menu_rows_ok(pages[p].rows, pages[p].count, count))
			return E_ARG;
	}
	return menu_depth_ok(pages, count) ? E_OK : E_ARG;
}

#endif
