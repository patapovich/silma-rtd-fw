/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The MAC port for the audio verbs in the code banks: the macros of ip/hdmi_rx/mac_port.h over
 * three functions of the same bank or the common area (ip/hdmi_rx/mac_audio_port.c), as a bank
 * cannot call HICODE without the trampoline (docs/banking.md). Main context only, like every user
 * of the port index: no access of another file can come between the index and the data.
 */
#ifndef SILMA_IP_HDMI_RX_MAC_AUDIO_PORT_H
#define SILMA_IP_HDMI_RX_MAC_AUDIO_PORT_H

#include "port/compiler.h"

/**
 * rxaud_port_rd() - read a register behind the MAC port (PORT_RD())
 * @index: port index of the register
 *
 * Return: the register byte. Context: main, any bank.
 */
uint8_t rxaud_port_rd(uint8_t index);

/**
 * rxaud_port_wr() - write a register behind the MAC port (PORT_WR())
 * @index: port index of the register
 * @v: the byte
 */
void rxaud_port_wr(uint8_t index, uint8_t v);

/**
 * rxaud_port_upd() - change fields of a register behind the MAC port (PORT_UPD())
 * @index: port index of the register
 * @keep: the bits kept as read
 * @v: the new bits, 0 inside @keep
 */
void rxaud_port_upd(uint8_t index, uint8_t keep, uint8_t v);

#define PORT_FN_RD  rxaud_port_rd
#define PORT_FN_WR  rxaud_port_wr
#define PORT_FN_UPD rxaud_port_upd

#include "ip/hdmi_rx/mac_port.h"

#endif /* SILMA_IP_HDMI_RX_MAC_AUDIO_PORT_H */
