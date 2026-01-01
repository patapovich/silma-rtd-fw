/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Display path service: its state, for svc/svc_disp.c and the part of it that reckons the frame
 * memory's plans (svc/svc_disp_mem.c). Nobody else includes this. Main context only.
 */
#ifndef SILMA_SVC_SVC_DISP_STATE_H
#define SILMA_SVC_SVC_DISP_STATE_H

#include "ip/scaler/scaler.h"
#include "lib/disp_plan.h"
#include "lib/disp_tune.h"
#include "lib/mode_policy.h"
#include "lib/records.h"
#include "svc/svc.h"

struct disp_state {
	uint8_t state; /* DS_* */
	uint8_t err;   /* last E_* of the display path */
	bool planned;  /* plan and held timing belong together */
	bool plan_due; /* DS_PLAN: the decision ended (E_OK); its plan, then its sync delay are due
			*/
	uint8_t aspect_set; /* aspect setting + 1 (design:aspect); 0 = POLICY_ASPECT_DEFAULT */
	bool aspect_due;    /* the setting changed after the held plan: plan again before a show */
	uint8_t tries;      /* fault clears left of a glitch return (DS_TUNE) */
	bool setup_stale;   /* EV_IN_LOST or a FIFO hold since the set-up: write it again */
	bool fine_due;      /* a new DPLL code of the plan waits for its fine tune */
	int16_t fine_steps; /* N.F code steps of the fine tune */
	struct disp_tune_in fine; /* counts and geometry of the fine tune */
	/* frame-sync delay written, input clocks, 0 = none (info page); DS_PLAN: still to write */
	uint32_t sync_clocks;
	/* a new lock or mode (EV_IN_TIMING): the next show, or its refusal, posts the card */
	bool card_due;
	uint16_t frame_ms;             /* one input frame, ms, rounded up */
	uint8_t starts;                /* DS_TUNE: display frame starts still to come */
	uint16_t t_wait;               /* DS_TUNE: tick at the start of the frame wait */
	struct svc_in_timing in;       /* timing of the plan */
	struct policy_in pol_in;       /* svc_in as the policy sees it */
	struct policy_panel pol_panel; /* panel geometry of the policy */
	struct mode_decision dec;      /* decision of the plan */
	struct disp_plan plan;
	struct scale_sizes sz;  /* captured size and window size of a scaled plan */
	struct scale_pass down; /* scale-down pass of a scaled plan */
	struct scale_pass up;   /* scale-up pass of a scaled plan */
	struct disp_panel_geom geom;
	struct scaler_capture cap;
	struct scaler_timing tm;
	struct dp_link link;
};

extern struct disp_state XDATA disp;

/* 1 = the plan follows such a source: elsewhere the free run is longer than the watchdog */
#define DISP_FOLLOWS() (disp.plan.fr_dv_active < disp.plan.wd_dv_total)

#if SILMA_FRAMEMEM
/* is the plan one with a frame rate of the panel's own */
#define DISP_OWN() (disp.dec.own_rate > POLICY_OWN_BARS)

/**
 * disp_fields_plan() - the scale-up of both ways to show an interlaced picture out of the memory
 *
 * The field as planned, and the whole picture (svc/svc_fields.c changes between them). Without a
 * height that scales up in both it stays in the line buffer. Context: main, behind the scaling of
 * the plan (disp.up).
 */
void disp_fields_plan(void) BANKED;

/**
 * disp_store_columns() - so many columns may the scaler leave for the memory
 *
 * disp.up.size[SCALE_H] for disp_scale_plan(), 0: all of them. Context: main, DS_SETUP.
 */
void disp_store_columns(void) BANKED;

/**
 * disp_bars_sync() - the display V sync of a picture with bars above and below (DISP_BARS())
 *
 * disp.sync_clocks and the plan's dv_shift. Context: main.
 */
void disp_bars_sync(void) BANKED;

/**
 * disp_turn_delay() - write the sync delay of a picture turned by 180 degrees
 *
 * Context: main, before its entry into the memory.
 * Return: 1 = its display frame starts before the input's.
 */
uint8_t disp_turn_delay(void) BANKED;
#endif

#endif /* SILMA_SVC_SVC_DISP_STATE_H */
