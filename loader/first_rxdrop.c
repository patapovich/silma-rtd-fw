// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * A source that goes away and comes back (spec/first.md "The hot plug let go"): once the picture
 * has been measured for a while, the input look lets the hot plug of the connector go for half a
 * second, some times in turn. A source stops its clock then and starts again after it. Written down
 * is how long everything takes; nothing here touches the receiver.
 */
#include "board_pins.h"
#include "loader/first_core.h"
#include "loader/first_input.h"

#define DR_T_DROP 0x4Cu /* record number after that of loader/first_rxirq.c */

/* bytes of the record 4C, high byte first */
#define DR_STATE 0u /* DR_* bits */
#define DR_COUNT 1u /* times the hot plug was let go */
#define DR_ROWS  2u /* one row of four times each, FFFF = it did not happen */

/* bytes of a row, two each */
#define DR_ROW_N   8u
#define DR_GONE    0u /* ms from the hot plug let go until the clock was missed */
#define DR_CLOCK   2u /* ms from the hot plug shown again to a settled clock */
#define DR_LOCK    4u /* the same to the lock of the PHY */
#define DR_PICTURE 6u /* the same to the first result of the measure */

/* bits of DR_STATE */
#define DR_RUNNING 0x01u
#define DR_DONE    0x02u

/* how often, how long and how far apart */
#define DR_TIMES     6u
#define DR_HELD_MS   2000u /* a picture this long before the next one */
#define DR_OFF_MS    500u  /* a source takes 100 ms for a new display */
#define DR_GIVEUP_MS 8000u

#define DR_N (DR_ROWS + DR_TIMES * DR_ROW_N)

/* phases */
#define DR_PH_WAIT 0u
#define DR_PH_OFF  1u
#define DR_PH_ON   2u

static uint8_t XDATA dr_buf[DR_N];
static uint8_t XDATA dr_phase;
static uint8_t XDATA dr_row;   /* place of the row under way in dr_buf */
static uint16_t XDATA dr_from; /* tick at which the phase began */
static uint16_t XDATA dr_at;   /* place of the record 4C's bytes in the log */

/* the time since the phase began into the row, the first time only */
static void dr_note(uint8_t what, uint16_t ms)
{
	uint8_t at = dr_row + what;

	if (dr_buf[at] != U8_MAX || dr_buf[at + 1u] != U8_MAX)
		return;
	dr_buf[at] = HI8(ms);
	dr_buf[at + 1u] = LO8(ms);
}

static void dr_phase_to(uint8_t phase, uint16_t now)
{
	uint8_t i;

	dr_phase = phase;
	dr_from = now;
	for (i = 0u; i < DR_N; i++)
		first_core_log[dr_at + i] = dr_buf[i];
}

void first_rxdrop_start(void)
{
	uint8_t i;

	for (i = 0u; i < DR_N; i++)
		dr_buf[i] = U8_MAX;
	dr_buf[DR_STATE] = 0u;
	dr_buf[DR_COUNT] = 0u;
	dr_phase = DR_PH_WAIT;
	dr_row = DR_ROWS;
	dr_from = 0u;
	dr_at = first_input_rec(DR_T_DROP, dr_buf, DR_N);
}

void first_rxdrop_pass(uint16_t now, uint8_t seen)
{
	uint16_t ms = now - dr_from;

	if (dr_buf[DR_STATE] == DR_DONE)
		return;
	if (dr_phase == DR_PH_WAIT) {
		if ((seen & FIRST_SEEN_PICTURE) == 0u) {
			dr_from = now;
		} else if (ms >= DR_HELD_MS) {
			gpio_hotplug_hide();
			dr_buf[DR_STATE] = DR_RUNNING;
			dr_buf[DR_COUNT]++;
			dr_phase_to(DR_PH_OFF, now);
		}
		return;
	}
	if (dr_phase == DR_PH_OFF) {
		if ((seen & FIRST_SEEN_CLOCK) == 0u)
			dr_note(DR_GONE, ms);
		if (ms >= DR_OFF_MS) {
			gpio_hotplug_show();
			dr_phase_to(DR_PH_ON, now);
		}
		return;
	}
	if ((seen & FIRST_SEEN_CLOCK) != 0u)
		dr_note(DR_CLOCK, ms);
	if ((seen & FIRST_SEEN_LOCK) != 0u)
		dr_note(DR_LOCK, ms);
	if ((seen & FIRST_SEEN_PICTURE) != 0u)
		dr_note(DR_PICTURE, ms);
	else if (ms < DR_GIVEUP_MS)
		return;
	dr_row += DR_ROW_N;
	if (dr_row >= DR_N)
		dr_buf[DR_STATE] = DR_DONE;
	dr_phase_to(DR_PH_WAIT, now);
}
