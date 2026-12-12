/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The receive reorder buffer of one block-ack session.
 *
 * Frames of an aggregate may arrive out of sequence order; the buffer holds
 * them until the gap before them is filled, skipped or released, and hands
 * them back in order.  It works in two ways: the host way keeps its own
 * timer and skips a gap that stays open too long, the firmware way releases
 * up to the next sequence number the firmware announces.  The buffer holds
 * only opaque frame handles and their security reports; the frames
 * themselves stay with the caller.  It takes no lock, reads no clock and
 * allocates nothing.
 */

#ifndef KERN_KERN_NET_WLAN_REORDER_H
#define KERN_KERN_NET_WLAN_REORDER_H

#include <stddef.h>
#include <stdint.h>

/* The largest reorder window, equal to the largest block-ack window. */
#define WLAN_REORDER_WINDOW_MAX 64U

/* The sequence numbers of 802.11 count modulo 4096. */
#define WLAN_REORDER_SEQUENCE_MODULO 4096U

/*
 * How long the host way waits for a gap at the head before skipping it.
 *
 * Value referenced: Linux 7.2 net/mac80211/rx.c (HT_RX_REORDER_BUF_TIMEOUT).
 */
#define WLAN_REORDER_TIMEOUT_MS 100U

/*
 * How long the firmware way holds frames without any release from the
 * firmware before it releases them all.  This is a safety net of this
 * station; the firmware normally releases them itself on its own timer.
 */
#define WLAN_REORDER_FIRMWARE_GUARD_MS 500U

/*
 * The most frames one station holds across all its buffers.  The station
 * enforces it with wlan_reorder_advance().
 */
#define WLAN_REORDER_STATION_HELD_MAX 256U

/* The two ways a buffer is released. */
enum wlan_reorder_kind {
	WLAN_REORDER_HOST_TIMER = 1,
	WLAN_REORDER_FIRMWARE_NEXT = 2
};

/* What became of the frame given to wlan_reorder_insert(). */
enum wlan_reorder_verdict {
	WLAN_REORDER_RELEASED = 1,
	WLAN_REORDER_HELD = 2,
	WLAN_REORDER_DROPPED = 3,
	WLAN_REORDER_BYPASS = 4
};

/*
 * One received frame as the buffer sees it.
 *
 * frame is the caller's handle.  The security report (key generation,
 * packet number, key index) travels with the frame, because the replay check
 * is made only when the frame is released.  For the firmware way,
 * firmware_valid says the firmware put the frame in a session,
 * firmware_next is the next sequence number it expects and firmware_old
 * marks a frame the firmware already released past.
 */
struct wlan_reorder_frame {
	void *frame;
	uint64_t key_generation;
	uint64_t packet_number;
	uint64_t arrival_ms;
	uint16_t sequence;
	uint16_t firmware_next;
	uint8_t key_index;
	uint8_t firmware_valid;
	uint8_t firmware_old;
	uint8_t reserved;
};

/*
 * The frames one call gives back, in the order to deliver them.
 *
 * When discard is set the frames are to be freed, not delivered (the
 * connection that received them has ended).  A call may give back the whole
 * window and the frame it was given.  The instance is large; the caller
 * keeps one in its station rather than on the stack.
 */
struct wlan_reorder_output {
	struct wlan_reorder_frame frame[WLAN_REORDER_WINDOW_MAX + 1U];
	uint32_t count;
	uint8_t discard;
	uint8_t reserved[3];
};

/*
 * The reorder buffer of one TID.
 *
 * head is the next sequence number to deliver; the frame of sequence
 * number n is held in slot[n % WLAN_REORDER_WINDOW_MAX] when that held[] is
 * set.  The slot does not depend on the window: 64 divides 4096, so any 64
 * consecutive sequence numbers fall in different slots even across the
 * wrap, which a window that does not divide 4096 would not give.
 * held_count counts the held slots.  head_wait_ms is when the oldest gap
 * began to hold frames back (host way) or when the last release came
 * (firmware way).  An instance belongs to a station's TID; it is open
 * between the session's start and end.
 */
struct wlan_reorder_buffer {
	struct wlan_reorder_frame slot[WLAN_REORDER_WINDOW_MAX];
	uint8_t held[WLAN_REORDER_WINDOW_MAX];
	uint64_t head_wait_ms;
	uint16_t head;
	uint16_t window;
	uint16_t held_count;
	uint8_t kind;
	uint8_t tid;
	uint8_t open;
	uint8_t reserved[3];
};

void
wlan_reorder_init(
	struct wlan_reorder_buffer *buffer,
	uint8_t tid);

int
wlan_reorder_open(
	struct wlan_reorder_buffer *buffer,
	enum wlan_reorder_kind kind,
	uint16_t start_sequence,
	uint16_t window,
	uint64_t now_ms);

int
wlan_reorder_insert(
	struct wlan_reorder_buffer *buffer,
	const struct wlan_reorder_frame *frame,
	uint64_t now_ms,
	struct wlan_reorder_output *output,
	enum wlan_reorder_verdict *verdict);

int
wlan_reorder_release_to(
	struct wlan_reorder_buffer *buffer,
	uint16_t next_sequence,
	uint64_t now_ms,
	struct wlan_reorder_output *output);

int
wlan_reorder_timeout(
	struct wlan_reorder_buffer *buffer,
	uint64_t now_ms,
	struct wlan_reorder_output *output);

uint64_t
wlan_reorder_deadline(
	const struct wlan_reorder_buffer *buffer);

int
wlan_reorder_advance(
	struct wlan_reorder_buffer *buffer,
	uint64_t now_ms,
	struct wlan_reorder_output *output);

int
wlan_reorder_flush(
	struct wlan_reorder_buffer *buffer,
	struct wlan_reorder_output *output);

int
wlan_reorder_close(
	struct wlan_reorder_buffer *buffer,
	struct wlan_reorder_output *output);

#endif
