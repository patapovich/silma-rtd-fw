/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * USB Power Delivery message layer of the USB-C video port (DP build only): the chip's PD block
 * (BMC PHY, three receive FIFOs, transmit FIFO, CRC acknowledgment and retries in hardware)
 * between the wire and the sink policy of lib/pd. Messages are struct pd_msg of lib/pd.h; this
 * layer turns them into the block's header and data registers and back. The block's set-up (clocks,
 * BMC enable, which packets it takes) and the attach state belong to the port driver.
 */
#ifndef SILMA_IP_TYPEC_PD_H
#define SILMA_IP_TYPEC_PD_H

#include "port/compiler.h"
#include "lib/pd.h"
#include "lib/records.h" /* bool */

/* results of typec_pd_tx_result (this module's codes) */
#define TYPEC_TX_BUSY       0u /* the transmit has not ended yet */
#define TYPEC_TX_OK         1u /* the far end acknowledged the message */
#define TYPEC_TX_FAIL       2u /* no acknowledgment after the retries */
#define TYPEC_TX_HARD_RESET 3u /* the hard reset signalling went out */
#define TYPEC_TX_DISPLACED  4u /* not sent: the far end's own message came first */

/**
 * typec_pd_rx() - take the oldest message the block stored
 * @m: where the message goes (header and data objects as numbers)
 *
 * The block has already sent the CRC acknowledgment. The FIFO is free again on return. A message
 * whose data length does not match its header's object count is dropped.
 *
 * Context: main.
 *
 * Return: true when @m holds a message.
 */
bool typec_pd_rx(struct pd_msg XDATA *m);

/**
 * typec_pd_rx_hard_reset() - the far end sent hard reset signalling
 *
 * Clears the flag it reports.
 *
 * Context: main.
 *
 * Return: true once per hard reset received.
 */
bool typec_pd_rx_hard_reset(void);

/**
 * typec_pd_restart() - put the block's protocol back to its start, after a hard reset
 *
 * Its PHY and protocol state machines go through their reset, so a transmit or a retry still
 * running ends there without a result, and both message id counters restart. The set-up of the
 * attach stays.
 *
 * Context: main.
 */
void typec_pd_restart(void);

/**
 * typec_pd_tx() - start sending a message
 * @m: the message; the block puts in the message id from its own counter, which counts in step
 *     with lib/pd's (one step per acknowledged message); a message with id 0 restarts the
 *     transmit counter
 *
 * Context: main. The previous transmit has ended (typec_pd_tx_result() != TYPEC_TX_BUSY): the
 * block takes no start while a transmit runs.
 */
void typec_pd_tx(const struct pd_msg XDATA *m);

/**
 * typec_pd_tx_hard_reset() - start sending hard reset signalling
 *
 * Context: main. As typec_pd_tx(): the previous transmit has ended, else the start is lost.
 */
void typec_pd_tx_hard_reset(void);

/**
 * typec_pd_tx_result() - the result of the last transmit
 *
 * Reports an ended transmit once and clears its flags. With no transmit started it stays
 * TYPEC_TX_BUSY: the caller knows whether one runs.
 *
 * Context: main.
 *
 * Return: TYPEC_TX_*.
 */
uint8_t typec_pd_tx_result(void);

/**
 * typec_pd_ids_reset() - restart the message id counters of both directions
 *
 * The port driver calls it at attach, after a hard reset and with a soft reset (sent or
 * received), before the next message is taken: the receive side's counter is restarted only here.
 *
 * Context: main.
 */
void typec_pd_ids_reset(void);

#endif /* SILMA_IP_TYPEC_PD_H */
