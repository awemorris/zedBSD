/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Translates, deletes or squeezes characters (POSIX XCU tr).
 *
 *	tr [-c|-C] [-s] string1 string2
 *	tr -s [-c|-C] string1
 *	tr -d [-c|-C] string1
 *	tr -ds [-c|-C] string1 string2
 *
 * A string is characters, escapes (\\ \a \b \f \n \r \t \v and \ooo),
 * ranges (a-z), classes ([:alpha:] and the rest, in code order),
 * equivalence classes ([=c=]) and repeats ([x*n], and [x*] in string2 to
 * fill it to the length of string1).  -c and -C take the characters not in
 * string1, in code order.
 *
 * Translating maps each character of string1 to the one at the same place
 * in string2; a shorter string2 is extended with its last character, as GNU
 * tr does.  Paired [:lower:] and [:upper:] classes at the same position map
 * characters by case conversion.  -d deletes the characters of string1.  -s
 * squeezes each run of a character of the last string given into one.
 *
 * GNU's extensions: -t cuts string1 to the length of string2 instead of
 * extending string2, the long options (--complement, --delete,
 * --squeeze-repeats, --truncate-set1), and options after operands (unless
 * POSIXLY_CORRECT is set).
 */

#include "userland/base/common/command.h"
#include "userland/base/common/multibyte.h"

#include <errno.h>
#include <limits.h>
#include <locale.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>
#include "include/kern/os-name.h"

/* Code numbering: C locale uses 0..255; UTF-8 adds 0x110000+b for invalid bytes. */
#define CODE_BAD_BASE		0x110000U
#define CODE_LIMIT_C		256U
#define CODE_LIMIT_UTF8		0x110100U
#define SURROGATE_START		0xD800U
#define SURROGATE_END		0xDFFFU
#define CODE_NONE		0xFFFFFFFFU

/* Per-code action flags in marks[]. */
#define MARK_DELETE		1U
#define MARK_SQUEEZE		2U

/* Kinds of runs in an expanded set. */
#define RUN_KIND_CHARS		0
#define RUN_KIND_LOWER		1
#define RUN_KIND_UPPER		2

/* The codes of the long options that have no letter. */
#define OPTION_HELP		256
#define OPTION_VERSION		257

/* One decoded character from an operand, with whether it came from an escape. */
struct token {
	uint32_t code;
	int escaped;
};

/*
 * One run of characters or a deferred case class in an expanded string.
 *
 * When kind is RUN_KIND_CHARS, step is 1 for an ascending range and 0 for a
 * repeated character.  When kind is RUN_KIND_LOWER or RUN_KIND_UPPER, the run
 * stands for a paired case-conversion class.  class_mark is the place in
 * classes[] plus one on the first run of a class aligned by its ASCII members,
 * and 0 on every other run.
 */
struct run {
	uint32_t first;
	size_t count;
	uint32_t step;
	int kind;
	size_t class_mark;
};

/* An expanded string: its dynamic array of runs and where a [x*] fill stands. */
struct set {
	struct run *runs;
	size_t run_count;
	size_t run_capacity;
	long fill_at;
	uint32_t fill;
	uint32_t non_ascii_classes;
};

/*
 * The options written in full.
 *
 * The table is read by the scan of the command line only; the letter a
 * long option shares its code with makes the two forms one case.
 */
static const struct command_long_option tr_long_options[] = {
	{"complement", COMMAND_VALUE_NONE, 'c'},
	{"delete", COMMAND_VALUE_NONE, 'd'},
	{"help", COMMAND_VALUE_NONE, OPTION_HELP},
	{"squeeze-repeats", COMMAND_VALUE_NONE, 's'},
	{"truncate-set1", COMMAND_VALUE_NONE, 't'},
	{"version", COMMAND_VALUE_NONE, OPTION_VERSION},
	{NULL, 0, 0}
};

/* A character class and its C-locale ASCII predicate. */
struct class_name {
	const char *name;
	int (*test)(int value);
};

static int is_alnum(int value);
static int is_alpha(int value);
static int is_blank(int value);
static int is_cntrl(int value);
static int is_digit(int value);
static int is_graph(int value);
static int is_lower(int value);
static int is_print(int value);
static int is_punct(int value);
static int is_space(int value);
static int is_upper(int value);
static int is_xdigit(int value);

/* The classes of [:name:]. */
static const struct class_name classes[] = {
	{ "alnum", is_alnum },
	{ "alpha", is_alpha },
	{ "blank", is_blank },
	{ "cntrl", is_cntrl },
	{ "digit", is_digit },
	{ "graph", is_graph },
	{ "lower", is_lower },
	{ "print", is_print },
	{ "punct", is_punct },
	{ "space", is_space },
	{ "upper", is_upper },
	{ "xdigit", is_xdigit },
	{ NULL, NULL }
};

static void *allocate(void *memory, size_t size);
static void parse_tokens(const char *text, int multibyte, struct token **out_tokens, size_t *out_count);
static void expand(const char *text, struct set *set, int second, int ascii_align, int multibyte);
static size_t read_bracket(const struct token *tokens, size_t count, size_t index, struct set *set, int second, int ascii_align, int multibyte);
static size_t read_repeat(const struct token *tokens, size_t count, size_t index, struct set *set, int second);
static void add_class(const char *name, size_t length, struct set *set, int ascii_align, int multibyte);
static void add_class_runs(const struct class_name *cls, struct set *set, int multibyte);
static void add_range(struct set *set, uint32_t start, uint32_t end, int multibyte);
static void add_run(struct set *set, uint32_t first, size_t count, uint32_t step, int kind);
static void insert_run(struct set *set, size_t at, struct run run);
static size_t set_length(const struct set *set);
static uint32_t set_last_code(const struct set *set);
static void truncate_set(struct set *set, size_t limit);
static void complement(struct set *set, uint32_t code_limit, int multibyte);
static void fill_set(struct set *set, size_t target_length);
static void apply_case_map(uint32_t *target, int to_upper, int multibyte);
static void apply_class_identity(uint32_t *target, const char *name);
static void map_class_non_ascii_tail(uint32_t *target, const char *name, uint32_t dst);
static void build_translation(const struct set *first, const struct set *second, uint32_t *target, int truncate, int multibyte);
static void mark_set(const struct set *set, unsigned char *marks, unsigned char flag, int multibyte);
static void write_code(uint32_t code, int multibyte);
static void fatal(const char *message);
static void version(void);
static void usage(void);

/*
 * Runs tr.
 */
int
main(
	int argc,
	char **argv)
{
	struct command_options scan;
	struct multibyte_reader reader;
	struct multibyte_unit unit;
	struct set first;
	struct set second;
	uint32_t *target;
	unsigned char *marks;
	uint32_t code_limit;
	uint32_t input_code;
	uint32_t mapped;
	uint32_t last;
	size_t first_len;
	size_t second_len;
	int multibyte;
	int invert;
	int delete;
	int squeezing;
	int truncate;
	int translate;
	int ascii_align;
	int code;
	int operands;
	int argument;
	int byte;
	int read_result;
	int status;
	int failed;
	int saved_errno;

	/* Sets the locale so characters, ranges and classes follow LC_CTYPE. */
	(void)setlocale(LC_ALL, "");
	multibyte = 0;
	if ((size_t)MB_CUR_MAX > 1U)
		multibyte = 1;
	code_limit = CODE_LIMIT_C;
	if (multibyte)
		code_limit = CODE_LIMIT_UTF8;

	/* The options; the strings follow argv[0]. */
	invert = 0;
	delete = 0;
	squeezing = 0;
	truncate = 0;
	memset(&scan, 0, sizeof(scan));
	scan.argc = argc;
	scan.argv = argv;
	scan.program = "tr";
	scan.letters = "cCdst";
	scan.names = tr_long_options;
	command_options_start(&scan);
	for (;;) {
		code = command_options_next(&scan);
		if (code == COMMAND_OPTION_END)
			break;
		if (code == 'c' || code == 'C')
			invert = 1;
		else if (code == 'd')
			delete = 1;
		else if (code == 's')
			squeezing = 1;
		else if (code == 't')
			truncate = 1;
		else if (code == OPTION_VERSION)
			version();
		else
			usage();
	}

	/* The strings follow argv[0]. */
	argument = 1;

	/* One string, or two: translating needs two, -d alone takes one. */
	operands = scan.operand_count;
	translate = !delete && operands == 2;
	if (operands < 1 || operands > 2)
		usage();
	if (delete && !squeezing && operands != 1)
		usage();
	if (delete && squeezing && operands != 2)
		usage();
	if (!delete && !squeezing && operands != 2)
		usage();

	/* Expands the operand strings into run arrays. */
	ascii_align = translate && !invert;
	expand(argv[argument], &first, 0, ascii_align, multibyte);
	if (invert)
		complement(&first, code_limit, multibyte);
	memset(&second, 0, sizeof(second));
	second.fill_at = -1;
	if (operands == 2)
		expand(argv[argument + 1], &second, 1, ascii_align, multibyte);

	/* Allocates the zero-initialized translation and action tables. */
	target = NULL;
	if (translate) {
		target = calloc(code_limit, sizeof(*target));
		if (target == NULL)
			fatal("out of memory");
	}
	marks = calloc(code_limit, sizeof(*marks));
	if (marks == NULL)
		fatal("out of memory");

	/* Builds the translation table when translating string1 to string2. */
	if (translate) {
		first_len = set_length(&first);
		second_len = set_length(&second);
		if (truncate && second.fill_at < 0 && second_len < first_len) {
			truncate_set(&first, second_len);
			first_len = second_len;
		}
		if (second_len == 0 && second.fill_at < 0 && !truncate)
			fatal("when not truncating set1, string2 must be non-empty");
		fill_set(&second, first_len);
		build_translation(&first, &second, target, truncate, multibyte);
	}

	/* Marks characters to delete (-d) and squeeze (-s). */
	if (delete)
		mark_set(&first, marks, MARK_DELETE, multibyte);
	if (squeezing && operands == 2)
		mark_set(&second, marks, MARK_SQUEEZE, multibyte);
	else if (squeezing)
		mark_set(&first, marks, MARK_SQUEEZE, multibyte);

	/* Streams standard input through the tables, with an ASCII fast path. */
	memset(&reader, 0, sizeof(reader));
	reader.stream = stdin;
	last = CODE_NONE;
	read_result = 0;
	for (;;) {
		/* Tight ASCII / single-byte fast loops when no multibyte bytes wait. */
		if (reader.count == 0 && !reader.ended) {
			if (delete && !squeezing) {
				for (;;) {
					byte = getc(stdin);
					if (byte == EOF)
						break;
					if (multibyte && byte >= 0x80) {
						reader.pending[0] = (unsigned char)byte;
						reader.count = 1U;
						break;
					}
					if ((marks[byte] & MARK_DELETE) == 0)
						putchar(byte);
				}
			} else if (!translate && !delete && squeezing) {
				for (;;) {
					byte = getc(stdin);
					if (byte == EOF)
						break;
					if (multibyte && byte >= 0x80) {
						reader.pending[0] = (unsigned char)byte;
						reader.count = 1U;
						break;
					}
					if ((marks[byte] & MARK_SQUEEZE) == 0 ||
					    (uint32_t)byte != last) {
						putchar(byte);
						last = (uint32_t)byte;
					}
				}
			} else {
				for (;;) {
					byte = getc(stdin);
					if (byte == EOF)
						break;
					if (multibyte && byte >= 0x80) {
						reader.pending[0] = (unsigned char)byte;
						reader.count = 1U;
						break;
					}
					if (delete &&
					    (marks[byte] & MARK_DELETE) != 0)
						continue;
					mapped = (uint32_t)byte;
					if (target != NULL && target[byte] != 0)
						mapped = target[byte] - 1U;
					if (squeezing &&
					    (marks[mapped] & MARK_SQUEEZE) != 0 &&
					    mapped == last)
						continue;
					if (!multibyte || mapped < 0x80U)
						putchar((int)mapped);
					else
						write_code(mapped, multibyte);
					last = mapped;
				}
			}

			/* Stops on EOF or read error when no non-ASCII byte was buffered. */
			if (reader.count == 0) {
				saved_errno = errno;
				failed = ferror(stdin);
				if (failed) {
					errno = saved_errno;
					read_result = -1;
				}
				reader.ended = 1;
				break;
			}
		}

		/* Decodes the next multibyte character or invalid byte. */
		read_result = multibyte_read(&reader, &unit);
		if (read_result <= 0)
			break;
		if (unit.valid)
			input_code = (uint32_t)unit.character;
		else
			input_code = CODE_BAD_BASE + (uint32_t)(unsigned char)unit.bytes[0];
		if ((marks[input_code] & MARK_DELETE) != 0)
			continue;
		mapped = input_code;
		if (target != NULL && target[input_code] != 0)
			mapped = target[input_code] - 1U;
		if ((marks[mapped] & MARK_SQUEEZE) != 0 && mapped == last)
			continue;
		write_code(mapped, multibyte);
		last = mapped;
	}

	/* Reports a read failure on standard input. */
	saved_errno = errno;
	status = 0;
	if (read_result < 0) {
		fprintf(stderr, "tr: read error: %s\n", strerror(saved_errno));
		status = 1;
	}

	/* Releases allocated tables and run arrays. */
	free(first.runs);
	free(second.runs);
	free(target);
	free(marks);

	/* Writes the bytes out, reporting output that could not be written. */
	status = command_finish_output(status);

	/* Reports whether the input was read and the output was written. */
	return status;
}

/* Allocates or resizes memory, ending tr on failure. */
static void *
allocate(
	void *memory,
	size_t size)
{
	void *result;

	/* Requests the storage from the allocator. */
	result = realloc(memory, size);
	if (result == NULL)
		fatal("out of memory");

	/* Succeeded. */
	return result;
}

/* Unescapes text into bytes and decodes them into character tokens. */
static void
parse_tokens(
	const char *text,
	int multibyte,
	struct token **out_tokens,
	size_t *out_count)
{
	unsigned char *bytes;
	unsigned char *escaped;
	struct token *tokens;
	mbstate_t state;
	wchar_t wide;
	size_t text_len;
	size_t byte_len;
	size_t token_count;
	size_t index;
	size_t digits;
	size_t used;
	size_t part;
	unsigned number;
	unsigned char value;
	int was_escaped;

	/* Allocates stage-1 buffers sized to the raw operand length. */
	text_len = strlen(text);
	bytes = allocate(NULL, text_len + 1U);
	escaped = allocate(NULL, text_len + 1U);
	byte_len = 0;

	/* Stage 1: expands backslash escapes into bytes and escape flags. */
	index = 0;
	while (index < text_len) {
		if (text[index] != '\\' || index + 1U >= text_len) {
			bytes[byte_len] = (unsigned char)text[index];
			escaped[byte_len] = 0;
			byte_len++;
			index++;
			continue;
		}
		if (text[index + 1U] >= '0' && text[index + 1U] <= '7') {
			number = 0;
			for (digits = 1U;
			     digits <= 3U && index + digits < text_len &&
			     text[index + digits] >= '0' &&
			     text[index + digits] <= '7';
			     digits++) {
				number = number * 8U +
				    (unsigned)(text[index + digits] - '0');
			}
			bytes[byte_len] = (unsigned char)number;
			escaped[byte_len] = 1;
			byte_len++;
			index += digits;
			continue;
		}

		/* Standard C escapes or an escaped literal byte. */
		switch (text[index + 1U]) {
		case 'a':
			value = '\a';
			break;
		case 'b':
			value = '\b';
			break;
		case 'f':
			value = '\f';
			break;
		case 'n':
			value = '\n';
			break;
		case 'r':
			value = '\r';
			break;
		case 't':
			value = '\t';
			break;
		case 'v':
			value = '\v';
			break;
		default:
			value = (unsigned char)text[index + 1U];
			break;
		}
		bytes[byte_len] = value;
		escaped[byte_len] = 1;
		byte_len++;
		index += 2U;
	}

	/* Stage 2: splits the unescaped bytes into locale characters. */
	tokens = allocate(NULL, (byte_len + 1U) * sizeof(*tokens));
	token_count = 0;
	if (!multibyte) {
		for (index = 0; index < byte_len; index++) {
			tokens[token_count].code = (uint32_t)bytes[index];
			tokens[token_count].escaped = (int)escaped[index];
			token_count++;
		}
	} else {
		index = 0;
		while (index < byte_len) {
			if (bytes[index] < 0x80U) {
				tokens[token_count].code = (uint32_t)bytes[index];
				tokens[token_count].escaped = (int)escaped[index];
				token_count++;
				index++;
				continue;
			}
			memset(&state, 0, sizeof(state));
			used = mbrtowc(&wide, (const char *)(bytes + index),
				       byte_len - index, &state);
			if (used != (size_t)-1 && used != (size_t)-2 && used > 0) {
				was_escaped = 0;
				for (part = 0; part < used; part++) {
					if (escaped[index + part])
						was_escaped = 1;
				}
				tokens[token_count].code = (uint32_t)wide;
				tokens[token_count].escaped = was_escaped;
				token_count++;
				index += used;
			} else {
				tokens[token_count].code =
				    CODE_BAD_BASE + (uint32_t)bytes[index];
				tokens[token_count].escaped = (int)escaped[index];
				token_count++;
				index++;
			}
		}
	}

	/* Releases stage-1 buffers and returns the token list. */
	free(bytes);
	free(escaped);
	*out_tokens = tokens;
	*out_count = token_count;
}

/* Expands an operand string into its runs. */
static void
expand(
	const char *text,
	struct set *set,
	int second,
	int ascii_align,
	int multibyte)
{
	struct token *tokens;
	size_t count;
	size_t index;
	size_t used;
	uint32_t start;
	uint32_t end;

	/* Initializes an empty set without a [x*] fill. */
	memset(set, 0, sizeof(*set));
	set->fill_at = -1;
	parse_tokens(text, multibyte, &tokens, &count);

	/* Parses bracket constructs, ranges and plain characters. */
	index = 0;
	while (index < count) {
		if (!tokens[index].escaped && tokens[index].code == '[') {
			used = read_bracket(tokens, count, index, set, second,
					    ascii_align, multibyte);
			if (used > 0) {
				index += used;
				continue;
			}
		}

		/* A character, or a range when followed by an unescaped '-' and end. */
		start = tokens[index].code;
		index++;
		if (index + 1U < count && !tokens[index].escaped &&
		    tokens[index].code == '-') {
			end = tokens[index + 1U].code;
			if (end < start)
				fatal("range-endpoints are in reverse collating sequence order");
			add_range(set, start, end, multibyte);
			index += 2U;
			continue;
		}

		/* A plain character. */
		add_run(set, start, 1U, 1U, RUN_KIND_CHARS);
	}

	/* Releases the temporary token array. */
	free(tokens);
}

/*
 * Reads [:class:], [=c=] or [x*n] at index.  Returns how many tokens it took,
 * or 0 when the '[' is an ordinary character.
 */
static size_t
read_bracket(
	const struct token *tokens,
	size_t count,
	size_t index,
	struct set *set,
	int second,
	int ascii_align,
	int multibyte)
{
	char name[64];
	size_t cursor;
	size_t name_len;
	size_t repeat;

	/* [:class:]. */
	if (index + 1U < count && !tokens[index + 1U].escaped &&
	    tokens[index + 1U].code == ':') {
		cursor = index + 2U;
		name_len = 0;
		while (cursor + 1U < count) {
			if (!tokens[cursor].escaped && tokens[cursor].code == ':' &&
			    !tokens[cursor + 1U].escaped &&
			    tokens[cursor + 1U].code == ']') {
				add_class(name, name_len, set, ascii_align,
					  multibyte);
				return (cursor + 2U) - index;
			}
			if (tokens[cursor].code < 0x80U &&
			    name_len + 1U < sizeof(name)) {
				name[name_len] = (char)tokens[cursor].code;
				name_len++;
			} else {
				name_len = sizeof(name);
			}
			cursor++;
		}
	}

	/* [=c=]. */
	if (index + 4U < count && !tokens[index + 1U].escaped &&
	    tokens[index + 1U].code == '=' && !tokens[index + 3U].escaped &&
	    tokens[index + 3U].code == '=' && !tokens[index + 4U].escaped &&
	    tokens[index + 4U].code == ']') {
		add_run(set, tokens[index + 2U].code, 1U, 1U, RUN_KIND_CHARS);
		return 5U;
	}

	/* Succeeded: [x*n], or nothing. */
	repeat = read_repeat(tokens, count, index, set, second);
	return repeat;
}

/*
 * Reads [x*n] (n decimal, or octal with a leading 0) or, in string2, [x*]
 * to fill.  Returns how many tokens it took, or 0 when it is none.
 */
static size_t
read_repeat(
	const struct token *tokens,
	size_t count,
	size_t index,
	struct set *set,
	int second)
{
	uint32_t value;
	size_t cursor;
	size_t repeat_count;
	unsigned base;
	unsigned digit;
	int overflow;

	/* Needs at least [x*]. */
	if (index + 3U >= count)
		return 0;
	value = tokens[index + 1U].code;
	cursor = index + 2U;
	if (tokens[cursor].escaped || tokens[cursor].code != '*')
		return 0;
	cursor++;

	/* The count: decimal, or octal after a leading 0. */
	base = 10U;
	if (cursor < count && !tokens[cursor].escaped &&
	    tokens[cursor].code == '0')
		base = 8U;
	repeat_count = 0;
	overflow = 0;
	while (cursor < count && !tokens[cursor].escaped &&
	       tokens[cursor].code >= '0' && tokens[cursor].code <= '9') {
		digit = (unsigned)(tokens[cursor].code - '0');
		if (repeat_count > (SIZE_MAX - (size_t)digit) / (size_t)base)
			overflow = 1;
		else
			repeat_count = repeat_count * (size_t)base +
			    (size_t)digit;
		cursor++;
	}

	/* The construct must close with an unescaped ']'. */
	if (cursor >= count || tokens[cursor].escaped ||
	    tokens[cursor].code != ']')
		return 0;

	/* Rejects a repeat count that overflowed size_t. */
	if (overflow)
		fatal("string too long");

	/* [x*] and [x*0] fill string2; elsewhere they are errors. */
	if (repeat_count == 0) {
		if (!second)
			fatal("the [c*] repeat construct may not appear in string1");
		set->fill_at = (long)set->run_count;
		set->fill = value;
		return (cursor + 1U) - index;
	}

	/* Adds a single step-0 run for the repeated character. */
	add_run(set, value, repeat_count, 0U, RUN_KIND_CHARS);
	return (cursor + 1U) - index;
}

/* Adds a character class, using ASCII lengths when translating without -c/-C. */
static void
add_class(
	const char *name,
	size_t length,
	struct set *set,
	int ascii_align,
	int multibyte)
{
	size_t index;
	size_t name_length;
	size_t first_run;
	int is_case;
	int compare;

	/* Looks up the class by its POSIX name. */
	for (index = 0; classes[index].name != NULL; index++) {
		name_length = strlen(classes[index].name);
		if (name_length != length)
			continue;
		compare = strncmp(classes[index].name, name, length);
		if (compare != 0)
			continue;

		/*
		 * For translation without -c/-C, aligns by ASCII length and
		 * records classes whose non-ASCII members are handled later.
		 */
		if (ascii_align) {
			if (multibyte)
				set->non_ascii_classes |= (1U << index);
			first_run = set->run_count;
			compare = strcmp(classes[index].name, "lower");
			is_case = 0;
			if (compare == 0) {
				add_run(set, (uint32_t)'a', 26U, 1U,
					RUN_KIND_LOWER);
				is_case = 1;
			}
			compare = strcmp(classes[index].name, "upper");
			if (compare == 0) {
				add_run(set, (uint32_t)'A', 26U, 1U,
					RUN_KIND_UPPER);
				is_case = 1;
			}
			if (!is_case)
				add_class_runs(&classes[index], set, 0);

			/* Marks where the class starts, to find the same class beside it. */
			set->runs[first_run].class_mark = index + 1U;
			return;
		}

		/* Expands the full class into code-ordered runs. */
		add_class_runs(&classes[index], set, multibyte);
		return;
	}

	/* No such class. */
	fatal("invalid character class");
}

/* Appends all members of a class to a set in ascending code order. */
static void
add_class_runs(
	const struct class_name *cls,
	struct set *set,
	int multibyte)
{
	wctype_t desc;
	uint32_t value;
	uint32_t run_start;
	size_t run_count;
	int member;

	/* ASCII (< 0x80) always uses the C-locale table for exact compatibility. */
	run_start = 0;
	run_count = 0;
	for (value = 0; value < 0x80U; value++) {
		member = cls->test((int)value);
		if (member) {
			if (run_count == 0)
				run_start = value;
			run_count++;
		} else if (run_count > 0) {
			add_run(set, run_start, run_count, 1U, RUN_KIND_CHARS);
			run_count = 0;
		}
	}
	if (run_count > 0) {
		add_run(set, run_start, run_count, 1U, RUN_KIND_CHARS);
		run_count = 0;
	}

	/* In C locale, bytes 0x80..0xFF are never in any ASCII class. */
	if (!multibyte)
		return;

	/* In UTF-8, code points >= 0x80 use iswctype, skipping surrogates. */
	desc = wctype(cls->name);
	if (desc == (wctype_t)0)
		return;
	for (value = 0x80U; value <= 0x10FFFFU; value++) {
		if (value >= SURROGATE_START && value <= SURROGATE_END) {
			if (run_count > 0) {
				add_run(set, run_start, run_count, 1U,
					RUN_KIND_CHARS);
				run_count = 0;
			}
			value = SURROGATE_END;
			continue;
		}
		member = iswctype((wint_t)value, desc);
		if (member) {
			if (run_count == 0)
				run_start = value;
			run_count++;
		} else if (run_count > 0) {
			add_run(set, run_start, run_count, 1U, RUN_KIND_CHARS);
			run_count = 0;
		}
	}
	if (run_count > 0)
		add_run(set, run_start, run_count, 1U, RUN_KIND_CHARS);
}

/* Adds an ascending range of codes, excluding UTF-8 surrogates. */
static void
add_range(
	struct set *set,
	uint32_t start,
	uint32_t end,
	int multibyte)
{
	/* Single run when C locale or disjoint from surrogates. */
	if (!multibyte || end < SURROGATE_START || start > SURROGATE_END) {
		add_run(set, start, (size_t)(end - start) + 1U, 1U,
			RUN_KIND_CHARS);
		return;
	}

	/* Splits around the surrogate range D800..DFFF. */
	if (start < SURROGATE_START) {
		add_run(set, start, (size_t)(SURROGATE_START - start), 1U,
			RUN_KIND_CHARS);
	}
	if (end > SURROGATE_END) {
		add_run(set, SURROGATE_END + 1U, (size_t)(end - SURROGATE_END),
			1U, RUN_KIND_CHARS);
	}
}

/* Appends one run to a set, growing the run array when needed. */
static void
add_run(
	struct set *set,
	uint32_t first,
	size_t count,
	uint32_t step,
	int kind)
{
	struct run run;

	/* Ignores zero-length runs. */
	if (count == 0)
		return;

	/* Ensures room in the dynamic run array. */
	if (set->run_count == set->run_capacity) {
		set->run_capacity = set->run_capacity * 2U + 16U;
		set->runs = allocate(set->runs,
				     set->run_capacity * sizeof(*set->runs));
	}

	/* Stores the new run. */
	run.first = first;
	run.count = count;
	run.step = step;
	run.kind = kind;
	run.class_mark = 0;
	set->runs[set->run_count] = run;
	set->run_count++;
}

/* Inserts one run at position at in a set. */
static void
insert_run(
	struct set *set,
	size_t at,
	struct run run)
{
	/* Ensures room for one more run. */
	if (set->run_count == set->run_capacity) {
		set->run_capacity = set->run_capacity * 2U + 16U;
		set->runs = allocate(set->runs,
				     set->run_capacity * sizeof(*set->runs));
	}

	/* Shifts following runs right and stores the inserted run. */
	if (at < set->run_count) {
		memmove(set->runs + at + 1U, set->runs + at,
			(set->run_count - at) * sizeof(*set->runs));
	}
	set->runs[at] = run;
	set->run_count++;
}

/* Returns the total logical length of a set across all runs. */
static size_t
set_length(
	const struct set *set)
{
	size_t index;
	size_t total;

	/* Sums each run's count, checking for overflow. */
	total = 0;
	for (index = 0; index < set->run_count; index++) {
		if (set->runs[index].count > SIZE_MAX - total)
			fatal("string too long");
		total += set->runs[index].count;
	}

	/* Reports the total element count. */
	return total;
}

/* Returns the last concrete character code of a non-empty set. */
static uint32_t
set_last_code(
	const struct set *set)
{
	const struct run *last;

	/* Reads the final element of the final run. */
	last = &set->runs[set->run_count - 1U];
	if (last->kind == RUN_KIND_UPPER)
		return (uint32_t)'Z';
	if (last->kind == RUN_KIND_LOWER)
		return (uint32_t)'z';
	if (last->step == 0)
		return last->first;

	/* Computes the final code of an ascending range run. */
	return last->first + (uint32_t)(last->count - 1U);
}

/* Truncates a set to at most limit logical elements (-t). */
static void
truncate_set(
	struct set *set,
	size_t limit)
{
	size_t index;
	size_t kept;

	/* Keeps runs until limit elements are reached. */
	kept = 0;
	for (index = 0; index < set->run_count; index++) {
		if (kept >= limit) {
			set->run_count = index;
			return;
		}
		if (kept + set->runs[index].count > limit) {
			set->runs[index].count = limit - kept;
			set->runs[index].kind = RUN_KIND_CHARS;
			set->run_count = index + 1U;
			return;
		}
		kept += set->runs[index].count;
	}
}

/* Replaces a set with all codes not in it, in ascending code order. */
static void
complement(
	struct set *set,
	uint32_t code_limit,
	int multibyte)
{
	unsigned char *present;
	size_t index;
	size_t offset;
	uint32_t code;
	uint32_t run_start;
	size_t run_count;

	/* Marks every code present in the original set. */
	present = calloc(code_limit, 1);
	if (present == NULL)
		fatal("out of memory");
	for (index = 0; index < set->run_count; index++) {
		if (set->runs[index].step == 0) {
			present[set->runs[index].first] = 1;
		} else {
			for (offset = 0; offset < set->runs[index].count; offset++)
				present[set->runs[index].first + (uint32_t)offset] = 1;
		}
	}

	/* Rebuilds the set as runs of absent codes, skipping UTF-8 surrogates. */
	set->run_count = 0;
	run_start = 0;
	run_count = 0;
	for (code = 0; code < code_limit; code++) {
		if (multibyte && code >= SURROGATE_START &&
		    code <= SURROGATE_END) {
			if (run_count > 0) {
				add_run(set, run_start, run_count, 1U,
					RUN_KIND_CHARS);
				run_count = 0;
			}
			code = SURROGATE_END;
			continue;
		}
		if (!present[code]) {
			if (run_count == 0)
				run_start = code;
			run_count++;
		} else if (run_count > 0) {
			add_run(set, run_start, run_count, 1U, RUN_KIND_CHARS);
			run_count = 0;
		}
	}
	if (run_count > 0)
		add_run(set, run_start, run_count, 1U, RUN_KIND_CHARS);
	free(present);
}

/*
 * Makes string2 as long as string1 by inserting a step-0 run at [x*] or
 * appending a step-0 run of its last character.
 */
static void
fill_set(
	struct set *set,
	size_t target_length)
{
	struct run run;
	size_t current;
	size_t missing;

	/* Long enough already. */
	current = set_length(set);
	if (current >= target_length)
		return;
	missing = target_length - current;

	/* [x*]: inserts one step-0 run where [x*] stood. */
	if (set->fill_at >= 0) {
		run.first = set->fill;
		run.count = missing;
		run.step = 0U;
		run.kind = RUN_KIND_CHARS;
		run.class_mark = 0;
		insert_run(set, (size_t)set->fill_at, run);
		return;
	}

	/* Otherwise repeats the final character with a single step-0 run. */
	add_run(set, set_last_code(set), missing, 0U, RUN_KIND_CHARS);
}

/* Writes a paired [:lower:]->[:upper:] or [:upper:]->[:lower:] mapping into target. */
static void
apply_case_map(
	uint32_t *target,
	int to_upper,
	int multibyte)
{
	wctype_t desc;
	uint32_t code;
	wint_t mapped;
	int member;

	/* ASCII (< 0x80) uses the C-locale case mapping. */
	for (code = 0; code < 0x80U; code++) {
		if (to_upper && code >= 'a' && code <= 'z')
			target[code] = (code - 'a' + 'A') + 1U;
		else if (!to_upper && code >= 'A' && code <= 'Z')
			target[code] = (code - 'A' + 'a') + 1U;
	}
	if (!multibyte)
		return;

	/* Non-ASCII code points use iswctype and towupper/towlower. */
	if (to_upper)
		desc = wctype("lower");
	else
		desc = wctype("upper");
	if (desc == (wctype_t)0)
		return;
	for (code = 0x80U; code <= 0x10FFFFU; code++) {
		if (code >= SURROGATE_START && code <= SURROGATE_END) {
			code = SURROGATE_END;
			continue;
		}
		member = iswctype((wint_t)code, desc);
		if (!member)
			continue;
		if (to_upper)
			mapped = towupper((wint_t)code);
		else
			mapped = towlower((wint_t)code);
		target[code] = (uint32_t)mapped + 1U;
	}
}

/* Maps the non-ASCII members of a class that stands at the same place in both strings to themselves. */
static void
apply_class_identity(
	uint32_t *target,
	const char *name)
{
	wctype_t desc;
	uint32_t code;
	int member;

	/* Looks up the wide character class. */
	desc = wctype(name);
	if (desc == (wctype_t)0)
		return;

	/* Maps each member to itself; a later pair may still replace it. */
	for (code = 0x80U; code <= 0x10FFFFU; code++) {
		if (code >= SURROGATE_START && code <= SURROGATE_END) {
			code = SURROGATE_END;
			continue;
		}
		member = iswctype((wint_t)code, desc);
		if (member)
			target[code] = code + 1U;
	}
}

/* Maps unmapped non-ASCII members of a string1 class to the final code of string2. */
static void
map_class_non_ascii_tail(
	uint32_t *target,
	const char *name,
	uint32_t dst)
{
	wctype_t desc;
	uint32_t code;
	int member;

	/* Looks up the wide character class. */
	desc = wctype(name);
	if (desc == (wctype_t)0)
		return;

	/* Maps non-ASCII members not already mapped by an explicit or paired entry. */
	for (code = 0x80U; code <= 0x10FFFFU; code++) {
		if (code >= SURROGATE_START && code <= SURROGATE_END) {
			code = SURROGATE_END;
			continue;
		}
		if (target[code] != 0)
			continue;
		member = iswctype((wint_t)code, desc);
		if (member)
			target[code] = dst + 1U;
	}
}

/* Walks string1 and string2 runs in parallel to populate target[]; later entries win. */
static void
build_translation(
	const struct set *first,
	const struct set *second,
	uint32_t *target,
	int truncate,
	int multibyte)
{
	size_t fi;
	size_t si;
	size_t foff;
	size_t soff;
	size_t frem;
	size_t srem;
	size_t take;
	size_t step;
	size_t cls_index;
	size_t class_mark;
	uint32_t src;
	uint32_t dst;
	uint32_t last_dst;
	int unpaired_lower;
	int unpaired_upper;
	int cmp_lower;
	int cmp_upper;

	/* Advances both run cursors together until string1 ends. */
	fi = 0;
	si = 0;
	foff = 0;
	soff = 0;
	unpaired_lower = 0;
	unpaired_upper = 0;
	while (fi < first->run_count && si < second->run_count) {
		if (foff == 0 && soff == 0) {
			if (first->runs[fi].kind == RUN_KIND_LOWER &&
			    second->runs[si].kind == RUN_KIND_UPPER) {
				apply_case_map(target, 1, multibyte);
				fi++;
				si++;
				continue;
			}
			if (first->runs[fi].kind == RUN_KIND_UPPER &&
			    second->runs[si].kind == RUN_KIND_LOWER) {
				apply_case_map(target, 0, multibyte);
				fi++;
				si++;
				continue;
			}

			/* The same class in both keeps its non-ASCII members; its ASCII runs are walked below. */
			class_mark = first->runs[fi].class_mark;
			if (multibyte && class_mark != 0 &&
			    class_mark == second->runs[si].class_mark)
				apply_class_identity(target,
						     classes[class_mark - 1U].name);
		}

		/* Records unpaired case classes in string1 for tail mapping. */
		if (first->runs[fi].kind == RUN_KIND_LOWER)
			unpaired_lower = 1;
		else if (first->runs[fi].kind == RUN_KIND_UPPER)
			unpaired_upper = 1;

		/* Maps the overlapping slice of the two runs, fast-skipping step-0 runs. */
		frem = first->runs[fi].count - foff;
		srem = second->runs[si].count - soff;
		take = frem;
		if (srem < take)
			take = srem;
		if (first->runs[fi].step == 0U && second->runs[si].step == 0U) {
			target[first->runs[fi].first] =
			    second->runs[si].first + 1U;
		} else if (first->runs[fi].step == 0U) {
			dst = second->runs[si].first +
			    (uint32_t)(soff + take - 1U) * second->runs[si].step;
			target[first->runs[fi].first] = dst + 1U;
		} else {
			for (step = 0; step < take; step++) {
				src = first->runs[fi].first +
				    (uint32_t)(foff + step) *
				    first->runs[fi].step;
				dst = second->runs[si].first +
				    (uint32_t)(soff + step) *
				    second->runs[si].step;
				target[src] = dst + 1U;
			}
		}
		foff += take;
		soff += take;
		if (foff == first->runs[fi].count) {
			fi++;
			foff = 0;
		}
		if (soff == second->runs[si].count) {
			si++;
			soff = 0;
		}
	}

	/* Maps non-ASCII tail members of unpaired string1 classes to string2's last code. */
	if (!multibyte || truncate || second->run_count == 0)
		return;
	last_dst = set_last_code(second);
	if (unpaired_lower)
		map_class_non_ascii_tail(target, "lower", last_dst);
	if (unpaired_upper)
		map_class_non_ascii_tail(target, "upper", last_dst);
	if (first->non_ascii_classes == 0)
		return;
	for (cls_index = 0; classes[cls_index].name != NULL; cls_index++) {
		if ((first->non_ascii_classes & (1U << cls_index)) == 0)
			continue;
		cmp_lower = strcmp(classes[cls_index].name, "lower");
		cmp_upper = strcmp(classes[cls_index].name, "upper");
		if (cmp_lower == 0 || cmp_upper == 0)
			continue;
		map_class_non_ascii_tail(target, classes[cls_index].name,
					 last_dst);
	}
}

/* Sets flag in marks[] for every character in a set. */
static void
mark_set(
	const struct set *set,
	unsigned char *marks,
	unsigned char flag,
	int multibyte)
{
	wctype_t desc;
	size_t index;
	size_t offset;
	size_t cls_index;
	uint32_t code;
	int member;

	/* Marks every concrete run in the set. */
	for (index = 0; index < set->run_count; index++) {
		if (set->runs[index].step == 0) {
			marks[set->runs[index].first] |= flag;
		} else {
			for (offset = 0; offset < set->runs[index].count; offset++) {
				marks[set->runs[index].first + (uint32_t)offset] |= flag;
			}
		}
	}

	/* Marks non-ASCII members of classes whose runs were ASCII-aligned. */
	if (!multibyte || set->non_ascii_classes == 0)
		return;
	for (cls_index = 0; classes[cls_index].name != NULL; cls_index++) {
		if ((set->non_ascii_classes & (1U << cls_index)) == 0)
			continue;
		desc = wctype(classes[cls_index].name);
		if (desc == (wctype_t)0)
			continue;
		for (code = 0x80U; code <= 0x10FFFFU; code++) {
			if (code >= SURROGATE_START && code <= SURROGATE_END) {
				code = SURROGATE_END;
				continue;
			}
			member = iswctype((wint_t)code, desc);
			if (member)
				marks[code] |= flag;
		}
	}
}

/* Writes one internal character code to standard output. */
static void
write_code(
	uint32_t code,
	int multibyte)
{
	mbstate_t state;
	char buffer[MB_LEN_MAX];
	size_t length;

	/* ASCII or C locale writes the byte directly. */
	if (!multibyte || code < 0x80U) {
		putchar((int)code);
		return;
	}

	/* Invalid input bytes are emitted unchanged. */
	if (code >= CODE_BAD_BASE) {
		putchar((int)(code - CODE_BAD_BASE));
		return;
	}

	/* Encodes a valid Unicode code point in the current locale. */
	memset(&state, 0, sizeof(state));
	length = wcrtomb(buffer, (wchar_t)code, &state);
	if (length != (size_t)-1 && length > 0)
		fwrite(buffer, 1, length, stdout);
}

/* Reports whether a byte is an upper-case letter (C locale). */
static int
is_upper(
	int value)
{
	/* The class. */
	if (value >= 'A' && value <= 'Z')
		return 1;
	return 0;
}

/* Reports whether a byte is a lower-case letter (C locale). */
static int
is_lower(
	int value)
{
	/* The class. */
	if (value >= 'a' && value <= 'z')
		return 1;
	return 0;
}

/* Reports whether a byte is a decimal digit (C locale). */
static int
is_digit(
	int value)
{
	/* The class. */
	if (value >= '0' && value <= '9')
		return 1;
	return 0;
}

/* Reports whether a byte is a letter (C locale). */
static int
is_alpha(
	int value)
{
	int upper;
	int lower;

	/* The class. */
	upper = is_upper(value);
	lower = is_lower(value);
	if (upper || lower)
		return 1;
	return 0;
}

/* Reports whether a byte is a letter or a digit (C locale). */
static int
is_alnum(
	int value)
{
	int alpha;
	int digit;

	/* The class. */
	alpha = is_alpha(value);
	digit = is_digit(value);
	if (alpha || digit)
		return 1;
	return 0;
}

/* Reports whether a byte is a space or a tab (C locale). */
static int
is_blank(
	int value)
{
	/* The class. */
	if (value == ' ' || value == '\t')
		return 1;
	return 0;
}

/* Reports whether a byte is a control character (C locale). */
static int
is_cntrl(
	int value)
{
	/* The class. */
	if (value < 0x20 || value == 0x7f)
		return 1;
	return 0;
}

/* Reports whether a byte is printable, space included (C locale). */
static int
is_print(
	int value)
{
	/* The class. */
	if (value >= 0x20 && value < 0x7f)
		return 1;
	return 0;
}

/* Reports whether a byte is printable, space excluded (C locale). */
static int
is_graph(
	int value)
{
	/* The class. */
	if (value > 0x20 && value < 0x7f)
		return 1;
	return 0;
}

/* Reports whether a byte is printable, not space and not alphanumeric (C locale). */
static int
is_punct(
	int value)
{
	int graph;
	int alnum;

	/* The class. */
	graph = is_graph(value);
	alnum = is_alnum(value);
	if (graph && !alnum)
		return 1;
	return 0;
}

/* Reports whether a byte is white space (C locale). */
static int
is_space(
	int value)
{
	/* The class. */
	if (value == ' ' || (value >= '\t' && value <= '\r'))
		return 1;
	return 0;
}

/* Reports whether a byte is a hexadecimal digit (C locale). */
static int
is_xdigit(
	int value)
{
	int digit;

	/* The class. */
	digit = is_digit(value);
	if (digit)
		return 1;
	if (value >= 'a' && value <= 'f')
		return 1;
	if (value >= 'A' && value <= 'F')
		return 1;
	return 0;
}

/* Reports an error and ends tr. */
static void
fatal(
	const char *message)
{
	/* The message. */
	fprintf(stderr, "tr: %s\n", message);
	exit(1);
}

/* Writes the version and ends tr. */
static void
version(
	void)
{
	int status;

	/* The name and where it comes from. */
	printf("tr (" ZEDBSD_OS_NAME ") 1.0\n");
	status = command_finish_output(0);
	exit(status);
}

/* Reports the usage and ends tr. */
static void
usage(
	void)
{
	/* The forms. */
	fprintf(stderr, "usage: tr [-c|-C] [-s] string1 string2\n"
		"       tr -s [-c|-C] string1\n"
		"       tr -d [-c|-C] string1\n"
		"       tr -ds [-c|-C] string1 string2\n");
	exit(1);
}
