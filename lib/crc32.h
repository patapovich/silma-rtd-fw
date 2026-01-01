/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * CRC-32 of IEEE 802.3 (reflected polynomial 0xEDB88320), the zlib one: the firmware update formats
 * (spec/update/format.tsv). A CRC starts at CRC32_INIT and ends with CRC32_FINAL(c).
 */
#ifndef SILMA_LIB_CRC32_H
#define SILMA_LIB_CRC32_H

#include "port/compiler.h"

/* Start value and final XOR of the CRC register (IEEE 802.3) */
#define CRC32_INIT     0xFFFFFFFFUL
#define CRC32_FINAL(c) ((c) ^ 0xFFFFFFFFUL)

/**
 * crc32_buf() - run bytes through the CRC register
 * @c: the register (CRC32_INIT at the start)
 * @p: the bytes
 * @n: how many
 *
 * Context: any (pure).
 * Return: the register after the bytes; CRC32_FINAL() of it is the CRC.
 */
uint32_t crc32_buf(uint32_t c, const uint8_t XDATA *p, uint16_t n);

#endif /* SILMA_LIB_CRC32_H */
