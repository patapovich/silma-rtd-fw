/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The first image's block: the place of the panel's status block, which no first image has (D840,
 * cleared by crt0; spec/first.md "Status")
 */
#ifndef SILMA_FIRST_BLOCK_H
#define SILMA_FIRST_BLOCK_H

/* places in the block */
#define FI_MAGIC0  0x00u /* 'F' */
#define FI_MAGIC1  0x01u /* '1' */
#define FI_VERSION 0x02u
#define FI_CH      0x03u /* DDC channel of the debug slave: a code of DDC_DBG_CH_SEL */
#define FI_HELD    0x04u /* 1: a host talked on this channel, the slave stays there */
#define FI_BAD     0x05u /* channels without an EDID: bit = channel code */
#define FI_TURNS   0x06u /* 2: channel changes, wraps */
#define FI_INT1    0x08u /* what held INT1 without a host: I1_* of loader/first_int1.h */
#define FI_INT0    0x09u /* the same for INT0: I0_* */
#define FI_WAY     0x0Au /* what the image does about it: I1_WAY_* */
/* the core image only (loader/first_core.c), 0 in a plain first image */
#define FI_CORE_KIND   0x0Bu /* FI_CORE_KIND_V */
#define FI_CORE_DONE   0x0Cu /* 1: the tests of this start are over */
#define FI_CORE_NOW    0x0Du /* the group under way */
#define FI_CORE_DEAD   0x0Eu /* groups that an earlier start of this build died in */
#define FI_CORE_LOG    0x10u /* 2: XDATA address of the log */
#define FI_CORE_LOGN   0x12u /* 2: its bytes */
#define FI_CORE_SOAK   0x14u /* 4: code pages summed in the main loop */
#define FI_CORE_BAD    0x18u /* 2: of them with another sum than at the start */
#define FI_CORE_BAD_AT 0x1Au /* 2: bank and page of the first one */
/* 'F', '1', version 2 (1 had no byte after FI_TURNS); the core image's kind */
#define FI_MAGIC0_V    0x46u
#define FI_MAGIC1_V    0x31u
#define FI_VERSION_V   0x02u
#define FI_CORE_KIND_V 0x01u

#endif /* SILMA_FIRST_BLOCK_H */
