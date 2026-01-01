/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * STAND-IN: the analog (VGA) input of a board that does not exist. A build with PARTS=+vga takes
 * this description in place of the board's own, for the emulator alone: this line marks the build
 * as one with a stand-in, and the packer makes no file of it that a writer takes (tools/pack.py). A
 * board with a real port brings its own vga_cfg.h, from its measured pins.
 */
#ifndef BOARD_VGA_CFG_H
#define BOARD_VGA_CFG_H

/* 1 = the board has an analog input: red, green and blue in this order, H and V sync apart */
#define BOARD_VGA_PORT 1

#endif /* BOARD_VGA_CFG_H */
