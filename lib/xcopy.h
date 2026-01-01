/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Copy between XDATA objects without the compiler's memcpy. SDCC turns a struct assignment or
 * memcpy() into a call of its __memcpy with 3-byte generic pointers; gate_image (SYMBOLS) refuses
 * that library symbol in the image, so every XDATA struct copy goes through xdata_copy().
 */
#ifndef SILMA_LIB_XCOPY_H
#define SILMA_LIB_XCOPY_H

#include "port/compiler.h"

/**
 * xdata_copy() - copy @len bytes from one XDATA object to another (no overlap)
 * @dst: first byte of the target
 * @src: first byte of the source
 * @len: number of bytes, at most 255
 *
 * Context: any; no wait.
 */
void xdata_copy(uint8_t XDATA *dst, const uint8_t XDATA *src, uint8_t len);

/*
 * XDATA_COPY(dst, src): struct copy dst = src through xdata_copy(); the pointer compare makes a
 * compile error (host -Werror) when the two objects have different types, so no field is missed.
 */
#define XDATA_COPY(dst, src)       \
	((void)(&(dst) == &(src)), \
	 xdata_copy((uint8_t XDATA *)&(dst), (const uint8_t XDATA *)&(src), (uint8_t)sizeof(dst)))

#endif /* SILMA_LIB_XCOPY_H */
