/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the message queue wrapper's pure helpers.
 *
 * They call no system call and use no library state, so the host builds them
 * on their own.
 */

#include "mqueue-token.h"

/*
 * Makes the token of a registration.
 *
 * The slot is stored plus one so that no token is 0, and the low byte stays 0
 * so that a stray value the kernel never carried is not mistaken for one.
 */
uint32_t
__mq_token_make(
	unsigned slot,
	uint32_t generation)
{
	uint32_t token;

	/* Packs the generation above the slot byte. */
	token = (generation & LIBC_MQ_TOKEN_GENERATION_MASK) << LIBC_MQ_TOKEN_GENERATION_SHIFT;
	token |= (slot + 1U) << LIBC_MQ_TOKEN_SLOT_SHIFT;

	/* The token a registration hands to the kernel. */
	return token;
}

/*
 * Splits a token into its slot and generation.
 *
 * Reports -1 for a value that is no token: one with a bit outside the
 * generation and the slot byte, or with a slot byte that names no slot.
 */
int
__mq_token_split(
	uint64_t token,
	unsigned *slot,
	uint32_t *generation)
{
	unsigned encoded;

	/* Refuses a value with a bit the token never uses, which also refuses 0. */
	if ((token & ~(uint64_t)0xffffff00U) != 0U)
		return -1;

	/* Reads the slot byte, counted from 1. */
	encoded = (unsigned)((token >> LIBC_MQ_TOKEN_SLOT_SHIFT) & 0xffU);

	/* Refuses a slot byte that names no slot. */
	if (encoded == 0U || encoded > LIBC_MQ_NOTIFY_MAX)
		return -1;

	/* Reports the slot and the generation. */
	*slot = encoded - 1U;
	*generation = (uint32_t)(token >> LIBC_MQ_TOKEN_GENERATION_SHIFT) & LIBC_MQ_TOKEN_GENERATION_MASK;

	/* Succeeded: the value is a token. */
	return 0;
}

/*
 * Reports whether a token belongs to a registration.
 *
 * A signal that was queued before its registration was dropped can reach the
 * handler after the slot has been reused, so the token must name the
 * generation the slot is in now.
 */
int
__mq_token_matches(
	uint64_t token,
	unsigned slot,
	uint32_t generation)
{
	unsigned token_slot;
	uint32_t token_generation;
	int error;

	/* Splits the token the signal carried. */
	error = __mq_token_split(token, &token_slot, &token_generation);
	if (error != 0)
		return 0;

	/* The token names another slot. */
	if (token_slot != slot)
		return 0;

	/* The token is from before the slot was reused. */
	if (token_generation != (generation & LIBC_MQ_TOKEN_GENERATION_MASK))
		return 0;

	/* The token is the current registration's. */
	return 1;
}

/*
 * Copies the public attributes into the kernel's form.
 */
void
__mq_attr_to_kernel(
	const struct mq_attr *attribute,
	struct kern_posix_mq_attr *kernel_attribute)
{
	/* Widens each field to the kernel's fixed width. */
	kernel_attribute->flags = (int64_t)attribute->mq_flags;
	kernel_attribute->maxmsg = (int64_t)attribute->mq_maxmsg;
	kernel_attribute->msgsize = (int64_t)attribute->mq_msgsize;
	kernel_attribute->curmsgs = (int64_t)attribute->mq_curmsgs;
}

/*
 * Copies the kernel's attributes into the public form.
 */
void
__mq_attr_from_kernel(
	const struct kern_posix_mq_attr *kernel_attribute,
	struct mq_attr *attribute)
{
	/* Narrows each field to the public type. */
	attribute->mq_flags = (long)kernel_attribute->flags;
	attribute->mq_maxmsg = (long)kernel_attribute->maxmsg;
	attribute->mq_msgsize = (long)kernel_attribute->msgsize;
	attribute->mq_curmsgs = (long)kernel_attribute->curmsgs;
}
