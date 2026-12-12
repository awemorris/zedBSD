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

/*
 * Where a frame of a given sequence number sits in the buffer.
 *
 * A frame sits in slot (sequence mod WLAN_REORDER_WINDOW_MAX), not in
 * (sequence mod window).  The sequence numbers wrap at 4096, and 64 divides
 * 4096 evenly, so any 64 consecutive numbers (even across the wrap) land in
 * 64 different slots.  A window that does not divide 4096 (48, say) would
 * put two live frames of a wrapping range in one slot.
 */
#define REORDER_SLOT_COUNT WLAN_REORDER_WINDOW_MAX

/*
 * The half of the sequence space that counts as "before".
 *
 * Sequence a is before sequence b when b is 1 to 2047 ahead of a, modulo
 * 4096; a difference of 0 is the same number and of 2048 or more is "after".
 *
 * Procedure referenced: IEEE Std 802.11-2020, clause "Receive reordering
 * buffer control operation" (section number unverified), which compares
 * sequence numbers in half of the modulo-4096 space.
 */
#define REORDER_HALF_SPACE 2047U

static int reorder_before(uint16_t first, uint16_t second);
static uint16_t reorder_add(uint16_t sequence, uint32_t count);
static uint64_t reorder_add_ms(uint64_t base_ms, uint64_t interval_ms);
static void reorder_start_output(struct wlan_reorder_output *output);
static void reorder_take(struct wlan_reorder_buffer *buffer, uint16_t sequence, struct wlan_reorder_output *output);
static void reorder_release_before(struct wlan_reorder_buffer *buffer, uint16_t next_sequence, struct wlan_reorder_output *output);
static void reorder_release_run(struct wlan_reorder_buffer *buffer, struct wlan_reorder_output *output);
static void reorder_release_all(struct wlan_reorder_buffer *buffer, struct wlan_reorder_output *output);
static int reorder_first_held(const struct wlan_reorder_buffer *buffer, uint16_t *sequence);
static void reorder_wait_from_nearest(struct wlan_reorder_buffer *buffer);
static void reorder_place(struct wlan_reorder_buffer *buffer, const struct wlan_reorder_frame *frame);
static void reorder_close_buffer(struct wlan_reorder_buffer *buffer);
static void reorder_insert_host(struct wlan_reorder_buffer *buffer, const struct wlan_reorder_frame *frame, struct wlan_reorder_output *output, enum wlan_reorder_verdict *verdict);
static int reorder_insert_firmware(struct wlan_reorder_buffer *buffer, const struct wlan_reorder_frame *frame, uint64_t now_ms, struct wlan_reorder_output *output, enum wlan_reorder_verdict *verdict);

/*
 * Empties a buffer and leaves it closed.
 */
void
wlan_reorder_init(
	struct wlan_reorder_buffer *buffer,
	uint8_t tid)
{
	/* Ignores a missing buffer. */
	if (buffer == NULL)
		return;

	/* Clears every slot and counter, names the TID and leaves the buffer closed. */
	kern_memset(buffer, 0, sizeof(*buffer));
	buffer->tid = tid;
}

/*
 * Opens an empty buffer at the session's starting sequence number.
 *
 * Reports EBUSY when the buffer is already open and EINVAL for a missing
 * buffer, a kind other than the two ways, a window of 0 or above
 * WLAN_REORDER_WINDOW_MAX or a sequence number above 4095.
 */
int
wlan_reorder_open(
	struct wlan_reorder_buffer *buffer,
	enum wlan_reorder_kind kind,
	uint16_t start_sequence,
	uint16_t window,
	uint64_t now_ms)
{
	/* Refuses a missing buffer. */
	if (buffer == NULL)
		return EINVAL;

	/* Refuses to reopen a buffer that is open. */
	if (buffer->open != 0U)
		return EBUSY;

	/* Refuses a way that does not exist. */
	if (kind != WLAN_REORDER_HOST_TIMER && kind != WLAN_REORDER_FIRMWARE_NEXT)
		return EINVAL;

	/* Refuses a window the slots cannot hold. */
	if (window == 0U || window > WLAN_REORDER_WINDOW_MAX)
		return EINVAL;

	/* Refuses a starting sequence number outside the 12 bits. */
	if (start_sequence >= WLAN_REORDER_SEQUENCE_MODULO)
		return EINVAL;

	/* Starts an empty buffer whose head is the session's starting sequence number. */
	kern_memset(buffer->held, 0, sizeof(buffer->held));
	buffer->held_count = 0U;
	buffer->head = start_sequence;
	buffer->window = window;
	buffer->kind = (uint8_t)kind;
	buffer->head_wait_ms = now_ms;
	buffer->open = 1U;

	/* Succeeded: the buffer is open. */
	return 0;
}

/*
 * Places one received frame in a buffer.
 *
 * Reports in verdict whether the frame was released (it is in output, in
 * its place among the other released frames), held, dropped (the caller
 * frees it) or bypassed (the buffer is closed or the firmware put the frame
 * in no session; the caller delivers it directly).  Reports EINVAL for a
 * missing argument, a sequence number above 4095 or, for the firmware way,
 * a next sequence number above 4095; verdict is untouched then.
 */
int
wlan_reorder_insert(
	struct wlan_reorder_buffer *buffer,
	const struct wlan_reorder_frame *frame,
	uint64_t now_ms,
	struct wlan_reorder_output *output,
	enum wlan_reorder_verdict *verdict)
{
	int error;

	/* Refuses a missing output, after which nothing can be reported. */
	if (output == NULL)
		return EINVAL;

	/* Starts with nothing to give back. */
	reorder_start_output(output);

	/* Refuses the other missing arguments. */
	if (buffer == NULL || frame == NULL || verdict == NULL)
		return EINVAL;

	/* Lets a frame through untouched when no session has a buffer open. */
	if (buffer->open == 0U) {
		*verdict = WLAN_REORDER_BYPASS;
		return 0;
	}

	/* Lets a frame the firmware put in no session through untouched. */
	if (buffer->kind == WLAN_REORDER_FIRMWARE_NEXT && frame->firmware_valid == 0U) {
		*verdict = WLAN_REORDER_BYPASS;
		return 0;
	}

	/* Refuses a sequence number outside the 12 bits. */
	if (frame->sequence >= WLAN_REORDER_SEQUENCE_MODULO)
		return EINVAL;

	/* Orders the frame by the way this buffer is released. */
	if (buffer->kind == WLAN_REORDER_HOST_TIMER) {
		reorder_insert_host(buffer, frame, output, verdict);
		error = 0;
	} else {
		error = reorder_insert_firmware(buffer, frame, now_ms, output, verdict);
	}

	/* Reports a refused frame. */
	if (error != 0)
		return error;

	/* Succeeded: the verdict says what became of the frame. */
	return 0;
}

/*
 * Releases every frame before a sequence number and moves the head there.
 *
 * Serves the firmware's release notifications and a block-ack request's
 * starting sequence number.  A number at or before the head releases
 * nothing.  In the host way, the run of frames that then starts at the head
 * is released too.  Reports EINVAL for a missing argument, a closed buffer
 * or a sequence number above 4095.
 */
int
wlan_reorder_release_to(
	struct wlan_reorder_buffer *buffer,
	uint16_t next_sequence,
	uint64_t now_ms,
	struct wlan_reorder_output *output)
{
	/* Refuses a missing output, after which nothing can be reported. */
	if (output == NULL)
		return EINVAL;

	/* Starts with nothing to give back. */
	reorder_start_output(output);

	/* Refuses a missing buffer and a buffer nothing is open on. */
	if (buffer == NULL || buffer->open == 0U)
		return EINVAL;

	/* Refuses a sequence number outside the 12 bits. */
	if (next_sequence >= WLAN_REORDER_SEQUENCE_MODULO)
		return EINVAL;

	/* Releases nothing for a number the head has already passed. */
	if (reorder_before(buffer->head, next_sequence) == 0)
		return 0;

	/* Releases what is held before the number and moves the head to it. */
	reorder_release_before(buffer, next_sequence, output);

	/* Restarts the firmware way's silence timer: the firmware just released. */
	if (buffer->kind == WLAN_REORDER_FIRMWARE_NEXT) {
		buffer->head_wait_ms = now_ms;
		return 0;
	}

	/* Releases the run now at the head, which the host way never leaves held. */
	reorder_release_run(buffer, output);

	/* Times the next gap from the oldest frame still held. */
	if (buffer->held_count != 0U)
		reorder_wait_from_nearest(buffer);

	/* Succeeded: the frames released are in output. */
	return 0;
}

/*
 * Skips a gap that has held frames back past its time limit.
 *
 * The host way skips the head gap after WLAN_REORDER_TIMEOUT_MS and releases
 * the run behind it, repeating while the next gap is also late; the
 * firmware way releases everything after WLAN_REORDER_FIRMWARE_GUARD_MS
 * without a release.  Releases nothing before the deadline, from a closed
 * buffer or from an empty one.  Reports EINVAL for a missing argument.
 */
int
wlan_reorder_timeout(
	struct wlan_reorder_buffer *buffer,
	uint64_t now_ms,
	struct wlan_reorder_output *output)
{
	uint64_t deadline_ms;
	uint16_t first;
	int found;

	/* Refuses a missing output, after which nothing can be reported. */
	if (output == NULL)
		return EINVAL;

	/* Starts with nothing to give back. */
	reorder_start_output(output);

	/* Refuses a missing buffer. */
	if (buffer == NULL)
		return EINVAL;

	/* Has nothing to do for a buffer that is closed or holds nothing. */
	if (buffer->open == 0U || buffer->held_count == 0U)
		return 0;

	/* Releases everything held once the firmware has been silent for too long. */
	if (buffer->kind == WLAN_REORDER_FIRMWARE_NEXT) {
		deadline_ms = reorder_add_ms(buffer->head_wait_ms, WLAN_REORDER_FIRMWARE_GUARD_MS);

		/* Waits until the silence limit has passed. */
		if (now_ms < deadline_ms)
			return 0;
		reorder_release_all(buffer, output);
		buffer->head_wait_ms = now_ms;
		return 0;
	}

	/* Skips each head gap that has been open too long, releasing the run behind it. */
	while (buffer->held_count != 0U) {
		deadline_ms = reorder_add_ms(buffer->head_wait_ms, WLAN_REORDER_TIMEOUT_MS);

		/* Waits until the gap has been open for its limit. */
		if (now_ms < deadline_ms)
			break;

		/* Moves the head to the first frame held, which ends the gap. */
		found = reorder_first_held(buffer, &first);

		/* Stops when nothing is held any more. */
		if (found == 0)
			break;
		buffer->head = first;
		reorder_release_run(buffer, output);

		/* Times the next gap from the frame that waited longest behind it. */
		if (buffer->held_count != 0U)
			reorder_wait_from_nearest(buffer);
	}

	/* Succeeded: the frames released are in output. */
	return 0;
}

/*
 * Reports when a buffer next needs wlan_reorder_timeout(), or 0 for never.
 */
uint64_t
wlan_reorder_deadline(
	const struct wlan_reorder_buffer *buffer)
{
	uint64_t interval_ms;

	/* Reports no deadline for a missing, closed or empty buffer. */
	if (buffer == NULL || buffer->open == 0U || buffer->held_count == 0U)
		return 0;

	/* Picks the way's limit: the host's gap time or the firmware's silence time. */
	interval_ms = WLAN_REORDER_TIMEOUT_MS;
	if (buffer->kind == WLAN_REORDER_FIRMWARE_NEXT)
		interval_ms = WLAN_REORDER_FIRMWARE_GUARD_MS;

	/* Reports the time the wait that began at head_wait_ms ends. */
	return reorder_add_ms(buffer->head_wait_ms, interval_ms);
}

/*
 * Skips the head gap at once and releases the run behind it.
 *
 * The station calls it on the buffer with the oldest head when it holds
 * more than WLAN_REORDER_STATION_HELD_MAX frames.  Releases nothing from a
 * buffer that holds nothing.  Reports EINVAL for a missing argument.
 */
int
wlan_reorder_advance(
	struct wlan_reorder_buffer *buffer,
	uint64_t now_ms,
	struct wlan_reorder_output *output)
{
	uint16_t first;
	int found;

	/* Refuses a missing output, after which nothing can be reported. */
	if (output == NULL)
		return EINVAL;

	/* Starts with nothing to give back. */
	reorder_start_output(output);

	/* Refuses a missing buffer. */
	if (buffer == NULL)
		return EINVAL;

	/* Has nothing to do for a buffer that is closed or holds nothing. */
	if (buffer->open == 0U || buffer->held_count == 0U)
		return 0;

	/* Moves the head to the first frame held and releases the run that starts there. */
	found = reorder_first_held(buffer, &first);
	if (found == 0)
		return 0;
	buffer->head = first;
	reorder_release_run(buffer, output);

	/* Times what is left from now (the firmware way) or from its oldest frame (the host way). */
	if (buffer->kind == WLAN_REORDER_FIRMWARE_NEXT)
		buffer->head_wait_ms = now_ms;
	else if (buffer->held_count != 0U)
		reorder_wait_from_nearest(buffer);

	/* Succeeded: the frames released are in output. */
	return 0;
}

/*
 * Releases every held frame in order and closes the buffer.
 *
 * A buffer that is already closed releases nothing.  Reports EINVAL for a
 * missing argument.
 */
int
wlan_reorder_flush(
	struct wlan_reorder_buffer *buffer,
	struct wlan_reorder_output *output)
{
	/* Refuses a missing output, after which nothing can be reported. */
	if (output == NULL)
		return EINVAL;

	/* Starts with nothing to give back. */
	reorder_start_output(output);

	/* Refuses a missing buffer. */
	if (buffer == NULL)
		return EINVAL;

	/* Has nothing to do for a buffer that is already closed. */
	if (buffer->open == 0U)
		return 0;

	/* Gives every held frame back to be delivered, then closes the buffer. */
	reorder_release_all(buffer, output);
	reorder_close_buffer(buffer);

	/* Succeeded: the frames are in output, to be delivered. */
	return 0;
}

/*
 * Gives every held frame back for freeing and closes the buffer.
 *
 * A buffer that is already closed gives nothing back.  Reports EINVAL for a
 * missing argument.
 */
int
wlan_reorder_close(
	struct wlan_reorder_buffer *buffer,
	struct wlan_reorder_output *output)
{
	/* Refuses a missing output, after which nothing can be reported. */
	if (output == NULL)
		return EINVAL;

	/* Starts with nothing to give back. */
	reorder_start_output(output);

	/* Refuses a missing buffer. */
	if (buffer == NULL)
		return EINVAL;

	/* Has nothing to do for a buffer that is already closed. */
	if (buffer->open == 0U)
		return 0;

	/* Gives every held frame back to be freed, then closes the buffer. */
	reorder_release_all(buffer, output);
	output->discard = 1U;
	reorder_close_buffer(buffer);

	/* Succeeded: the frames are in output, to be freed. */
	return 0;
}

/* Tells whether the first sequence number is before the second, in the half-space order. */
static int
reorder_before(
	uint16_t first,
	uint16_t second)
{
	uint32_t difference;

	/* Measures how far ahead the second number is, modulo 4096. */
	difference = ((uint32_t)second - (uint32_t)first) & (WLAN_REORDER_SEQUENCE_MODULO - 1U);

	/* The same number is not before itself. */
	if (difference == 0U)
		return 0;

	/* A number more than half the space ahead counts as behind. */
	if (difference > REORDER_HALF_SPACE)
		return 0;

	/* Succeeded: the second number is 1 to 2047 ahead. */
	return 1;
}

/* Adds a count to a sequence number, wrapping at 4096. */
static uint16_t
reorder_add(
	uint16_t sequence,
	uint32_t count)
{
	/* Succeeded: the sum modulo 4096. */
	return (uint16_t)(((uint32_t)sequence + count) & (WLAN_REORDER_SEQUENCE_MODULO - 1U));
}

/* Adds an interval to a time, stopping at the largest time instead of wrapping. */
static uint64_t
reorder_add_ms(
	uint64_t base_ms,
	uint64_t interval_ms)
{
	uint64_t largest;

	/* Keeps a deadline near the end of the clock from wrapping to the past. */
	largest = ~(uint64_t)0;
	if (base_ms > largest - interval_ms)
		return largest;

	/* Succeeded: the later time. */
	return base_ms + interval_ms;
}

/* Empties the list of frames a call gives back. */
static void
reorder_start_output(
	struct wlan_reorder_output *output)
{
	/* Clears the count and the discard mark; the frames are overwritten as they are added. */
	output->count = 0U;
	output->discard = 0U;
}

/* Moves the frame held for a sequence number to the end of the output. */
static void
reorder_take(
	struct wlan_reorder_buffer *buffer,
	uint16_t sequence,
	struct wlan_reorder_output *output)
{
	uint32_t index;

	/* Finds the slot of the sequence number. */
	index = (uint32_t)sequence % REORDER_SLOT_COUNT;

	/* Appends the frame, with its security report, to the output. */
	output->frame[output->count] = buffer->slot[index];
	output->count++;

	/* Empties the slot. */
	buffer->held[index] = 0U;
	buffer->held_count--;
}

/*
 * Releases every held frame before a sequence number, in order, and moves
 * the head to that number.  Holes are skipped.
 */
static void
reorder_release_before(
	struct wlan_reorder_buffer *buffer,
	uint16_t next_sequence,
	struct wlan_reorder_output *output)
{
	uint32_t distance;
	uint32_t count;
	uint32_t offset;
	uint16_t sequence;
	uint32_t index;

	/*
	 * Looks at no more numbers than the window holds: every held frame is
	 * within the window of the head, however far the head moves.
	 */
	distance = ((uint32_t)next_sequence - (uint32_t)buffer->head) & (WLAN_REORDER_SEQUENCE_MODULO - 1U);
	count = distance;
	if (count > buffer->window)
		count = buffer->window;

	/* Releases each held frame between the head and the number, in order. */
	for (offset = 0U; offset < count; offset++) {
		sequence = reorder_add(buffer->head, offset);
		index = (uint32_t)sequence % REORDER_SLOT_COUNT;

		/* Releases the frame held at this number, if any. */
		if (buffer->held[index] != 0U)
			reorder_take(buffer, sequence, output);
	}

	/* Moves the head past what was released or skipped. */
	buffer->head = next_sequence;
}

/* Releases the run of consecutive frames that starts at the head and moves the head past it. */
static void
reorder_release_run(
	struct wlan_reorder_buffer *buffer,
	struct wlan_reorder_output *output)
{
	uint32_t index;

	/* Releases frames while the head's own frame is present. */
	index = (uint32_t)buffer->head % REORDER_SLOT_COUNT;
	while (buffer->held[index] != 0U) {
		reorder_take(buffer, buffer->head, output);
		buffer->head = reorder_add(buffer->head, 1U);
		index = (uint32_t)buffer->head % REORDER_SLOT_COUNT;
	}
}

/* Releases every held frame in order and moves the head past the last one. */
static void
reorder_release_all(
	struct wlan_reorder_buffer *buffer,
	struct wlan_reorder_output *output)
{
	uint32_t offset;
	uint16_t sequence;
	uint16_t last;
	uint32_t index;
	int any;

	/* Walks the window from the head, releasing each held frame and remembering the last. */
	any = 0;
	last = buffer->head;
	for (offset = 0U; offset < buffer->window; offset++) {
		sequence = reorder_add(buffer->head, offset);
		index = (uint32_t)sequence % REORDER_SLOT_COUNT;

		/* Releases the frame held at this number, if any. */
		if (buffer->held[index] != 0U) {
			reorder_take(buffer, sequence, output);
			last = sequence;
			any = 1;
		}
	}

	/* Moves the head past the last frame released. */
	if (any != 0)
		buffer->head = reorder_add(last, 1U);
}

/* Finds the sequence number of the held frame nearest the head. */
static int
reorder_first_held(
	const struct wlan_reorder_buffer *buffer,
	uint16_t *sequence)
{
	uint32_t offset;
	uint16_t candidate;
	uint32_t index;

	/* Walks the window from the head until a held slot turns up. */
	for (offset = 0U; offset < buffer->window; offset++) {
		candidate = reorder_add(buffer->head, offset);
		index = (uint32_t)candidate % REORDER_SLOT_COUNT;

		/* Releases the frame held at this number, if any. */
		if (buffer->held[index] != 0U) {
			*sequence = candidate;
			return 1;
		}
	}

	/* Reports that nothing is held. */
	return 0;
}

/*
 * Starts the host way's gap timer from the arrival of the held frame
 * nearest the head, the frame that has waited longest behind the gap.
 */
static void
reorder_wait_from_nearest(
	struct wlan_reorder_buffer *buffer)
{
	uint16_t first;
	uint32_t index;
	int found;

	/* Finds the nearest held frame and takes the time it arrived. */
	found = reorder_first_held(buffer, &first);
	if (found == 0)
		return;
	index = (uint32_t)first % REORDER_SLOT_COUNT;
	buffer->head_wait_ms = buffer->slot[index].arrival_ms;
}

/* Holds a frame in the slot of its sequence number. */
static void
reorder_place(
	struct wlan_reorder_buffer *buffer,
	const struct wlan_reorder_frame *frame)
{
	uint32_t index;

	/* Stores the frame with its security report and counts it. */
	index = (uint32_t)frame->sequence % REORDER_SLOT_COUNT;
	buffer->slot[index] = *frame;
	buffer->held[index] = 1U;
	buffer->held_count++;
}

/* Marks a buffer closed with nothing held. */
static void
reorder_close_buffer(
	struct wlan_reorder_buffer *buffer)
{
	/* Empties the bookkeeping and closes; the frames were handed out by the caller. */
	kern_memset(buffer->held, 0, sizeof(buffer->held));
	buffer->held_count = 0U;
	buffer->open = 0U;
}

/*
 * Orders a frame in the host way.
 *
 * Procedure referenced: IEEE Std 802.11-2020, clause "Receive reordering
 * buffer control operation" (section number unverified); Linux 7.2
 * net/mac80211/rx.c (ieee80211_sta_manage_reorder_buf) and FreeBSD 15.0
 * sys/net80211/ieee80211_ht.c (ieee80211_ampdu_reorder) follow the same
 * rules: drop a number before the window, move the window for a number
 * beyond it, release the run at the head.
 */
static void
reorder_insert_host(
	struct wlan_reorder_buffer *buffer,
	const struct wlan_reorder_frame *frame,
	struct wlan_reorder_output *output,
	enum wlan_reorder_verdict *verdict)
{
	uint32_t distance;
	uint32_t index;
	uint16_t new_head;
	int was_empty;

	/* Drops a frame older than the window. */
	if (reorder_before(frame->sequence, buffer->head) != 0) {
		*verdict = WLAN_REORDER_DROPPED;
		return;
	}

	/* Measures how far ahead of the head the frame is. */
	distance = ((uint32_t)frame->sequence - (uint32_t)buffer->head) & (WLAN_REORDER_SEQUENCE_MODULO - 1U);
	index = (uint32_t)frame->sequence % REORDER_SLOT_COUNT;
	was_empty = 0;
	if (buffer->held_count == 0U)
		was_empty = 1;

	/* Moves the window forward for a frame beyond it, releasing what falls out of it. */
	if (distance >= buffer->window) {
		new_head = reorder_add(frame->sequence, WLAN_REORDER_SEQUENCE_MODULO - (uint32_t)buffer->window + 1U);
		reorder_release_before(buffer, new_head, output);
	} else if (buffer->held[index] != 0U) {
		/* Drops a frame whose sequence number is already held. */
		*verdict = WLAN_REORDER_DROPPED;
		return;
	}

	/* Holds the frame, then releases the run of consecutive frames at the head. */
	reorder_place(buffer, frame);
	reorder_release_run(buffer, output);

	/* Times the head gap anew when frames began to be held or some left. */
	if (buffer->held_count != 0U && (was_empty != 0 || output->count != 0U))
		reorder_wait_from_nearest(buffer);

	/* Reports whether the frame itself left with the run. */
	if (buffer->held[index] == 0U)
		*verdict = WLAN_REORDER_RELEASED;
	else
		*verdict = WLAN_REORDER_HELD;
}

/*
 * Orders a frame in the firmware way.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/rxmq.c
 * (iwl_mvm_reorder): with nothing held, a frame before the firmware's next
 * sequence number goes straight up; otherwise the frame is held and
 * everything before the announced number is released.
 */
static int
reorder_insert_firmware(
	struct wlan_reorder_buffer *buffer,
	const struct wlan_reorder_frame *frame,
	uint64_t now_ms,
	struct wlan_reorder_output *output,
	enum wlan_reorder_verdict *verdict)
{
	uint32_t distance;
	uint32_t index;
	int was_empty;

	/* Refuses a next sequence number outside the 12 bits. */
	if (frame->firmware_next >= WLAN_REORDER_SEQUENCE_MODULO)
		return EINVAL;

	/* Drops a frame the firmware has already released past. */
	if (frame->firmware_old != 0U) {
		*verdict = WLAN_REORDER_DROPPED;
		return 0;
	}

	/* With nothing held, a frame before the firmware's number needs no waiting. */
	if (buffer->held_count == 0U && reorder_before(frame->sequence, frame->firmware_next) != 0) {
		output->frame[output->count] = *frame;
		output->count++;

		/* Moves the head to the firmware's number unless the head is already past it. */
		if (reorder_before(frame->firmware_next, buffer->head) == 0)
			buffer->head = frame->firmware_next;
		buffer->head_wait_ms = now_ms;
		*verdict = WLAN_REORDER_RELEASED;
		return 0;
	}

	/* With nothing held, the frame at the head goes up and the head moves one on. */
	if (buffer->held_count == 0U && frame->sequence == buffer->head) {
		output->frame[output->count] = *frame;
		output->count++;
		buffer->head = reorder_add(buffer->head, 1U);
		buffer->head_wait_ms = now_ms;
		*verdict = WLAN_REORDER_RELEASED;
		return 0;
	}

	/* Drops a frame before the head. */
	if (reorder_before(frame->sequence, buffer->head) != 0) {
		*verdict = WLAN_REORDER_DROPPED;
		return 0;
	}

	/* Drops a frame beyond the window; the firmware way never moves the window itself. */
	distance = ((uint32_t)frame->sequence - (uint32_t)buffer->head) & (WLAN_REORDER_SEQUENCE_MODULO - 1U);
	if (distance >= buffer->window) {
		*verdict = WLAN_REORDER_DROPPED;
		return 0;
	}

	/* Drops a frame whose sequence number is already held. */
	index = (uint32_t)frame->sequence % REORDER_SLOT_COUNT;
	if (buffer->held[index] != 0U) {
		*verdict = WLAN_REORDER_DROPPED;
		return 0;
	}

	/*
	 * Holds the frame.  The silence timer starts when frames begin to be
	 * held, so a buffer that was empty for a long time does not time out
	 * the moment it receives a frame.
	 */
	was_empty = 0;
	if (buffer->held_count == 0U)
		was_empty = 1;
	reorder_place(buffer, frame);
	if (was_empty != 0)
		buffer->head_wait_ms = now_ms;

	/* Releases everything before the firmware's number, which restarts the silence timer. */
	if (reorder_before(buffer->head, frame->firmware_next) != 0) {
		reorder_release_before(buffer, frame->firmware_next, output);
		buffer->head_wait_ms = now_ms;
	}

	/* Reports whether the frame itself was released. */
	if (buffer->held[index] == 0U)
		*verdict = WLAN_REORDER_RELEASED;
	else
		*verdict = WLAN_REORDER_HELD;

	/* Succeeded: the verdict says what became of the frame. */
	return 0;
}
