// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * eDP Tx status reads for the LAB CMU restart (C5 22, svc/svc_lab.c). LAB builds only: the release
 * build does not link this file.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/edp/edp.h"

/**
 * edptx_txa_pwr() - read the Tx analog power register
 *
 * Context: main only, LAB builds; BANKED (code bank 1, docs/banking.md), never from an ISR.
 * Return: the raw byte, exported to the LAB block as it is.
 */
uint8_t edptx_txa_pwr(void) BANKED
{
	return reg_rd(EDPTX_PAD_PWR_REG);
}

/**
 * edptx_cmu_mode() - read the CMU mode register
 *
 * Context: main only, LAB builds; BANKED (code bank 1, docs/banking.md), never from an ISR.
 * Return: the raw byte, exported to the LAB block as it is.
 */
uint8_t edptx_cmu_mode(void) BANKED
{
	return reg_rd(EDPTX_CMU_MODE_REG);
}
