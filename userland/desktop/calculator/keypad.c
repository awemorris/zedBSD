/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The held keys and the focus.
 *
 * Each finger, and the mouse's button, is followed on its own, so that a
 * second thumb may press before the first leaves: a key is entered when the
 * contact that pressed it lifts over it.  A held Backspace enters itself again
 * after a while and then at a steady pace, while it stays over the key.  The
 * times are given by the caller.
 */

#include "keypad.h"

#include <string.h>

/* The most fingers followed; the mouse has the contact left over. */
#define KEYPAD_FINGERS_MAX	(CALC_CONTACTS_MAX - 1)

/* How long a held Backspace waits, and then repeats, in microseconds. */
#define KEYPAD_REPEAT_FIRST_US	400000U
#define KEYPAD_REPEAT_EVERY_US	60000U

/* A repeat that came back over its key and is timed from the next look. */
#define KEYPAD_REPEAT_REARM	((uint64_t)-1)

static struct calc_contact *keypad_find(struct calc_keypad *keypad, int32_t id);
static struct calc_contact *keypad_take(struct calc_keypad *keypad, int32_t id);
static enum calc_key keypad_key_under(const struct calc_layout *layout, double x, double y);
static const struct calc_key_place *keypad_place(const struct calc_layout *layout, enum calc_key key);
static const struct calc_key_place *keypad_row_end(const struct calc_layout *layout, int row, int column);
static const struct calc_key_place *keypad_nearest(const struct calc_layout *layout, int row, int center);
static int keypad_repeats(const struct calc_contact *contact);

/*
 * Presses at a place.
 *
 * Returns 1 when a key was there, which takes the contact.
 */
int
calc_keypad_down(
	struct calc_keypad *keypad,
	const struct calc_layout *layout,
	int32_t id,
	double x,
	double y,
	uint64_t now_us)
{
	struct calc_contact *contact;
	enum calc_key key;

	/* Only a key takes a contact. */
	key = keypad_key_under(layout, x, y);
	if (key == CALC_KEY_NONE)
		return 0;

	/* And only while another contact can be followed. */
	contact = keypad_take(keypad, id);
	if (contact == NULL)
		return 0;

	/* The contact holds the key; Backspace will repeat. */
	contact->used = 1;
	contact->id = id;
	contact->key = key;
	contact->inside = 1;
	contact->repeated = 0;
	contact->repeat_at_us = 0;
	if (key == CALC_KEY_DELETE)
		contact->repeat_at_us = now_us + KEYPAD_REPEAT_FIRST_US;

	/* Succeeded: the key is held. */
	return 1;
}

/*
 * Moves a contact, or with none held the mouse over the keys.
 *
 * Returns 1 when a key looks different.
 */
int
calc_keypad_motion(
	struct calc_keypad *keypad,
	const struct calc_layout *layout,
	int32_t id,
	double x,
	double y)
{
	struct calc_contact *contact;
	enum calc_key key;
	int inside;

	/* The key under the place, and what holds the contact. */
	key = keypad_key_under(layout, x, y);
	contact = keypad_find(keypad, id);
	if (contact == NULL) {
		/* Only the mouse shows where it is with nothing held. */
		if (id != CALC_CONTACT_MOUSE || keypad->hover == key)
			return 0;

		/* The hover goes with the mouse. */
		keypad->hover = key;

		/* Succeeded: another key is under the mouse. */
		return 1;
	}

	/* A held contact is over its key or not; back over it, a repeat starts anew. */
	inside = 0;
	if (key == contact->key)
		inside = 1;

	/* Nothing changes while it stays on the same side of the edge. */
	if (inside == contact->inside)
		return 0;

	/* The side it is on now. */
	contact->inside = inside;
	if (inside != 0 && contact->repeat_at_us != 0)
		contact->repeat_at_us = KEYPAD_REPEAT_REARM;

	/* Succeeded: the key looks different. */
	return 1;
}

/*
 * Lifts a contact and gives the key to enter.
 */
enum calc_key
calc_keypad_up(
	struct calc_keypad *keypad,
	const struct calc_layout *layout,
	int32_t id,
	double x,
	double y,
	int *took)
{
	struct calc_contact *contact;
	enum calc_key key;

	/* A contact the keypad did not take is left to others. */
	*took = 0;
	contact = keypad_find(keypad, id);
	if (contact == NULL)
		return CALC_KEY_NONE;

	/* The keypad's own contact: the lift is taken. */
	*took = 1;

	/* The place of the lift decides; the mouse goes on hovering there. */
	key = keypad_key_under(layout, x, y);
	contact->used = 0;
	if (id == CALC_CONTACT_MOUSE)
		keypad->hover = key;

	/* Nothing is entered off the key, or when it was entered while held. */
	if (key != contact->key || contact->repeated != 0)
		return CALC_KEY_NONE;

	/* Succeeded: the key is entered. */
	return key;
}

/*
 * Lets every contact and the hover go.
 */
void
calc_keypad_cancel(
	struct calc_keypad *keypad)
{
	/* The focus stays: it belongs to the keyboard. */
	memset(keypad->contacts, 0, sizeof(keypad->contacts));
	keypad->hover = CALC_KEY_NONE;
}

/*
 * Gives the key a held contact enters again now, one at a call.
 */
enum calc_key
calc_keypad_repeat(
	struct calc_keypad *keypad,
	uint64_t now_us)
{
	struct calc_contact *contact;
	int repeats;
	int i;

	/* The first due contact; a late one does not catch up. */
	for (i = 0; i < CALC_CONTACTS_MAX; i++) {
		contact = &keypad->contacts[i];
		repeats = keypad_repeats(contact);
		if (repeats == 0)
			continue;

		/* A repeat that came back over its key is timed from this look. */
		if (contact->repeat_at_us == KEYPAD_REPEAT_REARM) {
			contact->repeat_at_us = now_us + KEYPAD_REPEAT_EVERY_US;
			continue;
		}

		/* Not yet due. */
		if (now_us < contact->repeat_at_us)
			continue;

		/* The next one follows at the steady pace. */
		contact->repeat_at_us = now_us + KEYPAD_REPEAT_EVERY_US;
		contact->repeated = 1;

		/* Succeeded: the held key is entered again. */
		return contact->key;
	}

	/* Nothing is due. */
	return CALC_KEY_NONE;
}

/*
 * Gives how long until the next repeat in ms, or -1 for never.
 */
int
calc_keypad_wait(
	const struct calc_keypad *keypad,
	uint64_t now_us)
{
	const struct calc_contact *contact;
	int repeats;
	int wait;
	int least;
	int i;

	/* The soonest of the held contacts, rounded up so as not to wake early. */
	least = -1;
	for (i = 0; i < CALC_CONTACTS_MAX; i++) {
		contact = &keypad->contacts[i];
		repeats = keypad_repeats(contact);
		if (repeats == 0)
			continue;

		/* A repeat still to be timed is looked at now. */
		wait = 0;
		if (contact->repeat_at_us != KEYPAD_REPEAT_REARM && contact->repeat_at_us > now_us)
			wait = (int)((contact->repeat_at_us - now_us + 999U) / 1000U);

		/* The soonest is kept. */
		if (least < 0 || wait < least)
			least = wait;
	}

	/* Succeeded: the wait, or never. */
	return least;
}

/*
 * Tells whether a key is drawn pressed.
 */
int
calc_keypad_pressed(
	const struct calc_keypad *keypad,
	enum calc_key key)
{
	const struct calc_contact *contact;
	int i;

	/* Any contact held over the key presses it. */
	for (i = 0; i < CALC_CONTACTS_MAX; i++) {
		contact = &keypad->contacts[i];
		if (contact->used != 0 &&
		    contact->key == key &&
		    contact->inside != 0)
			return 1;
	}

	/* Succeeded: it is not pressed. */
	return 0;
}

/*
 * Moves the keyboard's focus by columns and rows, stopping at the edges.
 */
void
calc_keypad_focus_move(
	struct calc_keypad *keypad,
	const struct calc_layout *layout,
	int columns,
	int rows)
{
	const struct calc_key_place *place;
	const struct calc_key_place *next;
	int row;
	int last;

	/* A layout without keys has nowhere to go. */
	if (layout->key_count == 0)
		return;

	/* With no focus yet, the first key takes it. */
	place = keypad_place(layout, keypad->focus);
	if (place == NULL) {
		keypad->focus = layout->keys[0].key;
		return;
	}

	/* Along the row, as far as it goes. */
	if (columns != 0) {
		next = keypad_row_end(layout, place->row, place->column + columns);
		place = next;
	}

	/* To another row, at the key whose middle is nearest. */
	if (rows != 0) {
		last = layout->keys[layout->key_count - 1].row;
		row = place->row + rows;
		if (row < 0)
			row = 0;

		/* Kept inside the rows that there are. */
		if (row > last)
			row = last;

		/* The key of that row under the middle of the one left. */
		next = keypad_nearest(layout, row, 2 * place->rect.x + place->rect.width);
		place = next;
	}

	/* The focus goes to the place reached. */
	keypad->focus = place->key;
}

/* Finds the held contact of an id. */
static struct calc_contact *
keypad_find(
	struct calc_keypad *keypad,
	int32_t id)
{
	int i;

	/* Only a contact that holds a key counts. */
	for (i = 0; i < CALC_CONTACTS_MAX; i++) {
		if (keypad->contacts[i].used != 0 && keypad->contacts[i].id == id)
			return &keypad->contacts[i];
	}

	/* None is held by it. */
	return NULL;
}

/* Gives a contact for a new press of an id, or NULL when no more are followed. */
static struct calc_contact *
keypad_take(
	struct calc_keypad *keypad,
	int32_t id)
{
	struct calc_contact *contact;
	struct calc_contact *empty;
	int fingers;
	int i;

	/* A press of an id already held takes its place again. */
	contact = keypad_find(keypad, id);
	if (contact != NULL)
		return contact;

	/* A free one, and the count of the fingers held. */
	empty = NULL;
	fingers = 0;
	for (i = 0; i < CALC_CONTACTS_MAX; i++) {
		if (keypad->contacts[i].used == 0) {
			if (empty == NULL)
				empty = &keypad->contacts[i];
		} else if (keypad->contacts[i].id != CALC_CONTACT_MOUSE) {
			fingers++;
		}
	}

	/* Past the most fingers, another is not followed. */
	if (id != CALC_CONTACT_MOUSE && fingers >= KEYPAD_FINGERS_MAX)
		return NULL;

	/* Succeeded: the free contact, if any. */
	return empty;
}

/* Gives the key under a place, or CALC_KEY_NONE. */
static enum calc_key
keypad_key_under(
	const struct calc_layout *layout,
	double x,
	double y)
{
	int index;

	/* The layout tells which key, if any, is there. */
	index = calc_layout_key_at(layout, x, y);
	if (index < 0)
		return CALC_KEY_NONE;

	/* Succeeded: the key there. */
	return layout->keys[index].key;
}

/* Finds a key's place in the layout, or NULL. */
static const struct calc_key_place *
keypad_place(
	const struct calc_layout *layout,
	enum calc_key key)
{
	int i;

	/* Each key stands in the layout once. */
	for (i = 0; i < layout->key_count; i++) {
		if (layout->keys[i].key == key)
			return &layout->keys[i];
	}

	/* The layout does not show it. */
	return NULL;
}

/* Gives the place in a row at a column, kept within the row. */
static const struct calc_key_place *
keypad_row_end(
	const struct calc_layout *layout,
	int row,
	int column)
{
	const struct calc_key_place *found;
	const struct calc_key_place *place;
	int i;

	/* The furthest key of the row not past the column, or the row's first. */
	found = NULL;
	for (i = 0; i < layout->key_count; i++) {
		place = &layout->keys[i];
		if (place->row != row)
			continue;

		/* The first of the row, then each one not past the column. */
		if (found == NULL || place->column <= column)
			found = place;
	}

	/* Succeeded: the row has a key. */
	return found;
}

/* Gives the key of a row whose middle, twice over, is nearest to center. */
static const struct calc_key_place *
keypad_nearest(
	const struct calc_layout *layout,
	int row,
	int center)
{
	const struct calc_key_place *found;
	const struct calc_key_place *place;
	int distance;
	int least;
	int i;

	/* The first key stands for a row with none. */
	found = &layout->keys[0];
	least = -1;
	for (i = 0; i < layout->key_count; i++) {
		place = &layout->keys[i];
		if (place->row != row)
			continue;

		/* How far the key's middle is, on either side. */
		distance = 2 * place->rect.x + place->rect.width - center;
		if (distance < 0)
			distance = -distance;

		/* The nearer key is kept; of two as near, the first. */
		if (least < 0 || distance < least) {
			least = distance;
			found = place;
		}
	}

	/* Succeeded: the nearest key. */
	return found;
}

/* Tells whether a contact repeats its key while held. */
static int
keypad_repeats(
	const struct calc_contact *contact)
{
	/* Only a timed contact that is over its key. */
	if (contact->used == 0 ||
	    contact->inside == 0 ||
	    contact->repeat_at_us == 0)
		return 0;

	/* Succeeded: it repeats. */
	return 1;
}
