/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The keys held by fingers and the mouse, the held Backspace that repeats and
 * the keyboard's focus on the keypad.
 */

#ifndef CALCULATOR_KEYPAD_H
#define CALCULATOR_KEYPAD_H

#include "layout.h"

#include <stdint.h>

/* The mouse's place among the contacts, and the most fingers followed. */
#define CALC_CONTACT_MOUSE	(-1)
#define CALC_CONTACTS_MAX	11

/* One finger, or the mouse's button, held on a key. */
struct calc_contact {
	int used;
	int32_t id;
	enum calc_key key;
	int inside;		/* It is still over its key. */
	int repeated;		/* The key was already entered while it was held. */
	uint64_t repeat_at_us;	/* When a held Backspace is entered again; 0 for a key that is not. */
};

/* The keypad's state between frames. */
struct calc_keypad {
	struct calc_contact contacts[CALC_CONTACTS_MAX];
	enum calc_key hover;
	enum calc_key focus;	/* The key the keyboard's focus is on, or CALC_KEY_NONE. */
};

/* Presses at a place: 1 when a key was there, which takes the contact. */
int calc_keypad_down(struct calc_keypad *keypad, const struct calc_layout *layout, int32_t id, double x, double y, uint64_t now_us);

/* Moves a contact, or with none held the mouse over the keys; 1 when a key looks different. */
int calc_keypad_motion(struct calc_keypad *keypad, const struct calc_layout *layout, int32_t id, double x, double y);

/* Lifts a contact; the key to enter, or CALC_KEY_NONE.  *took tells whether it was the keypad's. */
enum calc_key calc_keypad_up(struct calc_keypad *keypad, const struct calc_layout *layout, int32_t id, double x, double y, int *took);

/* Lets every contact and the hover go: a cancelled touch, or the window losing the keyboard. */
void calc_keypad_cancel(struct calc_keypad *keypad);

/* The key a held contact enters again now, or CALC_KEY_NONE; and how long until then in ms, -1 for never. */
enum calc_key calc_keypad_repeat(struct calc_keypad *keypad, uint64_t now_us);
int calc_keypad_wait(const struct calc_keypad *keypad, uint64_t now_us);

/* Tells whether a key is drawn pressed. */
int calc_keypad_pressed(const struct calc_keypad *keypad, enum calc_key key);

/* Moves the keyboard's focus by columns and rows, stopping at the edges; the first key when there is none. */
void calc_keypad_focus_move(struct calc_keypad *keypad, const struct calc_layout *layout, int columns, int rows);

#endif
