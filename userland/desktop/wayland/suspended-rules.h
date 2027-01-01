/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rules of the suspended state (suspended-rules.c): when a window is out
 * of sight, and for how long it must stay so before its client is told.  The
 * caller (suspended.c) gathers the facts of a pass; the rules give the first
 * reason the window is not seen.  They know nothing of the server, so the
 * host tests run them alone.
 */

#ifndef KWL_SUSPENDED_RULES_H
#define KWL_SUSPENDED_RULES_H

#include <stdint.h>

/* How long a window is out of sight before it is told (ms). */
#define KWL_SUSPENDED_MS	500U

/* The least time between two answers of the frame callbacks of windows out of sight (ms). */
#define KWL_SUSPENDED_ANSWER_MS	1000U

/* Why a window is not seen; KWL_SUSPENDED_SEEN says that it is. */
enum kwl_suspended_reason {
	KWL_SUSPENDED_SEEN,
	KWL_SUSPENDED_OFF,
	KWL_SUSPENDED_LOCK,
	KWL_SUSPENDED_HOME,
	KWL_SUSPENDED_HIDDEN,
	KWL_SUSPENDED_COVERED
};

/* What a pass knows of one window; each is 1 or 0. */
struct kwl_suspended_facts {
	unsigned gpu_away;
	unsigned recorded;
	unsigned screen_off;
	unsigned locked;
	unsigned moving;
	unsigned overview;
	unsigned home;
	unsigned hidden;
	unsigned covered;
};

/* The reason a window with these facts is not seen (enum kwl_suspended_reason). */
unsigned kwl_suspended_decide(const struct kwl_suspended_facts *facts);

/* The reason's word for the log ("seen", "home", ...). */
const char *kwl_suspended_reason_name(unsigned reason);

/* Whether the window is suspended after this pass, given the reason and the time it went out of sight. */
unsigned kwl_suspended_next(unsigned suspended, unsigned reason, uint64_t *since_ms, uint64_t now_ms, uint64_t *due_ms);

#endif
