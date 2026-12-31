/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The interactions of Event Timing (interaction.h).  A number is made when a
 * keydown comes, or when a pointerdown turns out to be a press (its
 * pointerup or contextmenu comes; a pointercancel makes none).  The events
 * that end the press take its number; the other events have none.
 * https://w3c.github.io/event-timing/#computing-interactionid
 */

#include "bind/internal.h"
#include "base/os-system.h"

#include <string.h>

/* Where a window's numbers start (a random one in this range), and how far apart they are. */
#define INTERACTION_FIRST	100U
#define INTERACTION_SPAN	9901U
#define INTERACTION_STEP	7U

static uint64_t interaction_new(struct bind_interactions *set);
static struct bind_interaction_pointer *interaction_pointer_find(struct bind_interactions *set, int32_t pointer_id);
static void interaction_pointer_down(struct bind_interactions *set, const struct bind_event *event, uint32_t *held, uint32_t *released);
static uint64_t interaction_pointer_up(struct bind_interactions *set, const struct bind_event *event, uint32_t *released, uint64_t *released_interaction);
static struct bind_interaction_key *interaction_key_find(struct bind_interactions *set, const struct vm_string *code);
static void interaction_key_code(const struct vm_string *code, uint16_t *units);
static uint64_t interaction_key_down(struct bind_interactions *set, const struct bind_event *event);

/* Gives the interaction of an event that is about to be dispatched, and what it decides of a pointerdown that waits. */
uint64_t
bind_interaction_event(
	struct bind_window *window,
	int type,
	const struct bind_event *event,
	uint32_t *held,
	uint32_t *released,
	uint64_t *released_interaction)
{
	struct bind_interactions *set;
	struct bind_interaction_pointer *pointer;
	struct bind_interaction_key *key;
	const struct vm_string *name;
	uint64_t interaction;
	int matches;

	/* Nothing is held or decided unless the event says so. */
	*held = 0U;
	*released = 0U;
	*released_interaction = 0U;
	if (type < 0)
		return 0U;
	set = &window->interactions;
	name = event->type;

	/* The pointer's press: its pointerdown waits until it is known to be one. */
	matches = vm_string_equal_ascii(name, "pointerdown");
	if (matches) {
		interaction_pointer_down(set, event, held, released);
		return 0U;
	}
	matches = vm_string_equal_ascii(name, "pointerup");
	if (matches) {
		interaction = interaction_pointer_up(set, event, released, released_interaction);
		return interaction;
	}

	/* A context menu decides the press, whose pointerup may never come. */
	matches = vm_string_equal_ascii(name, "contextmenu");
	if (matches) {
		pointer = interaction_pointer_find(set, event->pointer_id);
		if (pointer != NULL && pointer->serial != 0U) {
			pointer->interaction = interaction_new(set);
			*released = pointer->serial;
			*released_interaction = pointer->interaction;
			pointer->serial = 0U;
		}
		return 0U;
	}

	/* A canceled pointer is no press. */
	matches = vm_string_equal_ascii(name, "pointercancel");
	if (matches) {
		pointer = interaction_pointer_find(set, event->pointer_id);
		if (pointer != NULL) {
			*released = pointer->serial;
			pointer->down = 0;
		}
		return 0U;
	}

	/* A pointer's click takes the pointerup's number once; a key's click has the key's. */
	matches = vm_string_equal_ascii(name, "click");
	if (matches) {
		if (event->pointer_id < 0)
			return set->key;
		interaction = set->click;
		set->click = 0U;
		return interaction;
	}

	/* The keys. */
	matches = vm_string_equal_ascii(name, "keydown");
	if (matches) {
		interaction = interaction_key_down(set, event);
		return interaction;
	}
	matches = vm_string_equal_ascii(name, "keypress");
	if (matches)
		return set->key;
	matches = vm_string_equal_ascii(name, "keyup");
	if (matches) {
		if (event->composing || event->code == NULL)
			return 0U;
		key = interaction_key_find(set, event->code);
		if (key == NULL)
			return 0U;
		interaction = key->interaction;
		key->code[0] = 0U;
		return interaction;
	}

	/* Every other event has none. */
	return 0U;
}

/* performance.interactionCount. */
uint64_t
bind_interaction_count(
	const struct bind_window *window)
{
	/* The numbers made so far. */
	return window->interactions.count;
}

/* Makes the next interaction's number. */
static uint64_t
interaction_new(
	struct bind_interactions *set)
{
	uint32_t random;
	int status;

	/* The window's numbers start at a random one, so that a page cannot count on them. */
	if (set->last == 0U) {
		random = 0U;
		status = wb_os_random(&random, sizeof(random));
		if (status != 0)
			random = 0U;
		set->last = INTERACTION_FIRST + random % INTERACTION_SPAN;
	}
	set->last += INTERACTION_STEP;
	set->count++;

	/* Succeeded: the number is the newest. */
	return set->last;
}

/* Finds the slot of a pointer that is down, or NULL. */
static struct bind_interaction_pointer *
interaction_pointer_find(
	struct bind_interactions *set,
	int32_t pointer_id)
{
	size_t index;

	/* The slots are few. */
	for (index = 0; index < BIND_INTERACTION_POINTERS; index++) {
		if (set->pointers[index].down && set->pointers[index].pointer_id == pointer_id)
			return &set->pointers[index];
	}

	/* Failed: the pointer is not down. */
	return NULL;
}

/* A pointerdown: the press of the same pointer that still waits is no press, and this one waits. */
static void
interaction_pointer_down(
	struct bind_interactions *set,
	const struct bind_event *event,
	uint32_t *held,
	uint32_t *released)
{
	struct bind_interaction_pointer *pointer;
	size_t index;

	/* A new press ends what the last click and key had. */
	set->click = 0U;
	set->key = 0U;

	/* The pointer's slot, or a free one; without one it is not followed. */
	pointer = interaction_pointer_find(set, event->pointer_id);
	if (pointer != NULL) {
		*released = pointer->serial;
	} else {
		for (index = 0; index < BIND_INTERACTION_POINTERS; index++) {
			if (!set->pointers[index].down) {
				pointer = &set->pointers[index];
				break;
			}
		}
		if (pointer == NULL)
			return;
	}

	/* The press waits under a new serial. */
	set->serial++;
	if (set->serial == 0U)
		set->serial = 1U;
	pointer->down = 1;
	pointer->pointer_id = event->pointer_id;
	pointer->serial = set->serial;
	pointer->interaction = 0U;
	*held = set->serial;
}

/* A pointerup: the press that waits takes a new number, or has the one a context menu gave it. */
static uint64_t
interaction_pointer_up(
	struct bind_interactions *set,
	const struct bind_event *event,
	uint32_t *released,
	uint64_t *released_interaction)
{
	struct bind_interaction_pointer *pointer;
	uint64_t interaction;

	/* A pointer that was not down has none. */
	interaction = 0U;
	pointer = interaction_pointer_find(set, event->pointer_id);
	if (pointer != NULL) {
		if (pointer->serial != 0U) {
			interaction = interaction_new(set);
			*released = pointer->serial;
			*released_interaction = interaction;
		} else {
			interaction = pointer->interaction;
		}
		pointer->down = 0;
	}

	/* The click that follows takes it. */
	set->click = interaction;
	return interaction;
}

/* Copies a key's code, cut to the room, and fills the rest with 0. */
static void
interaction_key_code(
	const struct vm_string *code,
	uint16_t *units)
{
	const struct vm_text *text;
	size_t length;
	size_t index;

	/* Codes are short names such as KeyA or ShiftLeft. */
	text = vm_text_of_string(code);
	length = vm_text_length(text);
	if (length > BIND_INTERACTION_CODE - 1U)
		length = BIND_INTERACTION_CODE - 1U;
	memset(units, 0, BIND_INTERACTION_CODE * sizeof(*units));
	for (index = 0; index < length; index++)
		units[index] = vm_text_at(text, index);
}

/* Finds the slot of a key that is down by its code, or NULL. */
static struct bind_interaction_key *
interaction_key_find(
	struct bind_interactions *set,
	const struct vm_string *code)
{
	uint16_t units[BIND_INTERACTION_CODE];
	size_t index;
	int differs;

	/* The code as the slots keep it: 0 in every unit after it. */
	interaction_key_code(code, units);
	if (units[0] == 0U)
		return NULL;

	/* The slot with the same units. */
	for (index = 0; index < BIND_INTERACTION_KEYS; index++) {
		differs = memcmp(set->keys[index].code, units, sizeof(units));
		if (!differs)
			return &set->keys[index];
	}

	/* Failed: the key is not down. */
	return NULL;
}

/* A keydown: a new number (none while composing), which the key's later events take. */
static uint64_t
interaction_key_down(
	struct bind_interactions *set,
	const struct bind_event *event)
{
	struct bind_interaction_key *key;
	size_t index;

	/* A key pressed while text is composed is no interaction of its own. */
	set->key = event->composing ? 0U : interaction_new(set);

	/* The key's keyup finds the number by the code; without a free slot it has none. */
	if (event->code == NULL)
		return set->key;
	key = interaction_key_find(set, event->code);
	for (index = 0; key == NULL && index < BIND_INTERACTION_KEYS; index++) {
		if (set->keys[index].code[0] == 0U)
			key = &set->keys[index];
	}
	if (key == NULL)
		return set->key;
	interaction_key_code(event->code, key->code);
	key->interaction = set->key;

	/* Succeeded: the number is the key's. */
	return set->key;
}
