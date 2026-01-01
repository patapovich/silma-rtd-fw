// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the receiver of a second HDMI connector (ip/hdmi_rx/port3.h): every verb of mac.c
 * and clkdet.c is called twice on the same made-up register contents, once with the first port
 * selected and once with the second one. The second call must touch the same registers in the same
 * order one page further on, leave the same bytes there, return the same and touch nothing of the
 * first port. The step tables of the MAC are played too (lib/seq.c). The PHY has another layout on
 * that port: its table is checked by tools/gen_rxrows.py and its steps in the emulator.
 */
#include <stdio.h>
#include <string.h>

#include "board_wiring.h"
#include "chip_fields.h"
#include "hal/delay.h"
#include "ip/hdmi_rx/clkdet.h"
#include "ip/hdmi_rx/mac.h"
#include "ip/hdmi_rx/port3.h"
#include "tests/host/expect.h"

#define PAGE1  0x7100u
#define PAGE2  0x7200u
#define PAGES  2u
#define CELLS  0x100u
#define NOTES  4096u
#define ROUNDS 400u
#define OTHER  0xFFFFu /* a register of neither page */

uint8_t port3_ex0;

static uint8_t mem[PAGES][CELLS];
static uint8_t other; /* any register outside the two pages */
static uint16_t note[NOTES];
static uint16_t notes;
static uint32_t dice;

uint8_t *port3_cell(uint16_t a)
{
	uint16_t page = a & 0xFF00u;

	EXPECT(notes < NOTES, "%s", "a verb that never ends");
	if (notes < NOTES)
		note[notes++] = page == PAGE1 || page == PAGE2 ? a : OTHER;
	if (page != PAGE1 && page != PAGE2)
		return &other;
	return &mem[page == PAGE2][a & 0xFFu];
}

/* behind the macros of hal/delay.h */
void hal_delay_5us(uint8_t n)
{
	(void)n;
}

static uint8_t roll(void)
{
	dice = dice * 1103515245u + 12345u;
	return (uint8_t)(dice >> 16);
}

/* the arguments of a call and what came of it */
struct call {
	uint8_t a, b;
	uint16_t w;
	uint8_t out[8];
	uint16_t r;
};

#define VERB(n, body)                      \
	static void do_##n(struct call *c) \
	{                                  \
		(void)c;                   \
		body;                      \
	}

/* one verb per line, laid out by hand */
/* clang-format off */
VERB(mac_init, hdmirx_mac_init(c->a))
VERB(mac_input_restart, hdmirx_mac_input_restart())
VERB(mac_lane_count, c->r = hdmirx_mac_lane_count(c->a & 3u, c->w % 3000u))
VERB(mac_detect_restart, hdmirx_mac_detect_restart())
VERB(mac_irq_ack, hdmirx_mac_irq_ack())
VERB(mac_signal, c->r = hdmirx_mac_signal(c->a & 1u))
VERB(mac_hdmi_flag, c->r = hdmirx_mac_hdmi_flag())
VERB(mac_sync_seen, c->r = hdmirx_mac_sync_seen())
VERB(mac_field_clear, hdmirx_mac_field_clear())
VERB(mac_field_toggled, c->r = hdmirx_mac_field_toggled())
VERB(mac_avi, c->r = hdmirx_mac_avi(c->out))
VERB(mac_avi_repeat, c->r = hdmirx_mac_avi_repeat())
VERB(mac_avi_none, hdmirx_mac_avi_none(c->out))
VERB(mac_colour_depth, c->r = hdmirx_mac_colour_depth())
VERB(mac_video_out, hdmirx_mac_video_out(c->a & 1u))
VERB(mac_porch_ycc, hdmirx_mac_porch_ycc())
VERB(mac_de_only, hdmirx_mac_de_only(c->a & 1u))
VERB(mac_sync_invert, hdmirx_mac_sync_invert(c->a & 1u, c->b & 1u))
VERB(mac_sync_signs, c->r = hdmirx_mac_sync_signs())
VERB(mac_packet_watch, c->r = hdmirx_mac_packet_watch())
VERB(mac_ced_start, hdmirx_mac_ced_start(c->w % 300u))
VERB(mac_ced_rearm, hdmirx_mac_ced_rearm())
VERB(mac_ced_stop, hdmirx_mac_ced_stop())
VERB(mac_ced_flags, c->r = hdmirx_mac_ced_flags())
VERB(mac_bed_start, hdmirx_mac_bed_start())
VERB(mac_bed_errors, c->r = hdmirx_mac_bed_errors(c->out))
VERB(mac_clock_present, c->r = hdmirx_mac_clock_present())
VERB(clkdet_init, hdmirx_clkdet_init())
VERB(clkdet_window, hdmirx_clkdet_window(c->w, (uint16_t)(c->w + c->a)))
VERB(clkdet_watch, hdmirx_clkdet_watch(c->a & 3u))
VERB(clkdet_count, c->r = hdmirx_clkdet_count())
#if SILMA_HDR_IN
VERB(mac_hdr, c->r = hdmirx_mac_hdr())
#endif

#define V(n) { #n, do_##n }
static const struct {
	const char *name;
	void (*run)(struct call *c);
} verbs[] = {
	V(mac_init), V(mac_input_restart), V(mac_lane_count), V(mac_detect_restart),
	V(mac_irq_ack), V(mac_signal), V(mac_hdmi_flag), V(mac_sync_seen), V(mac_field_clear),
	V(mac_field_toggled), V(mac_avi), V(mac_avi_repeat), V(mac_avi_none), V(mac_colour_depth),
	V(mac_video_out), V(mac_porch_ycc), V(mac_de_only), V(mac_sync_invert),
	V(mac_sync_signs), V(mac_packet_watch), V(mac_ced_start), V(mac_ced_rearm),
	V(mac_ced_stop), V(mac_ced_flags), V(mac_bed_start), V(mac_bed_errors),
	V(mac_clock_present), V(clkdet_init), V(clkdet_window), V(clkdet_watch),
	V(clkdet_count),
#if SILMA_HDR_IN
	V(mac_hdr),
#endif
};

/* clang-format on */

#define VERBS ARRAY_LEN(verbs)

/* the wiring of the two connectors may differ: the same but for the bits of the lane swaps */
static bool same_byte(uint8_t at, uint8_t one, uint8_t two)
{
	uint8_t swap = 0u;

	if (at == (HDMIRX_INPUT_CTRL_REG & 0xFFu))
		swap = HDMIRX_INPUT_CTRL_SWAP_BR_MASK | HDMIRX_INPUT_CTRL_SWAP_PN_MASK;
	return ((one ^ two) & (uint8_t)~swap) == 0u;
}

/*
 * the one step the second port leaves out: HDCP decryption off in the set-up. Its register is never
 * written there (M1B.HDCP.PORT3 of spec/chip/rl6432/never_write.tsv) and has it off after a reset
 */
static bool hdcp_off(unsigned int v, uint16_t a)
{
	return verbs[v].run == do_mac_init && a == HDCP_RX_CTRL_REG;
}

static void compare(unsigned int v)
{
	static uint16_t first[NOTES];
	uint8_t was[CELLS];
	struct call c[PAGES];
	uint8_t ex0 = roll() & 1u;
	uint16_t n, i;

	for (i = 0u; i < CELLS; i++)
		was[i] = roll();
	memcpy(mem[0], was, CELLS);
	memcpy(mem[1], was, CELLS);
	other = roll();
	memset(c, 0, sizeof(c));
	c[0].a = roll();
	c[0].b = roll();
	c[0].w = (uint16_t)(roll() << 8 | roll());
	c[1] = c[0];

	hdmirx_port_select(0u);
	notes = 0u;
	port3_ex0 = ex0;
	verbs[v].run(&c[0]);
	EXPECT(memcmp(mem[1], was, CELLS) == 0, "%s: the first port writes the second",
	       verbs[v].name);
	EXPECT(port3_ex0 == ex0, "%s: INT0 as before", verbs[v].name);
	for (n = 0u, i = 0u; i < notes; i++)
		if (!hdcp_off(v, note[i]))
			first[n++] = note[i];
	if (verbs[v].run == do_mac_init) /* off already on the second port */
		mem[0][HDCP_RX_CTRL_REG & 0xFFu] = was[HDCP_RX_CTRL_REG & 0xFFu];
	memcpy(was, mem[0], CELLS);

	hdmirx_port_select(1u);
	notes = 0u;
	verbs[v].run(&c[1]);
	EXPECT(memcmp(mem[0], was, CELLS) == 0, "%s: the second port writes the first",
	       verbs[v].name);
	EXPECT(port3_ex0 == ex0, "%s: INT0 as before on the second port", verbs[v].name);
	EXPECT(notes == n && n != 0u, "%s: %u accesses, not %u", verbs[v].name, notes, n);
	for (i = 0u; i < n && i < notes; i++)
		if (note[i] != (first[i] == OTHER ? OTHER : first[i] + PAGE2 - PAGE1))
			break;
	EXPECT(i == n, "%s: access %u is %04X, the first port's %04X", verbs[v].name, i, note[i],
	       first[i]);
	for (i = 0u; i < CELLS; i++)
		if (!same_byte((uint8_t)i, mem[0][i], mem[1][i]))
			break;
	EXPECT(i == CELLS, "%s: register %02X is %02X, the first port's %02X", verbs[v].name, i,
	       mem[1][i & 0xFFu], mem[0][i & 0xFFu]);
	EXPECT(c[0].r == c[1].r && memcmp(c[0].out, c[1].out, sizeof(c[0].out)) == 0,
	       "%s: the same result", verbs[v].name);
}

/* the lane swaps are those of the connector */
static void test_swaps(void)
{
	uint8_t p, want;

	for (p = 0u; p < PAGES; p++) {
		mem[p][HDMIRX_INPUT_CTRL_REG & 0xFFu] = 0xFFu;
		hdmirx_port_select(p);
		notes = 0u;
		hdmirx_mac_init(0u);
		want = (uint8_t)((p ? BOARD_HDMI2_SWAP_BR : BOARD_HDMI_SWAP_BR) << 1 |
				 (p ? BOARD_HDMI2_SWAP_PN : BOARD_HDMI_SWAP_PN));
		EXPECT(((mem[p][HDMIRX_INPUT_CTRL_REG & 0xFFu] & HDMIRX_INPUT_CTRL_SWAP_BR_MASK) !=
			0u) == ((want & 2u) != 0u) &&
			       ((mem[p][HDMIRX_INPUT_CTRL_REG & 0xFFu] &
				 HDMIRX_INPUT_CTRL_SWAP_PN_MASK) != 0u) == ((want & 1u) != 0u),
		       "port %u: lane swaps %u", p, want);
	}
}

int main(void)
{
	unsigned int v, i;

	for (i = 0u; i < ROUNDS; i++)
		for (v = 0u; v < VERBS; v++)
			compare(v);
	test_swaps();
	return expect_summary("test_port3");
}
