/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The interactions of Event Timing (performance.interactionCount and the
 * interactionId of an entry): which trusted events of a window come of one
 * press of a pointer or of a key.  It knows nothing of entries or of the
 * timeline; it gives each event its number.
 */

#ifndef KEILAND_BROWSER_BIND_INTERACTION_H
#define KEILAND_BROWSER_BIND_INTERACTION_H

#include <stdint.h>

struct bind_event;
struct bind_window;

/* How many pointers and keys may be down at once; one more is not followed (its events have no interaction). */
#define BIND_INTERACTION_POINTERS	16U
#define BIND_INTERACTION_KEYS		16U

/* The most units of a key's code that are kept; codes are shorter. */
#define BIND_INTERACTION_CODE		24U

/*
 * A pointer that is down: whether the slot is taken, the pointer's number,
 * the serial of its pointerdown while that waits for its interaction (0 once
 * decided) and the interaction a contextmenu gave it (0 for none).
 */
struct bind_interaction_pointer {
	int down;
	int32_t pointer_id;
	uint32_t serial;
	uint64_t interaction;
};

/* A key that is down (code[0] is 0 for a free slot), and the interaction of its last keydown. */
struct bind_interaction_key {
	uint16_t code[BIND_INTERACTION_CODE];
	uint64_t interaction;
};

/* The interactions of a window: the last number, how many there were, the pointers that are down and the keys. */
struct bind_interactions {
	/* The last interaction's number (0 before the first) and how many there were. */
	uint64_t last;
	uint64_t count;
	/* The number the next click of a pointer takes, and the current key's (0 for none). */
	uint64_t click;
	uint64_t key;
	/* The serial of the last pointerdown that was held. */
	uint32_t serial;
	struct bind_interaction_pointer pointers[BIND_INTERACTION_POINTERS];
	struct bind_interaction_key keys[BIND_INTERACTION_KEYS];
};

/*
 * Gives the interaction of an event that is about to be dispatched (0 for none); type is the number among the
 * counted types, -1 for an event that is not counted and has none.  *held is set for a pointerdown, whose own
 * is not known yet.  *released is the serial of the pointerdown the event decides (0 for none), and
 * *released_interaction its number.
 */
uint64_t bind_interaction_event(struct bind_window *window, int type, const struct bind_event *event,
    uint32_t *held, uint32_t *released, uint64_t *released_interaction);

/* performance.interactionCount. */
uint64_t bind_interaction_count(const struct bind_window *window);

#endif
