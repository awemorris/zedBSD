/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The receive reorder buffer of a block-ack session.
 *
 * Only frames that passed every check of the receive path except the replay
 * check enter the buffer, so a forged frame cannot move the window.  The
 * replay check runs when a frame leaves, in delivery order.
 *
 * The host way follows the receive reordering rules of 802.11: a frame older
 * than the window is dropped, a frame beyond the window moves the window
 * forward and releases what falls out of it, and whenever the head is
 * present the run of consecutive frames from the head is released.  A gap at
 * the head that stays open for 100 ms is skipped.
 *
 * The firmware way trusts the firmware's next expected sequence number:
 * with nothing held, a frame before it or at the head is delivered at once;
 * otherwise the frame is held and everything before the announced number is
 * released.  Frames the firmware marked old, and duplicates, are dropped.
 * The firmware's own timer releases gaps through a release notification;
 * the buffer only adds a 500 ms safety net for a notification that never
 * comes.
 *
 * Flushing releases everything in order (the session ended, or the pairwise
 * key is about to change, so the old frames go out under the old replay
 * state).  Closing discards everything (the connection ended).
 */

#include "kern/net/wifi/wlan-reorder.h"
#include <kern/kcrt.h>

#include <uapi/errno.h>

/* Marks a parameter the body does not read. */
#define UNUSED_PARAMETER(parameter) ((void)(parameter))

/*
 * Empties a buffer and leaves it closed.
 */
void
wlan_reorder_init(
	struct wlan_reorder_buffer *buffer,
	uint8_t tid)
{
	UNUSED_PARAMETER(buffer);
	UNUSED_PARAMETER(tid);

	/* Not written yet: leaves the buffer as it is. */
}

/*
 * Opens an empty buffer at the session's starting sequence number.
 *
 * Reports EBUSY when the buffer is already open and EINVAL for a window of
 * 0 or above WLAN_REORDER_WINDOW_MAX or a sequence number out of range.
 */
int
wlan_reorder_open(
	struct wlan_reorder_buffer *buffer,
	enum wlan_reorder_kind kind,
	uint16_t start_sequence,
	uint16_t window,
	uint64_t now_ms)
{
	UNUSED_PARAMETER(buffer);
	UNUSED_PARAMETER(kind);
	UNUSED_PARAMETER(start_sequence);
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(now_ms);

	/* Not written yet: refuses the request. */
	return ENOSYS;
}

/*
 * Places one received frame in a buffer.
 *
 * Reports in verdict whether the frame was released (it is in output, in
 * its place among the other released frames), held, dropped (the caller
 * frees it) or bypassed (the buffer is closed or the firmware put the frame
 * in no session; the caller delivers it directly).
 */
int
wlan_reorder_insert(
	struct wlan_reorder_buffer *buffer,
	const struct wlan_reorder_frame *frame,
	uint64_t now_ms,
	struct wlan_reorder_output *output,
	enum wlan_reorder_verdict *verdict)
{
	UNUSED_PARAMETER(buffer);
	UNUSED_PARAMETER(frame);
	UNUSED_PARAMETER(now_ms);
	UNUSED_PARAMETER(output);
	UNUSED_PARAMETER(verdict);

	/* Not written yet: refuses the request. */
	return ENOSYS;
}

/*
 * Releases every frame before a sequence number and moves the head there.
 *
 * Serves the firmware's release notifications and a block-ack request's
 * starting sequence number.  A number at or before the head releases
 * nothing.
 */
int
wlan_reorder_release_to(
	struct wlan_reorder_buffer *buffer,
	uint16_t next_sequence,
	uint64_t now_ms,
	struct wlan_reorder_output *output)
{
	UNUSED_PARAMETER(buffer);
	UNUSED_PARAMETER(next_sequence);
	UNUSED_PARAMETER(now_ms);
	UNUSED_PARAMETER(output);

	/* Not written yet: refuses the request. */
	return ENOSYS;
}

/*
 * Skips a gap that has held frames back past its time limit.
 *
 * The host way skips the head gap after WLAN_REORDER_TIMEOUT_MS and releases
 * the run behind it; the firmware way releases everything after
 * WLAN_REORDER_FIRMWARE_GUARD_MS without a release.  Releases nothing
 * before the deadline.
 */
int
wlan_reorder_timeout(
	struct wlan_reorder_buffer *buffer,
	uint64_t now_ms,
	struct wlan_reorder_output *output)
{
	UNUSED_PARAMETER(buffer);
	UNUSED_PARAMETER(now_ms);
	UNUSED_PARAMETER(output);

	/* Not written yet: refuses the request. */
	return ENOSYS;
}

/*
 * Reports when a buffer next needs wlan_reorder_timeout(), or 0 for never.
 */
uint64_t
wlan_reorder_deadline(
	const struct wlan_reorder_buffer *buffer)
{
	UNUSED_PARAMETER(buffer);

	/* Not written yet: no deadline. */
	return 0;
}

/*
 * Skips the head gap at once and releases the run behind it.
 *
 * The station calls it on the buffer with the oldest head when it holds
 * more than WLAN_REORDER_STATION_HELD_MAX frames.
 */
int
wlan_reorder_advance(
	struct wlan_reorder_buffer *buffer,
	uint64_t now_ms,
	struct wlan_reorder_output *output)
{
	UNUSED_PARAMETER(buffer);
	UNUSED_PARAMETER(now_ms);
	UNUSED_PARAMETER(output);

	/* Not written yet: refuses the request. */
	return ENOSYS;
}

/*
 * Releases every held frame in order and closes the buffer.
 */
int
wlan_reorder_flush(
	struct wlan_reorder_buffer *buffer,
	struct wlan_reorder_output *output)
{
	UNUSED_PARAMETER(buffer);
	UNUSED_PARAMETER(output);

	/* Not written yet: refuses the request. */
	return ENOSYS;
}

/*
 * Gives every held frame back for freeing and closes the buffer.
 */
int
wlan_reorder_close(
	struct wlan_reorder_buffer *buffer,
	struct wlan_reorder_output *output)
{
	UNUSED_PARAMETER(buffer);
	UNUSED_PARAMETER(output);

	/* Not written yet: refuses the request. */
	return ENOSYS;
}
