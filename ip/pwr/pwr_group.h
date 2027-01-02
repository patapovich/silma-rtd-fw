/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Display power group A (spec/edp/power_domain.md, seq/display_power.tsv). Main context
 * only.
 */
#ifndef SILMA_IP_PWR_GROUP_H
#define SILMA_IP_PWR_GROUP_H

#include "port/compiler.h"
#include "chip_cfg.h"
#include "chip_fields.h"
#include "hal/reg.h"

/**
 * pwr_group_up() - power up the display power group A (seq/display_power.tsv steps 6-13)
 *
 * Soft reset on, weak and strong switches with their flags (<= 250 us each), pin 38, isolation off.
 * Context: main context.
 * Return: 0, or E_GA_FLAG when a flag did not come (then nothing of group A has been accessed).
 */
uint8_t pwr_group_up(void);

/**
 * pwr_group_ready_probe() - one ready probe of group A (seq/display_power.tsv steps 16-17:
 * P39_00 = 0x01, read back)
 *
 * The only group-A access before the proof.
 * Context: main context, after pwr_group_up().
 * Return: 1 when ready, else 0.
 */
uint8_t pwr_group_ready_probe(void);

/**
 * pwr_group_release() - release the group soft reset and power the eDP pads
 * (seq/display_power.tsv steps 22, 24-26)
 *
 * Context: main context, only after a passed ready check.
 */
void pwr_group_release(void);

/**
 * pwr_group_power_snapshot() - read the group-A power byte (P00.09) for the status block
 *
 * Context: main context.
 * Return: the register byte as read.
 */
inline uint8_t pwr_group_power_snapshot(void)
{
	return reg_rd(PWR_GA_CTRL_REG);
}

/**
 * pwr_group_iso_snapshot() - read the analog isolation byte (P00.F0) for the status block
 *
 * Context: main context.
 * Return: the register byte as read.
 */
inline uint8_t pwr_group_iso_snapshot(void)
{
	return reg_rd(PWR_ISO_CTRL0_REG);
}

#if CHIP_SLEEP_DISPLAY
/**
 * pwr_group_supply() - the supply of group A on, the group still isolated
 *
 * pwr_group_up() connects it 10 ms later. Context: main context, from chip_pwr_up_step().
 */
void pwr_group_supply(void);

/**
 * pwr_group_down() - group A isolated, then its supply off (spec/chip/rl6432/power.md "Order")
 *
 * Every register of the group is lost. Context: main context, only from chip_pwr_down(), with the
 * panel off, the display clock and the frame memory stopped; the group has no supply until
 * chip_pwr_up_step() or pwr_group_up().
 */
void pwr_group_down(void);
#endif

#endif /* SILMA_IP_PWR_GROUP_H */
