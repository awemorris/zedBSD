/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi block-ack sessions of the older images: the driver's side of
 * the transmit session of TID 0 and of the receive sessions, as pure state
 * machines (see intel-wifi-gen1-ba.h for the contracts).
 */

#include "intel-wifi-gen1-ba.h"

#include <stdint.h>

/* Returns a transmit session to IDLE (see the header for the contract). */
void
drv_intel_wifi_gen1_ba_tx_reset(
	struct intel_wifi_gen1_ba_tx *tx)
{
	(void)tx;

	/* Not written yet: does nothing. */
}

/* Starts a transmit session of TID 0 (see the header for the contract). */
int
drv_intel_wifi_gen1_ba_tx_prepare(
	struct intel_wifi_gen1_ba_tx *tx,
	uint64_t generation,
	uint8_t tid,
	uint64_t now_ms)
{
	(void)tx;
	(void)generation;
	(void)tid;
	(void)now_ms;

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_GEN1_BA_INVALID;
}

/* Lets the firmware aggregate TID 0 (see the header for the contract). */
int
drv_intel_wifi_gen1_ba_tx_operational(
	struct intel_wifi_gen1_ba_tx *tx,
	uint64_t generation,
	uint16_t window,
	uint64_t now_ms,
	struct intel_wifi_gen1_ba_output *out)
{
	(void)tx;
	(void)generation;
	(void)window;
	(void)now_ms;
	(void)out;

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_GEN1_BA_INVALID;
}

/* Takes the transmit session of TID 0 down (see the header for the contract). */
int
drv_intel_wifi_gen1_ba_tx_stop(
	struct intel_wifi_gen1_ba_tx *tx,
	uint64_t generation,
	uint64_t now_ms,
	struct intel_wifi_gen1_ba_output *out)
{
	(void)tx;
	(void)generation;
	(void)now_ms;
	(void)out;

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_GEN1_BA_INVALID;
}

/* Advances a transmit session with the state of its queue (see the header for the contract). */
int
drv_intel_wifi_gen1_ba_tx_poll(
	struct intel_wifi_gen1_ba_tx *tx,
	int queue_empty,
	uint16_t next_sequence,
	int progressed,
	uint64_t now_ms,
	struct intel_wifi_gen1_ba_output *out)
{
	(void)tx;
	(void)queue_empty;
	(void)next_sequence;
	(void)progressed;
	(void)now_ms;
	(void)out;

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_GEN1_BA_INVALID;
}

/* Takes the answer of a transmit session's command (see the header for the contract). */
int
drv_intel_wifi_gen1_ba_tx_answer(
	struct intel_wifi_gen1_ba_tx *tx,
	uint64_t generation,
	uint8_t step,
	int success,
	uint64_t now_ms,
	struct intel_wifi_gen1_ba_output *out)
{
	(void)tx;
	(void)generation;
	(void)step;
	(void)success;
	(void)now_ms;
	(void)out;

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_GEN1_BA_INVALID;
}

/* Reports whether TID 0's frames must be held back (see the header for the contract). */
int
drv_intel_wifi_gen1_ba_tx_blocked(
	const struct intel_wifi_gen1_ba_tx *tx)
{
	(void)tx;

	/* Not written yet: holds nothing back. */
	return 0;
}

/* Returns every receive session to IDLE (see the header for the contract). */
void
drv_intel_wifi_gen1_ba_rx_reset(
	struct intel_wifi_gen1_ba_rx *rx)
{
	(void)rx;

	/* Not written yet: does nothing. */
}

/* Opens the receive session of a TID (see the header for the contract). */
int
drv_intel_wifi_gen1_ba_rx_start(
	struct intel_wifi_gen1_ba_rx *rx,
	uint64_t generation,
	uint8_t tid,
	uint16_t ssn,
	uint16_t window,
	struct intel_wifi_gen1_ba_output *out)
{
	(void)rx;
	(void)generation;
	(void)tid;
	(void)ssn;
	(void)window;
	(void)out;

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_GEN1_BA_INVALID;
}

/* Closes the receive session of a TID (see the header for the contract). */
int
drv_intel_wifi_gen1_ba_rx_stop(
	struct intel_wifi_gen1_ba_rx *rx,
	uint64_t generation,
	uint8_t tid,
	struct intel_wifi_gen1_ba_output *out)
{
	(void)rx;
	(void)generation;
	(void)tid;
	(void)out;

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_GEN1_BA_INVALID;
}

/* Takes the answer of a receive session's command (see the header for the contract). */
int
drv_intel_wifi_gen1_ba_rx_answer(
	struct intel_wifi_gen1_ba_rx *rx,
	uint64_t generation,
	uint8_t tid,
	int opened,
	int success,
	struct intel_wifi_gen1_ba_output *out)
{
	(void)rx;
	(void)generation;
	(void)tid;
	(void)opened;
	(void)success;
	(void)out;

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_GEN1_BA_INVALID;
}
