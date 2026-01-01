// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/* XDATA copy without the compiler's generic-pointer memcpy (lib/xcopy.h). */
#include "lib/xcopy.h"

void xdata_copy(uint8_t XDATA *dst, const uint8_t XDATA *src, uint8_t len)
{
	uint8_t i;

	for (i = 0u; i < len; i++)
		dst[i] = src[i];
}
