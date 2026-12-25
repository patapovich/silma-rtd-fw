// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Display power group of the RL6432. STAND-IN: the group stays off and every power-up reports a
 * switch flag that did not come, so the panel service stops at its first step, before the supply
 * of the panel. The order is known from the first images (loader/first_look.c, spec/first.md) and
 * moves here when the full firmware first runs on that chip (BL-445).
 */
#include "ip/pwr/pwr_group.h"
#include "lib/records.h"

uint8_t pwr_group_up(void)
{
	return E_GA_FLAG;
}

uint8_t pwr_group_ready_probe(void)
{
	return 0u;
}

void pwr_group_release(void)
{
}
