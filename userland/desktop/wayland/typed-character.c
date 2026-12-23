/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The character a key types (typed-character.h): the US layout's tables.
 */

#include "userland/desktop/wayland/typed-character.h"

/* How many evdev codes the tables cover (up to the space bar), and the modifiers that change a character. */
#define TYPED_KEYS		58U
#define TYPED_SHIFT		0x1U
#define TYPED_CAPS		0x2U

/* The first of the keypad's codes (its 7); the digits are typed as printed, whatever Num Lock says. */
#define TYPED_PAD_FIRST		71U

/* The characters each key types, without and with Shift (US layout); 0 for none. */
static const char typed_plain[TYPED_KEYS] = {
	0, 0, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', 0, 0,
	'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', 0, 0,
	'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0, '\\',
	'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0, 0, 0, ' '
};
static const char typed_shifted[TYPED_KEYS] = {
	0, 0, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', 0, 0,
	'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', 0, 0,
	'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0, '|',
	'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0, 0, 0, ' '
};

/* The digits of the keypad from its 7 to its 0; 0 for its minus and plus. */
static const char typed_pad[] = { '7', '8', '9', 0, '4', '5', '6', 0, '1', '2', '3', '0' };

/* Gives the character of a key: Shift turns it, and Caps Lock turns the letters the other way. */
char
kwl_typed_character(
	uint32_t key,
	uint32_t modifiers,
	uint32_t locked_modifiers)
{
	char character;
	int shift;

	/* The keypad's digits, which no modifier changes. */
	if (key >= TYPED_PAD_FIRST && key - TYPED_PAD_FIRST < sizeof(typed_pad))
		return typed_pad[key - TYPED_PAD_FIRST];

	/* Keys beyond the tables type nothing. */
	if (key >= TYPED_KEYS)
		return 0;

	/* Shift, and Caps Lock for the letters. */
	shift = 0;
	if ((modifiers & TYPED_SHIFT) != 0U)
		shift = 1;

	/* Caps lock turns the shift of letters round. */
	character = typed_plain[key];
	if ((locked_modifiers & TYPED_CAPS) != 0U && character >= 'a' && character <= 'z')
		shift = !shift;

	/* The shifted character. */
	if (shift)
		character = typed_shifted[key];

	/* Succeeded: the character, or none. */
	return character;
}
