/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
#ifndef SILMA_IP_FLASH_CMD_H
#define SILMA_IP_FLASH_CMD_H

/*
 * The instruction bytes and poll bounds of the MCU's flash controller, shared by the image's flash
 * engine (ip/flash/flash.c, code bank 6) and the bank 0 primitives (loader/ldr_flport.c, the
 * loader's and the key move tool's own links): one register order for both (spec/flash/README.md
 * "Controller facts"; FL.WINDOW, FL.PORT). Constants only: each file keeps its own functions (one
 * banked, one not).
 */

#include "chip_fields.h"
#include "hal/reg.h"

/*
 * polls of a common instruction's go bit: one short instruction (opcode + up to three
 * bytes) takes a few SPI clocks, far below one poll loop of 200; the same bound for the status
 * polls of a volatile status write (no write time)
 */
#define FL_CMD_POLLS  200u
#define FL_OPEN_POLLS 200u

/*
 * the same in every part of spec/flash/protect.tsv that an image writes: status bits
 * compared after a status write (SR1: BP, TB, SEC, SRP0; SR2: CMP .. SRP1)
 */
#define FL_SR1_CHECK 0xFCu
#define FL_SR2_CHECK 0x7Fu
#define FL_SR2_CMP   0x40u /* the protected range turned round */
#define FL_SR1_WIP   0x01u /* write in progress */
#define FL_ERASED    0xFFu /* an erased byte */

/*
 * FL.SR2: a status write = SR1 + SR2 (ISP writer wrsr_volatile), or SR1 alone for a part
 * that ignores the longer one; 24-bit address
 */
#define FL_SR_BYTES   2u
#define FL_SR_SHORT   1u
#define FL_ADDR_BYTES 3u

/* control bytes of the common instructions (spec/flash/README.md "Controller facts") */
#define FL_C_WRITE  MCU_FLASH_CMD_TYPE_WRITE                                       /* opcode only */
#define FL_C_RDSR   (MCU_FLASH_CMD_TYPE_READ | REG_VPUT(MCU_FLASH_CMD_RD_NUM, 1u)) /* one byte */
#define FL_C_WRSR_V (MCU_FLASH_CMD_TYPE_EWSR_WRITE | REG_VPUT(MCU_FLASH_CMD_WR_NUM, FL_SR_BYTES))
#define FL_C_WRSR_1 (MCU_FLASH_CMD_TYPE_EWSR_WRITE | REG_VPUT(MCU_FLASH_CMD_WR_NUM, FL_SR_SHORT))
#define FL_C_ERASE  (MCU_FLASH_CMD_TYPE_ERASE | REG_VPUT(MCU_FLASH_CMD_WR_NUM, FL_ADDR_BYTES))

#endif /* SILMA_IP_FLASH_CMD_H */
