/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The conditions of the conditional rules: the and, or and not over
 * parenthesized groups that @media and its kin share.  This file knows the
 * grammar only; what a group with a feature in it means is the reader's.
 *
 *   condition = not group | group (and group)* | group (or group)*
 *   group     = ( condition ) | ( feature ) | general
 *   general   = ( anything ) | function( anything )
 *
 * not, and and or need no separate check for the white space after them:
 * written against a parenthesis they are a function's name.
 *
 * A group that neither reads as a condition nor is understood by the reader
 * is general: it keeps its place in the text and answers unknown, so a
 * condition is true (1), false (0) or unknown (-1).
 */

#include "css/internal.h"

#include <errno.h>
#include <string.h>

/* How deep the groups may nest; a deeper one is left unknown, which bounds the stack. */
#define CONDITION_DEPTH_MAX 32

/*
 * One reading of a condition: where its nodes are kept and who reads the
 * leaves, shared by every level of the groups.
 */
struct condition_reading {
	struct wb_arena *arena;
	css_condition_reader read;
	void *context;
};

static int condition_level(struct condition_reading *reading, const struct css_token *tokens, size_t count, int allow_or, int depth, struct css_condition **out);
static int condition_group(struct condition_reading *reading, const struct css_token *tokens, size_t count, size_t *index, int depth, struct css_condition **out);
static struct css_condition *condition_node(struct condition_reading *reading, int kind);
static size_t condition_close(const struct css_token *tokens, size_t count, size_t open);
static int condition_word(const struct css_token *tokens, size_t count, size_t index, const char *word);
static size_t condition_skip(const struct css_token *tokens, size_t count, size_t index);

/*
 * Reads tokens as one condition into the arena.  allow_or is zero for a
 * condition that may not join its groups with or (the one after a media
 * type); inside parentheses or is always allowed.  read gives the leaf of
 * a group it understands.  Returns 0, EINVAL for text that is not a
 * condition, or ENOMEM.
 */
int
css_condition_parse(
	struct wb_arena *arena,
	const struct css_token *tokens,
	size_t count,
	int allow_or,
	css_condition_reader read,
	void *context,
	const struct css_condition **out)
{
	struct condition_reading reading;
	struct css_condition *made;
	int error;

	/* Reads the outermost level. */
	reading.arena = arena;
	reading.read = read;
	reading.context = context;
	error = condition_level(&reading, tokens, count, allow_or, 0, &made);
	if (error != 0)
		return error;

	/* Succeeded: the condition is in the arena. */
	*out = made;
	return 0;
}

/*
 * Gives the value of a condition: 1 when it holds, 0 when it does not, -1
 * when that is unknown.  test answers for the leaves.
 */
int
css_condition_value(
	const struct css_condition *condition,
	css_condition_test test,
	void *context)
{
	const struct css_condition *child;
	int value;
	int decisive;
	int unknown;

	/* The node's kind picks how its value is made. */
	switch (condition->kind) {
	case CSS_CONDITION_LEAF:
		value = test(context, condition->leaf);
		return value;
	case CSS_CONDITION_GROUP:
		value = css_condition_value(condition->first, test, context);
		return value;
	case CSS_CONDITION_NOT:
		value = css_condition_value(condition->first, test, context);
		if (value < 0)
			return -1;
		if (value == 0)
			return 1;
		return 0;
	case CSS_CONDITION_AND:
	case CSS_CONDITION_OR:
		break;
	default:
		return -1;
	}

	/* A false child decides an and, a true one an or; without one, any unknown child leaves it unknown. */
	decisive = 0;
	if (condition->kind == CSS_CONDITION_OR)
		decisive = 1;
	unknown = 0;
	for (child = condition->first; child != NULL; child = child->next) {
		value = css_condition_value(child, test, context);
		if (value == decisive)
			return decisive;
		if (value < 0)
			unknown = 1;
	}

	/* No child decided. */
	if (unknown)
		return -1;
	return !decisive;
}

/* Reads one level: not and a group, or groups joined by one word. */
static int
condition_level(
	struct condition_reading *reading,
	const struct css_token *tokens,
	size_t count,
	int allow_or,
	int depth,
	struct css_condition **out)
{
	struct css_condition *node;
	struct css_condition *first;
	struct css_condition *child;
	struct css_condition *last;
	const char *word;
	size_t index;
	int error;
	int is_word;

	/* An empty level is not a condition. */
	index = condition_skip(tokens, count, 0);
	if (index >= count)
		return EINVAL;

	/* not and one group, followed by nothing. */
	is_word = condition_word(tokens, count, index, "not");
	if (is_word) {
		index = condition_skip(tokens, count, index + 1U);
		error = condition_group(reading, tokens, count, &index, depth, &child);
		if (error != 0)
			return error;
		index = condition_skip(tokens, count, index);
		if (index < count)
			return EINVAL;

		/* The negation of the group. */
		node = condition_node(reading, CSS_CONDITION_NOT);
		if (node == NULL)
			return ENOMEM;
		node->first = child;
		node->unknown = child->unknown;
		*out = node;
		return 0;
	}

	/* The first group. */
	error = condition_group(reading, tokens, count, &index, depth, &first);
	if (error != 0)
		return error;
	index = condition_skip(tokens, count, index);
	if (index >= count) {
		*out = first;
		return 0;
	}

	/* The word that joins the groups: "and" or, where allowed, "or". */
	word = "and";
	is_word = condition_word(tokens, count, index, word);
	if (!is_word) {
		word = "or";
		is_word = condition_word(tokens, count, index, word);
		if (!is_word || !allow_or)
			return EINVAL;
		node = condition_node(reading, CSS_CONDITION_OR);
	} else {
		node = condition_node(reading, CSS_CONDITION_AND);
	}

	/* The joined node starts with the first group. */
	if (node == NULL)
		return ENOMEM;
	node->first = first;
	node->unknown = first->unknown;
	last = first;

	/* Each further group follows the same word; and and or do not mix. */
	while (index < count) {
		is_word = condition_word(tokens, count, index, word);
		if (!is_word)
			return EINVAL;
		index = condition_skip(tokens, count, index + 1U);
		error = condition_group(reading, tokens, count, &index, depth, &child);
		if (error != 0)
			return error;
		last->next = child;
		last = child;
		if (child->unknown)
			node->unknown = 1;
		index = condition_skip(tokens, count, index);
	}

	/* Succeeded: the groups are joined. */
	*out = node;
	return 0;
}

/* Reads the group at *index and moves past it; EINVAL when no group starts there. */
static int
condition_group(
	struct condition_reading *reading,
	const struct css_token *tokens,
	size_t count,
	size_t *index,
	int depth,
	struct css_condition **out)
{
	struct css_condition *node;
	struct css_condition *inner;
	const void *leaf;
	size_t start;
	size_t close;
	size_t end;
	int error;

	/* A group starts with a parenthesis or a function. */
	start = *index;
	if (start >= count || (tokens[start].type != CSS_TOKEN_OPEN_PAREN && tokens[start].type != CSS_TOKEN_FUNCTION))
		return EINVAL;

	/* A group left open ends with the input. */
	close = condition_close(tokens, count, start);
	end = count;
	if (close < count)
		end = close + 1U;
	*index = end;

	/* A parenthesized condition keeps its parentheses as a node of its own. */
	error = EINVAL;
	if (depth < CONDITION_DEPTH_MAX && tokens[start].type == CSS_TOKEN_OPEN_PAREN)
		error = condition_level(reading, tokens + start + 1U, close - start - 1U, 1, depth + 1, &inner);
	if (error == 0) {
		node = condition_node(reading, CSS_CONDITION_GROUP);
		if (node == NULL)
			return ENOMEM;
		node->first = inner;
		node->unknown = inner->unknown;
		*out = node;
		return 0;
	}
	if (error != EINVAL)
		return error;

	/*
	 * Otherwise the reader takes the whole group, a feature or a function it knows; one with something inside it cannot read is a
	 * leaf that is unknown all the same.
	 */
	leaf = NULL;
	if (depth < CONDITION_DEPTH_MAX)
		error = reading->read(reading->context, reading->arena, tokens + start, end - start, &leaf);
	if (error == 0 || error == CSS_CONDITION_PARTLY) {
		node = condition_node(reading, CSS_CONDITION_LEAF);
		if (node == NULL)
			return ENOMEM;
		node->leaf = leaf;
		if (error == CSS_CONDITION_PARTLY)
			node->unknown = 1;
		*out = node;
		return 0;
	}
	if (error != EINVAL)
		return error;

	/* Anything else is general: unknown, and kept as the text it was. */
	node = condition_node(reading, CSS_CONDITION_UNKNOWN);
	if (node == NULL)
		return ENOMEM;
	node->source_start = tokens[start].source_start;
	node->source_end = tokens[end - 1U].source_end;
	node->unknown = 1;
	*out = node;

	/* Succeeded: the group is read. */
	return 0;
}

/* Makes an empty node of a kind in the arena; NULL when there is no memory. */
static struct css_condition *
condition_node(
	struct condition_reading *reading,
	int kind)
{
	struct css_condition *node;

	/* A zeroed node has no children, no sibling and nothing unknown. */
	node = wb_arena_zalloc(reading->arena, sizeof(*node));
	if (node != NULL)
		node->kind = kind;

	/* Reports the node. */
	return node;
}

/* Finds the parenthesis that closes the group opened at open (count when none does). */
static size_t
condition_close(
	const struct css_token *tokens,
	size_t count,
	size_t open)
{
	size_t index;
	int depth;

	/* Counts the groups opened inside. */
	depth = 1;
	for (index = open + 1U; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_OPEN_PAREN || tokens[index].type == CSS_TOKEN_FUNCTION)
			depth++;
		if (tokens[index].type == CSS_TOKEN_CLOSE_PAREN) {
			depth--;
			if (depth == 0)
				return index;
		}
	}

	/* Never closed. */
	return count;
}

/* Tells whether the token at index is the identifier word. */
static int
condition_word(
	const struct css_token *tokens,
	size_t count,
	size_t index,
	const char *word)
{
	int same;

	/* Only an identifier is a word. */
	if (index >= count || tokens[index].type != CSS_TOKEN_IDENT)
		return 0;
	same = css_ident_equal(&tokens[index], word);

	/* Reports whether it is that one. */
	return same;
}

/* Skips white space tokens from index; returns the first other index (or count). */
static size_t
condition_skip(
	const struct css_token *tokens,
	size_t count,
	size_t index)
{
	/* Moves past the white space. */
	while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;

	/* Reports where the rest starts. */
	return index;
}
