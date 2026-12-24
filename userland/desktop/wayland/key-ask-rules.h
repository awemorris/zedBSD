/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pure rules of the security key requests (key-ask-rules.c): the table
 * of the programs whose dialog ended without success, which are not shown
 * another one until the person used their window again, and the times of a
 * request.
 */

#ifndef KWL_KEY_ASK_RULES_H
#define KWL_KEY_ASK_RULES_H

#include <stddef.h>
#include <stdint.h>

/* A program's path, its NUL included. */
#define KWL_KEY_ASK_PROGRAM_SIZE	1024U

/* The most programs remembered; the oldest refusal goes first. */
#define KWL_KEY_ASK_REFUSED_MAX		64U

/* How long before the end of a request's time a destroy of it counts as its time running out. */
#define KWL_KEY_ASK_LATE_MS		3000U

/*
 * One program whose dialog ended without success and when (kwl_milliseconds'
 * clock).  The program is its path, or "client:<number>" for one without a
 * known path.
 */
struct kwl_key_ask_refusal {
	char program[KWL_KEY_ASK_PROGRAM_SIZE];
	uint64_t at_ms;
};

/* The programs refused, as many as count says; a zeroed table is empty. */
struct kwl_key_ask_refusals {
	struct kwl_key_ask_refusal list[KWL_KEY_ASK_REFUSED_MAX];
	unsigned count;
};

/*
 * Remembers that a program's dialog ended without success at now_ms.  The
 * program is its path; NULL or "" stands for the connection numbered client.
 */
void kwl_key_ask_refused_add(struct kwl_key_ask_refusals *refusals, const char *program, uint64_t client, uint64_t now_ms);

/*
 * Tells whether a program is refused: it has a record, and the last input of
 * the person on the window (pressed_ms, 0: none) is not after it.  Returns
 * 1 or 0.
 */
int kwl_key_ask_refused(const struct kwl_key_ask_refusals *refusals, const char *program, uint64_t client, uint64_t pressed_ms);

/* The time of a request whose client asked for asked_ms (0: none given), within the limits. */
uint32_t kwl_key_ask_timeout(uint32_t asked_ms);

/* Tells whether now_ms is within the last moments of a request due at due_ms: 1 or 0. */
int kwl_key_ask_late(uint64_t due_ms, uint64_t now_ms);

#endif
