/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x transmit tokens.
 *
 * A data or management frame's bytes stay in a token's buffer after the
 * ring descriptor that pointed at them has been reclaimed, until the chip
 * names the token in a TX-free notice.  A table has count slots (one buffer
 * each); a token number names one hand-out of one slot:
 *
 *   token = (generation << MT792X_TOKEN_SLOT_BITS) | slot
 *
 * slot is 0..count - 1 and generation 1..MT792X_TOKEN_GENERATION_LAST
 * counts the slot's hand-outs (after the last value it starts again at 1).
 * The chip carries the number unchanged in the 15-bit MSDU ID field of the
 * TXP and of the TX-free notice.  A token number is never 0 (generation is
 * at least 1) and never 0x7fff (generation stays below all ones), the
 * values a zeroed field and an empty connac3 notice entry hold.
 *
 * A notice frees a slot only when the slot is out under the generation the
 * notice names.  A late or repeated notice for an earlier hand-out of the
 * slot (the slot came back and was handed out again since) therefore frees
 * nothing, and the frame now in the slot stays out.  Free slots are handed
 * out in the order they came back (first in, first out), so a slot that
 * came back is reused only after every slot that was free before it; a
 * stale notice can match again only after its slot has been handed out
 * MT792X_TOKEN_GENERATION_LAST more times, each of those waiting for the
 * slots free ahead of it.  Every function returns EINVAL when a pointer
 * argument is NULL (those returning a count return 0).  Pure.
 */

#ifndef KERN_DRIVERS_MT792X_TOKEN_H
#define KERN_DRIVERS_MT792X_TOKEN_H

#include <stdint.h>

/*
 * The most slots one table holds: twice the data ring this driver
 * allocates (256), so the ring, not the tokens, is the usual limit.  The
 * slot takes the low MT792X_TOKEN_SLOT_BITS bits of a token number and the
 * generation the next MT792X_TOKEN_GENERATION_BITS bits, which together
 * fill the 15-bit MSDU ID field; the largest number is 0x7dff.
 */
#define MT792X_TOKEN_MAX 512U
#define MT792X_TOKEN_SLOT_BITS 9U
#define MT792X_TOKEN_SLOT_MASK 0x1ffU
#define MT792X_TOKEN_GENERATION_BITS 6U
#define MT792X_TOKEN_GENERATION_LAST 62U

/*
 * What a frame is, for the completion report: a management frame is reported
 * only when it carries a cookie (a Block Ack action frame the WLAN layer holds
 * a slot for; the WPA2 engine's management frames carry cookie 0); EAPOL and
 * data frames are reported to the WLAN layer exactly once (the WPA2 engine
 * waits for the EAPOL report).
 */
enum mt792x_token_class {
	MT792X_TOKEN_MANAGEMENT = 1,
	MT792X_TOKEN_EAPOL = 2,
	MT792X_TOKEN_DATA = 3
};

/*
 * Who a token's frame belongs to: the WLAN layer's connection generation
 * and cookie, needed to report its completion; the frame's TID (0..7, or
 * WLAN_TID_NONE 0xff) for the block-ack preparation; and the clock tick it
 * was queued at, for the lost-token watchdog.
 */
struct mt792x_token_owner {
	uint64_t generation;
	uint64_t cookie;
	uint64_t queued_ticks;
	enum mt792x_token_class frame_class;
	uint8_t tid;
	uint8_t reserved[3];
};

/*
 * A table of tokens.
 *
 * free_queue[] is a circular queue of the free slot numbers, free_count of
 * them starting at index free_head (indexes taken modulo count): a slot is
 * handed out from the head and put back at the tail.  generation[s] is the
 * generation of slot s's latest hand-out (0 before the first).  in_use[s] is
 * 1 while slot s is out, and owner[s] then holds its frame's owner (zero
 * while the slot is free).  Owned by the controller, protected by its
 * lifecycle lock.
 */
struct mt792x_token_table {
	uint16_t count;
	uint16_t free_count;
	uint16_t free_head;
	uint16_t reserved;
	uint16_t free_queue[MT792X_TOKEN_MAX];
	uint8_t generation[MT792X_TOKEN_MAX];
	uint8_t in_use[MT792X_TOKEN_MAX];
	struct mt792x_token_owner owner[MT792X_TOKEN_MAX];
};

/*
 * Empties a table of count slots.
 *
 * Every slot is free, queued in the order 0, 1, ..., count - 1, with
 * generation 0, no mark and a zero owner.  Returns 0; EINVAL for NULL or
 * count outside 1..MT792X_TOKEN_MAX (the table is then not written).
 */
int drv_mt792x_token_init(struct mt792x_token_table *table, uint16_t count);

/* How many slots are free.  0 for NULL. */
uint16_t drv_mt792x_token_free_count(const struct mt792x_token_table *table);

/*
 * Hands out the free slot at the head of the queue for one frame.
 *
 * Advances the slot's generation (MT792X_TOKEN_GENERATION_LAST is followed
 * by 1), marks it out, records owner and writes *token = (generation <<
 * MT792X_TOKEN_SLOT_BITS) | slot.  Returns 0; ENOBUFS when no slot is free;
 * EINVAL for NULL.  On an error nothing changes.  The caller fills the
 * slot's buffer only after this succeeds.
 */
int drv_mt792x_token_alloc(struct mt792x_token_table *table,
	const struct mt792x_token_owner *owner, uint16_t *token);

/*
 * Finds the slot a token number names while that hand-out is out (for the
 * buffer of a token about to be queued).
 *
 * Returns 0 with *slot; the errors and their order are those of
 * drv_mt792x_token_release() (EINVAL, ERANGE, ENOENT, ESTALE).  Writes
 * nothing else.
 */
int drv_mt792x_token_slot(const struct mt792x_token_table *table,
	uint16_t token, uint16_t *slot);

/*
 * Takes back the token a TX-free notice named.
 *
 * Checks, in this order: EINVAL for a NULL table or owner; ERANGE when the
 * number is one this table never hands out (slot at or above count,
 * generation 0 or above MT792X_TOKEN_GENERATION_LAST, or any bit set at or
 * above bit MT792X_TOKEN_SLOT_BITS + MT792X_TOKEN_GENERATION_BITS);
 * ENOENT when the slot is not out (a duplicate notice after the slot came
 * back); ESTALE when the slot is out under another generation (a late
 * notice for an earlier hand-out: the frame now in the slot stays out).  On
 * success it clears the slot's mark before anything else, writes *owner,
 * zeroes the stored owner and puts the slot at the tail of the free queue;
 * the slot's generation is kept.  Returns 0.  On an error nothing changes.
 */
int drv_mt792x_token_release(struct mt792x_token_table *table, uint16_t token,
	struct mt792x_token_owner *owner);

/*
 * Counts the slots out whose owner's tid equals tid.  0 for NULL.
 */
uint16_t drv_mt792x_token_count_tid(const struct mt792x_token_table *table,
	uint8_t tid);

/*
 * Finds the oldest token out.  Returns 0 with *queued_ticks of the slot out
 * with the smallest queued_ticks; ENOENT when no slot is out; EINVAL for
 * NULL.
 */
int drv_mt792x_token_oldest(const struct mt792x_token_table *table,
	uint64_t *queued_ticks);

/*
 * Takes back one token still out, at the end of an epoch.
 *
 * Only after the device has been stopped.  Picks the lowest-numbered slot
 * out, clears its mark, writes *token (its full number, generation
 * included) and *owner, zeroes the stored owner and puts the slot at the
 * tail of the free queue (its generation kept).  Returns 0; ENOENT when no
 * slot is out; EINVAL for NULL.
 */
int drv_mt792x_token_drain_next(struct mt792x_token_table *table,
	uint16_t *token, struct mt792x_token_owner *owner);

#endif
