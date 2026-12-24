/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The interface of the regular expression matcher: compiling, matching and freeing.
 *
 * regcomp keeps everything a match needs in one struct zed_rx_compiled and
 * regexec only reads it, so threads may share a compiled expression.  A match
 * first finds where it can begin with the scan over the subject; only the
 * stretch from there on is turned into characters, and only when the parts of
 * the match are asked for or the expression has back references.
 */

#include "src/libc/regex/rx-parse.h"
#include "src/libc/regex/rx-search.h"

#include <regex.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static int compile_pattern(struct zed_rx_compiled *compiled, const char *pattern);
static void compiled_destroy(struct zed_rx_compiled *compiled);
static int make_subject(struct zed_rx_subject *subject, int cflags, const char *string, size_t nmatch, const regmatch_t *pmatch, int eflags);
static zed_rx_code previous_character(const char *bytes, size_t position);
static int match_without_search(const struct zed_rx_compiled *compiled, const struct zed_rx_subject *subject, size_t nmatch, regmatch_t *pmatch);
static int resolve_spans(struct zed_rx_context *context, size_t nmatch, regmatch_t *pmatch);
static int match_with_search(const struct zed_rx_compiled *compiled, const struct zed_rx_subject *subject, size_t nmatch, regmatch_t *pmatch);
static void store_whole(regmatch_t *pmatch, size_t nmatch, size_t start, size_t end);
static void store_groups(regmatch_t *pmatch, size_t nmatch, const struct zed_rx_context *context, size_t start, size_t end);

/*
 * Matches a compiled expression against a subject and stores the offsets.
 *
 * pmatch is written only when the result is REG_OK.
 *
 * Procedure referenced: POSIX.1-2024 XSH regcomp (the offsets regexec stores,
 * and -1 for a subexpression that did not take part).
 */
int
__zed_rx_match(
	const struct zed_rx_compiled *compiled,
	const struct zed_rx_subject *subject,
	size_t nmatch,
	regmatch_t *pmatch,
	int force_search)
{
	int status;

	/* Refuses a subject whose offsets a regoff_t cannot hold, as every offset is at most its end. */
	if (nmatch != 0 && subject->end > (size_t)PTRDIFF_MAX)
		return REG_ESPACE;

	/* A back reference needs the search; the tests can ask for it without one. */
	if (compiled->tree.has_backref != 0 || force_search != 0) {
		status = match_with_search(compiled, subject, nmatch, pmatch);
	} else {
		status = match_without_search(compiled, subject, nmatch, pmatch);
	}

	/* Reports why there is no match. */
	if (status != REG_OK)
		return status;

	/* Succeeded: the subject matches. */
	return REG_OK;
}

/*
 * Compiles a pattern.
 *
 * On failure regex holds nothing, so that regfree of it is harmless.
 *
 * Procedure referenced: POSIX.1-2024 XSH regcomp (DESCRIPTION, re_nsub and
 * the error values).
 */
int
regcomp(
	regex_t *regex,
	const char *pattern,
	int cflags)
{
	struct zed_rx_compiled *compiled;
	int status;

	/* Empties the caller's structure first, which is what a failure leaves. */
	regex->re_nsub = 0;
	regex->__opaque = NULL;
	regex->__nsub2 = 0;

	/* Allocates what the expression compiles into. */
	compiled = (struct zed_rx_compiled *)calloc(1, sizeof *compiled);
	if (compiled == NULL)
		return REG_ESPACE;

	/* Starts the tree and the programs empty, so that they can be freed at any point. */
	compiled->cflags = cflags;
	__zed_rx_tree_init(&compiled->tree, cflags);
	__zed_rx_pool_init(&compiled->pool);

	/* Reads the pattern and builds its programs. */
	status = compile_pattern(compiled, pattern);
	if (status != REG_OK) {
		compiled_destroy(compiled);
		return status;
	}

	/* Hands the compiled expression and its number of subexpressions to the caller. */
	regex->__opaque = compiled;
	regex->re_nsub = compiled->tree.group_count;

	/* Succeeded: the pattern is compiled. */
	return REG_OK;
}

/*
 * Matches a compiled expression against a string.
 *
 * An expression that was not compiled, or has been freed, is REG_BADPAT.
 *
 * Procedure referenced: POSIX.1-2024 XSH regcomp (regexec: REG_NOSUB,
 * REG_NOTBOL, REG_NOTEOL); REG_STARTEND is an extension.
 */
int
regexec(
	const regex_t *regex,
	const char *string,
	size_t nmatch,
	regmatch_t *pmatch,
	int eflags)
{
	const struct zed_rx_compiled *compiled;
	struct zed_rx_subject subject;
	int status;

	/* Refuses an expression that holds nothing. */
	compiled = (const struct zed_rx_compiled *)regex->__opaque;
	if (compiled == NULL)
		return REG_BADPAT;

	/* Says which bytes are matched and what the flags say about their edges. */
	status = make_subject(&subject, compiled->cflags, string, nmatch, pmatch, eflags);
	if (status != REG_OK)
		return status;

	/* An expression compiled with REG_NOSUB stores no offsets. */
	if ((compiled->cflags & REG_NOSUB) != 0)
		nmatch = 0;

	/* Matches the subject. */
	status = __zed_rx_match(compiled, &subject, nmatch, pmatch, 0);
	if (status != REG_OK)
		return status;

	/* Succeeded: the string matches. */
	return REG_OK;
}

/*
 * Frees what regcomp made.
 *
 * A second call, or a call after a failed regcomp, does nothing.  errno is
 * left as it was, as free does not change it.
 *
 * Procedure referenced: POSIX.1-2024 XSH regcomp (regfree).
 */
void
regfree(
	regex_t *regex)
{
	struct zed_rx_compiled *compiled;

	/* An expression that holds nothing has nothing to give back. */
	compiled = (struct zed_rx_compiled *)regex->__opaque;
	if (compiled == NULL)
		return;

	/* Frees the compiled expression and leaves the structure empty. */
	compiled_destroy(compiled);
	regex->__opaque = NULL;
}

/* Parses a pattern into the tree and makes its programs; what was made stays in compiled. */
static int
compile_pattern(
	struct zed_rx_compiled *compiled,
	const char *pattern)
{
	int status;

	/* Reads the pattern into the tree. */
	status = __zed_rx_parse(&compiled->tree, pattern);
	if (status != REG_OK)
		return status;

	/* Notes on every node what it holds. */
	status = __zed_rx_tree_finish(&compiled->tree);
	if (status != REG_OK)
		return status;

	/* Makes the programs that the matches run. */
	status = __zed_rx_plan(&compiled->pool, &compiled->tree);
	if (status != REG_OK)
		return status;

	/* Succeeded: the expression is compiled. */
	return REG_OK;
}

/* Frees a compiled expression, finished or not. */
static void
compiled_destroy(
	struct zed_rx_compiled *compiled)
{
	/* Frees the programs and the tree, then what held them. */
	__zed_rx_pool_free(&compiled->pool);
	__zed_rx_tree_free(&compiled->tree);
	free(compiled);
}

/*
 * Describes the bytes a match looks at; returns REG_NOMATCH for a REG_STARTEND
 * range that is not one.
 */
static int
make_subject(
	struct zed_rx_subject *subject,
	int cflags,
	const char *string,
	size_t nmatch,
	const regmatch_t *pmatch,
	int eflags)
{
	size_t start;
	size_t end;

	/* Takes the range pmatch[0] gives, or else the string up to its NUL. */
	if ((eflags & REG_STARTEND) != 0) {
		/* There is no range to read without a pmatch[0]. */
		if (nmatch == 0 || pmatch == NULL)
			return REG_NOMATCH;

		/* A range that begins before the string or ends before it begins holds nothing to match. */
		if (pmatch[0].rm_so < 0 || pmatch[0].rm_eo < pmatch[0].rm_so)
			return REG_NOMATCH;

		/* The range may hold NUL bytes, which are characters like any other. */
		start = (size_t)pmatch[0].rm_so;
		end = (size_t)pmatch[0].rm_eo;
	} else {
		start = 0;
		end = strlen(string);
	}

	/* Records the bytes matched. */
	subject->bytes = string;
	subject->start = start;
	subject->end = end;

	/* Records that the start of the subject is not the start of a line under REG_NOTBOL. */
	subject->not_bol = 0;
	if ((eflags & REG_NOTBOL) != 0)
		subject->not_bol = 1;

	/* Records that its end is not the end of a line under REG_NOTEOL. */
	subject->not_eol = 0;
	if ((eflags & REG_NOTEOL) != 0)
		subject->not_eol = 1;

	/* Records that newlines divide the lines under REG_NEWLINE. */
	subject->newline = 0;
	if ((cflags & REG_NEWLINE) != 0)
		subject->newline = 1;

	/* A range that goes on from a line already begun has a character before it, which the word assertions look at. */
	subject->before_start = ZED_RX_CODE_NONE;
	if ((eflags & REG_STARTEND) != 0 && (eflags & REG_NOTBOL) != 0 && start > 0)
		subject->before_start = previous_character(string, start);

	/* Succeeded: the subject is described. */
	return REG_OK;
}

/*
 * Reads the character that ends just before position (position > 0), without
 * reading anything before the start of the string.
 */
static zed_rx_code
previous_character(
	const char *bytes,
	size_t position)
{
	zed_rx_code code;
	size_t longest;
	size_t width;
	size_t size;
	unsigned char last;

	/* A byte below 0x80 is a character of its own. */
	last = (unsigned char)bytes[position - 1];
	if (last < 0x80U)
		return (zed_rx_code)last;

	/* A character is at most MB_CUR_MAX bytes, and no more than lie before. */
	longest = (size_t)MB_CUR_MAX;
	if (longest > position)
		longest = position;

	/* Looks for a character of two bytes or more that ends exactly at position. */
	for (width = longest; width >= 2; width--) {
		size = __zed_rx_decode(bytes + position - width, width, &code);
		if (size == width)
			return code;
	}

	/* The last byte alone is a character of a one-byte locale, or else a byte that begins none. */
	(void)__zed_rx_decode(bytes + position - 1, 1, &code);

	/* Succeeded: the character before position. */
	return code;
}

/*
 * Matches an expression without back references: the scan finds the whole
 * match, and the resolver chooses the parts of it when they are asked for.
 */
static int
match_without_search(
	const struct zed_rx_compiled *compiled,
	const struct zed_rx_subject *subject,
	size_t nmatch,
	regmatch_t *pmatch)
{
	struct zed_rx_window window;
	struct zed_rx_context context;
	enum zed_rx_find find;
	zed_rx_code before;
	size_t start;
	size_t end;
	size_t window_end;
	int need_spans;
	int status;

	/* Asks the scan for no more than the answer needs. */
	if (nmatch == 0) {
		find = ZED_RX_FIND_ANY;
	} else if (compiled->tree.has_minimal != 0) {
		find = ZED_RX_FIND_START;
	} else {
		find = ZED_RX_FIND_LONGEST;
	}

	/* Finds where the leftmost match begins. */
	status = __zed_rx_leftmost(&compiled->pool, ZED_RX_FORWARD, compiled->tree.set, subject, subject->start, find, &start, &end, &before);
	if (status != REG_OK)
		return status;

	/* Whether there is a match is all that was asked. */
	if (nmatch == 0)
		return REG_OK;

	/* The subexpressions are chosen only when some are asked for. */
	need_spans = 0;
	if (nmatch > 1 && compiled->tree.group_count != 0)
		need_spans = 1;

	/* The scan has already found the whole match when nothing has to be chosen. */
	if (need_spans == 0 && compiled->tree.has_minimal == 0) {
		store_whole(pmatch, nmatch, start, end);
		return REG_OK;
	}

	/* A minimal repetition may end the match anywhere up to the end of the subject. */
	window_end = end;
	if (compiled->tree.has_minimal != 0)
		window_end = subject->end;

	/* Turns the part of the subject the match lies in into characters. */
	status = __zed_rx_window_load(&window, subject, start, window_end, before);
	if (status != REG_OK)
		return status;

	/* Makes what the resolver works with. */
	status = __zed_rx_context_init(&context, compiled, subject, &window);
	if (status != REG_OK) {
		__zed_rx_window_free(&window);
		return status;
	}

	/* Chooses the end and the parts of the match, stores them, and gives the memory back. */
	status = resolve_spans(&context, nmatch, pmatch);
	__zed_rx_context_free(&context);
	__zed_rx_window_free(&window);
	if (status != REG_OK)
		return status;

	/* Succeeded: the match is stored. */
	return REG_OK;
}

/* Chooses the parts of a match that begins at the start of the context's window and stores pmatch. */
static int
resolve_spans(
	struct zed_rx_context *context,
	size_t nmatch,
	regmatch_t *pmatch)
{
	struct zed_rx_bits targets;
	size_t count;
	size_t end;
	size_t reached;
	int status;

	/* The positions where the match may end lie between the characters of the window. */
	count = context->window->count;
	status = __zed_rx_bits_init(&targets, count + 1);
	if (status != REG_OK)
		return status;

	/* A longest match ends with the window; a minimal one ends wherever the root can. */
	if (context->compiled->tree.has_minimal != 0) {
		status = __zed_rx_ends(context, context->compiled->tree.root, 0, count, &targets, &reached);
		if (status != REG_OK) {
			__zed_rx_bits_free(&targets);
			return status;
		}
	} else {
		__zed_rx_bits_set(&targets, count);
	}

	/* Chooses the end and every group. */
	status = __zed_rx_resolve(context, 0, &targets, &end);
	__zed_rx_bits_free(&targets);
	if (status != REG_OK)
		return status;

	/* Stores the match and its groups. */
	store_groups(pmatch, nmatch, context, 0, end);

	/* Succeeded: the parts are chosen. */
	return REG_OK;
}

/*
 * Matches an expression with back references (or any one, for the tests): the
 * scan finds the first place where a match could begin, and the search looks
 * for the leftmost match from there on in one window.
 */
static int
match_with_search(
	const struct zed_rx_compiled *compiled,
	const struct zed_rx_subject *subject,
	size_t nmatch,
	regmatch_t *pmatch)
{
	struct zed_rx_window window;
	struct zed_rx_context context;
	enum zed_rx_want want;
	zed_rx_code before;
	size_t start;
	size_t end;
	size_t found_start;
	size_t found_end;
	int status;

	/* Asks the search for no more than the answer needs. */
	if (nmatch == 0) {
		want = ZED_RX_WANT_ANY;
	} else if (nmatch > 1 && compiled->tree.group_count != 0) {
		want = ZED_RX_WANT_GROUPS;
	} else {
		want = ZED_RX_WANT_RANGE;
	}

	/* Finds the first position where a match could begin, with the back references as any string. */
	status = __zed_rx_leftmost(&compiled->pool, ZED_RX_FORWARD, compiled->tree.set, subject, subject->start, ZED_RX_FIND_START, &start, &end, &before);
	if (status != REG_OK)
		return status;

	/* Turns the rest of the subject into characters, once for every start the search tries. */
	status = __zed_rx_window_load(&window, subject, start, subject->end, before);
	if (status != REG_OK)
		return status;

	/* Makes what the search works with. */
	status = __zed_rx_context_init(&context, compiled, subject, &window);
	if (status != REG_OK) {
		__zed_rx_window_free(&window);
		return status;
	}

	/* Looks for the leftmost match. */
	status = __zed_rx_search(&context, want, &found_start, &found_end);

	/* Stores what was asked for, turning the window positions into byte offsets. */
	if (status == REG_OK && nmatch != 0) {
		if (want == ZED_RX_WANT_GROUPS) {
			store_groups(pmatch, nmatch, &context, found_start, found_end);
		} else {
			store_whole(pmatch, nmatch, window.offset[found_start], window.offset[found_end]);
		}
	}

	/* Gives the memory of the match back. */
	__zed_rx_context_free(&context);
	__zed_rx_window_free(&window);

	/* Reports why there is no match. */
	if (status != REG_OK)
		return status;

	/* Succeeded: the match is stored. */
	return REG_OK;
}

/* Stores the whole match, given in byte offsets, and no subexpression (nmatch > 0). */
static void
store_whole(
	regmatch_t *pmatch,
	size_t nmatch,
	size_t start,
	size_t end)
{
	size_t i;

	/* The first entry is the whole match. */
	pmatch[0].rm_so = (regoff_t)start;
	pmatch[0].rm_eo = (regoff_t)end;

	/* Every other entry says that nothing took part. */
	for (i = 1; i < nmatch; i++) {
		pmatch[i].rm_so = -1;
		pmatch[i].rm_eo = -1;
	}
}

/*
 * Stores the whole match and the groups of the context, all given as window
 * positions, as byte offsets (nmatch > 0).
 */
static void
store_groups(
	regmatch_t *pmatch,
	size_t nmatch,
	const struct zed_rx_context *context,
	size_t start,
	size_t end)
{
	const size_t *offset;
	size_t group_count;
	size_t i;

	/* Fills every entry as not taken part, then the whole match. */
	offset = context->window->offset;
	store_whole(pmatch, nmatch, offset[start], offset[end]);

	/* Stores each group that took part and that the caller has room for. */
	group_count = context->compiled->tree.group_count;
	for (i = 1; i < nmatch && i <= group_count; i++) {
		if (context->group_start[i] != ZED_RX_UNSET) {
			pmatch[i].rm_so = (regoff_t)offset[context->group_start[i]];
			pmatch[i].rm_eo = (regoff_t)offset[context->group_end[i]];
		}
	}
}
