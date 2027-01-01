/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The chip's own trims of the USB-C port, internal to ip/typec (DP build only; main area).
 */
#ifndef SILMA_IP_TYPEC_TRIM_H
#define SILMA_IP_TYPEC_TRIM_H

#include "port/compiler.h"
#include "lib/records.h" /* uint8_t */

/*
 * The VBUS converter's nominal scale: code x slope / 1000 = the voltage in
 * units of 12 mV, slope 1953
 */
#define VBUS_UNIT_MV   12u
#define VBUS_SCALE     1000u
#define VBUS_SLOPE_NOM 1953ul
/* a voltage as a code of the nominal scale */
#define VBUS_NOM_CODE(mv) ((uint8_t)((mv) / VBUS_UNIT_MV * VBUS_SCALE / VBUS_SLOPE_NOM))

/*
 * 3.8 V as a code of the VBUS converter (bits 9:0, fits a byte) in the chip's own scale; set by
 * typec_trim(), read by the port driver; main context
 */
extern uint8_t XDATA typec_vbus_on;

/**
 * typec_trim() - the port's trims from the chip's efuse over the set-up's fixed values, and the
 * VBUS level in the chip's own converter scale (typec_vbus_on)
 *
 * seq/typec_trim.tsv: after the step table of the set-up, before the attach state machine is
 * armed. A chip without trims, or a read that does not finish, keeps the fixed values. Busy for
 * the efuse reads: two, at most about 1 ms each. Context: main.
 */
void typec_trim(void);

#endif /* SILMA_IP_TYPEC_TRIM_H */
