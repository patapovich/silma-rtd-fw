/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Firmware update: what the package check (lib/upd_pkg.c) shares with the installer
 * (lib/upd_inst.c), which only the loader links. Internal to lib/upd_*.c.
 */
#ifndef SILMA_LIB_UPD_INT_H
#define SILMA_LIB_UPD_INT_H

#include "lib/upd.h"

/* Sector and bank shifts of the 1 MB part (4 KB sectors, 64 KB banks) */
#define UPD_SEC_SHIFT  12u
#define UPD_BANK_SHIFT 16u

/* The live image header's flash address */
#define UPD_LIVE_HDR (UPDL_HOME_BANK * UPDL_BANK + UPD_HDR_AT)

/**
 * struct upd_recinfo - one record of a package
 * @data: flash address of its data
 * @raw: bytes it writes
 * @stored: bytes of data
 * @addr: destination bank address
 * @bank: destination bank
 * @method: UPD_METHOD_*
 */
struct upd_recinfo {
	uint32_t data;
	uint16_t raw;
	uint16_t stored;
	uint16_t addr;
	uint8_t bank;
	uint8_t method;
};

/* the image header being checked (a package's or the live slot's) */
extern uint8_t XDATA upd_hb[UPD_HDR_MAX];
/* bank row being worked on: its offset in the header, its bank's first address */
extern uint8_t XDATA upd_ro;
extern uint32_t XDATA upd_base;
/* the record upd_rec_find() read */
extern struct upd_recinfo XDATA upd_reck;

/**
 * upd_bank_base() - first flash address of a bank
 * @bank: bank number
 *
 * Context: any (pure).
 * Return: @bank * 64 KB.
 */
uint32_t upd_bank_base(uint8_t bank);

/**
 * upd_code_len() - bytes of the code area of one bank row
 * @h: an image header
 * @ro: offset of the row in @h
 *
 * Context: any (pure).
 * Return: the code area bytes.
 */
uint16_t upd_code_len(const uint8_t XDATA *h, uint8_t ro);

/**
 * upd_rec_find() - read record @k of the checked package upd_pk into upd_reck
 * @k: 0 = the common area, k = bank row k - 1
 *
 * Context: loader or updater, after upd_pkg_check() passed.
 */
void upd_rec_find(uint8_t k);

/**
 * upd_bank_ok() - do the common area and the code area of bank row upd_ro match their CRCs
 * @h: the image header holding the row
 *
 * Context: loader or updater; sets upd_base.
 * Return: nonzero when both match.
 */
bool8_t upd_bank_ok(const uint8_t XDATA *h);

#endif /* SILMA_LIB_UPD_INT_H */
