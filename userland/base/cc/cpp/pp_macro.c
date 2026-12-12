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
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "cpp/pp.h"

ZC_STUB_STATIC static int collect_arguments(struct pp_state *pp, const struct pp_macro *macro, const struct pp_token *name, struct zc_vec *arguments, struct pp_token *close_paren);
ZC_STUB_STATIC static int expand_argument(struct pp_state *pp, const struct zc_vec *argument, struct zc_vec *expanded);
ZC_STUB_STATIC static int stringize(struct pp_state *pp, const struct zc_vec *argument, const struct zc_loc *loc, struct pp_token *result);
ZC_STUB_STATIC static int paste_all(struct pp_state *pp, struct zc_vec *tokens);
ZC_STUB_STATIC static int paste_pair(struct pp_state *pp, const struct pp_token *left, const struct pp_token *right, struct pp_token *result);
ZC_STUB_STATIC static int substitute(struct pp_state *pp, const struct pp_macro *macro, const struct pp_token *name, struct zc_vec *arguments, uint32_t hide_set, struct zc_vec *result);
ZC_STUB_STATIC static int expand_builtin(struct pp_state *pp, const struct pp_macro *macro, const struct pp_token *name);
ZC_STUB_STATIC static int same_definition(const struct pp_macro *left, const struct pp_macro *right);
ZC_STUB_STATIC static int find_param(const struct pp_macro *macro, const char *name);
ZC_STUB_STATIC static const struct pp_hide_set *hide_set_at(const struct pp_state *pp, uint32_t index);
ZC_STUB_STATIC static uint32_t hide_set_make(struct pp_state *pp, const uint32_t *ids, unsigned count);
ZC_STUB_STATIC static void push_context(struct pp_state *pp, struct zc_vec *tokens);
ZC_STUB_STATIC static int parse_variadic_params(struct pp_state *pp, struct pp_macro *macro, struct zc_vec *line);
ZC_STUB_STATIC static int collect_variadic_argument(struct pp_state *pp, const struct pp_macro *macro, struct zc_vec *arguments);

/*
 * #define: reads the rest of the line.
 */
void
pp_define_macro(
	struct pp_state *pp,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
}

/*
 * -D name[=value] / -U name; 0 or -1.
 */
int
pp_define_option(
	struct pp_state *pp,
	const char *text,
	int undefine)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(undefine);

	ZC_STUB();
	return -1;
}

/*
 * 1 if replaced (result pushed as a context), 0 if not an invocation.
 */
int
pp_expand(
	struct pp_state *pp,
	const struct pp_token *name,
	struct pp_macro *macro)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(macro);

	ZC_STUB();
	return 0;
}

/*
 * Fully expands a token list in isolation (#include, #line, #if); 0 or -1.
 */
int
pp_expand_line(
	struct pp_state *pp,
	const struct pp_token *tokens,
	size_t count,
	struct zc_vec *result)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(tokens);
	ZC_UNUSED_PARAMETER(count);
	ZC_UNUSED_PARAMETER(result);

	ZC_STUB();
	return -1;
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
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(set);
	ZC_UNUSED_PARAMETER(name_id);

	ZC_STUB();
	return 0;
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
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(left);
	ZC_UNUSED_PARAMETER(right);

	ZC_STUB();
	return 0;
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
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(left);
	ZC_UNUSED_PARAMETER(right);

	ZC_STUB();
	return 0;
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
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(set);
	ZC_UNUSED_PARAMETER(name_id);

	ZC_STUB();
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
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return 0;
}

/* Arguments: one struct zc_vec of tokens per argument; 1 ok, 0 not an invocation, -1 error. */
ZC_STUB_STATIC static int
collect_arguments(
	struct pp_state *pp,
	const struct pp_macro *macro,
	const struct pp_token *name,
	struct zc_vec *arguments,
	struct pp_token *close_paren)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(macro);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(arguments);
	ZC_UNUSED_PARAMETER(close_paren);

	ZC_STUB();
	return -1;
}

/* Fully expands one argument in isolation (C90 6.8.3.1) */
ZC_STUB_STATIC static int
expand_argument(
	struct pp_state *pp,
	const struct zc_vec *argument,
	struct zc_vec *expanded)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(argument);
	ZC_UNUSED_PARAMETER(expanded);

	ZC_STUB();
	return 0;
}

/* Makes the # operator's string literal from an argument (C90 6.8.3.2) */
ZC_STUB_STATIC static int
stringize(
	struct pp_state *pp,
	const struct zc_vec *argument,
	const struct zc_loc *loc,
	struct pp_token *result)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(argument);
	ZC_UNUSED_PARAMETER(loc);
	ZC_UNUSED_PARAMETER(result);

	ZC_STUB();
	return 0;
}

/* Applies every ## left to right. */
ZC_STUB_STATIC static int
paste_all(
	struct pp_state *pp,
	struct zc_vec *tokens)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(tokens);

	ZC_STUB();
	return 0;
}

/* Joins two tokens with ## and lexes the result as one token (C90 6.8.3.3) */
ZC_STUB_STATIC static int
paste_pair(
	struct pp_state *pp,
	const struct pp_token *left,
	const struct pp_token *right,
	struct pp_token *result)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(left);
	ZC_UNUSED_PARAMETER(right);
	ZC_UNUSED_PARAMETER(result);

	ZC_STUB();
	return 0;
}

/* Builds a macro's replacement with its arguments and the new hide set. */
ZC_STUB_STATIC static int
substitute(
	struct pp_state *pp,
	const struct pp_macro *macro,
	const struct pp_token *name,
	struct zc_vec *arguments,
	uint32_t hide_set,
	struct zc_vec *result)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(macro);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(arguments);
	ZC_UNUSED_PARAMETER(hide_set);
	ZC_UNUSED_PARAMETER(result);

	ZC_STUB();
	return 0;
}

/* __FILE__ __LINE__ __DATE__ __TIME__. */
ZC_STUB_STATIC static int
expand_builtin(
	struct pp_state *pp,
	const struct pp_macro *macro,
	const struct pp_token *name)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(macro);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return 0;
}

/* Tells whether two definitions of a name are the same (C90 6.8.3) */
ZC_STUB_STATIC static int
same_definition(
	const struct pp_macro *left,
	const struct pp_macro *right)
{
	ZC_UNUSED_PARAMETER(left);
	ZC_UNUSED_PARAMETER(right);

	ZC_STUB();
	return 0;
}

/* Index, or -1. */
ZC_STUB_STATIC static int
find_param(
	const struct pp_macro *macro,
	const char *name)
{
	ZC_UNUSED_PARAMETER(macro);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return 0;
}

/* Returns the hide set at index. */
ZC_STUB_STATIC static const struct pp_hide_set *
hide_set_at(
	const struct pp_state *pp,
	uint32_t index)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(index);

	ZC_STUB();
	return NULL;
}

/* Interns a sorted id list. */
ZC_STUB_STATIC static uint32_t
hide_set_make(
	struct pp_state *pp,
	const uint32_t *ids,
	unsigned count)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(ids);
	ZC_UNUSED_PARAMETER(count);

	ZC_STUB();
	return 0;
}

/* Takes ownership of tokens. */
ZC_STUB_STATIC static void
push_context(
	struct pp_state *pp,
	struct zc_vec *tokens)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(tokens);

	ZC_STUB();
}

/* Reads a "..." parameter and allows __VA_ARGS__ in the replacement list only (C99 6.10.3) */
ZC_STUB_STATIC static int
parse_variadic_params(
	struct pp_state *pp,
	struct pp_macro *macro,
	struct zc_vec *line)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(macro);
	ZC_UNUSED_PARAMETER(line);

	ZC_STUB();
	return 0;
}

/* Joins everything after the last named argument, commas included, into one argument (C99 6.10.3.1) */
ZC_STUB_STATIC static int
collect_variadic_argument(
	struct pp_state *pp,
	const struct pp_macro *macro,
	struct zc_vec *arguments)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(macro);
	ZC_UNUSED_PARAMETER(arguments);

	ZC_STUB();
	return 0;
}
