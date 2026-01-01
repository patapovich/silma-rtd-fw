/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The state of the display over DDC/CI (spec/ddcci/README.md "Status codes"): images with the
 * USB-C input. svc/svc_mon.c answers the codes VCP_STATUS_*, svc/svc_ddcci.c asks it, and
 * svc/svc_dp.c keeps the facts of the link that no other block has.
 */
#ifndef SILMA_SVC_SVC_MON_H
#define SILMA_SVC_SVC_MON_H

#include <stdint.h>
#include "ip/in/in.h" /* struct in_info */
#include "port/compiler.h"

/**
 * struct svc_mon_dp - the USB-C input's facts, written by svc/svc_dp.c
 * @status: IN_ST_* of the last pass
 * @links: links trained since the boot, at most 255
 * @lost: links that broke and whose source had to be told, at most 255
 * @info: the pixel facts of the last description, or that there is none
 */
struct svc_mon_dp {
	uint8_t status;
	uint8_t links;
	uint8_t lost;
	struct in_info info;
};

extern struct svc_mon_dp XDATA svc_mon_dp;

/**
 * svc_mon_get() - Get VCP of a status code
 * @code: VCP_STATUS_VERSION .. VCP_STATUS_USB_C_SOURCE
 *
 * Context: main (the DDC/CI service).
 * Return: the value, spec/ddcci/README.md "Status codes".
 */
uint16_t svc_mon_get(uint8_t code) BANKED;

#endif /* SILMA_SVC_SVC_MON_H */
