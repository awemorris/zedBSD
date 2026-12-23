/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * An oracle of the POSIX rule for the positions of subexpressions: a small
 * model of extended regular expressions that finds the match by trying every
 * end, straight from the text of XBD 9.1 and of regexec.  It shares nothing
 * with a matcher and knows nothing about one, so it can judge any.
 *
 * A pattern is built from nodes (at random, with regex_oracle_random), written
 * out as an extended regular expression, and matched against a short subject.
 */

#ifndef TESTS_LIBC_REGEX_ORACLE_H
#define TESTS_LIBC_REGEX_ORACLE_H

/* The most nodes of a pattern, items of a node, subexpressions, and characters of a subject. */
#define REGEX_ORACLE_NODES 256
#define REGEX_ORACLE_ITEMS 3
#define REGEX_ORACLE_GROUPS 6
#define REGEX_ORACLE_LENGTH 30

/* What one node matches. */
enum regex_oracle_kind {
	REGEX_ORACLE_CHAR,	/* the character */
	REGEX_ORACLE_ANY,	/* any one character */
	REGEX_ORACLE_START,	/* the start of the subject, with no character */
	REGEX_ORACLE_END,	/* the end of the subject, with no character */
	REGEX_ORACLE_CAT,	/* its items one after another */
	REGEX_ORACLE_ALT,	/* one of its items */
	REGEX_ORACLE_GROUP,	/* its item, a subexpression */
	REGEX_ORACLE_REPEAT	/* its item, low to high times */
};

/* One node of a pattern. */
struct regex_oracle_node {
	enum regex_oracle_kind kind;

	/* The character of CHAR. */
	char character;

	/* The number of a GROUP, from 1. */
	int group;

	/* The bounds of a REPEAT; high is -1 for no bound. */
	int low;
	int high;

	/* The items, as numbers of nodes. */
	int item[REGEX_ORACLE_ITEMS];
	int item_count;
};

/* A pattern: its nodes, of which root is the whole. */
struct regex_oracle_pattern {
	struct regex_oracle_node node[REGEX_ORACLE_NODES];
	int node_count;
	int root;
	int group_count;
};

/* A match: the positions of the whole (0) and of each subexpression, or -1. */
struct regex_oracle_match {
	int start[REGEX_ORACLE_GROUPS + 1];
	int end[REGEX_ORACLE_GROUPS + 1];
};

/* Makes a pattern at random from *state (not 0), nested up to depth deep. */
void regex_oracle_random(struct regex_oracle_pattern *pattern, unsigned long *state, int depth);

/* Writes the pattern as an extended regular expression.  Returns 0, or -1 when size bytes are too few. */
int regex_oracle_write(const struct regex_oracle_pattern *pattern, char *text, unsigned long size);

/* Finds the match in a subject of at most REGEX_ORACLE_LENGTH characters.  Returns 1 and fills match, or 0 when there is none. */
int regex_oracle_match(const struct regex_oracle_pattern *pattern, const char *subject, struct regex_oracle_match *match);

/* Tells whether the pattern can match exactly from start to end of a subject, be it the best match or not. */
int regex_oracle_possible(const struct regex_oracle_pattern *pattern, const char *subject, int start, int end);

/* Reports the next random number of *state, 0 to 32767. */
int regex_oracle_number(unsigned long *state);

#endif
