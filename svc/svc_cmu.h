/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * svc_cmu.h - constants of the eDP CMU lock poll pass, shared by the panel service and the LAB
 * CMU restart (one set of names; spec/seq/dptx_cmu.tsv step 20).
 */
#ifndef SILMA_SVC_CMU_H
#define SILMA_SVC_CMU_H

#include "port/compiler.h"

/*
 * one pass reads every CMU_READ_US for at most 1 ms (spec/seq/dptx_cmu.tsv step 20)
 */
#define CMU_US_PER_MS     1000u
#define CMU_READ_US       10u
#define CMU_FIRST_UNIT_US 100u /* the unit of the first ready read time */
#define CMU_FIRST_CAP_MS  25u  /* the first ready read time saturates there */
/* POLL_PASS: reads of one pass, reads per first-read unit, units per ms, the cap */
#define CMU_POLL_10US      (CMU_US_PER_MS / CMU_READ_US)
#define CMU_READS_PER_UNIT (CMU_FIRST_UNIT_US / CMU_READ_US)
#define CMU_UNITS_PER_MS   (CMU_US_PER_MS / CMU_FIRST_UNIT_US)
#define CMU_FIRST_CAP      (CMU_FIRST_CAP_MS * CMU_UNITS_PER_MS)
/* no ready read in the window (the record byte none of spec/edp/debug_panel.md) */
#define CMU_FIRST_NONE U8_MAX

#endif /* SILMA_SVC_CMU_H */
