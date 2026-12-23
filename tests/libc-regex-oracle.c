/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The oracle of the POSIX rule for the positions of subexpressions.
 *
 * The match is the longest of the leftmost.  Inside it, each item from left
 * to right takes the longest string from which the rest can still reach the
 * end; an alternation takes the first branch that reaches the end; every
 * round of a repetition takes the longest string it can, and an empty round
 * is taken only when it is the only one or the minimum needs it.  A
 * subexpression reports its last round, and -1 when it took no part in that.
 */

#include "libc-regex-oracle.h"

#include <stdio.h>
#include <string.h>

/* The end of a set of positions that has not been computed. */
#define UNKNOWN 0xffffffffUL

/* What one match works with. */
struct search {
	const struct regex_oracle_pattern *pattern;
	const char *subject;
	int length;

	/* The ends each node can reach from each start, as bits, or UNKNOWN. */
	unsigned long ends[REGEX_ORACLE_NODES][REGEX_ORACLE_LENGTH + 1];

	/* The positions found so far. */
	struct regex_oracle_match *match;
};

/* Forward declarations. */
static int random_branches(struct regex_oracle_pattern *pattern, unsigned long *state, int depth);
static int random_items(struct regex_oracle_pattern *pattern, unsigned long *state, int depth);
static int random_atom(struct regex_oracle_pattern *pattern, unsigned long *state, int depth);
static int new_node(struct regex_oracle_pattern *pattern, enum regex_oracle_kind kind);
static int write_node(const struct regex_oracle_pattern *pattern, int number, char *text, unsigned long size, unsigned long *used);
static int write_text(const char *addition, char *text, unsigned long size, unsigned long *used);
static void begin(struct search *search, const struct regex_oracle_pattern *pattern, const char *subject);
static unsigned long node_ends(struct search *search, int number, int start);
static unsigned long item_ends(struct search *search, int number, unsigned long starts);
static unsigned long round_ends(struct search *search, int item, int low, int high, int start);
static int highest(unsigned long set);
static void forget(struct search *search, int number);
static void resolve(struct search *search, int number, int start, int end);
static void resolve_rounds(struct search *search, const struct regex_oracle_node *node, int start, int end);

/*
 * Makes a pattern at random.
 */
void
regex_oracle_random(
	struct regex_oracle_pattern *pattern,
	unsigned long *state,
	int depth)
{
	/* Starts from no nodes and builds from the outermost alternation. */
	pattern->node_count = 0;
	pattern->group_count = 0;
	pattern->root = random_branches(pattern, state, depth);
}

/*
 * Reports the next number of a simple generator, the same on every host.
 */
int
regex_oracle_number(
	unsigned long *state)
{
	unsigned long bits;

	/* A 32-bit xorshift; only the higher bits are given out. */
	bits = *state & 0xffffffffUL;
	bits ^= (bits << 13) & 0xffffffffUL;
	bits ^= bits >> 17;
	bits ^= (bits << 5) & 0xffffffffUL;
	*state = bits;

	/* Reports fifteen of the bits. */
	return (int)((bits >> 11) & 0x7fffUL);
}

/*
 * Writes the pattern as an extended regular expression.
 */
int
regex_oracle_write(
	const struct regex_oracle_pattern *pattern,
	char *text,
	unsigned long size)
{
	unsigned long used;
	int written;

	/* Writes the nodes from the root on. */
	used = 0;
	written = write_node(pattern, pattern->root, text, size, &used);
	if (written != 0)
		return -1;

	/* Succeeded: the text is terminated. */
	return 0;
}

/*
 * Finds the match the POSIX rule asks for.
 */
int
regex_oracle_match(
	const struct regex_oracle_pattern *pattern,
	const char *subject,
	struct regex_oracle_match *match)
{
	static struct search search;
	unsigned long ends;
	int start;
	int end;
	int i;

	/* Begins with nothing known. */
	begin(&search, pattern, subject);
	search.match = match;
	for (i = 0; i <= REGEX_ORACLE_GROUPS; i++) {
		match->start[i] = -1;
		match->end[i] = -1;
	}

	/* The leftmost start that has a match, with its longest end. */
	for (start = 0; start <= search.length; start++) {
		ends = node_ends(&search, pattern->root, start);
		if (ends == 0)
			continue;

		end = highest(ends);
		match->start[0] = start;
		match->end[0] = end;
		resolve(&search, pattern->root, start, end);

		/* Succeeded: every position is known. */
		return 1;
	}

	/* Nothing matches. */
	return 0;
}

/*
 * Tells whether the pattern can match exactly from start to end.
 */
int
regex_oracle_possible(
	const struct regex_oracle_pattern *pattern,
	const char *subject,
	int start,
	int end)
{
	static struct search search;
	unsigned long ends;

	/* Looks for the end among all the ends. */
	begin(&search, pattern, subject);
	ends = node_ends(&search, pattern->root, start);

	return (ends & (1UL << end)) != 0;
}

/* Makes one to three branches. */
static int
random_branches(
	struct regex_oracle_pattern *pattern,
	unsigned long *state,
	int depth)
{
	int number;
	int count;
	int item;
	int i;

	/* Most patterns have no alternation. */
	count = 1;
	if (regex_oracle_number(state) % 10 < 3)
		count = 2 + regex_oracle_number(state) % 2;
	if (count == 1) {
		number = random_items(pattern, state, depth);
		return number;
	}

	/* Makes the branches. */
	number = new_node(pattern, REGEX_ORACLE_ALT);
	for (i = 0; i < count; i++) {
		item = random_items(pattern, state, depth);
		pattern->node[number].item[i] = item;
	}
	pattern->node[number].item_count = count;

	/* Reports the alternation. */
	return number;
}

/* Makes one to three items in a row, some of them repeated. */
static int
random_items(
	struct regex_oracle_pattern *pattern,
	unsigned long *state,
	int depth)
{
	static const int bounds[][2] = {
		{0, -1}, {0, -1}, {1, -1}, {0, 1}, {0, -1}, {1, -1}, {0, 1},
		{2, 2}, {1, 2}, {0, 2}, {2, -1}, {2, 3}, {0, 3}
	};
	enum regex_oracle_kind kind;
	int number;
	int count;
	int item;
	int repeat;
	int choice;
	int i;

	/* Makes each item and repeats about half of them, but not an assertion, for which the standard leaves that undefined. */
	count = 1 + regex_oracle_number(state) % 3;
	number = new_node(pattern, REGEX_ORACLE_CAT);
	for (i = 0; i < count; i++) {
		item = random_atom(pattern, state, depth);
		kind = pattern->node[item].kind;
		if (kind != REGEX_ORACLE_START &&
		    kind != REGEX_ORACLE_END &&
		    regex_oracle_number(state) % 20 < 9) {
			choice = regex_oracle_number(state) % (int)(sizeof(bounds) / sizeof(bounds[0]));
			repeat = new_node(pattern, REGEX_ORACLE_REPEAT);
			pattern->node[repeat].low = bounds[choice][0];
			pattern->node[repeat].high = bounds[choice][1];
			pattern->node[repeat].item[0] = item;
			pattern->node[repeat].item_count = 1;
			item = repeat;
		}

		pattern->node[number].item[i] = item;
	}
	pattern->node[number].item_count = count;

	/* Reports the row. */
	return number;
}

/* Makes a character, an assertion or a subexpression. */
static int
random_atom(
	struct regex_oracle_pattern *pattern,
	unsigned long *state,
	int depth)
{
	int number;
	int item;
	int choice;

	/* A subexpression, while there is depth and room for one. */
	if (depth > 0 &&
	    pattern->group_count < REGEX_ORACLE_GROUPS &&
	    regex_oracle_number(state) % 20 < 11) {
		number = new_node(pattern, REGEX_ORACLE_GROUP);
		pattern->group_count++;
		pattern->node[number].group = pattern->group_count;
		item = random_branches(pattern, state, depth - 1);
		pattern->node[number].item[0] = item;
		pattern->node[number].item_count = 1;

		return number;
	}

	/* Any character, now and then an assertion, or one of two characters of which one is more frequent. */
	choice = regex_oracle_number(state) % 28;
	if (choice < 3) {
		number = new_node(pattern, REGEX_ORACLE_ANY);
	} else if (choice == 25) {
		number = new_node(pattern, REGEX_ORACLE_START);
	} else if (choice > 25) {
		number = new_node(pattern, REGEX_ORACLE_END);
	} else {
		number = new_node(pattern, REGEX_ORACLE_CHAR);
		pattern->node[number].character = choice < 18 ? 'a' : 'b';
	}

	/* Reports the character or the assertion. */
	return number;
}

/* Takes the next node.  The depth and the bound of the subexpressions keep the count below the room. */
static int
new_node(
	struct regex_oracle_pattern *pattern,
	enum regex_oracle_kind kind)
{
	struct regex_oracle_node *node;
	int number;

	/* Starts the node with no items. */
	number = pattern->node_count;
	pattern->node_count++;
	node = &pattern->node[number];
	memset(node, 0, sizeof(*node));
	node->kind = kind;

	/* Reports its number. */
	return number;
}

/* Writes one node. */
static int
write_node(
	const struct regex_oracle_pattern *pattern,
	int number,
	char *text,
	unsigned long size,
	unsigned long *used)
{
	const struct regex_oracle_node *node;
	const char *opening;
	const char *between;
	const char *closing;
	char number_text[32];
	int error;
	int i;

	/* Chooses what stands around and between the items. */
	node = &pattern->node[number];
	opening = "";
	between = "";
	closing = "";
	switch (node->kind) {
	case REGEX_ORACLE_CHAR:
		number_text[0] = node->character;
		number_text[1] = '\0';
		closing = number_text;
		break;
	case REGEX_ORACLE_ANY:
		closing = ".";
		break;
	case REGEX_ORACLE_START:
		closing = "^";
		break;
	case REGEX_ORACLE_END:
		closing = "$";
		break;
	case REGEX_ORACLE_CAT:
		break;
	case REGEX_ORACLE_ALT:
		between = "|";
		break;
	case REGEX_ORACLE_GROUP:
		opening = "(";
		closing = ")";
		break;
	case REGEX_ORACLE_REPEAT:
		if (node->low == 0 && node->high == -1) {
			closing = "*";
		} else if (node->low == 1 && node->high == -1) {
			closing = "+";
		} else if (node->low == 0 && node->high == 1) {
			closing = "?";
		} else if (node->high == -1) {
			sprintf(number_text, "{%d,}", node->low);
			closing = number_text;
		} else if (node->low == node->high) {
			sprintf(number_text, "{%d}", node->low);
			closing = number_text;
		} else {
			sprintf(number_text, "{%d,%d}", node->low, node->high);
			closing = number_text;
		}

		break;
	}

	/* Writes the items between them. */
	error = write_text(opening, text, size, used);
	for (i = 0; error == 0 && i < node->item_count; i++) {
		if (i > 0)
			error = write_text(between, text, size, used);
		if (error == 0)
			error = write_node(pattern, node->item[i], text, size, used);
	}
	if (error == 0)
		error = write_text(closing, text, size, used);

	/* Reports a text that did not fit. */
	if (error != 0)
		return -1;

	/* Succeeded: the node is written. */
	return 0;
}

/* Adds a string to the text and terminates it. */
static int
write_text(
	const char *addition,
	char *text,
	unsigned long size,
	unsigned long *used)
{
	unsigned long length;

	/* Refuses what does not fit. */
	length = strlen(addition);
	if (length >= size - *used)
		return -1;

	memcpy(text + *used, addition, length + 1);
	*used += length;

	/* Succeeded: the string is added. */
	return 0;
}

/* Begins a search with nothing known. */
static void
begin(
	struct search *search,
	const struct regex_oracle_pattern *pattern,
	const char *subject)
{
	int i;
	int j;

	/* Every end is unknown. */
	search->pattern = pattern;
	search->subject = subject;
	search->length = (int)strlen(subject);
	for (i = 0; i < pattern->node_count; i++) {
		for (j = 0; j <= search->length; j++)
			search->ends[i][j] = UNKNOWN;
	}
}

/* Finds the ends a node can reach from one start. */
static unsigned long
node_ends(
	struct search *search,
	int number,
	int start)
{
	const struct regex_oracle_node *node;
	unsigned long ends;
	int i;

	/* Each question is answered once. */
	if (search->ends[number][start] != UNKNOWN)
		return search->ends[number][start];

	node = &search->pattern->node[number];
	ends = 0;
	switch (node->kind) {
	case REGEX_ORACLE_CHAR:
		if (start < search->length && search->subject[start] == node->character)
			ends = 1UL << (start + 1);

		break;
	case REGEX_ORACLE_ANY:
		if (start < search->length)
			ends = 1UL << (start + 1);

		break;
	case REGEX_ORACLE_START:
		if (start == 0)
			ends = 1UL << start;

		break;
	case REGEX_ORACLE_END:
		if (start == search->length)
			ends = 1UL << start;

		break;
	case REGEX_ORACLE_CAT:
		ends = 1UL << start;
		for (i = 0; i < node->item_count; i++)
			ends = item_ends(search, node->item[i], ends);

		break;
	case REGEX_ORACLE_ALT:
		for (i = 0; i < node->item_count; i++)
			ends |= node_ends(search, node->item[i], start);

		break;
	case REGEX_ORACLE_GROUP:
		ends = node_ends(search, node->item[0], start);
		break;
	case REGEX_ORACLE_REPEAT:
		ends = round_ends(search, node->item[0], node->low, node->high, start);
		break;
	}

	/* Keeps and reports the answer. */
	search->ends[number][start] = ends;
	return ends;
}

/* Finds the ends a node can reach from any of a set of starts. */
static unsigned long
item_ends(
	struct search *search,
	int number,
	unsigned long starts)
{
	unsigned long ends;
	int start;

	/* Joins the ends of every start. */
	ends = 0;
	for (start = 0; start <= search->length; start++) {
		if ((starts & (1UL << start)) != 0)
			ends |= node_ends(search, number, start);
	}

	/* Reports the joined set. */
	return ends;
}

/* Finds the ends low to high rounds of an item can reach. */
static unsigned long
round_ends(
	struct search *search,
	int item,
	int low,
	int high,
	int start)
{
	unsigned long reached;
	unsigned long ends;
	int last;
	int count;

	/* Past the minimum, a round that takes nothing brings nothing new, so the length bounds the rounds. */
	last = high;
	if (last < 0)
		last = low + search->length + 1;

	/* Runs the rounds; every count from low on may be the last. */
	ends = 0;
	reached = 1UL << start;
	for (count = 0; ; count++) {
		if (count >= low)
			ends |= reached;
		if (count == last)
			break;

		reached = item_ends(search, item, reached);
	}

	/* Reports the ends. */
	return ends;
}

/* Reports the highest position of a set that is not empty. */
static int
highest(
	unsigned long set)
{
	int position;

	/* Looks down from the last position a set can hold. */
	position = REGEX_ORACLE_LENGTH;
	while ((set & (1UL << position)) == 0)
		position--;

	/* Reports it. */
	return position;
}

/* Unsets every subexpression of a node. */
static void
forget(
	struct search *search,
	int number)
{
	const struct regex_oracle_node *node;
	int i;

	/* The node itself, when it is one. */
	node = &search->pattern->node[number];
	if (node->kind == REGEX_ORACLE_GROUP) {
		search->match->start[node->group] = -1;
		search->match->end[node->group] = -1;
	}

	/* And those of its items. */
	for (i = 0; i < node->item_count; i++)
		forget(search, node->item[i]);
}

/* Chooses the parts of a node that matches from start to end. */
static void
resolve(
	struct search *search,
	int number,
	int start,
	int end)
{
	const struct regex_oracle_node *node;
	unsigned long ends;
	unsigned long rest;
	unsigned long wanted;
	int choice;
	int i;
	int j;

	/* What was chosen for another round of this node is not wanted. */
	forget(search, number);
	node = &search->pattern->node[number];
	wanted = 1UL << end;
	switch (node->kind) {
	case REGEX_ORACLE_CAT:
		/* Each item takes the longest string from which the rest reaches the end. */
		for (i = 0; i < node->item_count; i++) {
			ends = node_ends(search, node->item[i], start);
			for (choice = search->length; choice >= start; choice--) {
				if ((ends & (1UL << choice)) == 0)
					continue;

				rest = 1UL << choice;
				for (j = i + 1; j < node->item_count; j++)
					rest = item_ends(search, node->item[j], rest);
				if ((rest & wanted) != 0)
					break;
			}

			resolve(search, node->item[i], start, choice);
			start = choice;
		}

		break;
	case REGEX_ORACLE_ALT:
		/* The first branch that reaches the end. */
		for (i = 0; i < node->item_count; i++) {
			ends = node_ends(search, node->item[i], start);
			if ((ends & wanted) != 0) {
				resolve(search, node->item[i], start, end);
				break;
			}
		}

		break;
	case REGEX_ORACLE_GROUP:
		search->match->start[node->group] = start;
		search->match->end[node->group] = end;
		resolve(search, node->item[0], start, end);
		break;
	case REGEX_ORACLE_REPEAT:
		resolve_rounds(search, node, start, end);
		break;
	default:
		/* A character or an assertion has no parts. */
		break;
	}
}

/* Chooses the rounds of a repetition that matches from start to end. */
static void
resolve_rounds(
	struct search *search,
	const struct regex_oracle_node *node,
	int start,
	int end)
{
	unsigned long ends;
	unsigned long rest;
	int item;
	int low;
	int high;
	int count;
	int choice;

	/* Each round takes the longest string from which the rounds left reach the end. */
	item = node->item[0];
	for (count = 0; node->high < 0 || count < node->high; count++) {
		low = node->low - count - 1;
		if (low < 0)
			low = 0;
		high = -1;
		if (node->high >= 0)
			high = node->high - count - 1;

		ends = node_ends(search, item, start);
		for (choice = search->length; choice > start; choice--) {
			if ((ends & (1UL << choice)) == 0)
				continue;

			rest = round_ends(search, item, low, high, choice);
			if ((rest & (1UL << end)) != 0)
				break;
		}

		/* Stops at the end, where no round takes anything more.  Before it, an assertion can need an empty round. */
		if (choice == start && start == end)
			break;

		resolve(search, item, start, choice);
		start = choice;
	}

	/* An empty round is the only one, or one the minimum needs. */
	if (count > 0 && count >= node->low)
		return;
	if (node->high == 0)
		return;

	ends = node_ends(search, item, start);
	if ((ends & (1UL << start)) != 0)
		resolve(search, item, start, start);
}
