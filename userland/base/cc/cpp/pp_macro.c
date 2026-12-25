/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Macro definition and expansion (C90 6.8.3).
 *
 * Every token carries a hide set, the macro names that may not replace it;
 * an expansion's result gets the invocation's hide set, intersected with
 * the closing parenthesis's for a function-like macro, plus the macro's own
 * name, and is pushed as a context to be rescanned.  Hide sets are interned
 * sorted id lists, so the sets are shared and compare by index.  Argument
 * pre-expansion is bounded in depth.
 *
 * Expanding a token list in isolation (an argument, or a line of a
 * directive) pushes the tokens as a context that ends in a marker token of
 * kind PP_TOKEN_END, and reads until the marker, so that nothing after the
 * list is consumed and a function-like macro name at its end is not an
 * invocation.  The contexts above the marker are dropped when the
 * expansion ends.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "cpp/pp.h"

static int is_punctuator(const struct pp_token *token, const char *text);
static int reserved_name(const struct pp_state *pp, const char *name);
static void free_arguments(struct zc_vec *arguments);
static uint32_t hide_set_combine(struct pp_state *pp, uint32_t left, uint32_t right, int intersect);
static int define_from_line(struct pp_state *pp, const struct zc_loc *loc, struct zc_vec *line, const struct zc_vec *ends, size_t line_end);
static void set_traditional_text(struct pp_state *pp, struct pp_macro *macro, const struct zc_vec *line, size_t body_start, const struct zc_vec *ends, size_t line_end);
static void drop_definition_comments(struct zc_vec *line);
static int expand_tokens(struct pp_state *pp, const struct pp_token *tokens, size_t count, int operators, struct zc_vec *expanded);
static void restore_contexts(struct pp_state *pp, struct pp_context *saved);
static void append_escaped(struct zc_buf *text, const char *spelling, int escape);
static int collect_arguments(struct pp_state *pp, const struct pp_macro *macro, const struct pp_token *name, struct zc_vec *arguments, struct pp_token *close_paren, int *omitted);
static int expand_argument(struct pp_state *pp, const struct zc_vec *argument, struct zc_vec *expanded);
static int only_comments(const struct zc_vec *tokens);
static int in_system_header(const struct pp_state *pp, const struct pp_macro *macro);
static int stringize(struct pp_state *pp, const struct zc_vec *argument, const struct zc_loc *loc, struct pp_token *result);
static int paste_all(struct pp_state *pp, struct zc_vec *tokens, int keep_placemarkers);
static int paste_pair(struct pp_state *pp, const struct pp_token *left, const struct pp_token *right, struct pp_token *result);
static void trim_paste_operand(struct pp_state *pp, struct zc_vec *tokens, size_t first, int before, int after);
static int substitute(struct pp_state *pp, const struct pp_macro *macro, const struct pp_token *name, struct zc_vec *arguments, int omitted, uint32_t hide_set, struct zc_vec *result);
static int expand_builtin(struct pp_state *pp, const struct pp_macro *macro, const struct pp_token *name);
static int same_definition(const struct pp_macro *left, const struct pp_macro *right);
static int find_param(const struct pp_macro *macro, const char *name);
static const struct pp_hide_set *hide_set_at(const struct pp_state *pp, uint32_t index);
static uint32_t hide_set_make(struct pp_state *pp, const uint32_t *ids, unsigned count);
static void push_context(struct pp_state *pp, struct zc_vec *tokens);
static int parse_variadic_params(struct pp_state *pp, struct pp_macro *macro, struct zc_vec *line, size_t position, int named);
static int collect_variadic_argument(struct pp_state *pp, const struct pp_macro *macro, const struct pp_token *name, struct zc_vec *arguments);
static int check_va_opt(struct pp_state *pp, const struct pp_macro *macro, const struct zc_loc *loc);
static int substitute_va_opt(struct pp_state *pp, const struct pp_macro *macro, const struct pp_token *name, struct zc_vec *arguments, struct zc_vec *expanded_cache, int *ready, const struct pp_token *tokens, unsigned count, struct zc_vec *result);
static int substitute_list(struct pp_state *pp, const struct pp_macro *macro, const struct pp_token *name, struct zc_vec *arguments, int omitted, struct zc_vec *expanded_cache, int *ready, size_t begin, size_t end, struct zc_vec *result);
static int is_va_opt_token(const struct pp_state *pp, const struct pp_macro *macro, const struct pp_token *token);
static size_t find_va_opt_close(const struct pp_macro *macro, size_t open);
static void remove_placemarkers(struct zc_vec *tokens);

/*
 * #define: reads the rest of the line.
 *
 * The line's tokens are read up to the new-line; the first is the macro's
 * name.  A malformed definition is diagnosed and leaves the macro table as
 * it was.
 */
void
pp_define_macro(
	struct pp_state *pp,
	const struct zc_loc *loc)
{
	struct zc_vec line;
	struct zc_vec ends;
	struct pp_token token;
	struct pp_token *slot;
	const struct pp_token *name;
	size_t *end_slot;
	size_t line_end;
	int keep_comments;
	int status;

	/* Starts an empty list for the tokens of the directive line, and one for where each token ends. */
	zc_vec_init(&line, sizeof(struct pp_token));
	zc_vec_init(&ends, sizeof(size_t));

	/* The traditional mode keeps the comments of a replacement list as text, so its tokens are read without them. */
	keep_comments = (pp->options->keep_comments > 1 && pp->options->traditional == 0);

	/* Reads the tokens up to the end of the line or of the file; -CC keeps the comments too. */
	pp->reading_definition = 1;
	for (;;) {
		if (keep_comments != 0)
			status = pp_lex_text_token(pp, pp->source, &token);
		else
			status = pp_lex_token(pp, pp->source, 0, &token);
		if (status <= 0)
			break;

		slot = zc_vec_push(&line);
		*slot = token;
		end_slot = zc_vec_push(&ends);
		*end_slot = pp->source->position;
	}
	pp->reading_definition = 0;
	if (keep_comments != 0)
		drop_definition_comments(&line);

	/* The line ends at its new-line, which is not part of the replacement text. */
	line_end = pp->source->position;
	if (status == 0 && line_end > 0)
		line_end--;

	/* Defines the macro the line describes, and records its line for -dD and -dN. */
	status = define_from_line(pp, loc, &line, &ends, line_end);
	if (status == 0) {
		name = zc_vec_at(&line, 0);
		pp_echo_definition(pp, loc, name->spelling, pp_macro_find(pp, name->spelling));
	}
	zc_vec_free(&ends);
	zc_vec_free(&line);
}

/*
 * -D name[=value] / -U name; 0 or -1.
 *
 * -D name is the definition "name 1" and -D name=value is "name value", so
 * the text before the first '=' may carry a parameter list.  -U forgets the
 * name.
 */
int
pp_define_option(
	struct pp_state *pp,
	const char *text,
	int undefine)
{
	struct zc_loc loc;
	struct zc_vec line;
	struct zc_buf definition;
	struct pp_token pair[2];
	struct pp_token *lexed;
	struct pp_token *slot;
	const char *equal;
	size_t length;
	size_t index;
	unsigned count;
	int status;
	int reserved;
	int valid;

	/* A command-line definition has no file. */
	loc.file = NULL;
	loc.line = 0;
	loc.column = 0;

	/* -U: reads the name and drops its definition. */
	if (undefine != 0) {
		length = strlen(text);

		/* The text must be exactly one identifier. */
		status = pp_lex_spelling(pp, text, length, 1, pair, 2, &count);
		valid = 0;
		if (status == 0 && count == 1) {
			if (pair[0].kind == PP_TOKEN_IDENTIFIER)
				valid = 1;
		}

		if (valid == 0) {
			zc_error(pp->diag, &loc, "invalid macro name \"%s\" in -U", text);
			return -1;
		}

		/* defined and the built-in macros cannot be undefined (C90 6.8.8). */
		reserved = reserved_name(pp, pair[0].spelling);
		if (reserved != 0) {
			zc_error(pp->diag, &loc, "\"%s\" cannot be undefined", text);
			return -1;
		}

		/* The table never removes a key, so the tombstone says it is gone. */
		zc_hash_put(&pp->macros, pair[0].spelling, pair[0].length, &pp_undefined_marker);

		/* Succeeded: the name is no longer a macro. */
		return 0;
	}

	/* Makes the text of the equivalent #define line. */
	zc_buf_init(&definition);
	equal = strchr(text, '=');
	if (equal == NULL) {
		zc_buf_puts(&definition, text);
		zc_buf_puts(&definition, " 1");
	} else {
		zc_buf_append(&definition, text, (size_t)(equal - text));
		zc_buf_putc(&definition, ' ');
		zc_buf_puts(&definition, equal + 1);
	}

	/* Lexes it; no token is longer than a character, so the text bounds their number. */
	lexed = zc_xmalloc((definition.length + 1) * sizeof(*lexed));
	status = pp_lex_spelling(pp, (const char *)definition.data, definition.length, 1, lexed, (unsigned)(definition.length + 1), &count);
	if (status != 0) {
		zc_error(pp->diag, &loc, "invalid macro definition \"%s\" in -D", text);
		free(lexed);
		zc_buf_free(&definition);
		return -1;
	}

	/* Collects the tokens as the line of a #define. */
	zc_vec_init(&line, sizeof(struct pp_token));
	for (index = 0; index < count; index++) {
		slot = zc_vec_push(&line);
		*slot = lexed[index];
	}

	/* Defines the macro. */
	status = define_from_line(pp, &loc, &line, NULL, 0);
	zc_vec_free(&line);
	free(lexed);
	zc_buf_free(&definition);

	/* Reports a definition that was refused. */
	if (status != 0)
		return -1;

	/* Succeeded: the macro is defined. */
	return 0;
}

/*
 * 1 if replaced (result pushed as a context), 0 if not an invocation.
 *
 * An invocation that is malformed (a wrong number of arguments, a missing
 * closing parenthesis, an expansion nested too deep) is consumed, diagnosed
 * and replaced by nothing, and 1 is returned; an expansion nested too deep
 * also sets the run's stopped flag.
 */
int
pp_expand(
	struct pp_state *pp,
	const struct pp_token *name,
	struct pp_macro *macro)
{
	struct zc_vec arguments;
	struct zc_vec result;
	struct pp_token close_paren;
	struct pp_token *token;
	uint32_t hide_set;
	uint32_t shared;
	size_t index;
	int status;
	int omitted;

	/* A built-in macro is replaced by a token computed from the invocation. */
	if (macro->builtin != 0) {
		status = expand_builtin(pp, macro, name);
		return status;
	}

	/* Starts the argument list and the replacement. */
	zc_vec_init(&arguments, sizeof(struct zc_vec));
	zc_vec_init(&result, sizeof(struct pp_token));

	/* An object-like macro has no variable arguments to leave out. */
	omitted = 0;

	/* Finds the hide set of the replacement: the names that may not be replaced in it again. */
	if (macro->function_like == 0) {
		hide_set = pp_hide_set_add(pp, name->hide_set, macro->name_id);
	} else {
		status = collect_arguments(pp, macro, name, &arguments, &close_paren, &omitted);

		/* A name not followed by an open parenthesis stays what it is. */
		if (status == 0) {
			free_arguments(&arguments);
			zc_vec_free(&result);
			return 0;
		}

		/* A malformed invocation was diagnosed and is dropped. */
		if (status < 0) {
			free_arguments(&arguments);
			zc_vec_free(&result);
			return 1;
		}

		/* Names are inherited only when the name and the closing parenthesis came from one expansion. */
		shared = pp_hide_set_intersect(pp, name->hide_set, close_paren.hide_set);
		hide_set = pp_hide_set_add(pp, shared, macro->name_id);
	}

	/* -dU writes the definition of a macro the first time it is replaced. */
	pp_echo_use(pp, &name->loc, macro->name, macro);

	/* Builds the replacement with the arguments put in. */
	status = substitute(pp, macro, name, &arguments, omitted, hide_set, &result);
	free_arguments(&arguments);
	if (status < 0) {
		zc_vec_free(&result);
		return 1;
	}

	/* Text of a system header stays the system header's where it uses a macro of the program. */
	if (pp->source != NULL && pp->source->system != 0) {
		for (index = 0; index < result.count; index++) {
			token = zc_vec_at(&result, index);
			token->flags |= PP_TOKEN_SYSTEM_HEADER;
		}
	}

	/* Pushes the replacement to be read again, which is the rescan. */
	push_context(pp, &result);

	/* Succeeded: the invocation was replaced. */
	return 1;
}

/*
 * Fully expands a token list in isolation (#include, #line, #if); 0 or -1.
 *
 * result is initialized here to the expanded tokens (struct pp_token) and
 * belongs to the caller afterwards.  -1 means the expansion was nested too
 * deep and the run is stopped.
 */
int
pp_expand_line(
	struct pp_state *pp,
	const struct pp_token *tokens,
	size_t count,
	struct zc_vec *result)
{
	const struct pp_token *token;
	size_t index;
	size_t kept;
	int status;

	/* Starts the result empty. */
	zc_vec_init(result, sizeof(struct pp_token));

	/* Expands the list as if it were all of the source. */
	status = expand_tokens(pp, tokens, count, 0, result);

	/* A comment that a -CC replacement list brought is white space to the directive. */
	kept = 0;
	for (index = 0; index < result->count; index++) {
		token = zc_vec_at(result, index);
		if (token->kind == PP_TOKEN_COMMENT)
			continue;
		if (kept != index)
			*(struct pp_token *)zc_vec_at(result, kept) = *token;
		kept++;
	}
	result->count = kept;

	/* Reports an expansion that had to stop. */
	if (status < 0)
		return -1;

	/* Succeeded: result holds the expanded tokens. */
	return 0;
}

/*
 * Returns the hide set set plus name_id (sets are shared and never changed).
 */
uint32_t
pp_hide_set_add(
	struct pp_state *pp,
	uint32_t set,
	uint32_t name_id)
{
	uint32_t single;
	uint32_t added;

	/* Makes the set that holds only the name, then joins the two. */
	single = hide_set_make(pp, &name_id, 1);
	added = hide_set_combine(pp, set, single, 0);

	/* Succeeded: the set with the name in it. */
	return added;
}

/*
 * Returns the union of two hide sets.
 */
uint32_t
pp_hide_set_union(
	struct pp_state *pp,
	uint32_t left,
	uint32_t right)
{
	uint32_t joined;

	/* Merges the two sorted lists keeping every id. */
	joined = hide_set_combine(pp, left, right, 0);

	/* Succeeded: the set of the ids of either. */
	return joined;
}

/*
 * Returns the intersection of two hide sets.
 */
uint32_t
pp_hide_set_intersect(
	struct pp_state *pp,
	uint32_t left,
	uint32_t right)
{
	uint32_t common;

	/* Merges the two sorted lists keeping only the ids in both. */
	common = hide_set_combine(pp, left, right, 1);

	/* Succeeded: the set of the ids of both. */
	return common;
}

/*
 * Tells whether a hide set holds name_id: 1 or 0.
 */
int
pp_hide_set_contains(
	const struct pp_state *pp,
	uint32_t set,
	uint32_t name_id)
{
	const struct pp_hide_set *members;
	unsigned low;
	unsigned high;
	unsigned middle;

	/* Bisects the sorted ids. */
	members = hide_set_at(pp, set);
	low = 0;
	high = members->count;
	while (low < high) {
		middle = low + (high - low) / 2;
		if (members->ids[middle] < name_id) {
			low = middle + 1;
		} else if (members->ids[middle] > name_id) {
			high = middle;
		} else {
			/* The id is a member. */
			return 1;
		}
	}

	/* The id is not a member. */
	return 0;
}

/*
 * Returns the small number of an interned macro name, giving a new one (from 1) at first use.
 */
uint32_t
pp_name_id(
	struct pp_state *pp,
	const char *name)
{
	const char *interned;
	uint32_t *slot;

	/* Interns the name, so that the table's key lives as long as the run. */
	interned = pp_intern(pp, name, strlen(name));

	/* A name seen before keeps its number. */
	slot = zc_hash_get(&pp->name_ids, interned, strlen(interned));
	if (slot != NULL)
		return *slot;

	/* Gives the name the next number; the numbers start at 1 so that 0 means none. */
	if (pp->next_name_id == 0)
		pp->next_name_id = 1;
	slot = zc_arena_alloc(&pp->arena, sizeof(*slot), 4);
	*slot = pp->next_name_id;
	pp->next_name_id++;
	zc_hash_put(&pp->name_ids, interned, strlen(interned), slot);

	/* Succeeded: the new number of the name. */
	return *slot;
}

/*
 * Tells whether a token is the punctuator spelled text.
 *
 * The operators # and ## also match their digraph spellings, which are the
 * same operators written differently (C99 6.4.6 paragraph 3).
 */
static int
is_punctuator(
	const struct pp_token *token,
	const char *text)
{
	int different;

	/* Only a punctuator token can be an operator of the preprocessor. */
	if (token->kind != PP_TOKEN_PUNCTUATOR)
		return 0;

	/* Compares the spelling with the operator asked for. */
	different = strcmp(token->spelling, text);
	if (different == 0)
		return 1;

	/* The stringizing operator may be spelled %:. */
	different = strcmp(text, "#");
	if (different == 0) {
		different = strcmp(token->spelling, "%:");
		if (different == 0)
			return 1;
	}

	/* The pasting operator may be spelled %:%:. */
	different = strcmp(text, "##");
	if (different == 0) {
		different = strcmp(token->spelling, "%:%:");
		if (different == 0)
			return 1;
	}

	/* Reports that the token is some other punctuator. */
	return 0;
}

/* Tells whether a name is defined or the name of a built-in macro, which no directive may redefine (C90 6.8.8). */
static int
reserved_name(
	const struct pp_state *pp,
	const char *name)
{
	const struct pp_macro *existing;
	int different;

	/* defined is an operator of #if, never a macro. */
	different = strcmp(name, "defined");
	if (different == 0)
		return 1;

	/* A built-in macro stays what the preprocessor made it. */
	existing = zc_hash_get(&pp->macros, name, strlen(name));
	if (existing != NULL && existing->builtin != 0)
		return 1;

	/* Succeeded: any other name may be defined. */
	return 0;
}

/* Frees a list of arguments and every argument's tokens. */
static void
free_arguments(
	struct zc_vec *arguments)
{
	struct zc_vec *argument;
	size_t index;

	/* Frees each argument's token list. */
	for (index = 0; index < arguments->count; index++) {
		argument = zc_vec_at(arguments, index);
		zc_vec_free(argument);
	}

	/* Frees the list itself. */
	zc_vec_free(arguments);
}

/* Merges two sorted id lists into the union or the intersection and returns its hide set. */
static uint32_t
hide_set_combine(
	struct pp_state *pp,
	uint32_t left,
	uint32_t right,
	int intersect)
{
	const struct pp_hide_set *left_set;
	const struct pp_hide_set *right_set;
	const uint32_t *left_ids;
	const uint32_t *right_ids;
	uint32_t *merged;
	unsigned left_count;
	unsigned right_count;
	unsigned left_at;
	unsigned right_at;
	unsigned merged_count;
	uint32_t combined;

	/* A set combined with itself is itself, for the union and the intersection alike. */
	if (left == right)
		return left;

	/* Reads both lists out first, since making a set may move the table. */
	left_set = hide_set_at(pp, left);
	left_ids = left_set->ids;
	left_count = left_set->count;
	right_set = hide_set_at(pp, right);
	right_ids = right_set->ids;
	right_count = right_set->count;

	/* The empty set is the identity of the union and the zero of the intersection. */
	if (left_count == 0) {
		if (intersect != 0)
			return 0;
		return right;
	}

	if (right_count == 0) {
		if (intersect != 0)
			return 0;
		return left;
	}

	/* Walks both lists in order, taking the smaller id first. */
	merged = zc_xmalloc((size_t)(left_count + right_count) * sizeof(*merged));
	left_at = 0;
	right_at = 0;
	merged_count = 0;
	while (left_at < left_count && right_at < right_count) {
		if (left_ids[left_at] < right_ids[right_at]) {
			/* An id only in the left list is in the union only. */
			if (intersect == 0) {
				merged[merged_count] = left_ids[left_at];
				merged_count++;
			}

			left_at++;
		} else if (left_ids[left_at] > right_ids[right_at]) {
			/* An id only in the right list is in the union only. */
			if (intersect == 0) {
				merged[merged_count] = right_ids[right_at];
				merged_count++;
			}

			right_at++;
		} else {
			/* An id in both lists is in both results, once. */
			merged[merged_count] = left_ids[left_at];
			merged_count++;
			left_at++;
			right_at++;
		}
	}

	/* The union keeps what is left of either list. */
	if (intersect == 0) {
		while (left_at < left_count) {
			merged[merged_count] = left_ids[left_at];
			merged_count++;
			left_at++;
		}

		while (right_at < right_count) {
			merged[merged_count] = right_ids[right_at];
			merged_count++;
			right_at++;
		}
	}

	/* Finds or makes the shared set of the merged list. */
	combined = hide_set_make(pp, merged, merged_count);
	free(merged);

	/* Succeeded: the combined set. */
	return combined;
}

/*
 * -CC: drops the comments of a #define line that are not part of the replacement list.
 *
 * Those before the name and in the parameter list go, and so do those
 * next to a # or ## operator, so that keeping comments never changes what
 * the definition means.  A dropped comment is white space before the next
 * token.  A comment right after the name starts the replacement list of an
 * object-like macro, with white space before it.
 */
static void
drop_definition_comments(
	struct zc_vec *line)
{
	struct pp_token *tokens;
	size_t count;
	size_t index;
	size_t kept;
	size_t next;
	size_t body;
	int drop;
	int space;

	tokens = line->items;
	count = line->count;

	/* Finds the name, and the start of the replacement list after the parameters. */
	index = 0;
	while (index < count && tokens[index].kind == PP_TOKEN_COMMENT)
		index++;
	body = index + 1;
	if (body < count && is_punctuator(&tokens[body], "(") && (tokens[body].flags & PP_TOKEN_LEADING_SPACE) == 0) {
		while (body < count && is_punctuator(&tokens[body], ")") == 0)
			body++;
		body++;
	} else if (body < count && tokens[body].kind == PP_TOKEN_COMMENT) {
		tokens[body].flags |= PP_TOKEN_LEADING_SPACE;
	}

	/* Keeps the tokens, and the comments of the replacement list that no operator touches. */
	kept = 0;
	space = 0;
	for (index = 0; index < count; index++) {
		drop = 0;
		if (tokens[index].kind == PP_TOKEN_COMMENT) {
			if (index < body)
				drop = 1;
			if (kept > 0 && (is_punctuator(&tokens[kept - 1], "#") || is_punctuator(&tokens[kept - 1], "##")))
				drop = 1;
			next = index + 1;
			while (next < count && tokens[next].kind == PP_TOKEN_COMMENT)
				next++;
			if (next < count && is_punctuator(&tokens[next], "##"))
				drop = 1;
		}
		if (drop != 0) {
			space = 1;
			continue;
		}
		tokens[kept] = tokens[index];
		if (space != 0)
			tokens[kept].flags |= PP_TOKEN_LEADING_SPACE;
		space = 0;
		kept++;
	}
	line->count = kept;
}

/* Defines a macro from the tokens of a #define line (the name first); 0, or -1 after a diagnostic. */
static int
define_from_line(
	struct pp_state *pp,
	const struct zc_loc *loc,
	struct zc_vec *line,
	const struct zc_vec *ends,
	size_t line_end)
{
	const struct pp_token *tokens;
	const struct pp_token *token;
	const struct pp_token *after;
	struct pp_macro *macro;
	struct pp_macro *existing;
	const char **params;
	size_t count;
	size_t index;
	size_t body_start;
	size_t body_count;
	size_t other;
	unsigned param_count;
	int function_like;
	int expect_name;
	int first;
	int closed;
	int failed;
	int is_open;
	int is_close;
	int is_comma;
	int is_ellipsis;
	int is_hash;
	int is_paste;
	int is_va_args;
	int param;
	int status;
	int same;
	int different;
	int holds_va_args;

	tokens = line->items;
	count = line->count;

	/* The first token is the macro's name. */
	if (count == 0) {
		zc_error(pp->diag, loc, "macro name missing");
		return -1;
	}

	if (tokens[0].kind != PP_TOKEN_IDENTIFIER) {
		zc_error(pp->diag, loc, "macro names must be identifiers");
		return -1;
	}

	/* Refuses the names a directive may not define. */
	status = reserved_name(pp, tokens[0].spelling);
	if (status != 0) {
		zc_error(pp->diag, loc, "\"%s\" cannot be used as a macro name", tokens[0].spelling);
		return -1;
	}

	/* Starts the definition; its parts are filled in below. */
	macro = zc_arena_alloc(&pp->arena, sizeof(*macro), 8);
	macro->name = tokens[0].spelling;
	macro->name_id = pp_name_id(pp, macro->name);
	macro->loc = *loc;
	if (pp->source != NULL)
		macro->system = pp->source->system;

	/* A parenthesis right after the name, with no space, opens a parameter list (C90 6.8.3). */
	function_like = 0;
	if (count > 1) {
		is_open = is_punctuator(&tokens[1], "(");
		if (is_open != 0 && (tokens[1].flags & PP_TOKEN_LEADING_SPACE) == 0)
			function_like = 1;
	}

	macro->function_like = function_like;

	/* The later standards require white space between an object-like macro's name and its replacement list (C99 6.10.3 paragraph 3). */
	if (function_like == 0 &&
	    count > 1 &&
	    pp->options->standard != PP_STD_C89 &&
	    pp->options->traditional == 0) {
		if ((tokens[1].flags & PP_TOKEN_LEADING_SPACE) == 0) {
			if (pp->options->pedantic_errors != 0)
				zc_error(pp->diag, loc, "ISO C99 requires white space after the macro name \"%s\"", macro->name);
			else
				zc_warning(pp->diag, loc, "ISO C99 requires white space after the macro name \"%s\"", macro->name);
		}
	}

	/* Reads the parameter names up to the closing parenthesis. */
	index = 1;
	param_count = 0;
	params = NULL;
	if (function_like != 0) {
		params = zc_arena_alloc(&pp->arena, count * sizeof(*params), 8);
		index = 2;
		expect_name = 1;
		first = 1;
		closed = 0;
		failed = 0;
		while (index < count && closed == 0 && failed == 0) {
			token = &tokens[index];
			is_close = is_punctuator(token, ")");
			is_comma = is_punctuator(token, ",");
			is_ellipsis = is_punctuator(token, "...");

			if (first != 0 && is_close != 0) {
				/* An empty list: the macro takes no arguments. */
				closed = 1;
			} else if (expect_name != 0) {
				if (token->kind == PP_TOKEN_IDENTIFIER) {
					/* A name must not repeat. */
					for (other = 0; other < param_count; other++) {
						different = strcmp(params[other], token->spelling);
						if (different == 0)
							failed = 1;
					}

					/* __VA_ARGS__ is reserved for the "..." parameter of the later standards (C99 6.10.3 paragraph 5). */
					is_va_args = 0;
					if (pp->options->standard != PP_STD_C89 && token->spelling == pp->name_va_args)
						is_va_args = 1;

					/* __VA_OPT__ is reserved in the same way from C23 on (C23 6.10.5 paragraph 5). */
					if (pp->options->standard >= PP_STD_C23 && token->spelling == pp->name_va_opt)
						is_va_args = 1;

					if (is_va_args != 0) {
						zc_error(pp->diag, loc, "%s can only appear in the expansion of a variadic macro", token->spelling);
						failed = 1;
					} else if (failed != 0) {
						zc_error(pp->diag, loc, "duplicate macro parameter \"%s\"", token->spelling);
					} else {
						params[param_count] = token->spelling;
						param_count++;
						expect_name = 0;
					}
				} else if (is_ellipsis != 0) {
					/* The traditional mode has no variable argument list. */
					if (pp->options->traditional != 0) {
						zc_error(pp->diag, loc, "the traditional mode has no variadic macros");
						failed = 1;
					} else {
						/* Hands the parameters read so far to the macro, so that the "..." can be added to them. */
						macro->params = params;
						macro->param_count = param_count;
						status = parse_variadic_params(pp, macro, line, index, 0);
						if (status < 0) {
							failed = 1;
						} else {
							/* The parameter list is the "..." and the parenthesis after it; both are used up. */
							param_count = macro->param_count;
							index++;
						}

						/* C90 has no dots in a parameter list; the definition is taken, and -pedantic says so outside a system header. */
						if (failed == 0 &&
						    pp->options->standard == PP_STD_C89 &&
						    pp->options->pedantic != 0 &&
						    (pp->source == NULL || pp->source->system == 0)) {
							if (pp->options->pedantic_errors != 0)
								zc_error(pp->diag, loc, "variadic macros need C99 or later");
							else
								zc_warning(pp->diag, loc, "variadic macros need C99 or later");
						}
						closed = 1;
					}
				} else {
					zc_error(pp->diag, loc, "expected a parameter name in the macro \"%s\"", macro->name);
					failed = 1;
				}
			} else if (is_close != 0) {
				closed = 1;
			} else if (is_comma != 0) {
				expect_name = 1;
			} else if (is_ellipsis != 0) {
				/* Dots right after a name make it the variable parameter, "a..." (a GNU form that gcc and clang take in every standard). */
				if (pp->options->traditional != 0) {
					zc_error(pp->diag, loc, "the traditional mode has no variadic macros");
					failed = 1;
				} else {
					/* Hands the parameters read so far to the macro, the named one among them. */
					macro->params = params;
					macro->param_count = param_count;
					status = parse_variadic_params(pp, macro, line, index, 1);
					if (status < 0) {
						failed = 1;
					} else {
						/* The dots and the parenthesis after them are both used up. */
						param_count = macro->param_count;
						index++;
					}

					/* ISO C has no named form, which -pedantic says of a definition outside a system header. */
					if (failed == 0 &&
					    pp->options->pedantic != 0 &&
					    (pp->source == NULL || pp->source->system == 0)) {
						if (pp->options->pedantic_errors != 0)
							zc_error(pp->diag, loc, "ISO C does not have named variable arguments in the macro \"%s\"", macro->name);
						else
							zc_warning(pp->diag, loc, "ISO C does not have named variable arguments in the macro \"%s\"", macro->name);
					}
					closed = 1;
				}
			} else {
				zc_error(pp->diag, loc, "expected , or ) in the parameters of the macro \"%s\"", macro->name);
				failed = 1;
			}

			first = 0;
			index++;
		}

		/* A list that never closed is an error too. */
		if (failed == 0 && closed == 0) {
			zc_error(pp->diag, loc, "missing ) in the parameters of the macro \"%s\"", macro->name);
			failed = 1;
		}

		if (failed != 0)
			return -1;
	}

	macro->param_count = param_count;
	macro->params = params;

	/* The rest of the line is the replacement list. */
	body_start = index;
	body_count = count - body_start;

	/* ## may not begin or end the list (C90 6.8.3.3); the traditional mode has no such operator. */
	if (body_count > 0 && pp->options->traditional == 0) {
		is_paste = is_punctuator(&tokens[body_start], "##");
		if (is_paste != 0) {
			zc_error(pp->diag, loc, "## cannot begin the replacement list of \"%s\"", macro->name);
			return -1;
		}

		is_paste = is_punctuator(&tokens[count - 1], "##");
		if (is_paste != 0) {
			zc_error(pp->diag, loc, "## cannot end the replacement list of \"%s\"", macro->name);
			return -1;
		}
	}

	/* In a function-like macro, # must be followed by a parameter name (C90 6.8.3.2); the traditional mode has no such operator. */
	if (function_like != 0 && pp->options->traditional == 0) {
		for (other = body_start; other < count; other++) {
			is_hash = is_punctuator(&tokens[other], "#");
			if (is_hash == 0)
				continue;

			param = -1;
			if (other + 1 < count) {
				after = &tokens[other + 1];
				if (after->kind == PP_TOKEN_IDENTIFIER)
					param = find_param(macro, after->spelling);

				/* In C23 the operand may be __VA_OPT__ ( ... ) of a variadic macro, which check_va_opt reads (C23 6.10.5.2 paragraph 2). */
				if (param < 0 && after->kind == PP_TOKEN_IDENTIFIER && macro->variadic != 0) {
					if (pp->options->standard >= PP_STD_C23 && after->spelling == pp->name_va_opt)
						param = 0;
				}
			}

			if (param < 0) {
				zc_error(pp->diag, loc, "# is not followed by a parameter of the macro \"%s\"", macro->name);
				return -1;
			}

			/* The parameter belongs to this #; the next token is not looked at as an operator. */
			other++;
		}
	}

	/* A variadic macro names its variable arguments __VA_ARGS__ unless it gave them a name of its own. */
	holds_va_args = 0;
	if (macro->variadic != 0 && macro->params[macro->param_count - 1] == pp->name_va_args)
		holds_va_args = 1;

	/* __VA_ARGS__ may be used only in the replacement list of a variadic macro with "..." (C99 6.10.3 paragraph 5). */
	if (pp->options->standard != PP_STD_C89 && holds_va_args == 0) {
		for (other = body_start; other < count; other++) {
			if (tokens[other].kind != PP_TOKEN_IDENTIFIER)
				continue;
			if (tokens[other].spelling != pp->name_va_args)
				continue;

			zc_error(pp->diag, loc, "__VA_ARGS__ can only appear in the expansion of a variadic macro");
			return -1;
		}
	}

	/* Keeps the replacement list, with only the white-space flag of each token (C90 6.8.3 compares that). */
	if (body_count > 0) {
		macro->body = zc_arena_alloc(&pp->arena, body_count * sizeof(*macro->body), 8);
		for (other = 0; other < body_count; other++) {
			macro->body[other] = tokens[body_start + other];
			macro->body[other].flags &= PP_TOKEN_LEADING_SPACE;
			macro->body[other].hide_set = 0;
			macro->body[other].depth = 0;
		}

		/* The list's own leading space is not part of it. */
		macro->body[0].flags = 0;
	}

	macro->body_count = (unsigned)body_count;

	/* The traditional mode replaces a name by the text of the list, as written. */
	if (pp->options->traditional != 0)
		set_traditional_text(pp, macro, line, body_start, ends, line_end);

	/* From C23 on, __VA_OPT__ must be used as the standard says. */
	if (pp->options->standard >= PP_STD_C23) {
		status = check_va_opt(pp, macro, loc);
		if (status < 0)
			return -1;
	}

	/* A name already defined may be defined again only the same way (C90 6.8.3); system headers are not diagnosed. */
	existing = pp_macro_find(pp, macro->name);
	if (existing != NULL) {
		same = same_definition(existing, macro);
		if (same != 0)
			return 0;

		if (pp->source == NULL || pp->source->system == 0) {
			if (pp->options->pedantic_errors != 0)
				zc_error(pp->diag, loc, "\"%s\" redefined", macro->name);
			else
				zc_warning(pp->diag, loc, "\"%s\" redefined", macro->name);
			zc_note(pp->diag, &existing->loc, "the previous definition of \"%s\" is here", macro->name);
		}
	}

	/* Enters the macro in the table, replacing an older definition. */
	zc_hash_put(&pp->macros, macro->name, strlen(macro->name), macro);

	/* Succeeded: the macro is defined. */
	return 0;
}

/*
 * Expands tokens as if they were all the source and appends the result to expanded; 0, or -1 when the run is stopped.
 *
 * When operators is not 0 an operator such as __has_builtin is replaced
 * too, as in the text.  It is 0 for a directive line, where the operand of
 * defined is a name and pp_eval_if replaces the operators itself.
 */
static int
expand_tokens(
	struct pp_state *pp,
	const struct pp_token *tokens,
	size_t count,
	int operators,
	struct zc_vec *expanded)
{
	struct pp_context *saved;
	struct pp_context *context;
	struct pp_token token;
	struct pp_token *slot;
	const struct zc_loc *where;
	struct pp_macro *macro;
	size_t index;
	int found;
	int hidden;
	int replaced;
	int failed;

	/* An error that stopped the run leaves nothing to expand. */
	if (pp->stopped != 0)
		return -1;

	/* Expansions nested without bound stop the run (a 256-deep nest is far past any real source). */
	if (pp->expansion_depth >= PP_EXPANSION_DEPTH_MAX) {
		where = NULL;
		if (count > 0)
			where = &tokens[0].loc;
		zc_error(pp->diag, where, "macro arguments nested more than %u deep", (unsigned)PP_EXPANSION_DEPTH_MAX);
		pp->stopped = 1;
		return -1;
	}

	pp->expansion_depth++;

	/* Pushes the tokens followed by an end marker, so that reading stops with them. */
	saved = pp->contexts;
	context = zc_xmalloc(sizeof(*context));
	zc_vec_init(&context->tokens, sizeof(struct pp_token));
	context->position = 0;
	context->changes_after = 0;
	for (index = 0; index < count; index++) {
		slot = zc_vec_push(&context->tokens);
		*slot = tokens[index];
	}

	slot = zc_vec_push(&context->tokens);
	slot->kind = PP_TOKEN_END;
	slot->spelling = "";
	context->next = pp->contexts;
	pp->contexts = context;

	/* Reads tokens until the marker, replacing every macro invocation (the same walk as pp_next). */
	failed = 0;
	for (;;) {
		found = pp_read_raw(pp, &token);
		if (found == 0)
			break;
		if (token.kind == PP_TOKEN_END)
			break;

		/* Replaces the invocation of a macro, unless its name is barred, or an operator such as __has_builtin when asked. */
		if (token.kind == PP_TOKEN_IDENTIFIER && (token.flags & PP_TOKEN_NO_EXPAND) == 0) {
			macro = pp_macro_find(pp, token.spelling);
			if (macro == NULL && operators != 0) {
				replaced = pp_expand_has_operator(pp, &token);
				if (replaced != 0)
					continue;
			}

			if (macro != NULL) {
				hidden = pp_hide_set_contains(pp, token.hide_set, macro->name_id);
				if (hidden != 0) {
					/* A name its own expansion produced is never replaced again (C90 6.8.3.4). */
					token.flags |= PP_TOKEN_NO_EXPAND;
				} else {
					replaced = pp_expand(pp, &token, macro);
					if (pp->stopped != 0) {
						failed = 1;
						break;
					}

					if (replaced != 0)
						continue;
				}
			}
		}

		/* Keeps the token as the result. */
		slot = zc_vec_push(expanded);
		*slot = token;
	}

	/* Drops the marker's context and anything above it, and leaves the nest. */
	restore_contexts(pp, saved);
	pp->expansion_depth--;

	/* Reports an expansion the run could not finish. */
	if (failed != 0)
		return -1;

	/* Succeeded: expanded holds the tokens. */
	return 0;
}

/* Pops and frees the contexts above saved. */
static void
restore_contexts(
	struct pp_state *pp,
	struct pp_context *saved)
{
	struct pp_context *context;

	/* Frees each context that was pushed after saved. */
	while (pp->contexts != NULL && pp->contexts != saved) {
		context = pp->contexts;
		pp->contexts = context->next;
		zc_vec_free(&context->tokens);
		free(context);
	}
}

/* Appends a spelling to text, putting a backslash before every " and \ when escape is set. */
static void
append_escaped(
	struct zc_buf *text,
	const char *spelling,
	int escape)
{
	size_t position;
	char character;

	/* Copies the spelling a character at a time. */
	for (position = 0; spelling[position] != '\0'; position++) {
		character = spelling[position];
		if (escape != 0 && (character == '"' || character == '\\'))
			zc_buf_putc(text, '\\');
		zc_buf_putc(text, character);
	}
}

/*
 * Arguments: one struct zc_vec of tokens per argument; 1 ok, 0 not an invocation, -1 error.
 *
 * omitted is set to 1 when the call gave nothing for the variable parameter,
 * which makes ", ## a" lose its comma.
 */
static int
collect_arguments(
	struct pp_state *pp,
	const struct pp_macro *macro,
	const struct pp_token *name,
	struct zc_vec *arguments,
	struct pp_token *close_paren,
	int *omitted)
{
	struct zc_vec *current;
	struct pp_token token;
	struct pp_token *slot;
	size_t changes_after;
	size_t index;
	size_t given;
	unsigned depth;
	int found;
	int is_open;
	int is_close;
	int is_comma;
	int finished;
	int failed;
	int splits;
	int status;
	unsigned long breaks;

	/* Until the list is read, the variable arguments are not known to be left out. */
	*omitted = 0;

	/* Reads the token after the name. */
	breaks = pp->lookahead_breaks;
	found = pp_read_raw(pp, &token);

	/*
	 * Anything but an open parenthesis means the name is not an invocation.
	 * A directive line or the end of a file between them means it too, as
	 * gcc and clang have it: the directive ends the search, and an included
	 * file is preprocessed on its own (C99 5.1.1.2 paragraph 1, phase 4).
	 */
	is_open = 0;
	if (found != 0 && pp->lookahead_breaks == breaks)
		is_open = is_punctuator(&token, "(");
	if (is_open == 0) {
		/* Puts back what was read, after the changes of file that came before it. */
		if (found != 0) {
			changes_after = pp->file_changes.count;
			if (pp->raw_changes_after < changes_after)
				changes_after = pp->raw_changes_after;
			pp_unread_after(pp, &token, 1, changes_after);
		}
		return 0;
	}

	/* Reads the arguments: commas at the outermost level separate them, the matching parenthesis ends them. */
	pp->collecting_arguments = 1;
	current = zc_vec_push(arguments);
	zc_vec_init(current, sizeof(struct pp_token));
	depth = 1;
	finished = 0;
	failed = 0;
	while (finished == 0 && failed == 0) {
		found = pp_read_raw(pp, &token);
		if (found == 0 || token.kind == PP_TOKEN_END || token.kind == PP_TOKEN_PRAGMA_END) {
			/* The text, or the pragma line holding the invocation, ended inside the argument list; the marker is put back for the reader. */
			zc_error(pp->diag, &name->loc, "unterminated argument list invoking the macro \"%s\"", macro->name);
			if (found != 0)
				pp_unread(pp, &token, 1);
			failed = 1;
			continue;
		}

		if ((token.flags & PP_TOKEN_PRAGMA) != 0)
			continue;
		if (token.kind == PP_TOKEN_PRAGMA_BEGIN)
			zc_internal_error(__FILE__, __LINE__, "a pragma line inside macro arguments");

		/* A new-line inside the list is white space. */
		if ((token.flags & PP_TOKEN_LINE_START) != 0) {
			token.flags &= ~PP_TOKEN_LINE_START;
			token.flags |= PP_TOKEN_LEADING_SPACE;
		}

		is_open = is_punctuator(&token, "(");
		is_close = is_punctuator(&token, ")");
		is_comma = is_punctuator(&token, ",");

		/* Every argument but the "..." one ends at a comma; the "..." argument keeps its commas (C99 6.10.3 paragraph 12). */
		splits = 1;
		if (macro->variadic != 0 && arguments->count >= macro->param_count)
			splits = 0;

		if (is_close != 0 && depth == 1) {
			/* The parenthesis that matches the opening one ends the list. */
			*close_paren = token;
			finished = 1;
		} else if (is_comma != 0 &&
		           depth == 1 &&
		           splits != 0) {
			/* A comma outside inner parentheses starts the next argument, until the "..." argument begins. */
			current = zc_vec_push(arguments);
			zc_vec_init(current, sizeof(struct pp_token));
		} else {
			if (is_open != 0)
				depth++;
			if (is_close != 0)
				depth--;
			current = zc_vec_at(arguments, arguments->count - 1);
			slot = zc_vec_push(current);
			*slot = token;
		}
	}

	pp->collecting_arguments = 0;
	if (failed != 0)
		return -1;

	/* A macro with no parameters takes the empty list "()" as its one empty argument (C90 6.8.3). */
	if (macro->param_count == 0 && arguments->count == 1) {
		current = zc_vec_at(arguments, 0);
		if (only_comments(current) != 0) {
			zc_vec_free(current);
			zc_vec_truncate(arguments, 0);
		}
	}

	/*
	 * The variable arguments are left out when the call ends at the named
	 * ones.  A macro whose only parameter is variable cannot tell an empty
	 * list from none, so its empty list counts as left out, except in ISO C
	 * as named, which keeps the comma as gcc does (clang too from C99 on).
	 */
	if (macro->variadic != 0 && arguments->count + 1 == macro->param_count)
		*omitted = 1;
	if (macro->variadic != 0 &&
	    macro->param_count == 1 &&
	    arguments->count == 1 &&
	    pp->options->strict_iso == 0) {
		current = zc_vec_at(arguments, 0);
		if (only_comments(current) != 0)
			*omitted = 1;
	}

	/* A variadic macro called without an argument for its "..." gets an empty one (C99 6.10.3 paragraph 4). */
	given = arguments->count;
	if (macro->variadic != 0) {
		status = collect_variadic_argument(pp, macro, name, arguments);
		if (status < 0)
			return -1;
	}

	/* The number of arguments must be the number of parameters (C90 6.8.3). */
	if (arguments->count != macro->param_count) {
		zc_error(pp->diag, &name->loc, "the macro \"%s\" takes %lu arguments, but %lu were given", macro->name, (unsigned long)macro->param_count, (unsigned long)arguments->count);
		return -1;
	}

	/* An empty argument is allowed, but C90 does not define it; C99 does. */
	if (pp->options->pedantic != 0 &&
	    pp->options->standard == PP_STD_C89 &&
	    in_system_header(pp, macro) == 0) {
		for (index = 0; index < arguments->count; index++) {
			current = zc_vec_at(arguments, index);
			if (only_comments(current) == 0)
				continue;

			/* The empty argument added above for a call that left it out is not one anybody wrote, and the variable parameter of a variadic macro is already diagnosed as a C99 extension. */
			if (index >= given)
				continue;

			if (macro->variadic != 0 && index + 1 == macro->param_count)
				continue;

			if (pp->options->pedantic_errors != 0)
				zc_error(pp->diag, &name->loc, "empty argument %lu of the macro \"%s\"", (unsigned long)(index + 1), macro->name);
			else
				zc_warning(pp->diag, &name->loc, "empty argument %lu of the macro \"%s\"", (unsigned long)(index + 1), macro->name);
		}
	}

	/* Succeeded: the arguments are collected. */
	return 1;
}

/* Fully expands one argument in isolation (C90 6.8.3.1) */
static int
expand_argument(
	struct pp_state *pp,
	const struct zc_vec *argument,
	struct zc_vec *expanded)
{
	int status;

	/* Expands the argument's tokens as if they were all the source. */
	status = expand_tokens(pp, argument->items, argument->count, 1, expanded);

	/* Reports an expansion that had to stop. */
	if (status < 0)
		return -1;

	/* Succeeded: expanded holds the argument's tokens. */
	return 0;
}

/*
 * Tells whether tokens are none or comments only.
 *
 * With -C a comment in the arguments is a token of its own, but an argument
 * of comments alone is still empty, as it is without -C: for the "()" of a
 * macro with no parameters, the -pedantic diagnostic, and __VA_OPT__.
 */
static int
only_comments(
	const struct zc_vec *tokens)
{
	const struct pp_token *items;
	size_t index;

	/* Looks for a token that is not a comment. */
	items = tokens->items;
	for (index = 0; index < tokens->count; index++) {
		if (items[index].kind != PP_TOKEN_COMMENT)
			return 0;
	}

	/* None: the tokens are empty. */
	return 1;
}

/* Tells whether a call concerns a system header, as the macro's definition or as the text being read: 1 or 0. */
static int
in_system_header(
	const struct pp_state *pp,
	const struct pp_macro *macro)
{
	/* The macro was defined in one. */
	if (macro->system != 0)
		return 1;

	/* The call is read from one. */
	if (pp->source != NULL && pp->source->system != 0)
		return 1;

	/* Neither: the call is the program's own. */
	return 0;
}

/* Makes the # operator's string literal from an argument (C90 6.8.3.2) */
static int
stringize(
	struct pp_state *pp,
	const struct zc_vec *argument,
	const struct zc_loc *loc,
	struct pp_token *result)
{
	struct zc_buf text;
	struct pp_token check[2];
	const struct pp_token *token;
	const char *spelling;
	size_t index;
	unsigned count;
	int escape;
	int status;
	int valid;

	/* Writes the opening quote, then each token, with one space where white space was. */
	zc_buf_init(&text);
	zc_buf_putc(&text, '"');
	for (index = 0; index < argument->count; index++) {
		token = zc_vec_at(argument, index);
		if (index > 0 && (token->flags & PP_TOKEN_LEADING_SPACE) != 0)
			zc_buf_putc(&text, ' ');

		/* Only a string literal or a character constant has its " and \ escaped, one left open to the end of its line too. */
		escape = 0;
		if (token->kind == PP_TOKEN_STRING_LITERAL)
			escape = 1;
		else if (token->kind == PP_TOKEN_CHAR_CONSTANT)
			escape = 1;
		else if (pp_lex_open_literal(pp, token))
			escape = 1;
		append_escaped(&text, token->spelling, escape);
	}

	zc_buf_putc(&text, '"');

	/* The result must be one valid string literal; an argument ending in a backslash is not (C90 6.8.3.2). */
	spelling = (const char *)text.data;
	status = pp_lex_spelling(pp, spelling, text.length, 1, check, 2, &count);
	valid = 0;
	if (status == 0 && count == 1) {
		if (check[0].kind == PP_TOKEN_STRING_LITERAL)
			valid = 1;
	}

	if (valid == 0) {
		zc_error(pp->diag, loc, "the # operator did not make a valid string literal");
		zc_buf_free(&text);
		return -1;
	}

	/* Makes the token. */
	memset(result, 0, sizeof(*result));
	result->kind = PP_TOKEN_STRING_LITERAL;
	result->spelling = pp_intern(pp, spelling, text.length);
	result->length = text.length;
	result->loc = *loc;
	zc_buf_free(&text);

	/* Succeeded: result is the string literal. */
	return 0;
}

/*
 * Applies every ## left to right.
 *
 * The empty placeholders that stand for empty operands are dropped at the end,
 * unless keep_placemarkers is set: the result of a __VA_OPT__ keeps them,
 * since they may still be an operand of an outer ## (C23 6.10.5.1 paragraph
 * 7 and 6.10.5.3 paragraph 2).
 */
static int
paste_all(
	struct pp_state *pp,
	struct zc_vec *tokens,
	int keep_placemarkers)
{
	struct zc_vec pasted;
	struct pp_token *token;
	struct pp_token *left;
	struct pp_token *right;
	struct pp_token *slot;
	struct pp_token joined;
	size_t index;
	int is_operator;
	int status;
	int failed;

	/* Walks the tokens, joining each ## operator's neighbours into the token before it. */
	zc_vec_init(&pasted, sizeof(struct pp_token));
	failed = 0;
	index = 0;
	while (index < tokens->count) {
		token = zc_vec_at(tokens, index);

		is_operator = 0;
		if ((token->flags & PP_TOKEN_PASTE_OP) != 0) {
			if (pasted.count > 0 && index + 1 < tokens->count)
				is_operator = 1;
		}

		if (is_operator != 0) {
			/* A ## operator: the token before it and the token after it become one. */
			left = zc_vec_at(&pasted, pasted.count - 1);
			right = zc_vec_at(tokens, index + 1);
			status = paste_pair(pp, left, right, &joined);
			if (status < 0)
				failed = 1;
			*left = joined;
			index += 2;
		} else {
			slot = zc_vec_push(&pasted);
			*slot = *token;
			index++;
		}
	}

	/* Replaces the tokens by the joined ones, dropping the empty placeholders and the operator marks. */
	zc_vec_truncate(tokens, 0);
	for (index = 0; index < pasted.count; index++) {
		token = zc_vec_at(&pasted, index);
		if ((token->flags & PP_TOKEN_PLACEMARKER) != 0 && keep_placemarkers == 0)
			continue;

		slot = zc_vec_push(tokens);
		*slot = *token;
		slot->flags &= ~PP_TOKEN_PASTE_OP;
	}

	zc_vec_free(&pasted);

	/* Reports whether every join made a valid token. */
	if (failed != 0)
		return -1;

	/* Succeeded: every ## is applied. */
	return 0;
}

/* Joins two tokens with ## and lexes the result as one token (C90 6.8.3.3) */
static int
paste_pair(
	struct pp_state *pp,
	const struct pp_token *left,
	const struct pp_token *right,
	struct pp_token *result)
{
	struct zc_buf text;
	struct pp_token lexed[2];
	unsigned count;
	int status;

	/* An empty argument joins to the other side as it is (C99 6.10.3.3; the C90 text has no such case). */
	if ((left->flags & PP_TOKEN_PLACEMARKER) != 0) {
		*result = *right;
		if ((right->flags & PP_TOKEN_PLACEMARKER) == 0) {
			result->flags &= ~PP_TOKEN_LEADING_SPACE;
			result->flags |= left->flags & PP_TOKEN_LEADING_SPACE;
		}

		return 0;
	}

	if ((right->flags & PP_TOKEN_PLACEMARKER) != 0) {
		*result = *left;
		return 0;
	}

	/* Writes the two spellings side by side and reads them back as tokens. */
	zc_buf_init(&text);
	zc_buf_append(&text, left->spelling, left->length);
	zc_buf_append(&text, right->spelling, right->length);
	status = pp_lex_spelling(pp, (const char *)text.data, text.length, 1, lexed, 2, &count);
	zc_buf_free(&text);

	/* A join that is not exactly one token is undefined in C90; it is an error here, and the left token stays. */
	if (status != 0 || count != 1) {
		zc_error(pp->diag, &left->loc, "pasting \"%s\" and \"%s\" does not give a valid preprocessing token", left->spelling, right->spelling);
		*result = *left;
		result->flags &= ~PP_TOKEN_PASTE_OP;
		return -1;
	}

	/* The new token takes the left token's place and white space, and bars what either part barred. */
	*result = lexed[0];
	result->loc = left->loc;
	result->depth = left->depth;
	result->flags = left->flags & (PP_TOKEN_LEADING_SPACE | PP_TOKEN_LINE_START);
	result->flags |= (left->flags | right->flags) & PP_TOKEN_SYSTEM_HEADER;
	result->hide_set = pp_hide_set_union(pp, left->hide_set, right->hide_set);

	/* Succeeded: result is the joined token. */
	return 0;
}

/*
 * Drops the kept comments at the ends of an operand of ## that starts at first in tokens.
 *
 * A comment kept by -C is white space, so the token next to the operator
 * is the one that joins (C90 6.8.3.3): before set means a ## comes before
 * the operand, after set that one comes after it.  An operand left with no
 * token becomes the empty placeholder.
 */
static void
trim_paste_operand(
	struct pp_state *pp,
	struct zc_vec *tokens,
	size_t first,
	int before,
	int after)
{
	struct pp_token *items;
	struct pp_token *slot;
	size_t begin;
	size_t end;
	size_t index;

	/* Finds the operand's tokens without the comments at the ends next to the operators. */
	items = tokens->items;
	begin = first;
	end = tokens->count;
	while (before != 0 && begin < end && items[begin].kind == PP_TOKEN_COMMENT)
		begin++;
	while (after != 0 && end > begin && items[end - 1].kind == PP_TOKEN_COMMENT)
		end--;

	/* Moves them to where the operand starts. */
	for (index = begin; index < end; index++)
		items[first + (index - begin)] = items[index];
	zc_vec_truncate(tokens, first + (end - begin));

	/* An operand with no token is the empty placeholder (C99 6.10.3.3). */
	if (begin == end) {
		slot = zc_vec_push(tokens);
		slot->kind = PP_TOKEN_OTHER;
		slot->spelling = pp_intern(pp, "", 0);
		slot->flags = PP_TOKEN_PLACEMARKER;
	}
}

/* Builds a macro's replacement with its arguments and the new hide set. */
static int
substitute(
	struct pp_state *pp,
	const struct pp_macro *macro,
	const struct pp_token *name,
	struct zc_vec *arguments,
	int omitted,
	uint32_t hide_set,
	struct zc_vec *result)
{
	struct zc_vec *expanded_cache;
	int *ready;
	struct pp_token *slot;
	size_t item;
	int status;
	int failed;

	/* Keeps each argument's full expansion, which is made the first time it is needed (C90 6.8.3.1). */
	expanded_cache = NULL;
	ready = NULL;
	if (macro->param_count > 0) {
		expanded_cache = zc_xcalloc(macro->param_count, sizeof(*expanded_cache));
		ready = zc_xcalloc(macro->param_count, sizeof(*ready));
	}

	/* Walks the whole replacement list, putting each argument where its parameter stands. */
	failed = 0;
	status = substitute_list(pp, macro, name, arguments, omitted, expanded_cache, ready, 0, macro->body_count, result);
	if (status < 0)
		failed = 1;

	/* Joins the operands of the ## operators, which may make a macro name that the rescan replaces (C90 6.8.3.3). */
	if (failed == 0)
		paste_all(pp, result, 0);

	/* Puts every token at the invocation's place, barred from the macros that are being replaced. */
	if (failed == 0) {
		for (item = 0; item < result->count; item++) {
			slot = zc_vec_at(result, item);
			slot->loc = name->loc;
			slot->depth = name->depth;
			slot->flags &= ~PP_TOKEN_LINE_START;
			slot->hide_set = pp_hide_set_union(pp, hide_set, slot->hide_set);
		}

		/* The result begins where the invocation began, on its line and with its white space. */
		if (result->count > 0) {
			slot = zc_vec_at(result, 0);
			slot->flags &= ~PP_TOKEN_LEADING_SPACE;
			slot->flags |= name->flags & (PP_TOKEN_LEADING_SPACE | PP_TOKEN_LINE_START);
		}
	}

	/* Frees the expanded arguments. */
	for (item = 0; item < macro->param_count; item++) {
		if (ready[item] != 0)
			zc_vec_free(&expanded_cache[item]);
	}

	free(expanded_cache);
	free(ready);

	/* Reports an expansion that had to stop. */
	if (failed != 0)
		return -1;

	/* Succeeded: result holds the replacement. */
	return 0;
}

/*
 * Appends the replacement of the tokens begin up to end of a macro's list to result, with the arguments put in; 0, or -1 when an expansion stopped.
 *
 * Each parameter becomes its argument, a # and its parameter the argument's
 * string, and a __VA_OPT__ ( ... ) of a C23 variadic macro the tokens
 * substitute_va_opt makes.  The ## operators stay in the result, marked, for
 * paste_all.  expanded_cache and ready hold the arguments' expansions made
 * so far, one slot for each parameter.  omitted says that the call gave no
 * variable argument at all, which drops the comma of ", ## a".
 */
static int
substitute_list(
	struct pp_state *pp,
	const struct pp_macro *macro,
	const struct pp_token *name,
	struct zc_vec *arguments,
	int omitted,
	struct zc_vec *expanded_cache,
	int *ready,
	size_t begin,
	size_t end,
	struct zc_vec *result)
{
	struct zc_vec operand;
	const struct pp_token *body_token;
	const struct pp_token *next_token;
	const struct pp_token *source_token;
	const struct zc_vec *source_tokens;
	struct pp_token *slot;
	struct pp_token made;
	size_t index;
	size_t item;
	size_t first;
	size_t close;
	int param;
	int next_param;
	int is_hash;
	int is_paste;
	int is_operand;
	int paste_before;
	int paste_after;
	int status;
	int failed;
	int drops_comma;

	/* Walks the replacement list, putting each argument where its parameter stands. */
	failed = 0;
	index = begin;
	while (index < end && failed == 0) {
		body_token = &macro->body[index];

		/* A # in a function-like macro makes the string of the parameter after it (C90 6.8.3.2). */
		is_hash = 0;
		next_param = -1;
		if (macro->function_like != 0 && pp->options->traditional == 0)
			is_hash = is_punctuator(body_token, "#");
		if (is_hash != 0 && index + 1 < end) {
			next_token = &macro->body[index + 1];
			if (next_token->kind == PP_TOKEN_IDENTIFIER)
				next_param = find_param(macro, next_token->spelling);
		}

		if (next_param >= 0) {
			source_tokens = zc_vec_at(arguments, (size_t)next_param);
			status = stringize(pp, source_tokens, &name->loc, &made);
			if (status == 0) {
				slot = zc_vec_push(result);
				*slot = made;
				slot->flags = body_token->flags & PP_TOKEN_LEADING_SPACE;
				if (macro->system != 0)
					slot->flags |= PP_TOKEN_SYSTEM_HEADER;
			}

			index += 2;
			continue;
		}

		/* # __VA_OPT__ ( ... ) makes the string of the tokens the __VA_OPT__ gives, without its placeholders (C23 6.10.5.2 paragraphs 2 and 3). */
		is_operand = 0;
		if (is_hash != 0 && index + 1 < end)
			is_operand = is_va_opt_token(pp, macro, &macro->body[index + 1]);
		if (is_operand != 0) {
			close = find_va_opt_close(macro, index + 2);
			zc_vec_init(&operand, sizeof(struct pp_token));
			status = substitute_va_opt(pp, macro, name, arguments, expanded_cache, ready, &macro->body[index + 3], (unsigned)(close - (index + 3)), &operand);
			if (status < 0) {
				failed = 1;
			} else {
				remove_placemarkers(&operand);
				status = stringize(pp, &operand, &name->loc, &made);
				if (status == 0) {
					slot = zc_vec_push(result);
					*slot = made;
					slot->flags = body_token->flags & PP_TOKEN_LEADING_SPACE;
					if (macro->system != 0)
						slot->flags |= PP_TOKEN_SYSTEM_HEADER;
				}
			}

			zc_vec_free(&operand);
			index = close + 1;
			continue;
		}

		/* A __VA_OPT__ ( ... ) is treated as a parameter whose argument is made from its tokens (C23 6.10.5.1 paragraph 4). */
		is_operand = is_va_opt_token(pp, macro, body_token);
		if (is_operand != 0) {
			close = find_va_opt_close(macro, index + 1);
			first = result->count;
			status = substitute_va_opt(pp, macro, name, arguments, expanded_cache, ready, &macro->body[index + 2], (unsigned)(close - (index + 2)), result);
			if (status < 0)
				failed = 1;

			/* Its result as an operand of ## loses the comments at its ends. */
			paste_before = 0;
			paste_after = 0;
			if (index > 0)
				paste_before = is_punctuator(&macro->body[index - 1], "##");
			if (close + 1 < macro->body_count)
				paste_after = is_punctuator(&macro->body[close + 1], "##");
			if (failed == 0 && (paste_before != 0 || paste_after != 0))
				trim_paste_operand(pp, result, first, paste_before, paste_after);

			/* The first token stands where the __VA_OPT__ stood, with its white space. */
			if (failed == 0 && result->count > first) {
				slot = zc_vec_at(result, first);
				slot->flags &= ~PP_TOKEN_LEADING_SPACE;
				slot->flags |= body_token->flags & PP_TOKEN_LEADING_SPACE;
			}

			index = close + 1;
			continue;
		}

		/* A parameter name is replaced by its argument. */
		param = -1;
		if (macro->function_like != 0 && body_token->kind == PP_TOKEN_IDENTIFIER)
			param = find_param(macro, body_token->spelling);
		if (param >= 0) {
			/* An operand of ## is not expanded first (C90 6.8.3.3), an empty one becomes a placeholder. */
			paste_before = 0;
			paste_after = 0;
			if (index > 0 && pp->options->traditional == 0)
				paste_before = is_punctuator(&macro->body[index - 1], "##");
			if (index + 1 < macro->body_count && pp->options->traditional == 0)
				paste_after = is_punctuator(&macro->body[index + 1], "##");

			source_tokens = zc_vec_at(arguments, (size_t)param);

			/* ", ## a" for the variable parameter is the comma that goes away with the arguments, not a join (a GNU form that gcc and clang take in every standard). */
			drops_comma = 0;
			if (macro->variadic != 0 &&
			    (size_t)param + 1 == macro->param_count &&
			    paste_before != 0 &&
			    paste_after == 0 &&
			    index >= begin + 2)
				drops_comma = is_punctuator(&macro->body[index - 2], ",");
			if (drops_comma != 0) {
				/* Takes off the ## that was copied; the comma is the last token now. */
				zc_vec_truncate(result, result->count - 1);

				/* A call without variable arguments leaves the empty placeholder where the comma was, which a ## before the comma may join. */
				if (omitted != 0) {
					slot = zc_vec_at(result, result->count - 1);
					slot->kind = PP_TOKEN_OTHER;
					slot->spelling = pp_intern(pp, "", 0);
					slot->length = 0;
					slot->flags = PP_TOKEN_PLACEMARKER;
					index++;
					continue;
				}

				/* Otherwise the comma stays, and the argument follows it as written, to be expanded by the rescan. */
				for (item = 0; item < source_tokens->count; item++) {
					source_token = zc_vec_at(source_tokens, item);
					slot = zc_vec_push(result);
					*slot = *source_token;
				}

				index++;
				continue;
			}

			first = result->count;
			if (paste_before != 0 || paste_after != 0) {
				/* Copies the argument's tokens as they were written, without the comments next to the operators. */
				for (item = 0; item < source_tokens->count; item++) {
					source_token = zc_vec_at(source_tokens, item);
					slot = zc_vec_push(result);
					*slot = *source_token;
				}

				trim_paste_operand(pp, result, first, paste_before, paste_after);
			} else {
				/* Any other use gets the argument completely replaced. */
				if (ready[param] == 0) {
					zc_vec_init(&expanded_cache[param], sizeof(struct pp_token));
					ready[param] = 1;
					status = expand_argument(pp, source_tokens, &expanded_cache[param]);
					if (status < 0)
						failed = 1;
				}

				/* Copies the replaced argument's tokens. */
				for (item = 0; item < expanded_cache[param].count && failed == 0; item++) {
					source_token = zc_vec_at(&expanded_cache[param], item);
					slot = zc_vec_push(result);
					*slot = *source_token;
				}
			}

			/* The argument's first token stands where the parameter stood, with its white space. */
			if (result->count > first) {
				slot = zc_vec_at(result, first);
				slot->flags &= ~PP_TOKEN_LEADING_SPACE;
				slot->flags |= body_token->flags & PP_TOKEN_LEADING_SPACE;
			}

			index++;
			continue;
		}

		/* Any other token is copied; a ## of the list itself is marked as an operator. */
		slot = zc_vec_push(result);
		*slot = *body_token;
		slot->flags &= PP_TOKEN_LEADING_SPACE;
		is_paste = is_punctuator(body_token, "##");
		if (is_paste != 0 && pp->options->traditional == 0)
			slot->flags |= PP_TOKEN_PASTE_OP;
		if (macro->system != 0)
			slot->flags |= PP_TOKEN_SYSTEM_HEADER;
		index++;
	}

	/* Reports an expansion that had to stop. */
	if (failed != 0)
		return -1;

	/* Succeeded: the tokens are appended. */
	return 0;
}

/* __FILE__ __LINE__ __DATE__ __TIME__. */
static int
expand_builtin(
	struct pp_state *pp,
	const struct pp_macro *macro,
	const struct pp_token *name)
{
	struct zc_vec result;
	struct zc_buf text;
	struct pp_token *token;

	/* Makes the text and the kind of the replacement token. */
	zc_buf_init(&text);
	zc_vec_init(&result, sizeof(struct pp_token));
	token = zc_vec_push(&result);

	/* Each built-in macro is a different computed token: __LINE__ a number, the others a string literal. */
	pp_builtin_text(pp, macro->builtin, &name->loc, &text);
	token->kind = PP_TOKEN_STRING_LITERAL;
	if (macro->builtin == PP_BUILTIN_LINE)
		token->kind = PP_TOKEN_PP_NUMBER;

	/* Fills in the token at the invocation's place. */
	token->spelling = pp_intern(pp, (const char *)text.data, text.length);
	token->length = text.length;
	token->loc = name->loc;
	token->flags = name->flags & (PP_TOKEN_LEADING_SPACE | PP_TOKEN_LINE_START);
	token->hide_set = name->hide_set;
	token->depth = name->depth;
	zc_buf_free(&text);

	/* Pushes it to be read in place of the name. */
	push_context(pp, &result);

	/* Succeeded: the name was replaced. */
	return 1;
}

/* Tells whether two definitions of a name are the same (C90 6.8.3) */
static int
same_definition(
	const struct pp_macro *left,
	const struct pp_macro *right)
{
	const struct pp_token *left_token;
	const struct pp_token *right_token;
	unsigned index;
	int different;

	/* The form, the parameters and the length of the replacement list must agree. */
	if (left->function_like != right->function_like)
		return 0;
	if (left->param_count != right->param_count)
		return 0;
	if (left->variadic != right->variadic)
		return 0;
	if (left->body_count != right->body_count)
		return 0;

	/* The parameters must have the same names in the same order. */
	for (index = 0; index < left->param_count; index++) {
		different = strcmp(left->params[index], right->params[index]);
		if (different != 0)
			return 0;
	}

	/* The tokens must have the same spellings and the same white space between them. */
	for (index = 0; index < left->body_count; index++) {
		left_token = &left->body[index];
		right_token = &right->body[index];
		if (left_token->kind != right_token->kind)
			return 0;
		different = strcmp(left_token->spelling, right_token->spelling);
		if (different != 0)
			return 0;
		if (index > 0 && (left_token->flags & PP_TOKEN_LEADING_SPACE) != (right_token->flags & PP_TOKEN_LEADING_SPACE))
			return 0;
	}

	/* Succeeded: the definitions are the same. */
	return 1;
}

/* Index, or -1. */
static int
find_param(
	const struct pp_macro *macro,
	const char *name)
{
	unsigned index;
	int different;

	/* Looks for the name among the parameters. */
	for (index = 0; index < macro->param_count; index++) {
		different = strcmp(macro->params[index], name);
		if (different == 0)
			return (int)index;
	}

	/* The name is not a parameter. */
	return -1;
}

/* Returns the hide set at index. */
static const struct pp_hide_set *
hide_set_at(
	const struct pp_state *pp,
	uint32_t index)
{
	const struct pp_hide_set *members;

	/* An index past the table is a broken invariant, not an input. */
	if (index >= pp->hide_sets.count)
		zc_internal_error(__FILE__, __LINE__, "hide set index is out of range");

	/* Succeeded: the set at the index. */
	members = zc_vec_at(&pp->hide_sets, index);
	return members;
}

/* Interns a sorted id list. */
static uint32_t
hide_set_make(
	struct pp_state *pp,
	const uint32_t *ids,
	unsigned count)
{
	struct pp_hide_set *members;
	uint32_t *copy;
	uint32_t *slot;
	uint32_t index;
	size_t bytes;

	/* The empty list is the empty set, which is index 0. */
	if (count == 0)
		return 0;

	/* A list made before has its set already. */
	bytes = (size_t)count * sizeof(uint32_t);
	slot = zc_hash_get(&pp->hide_set_index, (const char *)ids, bytes);
	if (slot != NULL) {
		index = *slot - 1;
		return index;
	}

	/* Keeps a copy of the list, which the table's key points at, and adds the set. */
	copy = zc_arena_alloc(&pp->arena, bytes, 4);
	memcpy(copy, ids, bytes);
	members = zc_vec_push(&pp->hide_sets);
	members->count = count;
	members->ids = copy;
	index = (uint32_t)(pp->hide_sets.count - 1);

	/* Remembers the set by its list; the stored number is one more than the index so that it is never 0. */
	slot = zc_arena_alloc(&pp->arena, sizeof(*slot), 4);
	*slot = index + 1;
	zc_hash_put(&pp->hide_set_index, (const char *)copy, bytes, slot);

	/* Succeeded: the new set. */
	return index;
}

/* Takes ownership of tokens. */
static void
push_context(
	struct pp_state *pp,
	struct zc_vec *tokens)
{
	struct pp_context *context;

	/* Nothing to read again means nothing to push. */
	if (tokens->count == 0) {
		zc_vec_free(tokens);
		return;
	}

	/* Moves the tokens into a context on top of the others, so that they are read first. */
	context = zc_xmalloc(sizeof(*context));
	context->tokens = *tokens;
	context->position = 0;
	context->changes_after = 0;
	context->next = pp->contexts;
	pp->contexts = context;

	/* The caller's list no longer owns the tokens. */
	zc_vec_init(tokens, sizeof(struct pp_token));
}

/*
 * Reads the "..." of a macro's parameter list and ends it.
 *
 * position is the index in line of the "...".  The token after it must be the
 * closing parenthesis.  The macro is marked variadic.  When named is 0 the
 * "..." stands alone, and the interned name __VA_ARGS__ is added as the last
 * parameter; when named is 1 it follows the last parameter, which is then the
 * variable one.  macro->params must have room for one more name and
 * macro->param_count must count the parameters read before.
 * Returns 0, or -1 after a diagnostic.
 *
 * Procedure referenced: C99 6.10.3 paragraph 4 and paragraph 5.
 */
static int
parse_variadic_params(
	struct pp_state *pp,
	struct pp_macro *macro,
	struct zc_vec *line,
	size_t position,
	int named)
{
	const struct pp_token *tokens;
	int is_close;
	int taken;

	tokens = line->items;

	/* The list may not end at the "..." without its parenthesis. */
	if (position + 1 >= line->count) {
		zc_error(pp->diag, &macro->loc, "missing ) in the parameters of the macro \"%s\"", macro->name);
		return -1;
	}

	/* The "..." must be the last parameter. */
	is_close = is_punctuator(&tokens[position + 1], ")");
	if (is_close == 0) {
		zc_error(pp->diag, &macro->loc, "... must be the last parameter of the macro \"%s\"", macro->name);
		return -1;
	}

	/* A "..." that stands alone is the parameter __VA_ARGS__, which no other parameter may be named (C90 takes such a name before the dots). */
	if (named == 0) {
		taken = find_param(macro, pp->name_va_args);
		if (taken >= 0) {
			zc_error(pp->diag, &macro->loc, "duplicate macro parameter \"%s\"", pp->name_va_args);
			return -1;
		}

		macro->params[macro->param_count] = pp->name_va_args;
		macro->param_count++;
	}

	/* The last parameter takes the variable arguments. */
	macro->variadic = 1;

	/* Succeeded: the parameter list is complete. */
	return 0;
}

/*
 * Gives a variadic macro an empty argument for its "..." when the call had none.
 *
 * The arguments for the "..." were joined, commas included, by
 * collect_arguments.  A call that ends right after the named arguments gets
 * an empty one here.  It violates a constraint before C23, which -pedantic
 * says as a warning and -pedantic-errors as an error, not for a macro or a
 * use in a system header.  Returns 0.
 *
 * Procedure referenced: C99 6.10.3 paragraph 4.
 */
static int
collect_variadic_argument(
	struct pp_state *pp,
	const struct pp_macro *macro,
	const struct pp_token *name,
	struct zc_vec *arguments)
{
	struct zc_vec *empty;
	int diagnose;
	int quiet;

	/* A call with an argument for every parameter, "..." included, needs nothing. */
	if (arguments->count >= macro->param_count)
		return 0;

	/* Only the "..." argument may be missing; any other shortfall is a count error for the caller. */
	if (arguments->count + 1 != macro->param_count)
		return 0;

	/* C23 allows the call, whose variable arguments are then empty (C23 6.10.5 paragraph 4); before it only -pedantic speaks of it. */
	diagnose = 0;
	if (pp->options->standard < PP_STD_C23 && pp->options->pedantic != 0)
		diagnose = 1;

	/* A macro of a system header, or a call read from one, says nothing. */
	if (diagnose != 0) {
		quiet = in_system_header(pp, macro);
		if (quiet != 0)
			diagnose = 0;
	}

	/* Diagnoses the missing argument. */
	if (diagnose != 0) {
		if (pp->options->pedantic_errors != 0)
			zc_error(pp->diag, &name->loc, "the macro \"%s\" requires at least one argument for \"...\"", macro->name);
		else
			zc_warning(pp->diag, &name->loc, "the macro \"%s\" requires at least one argument for \"...\"", macro->name);
	}

	/* Adds the empty argument. */
	empty = zc_vec_push(arguments);
	zc_vec_init(empty, sizeof(struct pp_token));

	/* Succeeded: the call has an argument for every parameter. */
	return 0;
}

/*
 * Tells whether a replacement-list token is the __VA_OPT__ of a macro that has one: C23 and a variadic macro.
 *
 * Before C23 the name is an ordinary identifier.
 */
static int
is_va_opt_token(
	const struct pp_state *pp,
	const struct pp_macro *macro,
	const struct pp_token *token)
{
	/* Only C23 reads __VA_OPT__ as a construct. */
	if (pp->options->standard < PP_STD_C23)
		return 0;

	/* Only a variadic macro has the variable arguments it tests. */
	if (macro->variadic == 0)
		return 0;

	/* The identifier itself. */
	if (token->kind != PP_TOKEN_IDENTIFIER)
		return 0;
	if (token->spelling != pp->name_va_opt)
		return 0;

	/* Succeeded: the token is a __VA_OPT__. */
	return 1;
}

/*
 * Finds the parenthesis that closes the one at open in a macro's replacement list.
 *
 * Returns its index, or the number of tokens in the list when none closes it.
 */
static size_t
find_va_opt_close(
	const struct pp_macro *macro,
	size_t open)
{
	size_t index;
	unsigned depth;
	int is_open;
	int is_close;

	/* Walks to the matching parenthesis, counting the ones in between. */
	depth = 0;
	for (index = open; index < macro->body_count; index++) {
		is_open = is_punctuator(&macro->body[index], "(");
		is_close = is_punctuator(&macro->body[index], ")");
		if (is_open != 0) {
			depth++;
		} else if (is_close != 0) {
			depth--;
			if (depth == 0)
				return index;
		}
	}

	/* No parenthesis closes it. */
	return macro->body_count;
}

/* Drops the empty placeholders from a token list. */
static void
remove_placemarkers(
	struct zc_vec *tokens)
{
	struct pp_token *token;
	struct pp_token *slot;
	size_t index;
	size_t kept;

	/* Moves every token that is no placeholder to the front. */
	kept = 0;
	for (index = 0; index < tokens->count; index++) {
		token = zc_vec_at(tokens, index);
		if ((token->flags & PP_TOKEN_PLACEMARKER) != 0)
			continue;

		slot = zc_vec_at(tokens, kept);
		*slot = *token;
		kept++;
	}

	zc_vec_truncate(tokens, kept);
}

/*
 * Checks the uses of __VA_OPT__ in a new definition's replacement list; 0, or -1 after a diagnostic.
 *
 * Procedure referenced: [C23] 6.10.5 paragraph 5 (only in a variadic
 * function-like macro), 6.10.5.1 paragraph 3 (the parenthesis, no nesting,
 * a valid replacement list), 6.10.5.3 paragraph 1 (## at neither end).
 */
static int
check_va_opt(
	struct pp_state *pp,
	const struct pp_macro *macro,
	const struct zc_loc *loc)
{
	const struct pp_token *token;
	size_t index;
	size_t close;
	size_t inner;
	int is_open;
	int is_paste;

	/* Looks at every __VA_OPT__ of the list and skips past its parentheses. */
	index = 0;
	while (index < macro->body_count) {
		token = &macro->body[index];
		if (token->kind != PP_TOKEN_IDENTIFIER || token->spelling != pp->name_va_opt) {
			index++;
			continue;
		}

		/* Only a variadic macro may use it. */
		if (macro->variadic == 0) {
			zc_error(pp->diag, loc, "__VA_OPT__ can only appear in the expansion of a variadic macro");
			return -1;
		}

		/* It is always followed by a parenthesis that opens its tokens. */
		is_open = 0;
		if (index + 1 < macro->body_count)
			is_open = is_punctuator(&macro->body[index + 1], "(");
		if (is_open == 0) {
			zc_error(pp->diag, loc, "__VA_OPT__ must be followed by ( in the macro \"%s\"", macro->name);
			return -1;
		}

		close = find_va_opt_close(macro, index + 1);
		if (close >= macro->body_count) {
			zc_error(pp->diag, loc, "missing ) after __VA_OPT__ in the macro \"%s\"", macro->name);
			return -1;
		}

		/* Its tokens do not contain another __VA_OPT__. */
		for (inner = index + 2; inner < close; inner++) {
			if (macro->body[inner].kind == PP_TOKEN_IDENTIFIER && macro->body[inner].spelling == pp->name_va_opt) {
				zc_error(pp->diag, loc, "__VA_OPT__ cannot appear inside __VA_OPT__ in the macro \"%s\"", macro->name);
				return -1;
			}
		}

		/* Its tokens must be a valid replacement list, which ## neither begins nor ends. */
		if (close > index + 2) {
			is_paste = is_punctuator(&macro->body[index + 2], "##");
			if (is_paste != 0) {
				zc_error(pp->diag, loc, "## cannot begin the tokens of __VA_OPT__ in the macro \"%s\"", macro->name);
				return -1;
			}

			is_paste = is_punctuator(&macro->body[close - 1], "##");
			if (is_paste != 0) {
				zc_error(pp->diag, loc, "## cannot end the tokens of __VA_OPT__ in the macro \"%s\"", macro->name);
				return -1;
			}
		}

		index = close + 1;
	}

	/* Succeeded: every __VA_OPT__ is well formed. */
	return 0;
}

/*
 * Appends the replacement of one __VA_OPT__ ( tokens ) to result; 0, or -1 when an expansion stopped.
 *
 * tokens and count are the tokens between its parentheses, inside the macro's
 * replacement list.  When the variable arguments, fully macro-replaced, have
 * no token, the result is one placeholder.  Otherwise it is the tokens put
 * through the argument substitution of the macro and the ## operators inside
 * them, with the placeholders left in, since an outer ## may still use them.
 *
 * Procedure referenced: [C23] 6.10.5.1 paragraph 7.
 */
static int
substitute_va_opt(
	struct pp_state *pp,
	const struct pp_macro *macro,
	const struct pp_token *name,
	struct zc_vec *arguments,
	struct zc_vec *expanded_cache,
	int *ready,
	const struct pp_token *tokens,
	unsigned count,
	struct zc_vec *result)
{
	struct zc_vec inner;
	struct pp_token *slot;
	const struct pp_token *token;
	size_t begin;
	size_t item;
	size_t last;
	int status;

	/* The variable arguments are the last parameter's; they are expanded once and shared with the parameters. */
	last = macro->param_count - 1;
	if (ready[last] == 0) {
		zc_vec_init(&expanded_cache[last], sizeof(struct pp_token));
		ready[last] = 1;
		status = expand_argument(pp, zc_vec_at(arguments, last), &expanded_cache[last]);
		if (status < 0)
			return -1;
	}

	/* A variable argument with no token drops the whole construct. */
	if (only_comments(&expanded_cache[last]) != 0) {
		slot = zc_vec_push(result);
		slot->kind = PP_TOKEN_OTHER;
		slot->spelling = pp_intern(pp, "", 0);
		slot->flags = PP_TOKEN_PLACEMARKER;
		return 0;
	}

	/* Substitutes the tokens as a replacement list of the macro, then applies the ## operators among them. */
	begin = (size_t)(tokens - macro->body);
	zc_vec_init(&inner, sizeof(struct pp_token));

	/* A __VA_OPT__ gives its tokens only when there are variable arguments, so none are left out here. */
	status = substitute_list(pp, macro, name, arguments, 0, expanded_cache, ready, begin, begin + count, &inner);
	if (status < 0) {
		zc_vec_free(&inner);
		return -1;
	}

	paste_all(pp, &inner, 1);

	/* No token at all counts as an empty operand, like an empty argument next to ##. */
	if (inner.count == 0) {
		slot = zc_vec_push(&inner);
		slot->kind = PP_TOKEN_OTHER;
		slot->spelling = pp_intern(pp, "", 0);
		slot->flags = PP_TOKEN_PLACEMARKER;
	}

	/* Appends what was made. */
	for (item = 0; item < inner.count; item++) {
		token = zc_vec_at(&inner, item);
		slot = zc_vec_push(result);
		*slot = *token;
	}

	zc_vec_free(&inner);

	/* Succeeded: the replacement is appended. */
	return 0;
}

/*
 * Appends the text of a built-in macro (PP_BUILTIN_*) used at loc.
 */
void
pp_builtin_text(
	struct pp_state *pp,
	int builtin,
	const struct zc_loc *loc,
	struct zc_buf *out)
{
	const char *file;
	char number[32];

	switch (builtin) {
	case PP_BUILTIN_FILE:
		/* The presumed name of the file, as a string literal. */
		file = loc->file;
		if (file == NULL)
			file = "";
		zc_buf_putc(out, '"');
		append_escaped(out, file, 1);
		zc_buf_putc(out, '"');
		break;
	case PP_BUILTIN_LINE:
		/* The presumed line of the invocation, as a number. */
		sprintf(number, "%lu", loc->line);
		zc_buf_puts(out, number);
		break;
	case PP_BUILTIN_DATE:
		/* The date of the translation; the epoch if it was never set. */
		if (pp->date_text[0] != '\0')
			zc_buf_puts(out, pp->date_text);
		else
			zc_buf_puts(out, "\"Jan  1 1970\"");
		break;
	case PP_BUILTIN_TIME:
		/* The time of the translation; midnight if it was never set. */
		if (pp->time_text[0] != '\0')
			zc_buf_puts(out, pp->time_text);
		else
			zc_buf_puts(out, "\"00:00:00\"");
		break;
	default:
		zc_internal_error(__FILE__, __LINE__, "unknown built-in macro");
		break;
	}
}

/*
 * Keeps the replacement list of a macro defined in the traditional mode as
 * text: from a #define line, the clean text after the name or parameter
 * list up to the end of the line, comments kept and the outer white space
 * trimmed; from -D, the tokens with one space where white space was.
 */
static void
set_traditional_text(
	struct pp_state *pp,
	struct pp_macro *macro,
	const struct zc_vec *line,
	size_t body_start,
	const struct zc_vec *ends,
	size_t line_end)
{
	const struct pp_token *tokens;
	const size_t *from_slot;
	struct zc_buf text;
	const char *clean;
	size_t from;
	size_t to;
	size_t first;
	size_t index;
	int character;
	int quote;

	tokens = line->items;
	if (ends != NULL && pp->source != NULL) {
		/* A #define line: the text right after the last token of the name or parameters. */
		clean = pp->source->text;
		from_slot = zc_vec_at(ends, body_start - 1);
		from = *from_slot;
		to = from;
		first = line_end;
		quote = 0;
		index = from;
		while (index < line_end) {
			character = (unsigned char)clean[index];
			if (quote == 0 && character == '/' && index + 1 < line_end && clean[index + 1] == '*') {
				index += 2;
				while (index + 1 < line_end && (clean[index] != '*' || clean[index + 1] != '/'))
					index++;
				index += 2;
				if (index > line_end)
					index = line_end;
				continue;
			}
			if (quote == 0 && (character == ' ' || character == '\t' || character == '\v' || character == '\f' || character == '\n')) {
				index++;
				continue;
			}
			if (quote != 0 && character == '\\' && index + 1 < line_end) {
				index += 2;
				to = index;
				continue;
			}
			if (quote != 0 && character == quote)
				quote = 0;
			else if (quote == 0 && (character == '\'' || character == '"'))
				quote = character;
			if (first == line_end)
				first = index;
			index++;
			to = index;
		}
		if (first == line_end)
			first = to;
		from = first;
		macro->text = zc_arena_strndup(&pp->arena, clean + from, to - from);
		macro->text_length = to - from;
		return;
	}

	/* A command-line definition: the tokens, one space for white space. */
	zc_buf_init(&text);
	for (index = body_start; index < line->count; index++) {
		if (index > body_start && (tokens[index].flags & PP_TOKEN_LEADING_SPACE) != 0)
			zc_buf_putc(&text, ' ');
		zc_buf_append(&text, tokens[index].spelling, tokens[index].length);
	}
	macro->text = zc_arena_strndup(&pp->arena, text.length != 0 ? (const char *)text.data : "", text.length);
	macro->text_length = text.length;
	zc_buf_free(&text);
}
