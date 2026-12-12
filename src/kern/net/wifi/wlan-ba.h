/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Block-ack sessions of the station: the ADDBA and DELBA action frames and
 * the two session state machines.
 *
 * The codec builds and parses the Block Ack action frames.  The state
 * machines take one event at a time (a received frame, a driver report, the
 * clock, the end of the connection) and answer with the actions the station
 * must carry out (frames to send, driver requests to make, reorder buffers
 * to open or close).  Neither part takes a lock, reads a clock or allocates;
 * the station owns every session and calls them under its control gate.
 */

#ifndef KERN_KERN_NET_WLAN_BA_H
#define KERN_KERN_NET_WLAN_BA_H

#include <stddef.h>
#include <stdint.h>

#include <kern/net/wlan-link.h>

/*
 * The Block Ack action frames.
 *
 * Category 3 (Block Ack) with action 0 (ADDBA Request), 1 (ADDBA Response)
 * or 2 (DELBA).  The bodies after the 24-byte management header are 9, 9
 * and 6 bytes.  The Block Ack Parameter Set holds A-MSDU permitted in bit 0,
 * immediate block ack in bit 1, the TID in bits 2-5 and the buffer size in
 * bits 6-15; the DELBA Parameter Set holds the initiator in bit 11 and the
 * TID in bits 12-15.  Status 37 declines a request.
 *
 * Values referenced: IEEE Std 802.11-2020, clause "Block Ack Action frame
 * details" (ADDBA Request, ADDBA Response and DELBA frame formats), the
 * Block Ack Parameter Set and DELBA Parameter Set fields, and the Status
 * codes table (REQUEST_DECLINED); section numbers unverified.
 */
#define WLAN_BA_CATEGORY 3U
#define WLAN_BA_ACTION_ADDBA_REQUEST 0U
#define WLAN_BA_ACTION_ADDBA_RESPONSE 1U
#define WLAN_BA_ACTION_DELBA 2U
#define WLAN_BA_ADDBA_REQUEST_BODY_LENGTH 9U
#define WLAN_BA_ADDBA_RESPONSE_BODY_LENGTH 9U
#define WLAN_BA_DELBA_BODY_LENGTH 6U
#define WLAN_BA_FRAME_HEADER_LENGTH 24U
#define WLAN_BA_FRAME_MAX (WLAN_BA_FRAME_HEADER_LENGTH + WLAN_BA_ADDBA_REQUEST_BODY_LENGTH)
#define WLAN_BA_STATUS_SUCCESS 0U
#define WLAN_BA_STATUS_REQUEST_DECLINED 37U

/*
 * The largest window of a session, in either direction.
 *
 * Value referenced: Linux 7.2 include/linux/ieee80211-ht.h
 * (IEEE80211_MAX_AMPDU_BUF_HT).
 */
#define WLAN_BA_WINDOW_MAX 64U

/*
 * The timing of a session this station starts.
 *
 * The access point has one second to answer an ADDBA request.  A session
 * that failed is tried again at most three times within a 15 second window,
 * and after that once every 15 seconds.
 *
 * Values referenced: Linux 7.2 net/mac80211/sta_info.h (ADDBA_RESP_INTERVAL,
 * HT_AGG_BURST_RETRIES, HT_AGG_RETRIES_PERIOD).
 */
#define WLAN_BA_RESPONSE_TIMEOUT_MS 1000U
#define WLAN_BA_RETRY_BURST 3U
#define WLAN_BA_RETRY_PERIOD_MS 15000U

/*
 * The time a driver has to answer a session request (prepare, operational,
 * start) before the session gives up on it.
 */
#define WLAN_BA_DRIVER_TIMEOUT_MS 1000U

/* The kinds of Block Ack action frame. */
enum wlan_ba_frame_kind {
	WLAN_BA_FRAME_ADDBA_REQUEST = 1,
	WLAN_BA_FRAME_ADDBA_RESPONSE = 2,
	WLAN_BA_FRAME_DELBA = 3
};

/*
 * One Block Ack action frame, field by field.
 *
 * The ADDBA fields serve the request and the response: start_sequence is
 * the request's starting sequence number (the response has none), status
 * the response's status (the request has none).  window is the buffer size
 * and timeout_tu the block-ack timeout in time units.  The DELBA fields are
 * initiator (1 when the sender started the session) and reason.  The
 * addresses are those of the management header: the receiver, the
 * transmitter and the BSSID.
 */
struct wlan_ba_frame {
	uint8_t kind;
	uint8_t dialog_token;
	uint8_t tid;
	uint8_t immediate;
	uint8_t amsdu;
	uint8_t initiator;
	uint16_t window;
	uint16_t timeout_tu;
	uint16_t start_sequence;
	uint16_t status;
	uint16_t reason;
	uint8_t receiver[6];
	uint8_t transmitter[6];
	uint8_t bssid[6];
};

/* Where a session this station starts stands. */
enum wlan_ba_tx_state {
	WLAN_BA_TX_IDLE = 0,
	WLAN_BA_TX_DRAINING = 1,
	WLAN_BA_TX_WAIT_RESPONSE = 2,
	WLAN_BA_TX_CONFIGURING = 3,
	WLAN_BA_TX_OPERATIONAL = 4,
	WLAN_BA_TX_BACKOFF = 5
};

/* Where a session the access point starts stands. */
enum wlan_ba_rx_state {
	WLAN_BA_RX_IDLE = 0,
	WLAN_BA_RX_STARTING = 1,
	WLAN_BA_RX_ACTIVE = 2
};

/* The things that move a session. */
enum wlan_ba_event_kind {
	WLAN_BA_EVENT_DATA_SENT = 1,
	WLAN_BA_EVENT_REPORT = 2,
	WLAN_BA_EVENT_FRAME = 3,
	WLAN_BA_EVENT_TIMER = 4,
	WLAN_BA_EVENT_END = 5
};

/*
 * One event given to a session.
 *
 * DATA_SENT: the station sent a QoS data frame of the session's TID on an
 * authorized link.  REPORT: the driver answered a request; report is an
 * enum wlan_ba_report (or, for a receive session, zero), error the
 * driver's error and sequence the starting sequence of a PREPARED report.
 * FRAME: an action frame of the session's TID arrived.  TIMER: the clock
 * passed the session's deadline.  END: the connection generation ended.
 * now_ms is the station's clock in milliseconds for every kind.  The event
 * carries no generation: the station gives a session only the reports and
 * frames of the generation the session belongs to, so a session never sees
 * a report of another one.
 */
struct wlan_ba_event {
	uint8_t kind;
	uint8_t report;
	uint16_t sequence;
	int error;
	uint64_t now_ms;
	struct wlan_ba_frame frame;
};

/*
 * What a session asks the station to do after one event.
 *
 * SEND_FRAME: send frame.  The driver requests carry the session's TID and,
 * where they take one, window.  REORDER_OPEN opens the TID's reorder buffer
 * at start_sequence with window; REORDER_FLUSH releases everything it holds
 * in order and closes it; REORDER_DISCARD drops everything it holds and
 * closes it.  Several actions may come from one event.  The station carries
 * out the teardown first (RX_STOP, TX_STOP, REORDER_FLUSH, REORDER_DISCARD),
 * then the setup (REORDER_OPEN, RX_START, TX_PREPARE, TX_OPERATIONAL), and
 * SEND_FRAME last: a second request for a TID with a session sets RX_STOP,
 * REORDER_FLUSH and RX_START together, and the old session must be gone
 * before the new one starts, which the order of the bits alone would not
 * give.  Stopping the TID's traffic while a session starts is the driver's
 * part of the prepare request, not an action here.
 */
#define WLAN_BA_DO_SEND_FRAME 0x00000001U
#define WLAN_BA_DO_TX_PREPARE 0x00000002U
#define WLAN_BA_DO_TX_OPERATIONAL 0x00000004U
#define WLAN_BA_DO_TX_STOP 0x00000008U
#define WLAN_BA_DO_RX_START 0x00000010U
#define WLAN_BA_DO_RX_STOP 0x00000020U
#define WLAN_BA_DO_REORDER_OPEN 0x00000040U
#define WLAN_BA_DO_REORDER_FLUSH 0x00000080U
#define WLAN_BA_DO_REORDER_DISCARD 0x00000100U

/* The actions one event produced, see WLAN_BA_DO_*. */
struct wlan_ba_actions {
	uint32_t flags;
	uint16_t window;
	uint16_t start_sequence;
	struct wlan_ba_frame frame;
};

/*
 * A block-ack session this station starts for one TID.
 *
 * deadline_ms is when the current wait (driver report, ADDBA response,
 * backoff) ends, zero when nothing waits.  The retry fields count the
 * attempts of the current retry window.  An instance lives in the station
 * for one connection generation and is reset at its end.
 */
struct wlan_ba_tx_session {
	uint64_t generation;
	uint64_t deadline_ms;
	uint64_t retry_window_start_ms;
	uint16_t start_sequence;
	uint16_t window;
	uint8_t state;
	uint8_t tid;
	uint8_t dialog_token;
	uint8_t retries_in_window;
	uint32_t attempts;
};

/*
 * A block-ack session the access point starts for one TID.
 *
 * request is the ADDBA request being answered (its dialog token, window,
 * timeout and starting sequence are echoed in the response).  window_max is
 * the radio's limit.  deadline_ms is when the wait for the driver ends, zero
 * when nothing waits.  An instance lives in the station for one connection
 * generation and is reset at its end.
 */
struct wlan_ba_rx_session {
	uint64_t generation;
	uint64_t deadline_ms;
	struct wlan_ba_frame request;
	uint16_t window;
	uint16_t window_max;
	uint8_t state;
	uint8_t tid;
	uint8_t reserved[2];
};

int
wlan_ba_frame_build(
	const struct wlan_ba_frame *frame,
	uint8_t *output,
	size_t capacity,
	size_t *length);

int
wlan_ba_frame_parse(
	const uint8_t *input,
	size_t length,
	struct wlan_ba_frame *frame);

void
wlan_ba_tx_init(
	struct wlan_ba_tx_session *session,
	uint8_t tid,
	uint64_t generation);

int
wlan_ba_tx_event(
	struct wlan_ba_tx_session *session,
	const struct wlan_ba_event *event,
	struct wlan_ba_actions *actions);

uint64_t
wlan_ba_tx_deadline(
	const struct wlan_ba_tx_session *session);

void
wlan_ba_rx_init(
	struct wlan_ba_rx_session *session,
	uint8_t tid,
	uint64_t generation,
	uint16_t window_max);

int
wlan_ba_rx_event(
	struct wlan_ba_rx_session *session,
	const struct wlan_ba_event *event,
	struct wlan_ba_actions *actions);

uint64_t
wlan_ba_rx_deadline(
	const struct wlan_ba_rx_session *session);

#endif
