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
 *
 * Nothing here sends a command or gives a report.  Each entry point checks
 * its arguments first and writes the output record only once it is sure to
 * succeed, so a refused call changes neither the session nor the record.
 * A stale answer (another connection, or a step that is not the awaited one)
 * is refused the same way, so a late answer cannot move a session that has
 * been restarted.
 */

#include "intel-wifi-gen1-ba.h"

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>
#include <drivers/kapi/net/wlan-link.h>

/*
 * The largest sequence number of 802.11: sequence numbers have 12 bits.
 *
 * Values referenced: IEEE Std 802.11-2020, clause "Sequence Control field"
 * (section number unverified); Linux 7.2 include/linux/ieee80211.h
 * (IEEE80211_SCTL_SEQ).
 */
#define GEN1_BA_SEQUENCE_MAX 4095U

/*
 * The index of the transmit session's only traffic identifier.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * sta.c (iwl_mvm_sta_tx_agg_start, which keeps one aggregation session per
 * traffic identifier); this driver aggregates TID 0 only.
 */
#define GEN1_BA_TX_TID 0U

/* Clears a transmit session to the idle state with every field zero. */
static void gen1_ba_tx_clear(struct intel_wifi_gen1_ba_tx *tx);

/* Moves a transmit session to STOPPING and starts the stand-still timer. */
static void gen1_ba_tx_to_stopping(struct intel_wifi_gen1_ba_tx *tx, uint64_t now_ms);

/* Names the start command that follows an answered start command, or 0 when the start is over. */
static uint8_t gen1_ba_tx_next_start_step(const struct intel_wifi_gen1_ba_tx *tx, uint8_t answered);

/* Takes the answer of a start command while the session is CONFIGURING. */
static void gen1_ba_tx_answer_configuring(struct intel_wifi_gen1_ba_tx *tx, uint8_t step, int success, uint64_t now_ms, struct intel_wifi_gen1_ba_output *out);

/* Takes the answer of a start or stop command while the session is STOPPING. */
static void gen1_ba_tx_answer_stopping(struct intel_wifi_gen1_ba_tx *tx, uint8_t step, int success, struct intel_wifi_gen1_ba_output *out);

/* Tells whether no receive session of the connection is in use. */
static int gen1_ba_rx_all_idle(const struct intel_wifi_gen1_ba_rx *rx);

/* Clears one TID's receive session to idle and forgets the connection when every TID is idle. */
static void gen1_ba_rx_clear_tid(struct intel_wifi_gen1_ba_rx *rx, uint8_t tid);

/* Tells whether a request of a connection belongs to the receive sessions in use. */
static int gen1_ba_rx_generation_ok(const struct intel_wifi_gen1_ba_rx *rx, uint64_t generation);

/*
 * Returns a transmit session to IDLE.
 *
 * Every field becomes zero; a missing session is ignored.
 */
void
drv_intel_wifi_gen1_ba_tx_reset(
	struct intel_wifi_gen1_ba_tx *tx)
{
	/* Ignores a missing session. */
	if (tx == NULL)
		return;

	/* Returns the session to its idle state. */
	gen1_ba_tx_clear(tx);
}

/*
 * Starts a transmit session of TID 0.
 *
 * The TID's frames are held back until its queue is empty, for at most
 * INTEL_WIFI_GEN1_BA_DRAIN_MS.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * sta.c (iwl_mvm_sta_tx_agg_start: the session starts once the queue of the
 * traffic identifier has no frame in flight).
 */
int
drv_intel_wifi_gen1_ba_tx_prepare(
	struct intel_wifi_gen1_ba_tx *tx,
	uint64_t generation,
	uint8_t tid,
	uint64_t now_ms)
{
	/* Refuses a missing session. */
	if (tx == NULL)
		return INTEL_WIFI_GEN1_BA_INVALID;

	/* Refuses the idle generation, which names no connection. */
	if (generation == 0)
		return INTEL_WIFI_GEN1_BA_INVALID;

	/* Refuses a traffic identifier that has no transmit session. */
	if (tid != GEN1_BA_TX_TID)
		return INTEL_WIFI_GEN1_BA_INVALID;

	/* Refuses a second session while one is running. */
	if (tx->state != INTEL_WIFI_GEN1_BA_TX_IDLE)
		return INTEL_WIFI_GEN1_BA_BUSY;

	/*
	 * Holds the TID's frames back and starts the timer that gives up when
	 * the queue does not empty.
	 */
	gen1_ba_tx_clear(tx);
	tx->generation = generation;
	tx->state = INTEL_WIFI_GEN1_BA_TX_DRAINING;
	tx->deadline_ms = now_ms + INTEL_WIFI_GEN1_BA_DRAIN_MS;

	/* Succeeded: the queue is being drained. */
	return INTEL_WIFI_GEN1_BA_OK;
}

/*
 * Lets the firmware aggregate TID 0 with the window the access point accepted.
 *
 * The first start command, the station modification, is named in the output.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-trans.h
 * (IWL_FRAME_LIMIT, 64), the largest window of the scheduler.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * sta.c (iwl_mvm_sta_tx_agg_oper: the station is modified first).
 */
int
drv_intel_wifi_gen1_ba_tx_operational(
	struct intel_wifi_gen1_ba_tx *tx,
	uint64_t generation,
	uint16_t window,
	uint64_t now_ms,
	struct intel_wifi_gen1_ba_output *out)
{
	(void)now_ms;

	/* Refuses missing arguments. */
	if (tx == NULL)
		return INTEL_WIFI_GEN1_BA_INVALID;
	if (out == NULL)
		return INTEL_WIFI_GEN1_BA_INVALID;

	/* Refuses a window of no frames. */
	if (window == 0)
		return INTEL_WIFI_GEN1_BA_INVALID;

	/* Refuses an idle session, which has nothing to make operational. */
	if (tx->state == INTEL_WIFI_GEN1_BA_TX_IDLE)
		return INTEL_WIFI_GEN1_BA_BUSY;

	/* Refuses a request of another connection. */
	if (generation != tx->generation)
		return INTEL_WIFI_GEN1_BA_STALE;

	/* Refuses a session that has not reported its start sequence number. */
	if (tx->state != INTEL_WIFI_GEN1_BA_TX_PREPARED)
		return INTEL_WIFI_GEN1_BA_BUSY;

	/* Keeps the window, never above what the scheduler can hold. */
	tx->window = window;
	if (tx->window > INTEL_WIFI_GEN1_BA_WINDOW_MAX)
		tx->window = INTEL_WIFI_GEN1_BA_WINDOW_MAX;

	/* Starts the commands that let the firmware aggregate, beginning with the station. */
	tx->state = INTEL_WIFI_GEN1_BA_TX_CONFIGURING;
	tx->pending_step = INTEL_WIFI_GEN1_BA_STEP_START_STATION;
	out->send_step = INTEL_WIFI_GEN1_BA_STEP_START_STATION;

	/* Succeeded: the first start command is to be sent. */
	return INTEL_WIFI_GEN1_BA_OK;
}

/*
 * Takes the transmit session of TID 0 down.
 *
 * A session that sent nothing to the firmware ends at once; one that did
 * waits in STOPPING until its queue is empty.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * sta.c (iwl_mvm_sta_tx_agg_stop: a session whose firmware part never
 * started ends at once; otherwise the queue is drained before the station
 * is modified).
 */
int
drv_intel_wifi_gen1_ba_tx_stop(
	struct intel_wifi_gen1_ba_tx *tx,
	uint64_t generation,
	uint64_t now_ms,
	struct intel_wifi_gen1_ba_output *out)
{
	/* Refuses missing arguments. */
	if (tx == NULL)
		return INTEL_WIFI_GEN1_BA_INVALID;
	if (out == NULL)
		return INTEL_WIFI_GEN1_BA_INVALID;

	/* Accepts a stop of a session that is not running. */
	if (tx->state == INTEL_WIFI_GEN1_BA_TX_IDLE)
		return INTEL_WIFI_GEN1_BA_OK;

	/* Refuses a request of another connection. */
	if (generation != tx->generation)
		return INTEL_WIFI_GEN1_BA_STALE;

	/* Ends a session the firmware never heard of, or starts to take down one it did. */
	if (tx->state == INTEL_WIFI_GEN1_BA_TX_DRAINING ||
	    tx->state == INTEL_WIFI_GEN1_BA_TX_PREPARED) {
		/* Returns to idle and reports the end at once. */
		gen1_ba_tx_clear(tx);
		out->report = WLAN_BA_STOPPED;
	} else if (tx->state == INTEL_WIFI_GEN1_BA_TX_CONFIGURING ||
		   tx->state == INTEL_WIFI_GEN1_BA_TX_OPERATIONAL) {
		/* Waits for the queue to empty before the stop commands. */
		gen1_ba_tx_to_stopping(tx, now_ms);
	}

	/* Succeeded: the session is ended or being taken down (STOPPING changes nothing). */
	return INTEL_WIFI_GEN1_BA_OK;
}

/*
 * Advances a transmit session with the state of TID 0's queue.
 *
 * A draining queue reports its start sequence number once it is empty or
 * gives up at its deadline.  A stopping queue starts the stop commands once
 * it is empty and nothing is awaited, and asks for a recovery when it stands
 * still too long.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * sta.c (iwl_mvm_sta_tx_agg_start and _stop, which wait for the queue of the
 * traffic identifier to empty and take the next sequence number from it).
 */
int
drv_intel_wifi_gen1_ba_tx_poll(
	struct intel_wifi_gen1_ba_tx *tx,
	int queue_empty,
	uint16_t next_sequence,
	int progressed,
	uint64_t now_ms,
	struct intel_wifi_gen1_ba_output *out)
{
	/* Refuses missing arguments. */
	if (tx == NULL)
		return INTEL_WIFI_GEN1_BA_INVALID;
	if (out == NULL)
		return INTEL_WIFI_GEN1_BA_INVALID;

	/* Refuses a sequence number that does not exist. */
	if (next_sequence > GEN1_BA_SEQUENCE_MAX)
		return INTEL_WIFI_GEN1_BA_INVALID;

	/* Advances a draining queue or a stopping queue; other states have nothing to wait for. */
	if (tx->state == INTEL_WIFI_GEN1_BA_TX_DRAINING) {
		if (queue_empty != 0) {
			/* Starts the session at the sequence number the queue gives next. */
			tx->ssn = next_sequence;
			tx->state = INTEL_WIFI_GEN1_BA_TX_PREPARED;
			out->report = WLAN_BA_PREPARED;
			out->report_ssn = tx->ssn;
		} else if (now_ms >= tx->deadline_ms) {
			/* Gives up: the queue did not empty in time. */
			gen1_ba_tx_clear(tx);
			out->report = WLAN_BA_FAILED;
			out->report_error = ETIMEDOUT;
		}
	} else if (tx->state == INTEL_WIFI_GEN1_BA_TX_STOPPING) {
		/* Moves the stand-still deadline when the queue made progress. */
		if (progressed != 0)
			tx->deadline_ms = now_ms + INTEL_WIFI_GEN1_BA_DRAIN_MS;

		if (queue_empty != 0 && tx->pending_step == INTEL_WIFI_GEN1_BA_STEP_NONE) {
			/* Starts the stop commands, beginning with the station. */
			tx->pending_step = INTEL_WIFI_GEN1_BA_STEP_STOP_STATION;
			out->send_step = INTEL_WIFI_GEN1_BA_STEP_STOP_STATION;
		} else if (now_ms >= tx->deadline_ms) {
			/* Asks for a recovery: the firmware no longer follows the driver. */
			out->recovery = 1;
		}
	}

	/* Succeeded: whatever the queue allowed is in the output. */
	return INTEL_WIFI_GEN1_BA_OK;
}

/*
 * Takes the answer of a transmit session's command.
 *
 * An answer of another connection, or of a step that is not the awaited one,
 * changes nothing.  The start commands run station, scheduler queue (only
 * for a window below the maximum) and rate table; the stop commands run
 * station and rate table.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * sta.c (iwl_mvm_sta_tx_agg_oper and _stop: the order of the station
 * modification, the scheduler queue setup and the rate table).
 */
int
drv_intel_wifi_gen1_ba_tx_answer(
	struct intel_wifi_gen1_ba_tx *tx,
	uint64_t generation,
	uint8_t step,
	int success,
	uint64_t now_ms,
	struct intel_wifi_gen1_ba_output *out)
{
	/* Refuses missing arguments. */
	if (tx == NULL)
		return INTEL_WIFI_GEN1_BA_INVALID;
	if (out == NULL)
		return INTEL_WIFI_GEN1_BA_INVALID;

	/* Refuses a step that no command has. */
	if (step == INTEL_WIFI_GEN1_BA_STEP_NONE)
		return INTEL_WIFI_GEN1_BA_INVALID;
	if (step > INTEL_WIFI_GEN1_BA_STEP_STOP_TABLE)
		return INTEL_WIFI_GEN1_BA_INVALID;

	/* Refuses a success flag that is neither 0 nor 1. */
	if (success != 0 && success != 1)
		return INTEL_WIFI_GEN1_BA_INVALID;

	/* Ignores an answer when no command is awaited. */
	if (tx->state == INTEL_WIFI_GEN1_BA_TX_IDLE)
		return INTEL_WIFI_GEN1_BA_STALE;

	/* Ignores an answer of another connection. */
	if (generation != tx->generation)
		return INTEL_WIFI_GEN1_BA_STALE;

	/* Ignores an answer that is not for the awaited command. */
	if (tx->pending_step == INTEL_WIFI_GEN1_BA_STEP_NONE)
		return INTEL_WIFI_GEN1_BA_STALE;
	if (step != tx->pending_step)
		return INTEL_WIFI_GEN1_BA_STALE;

	/* Follows the answer in the state the session is in. */
	if (tx->state == INTEL_WIFI_GEN1_BA_TX_CONFIGURING) {
		gen1_ba_tx_answer_configuring(tx, step, success, now_ms, out);
	} else if (tx->state == INTEL_WIFI_GEN1_BA_TX_STOPPING) {
		gen1_ba_tx_answer_stopping(tx, step, success, out);
	}

	/* Succeeded: the answer was applied. */
	return INTEL_WIFI_GEN1_BA_OK;
}

/*
 * Reports whether TID 0's frames must be held back.
 *
 * The caller refuses them while the session starts or stops.
 */
int
drv_intel_wifi_gen1_ba_tx_blocked(
	const struct intel_wifi_gen1_ba_tx *tx)
{
	/* Holds nothing back for a missing session. */
	if (tx == NULL)
		return 0;

	/* Holds frames back while the session starts or stops. */
	if (tx->state == INTEL_WIFI_GEN1_BA_TX_DRAINING)
		return 1;
	if (tx->state == INTEL_WIFI_GEN1_BA_TX_PREPARED)
		return 1;
	if (tx->state == INTEL_WIFI_GEN1_BA_TX_CONFIGURING)
		return 1;
	if (tx->state == INTEL_WIFI_GEN1_BA_TX_STOPPING)
		return 1;

	/* Lets frames pass when the session is idle or operational. */
	return 0;
}

/*
 * Returns every receive session to IDLE.
 *
 * Every field becomes zero; a missing record is ignored.
 */
void
drv_intel_wifi_gen1_ba_rx_reset(
	struct intel_wifi_gen1_ba_rx *rx)
{
	unsigned tid;

	/* Ignores a missing record. */
	if (rx == NULL)
		return;

	/* Forgets the connection. */
	rx->generation = 0;

	/* Returns every TID to idle. */
	for (tid = 0;
	     tid < INTEL_WIFI_GEN1_BA_RX_TIDS;
	     tid++) {
		rx->ssn[tid] = 0;
		rx->window[tid] = 0;
		rx->state[tid] = INTEL_WIFI_GEN1_BA_RX_IDLE;
		rx->close_after_open[tid] = 0;
	}
}

/*
 * Opens the receive session of a TID the access point asked for.
 *
 * The open command is named in the output unless a close of the same TID is
 * still on its way, in which case the open is sent when the close is
 * answered.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * sta.c (iwl_mvm_sta_rx_agg: the receive session is opened or closed by a
 * station modification with the traffic identifier, start sequence number
 * and window).
 */
int
drv_intel_wifi_gen1_ba_rx_start(
	struct intel_wifi_gen1_ba_rx *rx,
	uint64_t generation,
	uint8_t tid,
	uint16_t ssn,
	uint16_t window,
	struct intel_wifi_gen1_ba_output *out)
{
	int generation_ok;
	int all_idle;

	/* Refuses missing arguments. */
	if (rx == NULL)
		return INTEL_WIFI_GEN1_BA_INVALID;
	if (out == NULL)
		return INTEL_WIFI_GEN1_BA_INVALID;

	/* Refuses the idle generation, which names no connection. */
	if (generation == 0)
		return INTEL_WIFI_GEN1_BA_INVALID;

	/* Refuses values the firmware cannot take. */
	if (tid >= INTEL_WIFI_GEN1_BA_RX_TIDS)
		return INTEL_WIFI_GEN1_BA_INVALID;
	if (ssn > GEN1_BA_SEQUENCE_MAX)
		return INTEL_WIFI_GEN1_BA_INVALID;
	if (window == 0)
		return INTEL_WIFI_GEN1_BA_INVALID;
	if (window > INTEL_WIFI_GEN1_BA_WINDOW_MAX)
		return INTEL_WIFI_GEN1_BA_INVALID;

	/* Refuses a request of another connection while sessions of one are in use. */
	generation_ok = gen1_ba_rx_generation_ok(rx, generation);
	if (generation_ok == 0)
		return INTEL_WIFI_GEN1_BA_STALE;

	/* Refuses a TID whose session is open or already waiting to be reopened. */
	if (rx->state[tid] == INTEL_WIFI_GEN1_BA_RX_OPENING)
		return INTEL_WIFI_GEN1_BA_BUSY;
	if (rx->state[tid] == INTEL_WIFI_GEN1_BA_RX_OPEN)
		return INTEL_WIFI_GEN1_BA_BUSY;
	if (rx->state[tid] == INTEL_WIFI_GEN1_BA_RX_CLOSING_REOPEN)
		return INTEL_WIFI_GEN1_BA_BUSY;

	/* Names the TID the output is about, whatever else it holds. */
	out->rx_tid = tid;

	/* Opens the session now, or after the close that is on its way. */
	if (rx->state[tid] == INTEL_WIFI_GEN1_BA_RX_IDLE) {
		/* The first session of a connection names the connection. */
		all_idle = gen1_ba_rx_all_idle(rx);
		if (all_idle != 0)
			rx->generation = generation;

		/* Sends the open command with the values the access point asked for. */
		rx->state[tid] = INTEL_WIFI_GEN1_BA_RX_OPENING;
		rx->ssn[tid] = ssn;
		rx->window[tid] = window;
		out->rx_send = 1;
		out->rx_ssn = ssn;
		out->rx_window = window;
	} else {
		/* Keeps the values for the open that follows the close's answer. */
		rx->state[tid] = INTEL_WIFI_GEN1_BA_RX_CLOSING_REOPEN;
		rx->ssn[tid] = ssn;
		rx->window[tid] = window;
	}

	/* Succeeded: the session is opening or waits for its close. */
	return INTEL_WIFI_GEN1_BA_OK;
}

/*
 * Closes the receive session of a TID.
 *
 * An open session is closed by a command; one whose open command is on its
 * way is closed when that open is answered.  A stop never gives a report.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * sta.c (iwl_mvm_sta_rx_agg with start false).
 */
int
drv_intel_wifi_gen1_ba_rx_stop(
	struct intel_wifi_gen1_ba_rx *rx,
	uint64_t generation,
	uint8_t tid,
	struct intel_wifi_gen1_ba_output *out)
{
	int generation_ok;

	/* Refuses missing arguments. */
	if (rx == NULL)
		return INTEL_WIFI_GEN1_BA_INVALID;
	if (out == NULL)
		return INTEL_WIFI_GEN1_BA_INVALID;

	/* Refuses a TID that has no receive session. */
	if (tid >= INTEL_WIFI_GEN1_BA_RX_TIDS)
		return INTEL_WIFI_GEN1_BA_INVALID;

	/* Refuses a request of another connection while sessions of one are in use. */
	generation_ok = gen1_ba_rx_generation_ok(rx, generation);
	if (generation_ok == 0)
		return INTEL_WIFI_GEN1_BA_STALE;

	/* Names the TID the output is about, whatever else it holds. */
	out->rx_tid = tid;

	/* Closes the session in the way its state allows. */
	if (rx->state[tid] == INTEL_WIFI_GEN1_BA_RX_OPEN) {
		/* Sends the close command now. */
		rx->state[tid] = INTEL_WIFI_GEN1_BA_RX_CLOSING;
		out->rx_send = 2;
	} else if (rx->state[tid] == INTEL_WIFI_GEN1_BA_RX_OPENING) {
		/* Sends the close command when the open is answered. */
		rx->state[tid] = INTEL_WIFI_GEN1_BA_RX_CLOSING;
		rx->close_after_open[tid] = 1;
	} else if (rx->state[tid] == INTEL_WIFI_GEN1_BA_RX_CLOSING_REOPEN) {
		/* Drops the reopen: only the close that is on its way remains. */
		rx->state[tid] = INTEL_WIFI_GEN1_BA_RX_CLOSING;
		rx->ssn[tid] = 0;
		rx->window[tid] = 0;
	}

	/* Succeeded: an idle or closing TID needed nothing. */
	return INTEL_WIFI_GEN1_BA_OK;
}

/*
 * Takes the answer of a receive session's command.
 *
 * An open that succeeds opens the session and is reported; one that fails
 * frees the TID and is reported with EIO.  A close, or an open of a session
 * stopped meanwhile, gives no report.  An answer that fits no state changes
 * nothing.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * sta.c (iwl_mvm_sta_rx_agg: the answer of the station modification ends
 * the open or the close).
 */
int
drv_intel_wifi_gen1_ba_rx_answer(
	struct intel_wifi_gen1_ba_rx *rx,
	uint64_t generation,
	uint8_t tid,
	int opened,
	int success,
	struct intel_wifi_gen1_ba_output *out)
{
	int generation_ok;
	uint8_t state;

	/* Refuses missing arguments. */
	if (rx == NULL)
		return INTEL_WIFI_GEN1_BA_INVALID;
	if (out == NULL)
		return INTEL_WIFI_GEN1_BA_INVALID;

	/* Refuses a TID that has no receive session. */
	if (tid >= INTEL_WIFI_GEN1_BA_RX_TIDS)
		return INTEL_WIFI_GEN1_BA_INVALID;

	/* Refuses flags that are neither 0 nor 1. */
	if (opened != 0 && opened != 1)
		return INTEL_WIFI_GEN1_BA_INVALID;
	if (success != 0 && success != 1)
		return INTEL_WIFI_GEN1_BA_INVALID;

	/* Ignores an answer of another connection while sessions of one are in use. */
	generation_ok = gen1_ba_rx_generation_ok(rx, generation);
	if (generation_ok == 0)
		return INTEL_WIFI_GEN1_BA_STALE;

	/* Follows the answer when it fits the state of the TID. */
	state = rx->state[tid];
	if (state == INTEL_WIFI_GEN1_BA_RX_OPENING && opened == 1) {
		/* Reports the open to the common layer and keeps the session only when it succeeded. */
		out->rx_tid = tid;
		out->report = 1;
		if (success == 1) {
			rx->state[tid] = INTEL_WIFI_GEN1_BA_RX_OPEN;
			out->report_error = 0;
		} else {
			gen1_ba_rx_clear_tid(rx, tid);
			out->report_error = EIO;
		}
	} else if (state == INTEL_WIFI_GEN1_BA_RX_CLOSING && rx->close_after_open[tid] != 0 && opened == 1) {
		/* Closes the session just opened, or frees the TID when the open failed. */
		out->rx_tid = tid;
		if (success == 1) {
			rx->close_after_open[tid] = 0;
			out->rx_send = 2;
		} else {
			gen1_ba_rx_clear_tid(rx, tid);
		}
	} else if (state == INTEL_WIFI_GEN1_BA_RX_CLOSING && rx->close_after_open[tid] == 0 && opened == 0) {
		/* Frees the TID: a close that failed is only the caller's log. */
		out->rx_tid = tid;
		gen1_ba_rx_clear_tid(rx, tid);
	} else if (state == INTEL_WIFI_GEN1_BA_RX_CLOSING_REOPEN && rx->close_after_open[tid] != 0 && opened == 1) {
		/*
		 * Answers the open that was in flight when a stop and then a new
		 * request came: a session that opened is closed first, and when the
		 * open failed there is nothing to close, so the new open goes out now.
		 */
		out->rx_tid = tid;
		rx->close_after_open[tid] = 0;
		if (success == 1) {
			out->rx_send = 2;
		} else {
			rx->state[tid] = INTEL_WIFI_GEN1_BA_RX_OPENING;
			out->rx_send = 1;
			out->rx_ssn = rx->ssn[tid];
			out->rx_window = rx->window[tid];
		}
	} else if (state == INTEL_WIFI_GEN1_BA_RX_CLOSING_REOPEN && rx->close_after_open[tid] == 0 && opened == 0) {
		/* Opens the new session with the values kept while the close ran. */
		out->rx_tid = tid;
		out->rx_send = 1;
		out->rx_ssn = rx->ssn[tid];
		out->rx_window = rx->window[tid];
		rx->state[tid] = INTEL_WIFI_GEN1_BA_RX_OPENING;
	} else {
		/* Ignores an answer that is not for a command in flight. */
		return INTEL_WIFI_GEN1_BA_STALE;
	}

	/* Succeeded: the answer was applied. */
	return INTEL_WIFI_GEN1_BA_OK;
}

/* Clears a transmit session to the idle state with every field zero. */
static void
gen1_ba_tx_clear(
	struct intel_wifi_gen1_ba_tx *tx)
{
	/* Zeroes every field, the idle state included. */
	tx->generation = 0;
	tx->deadline_ms = 0;
	tx->ssn = 0;
	tx->window = 0;
	tx->state = INTEL_WIFI_GEN1_BA_TX_IDLE;
	tx->pending_step = INTEL_WIFI_GEN1_BA_STEP_NONE;
	tx->failed = 0;
	tx->reserved = 0;
}

/* Moves a transmit session to STOPPING and starts the stand-still timer. */
static void
gen1_ba_tx_to_stopping(
	struct intel_wifi_gen1_ba_tx *tx,
	uint64_t now_ms)
{
	/* Holds the TID's frames back until the stop commands may start. */
	tx->state = INTEL_WIFI_GEN1_BA_TX_STOPPING;
	tx->deadline_ms = now_ms + INTEL_WIFI_GEN1_BA_DRAIN_MS;
}

/* Names the start command that follows an answered start command, or 0 when the start is over. */
static uint8_t
gen1_ba_tx_next_start_step(
	const struct intel_wifi_gen1_ba_tx *tx,
	uint8_t answered)
{
	/* Chooses the scheduler setup only for a window below the maximum, then the rate table. */
	if (answered == INTEL_WIFI_GEN1_BA_STEP_START_STATION) {
		if (tx->window < INTEL_WIFI_GEN1_BA_WINDOW_MAX)
			return INTEL_WIFI_GEN1_BA_STEP_START_QUEUE;

		return INTEL_WIFI_GEN1_BA_STEP_START_TABLE;
	}

	/* The rate table follows the scheduler setup. */
	if (answered == INTEL_WIFI_GEN1_BA_STEP_START_QUEUE)
		return INTEL_WIFI_GEN1_BA_STEP_START_TABLE;

	/* The rate table ends the start. */
	return INTEL_WIFI_GEN1_BA_STEP_NONE;
}

/* Takes the answer of a start command while the session is CONFIGURING. */
static void
gen1_ba_tx_answer_configuring(
	struct intel_wifi_gen1_ba_tx *tx,
	uint8_t step,
	int success,
	uint64_t now_ms,
	struct intel_wifi_gen1_ba_output *out)
{
	uint8_t next_step;

	/* Takes the session down when the firmware refused a start command. */
	if (success == 0) {
		tx->failed = 1;
		tx->pending_step = INTEL_WIFI_GEN1_BA_STEP_NONE;
		gen1_ba_tx_to_stopping(tx, now_ms);
		return;
	}

	/* Finds the command that follows the answered one. */
	next_step = gen1_ba_tx_next_start_step(tx, step);

	/* Sends the next start command, or ends the start and reports it. */
	if (next_step != INTEL_WIFI_GEN1_BA_STEP_NONE) {
		tx->pending_step = next_step;
		out->send_step = next_step;
	} else {
		tx->state = INTEL_WIFI_GEN1_BA_TX_OPERATIONAL;
		tx->pending_step = INTEL_WIFI_GEN1_BA_STEP_NONE;
		out->report = WLAN_BA_OPERATIONAL;
		out->report_ssn = tx->ssn;
	}
}

/* Takes the answer of a start or stop command while the session is STOPPING. */
static void
gen1_ba_tx_answer_stopping(
	struct intel_wifi_gen1_ba_tx *tx,
	uint8_t step,
	int success,
	struct intel_wifi_gen1_ba_output *out)
{
	uint8_t failed;

	/* Lets a start command that was in flight finish, remembering a refusal. */
	if (step <= INTEL_WIFI_GEN1_BA_STEP_START_TABLE) {
		tx->pending_step = INTEL_WIFI_GEN1_BA_STEP_NONE;
		if (success == 0)
			tx->failed = 1;

		return;
	}

	/* Asks for a recovery when the firmware refused a stop command. */
	if (success == 0) {
		out->recovery = 1;
		return;
	}

	/* Follows the stop commands: the station, then the rate table. */
	if (step == INTEL_WIFI_GEN1_BA_STEP_STOP_STATION) {
		tx->pending_step = INTEL_WIFI_GEN1_BA_STEP_STOP_TABLE;
		out->send_step = INTEL_WIFI_GEN1_BA_STEP_STOP_TABLE;
		return;
	}

	/* Ends the stop: reports a start that failed as FAILED and any other as STOPPED. */
	failed = tx->failed;
	gen1_ba_tx_clear(tx);
	if (failed != 0) {
		out->report = WLAN_BA_FAILED;
		out->report_error = EIO;
	} else {
		out->report = WLAN_BA_STOPPED;
	}
}

/* Tells whether no receive session of the connection is in use. */
static int
gen1_ba_rx_all_idle(
	const struct intel_wifi_gen1_ba_rx *rx)
{
	unsigned tid;

	/* Looks for a TID whose session is in use. */
	for (tid = 0;
	     tid < INTEL_WIFI_GEN1_BA_RX_TIDS;
	     tid++) {
		if (rx->state[tid] != INTEL_WIFI_GEN1_BA_RX_IDLE)
			return 0;
	}

	/* Every TID is idle. */
	return 1;
}

/* Clears one TID's receive session to idle and forgets the connection when every TID is idle. */
static void
gen1_ba_rx_clear_tid(
	struct intel_wifi_gen1_ba_rx *rx,
	uint8_t tid)
{
	int all_idle;

	/* Returns the TID to idle with its values forgotten. */
	rx->state[tid] = INTEL_WIFI_GEN1_BA_RX_IDLE;
	rx->ssn[tid] = 0;
	rx->window[tid] = 0;
	rx->close_after_open[tid] = 0;

	/* Forgets the connection once no TID is in use, so the generation is 0 while all are idle. */
	all_idle = gen1_ba_rx_all_idle(rx);
	if (all_idle != 0)
		rx->generation = 0;
}

/* Tells whether a request of a connection belongs to the receive sessions in use. */
static int
gen1_ba_rx_generation_ok(
	const struct intel_wifi_gen1_ba_rx *rx,
	uint64_t generation)
{
	int all_idle;

	/* Accepts any connection while no session is in use. */
	all_idle = gen1_ba_rx_all_idle(rx);
	if (all_idle != 0)
		return 1;

	/* Accepts the connection the sessions in use belong to. */
	if (generation == rx->generation)
		return 1;

	/* Refuses another connection. */
	return 0;
}
