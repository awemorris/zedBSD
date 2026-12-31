/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The keys of the keypad and the typed characters, turned into what the
 * calculator does.  "=" tells when it made a calculation, which the window
 * puts into the history.  Letters typed in Scientific spell the names of the
 * functions and constants (names.c), which every other key settles first.
 */

#include "input.h"

#include "names.h"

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

/*
 * One key of one item, and the item with "inv".
 */
struct input_key {
	enum calc_key key;
	enum calc_kind kind;
	enum calc_kind inverse;
};

/*
 * The keys that press one item.  It never changes.
 */
static const struct input_key input_keys[] = {
	{CALC_KEY_POINT, CALC_POINT, CALC_POINT},
	{CALC_KEY_ADD, CALC_ADD, CALC_ADD},
	{CALC_KEY_SUBTRACT, CALC_SUBTRACT, CALC_SUBTRACT},
	{CALC_KEY_MULTIPLY, CALC_MULTIPLY, CALC_MULTIPLY},
	{CALC_KEY_DIVIDE, CALC_DIVIDE, CALC_DIVIDE},
	{CALC_KEY_PERCENT, CALC_PERCENT, CALC_PERCENT},
	{CALC_KEY_PI, CALC_PI, CALC_PI},
	{CALC_KEY_EULER, CALC_EULER, CALC_EULER},
	{CALC_KEY_FACTORIAL, CALC_FACTORIAL, CALC_FACTORIAL},
	{CALC_KEY_SQUARE, CALC_SQUARE, CALC_SQUARE},
	{CALC_KEY_SIN, CALC_SIN, CALC_ARCSIN},
	{CALC_KEY_COS, CALC_COS, CALC_ARCCOS},
	{CALC_KEY_TAN, CALC_TAN, CALC_ARCTAN},
	{CALC_KEY_SINH, CALC_SINH, CALC_ARSINH},
	{CALC_KEY_COSH, CALC_COSH, CALC_ARCOSH},
	{CALC_KEY_TANH, CALC_TANH, CALC_ARTANH},
	{CALC_KEY_LN, CALC_LN, CALC_LN},
	{CALC_KEY_LOG, CALC_LOG, CALC_LOG},
	{CALC_KEY_LOG2, CALC_LOG2, CALC_LOG2},
	{CALC_KEY_POWER, CALC_POWER, CALC_POWER},
	{CALC_KEY_ROOT, CALC_ROOT, CALC_ROOT},
	{CALC_KEY_SQUARE_ROOT, CALC_SQUARE_ROOT, CALC_SQUARE_ROOT},
	{CALC_KEY_CUBE_ROOT, CALC_CUBE_ROOT, CALC_CUBE_ROOT},
	{CALC_KEY_ABSOLUTE, CALC_ABSOLUTE, CALC_ABSOLUTE},
	{CALC_KEY_EXPONENT, CALC_EXPONENT, CALC_EXPONENT}
};

/* The items of x^3, 1/x and e to the x. */
static const struct calc_item input_cube[] = {{CALC_POWER, 0U}, {CALC_DIGIT, 3U}};
static const struct calc_item input_reciprocal[] = {{CALC_POWER, 0U}, {CALC_SUBTRACT, 0U}, {CALC_DIGIT, 1U}};
static const struct calc_item input_exponential[] = {{CALC_EULER, 0U}, {CALC_POWER, 0U}, {CALC_OPEN, 0U}};

/* Ten to the x, with the times sign that goes before it after an operand. */
static const struct calc_item input_ten[] = {
	{CALC_MULTIPLY, 0U}, {CALC_DIGIT, 1U}, {CALC_DIGIT, 0U}, {CALC_POWER, 0U}, {CALC_OPEN, 0U}
};

static enum calc_did input_dispatch(struct calc_engine *engine, enum calc_key key, int inverse);
static enum calc_did input_items(struct calc_engine *engine, const struct calc_item *items, int count);
static enum calc_did input_ten_power(struct calc_engine *engine);
static enum calc_did input_letter(struct calc_engine *engine, int letter, int scientific);
static enum calc_did input_character_press(struct calc_engine *engine, const char *text);
static enum calc_did input_press(struct calc_engine *engine, enum calc_kind kind, unsigned detail);
static enum calc_did input_equals(struct calc_engine *engine);
static enum calc_did input_changed(int changed);

/*
 * Enters a key of the keypad.
 *
 * The letters typed before are first made into their name.  The keys that
 * change what the window shows do nothing here.
 */
enum calc_did
calc_input_key(
	struct calc_engine *engine,
	enum calc_key key,
	int inverse)
{
	enum calc_name name;
	enum calc_did did;
	int used;

	/* A key that enters nothing into the calculator. */
	if (key == CALC_KEY_NONE ||
	    key == CALC_KEY_INVERSE ||
	    key == CALC_KEY_UNIT ||
	    key == CALC_KEY_FUNCTIONS ||
	    key == CALC_KEY_DIGITS)
		return CALC_DID_NOTHING;

	/* The name typed before is a change even where the key does nothing. */
	name = calc_names_settle(engine, 0, &used);
	did = input_dispatch(engine, key, inverse);
	if (did == CALC_DID_NOTHING && name != CALC_NAME_NONE)
		return CALC_DID_CHANGE;

	/* Succeeded: tells what the key did. */
	return did;
}

/*
 * Enters a typed character.
 *
 * A letter goes on a name (only for Scientific); any other character first
 * makes the letters before into their name.  A text of more than one
 * character is not taken.
 */
enum calc_did
calc_input_text(
	struct calc_engine *engine,
	const char *text,
	int scientific)
{
	enum calc_name name;
	enum calc_did did;
	int letter;
	int next;
	int used;
	int order;

	/* A letter but "x", which is always the times sign. */
	letter = (unsigned char)text[0];
	if (text[0] != '\0' &&
	    text[1] == '\0' &&
	    letter != 'x' &&
	    letter != 'X' &&
	    ((letter >= 'a' && letter <= 'z') ||
	     (letter >= 'A' && letter <= 'Z'))) {
		did = input_letter(engine, letter, scientific);
		return did;
	}

	/* The name may take the character into it, as "log" takes 2; a function has its parenthesis. */
	next = 0;
	if (text[0] != '\0' && text[1] == '\0')
		next = letter;

	/* A character the name took presses nothing more. */
	name = calc_names_settle(engine, next, &used);
	if (used != 0 ||
	    (name == CALC_NAME_FUNCTION && next == '('))
		return CALC_DID_CHANGE;

	/* "=" works the expression out; any other character presses its item. */
	order = strcmp(text, "=");
	if (order == 0)
		did = input_equals(engine);
	else
		did = input_character_press(engine, text);

	/* The name made is a change even where the character does nothing. */
	if (did == CALC_DID_NOTHING && name != CALC_NAME_NONE)
		return CALC_DID_CHANGE;

	/* Succeeded: tells what the character did. */
	return did;
}

/* Presses what a key stands for. */
static enum calc_did
input_dispatch(
	struct calc_engine *engine,
	enum calc_key key,
	int inverse)
{
	const struct input_key *found;
	enum calc_kind kind;
	enum calc_did did;
	int changed;
	size_t i;

	/* The digits press their item. */
	if (key >= CALC_KEY_0 && key <= CALC_KEY_9) {
		did = input_press(engine, CALC_DIGIT, (unsigned)(key - CALC_KEY_0));
		return did;
	}

	/* The keys of one item. */
	for (i = 0; i < sizeof(input_keys) / sizeof(input_keys[0]); i++) {
		found = &input_keys[i];
		if (found->key != key)
			continue;

		/* With "inv", the key presses its other item. */
		kind = found->kind;
		if (inverse != 0)
			kind = found->inverse;

		/* Succeeded: the item is pressed. */
		did = input_press(engine, kind, 0U);
		return did;
	}

	/* The keys of several items, and those that act on the expression. */
	switch (key) {
	case CALC_KEY_CUBE:
		did = input_items(engine, input_cube, (int)(sizeof(input_cube) / sizeof(input_cube[0])));
		break;
	case CALC_KEY_RECIPROCAL:
		did = input_items(engine, input_reciprocal, (int)(sizeof(input_reciprocal) / sizeof(input_reciprocal[0])));
		break;
	case CALC_KEY_EXP:
		did = input_items(engine, input_exponential, (int)(sizeof(input_exponential) / sizeof(input_exponential[0])));
		break;
	case CALC_KEY_TEN:
		did = input_ten_power(engine);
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

	/* Succeeded: what the key did. */
	return did;
}

/* Puts several items in at once. */
static enum calc_did
input_items(
	struct calc_engine *engine,
	const struct calc_item *items,
	int count)
{
	enum calc_did did;
	int changed;

	/* The engine takes the items as one press. */
	changed = calc_engine_press_items(engine, 0, items, count);
	did = input_changed(changed);

	/* Succeeded: what they did. */
	return did;
}

/* Ten to the x: after an operand it is multiplied with it. */
static enum calc_did
input_ten_power(
	struct calc_engine *engine)
{
	const struct calc_expression *expression;
	enum calc_did did;
	int ends;
	int skip;
	int count;

	/* The times sign goes in only after an operand typed. */
	expression = &engine->expression;
	ends = 0;
	if (engine->answered == 0 && expression->caret > 0)
		ends = calc_kind_ends((enum calc_kind)expression->items[expression->caret - 1].kind);

	/* Without an operand before it, the table's first item is skipped. */
	skip = 1;
	if (ends != 0)
		skip = 0;

	/* The table without its times sign, or the whole of it. */
	count = (int)(sizeof(input_ten) / sizeof(input_ten[0])) - skip;
	did = input_items(engine, input_ten + skip, count);

	/* Succeeded: what they did. */
	return did;
}

/* Types a letter of a name. */
static enum calc_did
input_letter(
	struct calc_engine *engine,
	int letter,
	int scientific)
{
	enum calc_did did;
	int changed;

	/* Basic has no names to type. */
	if (scientific == 0)
		return CALC_DID_NOTHING;

	/* The letter goes on the name being typed. */
	changed = calc_names_type(engine, letter);
	did = input_changed(changed);

	/* Succeeded: what the letter did. */
	return did;
}

/* Presses the item of a typed character. */
static enum calc_did
input_character_press(
	struct calc_engine *engine,
	const char *text)
{
	const struct input_character *character;
	enum calc_did did;
	int order;
	size_t i;

	/* Looks the character up in the table. */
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

	/* The engine says whether the expression took it. */
	changed = calc_engine_press(engine, kind, detail);
	did = input_changed(changed);

	/* Succeeded: what the item did. */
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

	/* The same answer or failure still showing is no change. */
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
