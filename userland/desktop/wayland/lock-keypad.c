/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The PIN's keypad (lock-keypad.h).
 *
 * The digits, three keys a row:
 *
 *   1 2 3 / 4 5 6 / 7 8 9 / ABC 0 <-      (a security key's PIN)
 *   1 2 3 / 4 5 6 / 7 8 9 / OK  0 <-      (the PIN's four to six digits)
 *
 * The letters, ten key widths a row:
 *
 *   q w e r t y u i o p / a s d f g h j k l / Shift z x c v b n m <- / 123 #+= space OK
 *
 * The first face of symbols:
 *
 *   ! @ # $ % ^ & * ( ) / - _ = + ; : ' " , / 1/2 . / ? < > ~ ` <- / 123 ABC space OK
 *
 * The second:
 *
 *   [ ] { } \ | / (nothing) / 2/2 <- / 123 ABC space OK
 *
 * Shift makes the next letter a capital (pressed twice it stays until
 * pressed again); "123" goes back to the digits, "#+=" to the symbols, "ABC"
 * to the letters, and "1/2" and "2/2" turn between the two faces of symbols.
 */

#include "lock-keypad.h"

#include <stdio.h>
#include <string.h>

/* The letters' rows. */
static const char *const keypad_letter_rows[3] = {
	"qwertyuiop",
	"asdfghjkl",
	"zxcvbnm"
};

/* The first face of symbols: its three rows. */
static const char *const keypad_symbol_rows[3] = {
	"!@#$%^&*()",
	"-_=+;:'\",",
	"./?<>~`"
};

/* The second face of symbols: its one row. */
static const char keypad_more_row[] = "[]{}\\|";

/* The labels of the keys that are not characters (the arrows from the glyph cache, as Log In's). */
#define KEYPAD_LABEL_BACKSPACE	"\xe2\x86\x90"
#define KEYPAD_LABEL_SHIFT	"\xe2\x86\x91"

static void keypad_key(struct kwl_keypad_key *keys, size_t capacity, size_t *count, int32_t x, int32_t y, int32_t width, enum kwl_keypad_action action, char character, const char *label);
static void keypad_digits(const struct kwl_keypad *pad, int32_t x, int32_t y, int32_t width, struct kwl_keypad_key *keys, size_t capacity, size_t *count);
static void keypad_letters(const struct kwl_keypad *pad, int32_t x, int32_t y, int32_t width, struct kwl_keypad_key *keys, size_t capacity, size_t *count);
static void keypad_symbols(int32_t x, int32_t y, int32_t width, struct kwl_keypad_key *keys, size_t capacity, size_t *count);
static void keypad_more(int32_t x, int32_t y, int32_t width, struct kwl_keypad_key *keys, size_t capacity, size_t *count);
static void keypad_row(const char *characters, int32_t start, int32_t row_y, int32_t unit, struct kwl_keypad_key *keys, size_t capacity, size_t *count);
static void keypad_bottom(int32_t x, int32_t y, int32_t width, enum kwl_keypad_action action, const char *label, struct kwl_keypad_key *keys, size_t capacity, size_t *count);

/* Starts a keypad on its digits, lower case; digits_only for the PIN. */
void
kwl_keypad_reset(
	struct kwl_keypad *pad,
	unsigned digits_only)
{
	/* The digits. */
	memset(pad, 0, sizeof(*pad));
	pad->digits_only = digits_only;
}

/* Gives the keypad's height: its rows and the gaps between them. */
int32_t
kwl_keypad_height(void)
{
	/* Four rows. */
	return KWL_KEYPAD_ROWS * KWL_KEYPAD_KEY + (KWL_KEYPAD_ROWS - 1) * KWL_KEYPAD_GAP;
}

/*
 * Lays the keypad out from (x, y), width wide, into keys (at most
 * capacity).  Returns how many keys there are.
 */
size_t
kwl_keypad_layout(
	const struct kwl_keypad *pad,
	int32_t x,
	int32_t y,
	int32_t width,
	struct kwl_keypad_key *keys,
	size_t capacity)
{
	size_t count;

	/* The PIN has the digits alone, whatever the face. */
	count = 0U;
	if (pad->digits_only) {
		keypad_digits(pad, x, y, width, keys, capacity, &count);
		return count;
	}

	/* The face shown. */
	switch (pad->face) {
	case KWL_KEYPAD_FACE_LETTERS:
		keypad_letters(pad, x, y, width, keys, capacity, &count);
		break;
	case KWL_KEYPAD_FACE_SYMBOLS:
		keypad_symbols(x, y, width, keys, capacity, &count);
		break;
	case KWL_KEYPAD_FACE_MORE:
		keypad_more(x, y, width, keys, capacity, &count);
		break;
	default:
		keypad_digits(pad, x, y, width, keys, capacity, &count);
		break;
	}

	/* Succeeded: the keys. */
	return count;
}

/* Gives the index of the key at (x, y), or -1. */
int
kwl_keypad_hit(
	const struct kwl_keypad_key *keys,
	size_t count,
	int32_t x,
	int32_t y)
{
	const int32_t *rect;
	size_t index;

	/* Each key's rectangle. */
	for (index = 0U; index < count; index++) {
		rect = keys[index].rect;
		if (x < rect[0] || y < rect[1])
			continue;
		if (x >= rect[0] + rect[2] || y >= rect[1] + rect[3])
			continue;
		return (int)index;
	}

	/* None. */
	return -1;
}

/*
 * Presses a key: the keys that turn the face and Shift change the keypad; a
 * character is given in *character (a capital once, after Shift).
 * Returns what the caller is to do (KWL_KEYPAD_CHARACTER, _BACKSPACE,
 * _ENTER) or what the keypad did.
 */
enum kwl_keypad_action
kwl_keypad_press(
	struct kwl_keypad *pad,
	const struct kwl_keypad_key *key,
	char *character)
{
	/* What the key does. */
	*character = '\0';
	switch (key->action) {
	case KWL_KEYPAD_CHARACTER:
		/* Its character, a capital after Shift (Shift once lasts one letter). */
		*character = key->character;
		if (pad->upper != 0U && key->character >= 'a' && key->character <= 'z')
			*character = (char)(key->character - 'a' + 'A');
		if (pad->upper == 1U)
			pad->upper = 0U;
		break;
	case KWL_KEYPAD_LETTERS:
		/* The letters, lower case. */
		pad->face = KWL_KEYPAD_FACE_LETTERS;
		pad->upper = 0U;
		break;
	case KWL_KEYPAD_DIGITS:
		/* The digits. */
		pad->face = KWL_KEYPAD_FACE_DIGITS;
		pad->upper = 0U;
		break;
	case KWL_KEYPAD_SYMBOLS:
		/* The first face of symbols. */
		pad->face = KWL_KEYPAD_FACE_SYMBOLS;
		pad->upper = 0U;
		break;
	case KWL_KEYPAD_MORE:
		/* The second face of symbols. */
		pad->face = KWL_KEYPAD_FACE_MORE;
		pad->upper = 0U;
		break;
	case KWL_KEYPAD_SHIFT:
		/* Off, once, then locked, then off again. */
		pad->upper = (pad->upper + 1U) % 3U;
		break;
	default:
		break;
	}

	/* Succeeded: what the key does. */
	return key->action;
}

/* Adds one key, while there is room. */
static void
keypad_key(
	struct kwl_keypad_key *keys,
	size_t capacity,
	size_t *count,
	int32_t x,
	int32_t y,
	int32_t width,
	enum kwl_keypad_action action,
	char character,
	const char *label)
{
	struct kwl_keypad_key *key;

	/* No room. */
	if (*count >= capacity)
		return;

	/* The key. */
	key = &keys[*count];
	memset(key, 0, sizeof(*key));
	key->rect[0] = x;
	key->rect[1] = y;
	key->rect[2] = width;
	key->rect[3] = KWL_KEYPAD_KEY;
	key->action = action;
	key->character = character;
	(void)snprintf(key->label, sizeof(key->label), "%s", label);
	(*count)++;
}

/* Lays the digits out: three a row, and the row of ABC (or OK), 0 and Backspace. */
static void
keypad_digits(
	const struct kwl_keypad *pad,
	int32_t x,
	int32_t y,
	int32_t width,
	struct kwl_keypad_key *keys,
	size_t capacity,
	size_t *count)
{
	char label[2];
	int32_t key_width;
	int32_t row_y;
	int32_t column;
	int32_t row;

	/* Three keys a row, the gaps between them. */
	key_width = (width - 2 * KWL_KEYPAD_GAP) / 3;

	/* 1 to 9. */
	for (row = 0; row < 3; row++) {
		row_y = y + row * (KWL_KEYPAD_KEY + KWL_KEYPAD_GAP);
		for (column = 0; column < 3; column++) {
			label[0] = (char)('1' + row * 3 + column);
			label[1] = '\0';
			keypad_key(keys, capacity, count, x + column * (key_width + KWL_KEYPAD_GAP), row_y, key_width, KWL_KEYPAD_CHARACTER,
			    label[0], label);
		}
	}

	/* The last row: the letters (or OK for the PIN), 0, Backspace. */
	row_y = y + 3 * (KWL_KEYPAD_KEY + KWL_KEYPAD_GAP);
	if (pad->digits_only) {
		keypad_key(keys, capacity, count, x, row_y, key_width, KWL_KEYPAD_ENTER, '\0', "OK");
	} else {
		keypad_key(keys, capacity, count, x, row_y, key_width, KWL_KEYPAD_LETTERS, '\0', "ABC");
	}

	/* 0 and Backspace. */
	keypad_key(keys, capacity, count, x + key_width + KWL_KEYPAD_GAP, row_y, key_width, KWL_KEYPAD_CHARACTER, '0', "0");
	keypad_key(keys, capacity, count, x + 2 * (key_width + KWL_KEYPAD_GAP), row_y, key_width, KWL_KEYPAD_BACKSPACE, '\0',
	    KEYPAD_LABEL_BACKSPACE);
}

/* Lays the letters out: three rows of letters (Shift and Backspace in the third), then 123, #+=, space and OK. */
static void
keypad_letters(
	const struct kwl_keypad *pad,
	int32_t x,
	int32_t y,
	int32_t width,
	struct kwl_keypad_key *keys,
	size_t capacity,
	size_t *count)
{
	const char *letters;
	char label[2];
	int32_t unit;
	int32_t key_width;
	int32_t start;
	int32_t row_y;
	int32_t row;
	size_t length;
	size_t index;

	/* Ten key widths a row. */
	unit = (width + KWL_KEYPAD_GAP) / 10;
	key_width = unit - KWL_KEYPAD_GAP;

	/* Each row of letters, centred; the third between Shift and Backspace. */
	for (row = 0; row < 3; row++) {
		letters = keypad_letter_rows[row];
		length = strlen(letters);
		row_y = y + row * (KWL_KEYPAD_KEY + KWL_KEYPAD_GAP);
		start = x + (int32_t)(10U - length) * unit / 2;
		if (row == 2) {
			keypad_key(keys, capacity, count, x, row_y, unit + unit / 2 - KWL_KEYPAD_GAP, KWL_KEYPAD_SHIFT, '\0', KEYPAD_LABEL_SHIFT);
			start = x + unit + unit / 2;
		}

		/* Its letters, a capital's label after Shift. */
		for (index = 0U; index < length; index++) {
			label[0] = letters[index];
			if (pad->upper != 0U)
				label[0] = (char)(letters[index] - 'a' + 'A');
			label[1] = '\0';
			keypad_key(keys, capacity, count, start + (int32_t)index * unit, row_y, key_width, KWL_KEYPAD_CHARACTER, letters[index],
			    label);
		}

		/* Backspace at the third row's end. */
		if (row == 2) {
			keypad_key(keys, capacity, count, start + (int32_t)length * unit, row_y, x + width - (start + (int32_t)length * unit),
			    KWL_KEYPAD_BACKSPACE, '\0', KEYPAD_LABEL_BACKSPACE);
		}
	}

	/* The last row: back to the digits, the symbols, a space, and OK. */
	row_y = y + 3 * (KWL_KEYPAD_KEY + KWL_KEYPAD_GAP);
	keypad_bottom(x, row_y, width, KWL_KEYPAD_SYMBOLS, "#+=", keys, capacity, count);
}

/* Lays the first face of symbols out: two rows of symbols, the third between "1/2" and Backspace, then 123, ABC, space and OK. */
static void
keypad_symbols(
	int32_t x,
	int32_t y,
	int32_t width,
	struct kwl_keypad_key *keys,
	size_t capacity,
	size_t *count)
{
	int32_t unit;
	int32_t start;
	int32_t row_y;
	int32_t row;
	size_t length;

	/* Ten key widths a row. */
	unit = (width + KWL_KEYPAD_GAP) / 10;

	/* The first two rows, centred. */
	for (row = 0; row < 2; row++) {
		length = strlen(keypad_symbol_rows[row]);
		row_y = y + row * (KWL_KEYPAD_KEY + KWL_KEYPAD_GAP);
		start = x + (int32_t)(10U - length) * unit / 2;
		keypad_row(keypad_symbol_rows[row], start, row_y, unit, keys, capacity, count);
	}

	/* The third row: the next face, its symbols, and Backspace. */
	row_y = y + 2 * (KWL_KEYPAD_KEY + KWL_KEYPAD_GAP);
	keypad_key(keys, capacity, count, x, row_y, unit + unit / 2 - KWL_KEYPAD_GAP, KWL_KEYPAD_MORE, '\0', "1/2");
	start = x + unit + unit / 2;
	keypad_row(keypad_symbol_rows[2], start, row_y, unit, keys, capacity, count);
	start += (int32_t)strlen(keypad_symbol_rows[2]) * unit;
	keypad_key(keys, capacity, count, start, row_y, x + width - start, KWL_KEYPAD_BACKSPACE, '\0', KEYPAD_LABEL_BACKSPACE);

	/* The last row: back to the digits or the letters, a space, and OK. */
	row_y = y + 3 * (KWL_KEYPAD_KEY + KWL_KEYPAD_GAP);
	keypad_bottom(x, row_y, width, KWL_KEYPAD_LETTERS, "ABC", keys, capacity, count);
}

/* Lays the second face of symbols out: one row of symbols, "2/2" and Backspace where the first face has them, then 123, ABC, space and OK. */
static void
keypad_more(
	int32_t x,
	int32_t y,
	int32_t width,
	struct kwl_keypad_key *keys,
	size_t capacity,
	size_t *count)
{
	int32_t unit;
	int32_t start;
	int32_t row_y;

	/* Ten key widths a row. */
	unit = (width + KWL_KEYPAD_GAP) / 10;

	/* The row of symbols, centred; the second row is empty. */
	start = x + (int32_t)(10U - strlen(keypad_more_row)) * unit / 2;
	keypad_row(keypad_more_row, start, y, unit, keys, capacity, count);

	/* The third row: the face before, and Backspace at the end. */
	row_y = y + 2 * (KWL_KEYPAD_KEY + KWL_KEYPAD_GAP);
	keypad_key(keys, capacity, count, x, row_y, unit + unit / 2 - KWL_KEYPAD_GAP, KWL_KEYPAD_SYMBOLS, '\0', "2/2");
	start = x + unit + unit / 2 + 7 * unit;
	keypad_key(keys, capacity, count, start, row_y, x + width - start, KWL_KEYPAD_BACKSPACE, '\0', KEYPAD_LABEL_BACKSPACE);

	/* The last row: back to the digits or the letters, a space, and OK. */
	row_y = y + 3 * (KWL_KEYPAD_KEY + KWL_KEYPAD_GAP);
	keypad_bottom(x, row_y, width, KWL_KEYPAD_LETTERS, "ABC", keys, capacity, count);
}

/* Lays a key for each of characters side by side from start, one unit apart. */
static void
keypad_row(
	const char *characters,
	int32_t start,
	int32_t row_y,
	int32_t unit,
	struct kwl_keypad_key *keys,
	size_t capacity,
	size_t *count)
{
	char label[2];
	size_t index;

	/* Each character is its own label. */
	for (index = 0U; characters[index] != '\0'; index++) {
		label[0] = characters[index];
		label[1] = '\0';
		keypad_key(keys, capacity, count, start + (int32_t)index * unit, row_y, unit - KWL_KEYPAD_GAP, KWL_KEYPAD_CHARACTER, characters[index], label);
	}
}

/*
 * Lays the last row of the letters and the symbols out: 123 (two key widths),
 * the key that turns to another face (two), a space (three and a half) and OK
 * (two and a half, up to the right edge).
 */
static void
keypad_bottom(
	int32_t x,
	int32_t y,
	int32_t width,
	enum kwl_keypad_action action,
	const char *label,
	struct kwl_keypad_key *keys,
	size_t capacity,
	size_t *count)
{
	int32_t unit;
	int32_t space;
	int32_t enter;

	/* Ten key widths a row. */
	unit = (width + KWL_KEYPAD_GAP) / 10;

	/* Where the space and OK start. */
	space = x + 4 * unit;
	enter = x + 15 * unit / 2;

	/* The four keys; a space has no label, the drawing gives it a mark. */
	keypad_key(keys, capacity, count, x, y, 2 * unit - KWL_KEYPAD_GAP, KWL_KEYPAD_DIGITS, '\0', "123");
	keypad_key(keys, capacity, count, x + 2 * unit, y, 2 * unit - KWL_KEYPAD_GAP, action, '\0', label);
	keypad_key(keys, capacity, count, space, y, enter - space - KWL_KEYPAD_GAP, KWL_KEYPAD_CHARACTER, ' ', "");
	keypad_key(keys, capacity, count, enter, y, x + width - enter, KWL_KEYPAD_ENTER, '\0', "OK");
}
