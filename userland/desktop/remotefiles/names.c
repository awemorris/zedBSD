/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of names and paths, and the comparison of names that differ only
 * in the case of their letters (names.h).  The case is folded by tables of
 * ranges of its own, for ASCII, Latin-1, Greek and Cyrillic, so that it does
 * not depend on the locale.
 */

#include "userland/desktop/remotefiles/names.h"

#include <errno.h>
#include <string.h>

static uint32_t names_next(const unsigned char **bytes);
static unsigned names_continuation(unsigned char byte, unsigned char lowest, unsigned char highest);
static uint32_t names_lower(uint32_t character);
static uint32_t names_lower_greek(uint32_t character);
static uint32_t names_lower_cyrillic(uint32_t character);

/*
 * Checks one name against the limit of a server.
 */
int
rf_name_check(
	const char *name,
	uint32_t most)
{
	size_t length;
	int dot;
	int dot_dot;
	const char *slash;

	/* A name is never empty. */
	if (name[0] == '\0')
		return EINVAL;

	/* "." and ".." name folders, not things in one. */
	dot = strcmp(name, ".");
	dot_dot = strcmp(name, "..");
	if (dot == 0 || dot_dot == 0)
		return EINVAL;

	/* A "/" would make two names of one. */
	slash = strchr(name, '/');
	if (slash != NULL)
		return EINVAL;

	/* No server takes more than 255 bytes, and one may take less. */
	if (most > RF_NAME_MOST)
		most = RF_NAME_MOST;
	length = strlen(name);
	if (length > most)
		return ENAMETOOLONG;

	/* Succeeded: the name can be used. */
	return 0;
}

/*
 * Checks a path relative to the top, "" for the top itself.
 */
int
rf_path_check(
	const char *path)
{
	size_t length;
	size_t start;
	size_t end;
	size_t part;

	/* The top has no parts. */
	if (path[0] == '\0')
		return 0;

	/* Refuses a path no system call could take. */
	length = strlen(path);
	if (length > RF_PATH_MOST)
		return ENAMETOOLONG;

	/* Every part between two "/" is a name of its own. */
	start = 0;
	while (start <= length) {
		end = start;

		/* Finds where this part ends. */
		while (path[end] != '/' && path[end] != '\0')
			end++;

		/* An empty part is a leading, a trailing or a doubled "/". */
		part = end - start;
		if (part == 0)
			return EINVAL;

		/* "." and ".." are not names. */
		if (part == 1 && path[start] == '.')
			return EINVAL;
		if (part == 2 && path[start] == '.' && path[start + 1] == '.')
			return EINVAL;

		/* A part longer than a name can be. */
		if (part > RF_NAME_MOST)
			return ENAMETOOLONG;

		/* Goes on after the "/", or past the end of the path. */
		start = end + 1;
	}

	/* Succeeded: every part is a name. */
	return 0;
}

/*
 * Joins a folder's path and a name into a path.
 */
int
rf_path_join(
	const char *folder,
	const char *name,
	char *out,
	size_t size)
{
	int error;
	size_t folder_length;
	size_t name_length;
	size_t total;

	/* Refuses a folder or a name that is not one. */
	error = rf_path_check(folder);
	if (error != 0)
		return error;
	error = rf_name_check(name, RF_NAME_MOST);
	if (error != 0)
		return error;

	/* The top adds no "/" in front of the name. */
	folder_length = strlen(folder);
	name_length = strlen(name);
	total = name_length;
	if (folder_length != 0)
		total += folder_length + 1;

	/* Refuses a path that is too long or does not fit. */
	if (total > RF_PATH_MOST)
		return ENAMETOOLONG;
	if (total >= size)
		return ENAMETOOLONG;

	/* Writes the folder, the "/" and the name. */
	if (folder_length != 0) {
		memcpy(out, folder, folder_length);
		out[folder_length] = '/';
		folder_length++;
	}

	/* The name goes in with its NUL. */
	memcpy(out + folder_length, name, name_length + 1);

	/* Succeeded: out holds the path. */
	return 0;
}

/*
 * Tells whether two names are one name to a server that ignores case.
 */
int
rf_name_folded(
	const char *a,
	const char *b)
{
	const unsigned char *left;
	const unsigned char *right;
	uint32_t left_character;
	uint32_t right_character;
	uint32_t left_lower;
	uint32_t right_lower;

	/* Compares the two names one character at a time, in lower case. */
	left = (const unsigned char *)a;
	right = (const unsigned char *)b;
	for (;;) {
		left_character = names_next(&left);
		right_character = names_next(&right);
		/* The first characters that differ end the comparison. */
		left_lower = names_lower(left_character);
		right_lower = names_lower(right_character);
		if (left_lower != right_lower)
			return 0;

		/* Both ended together, so every character matched. */
		if (left_character == 0)
			break;
	}

	/* Succeeded: the names are the same but for case. */
	return 1;
}

/*
 * Reads one character of UTF-8 and moves past it.  A byte that is not part of
 * valid UTF-8 is a character above all real ones, so that it only equals
 * itself.  The end of the string is 0 and is not moved past.
 */
static uint32_t
names_next(
	const unsigned char **bytes)
{
	const unsigned char *at;
	unsigned char lead;
	unsigned char lowest;
	unsigned char highest;
	unsigned second;
	unsigned third;
	unsigned fourth;

	/* Looks at the lead byte. */
	at = *bytes;
	lead = at[0];

	/* The end of the string. */
	if (lead == 0)
		return 0;

	/* One byte of ASCII. */
	if (lead < 0x80U) {
		*bytes = at + 1;
		return lead;
	}

	/* A character of two bytes. */
	if (lead >= 0xc2U && lead <= 0xdfU) {
		/* Takes it when the continuation byte is one. */
		second = names_continuation(at[1], 0x80U, 0xbfU);
		if (second != 0) {
			*bytes = at + 2;
			return ((uint32_t)(lead & 0x1fU) << 6) | (at[1] & 0x3fU);
		}
	}

	/* A character of three bytes; the first continuation is limited to keep out overlong forms and surrogates. */
	if (lead >= 0xe0U && lead <= 0xefU) {
		lowest = 0x80U;
		highest = 0xbfU;

		/* E0 with a lower continuation would be an overlong form. */
		if (lead == 0xe0U)
			lowest = 0xa0U;

		/* ED with a higher continuation would be a surrogate. */
		if (lead == 0xedU)
			highest = 0x9fU;

		/* Takes it when both continuation bytes are right. */
		second = names_continuation(at[1], lowest, highest);
		if (second != 0) {
			third = names_continuation(at[2], 0x80U, 0xbfU);
			if (third != 0) {
				*bytes = at + 3;
				return ((uint32_t)(lead & 0x0fU) << 12) |
				       ((uint32_t)(at[1] & 0x3fU) << 6) |
				       (at[2] & 0x3fU);
			}
		}
	}

	/* A character of four bytes, up to U+10FFFF. */
	if (lead >= 0xf0U && lead <= 0xf4U) {
		lowest = 0x80U;
		highest = 0xbfU;

		/* F0 with a lower continuation would be an overlong form. */
		if (lead == 0xf0U)
			lowest = 0x90U;

		/* F4 with a higher continuation is past U+10FFFF. */
		if (lead == 0xf4U)
			highest = 0x8fU;

		/* Takes it when all three continuation bytes are right. */
		second = names_continuation(at[1], lowest, highest);
		if (second != 0) {
			third = names_continuation(at[2], 0x80U, 0xbfU);
			if (third != 0) {
				fourth = names_continuation(at[3], 0x80U, 0xbfU);
				if (fourth != 0) {
					*bytes = at + 4;
					return ((uint32_t)(lead & 0x07U) << 18) |
					       ((uint32_t)(at[1] & 0x3fU) << 12) |
					       ((uint32_t)(at[2] & 0x3fU) << 6) |
					       (at[3] & 0x3fU);
				}
			}
		}
	}

	/* A stray byte stands for itself. */
	*bytes = at + 1;
	return 0x110000U + lead;
}

/* Tells whether a byte is a continuation byte within the range allowed where it stands. */
static unsigned
names_continuation(
	unsigned char byte,
	unsigned char lowest,
	unsigned char highest)
{
	/* Below the range. */
	if (byte < lowest)
		return 0;

	/* Above the range. */
	if (byte > highest)
		return 0;

	/* Succeeded: the byte continues the character. */
	return 1;
}

/* Gives the lower case of a letter of ASCII, Latin-1, Greek or Cyrillic. */
static uint32_t
names_lower(
	uint32_t character)
{
	uint32_t lower;

	/* The capitals of ASCII. */
	if (character >= 'A' && character <= 'Z')
		return character + 32U;

	/* The capitals of Latin-1, without the multiplication sign. */
	if (character >= 0xc0U && character <= 0xdeU && character != 0xd7U)
		return character + 32U;

	/* The capital of y with diaeresis lies outside Latin-1. */
	if (character == 0x178U)
		return 0xffU;

	/* Greek, then Cyrillic. */
	if (character >= 0x370U && character <= 0x3ffU) {
		lower = names_lower_greek(character);
		return lower;
	}

	/* Cyrillic. */
	if (character >= 0x400U && character <= 0x52fU) {
		lower = names_lower_cyrillic(character);
		return lower;
	}

	/* Every other character has no case here. */
	return character;
}

/* Gives the lower case of a Greek capital. */
static uint32_t
names_lower_greek(
	uint32_t character)
{
	/* The capitals that carry a tonos, one by one. */
	if (character == 0x386U)
		return 0x3acU;
	if (character >= 0x388U && character <= 0x38aU)
		return character + 37U;
	if (character == 0x38cU)
		return 0x3ccU;
	if (character == 0x38eU || character == 0x38fU)
		return character + 63U;

	/* The plain capitals; U+03A2 is not one, because the final sigma has no capital of its own. */
	if (character >= 0x391U && character <= 0x3abU && character != 0x3a2U)
		return character + 32U;

	/* The archaic and Coptic letters stand in pairs, capital first. */
	if (character >= 0x3d8U && character <= 0x3efU && (character & 1U) == 0)
		return character + 1U;

	/* Every other character has no case here. */
	return character;
}

/* Gives the lower case of a Cyrillic capital. */
static uint32_t
names_lower_cyrillic(
	uint32_t character)
{
	/* The two blocks of capitals before the small letters. */
	if (character <= 0x40fU)
		return character + 80U;
	if (character <= 0x42fU)
		return character + 32U;

	/* The palochka's small form lies at the end of its row. */
	if (character == 0x4c0U)
		return 0x4cfU;

	/* The row after the palochka has its capitals at the odd numbers. */
	if (character >= 0x4c1U && character <= 0x4ceU) {
		/* A capital at an odd number has its small letter next. */
		if ((character & 1U) != 0)
			return character + 1U;
		return character;
	}

	/* The other letters stand in pairs, capital first. */
	if ((character >= 0x460U && character <= 0x481U) ||
	    (character >= 0x48aU && character <= 0x4bfU) ||
	    (character >= 0x4d0U && character <= 0x52fU)) {
		/* A capital at an even number has its small letter next. */
		if ((character & 1U) == 0)
			return character + 1U;
	}

	/* Every other character has no case here. */
	return character;
}
