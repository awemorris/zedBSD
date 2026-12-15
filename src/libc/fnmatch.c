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

/* Lower-cases a character code for FNM_CASEFOLD. */
static unsigned long
fold(unsigned long character, int flags)
{
	if (!(flags & FNM_CASEFOLD))
		return character;
	if (character < 0x80UL)
		return (unsigned long)tolower((int)character);
	return (unsigned long)towlower((wint_t)character);
}

/*
 * Reads the character at text (not at its end) and stores its code.  Returns
 * the bytes it takes: those of a multibyte character in the locale in use, or
 * one byte whose value is the code when the bytes are not a character.
 */
static size_t
read_character(const char *text, unsigned long *code)
{
	mbstate_t state;
	wchar_t wide;
	size_t length;

	memset(&state, 0, sizeof(state));
	length = mbrtowc(&wide, text, MB_LEN_MAX, &state);
	if (length == 0 || length == (size_t)-1 || length == (size_t)-2) {
		*code = (unsigned char)*text;
		return 1;
	}
	*code = (unsigned long)wide;
	return length;
}

static int
character_class(const char *name, size_t length, unsigned char character)
{
#define CLASS(test_name, function)                                             \
	if (length == sizeof(test_name) - 1U &&                                \
	    memcmp(name, test_name, sizeof(test_name) - 1U) == 0)              \
	return function(character) != 0
	CLASS("alnum", isalnum);
	CLASS("alpha", isalpha);
	CLASS("blank", isblank);
	CLASS("cntrl", iscntrl);
	CLASS("digit", isdigit);
	CLASS("graph", isgraph);
	CLASS("lower", islower);
	CLASS("print", isprint);
	CLASS("punct", ispunct);
	CLASS("space", isspace);
	CLASS("upper", isupper);
	CLASS("xdigit", isxdigit);
#undef CLASS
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

	*count = 0;
	if (pattern[2] == '\0')
		return NULL;
	for (cursor = pattern + 3; *cursor != '\0'; cursor++) {
		if (cursor[0] == pattern[1] && cursor[1] == ']') {
			length = (size_t)(cursor - (pattern + 2));
			if (__zed_collate_symbol(NULL, pattern + 2, length,
						 sequence, count) < 0)
				*count = 0;
			return cursor + 2;
		}
	}
	return NULL;
}

/*
 * Tells whether the string starts with the characters of a collating element,
 * and how many bytes they take.
 */
static size_t
element_length(const char *string, const uint32_t *sequence, size_t count,
	       int flags)
{
	size_t index;
	size_t used;
	size_t step;
	unsigned long code;

	used = 0;
	for (index = 0; index < count; index++) {
		if (string[used] == '\0')
			return 0;
		step = read_character(string + used, &code);
		if (fold(code, flags) != fold(sequence[index], flags))
			return 0;
		used += step;
	}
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
	const char *pattern = *pattern_pointer;
	const char *next;
	uint32_t sequence[ZED_COLLATE_ELEMENT_CHARS_MAX];
	size_t count;

	if (pattern[0] == '[' && pattern[1] == '.') {
		next = collating_name(pattern, sequence, &count);
		if (next != NULL) {
			*pattern_pointer = next;
			if (count != 1)
				return 0;
			*code = sequence[0];
			return 1;
		}
	}
	if (*pattern == '\\' && !(flags & FNM_NOESCAPE) && pattern[1] != '\0')
		pattern++;
	pattern += read_character(pattern, code);
	*pattern_pointer = pattern;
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
	const char *pattern = *pattern_pointer;
	const char *next;
	uint32_t sequence[ZED_COLLATE_ELEMENT_CHARS_MAX];
	uint32_t equivalent[ZED_COLLATE_EQUIV_MAX];
	unsigned long subject;
	unsigned long low;
	unsigned long high;
	size_t subject_length;
	size_t count;
	size_t element;
	size_t index;
	size_t best;
	int negate = 0;
	int matched = 0;
	int first = 1;
	int valid;

	subject_length = read_character(string, &subject);
	best = subject_length;
	if (*pattern == '!' || *pattern == '^') {
		negate = 1;
		pattern++;
	}
	if (*pattern == ']') {
		matched = subject == (unsigned long)']';
		pattern++;
		first = 0;
	}
	while (*pattern != '\0' && (*pattern != ']' || first)) {
		first = 0;
		if (pattern[0] == '[' && pattern[1] == ':') {
			const char *end = strstr(pattern + 2, ":]");

			if (end != NULL) {
				if (subject_length == 1U &&
				    character_class(pattern + 2,
						    (size_t)(end - pattern - 2),
						    (unsigned char)subject))
					matched = 1;
				pattern = end + 2;
				continue;
			}
		}
		if (pattern[0] == '[' && pattern[1] == '=') {
			next = collating_name(pattern, sequence, &count);
			if (next != NULL) {
				pattern = next;
				if (count == 1U) {
					count = (size_t)__zed_collate_equiv(
					    NULL, sequence[0], equivalent,
					    ZED_COLLATE_EQUIV_MAX);
					for (index = 0; index < count; index++)
						if (fold(equivalent[index],
							 flags) ==
						    fold(subject, flags))
							matched = 1;
				} else if (count > 1U && !negate) {
					element = element_length(
					    string, sequence, count, flags);
					if (element > 0) {
						matched = 1;
						if (element > best)
							best = element;
					}
				}
				continue;
			}
		}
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
				continue;
			}
		}
		valid = list_character(&pattern, flags, &low);
		high = low;
		if (*pattern == '-' && pattern[1] != '\0' &&
		    pattern[1] != ']') {
			pattern++;
			valid = list_character(&pattern, flags, &high) && valid;
		}
		if (valid && fold(subject, flags) >= fold(low, flags) &&
		    fold(subject, flags) <= fold(high, flags))
			matched = 1;
	}
	if (*pattern != ']')
		return -1;
	*pattern_pointer = pattern + 1;
	*used = negate ? subject_length : best;
	return matched != negate;
}

static int
match(const char *pattern, const char *string, int flags, int component_start)
{
	for (;;) {
		unsigned char expected;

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
			string++;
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
				string++;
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
				pattern--;
				expected = '[';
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
			expected = (unsigned char)*pattern++;
		literal:
			if (*string == '\0' ||
			    fold(expected, flags) !=
				fold((unsigned char)*string, flags))
				return 0;
			component_start =
			    (flags & FNM_PATHNAME) && *string == '/';
			string++;
			break;
		}
	}
}

int
fnmatch(const char *pattern, const char *string, int flags)
{
	return match(pattern, string, flags, 1) ? 0 : FNM_NOMATCH;
}
