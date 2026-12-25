/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parser of basic and extended regular expressions.
 *
 * It reads the pattern from left to right by recursive descent: an
 * alternation of branches, a branch of pieces, a piece made of an atom and
 * the repetitions after it.  The position always points at the first byte of
 * a character, so a byte below 0x80 there is that ASCII character and is
 * compared as it is; any other character is read with __zed_rx_decode.
 *
 * Later work on the tree recurses over it, so its depth is limited: the
 * groups and the repetitions that lie one inside another may not be more than
 * ZED_RX_NEST_MAX together.  Each parse function says how many such levels
 * what it read holds (its nesting).
 */

#include "src/libc/regex/rx-parse.h"

#include "src/libc/locale-collate.h"

#include <stdlib.h>
#include <string.h>
#include <wctype.h>

/* The largest count of an interval expression (RE_DUP_MAX). */
#define INTERVAL_COUNT_MAX 255

/* The highest group a back reference can name (one digit). */
#define BACKREF_GROUP_MAX 9U

/* The most hexadecimal digits of \x{...}, and the largest value they may give. */
#define HEX_DIGITS_MAX 8
#define HEX_VALUE_MAX 0x10ffffUL

/* Where the parser stands in a branch, which decides what '^' and '*' mean in a BRE. */
enum parse_context {
	CONTEXT_START,          /* the start of the pattern, of a group or of an alternative */
	CONTEXT_AFTER_ANCHOR,   /* right after the '^' that anchors such a start */
	CONTEXT_INSIDE          /* after any other piece */
};

/* What one item of a bracket expression is. */
enum item_kind {
	ITEM_CHARACTER,         /* one character, which may begin or end a range */
	ITEM_ELEMENT,           /* a collating element of several characters */
	ITEM_EQUIVALENCE,       /* the equivalence class of one character */
	ITEM_CLASS              /* a character class */
};

/* The state of one parse, which lives while __zed_rx_parse runs. */
struct parser {
	struct zed_rx_tree *tree;

	/* The next byte to read, and the NUL that ends the pattern. */
	const char *at;
	const char *limit;

	/* What cflags asks for. */
	int extended;
	int icase;
	int newline;
	int minimal_default;

	/* How many groups are open around the position. */
	size_t depth;

	/* How many groups have been opened, and which of 1 .. 9 are closed (bit n). */
	size_t group_count;
	unsigned closed;
};

/* One item of a bracket expression, as it was read. */
struct bracket_item {
	enum item_kind kind;

	/* ITEM_CHARACTER, ITEM_EQUIVALENCE: the character. */
	zed_rx_code code;

	/* ITEM_CLASS: the class. */
	wctype_t klass;
};

/* What a bracket expression has listed so far; it lives while the list is read. */
struct bracket {
	/* The characters that match alone. */
	struct zed_rx_set set;

	/* The elements a matching list keeps: one CAT, or an ALT of several; NULL when none. */
	struct zed_rx_node *elements;
	size_t element_count;

	/* How many elements the list names, also those of a non-matching list. */
	size_t element_total;

	/* The characters of the collating name read last. */
	uint32_t sequence[ZED_COLLATE_ELEMENT_CHARS_MAX];
	size_t sequence_length;

	/* Whether the list begins with '^'. */
	int negated;
};

static int parse_alternation(struct parser *p, struct zed_rx_node **node, size_t *nesting);
static int parse_branch(struct parser *p, struct zed_rx_node **node, size_t *nesting);
static int parse_piece(struct parser *p, enum parse_context *context, struct zed_rx_node **node, size_t *nesting);
static int parse_repetitions(struct parser *p, struct zed_rx_node **node, size_t *nesting);
static int read_operator(struct parser *p, int *found, int *minimum, int *maximum);
static int parse_interval(struct parser *p, int *minimum, int *maximum);
static int parse_count(struct parser *p, int *count);
static int parse_atom(struct parser *p, enum parse_context context, struct zed_rx_node **node, size_t *nesting);
static int parse_group(struct parser *p, struct zed_rx_node **node, size_t *nesting);
static int parse_bracket(struct parser *p, struct zed_rx_node **node);
static int parse_list(struct parser *p, struct bracket *bracket);
static int parse_term(struct parser *p, struct bracket *bracket);
static int parse_item(struct parser *p, struct bracket *bracket, struct bracket_item *item);
static int parse_named(struct parser *p, struct bracket *bracket, struct bracket_item *item);
static const char *find_closer(const struct parser *p, const char *name, char mark);
static int read_class(const char *name, size_t length, wctype_t *klass);
static int add_item(struct parser *p, struct bracket *bracket, const struct bracket_item *item);
static int add_equivalence(struct zed_rx_set *set, zed_rx_code code);
static int add_element(struct parser *p, struct bracket *bracket);
static int make_bracket_node(struct parser *p, struct bracket *bracket, struct zed_rx_node **node);
static int parse_escape(struct parser *p, struct zed_rx_node **node);
static int parse_hex(struct parser *p, struct zed_rx_node **node);
static int parse_literal(struct parser *p, struct zed_rx_node **node);
static int make_node(struct parser *p, enum zed_rx_kind kind, size_t value, struct zed_rx_node **node);
static int make_char(struct parser *p, zed_rx_code code, struct zed_rx_node **node);
static int make_class(struct parser *p, const char *name, int underscore, int negated, struct zed_rx_node **node);
static int join_node(struct parser *p, enum zed_rx_kind kind, struct zed_rx_node **joined, size_t *count, struct zed_rx_node *item);
static int branch_ends(const struct parser *p);
static int dollar_anchors(const struct parser *p);
static int is_digit(char byte);
static int hex_value(char byte);

/*
 * Parses a pattern into an empty tree and sets its root and group count.
 *
 * Returns REG_OK, or the error value of regcomp for the first fault met from
 * the left.  What was made stays in the tree, which the caller frees.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.5.2 (RE and Bracket Expression
 * Grammar) and XBD 9.5.3 (ERE Grammar).
 */
int
__zed_rx_parse(
	struct zed_rx_tree *tree,
	const char *pattern)
{
	struct parser parser;
	struct zed_rx_node *root;
	size_t length;
	size_t nesting;
	int status;

	/* Finds where the pattern ends, so no character is read past its NUL. */
	length = strlen(pattern);

	/* Starts at the beginning of the pattern with no group open or closed. */
	parser.tree = tree;
	parser.at = pattern;
	parser.limit = pattern + length;
	parser.depth = 0;
	parser.group_count = 0;
	parser.closed = 0;

	/* Chooses between the extended and the basic syntax. */
	parser.extended = 0;
	if ((tree->cflags & REG_EXTENDED) != 0)
		parser.extended = 1;

	/* Notes whether case is ignored. */
	parser.icase = 0;
	if ((tree->cflags & REG_ICASE) != 0)
		parser.icase = 1;

	/* Notes whether a newline ends a line. */
	parser.newline = 0;
	if ((tree->cflags & REG_NEWLINE) != 0)
		parser.newline = 1;

	/* Makes repetitions prefer the shorter match under REG_MINIMAL, which applies to extended expressions only. */
	parser.minimal_default = 0;
	if (parser.extended != 0 && (tree->cflags & REG_MINIMAL) != 0)
		parser.minimal_default = 1;

	/* Reads the whole expression. */
	status = parse_alternation(&parser, &root, &nesting);
	if (status != REG_OK)
		return status;

	/* Only a \) with no group open stops the reading before the end. */
	if (parser.at != parser.limit)
		return REG_EPAREN;

	/* Hands the expression to the tree. */
	tree->root = root;
	tree->group_count = parser.group_count;

	/* Succeeded: the tree holds the whole pattern. */
	return REG_OK;
}

/*
 * Reads the alternatives of an expression or of a group.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.4.7 (ERE Alternation); in a BRE
 * "\|" is read the same way, as XBD 9.3.2 (BRE Ordinary Characters) allows.
 */
static int
parse_alternation(
	struct parser *p,
	struct zed_rx_node **node,
	size_t *nesting)
{
	struct zed_rx_node *joined;
	struct zed_rx_node *branch;
	size_t count;
	size_t deepest;
	size_t branch_nesting;
	int status;

	/* Reads branch after branch while a separator follows. */
	joined = NULL;
	count = 0;
	deepest = 0;
	for (;;) {
		/* Reads one alternative. */
		status = parse_branch(p, &branch, &branch_nesting);
		if (status != REG_OK)
			return status;

		/* The alternatives are as deeply nested as the deepest of them. */
		if (branch_nesting > deepest)
			deepest = branch_nesting;

		/* Adds it to the alternatives read so far. */
		status = join_node(p, ZED_RX_ALT, &joined, &count, branch);
		if (status != REG_OK)
			return status;

		/* An extended expression separates alternatives with '|'. */
		if (p->extended != 0 && *p->at == '|') {
			p->at++;
			continue;
		}

		/* A basic expression separates them with "\|". */
		if (p->extended == 0 && p->at[0] == '\\' && p->at[1] == '|') {
			p->at += 2;
			continue;
		}

		/* No separator follows, so the alternatives are over. */
		break;
	}

	/* Gives the caller what was read. */
	*node = joined;
	*nesting = deepest;

	/* Succeeded: one branch, or an ALT of several. */
	return REG_OK;
}

/*
 * Reads the pieces of one branch.
 */
static int
parse_branch(
	struct parser *p,
	struct zed_rx_node **node,
	size_t *nesting)
{
	enum parse_context context;
	struct zed_rx_node *joined;
	struct zed_rx_node *piece;
	size_t count;
	size_t deepest;
	size_t piece_nesting;
	int ends;
	int status;

	/* Reads piece after piece until the branch ends. */
	context = CONTEXT_START;
	joined = NULL;
	count = 0;
	deepest = 0;
	for (;;) {
		/* Stops where the branch ends. */
		ends = branch_ends(p);
		if (ends != 0)
			break;

		/* Reads one piece, which also tells where the next one stands. */
		status = parse_piece(p, &context, &piece, &piece_nesting);
		if (status != REG_OK)
			return status;

		/* The branch is as deeply nested as the deepest of its pieces. */
		if (piece_nesting > deepest)
			deepest = piece_nesting;

		/* Adds it to the pieces read so far. */
		status = join_node(p, ZED_RX_CAT, &joined, &count, piece);
		if (status != REG_OK)
			return status;
	}

	/* A branch with no piece matches the empty string. */
	if (count == 0) {
		status = make_node(p, ZED_RX_EMPTY, 0, &joined);
		if (status != REG_OK)
			return status;
	}

	/* Gives the caller what was read. */
	*node = joined;
	*nesting = deepest;

	/* Succeeded: an EMPTY, one piece, or a CAT of several. */
	return REG_OK;
}

/*
 * Reads an atom and the repetitions that follow it, and says where the next
 * piece stands.
 */
static int
parse_piece(
	struct parser *p,
	enum parse_context *context,
	struct zed_rx_node **node,
	size_t *nesting)
{
	struct zed_rx_node *atom;
	int anchors;
	int status;

	/* Notes a '^' that anchors the start of a basic expression before it is read. */
	anchors = 0;
	if (p->extended == 0 && *context == CONTEXT_START && *p->at == '^')
		anchors = 1;

	/* Reads the atom. */
	status = parse_atom(p, *context, &atom, nesting);
	if (status != REG_OK)
		return status;

	/*
	 * Procedure referenced: POSIX.1-2024 XBD 9.3.3 (BRE Special Characters):
	 * an asterisk right after the leading circumflex of a BRE is ordinary,
	 * so no repetition is read after that anchor.
	 */
	if (anchors != 0) {
		*context = CONTEXT_AFTER_ANCHOR;
		*node = atom;
		return REG_OK;
	}

	/* Applies the repetitions that follow it. */
	status = parse_repetitions(p, &atom, nesting);
	if (status != REG_OK)
		return status;

	/* Whatever comes next is inside the branch. */
	*context = CONTEXT_INSIDE;
	*node = atom;

	/* Succeeded: the piece is read. */
	return REG_OK;
}

/*
 * Applies the repetitions that follow an atom, each to the result of the one
 * before it.  Each adds one level to the nesting of the atom.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.3.6 (BREs Matching Multiple
 * Characters), XBD 9.4.6 (EREs Matching Multiple Characters, with the
 * repetition modifier '?') and XSH regcomp (REG_MINIMAL).
 */
static int
parse_repetitions(
	struct parser *p,
	struct zed_rx_node **node,
	size_t *nesting)
{
	struct zed_rx_node *repeated;
	int found;
	int minimum;
	int maximum;
	int minimal;
	int status;

	/* Reads one operator after another while they follow. */
	for (;;) {
		/* Reads the next operator. */
		status = read_operator(p, &found, &minimum, &maximum);
		if (status != REG_OK)
			return status;

		/* Stops at what is not one. */
		if (found == 0)
			break;

		/* The open groups and the levels inside the repeated node may not pass the limit together. */
		*nesting += 1;
		if (p->depth + *nesting > ZED_RX_NEST_MAX)
			return REG_ESPACE;

		/* In an extended expression a '?' right after the operator turns the preference round. */
		minimal = p->minimal_default;
		if (p->extended != 0 && *p->at == '?') {
			p->at++;
			minimal = 1;
			if (p->minimal_default != 0)
				minimal = 0;
		}

		/* Writes the repetition out in the tree; NULL means the node limit or no memory. */
		repeated = __zed_rx_repeat(p->tree, *node, minimum, maximum, minimal);
		if (repeated == NULL)
			return REG_ESPACE;

		/* The repeated node takes the place of the atom. */
		*node = repeated;
	}

	/* Succeeded: every operator is applied. */
	return REG_OK;
}

/*
 * Reads one repetition operator if one stands at the position: stores whether
 * one did, and the counts it means (a maximum of -1 is no limit).
 */
static int
read_operator(
	struct parser *p,
	int *found,
	int *minimum,
	int *maximum)
{
	char byte;
	int status;

	/* Starts with no operator found and no limit. */
	*found = 0;
	*minimum = 0;
	*maximum = -1;

	/* The asterisk repeats in both kinds of expression. */
	if (*p->at == '*') {
		p->at++;
		*found = 1;
		return REG_OK;
	}

	/* A basic expression writes the other operators after a backslash; an extended one writes them bare. */
	if (p->extended != 0) {
		/* Takes the bare operator, if it is one. */
		byte = p->at[0];
		if (byte != '+' && byte != '?' && byte != '{')
			return REG_OK;

		/* Passes over it. */
		p->at++;
	} else {
		/* Only a backslash starts an operator here. */
		if (p->at[0] != '\\')
			return REG_OK;

		/* Takes the character after it, if it names an operator. */
		byte = p->at[1];
		if (byte != '+' && byte != '?' && byte != '{')
			return REG_OK;

		/* Passes over both. */
		p->at += 2;
	}

	/* One or more times. */
	if (byte == '+') {
		*minimum = 1;
		*found = 1;
		return REG_OK;
	}

	/* No time or one. */
	if (byte == '?') {
		*maximum = 1;
		*found = 1;
		return REG_OK;
	}

	/* The brace opens an interval expression. */
	status = parse_interval(p, minimum, maximum);
	if (status != REG_OK)
		return status;

	/* The interval is the operator found. */
	*found = 1;

	/* Succeeded: an interval was read. */
	return REG_OK;
}

/*
 * Reads the rest of an interval expression after its opening brace: "m}",
 * "m,}" or "m,n}" (with "\}" in a basic expression).
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.3.6 and XBD 9.4.6 (the counts of
 * an interval expression) and XSH regcomp (REG_BADBR, REG_EBRACE).
 */
static int
parse_interval(
	struct parser *p,
	int *minimum,
	int *maximum)
{
	int low;
	int high;
	int digit;
	int status;

	/* Reads the least count, which must be there. */
	status = parse_count(p, &low);
	if (status != REG_OK)
		return status;

	/* Without a comma the count is exact; with one, a second count is a limit. */
	high = low;
	if (*p->at == ',') {
		p->at++;
		high = -1;

		/* Looks for the second count, which may be left out. */
		digit = is_digit(*p->at);
		if (digit != 0) {
			status = parse_count(p, &high);
			if (status != REG_OK)
				return status;

			/* The counts may not be in the wrong order. */
			if (low > high)
				return REG_BADBR;
		}
	}

	/* A pattern that ends before the closing brace is unbalanced. */
	if (p->at == p->limit)
		return REG_EBRACE;

	/* Reads the closing brace, "}" or in a basic expression "\}". */
	if (p->extended != 0) {
		/* Anything else between the braces is invalid. */
		if (*p->at != '}')
			return REG_BADBR;

		/* Passes over the brace. */
		p->at++;
	} else {
		/* A lone backslash at the end leaves the brace missing. */
		if (p->at[0] == '\\' && p->at[1] == '\0')
			return REG_EBRACE;

		/* Anything else between the braces is invalid. */
		if (p->at[0] != '\\' || p->at[1] != '}')
			return REG_BADBR;

		/* Passes over the backslash and the brace. */
		p->at += 2;
	}

	/* Gives the caller the counts. */
	*minimum = low;
	*maximum = high;

	/* Succeeded: the interval is read. */
	return REG_OK;
}

/*
 * Reads a decimal count of an interval, which may not be above RE_DUP_MAX.
 */
static int
parse_count(
	struct parser *p,
	int *count)
{
	int value;
	int digit;

	/* A count starts with a digit. */
	digit = is_digit(*p->at);
	if (digit == 0) {
		/* A pattern that ends here lacks its brace. */
		if (p->at == p->limit)
			return REG_EBRACE;

		/* Something that is no number stands there. */
		return REG_BADBR;
	}

	/* Takes in the digits, refusing as soon as the value passes the limit. */
	value = 0;
	for (;;) {
		/* Stops after the last digit. */
		digit = is_digit(*p->at);
		if (digit == 0)
			break;

		/* Adds the digit, which may take the value past the limit. */
		value = value * 10 + (*p->at - '0');
		if (value > INTERVAL_COUNT_MAX)
			return REG_BADBR;

		/* Passes over the digit. */
		p->at++;
	}

	/* Gives the caller the count. */
	*count = value;

	/* Succeeded: the count is read. */
	return REG_OK;
}

/*
 * Reads one atom: a character, a period, a bracket expression, a group, an
 * anchor or an escape.  Only a group has a nesting above 0.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.3.3 (BRE Special Characters),
 * 9.3.4 (Periods in BREs), 9.3.8 (BRE Expression Anchoring), 9.4.3 (ERE
 * Special Characters), 9.4.4 (Periods in EREs) and 9.4.9 (ERE Expression
 * Anchoring).
 */
static int
parse_atom(
	struct parser *p,
	enum parse_context context,
	struct zed_rx_node **node,
	size_t *nesting)
{
	int anchors;
	int status;
	char byte;
	char next;

	/* Starts with no level inside; a group says otherwise. */
	*nesting = 0;

	/* Looks at the byte that begins the atom. */
	byte = p->at[0];

	/* Reads the characters that only an extended expression treats specially. */
	if (p->extended != 0) {
		/* Sorts out the operators of an extended expression. */
		switch (byte) {
		case '$':
			/* The end of a line. */
			p->at++;
			status = make_node(p, ZED_RX_ASSERT, ZED_RX_AT_LINE_END, node);
			return status;
		case '(':
			/* A group. */
			p->at++;
			status = parse_group(p, node, nesting);
			return status;
		case '*':
		case '+':
		case '?':
			/* A repetition with nothing before it to repeat. */
			return REG_BADRPT;
		case '^':
			/* The start of a line. */
			p->at++;
			status = make_node(p, ZED_RX_ASSERT, ZED_RX_AT_LINE_START, node);
			return status;
		case '{':
			/* An interval with nothing before it to repeat. */
			return REG_BADRPT;
		default:
			break;
		}
	}

	/* A circumflex anchors a basic expression only where a branch starts. */
	if (p->extended == 0 && byte == '^' && context == CONTEXT_START) {
		p->at++;
		status = make_node(p, ZED_RX_ASSERT, ZED_RX_AT_LINE_START, node);
		return status;
	}

	/* A dollar sign anchors a basic expression only where a branch ends. */
	if (p->extended == 0 && byte == '$') {
		anchors = dollar_anchors(p);
		if (anchors != 0) {
			p->at++;
			status = make_node(p, ZED_RX_ASSERT, ZED_RX_AT_LINE_END, node);
			return status;
		}
	}

	/* A basic expression opens a group and writes repetitions after a backslash. */
	if (p->extended == 0 && byte == '\\') {
		/* A group opens with "\(". */
		next = p->at[1];
		if (next == '(') {
			p->at += 2;
			status = parse_group(p, node, nesting);
			return status;
		}

		/* A repetition with nothing before it to repeat. */
		if (next == '+' || next == '?' || next == '{')
			return REG_BADRPT;
	}

	/* A period matches any character. */
	if (byte == '.') {
		p->at++;
		status = make_node(p, ZED_RX_ANY, 0, node);
		if (status != REG_OK)
			return status;

		/* Keeps the newline out under REG_NEWLINE. */
		if (p->newline != 0)
			(*node)->flags |= ZED_RX_NODE_NO_NEWLINE;

		/* Succeeded: the period is read. */
		return REG_OK;
	}

	/* A bracket expression. */
	if (byte == '[') {
		p->at++;
		status = parse_bracket(p, node);
		return status;
	}

	/* An escape. */
	if (byte == '\\') {
		p->at++;
		status = parse_escape(p, node);
		return status;
	}

	/* Anything else is an ordinary character. */
	status = parse_literal(p, node);
	if (status != REG_OK)
		return status;

	/* Succeeded: the atom is read. */
	return REG_OK;
}

/*
 * Reads a group after its opening parenthesis, up to and including its
 * closing one.  Its nesting is one level more than that of what it holds.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.3.6 (BREs Matching Multiple
 * Characters: a subexpression is numbered by its opening parenthesis) and
 * XBD 9.4.6 (EREs Matching Multiple Characters).
 */
static int
parse_group(
	struct parser *p,
	struct zed_rx_node **node,
	size_t *nesting)
{
	struct zed_rx_node *body;
	struct zed_rx_node *group;
	size_t number;
	size_t body_nesting;
	int status;

	/* Limits how deeply groups nest, which is also how deeply the parser recurses. */
	if (p->depth >= ZED_RX_NEST_MAX)
		return REG_ESPACE;

	/* Numbers the group in the order of the opening parentheses. */
	p->group_count++;
	number = p->group_count;

	/* Reads what the group holds. */
	p->depth++;
	status = parse_alternation(p, &body, &body_nesting);
	p->depth--;
	if (status != REG_OK)
		return status;

	/* The group must be closed. */
	if (p->extended != 0) {
		/* By a right parenthesis. */
		if (*p->at != ')')
			return REG_EPAREN;

		/* Passes over it. */
		p->at++;
	} else {
		/* By "\)". */
		if (p->at[0] != '\\' || p->at[1] != ')')
			return REG_EPAREN;

		/* Passes over both. */
		p->at += 2;
	}

	/* A back reference may name the group from here on. */
	if (number <= BACKREF_GROUP_MAX)
		p->closed |= 1U << number;

	/* Puts the body under a GROUP node with its number. */
	status = make_node(p, ZED_RX_GROUP, number, &group);
	if (status != REG_OK)
		return status;

	status = __zed_rx_node_add_child(group, body);
	if (status != REG_OK)
		return status;

	/* Gives the caller the group. */
	*node = group;
	*nesting = body_nesting + 1;

	/* Succeeded: the group is read. */
	return REG_OK;
}

/*
 * Reads a bracket expression after its opening bracket, up to and including
 * its closing one.  The characters that match alone go into a set.  Each
 * collating element of several characters in a matching list is one more
 * alternative, its characters one after another; a non-matching list matches
 * one character, so it leaves the elements out.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.3.5 (RE Bracket Expression) and
 * XSH regcomp (REG_NEWLINE: a newline is not matched by a non-matching list;
 * REG_ICASE).
 */
static int
parse_bracket(
	struct parser *p,
	struct zed_rx_node **node)
{
	struct bracket *bracket;
	unsigned flags;
	int negated;
	int status;

	/* A circumflex right after the bracket makes the list non-matching. */
	negated = 0;
	if (*p->at == '^') {
		p->at++;
		negated = 1;
	}

	/* A non-matching list does not match a newline under REG_NEWLINE. */
	flags = 0;
	if (negated != 0) {
		flags |= ZED_RX_SET_NEGATED;
		if (p->newline != 0)
			flags |= ZED_RX_SET_NO_NEWLINE;
	}

	/* Case is ignored when asked. */
	if (p->icase != 0)
		flags |= ZED_RX_SET_ICASE;

	/* The state is not on the stack, which every level of a deep pattern would pay for. */
	bracket = malloc(sizeof *bracket);
	if (bracket == NULL)
		return REG_ESPACE;

	/* Starts with nothing listed. */
	__zed_rx_set_init(&bracket->set, flags);
	bracket->elements = NULL;
	bracket->element_count = 0;
	bracket->element_total = 0;
	bracket->sequence_length = 0;
	bracket->negated = negated;

	/* Reads the list and makes what it matches. */
	status = parse_list(p, bracket);
	if (status == REG_OK)
		status = make_bracket_node(p, bracket, node);

	/* The tree has taken the set when it succeeded; what is left is freed. */
	__zed_rx_set_free(&bracket->set);
	free(bracket);

	/* Reports why the bracket expression could not be read. */
	if (status != REG_OK)
		return status;

	/* Succeeded: node holds what the bracket expression matches. */
	return REG_OK;
}

/*
 * Reads the items of a list and the ']' that closes it.  A ']' that is the
 * first item is an ordinary character.  A '-' is ordinary when it is the
 * first item or stands right before the closing ']'; anywhere else an item
 * may begin with it only as the start of the range "--x".
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.3.5.
 */
static int
parse_list(
	struct parser *p,
	struct bracket *bracket)
{
	int first;
	int status;

	/* Reads item after item until the closing bracket. */
	first = 1;
	for (;;) {
		/* A list that runs to the end of the pattern is not closed. */
		if (p->at == p->limit)
			return REG_EBRACK;

		/* A ']' after the first item closes the list. */
		if (*p->at == ']' && first == 0)
			break;

		/* A '-' inside the list that is not before the ']' must begin "--x". */
		if (*p->at == '-' &&
		    first == 0 &&
		    p->at[1] != ']') {
			if (p->at[1] != '-' || p->at[2] == ']')
				return REG_ERANGE;
		}

		/* Reads one character, range, class or element. */
		status = parse_term(p, bracket);
		if (status != REG_OK)
			return status;

		/* The items after it are no longer the first. */
		first = 0;
	}

	/* Passes over the closing bracket. */
	p->at++;

	/* Succeeded: the whole list is read. */
	return REG_OK;
}

/*
 * Reads one term of a list: a range, or one item by itself.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.3.5 (a range expression begins and
 * ends with a character or a collating symbol, and a hyphen last in the list
 * is itself).  The order of a range is that of the code points.
 */
static int
parse_term(
	struct parser *p,
	struct bracket *bracket)
{
	struct bracket_item item;
	struct bracket_item end;
	int status;

	/* Reads the first item of the term. */
	status = parse_item(p, bracket, &item);
	if (status != REG_OK)
		return status;

	/* A '-' that is not before the ']' makes a character the start of a range. */
	if (item.kind == ITEM_CHARACTER &&
	    p->at[0] == '-' &&
	    p->at[1] != ']') {
		p->at++;

		/* Reads the end of the range. */
		status = parse_item(p, bracket, &end);
		if (status != REG_OK)
			return status;

		/* Only a character ends a range, and a range does not run backward. */
		if (end.kind != ITEM_CHARACTER || end.code < item.code)
			return REG_ERANGE;

		/* Adds every code from the start to the end. */
		status = __zed_rx_set_add_range(&bracket->set, item.code, end.code);
		if (status != REG_OK)
			return status;

		/* Succeeded: the range is listed. */
		return REG_OK;
	}

	/* The item stands by itself. */
	status = add_item(p, bracket, &item);
	if (status != REG_OK)
		return status;

	/* Succeeded: the item is listed. */
	return REG_OK;
}

/*
 * Reads one item of a list: a character, or a collating symbol, equivalence
 * class or character class.  A '[' that does not begin one of those is an
 * ordinary character.
 */
static int
parse_item(
	struct parser *p,
	struct bracket *bracket,
	struct bracket_item *item)
{
	size_t length;
	char mark;
	int status;

	/* Starts as a character with nothing read. */
	item->kind = ITEM_CHARACTER;
	item->code = 0;
	item->klass = (wctype_t)0;

	/* The list is not closed when the pattern ends here. */
	if (p->at == p->limit)
		return REG_EBRACK;

	/* "[.", "[=" and "[:" begin a named item. */
	if (p->at[0] == '[') {
		mark = p->at[1];
		if (mark == '.' ||
		    mark == '=' ||
		    mark == ':') {
			status = parse_named(p, bracket, item);
			return status;
		}
	}

	/* Reads one character, which may take several bytes. */
	length = __zed_rx_decode(p->at, (size_t)(p->limit - p->at), &item->code);

	/* A byte that begins no character makes the pattern invalid. */
	if (item->code > ZED_RX_CHAR_MAX)
		return REG_BADPAT;

	/* Passes over the character. */
	p->at += length;

	/* Succeeded: the item is the character. */
	return REG_OK;
}

/*
 * Reads a collating symbol "[.name.]", an equivalence class "[=name=]" or a
 * character class "[:name:]" and says what item it is.  A name that is a
 * collating element of several characters is left in the bracket's sequence.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.3.5.
 */
static int
parse_named(
	struct parser *p,
	struct bracket *bracket,
	struct bracket_item *item)
{
	const char *name;
	const char *close;
	char mark;
	int status;

	/* The mark after the '[' tells which of the three it is. */
	mark = p->at[1];
	name = p->at + 2;

	/* Finds where the name ends. */
	close = find_closer(p, name, mark);
	if (close == NULL)
		return REG_EBRACK;

	/* Passes over the name and its closing mark and bracket. */
	p->at = close + 2;

	/* A character class is known to the locale by its name. */
	if (mark == ':') {
		item->kind = ITEM_CLASS;
		status = read_class(name, (size_t)(close - name), &item->klass);
		return status;
	}

	/* The locale says which characters a collating name stands for. */
	status = __zed_collate_symbol(NULL, name, (size_t)(close - name), bracket->sequence, &bracket->sequence_length);
	if (status < 0)
		return REG_ECOLLATE;

	/* A name of several characters is a collating element of the locale. */
	if (bracket->sequence_length > 1) {
		item->kind = ITEM_ELEMENT;
		return REG_OK;
	}

	/* A name of one character stands for it, or for its equivalence class. */
	item->code = bracket->sequence[0];
	if (mark == '=')
		item->kind = ITEM_EQUIVALENCE;

	/* Succeeded: the named item is read. */
	return REG_OK;
}

/*
 * Finds the mark and ']' that close a name which begins at name, or returns
 * NULL when the pattern has none.  A collating name has at least one
 * character, so "." and "]" can be names; a class name is looked for from its
 * start.
 */
static const char *
find_closer(
	const struct parser *p,
	const char *name,
	char mark)
{
	const char *at;
	zed_rx_code code;

	/* Passes over the first character of a collating name. */
	at = name;
	if (mark != ':' && at < p->limit)
		at += __zed_rx_decode(at, (size_t)(p->limit - at), &code);

	/* Looks for the closing pair one character at a time. */
	while (at < p->limit) {
		/* The pair closes the name. */
		if (at[0] == mark && at[1] == ']')
			return at;

		/* Steps over one character, which may take several bytes. */
		at += __zed_rx_decode(at, (size_t)(p->limit - at), &code);
	}

	/* The name is not closed. */
	return NULL;
}

/*
 * Finds the character class a name of length bytes stands for.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.3.5 (character class expressions).
 */
static int
read_class(
	const char *name,
	size_t length,
	wctype_t *klass)
{
	char copy[ZED_RX_CLASS_NAME_MAX + 1];

	/* No class has a longer name. */
	if (length > ZED_RX_CLASS_NAME_MAX)
		return REG_ECTYPE;

	/* Asks the locale for the class of the name. */
	memcpy(copy, name, length);
	copy[length] = '\0';
	*klass = wctype(copy);
	if (*klass == (wctype_t)0)
		return REG_ECTYPE;

	/* Succeeded: the class is found. */
	return REG_OK;
}

/*
 * Lists an item that stands by itself.
 */
static int
add_item(
	struct parser *p,
	struct bracket *bracket,
	const struct bracket_item *item)
{
	int status;

	/* A character class goes into the set as it is. */
	if (item->kind == ITEM_CLASS) {
		status = __zed_rx_set_add_class(&bracket->set, item->klass);
		return status;
	}

	/* An equivalence class goes in character by character. */
	if (item->kind == ITEM_EQUIVALENCE) {
		status = add_equivalence(&bracket->set, item->code);
		return status;
	}

	/* A collating element is matched as a whole. */
	if (item->kind == ITEM_ELEMENT) {
		status = add_element(p, bracket);
		return status;
	}

	/* A character is a range of itself. */
	status = __zed_rx_set_add_range(&bracket->set, item->code, item->code);
	if (status != REG_OK)
		return status;

	/* Succeeded: the character is listed. */
	return REG_OK;
}

/*
 * Adds the characters that have the same first weight as a character; a
 * locale that names none leaves the character by itself.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.3.5 (equivalence class
 * expressions).
 */
static int
add_equivalence(
	struct zed_rx_set *set,
	zed_rx_code code)
{
	uint32_t *member;
	int count;
	int status;
	int i;

	/* The class can be long, so its room is not on the stack of a deep parse. */
	member = malloc(ZED_COLLATE_EQUIV_MAX * sizeof *member);
	if (member == NULL)
		return REG_ESPACE;

	/* Asks the locale for the class. */
	count = __zed_collate_equiv(NULL, code, member, ZED_COLLATE_EQUIV_MAX);
	if (count < 1) {
		member[0] = code;
		count = 1;
	}

	/* Adds each member; the set merges them when it is finished. */
	status = REG_OK;
	for (i = 0; i < count; i++) {
		status = __zed_rx_set_add_range(set, member[i], member[i]);
		if (status != REG_OK)
			break;
	}

	/* Gives the room back. */
	free(member);

	/* Reports why a member could not be added. */
	if (status != REG_OK)
		return status;

	/* Succeeded: the class is in the set. */
	return REG_OK;
}

/*
 * Lists the collating element in the bracket's sequence: a matching list
 * keeps its characters as one more alternative.  Every time the list names an
 * element it counts, and too many are refused.
 */
static int
add_element(
	struct parser *p,
	struct bracket *bracket)
{
	struct zed_rx_node *together;
	struct zed_rx_node *character;
	size_t i;
	int status;

	/* Counts the element against the limit. */
	bracket->element_total++;
	if (bracket->element_total > ZED_RX_ELEMENTS_MAX)
		return REG_ESPACE;

	/* A non-matching list matches one character, so the element is left out. */
	if (bracket->negated != 0)
		return REG_OK;

	/* Makes the node in which the characters follow one another. */
	status = make_node(p, ZED_RX_CAT, 0, &together);
	if (status != REG_OK)
		return status;

	/* Puts each character of the element under it, in order. */
	for (i = 0; i < bracket->sequence_length; i++) {
		/* Makes the character, which ignores case when asked. */
		status = make_char(p, bracket->sequence[i], &character);
		if (status != REG_OK)
			return status;

		/* Puts it after the ones before. */
		status = __zed_rx_node_add_child(together, character);
		if (status != REG_OK)
			return status;
	}

	/* Adds it to the elements the list matches. */
	status = join_node(p, ZED_RX_ALT, &bracket->elements, &bracket->element_count, together);
	if (status != REG_OK)
		return status;

	/* Succeeded: the element is listed. */
	return REG_OK;
}

/*
 * Makes the node of a bracket expression that has been read: the SET of the
 * characters that match alone, the elements, or an ALT with the SET first and
 * the elements after it.
 */
static int
make_bracket_node(
	struct parser *p,
	struct bracket *bracket,
	struct zed_rx_node **node)
{
	struct zed_rx_node *single;
	struct zed_rx_node *list;
	size_t number;
	int status;

	/* Orders the ranges of the finished set. */
	__zed_rx_set_finish(&bracket->set);

	/* A matching list of elements only needs no set. */
	if (bracket->elements != NULL &&
	    bracket->set.range_count == 0 &&
	    bracket->set.class_count == 0) {
		*node = bracket->elements;
		return REG_OK;
	}

	/* Gives the set to the tree, which frees it when this fails. */
	status = __zed_rx_tree_add_set(p->tree, &bracket->set, &number);
	if (status != REG_OK)
		return status;

	/* Makes the node that names the set. */
	status = make_node(p, ZED_RX_SET, number, &single);
	if (status != REG_OK)
		return status;

	/* Without elements the set is the whole expression. */
	if (bracket->elements == NULL) {
		*node = single;
		return REG_OK;
	}

	/* One element is not yet under an ALT, so one is made for the two. */
	if (bracket->element_count == 1) {
		status = make_node(p, ZED_RX_ALT, 0, &list);
		if (status != REG_OK)
			return status;

		/* Puts the set first. */
		status = __zed_rx_node_add_child(list, single);
		if (status != REG_OK)
			return status;

		/* Puts the one element after it. */
		status = __zed_rx_node_add_child(list, bracket->elements);
		if (status != REG_OK)
			return status;
	} else {
		/* The ALT of the elements takes the set as one more child. */
		list = bracket->elements;
		status = __zed_rx_node_add_child(list, single);
		if (status != REG_OK)
			return status;

		/* Moves the set from the end to the front. */
		memmove(&list->child[1], &list->child[0], (list->child_count - 1) * sizeof list->child[0]);
		list->child[0] = single;
	}

	/* Succeeded: the set and the elements are the alternatives. */
	*node = list;
	return REG_OK;
}

/*
 * Reads an escape after its backslash.  The "\(", "\|" and the repetitions of
 * a basic expression are read before this is called.
 */
static int
parse_escape(
	struct parser *p,
	struct zed_rx_node **node)
{
	unsigned group;
	int status;
	char byte;

	/* A backslash may not be the last byte of the pattern. */
	if (p->at == p->limit)
		return REG_EESCAPE;

	/* Looks at the byte after the backslash. */
	byte = *p->at;

	/* A digit from 1 names a group. */
	if (byte >= '1' && byte <= '9') {
		/* Refuses a group that is not closed. */
		group = (unsigned)(byte - '0');
		if ((p->closed & (1U << group)) == 0)
			return REG_ESUBREG;

		/* Passes over the digit and makes the reference. */
		p->at++;
		status = make_node(p, ZED_RX_BACKREF, group, node);
		return status;
	}

	/*
	 * The letters with a meaning of their own, in the order of their codes:
	 * assertions, shorthands for classes, control characters and the
	 * hexadecimal form.
	 */
	switch (byte) {
	case '<':
		p->at++;
		status = make_node(p, ZED_RX_ASSERT, ZED_RX_AT_WORD_START, node);
		return status;
	case '>':
		p->at++;
		status = make_node(p, ZED_RX_ASSERT, ZED_RX_AT_WORD_END, node);
		return status;
	case 'B':
		p->at++;
		status = make_node(p, ZED_RX_ASSERT, ZED_RX_AT_NOT_WORD_EDGE, node);
		return status;
	case 'D':
		p->at++;
		status = make_class(p, "digit", 0, 1, node);
		return status;
	case 'S':
		p->at++;
		status = make_class(p, "space", 0, 1, node);
		return status;
	case 'W':
		p->at++;
		status = make_class(p, "alnum", 1, 1, node);
		return status;
	case 'a':
		p->at++;
		status = make_char(p, 0x07, node);
		return status;
	case 'b':
		p->at++;
		status = make_node(p, ZED_RX_ASSERT, ZED_RX_AT_WORD_EDGE, node);
		return status;
	case 'd':
		p->at++;
		status = make_class(p, "digit", 0, 0, node);
		return status;
	case 'e':
		p->at++;
		status = make_char(p, 0x1b, node);
		return status;
	case 'f':
		p->at++;
		status = make_char(p, '\f', node);
		return status;
	case 'n':
		p->at++;
		status = make_char(p, '\n', node);
		return status;
	case 'r':
		p->at++;
		status = make_char(p, '\r', node);
		return status;
	case 's':
		p->at++;
		status = make_class(p, "space", 0, 0, node);
		return status;
	case 't':
		p->at++;
		status = make_char(p, '\t', node);
		return status;
	case 'w':
		p->at++;
		status = make_class(p, "alnum", 1, 0, node);
		return status;
	case 'x':
		p->at++;
		status = parse_hex(p, node);
		return status;
	default:
		break;
	}

	/* Any other character stands for itself. */
	status = parse_literal(p, node);
	if (status != REG_OK)
		return status;

	/* Succeeded: the escaped character is read. */
	return REG_OK;
}

/*
 * Reads a character given in hexadecimal after "\x": one or two digits, or
 * one to eight digits in braces.  "\x" with no digit is the letter x.
 */
static int
parse_hex(
	struct parser *p,
	struct zed_rx_node **node)
{
	unsigned long value;
	const char *close;
	int digits;
	int digit;
	int status;

	/* Reads the form in braces. */
	if (*p->at == '{') {
		p->at++;

		/* Takes in the digits; past the most the value is not kept, only counted. */
		value = 0;
		digits = 0;
		for (;;) {
			/* Stops after the last digit. */
			digit = hex_value(*p->at);
			if (digit < 0)
				break;

			/* Keeps the digit while the value has room. */
			if (digits < HEX_DIGITS_MAX)
				value = value * 16 + (unsigned long)digit;

			/* Counts it, no further than one past the most. */
			if (digits <= HEX_DIGITS_MAX)
				digits++;

			/* Passes over the digit. */
			p->at++;
		}

		/* Something else than the closing brace stands after the digits. */
		if (*p->at != '}') {
			/* A pattern with no closing brace at all is unbalanced. */
			close = strchr(p->at, '}');
			if (close == NULL)
				return REG_EBRACE;

			/* There is one further on, so what stands before it is invalid. */
			return REG_BADPAT;
		}

		/* Passes over the closing brace. */
		p->at++;

		/* The braces hold one to eight digits that name a character. */
		if (digits == 0 || digits > HEX_DIGITS_MAX || value > HEX_VALUE_MAX)
			return REG_BADPAT;

		/* Makes the character the digits name. */
		status = make_char(p, (zed_rx_code)value, node);
		return status;
	}

	/* With no digit the escape is the letter itself. */
	digit = hex_value(*p->at);
	if (digit < 0) {
		status = make_char(p, (zed_rx_code)'x', node);
		return status;
	}

	/* Takes the one digit. */
	value = (unsigned long)digit;
	p->at++;

	/* Takes a second digit if there is one. */
	digit = hex_value(*p->at);
	if (digit >= 0) {
		value = value * 16 + (unsigned long)digit;
		p->at++;
	}

	/* Makes the character the digits name. */
	status = make_char(p, (zed_rx_code)value, node);
	if (status != REG_OK)
		return status;

	/* Succeeded: the character is read. */
	return REG_OK;
}

/*
 * Reads the character at the position as an ordinary character.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.3.2 (BRE Ordinary Characters) and
 * 9.4.2 (ERE Ordinary Characters).
 */
static int
parse_literal(
	struct parser *p,
	struct zed_rx_node **node)
{
	zed_rx_code code;
	size_t length;
	int status;

	/* Reads one character, which may take several bytes. */
	length = __zed_rx_decode(p->at, (size_t)(p->limit - p->at), &code);

	/* A byte that begins no character makes the pattern invalid. */
	if (code > ZED_RX_CHAR_MAX)
		return REG_BADPAT;

	/* Passes over the character and makes its node. */
	p->at += length;
	status = make_char(p, code, node);
	if (status != REG_OK)
		return status;

	/* Succeeded: the character is read. */
	return REG_OK;
}

/*
 * Makes a node of a kind with a value.
 */
static int
make_node(
	struct parser *p,
	enum zed_rx_kind kind,
	size_t value,
	struct zed_rx_node **node)
{
	struct zed_rx_node *made;

	/* The tree refuses past its limit of nodes, and when memory runs out. */
	made = __zed_rx_node_new(p->tree, kind);
	if (made == NULL)
		return REG_ESPACE;

	/* Fills in the value and gives the caller the node. */
	made->value = value;
	*node = made;

	/* Succeeded: the node is in the tree's list. */
	return REG_OK;
}

/*
 * Makes the node of one character.
 */
static int
make_char(
	struct parser *p,
	zed_rx_code code,
	struct zed_rx_node **node)
{
	int status;

	/* Makes the node. */
	status = make_node(p, ZED_RX_CHAR, 0, node);
	if (status != REG_OK)
		return status;

	/* Keeps the character, and that case is ignored under REG_ICASE. */
	(*node)->code = code;
	if (p->icase != 0)
		(*node)->flags |= ZED_RX_NODE_ICASE;

	/* Succeeded: the node matches the character. */
	return REG_OK;
}

/*
 * Makes the SET node of a character class shorthand (\w, \s, \d and their
 * negations), which is the bracket expression of the class, with the
 * underscore for a word.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.3.5 (RE Bracket Expression) and
 * XSH regcomp (REG_NEWLINE: a newline is not matched by a non-matching list;
 * REG_ICASE).
 */
static int
make_class(
	struct parser *p,
	const char *name,
	int underscore,
	int negated,
	struct zed_rx_node **node)
{
	struct zed_rx_set set;
	wctype_t klass;
	unsigned flags;
	size_t number;
	int status;

	/* Asks the locale for the class. */
	klass = wctype(name);
	if (klass == (wctype_t)0)
		return REG_ECTYPE;

	/* A negated set matches what it does not hold. */
	flags = 0;
	if (negated != 0) {
		flags |= ZED_RX_SET_NEGATED;

		/* It does not match a newline under REG_NEWLINE. */
		if (p->newline != 0)
			flags |= ZED_RX_SET_NO_NEWLINE;
	}

	/* Ignores case when asked. */
	if (p->icase != 0)
		flags |= ZED_RX_SET_ICASE;

	/* Fills the set with the class. */
	__zed_rx_set_init(&set, flags);
	status = __zed_rx_set_add_class(&set, klass);
	if (status != REG_OK) {
		__zed_rx_set_free(&set);
		return status;
	}

	/* Adds the underscore, which belongs to a word. */
	if (underscore != 0) {
		status = __zed_rx_set_add_range(&set, (zed_rx_code)'_', (zed_rx_code)'_');
		if (status != REG_OK) {
			__zed_rx_set_free(&set);
			return status;
		}
	}

	/* Orders the ranges of the finished set. */
	__zed_rx_set_finish(&set);

	/* Gives the set to the tree, which frees it when this fails. */
	status = __zed_rx_tree_add_set(p->tree, &set, &number);
	if (status != REG_OK)
		return status;

	/* Makes the node that names the set. */
	status = make_node(p, ZED_RX_SET, number, node);
	if (status != REG_OK)
		return status;

	/* Succeeded: the node names the set. */
	return REG_OK;
}

/*
 * Adds an item to a list that grows into a CAT or an ALT: the first item
 * stands alone, and the second makes the node that holds them all.
 */
static int
join_node(
	struct parser *p,
	enum zed_rx_kind kind,
	struct zed_rx_node **joined,
	size_t *count,
	struct zed_rx_node *item)
{
	struct zed_rx_node *list;
	int status;

	/* The first item needs no node around it. */
	if (*count == 0) {
		*joined = item;
		*count = 1;
		return REG_OK;
	}

	/* The second item makes the node and puts the first under it. */
	if (*count == 1) {
		/* Makes the node that holds the list. */
		status = make_node(p, kind, 0, &list);
		if (status != REG_OK)
			return status;

		/* Puts the first item under it. */
		status = __zed_rx_node_add_child(list, *joined);
		if (status != REG_OK)
			return status;

		/* The node is the list from now on. */
		*joined = list;
	}

	/* Puts the item last. */
	status = __zed_rx_node_add_child(*joined, item);
	if (status != REG_OK)
		return status;

	/* Counts the item. */
	*count += 1;

	/* Succeeded: the item is last in the list. */
	return REG_OK;
}

/*
 * Returns 1 if the branch ends at the position: at the end of the pattern, at
 * the separator of alternatives, or at the parenthesis that closes a group.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.4.3 (ERE Special Characters): a
 * right parenthesis is special only when a left one is open.
 */
static int
branch_ends(
	const struct parser *p)
{
	/* The pattern is over. */
	if (p->at == p->limit)
		return 1;

	/* An extended expression ends a branch with '|', or ')' inside a group. */
	if (p->extended != 0) {
		/* The next alternative follows. */
		if (*p->at == '|')
			return 1;

		/* The group closes. */
		if (*p->at == ')' && p->depth > 0)
			return 1;

		/* The branch goes on. */
		return 0;
	}

	/* A basic expression ends one with "\|" or "\)". */
	if (p->at[0] == '\\' && (p->at[1] == '|' || p->at[1] == ')'))
		return 1;

	/* The branch goes on. */
	return 0;
}

/*
 * Returns 1 if the '$' at the position of a basic expression anchors: it is
 * the last of the pattern, or stands before "\)" or "\|".
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.3.8 (BRE Expression Anchoring).
 */
static int
dollar_anchors(
	const struct parser *p)
{
	const char *next;

	/* Looks at what follows the dollar sign. */
	next = p->at + 1;

	/* The last character of the pattern. */
	if (next == p->limit)
		return 1;

	/* The last character of a group or of an alternative. */
	if (next[0] == '\\' && (next[1] == ')' || next[1] == '|'))
		return 1;

	/* Elsewhere it is an ordinary character. */
	return 0;
}

/*
 * Returns 1 for an ASCII decimal digit.
 */
static int
is_digit(
	char byte)
{
	/* The digits of an interval are the portable ones, whatever the locale. */
	if (byte >= '0' && byte <= '9')
		return 1;

	/* Not a digit. */
	return 0;
}

/*
 * Returns the value of an ASCII hexadecimal digit, or -1 when it is none.
 */
static int
hex_value(
	char byte)
{
	/* A decimal digit. */
	if (byte >= '0' && byte <= '9')
		return byte - '0';

	/* A lower case letter. */
	if (byte >= 'a' && byte <= 'f')
		return byte - 'a' + 10;

	/* An upper case letter. */
	if (byte >= 'A' && byte <= 'F')
		return byte - 'A' + 10;

	/* Not a hexadecimal digit. */
	return -1;
}
