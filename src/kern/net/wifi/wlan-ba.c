/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Block-ack sessions of the station.
 *
 * A session this station starts (transmit side) runs only on a radio whose
 * firmware leaves the ADDBA exchange to the host.  After the link is
 * authorized, the first QoS data frame of a TID asks the driver to prepare:
 * the driver stops the TID, waits for its queue to empty and reports the
 * starting sequence number.  The session then sends the ADDBA request, waits
 * one second for the response, asks the driver to make the TID operational
 * with the agreed window, and is operational when the driver says so.  A
 * failure at any step asks the driver to stop and backs off; the retry
 * schedule is three attempts within 15 seconds, then one every 15 seconds.
 * A DELBA from the access point ends the session the same way.
 *
 * A session the access point starts (receive side) asks the driver to
 * start receiving with the window the request allows (never above the
 * radio's limit), and answers the ADDBA request with success once the driver
 * reports, or declines it (status 37) on a driver failure, a missing report
 * within one second, a TID outside 0-7 or a delayed block-ack request.  A
 * second request for an active TID restarts the session; a DELBA ends it.
 * The reorder buffer opens with the response and is flushed when the session
 * ends, or discarded when the connection ends.
 *
 * Every driver request returns at once and its outcome arrives as a later
 * REPORT event, so no step ever waits under the station's control gate.
 * The end of the connection resets both machines without asking the driver
 * for anything: the driver cleans its own state up when the association is
 * cleared.
 */

#include "kern/net/wifi/wlan-ba.h"
#include <kern/kcrt.h>

#include <uapi/errno.h>

/* Marks a parameter the body does not read. */
#define UNUSED_PARAMETER(parameter) ((void)(parameter))

/*
 * Builds one Block Ack action frame, management header included.
 *
 * Reports EMSGSIZE when the output is too small and EINVAL for a field out
 * of range (a TID above 15, a window above the parameter field).
 */
int
wlan_ba_frame_build(
	const struct wlan_ba_frame *frame,
	uint8_t *output,
	size_t capacity,
	size_t *length)
{
	UNUSED_PARAMETER(frame);
	UNUSED_PARAMETER(output);
	UNUSED_PARAMETER(capacity);
	UNUSED_PARAMETER(length);

	/* Not written yet: refuses the request. */
	return ENOSYS;
}

/*
 * Parses one Block Ack action frame, management header included.
 *
 * Reports EPROTONOSUPPORT for an action frame of another category or an
 * unknown Block Ack action, and EINVAL for a body of the wrong length.
 */
int
wlan_ba_frame_parse(
	const uint8_t *input,
	size_t length,
	struct wlan_ba_frame *frame)
{
	UNUSED_PARAMETER(input);
	UNUSED_PARAMETER(length);
	UNUSED_PARAMETER(frame);

	/* Not written yet: refuses the request. */
	return ENOSYS;
}

/*
 * Resets a transmit session to idle for one connection generation.
 */
void
wlan_ba_tx_init(
	struct wlan_ba_tx_session *session,
	uint8_t tid,
	uint64_t generation)
{
	UNUSED_PARAMETER(session);
	UNUSED_PARAMETER(tid);
	UNUSED_PARAMETER(generation);

	/* Not written yet: leaves the session as it is. */
}

/*
 * Moves a transmit session by one event.
 *
 * Fills actions with what the station must do now (flags 0 when nothing).
 * Reports ESTALE for a report of another generation and EINVAL for an event
 * the session cannot take in its state; the session is unchanged then.
 */
int
wlan_ba_tx_event(
	struct wlan_ba_tx_session *session,
	const struct wlan_ba_event *event,
	struct wlan_ba_actions *actions)
{
	UNUSED_PARAMETER(session);
	UNUSED_PARAMETER(event);
	UNUSED_PARAMETER(actions);

	/* Not written yet: refuses the request. */
	return ENOSYS;
}

/*
 * Reports when a transmit session next needs a TIMER event, or 0 for never.
 */
uint64_t
wlan_ba_tx_deadline(
	const struct wlan_ba_tx_session *session)
{
	UNUSED_PARAMETER(session);

	/* Not written yet: no deadline. */
	return 0;
}

/*
 * Resets a receive session to idle for one connection generation.
 */
void
wlan_ba_rx_init(
	struct wlan_ba_rx_session *session,
	uint8_t tid,
	uint64_t generation,
	uint16_t window_max)
{
	UNUSED_PARAMETER(session);
	UNUSED_PARAMETER(tid);
	UNUSED_PARAMETER(generation);
	UNUSED_PARAMETER(window_max);

	/* Not written yet: leaves the session as it is. */
}

/*
 * Moves a receive session by one event.
 *
 * Fills actions with what the station must do now (flags 0 when nothing).
 * Reports ESTALE for a report of another generation and EINVAL for an event
 * the session cannot take in its state; the session is unchanged then.
 */
int
wlan_ba_rx_event(
	struct wlan_ba_rx_session *session,
	const struct wlan_ba_event *event,
	struct wlan_ba_actions *actions)
{
	UNUSED_PARAMETER(session);
	UNUSED_PARAMETER(event);
	UNUSED_PARAMETER(actions);

	/* Not written yet: refuses the request. */
	return ENOSYS;
}

/*
 * Reports when a receive session next needs a TIMER event, or 0 for never.
 */
uint64_t
wlan_ba_rx_deadline(
	const struct wlan_ba_rx_session *session)
{
	UNUSED_PARAMETER(session);

	/* Not written yet: no deadline. */
	return 0;
}
