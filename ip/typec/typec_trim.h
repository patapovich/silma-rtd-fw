/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The chip's own trims of the USB-C port, internal to ip/typec (DP build only; same code bank).
 */
#ifndef SILMA_IP_TYPEC_TRIM_H
#define SILMA_IP_TYPEC_TRIM_H

/**
 * typec_trim() - the port's trims from the chip's efuse over the set-up's fixed values
 *
 * spec/seq/typec_trim.tsv: after the step table of the set-up, before the attach state machine is
 * armed. A chip without trims, or a read that does not finish, keeps the fixed values. Busy for
 * the efuse reads: two, at most about 1 ms each. Context: main.
 */
void typec_trim(void);

#endif /* SILMA_IP_TYPEC_TRIM_H */
