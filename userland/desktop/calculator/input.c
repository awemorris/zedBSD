/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The keys of the keypad and the typed characters, turned into what the
 * calculator does.  "=" tells when it made a calculation, which the window
 * puts into the history.
 */

#include "input.h"

#include <string.h>

/*
 * One typed character and the item it presses.
 */
struct input_character {
	const char *text;	/* UTF-8. */
	enum calc_kind kind;
	unsigned detail;
};

/*
 * The characters that press an item.  It never changes.
 */
static const struct input_character input_characters[] = {
	{"0", CALC_DIGIT, 0U}, {"1", CALC_DIGIT, 1U}, {"2", CALC_DIGIT, 2U}, {"3", CALC_DIGIT, 3U},
	{"4", CALC_DIGIT, 4U}, {"5", CALC_DIGIT, 5U}, {"6", CALC_DIGIT, 6U}, {"7", CALC_DIGIT, 7U},
	{"8", CALC_DIGIT, 8U}, {"9", CALC_DIGIT, 9U},
	{".", CALC_POINT, 0U}, {",", CALC_POINT, 0U},
	{"+", CALC_ADD, 0U}, {"-", CALC_SUBTRACT, 0U},
	{"*", CALC_MULTIPLY, 0U}, {"x", CALC_MULTIPLY, 0U}, {"X", CALC_MULTIPLY, 0U},
	{"\xc3\x97", CALC_MULTIPLY, 0U},	/* the times sign */
	{"/", CALC_DIVIDE, 0U},
	{"\xc3\xb7", CALC_DIVIDE, 0U},		/* the division sign */
	{"^", CALC_POWER, 0U},
	{"(", CALC_OPEN, 0U}, {")", CALC_CLOSE, 0U},
	{"%", CALC_PERCENT, 0U}, {"!", CALC_FACTORIAL, 0U}
};

static enum calc_did input_press(struct calc_engine *engine, enum calc_kind kind, unsigned detail);
static enum calc_did input_equals(struct calc_engine *engine);
static enum calc_did input_changed(int changed);

/*
 * Enters a key of the keypad.
 */
enum calc_did
calc_input_key(
	struct calc_engine *engine,
	enum calc_key key)
{
	enum calc_did did;
	int changed;

	/* The digits press their item, and the other keys what they stand for. */
	if (key >= CALC_KEY_0 && key <= CALC_KEY_9) {
		did = input_press(engine, CALC_DIGIT, (unsigned)(key - CALC_KEY_0));
		return did;
	}

	switch (key) {
	case CALC_KEY_POINT:
		did = input_press(engine, CALC_POINT, 0U);
		break;
	case CALC_KEY_ADD:
		did = input_press(engine, CALC_ADD, 0U);
		break;
	case CALC_KEY_SUBTRACT:
		did = input_press(engine, CALC_SUBTRACT, 0U);
		break;
	case CALC_KEY_MULTIPLY:
		did = input_press(engine, CALC_MULTIPLY, 0U);
		break;
	case CALC_KEY_DIVIDE:
		did = input_press(engine, CALC_DIVIDE, 0U);
		break;
	case CALC_KEY_PERCENT:
		did = input_press(engine, CALC_PERCENT, 0U);
		break;
	case CALC_KEY_PARENTHESIS:
		changed = calc_engine_press_parenthesis(engine);
		did = input_changed(changed);
		break;
	case CALC_KEY_CLEAR:
		changed = calc_engine_clear(engine);
		did = input_changed(changed);
		break;
	case CALC_KEY_DELETE:
		changed = calc_engine_delete_before(engine);
		did = input_changed(changed);
		break;
	case CALC_KEY_EQUALS:
		did = input_equals(engine);
		break;
	default:
		did = CALC_DID_NOTHING;
		break;
	}

	return did;
}

/*
 * Enters a typed character.
 *
 * A text of more than one character is not taken.
 */
enum calc_did
calc_input_text(
	struct calc_engine *engine,
	const char *text)
{
	const struct input_character *character;
	enum calc_did did;
	int order;
	size_t i;

	/* "=" works the expression out. */
	order = strcmp(text, "=");
	if (order == 0) {
		did = input_equals(engine);
		return did;
	}

	/* Any other character presses its item. */
	for (i = 0; i < sizeof(input_characters) / sizeof(input_characters[0]); i++) {
		character = &input_characters[i];
		order = strcmp(text, character->text);
		if (order == 0) {
			did = input_press(engine, character->kind, character->detail);
			return did;
		}
	}

	/* The calculator does not take it. */
	return CALC_DID_NOTHING;
}

/* Presses an item and tells whether it changed anything. */
static enum calc_did
input_press(
	struct calc_engine *engine,
	enum calc_kind kind,
	unsigned detail)
{
	enum calc_did did;
	int changed;

	changed = calc_engine_press(engine, kind, detail);
	did = input_changed(changed);

	return did;
}

/* Presses "=" and tells whether it made a calculation or changed what shows. */
static enum calc_did
input_equals(
	struct calc_engine *engine)
{
	enum calc_status failure;
	int answered;
	int made;

	/* What shows before, to tell a change from nothing. */
	answered = engine->answered;
	failure = engine->failure;
	made = calc_engine_equals(engine);
	if (made != 0)
		return CALC_DID_ANSWER;
	if (engine->answered == answered && engine->failure == failure)
		return CALC_DID_NOTHING;

	/* Succeeded: an answer of one number or a failure shows. */
	return CALC_DID_CHANGE;
}

/* Gives what a change or none did. */
static enum calc_did
input_changed(
	int changed)
{
	if (changed == 0)
		return CALC_DID_NOTHING;

	/* Succeeded: something changed. */
	return CALC_DID_CHANGE;
}
