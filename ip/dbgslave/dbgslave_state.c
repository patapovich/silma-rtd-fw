// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The debug slave's state for the audio debug command (svc/svc_audio_dbg.c); no other image
 * links this file.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/dbgslave/dbgslave.h"

/**
 * dbgslave_parked() - whether the debug slave is at the park address
 *
 * Context: main context, DEBUG builds.
 * Return: true between dbgslave_park() and dbgslave_connect()
 */
bool dbgslave_parked(void)
{
	return reg_rd(DDC_DBG_ADDR_REG) == DDC_DBG_ADDR_IIC_ADDR_PARK;
}
