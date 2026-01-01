/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/* Panel service, M2 power saving: entry of svc/svc_panel_psave.c (code bank 6). */
#ifndef SILMA_SVC_SVC_PANEL_PSAVE_H
#define SILMA_SVC_SVC_PANEL_PSAVE_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */

/**
 * pnl_psave_run() - EV_PNL_SAVE / EV_PNL_WAKE of the receiver service (spec/power/power.md P3, P5)
 * @ev: EV_PNL_SAVE or EV_PNL_WAKE (kernel/k.h)
 *
 * Context: main context only (svc_panel_run()); BANKED: code bank 6, called through the bank
 * trampoline.
 */
void pnl_psave_run(uint8_t ev) BANKED;

/**
 * pnl_psave_held() - the panel is off and held off by the power saving (panel_off has ended)
 *
 * Context: main context only (svc/svc_hdmi_pwr.c).
 */
bool pnl_psave_held(void) BANKED;

#endif
