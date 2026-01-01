/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * SILMA_IR, SILMA_CEC: 1 in an image with the infrared remote (spec/ir/README.md), with HDMI CEC
 * (spec/cec/README.md). The Makefile gives them with the modules: the conditions `infrared` and
 * `cec` of spec/build/modules.tsv, the DEBUG images of a board whose file (hw/boards/) says
 * infrared = fitted, has a pin for the cec line.
 */
#ifndef SILMA_LIB_REMOTE_IMAGE_H
#define SILMA_LIB_REMOTE_IMAGE_H

#ifndef SILMA_IR
#define SILMA_IR 0
#endif
#ifndef SILMA_CEC
#define SILMA_CEC 0
#endif

#endif /* SILMA_LIB_REMOTE_IMAGE_H */
