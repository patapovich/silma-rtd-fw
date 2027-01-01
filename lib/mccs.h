/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * DDC/CI messages of the monitor control commands (spec/ddcci/README.md, VESA DDC/CI 1.1 and MCCS
 * 2.2). Pure: the caller reads the request from the IIC slave and loads the reply into it; this
 * module only checks requests and builds replies in the caller's buffers.
 */
#ifndef SILMA_LIB_MCCS_H
#define SILMA_LIB_MCCS_H

#include "port/compiler.h"
#include "lib/records.h" /* bool, E_* */

/*
 * Layout L1b builds (SILMA_UPD) also call mccs_parse() and mccs_reply_null() from the image's
 * updater in code bank 7 (docs/banking.md "Bank 7"): BANKED there. Every other build keeps them
 * plain calls inside bank 6 (the same code as without the updater).
 */
#ifdef SILMA_UPD
#define MCCS_ENTRY BANKED
#else
#define MCCS_ENTRY
#endif

/* bus bytes (DDC/CI 1.1) */
#define MCCS_DISPLAY_ADDR  0x6Eu /* the display's 7-bit address 0x37 with the write bit */
#define MCCS_HOST_SOURCE   0x51u /* source address byte of a host write */
#define MCCS_REPLY_CS_SEED 0x50u /* the host's virtual address, first term of a reply checksum */
#define MCCS_LEN_FLAG      0x80u /* bit 7 of the length byte of a host write and a reply */
#define MCCS_LEN_MASK      0x7Fu /* payload byte count in the length byte */
#define MCCS_LEN_EXTRA     2u    /* bytes beside that count: the length byte and the checksum */

/* opcodes (DDC/CI 1.1, MCCS 2.2) */
#define MCCS_OP_GET_VCP       0x01u
#define MCCS_OP_GET_VCP_REPLY 0x02u
#define MCCS_OP_SET_VCP       0x03u
#define MCCS_OP_TIMING        0x07u
#define MCCS_OP_SAVE          0x0Cu
#define MCCS_OP_TIMING_REPLY  0x4Eu
#define MCCS_OP_CAPS_REPLY    0xE3u
#define MCCS_OP_CAPS          0xF3u

/* request payload bytes, opcode included (DDC/CI 1.1) */
#define MCCS_GET_VCP_LEN 2u /* 01 vc */
#define MCCS_SET_VCP_LEN 4u /* 03 vc vh vl */
#define MCCS_TIMING_LEN  1u /* 07 */
#define MCCS_SAVE_LEN    1u /* 0C */
#define MCCS_CAPS_LEN    3u /* F3 oh ol */

/* Get VCP reply fields (MCCS 2.2) */
#define MCCS_RC_OK          0x00u /* result code: no error */
#define MCCS_RC_UNSUPPORTED 0x01u /* result code: unsupported VCP code */
#define MCCS_TYPE_SET       0x00u /* VCP type: set parameter */
#define MCCS_TYPE_MOMENTARY 0x01u /* VCP type: momentary */

/* timing report status bits (DDC/CI 1.1) */
#define MCCS_TIMING_OUT_OF_RANGE 0x80u /* sync frequency out of range */
#define MCCS_TIMING_UNSTABLE     0x40u /* unstable count */
#define MCCS_TIMING_HSYNC_POS    0x02u /* horizontal sync polarity positive */
#define MCCS_TIMING_VSYNC_POS    0x01u /* vertical sync polarity positive */
/* timing report units: line rate in 10 Hz, frame rate in 0.01 Hz (from a pixel rate in kHz) */
#define MCCS_HZ10_PER_KHZ 100UL
#define MCCS_HZ_PER_KHZ   1000UL
#define MCCS_CENTI        100UL
/* VCP values Silma reports: D6 power mode on (DPM), DF VCP version 2.2 */
#define MCCS_D6_ON      0x01u
#define MCCS_VERSION_22 0x0202u

/* DDC/CI 1.1: string bytes of one capabilities reply fragment at most */
#define MCCS_CAPS_FRAGMENT_MAX 32u
/* DDC/CI 1.1: bytes of a capabilities reply beside its string bytes: 6E len E3 oh ol .. cs */
#define MCCS_CAPS_OVERHEAD 6u
/* caps-chunk: string bytes of a capabilities reply that fits a slave buffer of buf bytes */
#define MCCS_CAPS_CHUNK_FOR(buf) ((uint8_t)((buf) - MCCS_CAPS_OVERHEAD))

/* DDC/CI 1.1: bytes of a reply its length byte does not count: 6E, the length byte, the checksum */
#define MCCS_REPLY_EXTRA 3u

/* reply sizes in bytes, the leading 6E included (DDC/CI 1.1) */
#define MCCS_VCP_REPLY_SIZE    11u /* 6E 88 02 rc vc tp mh ml ch cl cs */
#define MCCS_TIMING_REPLY_SIZE 9u  /* 6E 06 4E ss hh hl vh vl cs */
#define MCCS_NULL_REPLY_SIZE   3u  /* 6E 80 BE */
/* caps-chunk: the largest reply, a capabilities fragment of 32 string bytes */
#define MCCS_REPLY_MAX (MCCS_CAPS_OVERHEAD + MCCS_CAPS_FRAGMENT_MAX)

/* a checked host request; the fields its opcode does not carry are 0 */
struct mccs_req {
	uint8_t op;      /* MCCS_OP_* */
	uint8_t vcp;     /* Get and Set VCP: the VCP code */
	uint16_t value;  /* Set VCP: the new value, as sent (not clamped) */
	uint16_t offset; /* capabilities: the string offset asked for */
};

/*
 * the inputs and the scratch of mccs_vfreq() in the caller's XDATA (the DDC/CI state block):
 * no static scratch and no parameter bytes in the linker XRAM, which the DEBUG DP build fills
 */
struct mccs_vf {
	uint32_t num; /* in: pixel clock in kHz; then scratch */
	uint32_t tot; /* in: pixels per frame (h_total x v_total) */
	uint32_t hz;  /* scratch: whole hertz */
	uint32_t rem; /* scratch: the remainder */
};

uint8_t mccs_parse(uint8_t sub, const uint8_t XDATA *buf, uint8_t n,
		   struct mccs_req XDATA *req) MCCS_ENTRY;
uint16_t mccs_clamp(uint16_t value, uint16_t max);
uint8_t mccs_reply_vcp(uint8_t XDATA *out, uint8_t vcp, bool supported, uint8_t type, uint16_t max,
		       uint16_t cur);
uint8_t mccs_reply_caps(uint8_t XDATA *out, uint16_t offset, uint8_t chunk_max) BANKED;
uint8_t mccs_reply_timing(uint8_t XDATA *out, uint8_t status, uint16_t h_10hz, uint16_t v_centihz);
uint16_t mccs_vfreq(volatile struct mccs_vf XDATA *w);
uint8_t mccs_reply_null(uint8_t XDATA *out) MCCS_ENTRY;

#endif /* SILMA_LIB_MCCS_H */
