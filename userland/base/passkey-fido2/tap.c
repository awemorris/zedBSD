/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pure part of the wait for a card just put on a reader (fido2.h): a
 * card that was lying on the reader when the request began must not sign
 * in, and the helper powering it again would look to the key like a new
 * touch, so what counts is how long the slot was empty before the card was
 * there, told by looking at it often.  The events of the reader are not
 * used: they carry no time, and a card the driver missed once would look
 * like one taken away and put back.
 */

#include "fido2.h"

/*
 * Takes one look at a slot.
 */
int
fido2_tap_step(
	struct fido2_tap *tap,
	int present,
	uint64_t now_ms)
{
	uint64_t gap;
	uint64_t away;
	int fresh;

	/* A long look away says nothing of what the slot did meanwhile: "empty" is counted anew. */
	if (tap->started) {
		gap = now_ms - tap->last_ms;
		if (gap > FIDO2_TAP_GAP_MS)
			tap->absent = 0;
	}

	/* This look is the last one from now on. */
	tap->started = 1;
	tap->last_ms = now_ms;

	/* An empty slot: since when. */
	if (!present) {
		if (!tap->absent) {
			tap->absent = 1;
			tap->absent_ms = now_ms;
		}

		/* Nothing to take. */
		return 0;
	}

	/* A card: new only after the slot was empty long enough. */
	fresh = 0;
	if (tap->absent) {
		away = now_ms - tap->absent_ms;
		if (away >= FIDO2_TAP_ABSENT_MS)
			fresh = 1;
	}

	/* The slot is not empty now. */
	tap->absent = 0;

	/* Succeeded: whether the card is new. */
	return fresh;
}
