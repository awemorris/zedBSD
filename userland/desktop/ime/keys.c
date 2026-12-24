/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The keys the input method hears: evdev codes to the characters of the US
 * layout, and the seat's modifier bits to the engines' (plan/ws095/design.md
 * section 5).  The table is Terminal's (terminal/keys.c), as the compositor's
 * keymap is the US one.
 */

#include "program.h"

/* How many codes the character tables cover (up to the space bar). */
#define KEYS_TABLE_SIZE		58U

/* The seat's modifier bits (the compositor's input.c: shift, control, alt, meta). */
#define KEYS_SEAT_SHIFT		0x01U
#define KEYS_SEAT_CONTROL	0x04U
#define KEYS_SEAT_ALT		0x08U
#define KEYS_SEAT_META		0x40U

/* The seat's Num Lock bit, among the locked modifiers. */
#define KEYS_SEAT_NUM_LOCK	0x10U

/* The evdev codes of the numeric keypad: the asterisk, the block from 7 to the point, and the slash. */
#define KEYS_KEYPAD_ASTERISK	55U
#define KEYS_KEYPAD_FIRST	71U
#define KEYS_KEYPAD_LAST	83U
#define KEYS_KEYPAD_SLASH	98U

/*
 * The character each key types without shift, by evdev code; 0 for a key
 * that types none.
 */
static const char keys_plain[KEYS_TABLE_SIZE] = {
	0, 0, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', 0, 0,
	'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', 0, 0,
	'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0, '\\',
	'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0, '*', 0, ' '
};

/* The character each key types with shift, by evdev code. */
static const char keys_shifted[KEYS_TABLE_SIZE] = {
	0, 0, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', 0, 0,
	'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', 0, 0,
	'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0, '|',
	'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0, '*', 0, ' '
};

/* The character each key of the keypad's block types with Num Lock on, from KEYS_KEYPAD_FIRST. */
static const char keys_keypad[KEYS_KEYPAD_LAST - KEYS_KEYPAD_FIRST + 1U] = {
	'7', '8', '9', '-', '4', '5', '6', '+', '1', '2', '3', '0', '.'
};

/*
 * Gives the character a key types with the seat's modifiers held, or 0.
 */
uint32_t
program_key_character(
	uint32_t code,
	uint32_t modifiers)
{
	/* Keys past the tables type no character. */
	if (code >= KEYS_TABLE_SIZE)
		return 0;

	/* Shift chooses the table. */
	if ((modifiers & KEYS_SEAT_SHIFT) != 0U)
		return (unsigned char)keys_shifted[code];

	/* The plain character. */
	return (unsigned char)keys_plain[code];
}

/*
 * Tells whether a key is one of the numeric keypad's that type a character
 * (Enter is not one).
 */
int
program_key_is_keypad(
	uint32_t code)
{
	/* The asterisk and the slash stand apart from the block. */
	if (code == KEYS_KEYPAD_ASTERISK || code == KEYS_KEYPAD_SLASH)
		return 1;

	/* The block from 7 to the point. */
	if (code >= KEYS_KEYPAD_FIRST && code <= KEYS_KEYPAD_LAST)
		return 1;

	/* Any other key. */
	return 0;
}

/*
 * Gives the character a key of the numeric keypad types with the seat's
 * modifiers held and locked, or 0: the digits and the point need Num Lock,
 * which Shift turns round, as in the compositor's keymap.
 */
uint32_t
program_keypad_character(
	uint32_t code,
	uint32_t modifiers,
	uint32_t locked)
{
	uint32_t character;
	int numbers;

	/* The signs are typed whatever the locks. */
	if (code == KEYS_KEYPAD_ASTERISK)
		return '*';
	if (code == KEYS_KEYPAD_SLASH)
		return '/';

	/* Any other key is not the keypad's. */
	if (code < KEYS_KEYPAD_FIRST || code > KEYS_KEYPAD_LAST)
		return 0;

	/* The minus and the plus of the block are signs too. */
	character = (unsigned char)keys_keypad[code - KEYS_KEYPAD_FIRST];
	if (character == '-' || character == '+')
		return character;

	/* Without Num Lock the rest move the cursor. */
	numbers = (locked & KEYS_SEAT_NUM_LOCK) != 0U;
	if ((modifiers & KEYS_SEAT_SHIFT) != 0U)
		numbers = !numbers;
	if (!numbers)
		return 0;

	/* The digit or the point. */
	return character;
}

/*
 * Gives the engines' modifier bits (engine.h) for the seat's.
 */
uint32_t
program_key_modifiers(
	uint32_t modifiers)
{
	uint32_t engine_modifiers;

	/* Each held modifier in turn. */
	engine_modifiers = 0;
	if ((modifiers & KEYS_SEAT_SHIFT) != 0U)
		engine_modifiers |= IME_MOD_SHIFT;
	if ((modifiers & KEYS_SEAT_CONTROL) != 0U)
		engine_modifiers |= IME_MOD_CTRL;
	if ((modifiers & KEYS_SEAT_ALT) != 0U)
		engine_modifiers |= IME_MOD_ALT;
	if ((modifiers & KEYS_SEAT_META) != 0U)
		engine_modifiers |= IME_MOD_SUPER;

	/* The engines' bits. */
	return engine_modifiers;
}
