/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include <ctype.h>
#include "include/libc/fnmatch.h"
#include "src/libc/locale-collate.h"
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

/*
 * The code of a byte that is not part of a character in the locale in use is
 * this base plus the byte.  A character of the locale never has a code above
 * 0x10ffff, so such a byte is no character and equals none.
 */
#define ZED_FNM_BYTE_BASE	0x110000UL

/* Forward declarations. */
static unsigned long fold(unsigned long character, int flags);
static size_t read_character(const char *text, unsigned long *code);
static int character_class(const char *name, size_t length, unsigned long character, int flags);
static const char *collating_name(const char *pattern, uint32_t *sequence, size_t *count);
static size_t element_length(const char *string, const uint32_t *sequence, size_t count, int flags);
static int list_character(const char **pattern_pointer, int flags, unsigned long *code);
static int bracket(const char **pattern_pointer, const char *string, int flags, size_t *used);

/* Lower-cases a character code for FNM_CASEFOLD. */
static unsigned long
fold(unsigned long character, int flags)
{
	unsigned long lower;

	/* Without FNM_CASEFOLD a character is as it is. */
	if (!(flags & FNM_CASEFOLD))
		return character;

	/* A byte that is no character has no case. */
	if (character >= ZED_FNM_BYTE_BASE)
		return character;

	/* ASCII follows the narrow tables. */
	if (character < 0x80UL) {
		lower = (unsigned long)tolower((int)character);
		return lower;
	}

	/* Anything else follows the wide ones. */
	lower = (unsigned long)towlower((wint_t)character);

	/* Succeeded: the lower-case code. */
	return lower;
}

/*
 * Reads the character at text (not at its end) and stores its code.  Returns
 * the bytes it takes: those of a multibyte character in the locale in use, or
 * one byte when the bytes are not a character.
 *
 * What XCU 2.14 does with a string that holds bytes that are no character is
 * unspecified.  Such a byte is taken as a unit of its own, so that ? and * can
 * still select a name that holds one (a command that removes every name of a
 * directory must reach it).  Its code is ZED_FNM_BYTE_BASE plus the byte,
 * which no character has: it matches only the same byte in the pattern, a
 * negated list, ? and *, and belongs to no class and no range.
 */
static size_t
read_character(const char *text, unsigned long *code)
{
	mbstate_t state;
	wchar_t wide;
	size_t length;

	/* Decodes one character from the start of the text. */
	memset(&state, 0, sizeof(state));
	length = mbrtowc(&wide, text, MB_LEN_MAX, &state);

	/* A null byte is the character 0. */
	if (length == 0) {
		*code = 0;
		return 1;
	}

	/* Takes bytes that are not a character one by one. */
	if (length == (size_t)-1 || length == (size_t)-2) {
		*code = ZED_FNM_BYTE_BASE + (unsigned long)(unsigned char)*text;
		return 1;
	}

	/* Succeeded: the character and its length. */
	*code = (unsigned long)wide;
	return length;
}

/*
 * Tells whether a character belongs to the class of the name (XBD 9.3.5 item 6
 * and XCU 2.14.1): the class is what the LC_CTYPE of the locale in use makes of
 * the name, which may be one of the names every locale has or one it defines.
 * A name the locale does not know, or that is longer than a class name may be,
 * is an empty class, and so is any class for a byte that is no character.
 * With FNM_CASEFOLD the character in the other case counts too (XBD 4.1).
 */
static int
character_class(const char *name, size_t length, unsigned long character,
		int flags)
{
	char copy[CHARCLASS_NAME_MAX + 1];
	wctype_t type;
	wint_t other;
	int member;

	/* A name that is too long is no class. */
	if (length > CHARCLASS_NAME_MAX)
		return 0;

	/* Asks the locale for the class. */
	memcpy(copy, name, length);
	copy[length] = '\0';
	type = wctype(copy);
	if (type == 0)
		return 0;

	/* A byte that is no character is in no class. */
	if (character >= ZED_FNM_BYTE_BASE)
		return 0;

	/* The character itself. */
	member = iswctype((wint_t)character, type);
	if (member != 0)
		return 1;

	/* Or, when case does not count, the same letter in the other case. */
	if (flags & FNM_CASEFOLD) {
		other = towlower((wint_t)character);
		member = iswctype(other, type);
		if (member != 0)
			return 1;

		/* The letter in upper case. */
		other = towupper((wint_t)character);
		member = iswctype(other, type);
		if (member != 0)
			return 1;
	}

	/* Not in the class. */
	return 0;
}

/*
 * Reads "[.name.]" or "[=name=]" at the opening bracket, and stores the
 * characters it stands for: a name of one character is that character, a
 * longer name is a collating element of the locale.  The name has at least one
 * byte, so that a ']' can be named.  Returns the position after the closing
 * bracket, or NULL when it does not close (the '[' is then an ordinary
 * character).  *count is 0 when the name is no character or element.
 */
static const char *
collating_name(const char *pattern, uint32_t *sequence, size_t *count)
{
	const char *cursor;
	size_t length;
	int found;

	/* A name needs at least one byte after the opening. */
	*count = 0;
	if (pattern[2] == '\0')
		return NULL;

	/* Looks for the delimiter and ] that close the name. */
	for (cursor = pattern + 3; *cursor != '\0'; cursor++) {
		if (cursor[0] != pattern[1] || cursor[1] != ']')
			continue;

		/* Reads the name between the brackets. */
		length = (size_t)(cursor - (pattern + 2));
		found = __zed_collate_symbol(NULL, pattern + 2, length,
					     sequence, count);
		if (found < 0)
			*count = 0;

		/* Succeeded: the position after the closing bracket. */
		return cursor + 2;
	}

	/* The name is not closed. */
	return NULL;
}

/*
 * Tells how many bytes at the start of the string are the characters of a
 * collating element, or 0 when the string does not start with the element.
 */
static size_t
element_length(const char *string, const uint32_t *sequence, size_t count,
	       int flags)
{
	size_t index;
	size_t used;
	size_t step;
	unsigned long code;
	unsigned long folded;
	unsigned long wanted;

	/* Compares the characters of the element with those of the string. */
	used = 0;
	for (index = 0; index < count; index++) {
		if (string[used] == '\0')
			return 0;

		/* Takes the next character of the string and the one of the element. */
		step = read_character(string + used, &code);
		folded = fold(code, flags);
		wanted = fold(sequence[index], flags);
		if (folded != wanted)
			return 0;

		/* Moves past the character. */
		used += step;
	}

	/* Succeeded: the bytes the element takes. */
	return used;
}

/*
 * Reads the end of a range, or a character of the list, at the pattern: an
 * escaped character, a character, or a collating symbol of one character.
 * Returns 0 for a collating symbol that is no character (it matches nothing).
 * The pattern moves past what was read.
 */
static int
list_character(const char **pattern_pointer, int flags, unsigned long *code)
{
	const char *pattern;
	const char *next;
	uint32_t sequence[ZED_COLLATE_ELEMENT_CHARS_MAX];
	size_t count;
	size_t step;

	/* A collating symbol that closes stands for what its name names. */
	pattern = *pattern_pointer;
	if (pattern[0] == '[' && pattern[1] == '.') {
		next = collating_name(pattern, sequence, &count);
		if (next != NULL) {
			*pattern_pointer = next;
			if (count != 1U)
				return 0;

			/* Succeeded: the one character the name stands for. */
			*code = sequence[0];
			return 1;
		}
	}

	/* Else a character, which a backslash may escape. */
	if (*pattern == '\\' && !(flags & FNM_NOESCAPE) && pattern[1] != '\0') {
		pattern++;
	}

	/* Reads the character itself. */
	step = read_character(pattern, code);
	pattern += step;
	*pattern_pointer = pattern;

	/* Succeeded: the character. */
	return 1;
}

/*
 * Matches the character (or collating element) at the string against the
 * bracket expression after its '['.  Returns 1 or 0 with *used the bytes of
 * the string that matched and the pattern moved past the closing bracket, or
 * -1 when the brackets do not close.
 *
 * A range is by code point.  An equivalence class [=c=] is every character
 * with the weight of c at the first level of the locale.  A collating element
 * of several characters is left out of a list with ! or ^, which matches one
 * character.
 */
static int
bracket(const char **pattern_pointer, const char *string, int flags,
	size_t *used)
{
	const char *pattern;
	const char *end;
	const char *next;
	uint32_t sequence[ZED_COLLATE_ELEMENT_CHARS_MAX];
	uint32_t equivalent[ZED_COLLATE_EQUIV_MAX];
	unsigned long subject;
	unsigned long folded;
	unsigned long other;
	unsigned long low;
	unsigned long high;
	size_t subject_length;
	size_t name_length;
	size_t count;
	size_t element;
	size_t index;
	size_t best;
	int negate;
	int matched;
	int first;
	int valid;
	int in_class;

	/* The character to match, and what a negation or ] at the start means. */
	pattern = *pattern_pointer;
	subject_length = read_character(string, &subject);
	folded = fold(subject, flags);
	best = subject_length;
	negate = 0;
	matched = 0;
	first = 1;
	if (*pattern == '!' || *pattern == '^') {
		negate = 1;
		pattern++;
	}

	/* A ] first in the list is a member of it. */
	if (*pattern == ']') {
		if (subject == (unsigned long)']') {
			matched = 1;
		}

		/* Moves past the member. */
		pattern++;
		first = 0;
	}

	/* Takes each member of the list up to the closing bracket. */
	while (*pattern != '\0' && (*pattern != ']' || first)) {
		first = 0;

		/* A character class, [:name:]. */
		if (pattern[0] == '[' && pattern[1] == ':') {
			end = strstr(pattern + 2, ":]");
			if (end != NULL) {
				name_length = (size_t)(end - pattern - 2);
				in_class = character_class(
				    pattern + 2, name_length, subject, flags);

				/* A character in the class is in the list. */
				if (in_class)
					matched = 1;

				/* Moves past the :] that ends the class. */
				pattern = end + 2;
				continue;
			}
		}

		/* An equivalence class, or an element standing for itself. */
		if (pattern[0] == '[' && pattern[1] == '=') {
			next = collating_name(pattern, sequence, &count);
			if (next != NULL) {
				pattern = next;
				if (count == 1U) {
					count = (size_t)__zed_collate_equiv(
					    NULL, sequence[0], equivalent,
					    ZED_COLLATE_EQUIV_MAX);
					for (index = 0; index < count; index++) {
						other = fold(equivalent[index],
							     flags);
						if (other == folded)
							matched = 1;
					}
				}

				/* An element of several characters stands for itself. */
				if (count > 1U && !negate) {
					element = element_length(
					    string, sequence, count, flags);
					if (element > 0) {
						matched = 1;
						if (element > best)
							best = element;
					}
				}

				/* Goes on with the next member. */
				continue;
			}
		}

		/* A collating element of several characters, or one that is none. */
		if (pattern[0] == '[' && pattern[1] == '.') {
			next = collating_name(pattern, sequence, &count);
			if (next != NULL && count != 1U) {
				pattern = next;
				if (count > 1U && !negate) {
					element = element_length(
					    string, sequence, count, flags);
					if (element > 0) {
						matched = 1;
						if (element > best)
							best = element;
					}
				}

				/* Goes on with the next member. */
				continue;
			}
		}

		/* A character or a range, whose ends may be collating symbols. */
		valid = list_character(&pattern, flags, &low);
		high = low;
		if (*pattern == '-' && pattern[1] != '\0' && pattern[1] != ']') {
			pattern++;
			in_class = list_character(&pattern, flags, &high);
			if (!in_class)
				valid = 0;

			/* A byte that is no character ends no range. */
			if (low >= ZED_FNM_BYTE_BASE || high >= ZED_FNM_BYTE_BASE)
				valid = 0;
		}

		/* Compares the character with the (case-folded) range. */
		if (valid) {
			low = fold(low, flags);
			high = fold(high, flags);
			if (folded >= low && folded <= high)
				matched = 1;
		}
	}

	/* A list that does not close is not a list. */
	if (*pattern != ']')
		return -1;

	/* Succeeded: whether the character is in the list, and how much of the string it took. */
	*pattern_pointer = pattern + 1;
	*used = best;
	if (negate) {
		*used = subject_length;
		return !matched;
	}

	/* Not negated: the character matched or it did not. */
	return matched;
}

/*
 * Matches the string against the pattern (XCU 2.14.1 and 2.14.2).  ? and *
 * stand for characters, not bytes, and an ordinary character matches the
 * character of the string with the same code, the whole of the bytes it takes.
 */
static int
match(const char *pattern, const char *string, int flags, int component_start)
{
	unsigned long expected;
	unsigned long actual;
	unsigned long folded_expected;
	unsigned long folded_actual;
	size_t step;

	/* Matches one element of the pattern at a time. */
	for (;;) {
		switch (*pattern) {
		case '\0':
			return *string == '\0' ||
			       ((flags & FNM_LEADING_DIR) && *string == '/');
		case '?':
			if (*string == '\0' ||
			    ((flags & FNM_PATHNAME) && *string == '/') ||
			    ((flags & FNM_PERIOD) && component_start &&
			     *string == '.'))
				return 0;
			pattern++;
			component_start =
			    (flags & FNM_PATHNAME) && *string == '/';
			string += read_character(string, &actual);
			break;
		case '*':
			if ((flags & FNM_PERIOD) && component_start &&
			    *string == '.')
				return 0;
			while (*pattern == '*')
				pattern++;
			if (*pattern == '\0')
				return !(flags & FNM_PATHNAME) ||
				       strchr(string, '/') == NULL ||
				       (flags & FNM_LEADING_DIR);
			do {
				if (match(pattern, string, flags,
					  component_start))
					return 1;
				if (*string == '\0' ||
				    ((flags & FNM_PATHNAME) && *string == '/'))
					break;
				component_start = 0;
				string += read_character(string, &actual);
			} while (1);
			return 0;
		case '[': {
			size_t used;
			int result;

			if (*string == '\0' ||
			    ((flags & FNM_PATHNAME) && *string == '/') ||
			    ((flags & FNM_PERIOD) && component_start &&
			     *string == '.'))
				return 0;
			pattern++;
			result = bracket(&pattern, string, flags, &used);
			if (result == 0)
				return 0;
			if (result < 0) {
				expected = (unsigned long)'[';
				goto literal;
			}
			component_start = 0;
			string += used;
			break;
		}
		case '\\':
			if (!(flags & FNM_NOESCAPE) && pattern[1] != '\0')
				pattern++;
			/* FALLTHROUGH */
		default:
			pattern += read_character(pattern, &expected);
		literal:
			if (*string == '\0')
				return 0;

			/* Reads the character of the string. */
			step = read_character(string, &actual);

			/* Compares the codes, folded when case does not count. */
			folded_expected = fold(expected, flags);
			folded_actual = fold(actual, flags);
			if (folded_expected != folded_actual)
				return 0;

			component_start =
			    (flags & FNM_PATHNAME) && *string == '/';
			string += step;
			break;
		}
	}
}

int
fnmatch(const char *pattern, const char *string, int flags)
{
	return match(pattern, string, flags, 1) ? 0 : FNM_NOMATCH;
}
