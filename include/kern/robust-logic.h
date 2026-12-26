/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef KERN_KERN_ROBUST_LOGIC_H
#define KERN_KERN_ROBUST_LOGIC_H

#include <stdint.h>
#include <uapi/thread.h>

/*
 * The accesses a walk needs; each read or write returns 0 or an error,
 * and the walk stops at the first error.
 */
struct robust_walk_ops {
	int (*read_head)(void *context, uint64_t address, struct kern_robust_head *head);
	int (*read_link)(void *context, uint64_t address, uint64_t *next);
	int (*read_word)(void *context, uint64_t address, uint32_t *word);
	int (*write_word)(void *context, uint64_t address, uint32_t word);
	void (*wake)(void *context, uint64_t address, unsigned wake_all);
};

/*
 * The lock word after its owner tid ended: the owner field cleared, the
 * owner-died flag set and the waiter flag kept.  *marked is 1 when the
 * word belonged to tid; otherwise the word is returned unchanged.
 */
uint32_t robust_logic_died_word(uint32_t word, uint32_t tid, unsigned *marked);

/*
 * Walks the list registered at head for tid: the pending entry first,
 * then at most KERN_ROBUST_LIST_MAX entries from first.  Each word that
 * belongs to tid is rewritten and one waiter woken.  Returns the number
 * of words marked.
 */
unsigned robust_logic_walk(const struct robust_walk_ops *ops, void *context, uint64_t head, uint32_t tid);

#endif
