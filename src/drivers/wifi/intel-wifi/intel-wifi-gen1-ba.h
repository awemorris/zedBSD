/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi block-ack sessions of the older images (the 8000 family).
 *
 * On these images the common WLAN layer runs the block-ack sessions and
 * the driver only turns them into firmware commands: for a session of the
 * frames this station sends, it empties the traffic identifier's queue,
 * reports the sequence number the session starts at, and then lets the
 * firmware aggregate by a station modification, a scheduler setup when the
 * window is below 64 frames, and a rate table with the aggregate limit; for
 * a session the access point starts, it opens and closes the firmware's
 * receive session by station modifications.
 *
 * This module holds the driver's side of those sessions as two state
 * machines.  It sends nothing and reports nothing itself: every entry point
 * returns, in an output record, the command to send next and the report to
 * give the common layer, and the caller (intel-wifi-pci.c) does both.  It
 * takes no lock, reads no clock (times are arguments, in milliseconds) and
 * allocates nothing.  Only traffic identifier 0 has a transmit session.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_GEN1_BA_H
#define KERN_DRIVERS_INTEL_WIFI_GEN1_BA_H

#include <stdint.h>

#include <drivers/kapi/net/wlan-link.h>

/*
 * How long the driver waits for the queue to empty before a session
 * starts, and how long a queue being stopped may stand still: 1 s, the
 * time the common layer gives the driver for a block-ack request.
 */
#define INTEL_WIFI_GEN1_BA_DRAIN_MS 1000U

/*
 * The largest window of a session: 64 frames, the scheduler's frame limit
 * of the older images.  A smaller window needs the scheduler set up again.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/
 * iwl-trans.h (IWL_FRAME_LIMIT) and mvm/sta.c (iwl_mvm_sta_tx_agg_oper:
 * the scheduler is set up again only for a window below the limit).
 */
#define INTEL_WIFI_GEN1_BA_WINDOW_MAX 64U

/* The traffic identifiers a receive session may use. */
#define INTEL_WIFI_GEN1_BA_RX_TIDS WLAN_TID_DATA_COUNT

/* The results of the entry points. */
enum intel_wifi_gen1_ba_result {
	INTEL_WIFI_GEN1_BA_OK = 0,
	INTEL_WIFI_GEN1_BA_INVALID = 1,
	INTEL_WIFI_GEN1_BA_BUSY = 2,
	INTEL_WIFI_GEN1_BA_STALE = 3
};

/*
 * Where the transmit session of TID 0 stands.
 *
 * DRAINING: the TID's frames are held back until its queue is empty.
 * PREPARED: the start sequence number is reported; the common layer sends
 * its ADDBA request and waits for the answer (the driver keeps no timer
 * here: the common layer stops the session when the answer is late).
 * CONFIGURING: the commands that let the firmware aggregate are on their
 * way.  OPERATIONAL: the firmware aggregates the TID.  STOPPING: the
 * session is being taken down; the commands start once the queue is empty.
 */
enum intel_wifi_gen1_ba_tx_state {
	INTEL_WIFI_GEN1_BA_TX_IDLE = 0,
	INTEL_WIFI_GEN1_BA_TX_DRAINING = 1,
	INTEL_WIFI_GEN1_BA_TX_PREPARED = 2,
	INTEL_WIFI_GEN1_BA_TX_CONFIGURING = 3,
	INTEL_WIFI_GEN1_BA_TX_OPERATIONAL = 4,
	INTEL_WIFI_GEN1_BA_TX_STOPPING = 5
};

/*
 * The commands of a transmit session, in the order they are sent.
 *
 * START_STATION: a station modification that clears TID 0's bit of the
 * TIDs barred from aggregation (and names the station's queues).
 * START_QUEUE: the scheduler's setup of the data queue with the session's
 * window, sent only when the window is below INTEL_WIFI_GEN1_BA_WINDOW_MAX.
 * START_TABLE: the rate table with an aggregate limit of
 * min(63, window).  STOP_STATION: a station modification that sets TID 0's
 * barred bit again.  STOP_TABLE: the rate table with an aggregate limit of
 * 1.  The values are the step numbers the command table carries with each
 * command (INTEL_WIFI_CMDQ_FOLLOWUP_TX_SESSION_STEP).
 */
enum intel_wifi_gen1_ba_step {
	INTEL_WIFI_GEN1_BA_STEP_NONE = 0,
	INTEL_WIFI_GEN1_BA_STEP_START_STATION = 1,
	INTEL_WIFI_GEN1_BA_STEP_START_QUEUE = 2,
	INTEL_WIFI_GEN1_BA_STEP_START_TABLE = 3,
	INTEL_WIFI_GEN1_BA_STEP_STOP_STATION = 4,
	INTEL_WIFI_GEN1_BA_STEP_STOP_TABLE = 5
};

/*
 * What the caller does after an entry point returned.
 *
 * report is 0 or the enum wlan_ba_report to give the common layer for the
 * session (wlan_station_report_tx_ba() for a transmit session, with
 * report_ssn and report_error; for a receive session only report_error is
 * used, with wlan_station_report_rx_ba()).  send_step is the transmit
 * command to send now (INTEL_WIFI_GEN1_BA_STEP_*, 0 for none); rx_send is
 * the receive command to send now (0 none, 1 open the session of rx_tid
 * with rx_ssn and rx_window, 2 close the session of rx_tid).  recovery is 1
 * when the firmware no longer follows the driver and the epoch must be
 * reset.  The caller zeroes the record before each call; an entry point
 * that fails leaves it zero.
 */
struct intel_wifi_gen1_ba_output {
	int report_error;
	uint16_t report_ssn;
	uint16_t rx_ssn;
	uint16_t rx_window;
	uint8_t report;
	uint8_t send_step;
	uint8_t rx_send;
	uint8_t rx_tid;
	uint8_t recovery;
	uint8_t reserved[3];
};

/*
 * The transmit session of TID 0 of one connection.
 *
 * generation is the connection the session belongs to (0 while idle).
 * state is an enum intel_wifi_gen1_ba_tx_state and pending_step the
 * command whose answer is awaited (0 when none).  ssn is the start sequence
 * number reported, window the window the common layer gave (1-64).
 * deadline_ms is when a draining queue gives up, or when a queue being
 * stopped has stood still too long.  failed says a stop came from a failed
 * start, so its end is reported as FAILED (EIO) and not as STOPPED.  An
 * instance lives in the controller and is reset at the end of every
 * connection.
 */
struct intel_wifi_gen1_ba_tx {
	uint64_t generation;
	uint64_t deadline_ms;
	uint16_t ssn;
	uint16_t window;
	uint8_t state;
	uint8_t pending_step;
	uint8_t failed;
	uint8_t reserved;
};

/*
 * Where the receive session of one TID stands: IDLE, OPENING (the open
 * command is on its way), OPEN, CLOSING (the close command, or an open
 * command that will be followed by a close, is on its way), and
 * CLOSING_REOPEN (closing, and a new session of the same TID is to be
 * opened once the close is answered).
 */
enum intel_wifi_gen1_ba_rx_state {
	INTEL_WIFI_GEN1_BA_RX_IDLE = 0,
	INTEL_WIFI_GEN1_BA_RX_OPENING = 1,
	INTEL_WIFI_GEN1_BA_RX_OPEN = 2,
	INTEL_WIFI_GEN1_BA_RX_CLOSING = 3,
	INTEL_WIFI_GEN1_BA_RX_CLOSING_REOPEN = 4
};

/*
 * The receive sessions of one connection, one per TID 0-7.
 *
 * state[tid] is an enum intel_wifi_gen1_ba_rx_state.  ssn and window are
 * those of the session being opened (or to be opened after a close).
 * close_after_open[tid] says a stop came while the open command was on its
 * way.  generation is the connection (0 while every TID is idle).
 */
struct intel_wifi_gen1_ba_rx {
	uint64_t generation;
	uint16_t ssn[INTEL_WIFI_GEN1_BA_RX_TIDS];
	uint16_t window[INTEL_WIFI_GEN1_BA_RX_TIDS];
	uint8_t state[INTEL_WIFI_GEN1_BA_RX_TIDS];
	uint8_t close_after_open[INTEL_WIFI_GEN1_BA_RX_TIDS];
};

/*
 * Returns a transmit session to IDLE with every field zero.  tx may be
 * NULL (nothing happens).  Called at the end of a connection or an epoch;
 * reports nothing (the common layer cleans up its own side).
 */
void
drv_intel_wifi_gen1_ba_tx_reset(
	struct intel_wifi_gen1_ba_tx *tx);

/*
 * Starts a transmit session of TID 0: the TID's frames are held back until
 * its queue is empty.
 *
 * Input: generation, the connection (nonzero); tid, which must be 0;
 * now_ms, the time.  Precondition: the session is IDLE.
 * Output: on OK the state is DRAINING, generation is set and deadline_ms is
 * now_ms + INTEL_WIFI_GEN1_BA_DRAIN_MS.  On an error nothing changes.
 * Errors: INVALID for a NULL tx, generation 0 or a tid other than 0; BUSY
 * when the session is not IDLE.
 */
int
drv_intel_wifi_gen1_ba_tx_prepare(
	struct intel_wifi_gen1_ba_tx *tx,
	uint64_t generation,
	uint8_t tid,
	uint64_t now_ms);

/*
 * Lets the firmware aggregate TID 0 with the window the access point
 * accepted.
 *
 * Input: generation; window, 1 or more (values above
 * INTEL_WIFI_GEN1_BA_WINDOW_MAX are taken as that maximum).
 * Precondition: PREPARED.  Output on OK: the state is CONFIGURING, window
 * is kept, out->send_step is START_STATION and pending_step the same.
 * Errors: INVALID for NULL arguments or a window of 0; STALE for another
 * generation; BUSY in any state but PREPARED.
 */
int
drv_intel_wifi_gen1_ba_tx_operational(
	struct intel_wifi_gen1_ba_tx *tx,
	uint64_t generation,
	uint16_t window,
	uint64_t now_ms,
	struct intel_wifi_gen1_ba_output *out);

/*
 * Takes the transmit session of TID 0 down.
 *
 * IDLE: nothing happens, OK (no report).  DRAINING or PREPARED: back to
 * IDLE at once with out->report STOPPED (nothing was sent to the
 * firmware).  CONFIGURING or OPERATIONAL: the state becomes STOPPING with
 * deadline_ms = now_ms + INTEL_WIFI_GEN1_BA_DRAIN_MS; the stop commands
 * start from tx_poll once the queue is empty and no command is awaited.
 * STOPPING: nothing changes, OK.
 * Errors: INVALID for NULL arguments; STALE for another generation (when
 * the session is not IDLE).
 */
int
drv_intel_wifi_gen1_ba_tx_stop(
	struct intel_wifi_gen1_ba_tx *tx,
	uint64_t generation,
	uint64_t now_ms,
	struct intel_wifi_gen1_ba_output *out);

/*
 * Advances a session with the state of TID 0's queue; called from the
 * driver's poll.
 *
 * queue_empty says the data queue holds no frame, next_sequence is the
 * sequence number its next frame gets (0-4095), progressed says a frame
 * of the queue was retired since the previous call.
 * DRAINING: with queue_empty, ssn = next_sequence, the state is PREPARED
 * and out->report is PREPARED with report_ssn = ssn; else, at or after
 * deadline_ms, the state is IDLE and out->report FAILED with report_error
 * ETIMEDOUT.  STOPPING: progressed moves deadline_ms to now_ms +
 * INTEL_WIFI_GEN1_BA_DRAIN_MS; with queue_empty and no pending command,
 * out->send_step is STOP_STATION (pending_step the same); else, at or after
 * deadline_ms, out->recovery is 1.  Other states: nothing.
 * Errors: INVALID for NULL arguments or a next_sequence above 4095.
 */
int
drv_intel_wifi_gen1_ba_tx_poll(
	struct intel_wifi_gen1_ba_tx *tx,
	int queue_empty,
	uint16_t next_sequence,
	int progressed,
	uint64_t now_ms,
	struct intel_wifi_gen1_ba_output *out);

/*
 * Takes the answer of a transmit session's command.
 *
 * Input: generation; step, the step the command table carried; success, 1
 * when the firmware accepted the command.  An answer whose generation or
 * step is not the session's pending one changes nothing (STALE).
 * CONFIGURING, success: START_STATION is followed by START_QUEUE when the
 * window is below INTEL_WIFI_GEN1_BA_WINDOW_MAX, else by START_TABLE;
 * START_QUEUE by START_TABLE; START_TABLE ends the start: OPERATIONAL and
 * out->report OPERATIONAL with report_ssn = ssn.  CONFIGURING, failure:
 * failed is set and the state becomes STOPPING (deadline as tx_stop).
 * STOPPING with a start step answered (a stop came while the start ran):
 * the pending command is cleared, nothing is sent (tx_poll starts the stop
 * commands); a failed start step also sets failed.  STOPPING, success:
 * STOP_STATION is followed by STOP_TABLE; STOP_TABLE ends the stop: IDLE
 * and out->report STOPPED, or FAILED with report_error EIO when failed was
 * set.  STOPPING, failure of a stop step: out->recovery is 1.
 * Errors: INVALID for NULL arguments, a step out of range or success above
 * 1; STALE as above.
 */
int
drv_intel_wifi_gen1_ba_tx_answer(
	struct intel_wifi_gen1_ba_tx *tx,
	uint64_t generation,
	uint8_t step,
	int success,
	uint64_t now_ms,
	struct intel_wifi_gen1_ba_output *out);

/*
 * Reports whether TID 0's frames must be held back (the caller refuses them
 * with ENOBUFS): 1 in DRAINING, PREPARED, CONFIGURING and STOPPING, 0 in
 * IDLE and OPERATIONAL and for a NULL tx.
 */
int
drv_intel_wifi_gen1_ba_tx_blocked(
	const struct intel_wifi_gen1_ba_tx *tx);

/*
 * Returns every receive session to IDLE with every field zero.  rx may be
 * NULL.  Called at the end of a connection or an epoch; sends nothing (the
 * station's removal removes the firmware's sessions) and reports nothing.
 */
void
drv_intel_wifi_gen1_ba_rx_reset(
	struct intel_wifi_gen1_ba_rx *rx);

/*
 * Opens the receive session of a TID the access point asked for.
 *
 * Input: generation (nonzero), tid 0-7, ssn 0-4095, window 1-64.
 * IDLE: OPENING, out->rx_send 1 with the TID, ssn and window.  CLOSING:
 * CLOSING_REOPEN with ssn and window kept, nothing sent now (the open is
 * sent when the close is answered).  The first session of a connection
 * sets generation; a session of another generation while any TID is not
 * IDLE is STALE.
 * Errors: INVALID for NULL arguments or values out of range; BUSY in
 * OPENING, OPEN and CLOSING_REOPEN; STALE as above.
 */
int
drv_intel_wifi_gen1_ba_rx_start(
	struct intel_wifi_gen1_ba_rx *rx,
	uint64_t generation,
	uint8_t tid,
	uint16_t ssn,
	uint16_t window,
	struct intel_wifi_gen1_ba_output *out);

/*
 * Closes the receive session of a TID.
 *
 * OPEN: CLOSING, out->rx_send 2.  OPENING: CLOSING with close_after_open
 * set (the close is sent when the open is answered).  CLOSING_REOPEN:
 * CLOSING (the reopen is dropped).  IDLE and CLOSING: nothing.  Never
 * reports.
 * Errors: INVALID for NULL arguments or a tid above 7; STALE for another
 * generation.
 */
int
drv_intel_wifi_gen1_ba_rx_stop(
	struct intel_wifi_gen1_ba_rx *rx,
	uint64_t generation,
	uint8_t tid,
	struct intel_wifi_gen1_ba_output *out);

/*
 * Takes the answer of a receive session's command.
 *
 * opened is 1 for the answer of an open command, 0 for a close command;
 * success is 1 when the firmware accepted it.
 * OPENING, open answered: success → OPEN and out->report 1 with
 * report_error 0; failure → IDLE and out->report 1 with report_error EIO.
 * CLOSING with close_after_open, open answered: success → out->rx_send 2
 * (stay CLOSING, close_after_open cleared); failure → IDLE.  No report.
 * CLOSING, close answered: IDLE (a failure is only the caller's log).
 * CLOSING_REOPEN, close answered: OPENING and out->rx_send 1 with the kept
 * ssn and window.  CLOSING_REOPEN with close_after_open set (a stop and
 * then a new request came while the open was on its way), open answered:
 * success → out->rx_send 2, close_after_open cleared, stay CLOSING_REOPEN;
 * failure → OPENING with out->rx_send 1 and the kept ssn and window,
 * close_after_open cleared, no report.  close_after_open is nonzero only in
 * CLOSING and CLOSING_REOPEN, and a close answer to a TID with it set is
 * STALE.  Any other answer changes nothing (STALE).
 * Errors: INVALID for NULL arguments, a tid above 7, opened or success
 * above 1; STALE as above and for another generation.
 */
int
drv_intel_wifi_gen1_ba_rx_answer(
	struct intel_wifi_gen1_ba_rx *rx,
	uint64_t generation,
	uint8_t tid,
	int opened,
	int success,
	struct intel_wifi_gen1_ba_output *out);

#endif
