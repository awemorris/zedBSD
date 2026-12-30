/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Telling the '<' and '>' of a template list from the comparison and shift
 * signs, by the algorithm the language defines in its "Template Lists"
 * section.
 *
 * The lexer leaves every '<' and '>' a token of its own.  One pass over the
 * tokens keeps the '<' signs that may still begin a list, with the depth of
 * parentheses and brackets where each was seen, and a later '>' at the same
 * depth closes the newest of them.  Each candidate is pushed and popped once,
 * so the pass takes time in proportion to the tokens.  A second pass joins
 * the signs that are left into <= << <<= and the like.
 */

#include "wgsl/internal.h"
#include "base/base.h"

#include <errno.h>

/* One '<' that may begin a template list: its token and the depth it was seen at. */
struct wgsl_candidate {
	uint32_t token;
	uint32_t depth;
};

static int template_discover(struct wgsl_token *tokens, uint32_t count);
static int template_is_word(enum wgsl_token_kind kind);
static int template_adjacent(const struct wgsl_token *first, const struct wgsl_token *second);
static void template_drop(struct wb_vector *candidates, uint32_t depth);
static void template_join(struct wgsl_token *tokens, uint32_t *count);

/*
 * Marks the template lists of a token array and joins the other '<' and '>'.
 *
 * The array ends with END.  *count becomes the number of tokens after the
 * joining.  Gives 0 or ENOMEM.
 */
int
wgsl_templates_find(
	struct wgsl_token *tokens,
	uint32_t *count)
{
	int status;

	/* The '<' and '>' of the lists become their own kinds. */
	status = template_discover(tokens, *count);
	if (status != 0)
		return status;

	/* The rest join into the comparisons and shifts. */
	template_join(tokens, count);

	/* Succeeded: every '<' and '>' has its meaning. */
	return 0;
}

/* Finds the pairs of '<' and '>' that bound template lists. */
static int
template_discover(
	struct wgsl_token *tokens,
	uint32_t count)
{
	struct wb_vector candidates;
	struct wgsl_candidate candidate;
	const struct wgsl_candidate *top;
	enum wgsl_token_kind kind;
	enum wgsl_token_kind next;
	uint32_t index;
	uint32_t depth;
	int adjacent;
	int word;
	int status;

	/* Walks the tokens once; END is last, so a '<' or '>' always has a token after it. */
	wb_vector_init(&candidates, sizeof(struct wgsl_candidate));
	depth = 0;
	for (index = 0; index < count; index++) {
		kind = tokens[index].kind;

		/* What each token does to the candidates. */
		switch (kind) {
		case WGSL_TOKEN_LESS:
			/* <<, <= and <<= are one sign, and no list begins there. */
			next = tokens[index + 1U].kind;
			adjacent = template_adjacent(&tokens[index], &tokens[index + 1U]);
			if (adjacent != 0 && (next == WGSL_TOKEN_LESS || next == WGSL_TOKEN_ASSIGN || next == WGSL_TOKEN_EQUAL)) {
				index++;
				break;
			}

			/* A list may begin only right after a name or a keyword. */
			word = 0;
			if (index > 0)
				word = template_is_word(tokens[index - 1U].kind);
			if (word == 0)
				break;

			candidate.token = index;
			candidate.depth = depth;
			/* Keeps the '<' until something closes or forgets it. */
			status = wb_vector_push(&candidates, &candidate);
			if (status != 0) {
				wb_vector_release(&candidates);
				return status;
			}
			break;

		case WGSL_TOKEN_GREATER:
			/* A '>' at the depth of the newest candidate closes its list. */
			if (candidates.count > 0) {
				top = wb_vector_at(&candidates, candidates.count - 1U);
				if (top->depth == depth) {
					tokens[top->token].kind = WGSL_TOKEN_TEMPLATE_START;
					tokens[index].kind = WGSL_TOKEN_TEMPLATE_END;
					wb_vector_pop(&candidates);
					break;
				}
			}

			/* Otherwise a >= is one sign, and its = assigns nothing. */
			next = tokens[index + 1U].kind;
			adjacent = template_adjacent(&tokens[index], &tokens[index + 1U]);
			if (adjacent != 0 && (next == WGSL_TOKEN_ASSIGN || next == WGSL_TOKEN_EQUAL))
				index++;
			break;

		case WGSL_TOKEN_PARENTHESIS_LEFT:
		case WGSL_TOKEN_BRACKET_LEFT:
			depth++;
			break;

		case WGSL_TOKEN_PARENTHESIS_RIGHT:
		case WGSL_TOKEN_BRACKET_RIGHT:
			/* A list cannot go past the end of what holds it. */
			template_drop(&candidates, depth);
			if (depth > 0)
				depth--;
			break;

		case WGSL_TOKEN_SEMICOLON:
		case WGSL_TOKEN_BRACE_LEFT:
		case WGSL_TOKEN_COLON:
		case WGSL_TOKEN_ASSIGN:
		case WGSL_TOKEN_PLUS_ASSIGN:
		case WGSL_TOKEN_MINUS_ASSIGN:
		case WGSL_TOKEN_STAR_ASSIGN:
		case WGSL_TOKEN_SLASH_ASSIGN:
		case WGSL_TOKEN_PERCENT_ASSIGN:
		case WGSL_TOKEN_AND_ASSIGN:
		case WGSL_TOKEN_OR_ASSIGN:
		case WGSL_TOKEN_CARET_ASSIGN:
			/* No list holds a statement's end or an assignment. */
			wb_vector_clear(&candidates);
			depth = 0;
			break;

		case WGSL_TOKEN_AND_AND:
		case WGSL_TOKEN_OR_OR:
			/* && and || bind looser than a list's arguments at this depth. */
			template_drop(&candidates, depth);
			break;

		default:
			break;
		}
	}
	wb_vector_release(&candidates);

	/* Succeeded: the lists are marked. */
	return 0;
}

/* Tells whether a token is a name or a keyword, after which a list may begin. */
static int
template_is_word(
	enum wgsl_token_kind kind)
{
	if (kind == WGSL_TOKEN_IDENTIFIER)
		return 1;
	if (kind >= WGSL_TOKEN_ALIAS && kind <= WGSL_TOKEN_WHILE)
		return 1;

	/* A sign or a number begins no list. */
	return 0;
}

/* Tells whether the second token begins where the first one ends. */
static int
template_adjacent(
	const struct wgsl_token *first,
	const struct wgsl_token *second)
{
	if (first->offset + first->length != second->offset)
		return 0;

	/* Nothing stands between them. */
	return 1;
}

/* Forgets the candidates seen at a depth or deeper; they are the newest ones. */
static void
template_drop(
	struct wb_vector *candidates,
	uint32_t depth)
{
	const struct wgsl_candidate *top;

	/* The depths on the stack never decrease from the oldest to the newest. */
	while (candidates->count > 0) {
		top = wb_vector_at(candidates, candidates->count - 1U);
		if (top->depth < depth)
			break;
		wb_vector_pop(candidates);
	}
}

/*
 * Joins each '<' or '>' that is no bracket of a list with what stands right
 * against it: another of the same sign, and then an '='.  The array closes
 * up in place.
 */
static void
template_join(
	struct wgsl_token *tokens,
	uint32_t *count)
{
	struct wgsl_token token;
	enum wgsl_token_kind doubled;
	enum wgsl_token_kind equal;
	enum wgsl_token_kind assigned;
	uint32_t index;
	uint32_t kept;
	uint32_t taken;
	int adjacent;

	/* Writes each token, joined or not, back after the last one written. */
	kept = 0;
	for (index = 0; index < *count; index += taken) {
		token = tokens[index];
		taken = 1;

		/* Only '<' and '>' join; a list's brackets have other kinds by now. */
		if (token.kind == WGSL_TOKEN_LESS || token.kind == WGSL_TOKEN_GREATER) {
			doubled = WGSL_TOKEN_SHIFT_LEFT;
			equal = WGSL_TOKEN_LESS_EQUAL;
			assigned = WGSL_TOKEN_SHIFT_LEFT_ASSIGN;
			if (token.kind == WGSL_TOKEN_GREATER) {
				doubled = WGSL_TOKEN_SHIFT_RIGHT;
				equal = WGSL_TOKEN_GREATER_EQUAL;
				assigned = WGSL_TOKEN_SHIFT_RIGHT_ASSIGN;
			}

			/* Takes the second sign and the = that stand right against the first. */
			adjacent = template_adjacent(&token, &tokens[index + 1U]);
			if (adjacent != 0 && tokens[index + 1U].kind == token.kind) {
				token.kind = doubled;
				taken = 2;
				adjacent = template_adjacent(&tokens[index + 1U], &tokens[index + 2U]);
				if (adjacent != 0 && tokens[index + 2U].kind == WGSL_TOKEN_ASSIGN) {
					token.kind = assigned;
					taken = 3;
				}
			} else if (adjacent != 0 && tokens[index + 1U].kind == WGSL_TOKEN_ASSIGN) {
				token.kind = equal;
				taken = 2;
			}

			/* The joined sign runs to the end of the last token it took. */
			token.length = tokens[index + taken - 1U].offset + tokens[index + taken - 1U].length - token.offset;
		}

		tokens[kept] = token;
		kept++;
	}
	*count = kept;
}
