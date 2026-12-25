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
 * first finds with the scan over the subject where it can begin, and where it
 * ends too when no choice has to be made for that.  Characters are made only
 * when the parts of the match are asked for, or when the search is needed: for
 * back references, and for minimal repetitions of more than single characters.
 * The search begins with a short part of the subject and takes a longer one
 * only when the text past it matters, so that a match settled within a short
 * part costs as much as that part and not as the rest of the subject.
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
static int find_leftmost(const struct zed_rx_compiled *compiled, const struct zed_rx_subject *subject, enum zed_rx_find find, size_t *start, size_t *end, zed_rx_code *before);
static int match_without_search(const struct zed_rx_compiled *compiled, const struct zed_rx_subject *subject, size_t nmatch, regmatch_t *pmatch);
static int resolve_spans(struct zed_rx_context *context, int settled, size_t nmatch, regmatch_t *pmatch);
static int match_with_search(const struct zed_rx_compiled *compiled, const struct zed_rx_subject *subject, size_t nmatch, regmatch_t *pmatch, int force_search);
static int match_line(const struct zed_rx_compiled *compiled, const struct zed_rx_subject *subject, size_t nmatch, regmatch_t *pmatch, size_t *start, zed_rx_code *before);
static int match_walk(const struct zed_rx_compiled *compiled, const struct zed_rx_subject *subject, size_t nmatch, regmatch_t *pmatch, size_t start, size_t end, int *decided);
static int match_in_parts(const struct zed_rx_compiled *compiled, const struct zed_rx_subject *subject, size_t nmatch, regmatch_t *pmatch, size_t limit, size_t *from, zed_rx_code *before);
static int match_window(const struct zed_rx_compiled *compiled, const struct zed_rx_subject *subject, size_t nmatch, regmatch_t *pmatch, size_t to, size_t *from, zed_rx_code *before, size_t *count, size_t *passed);
static size_t part_end(const struct zed_rx_subject *subject, size_t from, size_t count);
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
		status = match_with_search(compiled, subject, nmatch, pmatch, force_search);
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
	regex->__compiled = NULL;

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
	regex->__compiled = compiled;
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
	compiled = (const struct zed_rx_compiled *)regex->__compiled;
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
	compiled = (struct zed_rx_compiled *)regex->__compiled;
	if (compiled == NULL)
		return;

	/* Frees the compiled expression and leaves the structure empty. */
	compiled_destroy(compiled);
	regex->__compiled = NULL;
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

	/* Makes the table that the scan of the forward program uses. */
	status = __zed_rx_scan_make(&compiled->scan, &compiled->pool, compiled->tree.set, (compiled->cflags & REG_NEWLINE) != 0);
	if (status != REG_OK)
		return status;

	/* Makes the table that divides a match into its groups, when groups are few and can be asked for. */
	if (compiled->tree.group_count >= 1 && compiled->tree.group_count <= ZED_RX_WALK_GROUPS_MAX && compiled->tree.has_backref == 0 && (compiled->cflags & REG_NOSUB) == 0) {
		status = __zed_rx_walk_make(&compiled->walk, &compiled->scan, &compiled->pool);
		if (status != REG_OK)
			return status;
	}

	/* Lays out an expression with back references that is one straight line. */
	__zed_rx_chain_make(&compiled->chain, &compiled->tree, &compiled->pool, &compiled->scan);

	/* Succeeded: the expression is compiled. */
	return REG_OK;
}

/* Frees a compiled expression, finished or not. */
static void
compiled_destroy(
	struct zed_rx_compiled *compiled)
{
	/* Frees the table, the programs and the tree, then what held them. */
	__zed_rx_walk_free(&compiled->walk);
	__zed_rx_scan_free(&compiled->scan);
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
		(void)__zed_rx_decode_before(string, 0, start, &subject->before_start);

	/* Succeeded: the subject is described. */
	return REG_OK;
}

/*
 * Finds the leftmost match of the forward program from the subject's start,
 * with the table of the expression when it has one.
 */
static int
find_leftmost(
	const struct zed_rx_compiled *compiled,
	const struct zed_rx_subject *subject,
	enum zed_rx_find find,
	size_t *start,
	size_t *end,
	zed_rx_code *before)
{
	int status;

	/* A table that was made scans faster; without one the program is followed. */
	if (compiled->scan.place != NULL) {
		status = __zed_rx_scan_run(&compiled->scan, &compiled->pool, compiled->tree.set, subject, find, start, end, before);
	} else {
		status = __zed_rx_leftmost(&compiled->pool, ZED_RX_FORWARD, compiled->tree.set, subject, subject->start, find, start, end, before);
	}
	if (status != REG_OK)
		return status;

	/* Succeeded: the leftmost match is stored. */
	return REG_OK;
}

/*
 * Matches an expression without back references.  The scan finds where the
 * match begins, and its end too unless a minimal repetition of more than single
 * characters has to be chosen; such an expression is searched in short parts,
 * and the resolver chooses the parts of the match when they are asked for.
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
	zed_rx_code part_before;
	size_t start;
	size_t end;
	size_t from;
	size_t window_end;
	int need_spans;
	int settled;
	int decided;
	int status;

	/* Asks the scan for no more than the answer needs. */
	if (nmatch == 0) {
		find = ZED_RX_FIND_ANY;
	} else if (compiled->tree.has_minimal == 0) {
		find = ZED_RX_FIND_LONGEST;
	} else if ((compiled->tree.root->flags & ZED_RX_NODE_LINEAR) != 0) {
		find = ZED_RX_FIND_SHORTEST;
	} else {
		find = ZED_RX_FIND_START;
	}

	/* Finds where the leftmost match begins. */
	status = find_leftmost(compiled, subject, find, &start, &end, &before);
	if (status != REG_OK)
		return status;

	/* Whether there is a match is all that was asked. */
	if (nmatch == 0)
		return REG_OK;

	/* The subexpressions are chosen only when some are asked for. */
	need_spans = 0;
	if (nmatch > 1 && compiled->tree.group_count != 0)
		need_spans = 1;

	/* The scan has found the end of the match unless a minimal repetition leaves it open. */
	settled = 0;
	if (find != ZED_RX_FIND_START)
		settled = 1;

	/* The scan has already found the whole match when nothing has to be chosen. */
	if (need_spans == 0 && settled != 0) {
		store_whole(pmatch, nmatch, start, end);
		return REG_OK;
	}

	/* A match with a known end that can be divided in one way only needs no resolver. */
	if (settled != 0 && compiled->walk.count != 0) {
		status = match_walk(compiled, subject, nmatch, pmatch, start, end, &decided);
		if (status != REG_OK)
			return status;
		if (decided != 0)
			return REG_OK;
	}

	/* The end of an open match is looked for in short parts of the subject first. */
	if (settled == 0) {
		from = start;
		part_before = before;
		status = match_in_parts(compiled, subject, nmatch, pmatch, ZED_RX_PART_MAX, &from, &part_before);
		if (status != ZED_RX_SEARCH_LONG)
			return status;
	}

	/* A match that is not settled may end anywhere up to the end of the subject. */
	window_end = end;
	if (settled == 0)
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
	status = resolve_spans(&context, settled, nmatch, pmatch);
	__zed_rx_context_free(&context);
	__zed_rx_window_free(&window);
	if (status != REG_OK)
		return status;

	/* Succeeded: the match is stored. */
	return REG_OK;
}

/*
 * Chooses the parts of a match that begins at the start of the context's window
 * and stores pmatch.  With settled the match ends where the window does.
 */
static int
resolve_spans(
	struct zed_rx_context *context,
	int settled,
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

	/* A settled match ends with the window; another ends wherever the root can. */
	if (settled == 0) {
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
 * for the leftmost match from there on, in short parts of the subject first and
 * then in one window up to its end.
 */
static int
match_with_search(
	const struct zed_rx_compiled *compiled,
	const struct zed_rx_subject *subject,
	size_t nmatch,
	regmatch_t *pmatch,
	int force_search)
{
	zed_rx_code before;
	size_t start;
	size_t end;
	size_t count;
	size_t passed;
	int status;

	/* Finds the first position where a match could begin, with the back references as any string. */
	status = find_leftmost(compiled, subject, ZED_RX_FIND_START, &start, &end, &before);
	if (status != REG_OK)
		return status;

	/* A straight line with back references is matched as one, unless the search is asked for. */
	if (force_search == 0 && compiled->chain.count != 0) {
		status = match_line(compiled, subject, nmatch, pmatch, &start, &before);
		if (status != ZED_RX_SEARCH_LONG)
			return status;
	}

	/* Looks in short parts from there; start and before move past the text where no match begins. */
	status = match_in_parts(compiled, subject, nmatch, pmatch, (size_t)-1, &start, &before);

	/* Searches the rest of the subject as one window when parts are not worth it. */
	if (status == ZED_RX_SEARCH_LONG)
		status = match_window(compiled, subject, nmatch, pmatch, subject->end, &start, &before, &count, &passed);

	/* Reports why there is no match. */
	if (status != REG_OK)
		return status;

	/* Succeeded: the match is stored. */
	return REG_OK;
}

/*
 * Matches the straight line of an expression with back references from *start
 * on and stores pmatch.  When the line costs too much, answers
 * ZED_RX_SEARCH_LONG with *start the start still to be tried and *before the
 * character before it.
 */
static int
match_line(
	const struct zed_rx_compiled *compiled,
	const struct zed_rx_subject *subject,
	size_t nmatch,
	regmatch_t *pmatch,
	size_t *start,
	zed_rx_code *before)
{
	size_t group_start[ZED_RX_CHAIN_GROUPS_MAX + 1];
	size_t group_end[ZED_RX_CHAIN_GROUPS_MAX + 1];
	size_t from;
	size_t at;
	size_t end;
	size_t i;
	int want;
	int status;

	/* Asks for no more than the answer needs. */
	want = ZED_RX_WANT_GROUPS;
	if (nmatch == 0) {
		want = ZED_RX_WANT_ANY;
	} else if (nmatch == 1 || compiled->tree.group_count == 0) {
		want = ZED_RX_WANT_RANGE;
	}

	/* Tries the starts one after another. */
	from = *start;
	status = __zed_rx_chain_run(&compiled->chain, &compiled->scan, &compiled->pool, compiled->tree.set, (compiled->cflags & REG_ICASE) != 0, subject, &from, want, &at, &end, group_start, group_end);
	if (status == ZED_RX_SEARCH_LONG) {
		*start = from;
		*before = subject->before_start;
		if (from != subject->start)
			(void)__zed_rx_decode_before(subject->bytes, subject->start, from, before);
		return status;
	}
	if (status != REG_OK)
		return status;

	/* Stores the match, then each group that took part and that the caller has room for. */
	if (nmatch == 0)
		return REG_OK;
	store_whole(pmatch, nmatch, at, end);
	if (want == ZED_RX_WANT_GROUPS) {
		for (i = 1; i < nmatch && i <= compiled->tree.group_count; i++) {
			if (group_end[i] != ZED_RX_UNSET) {
				pmatch[i].rm_so = (regoff_t)group_start[i];
				pmatch[i].rm_eo = (regoff_t)group_end[i];
			}
		}
	}

	/* Succeeded: the match is stored. */
	return REG_OK;
}

/*
 * Divides the match from start to end with the walk table and stores pmatch,
 * or stores 0 in decided when there may be more than one way.
 */
static int
match_walk(
	const struct zed_rx_compiled *compiled,
	const struct zed_rx_subject *subject,
	size_t nmatch,
	regmatch_t *pmatch,
	size_t start,
	size_t end,
	int *decided)
{
	size_t group_start[ZED_RX_WALK_GROUPS_MAX + 1];
	size_t group_end[ZED_RX_WALK_GROUPS_MAX + 1];
	size_t group_count;
	size_t i;
	int status;

	/* Walks the match. */
	group_count = compiled->tree.group_count;
	status = __zed_rx_walk_run(&compiled->walk, &compiled->scan, &compiled->pool, compiled->tree.set, subject, start, end, group_start, group_end, group_count, decided);
	if (status != REG_OK)
		return status;
	if (*decided == 0)
		return REG_OK;

	/* Stores the match, then each group that took part and that the caller has room for. */
	store_whole(pmatch, nmatch, start, end);
	for (i = 1; i < nmatch && i <= group_count; i++) {
		if (group_end[i] != ZED_RX_UNSET) {
			pmatch[i].rm_so = (regoff_t)group_start[i];
			pmatch[i].rm_eo = (regoff_t)group_end[i];
		}
	}

	/* Succeeded: the groups are stored. */
	return REG_OK;
}

/*
 * Searches a part of the subject from *from on, of ZED_RX_PART_FIRST characters
 * at first and longer while the text past it matters, and moves it past the
 * text where no match begins.  Stores a match found.  Answers
 * ZED_RX_SEARCH_LONG when a part would be longer than limit or half the rest of
 * the subject, or a search of one cost too much; *from and *before (the
 * character before *from) then give a place no match begins before.
 */
static int
match_in_parts(
	const struct zed_rx_compiled *compiled,
	const struct zed_rx_subject *subject,
	size_t nmatch,
	regmatch_t *pmatch,
	size_t limit,
	size_t *from,
	zed_rx_code *before)
{
	size_t size;
	size_t to;
	size_t count;
	size_t passed;
	int status;

	/* Searches longer and longer parts of the subject from *from, until one settles the answer. */
	size = ZED_RX_PART_FIRST;
	for (;;) {
		/* A part that long costs about as much as the rest of the subject. */
		if (size > limit || (subject->end - *from) / 2 <= size)
			return ZED_RX_SEARCH_LONG;
		to = part_end(subject, *from, size);
		if (to == subject->end)
			return ZED_RX_SEARCH_LONG;

		/* Searches this part; a match or a failure ends the search. */
		status = match_window(compiled, subject, nmatch, pmatch, to, from, before, &count, &passed);
		if (status != ZED_RX_SEARCH_MORE)
			return status;

		/*
		 * A start not settled in the first half of the part needs a longer
		 * one.  The equal case counts, or a part of one character would
		 * never grow.
		 */
		if (passed <= count / 2)
			size *= ZED_RX_PART_GROWTH;
	}
}

/*
 * Searches one window of the subject from *from to to, and stores a match found.
 * On ZED_RX_SEARCH_MORE or ZED_RX_SEARCH_LONG no match begins before window
 * position *passed, out of *count characters; *from and *before are moved there.
 */
static int
match_window(
	const struct zed_rx_compiled *compiled,
	const struct zed_rx_subject *subject,
	size_t nmatch,
	regmatch_t *pmatch,
	size_t to,
	size_t *from,
	zed_rx_code *before,
	size_t *count,
	size_t *passed)
{
	struct zed_rx_window window;
	struct zed_rx_context context;
	enum zed_rx_want want;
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

	/* Turns the window into characters, once for every start the search tries. */
	status = __zed_rx_window_load(&window, subject, *from, to, *before);
	if (status != REG_OK)
		return status;

	/* Makes what the search works with. */
	status = __zed_rx_context_init(&context, compiled, subject, &window);
	if (status != REG_OK) {
		__zed_rx_window_free(&window);
		return status;
	}

	/* Looks for the leftmost match. */
	found_start = 0;
	found_end = 0;
	status = __zed_rx_search(&context, want, &found_start, &found_end);

	/* Stores what was asked for, turning the window positions into byte offsets. */
	if (status == REG_OK && nmatch != 0) {
		if (want == ZED_RX_WANT_GROUPS) {
			store_groups(pmatch, nmatch, &context, found_start, found_end);
		} else {
			store_whole(pmatch, nmatch, window.offset[found_start], window.offset[found_end]);
		}
	}

	/* Moves past the characters no match begins at, before the window is given back. */
	if (status == ZED_RX_SEARCH_MORE || status == ZED_RX_SEARCH_LONG) {
		*count = window.count;
		*passed = found_start;
		if (found_start > 0) {
			*before = window.code[found_start - 1];
			*from = window.offset[found_start];
		}
	}

	/* Gives the memory of the window back. */
	__zed_rx_context_free(&context);
	__zed_rx_window_free(&window);

	/* The match, no match, or why the search stopped. */
	return status;
}

/* Gives the byte offset count characters after from, or the end of the subject when that comes first. */
static size_t
part_end(
	const struct zed_rx_subject *subject,
	size_t from,
	size_t count)
{
	zed_rx_code code;
	size_t position;

	/* Steps over one character after another, as the window reads them. */
	position = from;
	while (count != 0 && position < subject->end) {
		position += __zed_rx_decode(subject->bytes + position, subject->end - position, &code);
		count--;
	}

	/* The end of the part. */
	return position;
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
