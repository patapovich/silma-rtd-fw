// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the USB-C port's trims from the efuse (ip/typec/typec_trim.c,
 * seq/typec_trim.tsv) on a fake efuse of 256 made-up bytes.
 * Cases: a chip with trims: every trim register gets its efuse byte with the spec's bits, the
 * bits beside the trim fields keep their values; every access of the efuse block is the spec's
 * row in file order; a chip without trims (0xA9 bits 7:5 = 0), and a read that never ends: the
 * fixed values stay; a second read that never ends: the CC trims of the first are in, the BMC
 * values stay; in every case the program enable is never written 1, the lock code and the data
 * bytes are never written, the type goes back to 0 and the clock off.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hal/reg.h"
#include "tests/host/expect.h"

static uint8_t fake_rd(uint16_t a);
static void fake_wr(uint16_t a, uint8_t v);

#undef REG8
#define REG8(a) fake_rd((uint16_t)(a))
#undef reg_wr
#define reg_wr(a, v) fake_wr((uint16_t)(a), (uint8_t)(v))
#undef reg_upd
#define reg_upd(a, m, v) \
	fake_wr((uint16_t)(a), (uint8_t)((fake_rd((uint16_t)(a)) & ~(m)) | ((uint8_t)(v) & (m))))

#include "ip/typec/typec_trim.c"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

#define A_ADDR SYS_EFUSE_ADDR_REG
#define A_TYPE SYS_EFUSE_TYPE_REG
#define A_CTRL SYS_EFUSE_CTRL_REG
#define A_WIN  SYS_EFUSE_DATA_REG
#define A_LOCK (SYS_EFUSE_ADDR_REG - 1u)
#define BASE   0xA6u

static uint8_t mem[0x10000];
static uint8_t efuse[256];
static int reads; /* read starts */
static int stuck; /* the read start that never ends (1 = the first, 0 = none) */
static int bad;   /* writes the rules forbid */
static uint16_t ctl_a[32];
static uint8_t ctl_v[32];
static int ctl_n; /* writes of the efuse block */

void hal_delay_5us(uint8_t n)
{
	(void)n;
}

static uint8_t fake_rd(uint16_t a)
{
	return mem[a];
}

static void fake_wr(uint16_t a, uint8_t v)
{
	unsigned int i;
	uint8_t old;

	if ((a >> 8) == 0x24u) {
		if (ctl_n < 32) {
			ctl_a[ctl_n] = a;
			ctl_v[ctl_n] = v;
		}
		ctl_n++;
		if (a == A_LOCK || a > A_CTRL || (a == A_CTRL && (v & 0x80u) != 0u))
			bad++;
	}
	old = mem[a];
	mem[a] = v;
	/* a read starts when its enable goes from 0 to 1 (a read that never ends keeps it) */
	if (a != A_CTRL || (v & 0x40u) == 0u || (old & 0x40u) != 0u)
		return;
	reads++;
	if (reads == stuck)
		return;
	/* the read: clock on, type 1 */
	for (i = 0u; i < 16u; i++)
		mem[A_WIN + i] = ((v & 1u) == 0u && (mem[A_TYPE] & 0x80u) != 0u) ?
					 efuse[(uint8_t)(BASE + mem[A_ADDR] + i)] :
					 0u;
	mem[a] = (uint8_t)(v & 0xBFu);
}

/* the registers as the step table typec_setup leaves them */
static void start(uint8_t presence, int stuck_read)
{
	static const uint8_t vref[4] = { 0x88u, 0x77u, 0x67u, 0x55u };
	unsigned int i;

	memset(mem, 0, sizeof(mem));
	for (i = 0u; i < 256u; i++)
		efuse[i] = (uint8_t)(i * 37u + 11u);
	efuse[0xA9] = presence;
	for (i = 0u; i < 8u; i++) {
		mem[0x6610u + i] = vref[i & 3u];
		mem[0x6618u + i] = 0x0Fu;
	}
	mem[0x6620] = 0x37u;
	mem[0x6621] = 0x57u;
	mem[0x6622] = 0x82u;
	mem[0x7F55] = 0x27u;
	mem[0x7F56] = 0x16u;
	mem[0x1046] = 0x5Au; /* made up: no fixed value, the reset value must stay */
	mem[A_CTRL] = 0x01u;
	reads = 0;
	stuck = stuck_read;
	bad = 0;
	ctl_n = 0;
}

static void ended(const char *what, int n)
{
	EXPECT(reads == n, "%s: %d reads (%d)", what, n, reads);
	EXPECT(bad == 0, "%s: no forbidden efuse write (%d)", what, bad);
	EXPECT((mem[A_TYPE] & 0x80u) == 0u && (mem[A_CTRL] & 0x01u) != 0u,
	       "%s: type 0, clock off at the end", what);
}

static int cc_fixed(void)
{
	return mem[0x6610] == 0x88u && mem[0x6617] == 0x55u && mem[0x6618] == 0x0Fu &&
	       mem[0x661F] == 0x0Fu && mem[0x7F55] == 0x27u;
}

static int bmc_fixed(void)
{
	return mem[0x6620] == 0x37u && mem[0x6621] == 0x57u && mem[0x6622] == 0x82u &&
	       mem[0x7F56] == 0x16u && mem[0x1046] == 0x5Au;
}

/* the efuse block's write rows of the spec against the log */
static void spec_rows(void)
{
	char ln[2048];
	FILE *fp = fopen("spec/chip/rl6492/seq/typec_trim.tsv", "r");
	int k = 0, miss = 0;
	uint8_t last[4] = { 0u, 0u, 0u, 0x01u };

	EXPECT(fp, "spec/chip/rl6492/seq/typec_trim.tsv readable (run from the tree root)");
	if (!fp)
		return;
	while (fgets(ln, sizeof(ln), fp)) {
		const char *step = strtok(ln, "\t"), *op = strtok(NULL, "\t");
		const char *tgt = strtok(NULL, "\t"), *mask = strtok(NULL, "\t");
		const char *val = strtok(NULL, "\t");
		unsigned int a, m, v;

		if (!step || !op || !tgt || !mask || !val || strncmp(tgt, "P24:", 4) != 0)
			continue;
		if (strcmp(op, "W") != 0 && strcmp(op, "RMW") != 0)
			continue;
		a = (unsigned int)strtoul(tgt + 4, NULL, 16);
		m = strcmp(op, "W") == 0 ? 0xFFu : (unsigned int)strtoul(mask, NULL, 16);
		v = (last[a & 3u] & ~m & 0xFFu) | (unsigned int)strtoul(val, NULL, 16);
		last[a & 3u] = (uint8_t)(a == A_CTRL ? (v & 0xBFu) : v);
		if (k >= ctl_n || ctl_a[k] != a || ctl_v[k] != v) {
			printf("  step %s: %04X=%02X, written %04X=%02X\n", step, a, v,
			       k < ctl_n ? ctl_a[k] : 0u, k < ctl_n ? ctl_v[k] : 0u);
			miss++;
		}
		k++;
	}
	fclose(fp);
	EXPECT(miss == 0 && k == ctl_n && k == 8, "the efuse writes are the spec's rows (%d, %d)",
	       k, ctl_n);
}

static void test_trimmed(void)
{
	/* register, efuse address, bits */
	static const struct {
		uint16_t reg;
		uint8_t ef, bits, keep;
	} t[] = {
		{ 0x661A, 0xA6, 0x1F, 0x00 }, { 0x661E, 0xA7, 0x1F, 0x00 },
		{ 0x661B, 0xA8, 0x1F, 0x00 }, { 0x661F, 0xA9, 0x1F, 0x00 },
		{ 0x6619, 0xAA, 0x1F, 0x00 }, { 0x661D, 0xAB, 0x1F, 0x00 },
		{ 0x6618, 0xAC, 0x1F, 0x00 }, { 0x661C, 0xAD, 0x1F, 0x00 },
		{ 0x6610, 0xAE, 0xFF, 0x00 }, { 0x6611, 0xAF, 0xFF, 0x00 },
		{ 0x6612, 0xB0, 0xFF, 0x00 }, { 0x6613, 0xB1, 0xFF, 0x00 },
		{ 0x6614, 0xB2, 0xFF, 0x00 }, { 0x6615, 0xB3, 0xFF, 0x00 },
		{ 0x6616, 0xB4, 0xFF, 0x00 }, { 0x6617, 0xB5, 0xFF, 0x00 },
		{ 0x6620, 0xB6, 0xFF, 0x00 }, { 0x6621, 0xB7, 0xFF, 0x00 },
		{ 0x6622, 0xB9, 0x07, 0x80 }, { 0x7F56, 0xBD, 0x3F, 0x00 },
		{ 0x1046, 0xBF, 0xFF, 0x00 }, { 0x0000, 0x00, 0x00, 0x00 }, /* end */
	};
	unsigned int i, want;

	start(0xB3u, 0);
	typec_trim();
	for (i = 0u; t[i].reg != 0u; i++) {
		want = (efuse[t[i].ef] & t[i].bits) | t[i].keep;
		EXPECT(mem[t[i].reg] == want, "trims: %04X = %02X (%02X)", t[i].reg, want,
		       mem[t[i].reg]);
	}
	for (i = 0u; i < 8u; i++) { /* every reference code, efuse 0xA8 bits 7:5 to 7F55 bits 3:1 */
		start(0xB3u, 0);
		efuse[0xA8] = (uint8_t)((i << 5) | 0x15u);
		typec_trim();
		EXPECT(mem[0x7F55] == (0x21u | (i << 1)), "trims: ADC reference %u: 7F55 = %02X", i,
		       mem[0x7F55]);
		EXPECT(mem[0x661B] == 0x15u, "trims: 661B has only its five bits (%02X)",
		       mem[0x661B]);
	}
	ended("trims", 2);
	spec_rows();
}

/* the VBUS level: the factory firmware's own results for made-up bytes (emulator runs)
 */
static void test_vbus_level(void)
{
	static const struct {
		uint16_t slope;
		uint8_t offset, on;
	} t[] = {
		{ 1953u, 0x00u, 161u }, /* the nominal scale */
		{ 2100u, 0x14u, 140u },
		{ 1800u, 0x94u, 186u },
		{ 1953u, 0x85u, 164u },
		/* not believed: no slope, and levels too far from the nominal one */
		{ 0u, 0x00u, 161u },
		{ 3u, 0x77u, 161u },
		{ 1200u, 0x00u, 161u },
		{ 3000u, 0x00u, 161u },
		{ 1953u, 0xFFu, 161u },
		{ 1953u, 0x7Fu, 161u },
		{ 0xFFFFu, 0xFFu, 161u },
	};
	unsigned int i, slope, off, far = 0u;

	for (i = 0u; i < ARRAY_SIZE(t); i++) {
		start(0xB3u, 0);
		efuse[0xBA] = (uint8_t)(t[i].slope >> 8);
		efuse[0xBB] = (uint8_t)t[i].slope;
		efuse[0xBC] = t[i].offset;
		typec_trim();
		EXPECT(typec_vbus_on == t[i].on, "slope %u offset %02X: level %u (%u)", t[i].slope,
		       t[i].offset, t[i].on, typec_vbus_on);
	}
	/* every plausible chip: at most one code from the exact formula */
	for (slope = 1700u; slope <= 2200u; slope++)
		for (off = 0u; off < 256u; off += 15u) {
			int o = (off & 0x80u) != 0u ? -(int)(off & 0x7Fu) : (int)off;
			int x = (316 - o) * 1000 / (int)slope;

			start(0xB3u, 0);
			efuse[0xBA] = (uint8_t)(slope >> 8);
			efuse[0xBB] = (uint8_t)slope;
			efuse[0xBC] = (uint8_t)off;
			typec_trim();
			if (x >= 130 && x <= 192 && abs(x - (int)typec_vbus_on) > 1)
				far++;
		}
	EXPECT(far == 0u, "the 16-bit result is within one code (%u are not)", far);
	start(0x1Fu, 0);
	efuse[0xBA] = 2100u >> 8;
	efuse[0xBB] = 2100u & 0xFFu;
	typec_trim();
	EXPECT(typec_vbus_on == 161u, "no trims: the nominal level");
	start(0xB3u, 2);
	efuse[0xBA] = 2100u >> 8;
	efuse[0xBB] = 2100u & 0xFFu;
	typec_trim();
	EXPECT(typec_vbus_on == 161u, "second read never ends: the nominal level");
}

static void test_fallback(void)
{
	start(0x1Fu, 0); /* bits 7:5 = 0: the trim beside them alone does not count */
	typec_trim();
	EXPECT(cc_fixed() && bmc_fixed(), "no trims on the chip: the fixed values stay");
	ended("no trims", 1);
	start(0xB3u, 1);
	typec_trim();
	EXPECT(cc_fixed() && bmc_fixed(), "first read never ends: the fixed values stay");
	ended("first read stuck", 1);
	start(0xB3u, 2);
	typec_trim();
	EXPECT(mem[0x6610] == efuse[0xAE] && bmc_fixed(),
	       "second read never ends: CC trims in, the BMC values stay");
	ended("second read stuck", 2);
	start(0x20u, 0); /* the lowest presence bit alone is enough */
	typec_trim();
	EXPECT(mem[0x6610] == efuse[0xAE] && mem[0x6620] == efuse[0xB6], "presence bit 5 counts");
}

int main(void)
{
	test_trimmed();
	test_fallback();
	test_vbus_level();
	return expect_summary("test_typec_trim");
}
