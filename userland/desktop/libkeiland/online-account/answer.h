/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The answers of <keiland/keiland_online_account.h>: each one, its accounts
 * and its strings are one allocation, so that freeing it can wipe every byte
 * of it, secrets included.
 */

#ifndef KEILAND_ONLINE_ANSWER_H
#define KEILAND_ONLINE_ANSWER_H

#include <keiland/keiland.h>

#include "userland/desktop/accountd/protocol.h"

#include <stddef.h>
#include <stdint.h>

/*
 * One answer in the library's queue, followed by the room for its strings.
 * size is the whole allocation; received is the monotonic time in
 * milliseconds the answer arrived, from which the token's remaining time is
 * counted when it is taken.
 */
struct keiui_online_block {
	struct keiui_online_block *next;
	size_t size;
	int64_t received;
	struct kl_online_answer answer;
	struct kl_online_account accounts[ACP_ACCOUNTS_MAX];
	const struct kl_online_account *pointers[ACP_ACCOUNTS_MAX];
};

/* Makes an answer the library gives by itself, without a frame.  NULL without memory. */
struct keiui_online_block *keiui_online_answer_make(uint32_t request, unsigned kind, unsigned result);

/*
 * Turns a frame the daemon sent, already passed by acp_check, into the answer
 * to a request of operation asked.  Returns 0, EPROTO when the frame is not a
 * possible answer to it, or ENOMEM.
 */
int keiui_online_answer_read(uint16_t op, uint16_t asked, uint32_t request, const void *body, size_t length, struct keiui_online_block **block);

/* The kind of the answers to a request of an operation. */
unsigned keiui_online_answer_kind(uint16_t asked);

/* Wipes an answer's memory and frees it. */
void keiui_online_answer_discard(struct keiui_online_block *block);

#endif
