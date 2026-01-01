/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The stored calibration table (spec/ddcci/README.md "Calibration table", spec/settings/README.md
 * "Calibration sectors"): a host sends one output curve per channel over DDC/CI (VCP 0x73, 0x74),
 * with a colour matrix as three points more, and commits it with Save Current
 * Settings; the colour preset Calibrated shows it. In the images of lib/calib_image.h; in every
 * other image these names are constants. The code lies in code bank 7,
 * its callers svc/svc_ddcci.c in bank 6, svc/svc_disp_pic.c in bank 5.
 */
#ifndef SILMA_SVC_SVC_CALIB_H
#define SILMA_SVC_SVC_CALIB_H

#include <stdint.h>
#include "port/compiler.h"
#include "lib/calib_image.h"

/* parts of a table for svc_calib_points(): one channel after the other */
#define SVC_CALIB_PART_POINTS 8u  /* fits the request buffer */
#define SVC_CALIB_PARTS       32u /* the 256 points of a channel */

/* svc_calib_serve: no message of the table, or no data for it: the null message */
#define SVC_CALIB_NOT_MINE 0xFFu

#if SILMA_CALIB
/**
 * svc_calib_start() - a boot: the state cleared, no flash access yet
 *
 * Context: main context, the DDC/CI service's EV_START; BANKED: code bank 7.
 */
void svc_calib_start(void) BANKED;

/**
 * svc_calib_tick() - the service tick: after a boot the look for the newest valid table, in parts;
 * after a commit the check of the uploaded one, its head; the user's brightness back when an
 * upload has stopped
 *
 * Context: main context, every DDC/CI service tick once the share runs, outside a request (it uses
 * dbgslave_ci_buf); BANKED: code bank 7.
 */
void svc_calib_tick(void) BANKED;

/**
 * svc_calib_serve() - offer a well-formed request that lib/mccs does not know
 *
 * Takes the request from dbgslave_ci_buf and leaves the reply there. The first point of a table
 * erases a sector: the MCU stands still meanwhile (spec/flash/README.md FL.STALL). Context: main
 * context; BANKED: code bank 7. Return: bytes of the reply, 0 for a request without one,
 * SVC_CALIB_NOT_MINE.
 */
uint8_t svc_calib_serve(void) BANKED;

/**
 * svc_calib_commit() - Save Current Settings: check and commit the uploaded table, then save the
 * preset Calibrated as the colour preset; without an upload nothing
 *
 * Context: main context; the next ticks do the work; BANKED: code bank 7.
 */
void svc_calib_commit(void) BANKED;

/**
 * svc_calib_table() - the table in use
 *
 * A new table always comes from the other sector, so a change of the number is a change of the
 * curves. Context: main context; BANKED: code bank 7.
 * Return: 0 without one (after a boot until its CRC is checked), else 1 or 2, with a matrix 3 or 4.
 */
uint8_t svc_calib_table(void) BANKED;

/**
 * svc_calib_points() - a part of a curve of the table in use
 * @part: SVC_CALIB_PARTS parts of red, then of green, then of blue
 *
 * Context: main context, outside a request (it uses dbgslave_ci_buf); BANKED: code bank 7.
 * Return: SVC_CALIB_PART_POINTS values as the host sent them, high byte first; they stay until the
 * next request or call.
 */
const uint8_t XDATA *svc_calib_points(uint8_t part) BANKED;

/**
 * svc_calib_row() - a row of the matrix of the table in use
 * @row: 0 to 2, the row of the red channel first
 *
 * Context: as svc_calib_points(). Return: three values as the host sent them, high byte first;
 * erased flash for a table without a matrix.
 */
const uint8_t XDATA *svc_calib_row(uint8_t row) BANKED;
#else
#define svc_calib_start()  ((void)0)
#define svc_calib_tick()   ((void)0)
#define svc_calib_serve()  SVC_CALIB_NOT_MINE
#define svc_calib_commit() ((void)0)
#define svc_calib_table()  ((uint8_t)0u)
#endif

#endif /* SILMA_SVC_SVC_CALIB_H */
