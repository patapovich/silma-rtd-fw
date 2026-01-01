// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the analog input's EDID (spec/vga/edid.tsv, vga_edid.h, ip/ddc/ddc_vga.c): the copy
 * into the DDC RAM, served only when it reads back; and what it says is what the input takes: every
 * timing it lists is found by lib/vga_mode from its own syncs, lies under the converter's limit and
 * inside the range limits, and gets a plan from the mode policy. Runs from the repo root.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "port/compiler.h"

/* the register model: REG8(a) is an lvalue in the model (hal/reg.h takes ours) */
static uint8_t mem[0x10000];
static bool stuck; /* a cell of the DDC RAM that takes no value */
#define STUCK_AT 0xE023u

static uint8_t *model(uint16_t a)
{
	static uint8_t cell;

	if (stuck && a == STUCK_AT) {
		cell = 0u;
		return &cell;
	}
	return &mem[a];
}

#define REG8(a) (*model((uint16_t)(a)))

/* kernel/kshared.h declares SDCC bit variables the host compiler has no type for */
#define SILMA_KERNEL_KSHARED_H
#include "lib/records.h"

static unsigned int errors;

void st_set_error(uint8_t code)
{
	(void)code;
	errors++;
}

#include "ip/ddc/ddc_vga.c"

#include "lib/mode_policy.h"
#include "lib/vga_mode.h"
#include "lib/video_timing.h"
#include "panel/panel.h"
#include "tests/host/expect.h"

#define RAM   (&mem[0xE000])
#define SIZE  128u
#define NACK  0x20u
#define DBN   0x02u
#define KHZ10 10u

struct mode {
	char key[32], signs[4];
	unsigned int width, height, h_total, v_total, pixel_khz, h_sync, v_sync, h_start, v_start;
};

static unsigned int listed;

static bool find_mode(const char *key, struct mode *m)
{
	char text[512];
	FILE *f = fopen("spec/vga/modes.tsv", "r");
	bool found = false;

	while (f && !found && fgets(text, sizeof(text), f))
		found = sscanf(text, "%31s %u %u %u %u %u %u %u %u %u %3s", m->key, &m->width,
			       &m->height, &m->h_total, &m->v_total, &m->pixel_khz, &m->h_sync,
			       &m->v_sync, &m->h_start, &m->v_start, m->signs) == 11 &&
			strcmp(m->key, key) == 0;
	if (f)
		fclose(f);
	EXPECT(found, "%s is a row of the mode table", key);
	return found;
}

/* one listed timing as the input will see it */
static void takes(const struct mode *m)
{
	struct vga_meas in;
	struct vga_mode out = { 0 };
	struct policy_in p;
	struct policy_panel pan;
	struct mode_decision d;
	unsigned int hf = (10u * m->pixel_khz + m->h_total / 2u) / m->h_total;
	unsigned int vf = m->pixel_khz * 1000u / m->h_total / m->v_total;

	listed++;
	in.hf = (uint16_t)hf;
	in.lines = (uint16_t)m->v_total;
	in.h_sync = (uint16_t)((m->h_sync * 27000u + m->pixel_khz / 2u) / m->pixel_khz);
	in.v_sync = (uint8_t)m->v_sync;
	in.polarity = (m->signs[0] == '+' ? VIDEO_HSYNC_POSITIVE : 0u) |
		      (m->signs[1] == '+' ? VIDEO_VSYNC_POSITIVE : 0u);
	EXPECT(vga_mode_find(&in, &out) != VGA_FROM_NONE && out.width == m->width &&
		       out.height == m->height && out.h_total == m->h_total &&
		       out.h_start == m->h_start && out.v_start == m->v_start,
	       "%s is found: %ux%u of %u", m->key, out.width, out.height, out.h_total);
	EXPECT(m->pixel_khz <= RAM[0x63] * 10000u, "%s: %u kHz", m->key, m->pixel_khz);
	EXPECT(hf >= RAM[0x61] * KHZ10 && hf <= RAM[0x62] * KHZ10 && vf + 1u >= RAM[0x5F] &&
		       vf <= RAM[0x60],
	       "%s inside the range limits: %u, %u", m->key, hf, vf);
	memset(&p, 0, sizeof(p));
	p.pixel_khz = m->pixel_khz;
	p.h_total = (uint16_t)m->h_total;
	p.v_total = (uint16_t)m->v_total;
	p.h_active = (uint16_t)m->width;
	p.v_active = (uint16_t)m->height;
	p.pixel_rep = 1u;
	p.pic_aspect = POLICY_PIC_NONE;
	pan.width = panel.h_active;
	pan.height = panel.v_active;
	pan.dv_start = panel.v_start;
	EXPECT(mode_policy_decide(&p, POLICY_ASPECT_DEFAULT, &pan, &d) == E_OK, "%s has a plan",
	       m->key);
}

static void test_copy(void)
{
	unsigned int i;
	uint8_t sum = 0u;

	memset(mem, 0xA5, sizeof(mem));
	mem[0xFF1B] = DBN; /* as the boot leaves them */
	mem[0xFFE7] = NACK;
	stuck = true;
	ddc_vga_edid();
	EXPECT(errors == 1u && mem[0xFF1B] == DBN && mem[0xFFE7] == NACK,
	       "a copy that does not read back is not served");
	stuck = false;
	ddc_vga_edid();
	EXPECT(errors == 1u && mem[0xFF1B] == (DBN | 1u) && mem[0xFFE7] == 0u, "served");
	for (i = 0u; i < SIZE; i++)
		sum += RAM[i];
	EXPECT(sum == 0u && RAM[SIZE - 2u] == 0u && RAM[SIZE] == 0xA5u && mem[0xDFFF] == 0xA5u,
	       "128 bytes, no extension");
}

static void test_established(void)
{
	/* the bits this input may list */
	static const struct {
		uint8_t at, bit;
		const char *key;
	} est[] = { { 0x23, 5, "640x480_60" },
		    { 0x23, 1, "800x600_56" },
		    { 0x23, 0, "800x600_60" },
		    { 0x24, 3, "1024x768_60" } };
	uint8_t left[3];
	unsigned int i;
	struct mode m;

	memcpy(left, &RAM[0x23], sizeof(left));
	for (i = 0u; i < ARRAY_LEN(est); i++) {
		if ((RAM[est[i].at] & (1u << est[i].bit)) == 0u)
			continue;
		left[est[i].at - 0x23] &= (uint8_t)~(1u << est[i].bit);
		if (find_mode(est[i].key, &m))
			takes(&m);
	}
	EXPECT(left[0] == 0u && left[1] == 0u && left[2] == 0u, "no other established timing");
}

static void test_standard(void)
{
	static const uint8_t num[] = { 10, 3, 4, 9 }, den[] = { 16, 4, 5, 16 };
	unsigned int i, w, a;
	struct mode m;
	char key[32];

	for (i = 0x26; i < 0x36; i += 2u) {
		w = (RAM[i] + 31u) * 8u;
		a = RAM[i + 1u] >> 6;
		snprintf(key, sizeof(key), "%ux%u_%u", w, w * num[a] / den[a],
			 (RAM[i + 1u] & 0x3Fu) + 60u);
		if (find_mode(key, &m))
			takes(&m);
	}
}

static void test_detailed(void)
{
	unsigned int i;
	const uint8_t *d;
	struct mode m;

	for (i = 0x36; i < 0x5A; i += 18u) {
		d = &RAM[i];
		m.pixel_khz = (d[0] | d[1] << 8) * 10u;
		m.width = d[2] | (d[4] & 0xF0u) << 4;
		m.h_total = m.width + (d[3] | (d[4] & 0x0Fu) << 8);
		m.height = d[5] | (d[7] & 0xF0u) << 4;
		m.v_total = m.height + (d[6] | (d[7] & 0x0Fu) << 8);
		m.h_sync = d[9] | (d[11] & 0x30u) << 4;
		m.v_sync = (d[10] & 0x0Fu) | (d[11] & 0x03u) << 4;
		m.h_start = m.h_total - m.width - (d[8] | (d[11] & 0xC0u) << 2);
		m.v_start = m.v_total - m.height - (d[10] >> 4 | (d[11] & 0x0Cu) << 2);
		m.signs[0] = (d[17] & 0x02u) != 0u ? '+' : '-';
		m.signs[1] = (d[17] & 0x04u) != 0u ? '+' : '-';
		snprintf(m.key, sizeof(m.key), "detailed %ux%u", m.width, m.height);
		EXPECT((d[17] & 0x98u) == 0x18u, "%s: progressive, two sync pins", m.key);
		takes(&m);
	}
	EXPECT(RAM[0x36 + 2] == (panel.h_active & 0xFFu) &&
		       (RAM[0x36 + 4] >> 4) == panel.h_active >> 8,
	       "the preferred one is the panel's");
	EXPECT((RAM[0x14] & 0x80u) == 0u && (RAM[0x14] & 0x08u) != 0u, "analog, separate syncs");
}

int main(void)
{
	test_copy();
	test_established();
	test_standard();
	test_detailed();
	EXPECT(listed == 13u, "%u timings listed", listed);
	return expect_summary("test_vga_edid");
}
