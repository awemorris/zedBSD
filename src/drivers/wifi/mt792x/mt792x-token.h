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
 * names the token in a TX-free notice.  A token is handed out only when its
 * buffer is free, comes back exactly once, and a notice that names a token
 * out of range or not in use frees nothing.  Token numbers are 1..count, so
 * a zeroed field never names a live token.  Pure.
 */

#ifndef KERN_DRIVERS_MT792X_TOKEN_H
#define KERN_DRIVERS_MT792X_TOKEN_H

#include <stdint.h>

/*
 * The most tokens one table holds: twice the data ring this driver
 * allocates (256), so the ring, not the tokens, is the usual limit.  Token
 * numbers must also fit the 15-bit MSDU ID field.
 */
#define MT792X_TOKEN_MAX 512U

/*
 * What a frame is, for the completion report: management frames are not
 * reported (they carry no cookie); EAPOL and data frames are reported to the
 * WLAN layer exactly once (the WPA2 engine waits for the EAPOL report).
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
 * free_stack holds the free token numbers; in_use[n - 1] is 1 while token n
 * is out.  Owned by the controller, protected by its lifecycle lock.
 */
struct mt792x_token_table {
	uint16_t count;
	uint16_t free_count;
	uint16_t free_stack[MT792X_TOKEN_MAX];
	uint8_t in_use[MT792X_TOKEN_MAX];
	struct mt792x_token_owner owner[MT792X_TOKEN_MAX];
};

/*
 * Frees every token of a table of count tokens.  Returns 0; EINVAL for NULL
 * or count outside 1..MT792X_TOKEN_MAX.
 */
int drv_mt792x_token_init(struct mt792x_token_table *table, uint16_t count);

/* How many tokens are free. */
uint16_t drv_mt792x_token_free_count(const struct mt792x_token_table *table);

/*
 * Hands out a free token for one frame and records its owner.
 *
 * Returns 0 with *token in 1..count; ENOBUFS when none is free; EINVAL for
 * NULL.  The caller fills the token's buffer only after this succeeds.
 */
int drv_mt792x_token_alloc(struct mt792x_token_table *table,
	const struct mt792x_token_owner *owner, uint16_t *token);

/*
 * Takes back the token a TX-free notice named.
 *
 * Clears the in-use mark before anything else, then writes *owner and puts
 * the token on the free stack.  Returns 0; ERANGE when token is 0 or above
 * count; ENOENT when the token is not in use (a duplicate or stale notice);
 * EINVAL for NULL.  On an error nothing changes.
 */
int drv_mt792x_token_release(struct mt792x_token_table *table, uint16_t token,
	struct mt792x_token_owner *owner);

/*
 * Counts the tokens out whose owner's tid equals tid.  0 for NULL.
 */
uint16_t drv_mt792x_token_count_tid(const struct mt792x_token_table *table,
	uint8_t tid);

/*
 * Finds the oldest token out.  Returns 0 with *queued_ticks of the token
 * with the smallest queued_ticks; ENOENT when no token is out; EINVAL for
 * NULL.
 */
int drv_mt792x_token_oldest(const struct mt792x_token_table *table,
	uint64_t *queued_ticks);

/*
 * Takes back one token still out, at the end of an epoch.
 *
 * Only after the device has been stopped.  Returns 0 with *token and *owner
 * written for the lowest-numbered token in use; ENOENT when none is; EINVAL
 * for NULL.
 */
int drv_mt792x_token_drain_next(struct mt792x_token_table *table,
	uint16_t *token, struct mt792x_token_owner *owner);

#endif
