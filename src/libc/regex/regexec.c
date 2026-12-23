/*
  regexec.c - TRE POSIX compatible matching functions (and more).

  Copyright (c) 2001-2009 Ville Laurikari <vl@iki.fi>
  All rights reserved.

  Redistribution and use in source and binary forms, with or without
  modification, are permitted provided that the following conditions
  are met:

    1. Redistributions of source code must retain the above copyright
       notice, this list of conditions and the following disclaimer.

    2. Redistributions in binary form must reproduce the above copyright
       notice, this list of conditions and the following disclaimer in the
       documentation and/or other materials provided with the distribution.

  THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDER AND CONTRIBUTORS
  ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
  LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
  A PARTICULAR PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE COPYRIGHT
  HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
  SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
  LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
  DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
  THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
  (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
  OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

*/

#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>
#include <limits.h>
#include <stdint.h>

#include <regex.h>

#include "tre.h"

#include <assert.h>

static void tre_fill_pmatch(size_t nmatch, regmatch_t pmatch[], int cflags,
			    const tre_tnfa_t *tnfa, regoff_t *tags,
			    regoff_t match_eo);

/***********************************************************************
 from tre-match-utils.h
***********************************************************************/

#define GET_NEXT_WCHAR()                                                       \
	do {                                                                   \
		prev_c = next_c;                                               \
		pos += pos_add_next;                                           \
		if ((pos_add_next = mbtowc(&next_c, str_byte, MB_LEN_MAX)) <=  \
		    0) {                                                       \
			if (pos_add_next < 0) {                                \
				ret = REG_NOMATCH;                             \
				goto error_exit;                               \
			} else                                                 \
				pos_add_next++;                                \
		}                                                              \
		str_byte += pos_add_next;                                      \
	} while (0)

#define IS_WORD_CHAR(c) ((c) == L'_' || tre_isalnum(c))

#define CHECK_ASSERTIONS(assertions)                                           \
	(((assertions & ASSERT_AT_BOL) && (pos > 0 || reg_notbol) &&           \
	  (prev_c != L'\n' || !reg_newline)) ||                                \
	 ((assertions & ASSERT_AT_EOL) && (next_c != L'\0' || reg_noteol) &&   \
	  (next_c != L'\n' || !reg_newline)) ||                                \
	 ((assertions & ASSERT_AT_BOW) &&                                      \
	  (IS_WORD_CHAR(prev_c) || !IS_WORD_CHAR(next_c))) ||                  \
	 ((assertions & ASSERT_AT_EOW) &&                                      \
	  (!IS_WORD_CHAR(prev_c) || IS_WORD_CHAR(next_c))) ||                  \
	 ((assertions & ASSERT_AT_WB) &&                                       \
	  (pos != 0 && next_c != L'\0' &&                                      \
	   IS_WORD_CHAR(prev_c) == IS_WORD_CHAR(next_c))) ||                   \
	 ((assertions & ASSERT_AT_WB_NEG) &&                                   \
	  (pos == 0 || next_c == L'\0' ||                                      \
	   IS_WORD_CHAR(prev_c) != IS_WORD_CHAR(next_c))))

#define CHECK_CHAR_CLASSES(trans_i, tnfa, eflags)                              \
	(((trans_i->assertions & ASSERT_CHAR_CLASS) &&                         \
	  !(tnfa->cflags & REG_ICASE) &&                                       \
	  !tre_isctype((tre_cint_t)prev_c, trans_i->u.class)) ||               \
	 ((trans_i->assertions & ASSERT_CHAR_CLASS) &&                         \
	  (tnfa->cflags & REG_ICASE) &&                                        \
	  !tre_isctype(tre_tolower((tre_cint_t)prev_c), trans_i->u.class) &&   \
	  !tre_isctype(tre_toupper((tre_cint_t)prev_c), trans_i->u.class)) ||  \
	 ((trans_i->assertions & ASSERT_CHAR_CLASS_NEG) &&                     \
	  tre_neg_char_classes_match(trans_i->neg_classes, (tre_cint_t)prev_c, \
				     tnfa->cflags & REG_ICASE)))

/* One path of the parallel matcher: the state it is in and its tags. */
typedef struct {
	tre_tnfa_transition_t *state;
	regoff_t *tags;
} tre_tnfa_reach_t;

/* Returns 1 if `t1' wins `t2', 0 otherwise. */
static int
tre_tag_order(int num_tags, tre_tag_direction_t *tag_directions, regoff_t *t1,
	      regoff_t *t2)
{
	int i;
	for (i = 0; i < num_tags; i++) {
		if (tag_directions[i] == TRE_TAG_MINIMIZE) {
			if (t1[i] < t2[i])
				return 1;
			if (t1[i] > t2[i])
				return 0;
		} else {
			if (t1[i] > t2[i])
				return 1;
			if (t1[i] < t2[i])
				return 0;
		}
	}
	/*  assert(0);*/
	return 0;
}

/*
 * A round tag as the parallel matcher keeps it.
 *
 * The high bits rank the ends of all rounds of the path so far among the
 * paths alive: a path whose first different round is longer has the higher
 * rank.  The low bits tell how many rounds start at the current position; the
 * fewer, the longer the round that ends here or later.  Every step moves the
 * low bits into the rank, so the ranks are numbered again from time to time.
 */
#define ROUND_MASK ((1 << ROUND_BITS) - 1)

/* A round tag as the backtracking matcher keeps it: the end of the first round, or this while the first round goes on. */
#define ROUND_FIRST ((regoff_t)(((size_t)-1) >> 1))

/*
 * The number of value bits of a round tag.  A test defines fewer, so that the
 * ranks are numbered again more often, and then checks that they are enough.
 */
#ifndef ROUND_VALUE_BITS
#define ROUND_VALUE_BITS ((int)(sizeof(regoff_t) * CHAR_BIT) - 1)
#define CHECK_ROUND(value) ((void)0)
#else
#define CHECK_ROUND(value) ((value) >> ROUND_VALUE_BITS != 0 ? abort() : (void)0)
#endif

/* The subexpressions a back reference can name: \1 to \9, and the whole match. */
#define REF_SUBMATCHES 10

/*
 * Keeps the strings of the subexpressions inside a round that another one
 * follows at pos.  A back reference takes the last string its subexpression
 * matched, also when that was in an earlier round.  The backtracking matcher
 * alone does this; it has their starts and ends after the tags.
 */
static void
tre_keep_submatches(const tre_tnfa_t *tnfa, regoff_t *tags, int tag, regoff_t pos)
{
	regoff_t *kept = tags + tnfa->num_tags;
	int i, so, eo;

	for (i = 1; i < REF_SUBMATCHES && i < (int)tnfa->num_submatches; i++) {
		so = tnfa->submatch_data[i].so_tag;
		eo = tnfa->submatch_data[i].eo_tag;
		if (so <= tag || so >= tnfa->round_ends[tag] || tags[so] < 0)
			continue;

		/* An end that has no value inside the round is the end of the round. */
		kept[2 * i] = tags[so];
		kept[2 * i + 1] = pos;
		if (eo > tag && eo < tnfa->round_ends[tag] && tags[eo] >= 0)
			kept[2 * i + 1] = tags[eo];
	}
}

/* Starts a round: counts it in the round tag and unsets every tag inside, unless they are known to be unset (clear 0). */
static void
tre_start_round(const tre_tnfa_t *tnfa, regoff_t *tags, int tag, regoff_t pos, int ranked, int clear)
{
	int i;

	if (tags[tag] < 0) {
		/* The first round has nothing before it. */
		tags[tag] = ranked ? ROUND_MASK : ROUND_FIRST;
	} else if (ranked) {
		/*
		 * More rounds than the bits count are all empty but the last,
		 * and an equally good path has the empty ones at the end.  An
		 * assertion can need the empty ones first; then (^|a|ab|b){5}
		 * can report another round than the longest.
		 */
		if ((tags[tag] & ROUND_MASK) != 0)
			tags[tag]--;
	} else if (tags[tag] == ROUND_FIRST) {
		tags[tag] = pos;
	}

	if (clear) {
		if (!ranked)
			tre_keep_submatches(tnfa, tags, tag, pos);
		for (i = tag + 1; i < tnfa->round_ends[tag]; i++)
			tags[i] = -1;
	}
}

/* Sets the tags of a transition, in the order of its list, at the position pos. */
static void
tre_set_tags(const tre_tnfa_t *tnfa, const int *list, regoff_t *tags, int num_tags, regoff_t pos, int ranked)
{
	int i, tag, inside;
	int low = 0, high = 0;	/* The round of the list that unset the tags inside it last. */

	if (list == NULL)
		return;

	for (i = 0; list[i] >= 0; i++) {
		tag = list[i];
		if (tag >= num_tags)
			continue;
		if (num_tags == 1 || tnfa->round_ends[tag] == 0) {
			tags[tag] = pos;
			continue;
		}

		/* The list has nothing between a round and a round around it that would set a tag of the inner one, except for the backtracking matcher. */
		inside = ranked && tag >= low && tag < high;
		tre_start_round(tnfa, tags, tag, pos, ranked, !inside);
		if (!inside) {
			low = tag;
			high = tnfa->round_ends[tag];
		}
	}
}

/* Begins a step for the round tags of a path: no round has started at the new position yet. */
static void
tre_step_rounds(const tre_tnfa_t *tnfa, regoff_t *tags)
{
	int i, tag;

	for (i = 0; i < tnfa->num_rounds; i++) {
		tag = tnfa->rounds[i];
		if (tags[tag] < 0)
			continue;

		tags[tag] = tags[tag] * (ROUND_MASK + 1) + ROUND_MASK;
		CHECK_ROUND(tags[tag]);
	}
}

/* Orders two round tags for qsort and bsearch. */
static int
tre_compare_rank(const void *left, const void *right)
{
	const regoff_t *l = left;
	const regoff_t *r = right;

	if (*l < *r)
		return -1;

	return *l > *r;
}

/* Numbers the ranks of the rounds again from 0, in the same order.  scratch has room for every path. */
static void
tre_renumber_rounds(const tre_tnfa_t *tnfa, tre_tnfa_reach_t *reach, regoff_t *scratch)
{
	tre_tnfa_reach_t *path;
	regoff_t *found;
	size_t count, kept, j;
	int i, tag;

	for (i = 0; i < tnfa->num_rounds; i++) {
		/* Collects the ranks in use, each once, in ascending order. */
		tag = tnfa->rounds[i];
		count = 0;
		for (path = reach; path->state != NULL; path++) {
			if (path->tags[tag] >= 0)
				scratch[count++] = path->tags[tag];
		}
		if (count == 0)
			continue;
		if (count > 1)
			qsort(scratch, count, sizeof(*scratch), tre_compare_rank);
		kept = 1;
		for (j = 1; j < count; j++) {
			if (scratch[j] != scratch[kept - 1])
				scratch[kept++] = scratch[j];
		}

		/* The place in that order is the new rank. */
		for (path = reach; path->state != NULL; path++) {
			if (path->tags[tag] < 0)
				continue;
			found = bsearch(&path->tags[tag], scratch, kept, sizeof(*scratch), tre_compare_rank);
			path->tags[tag] = found - scratch;
		}
	}
}

static int
tre_neg_char_classes_match(tre_ctype_t *classes, tre_cint_t wc, int icase)
{
	while (*classes != (tre_ctype_t)0)
		if ((!icase && tre_isctype(wc, *classes)) ||
		    (icase && (tre_isctype(tre_toupper(wc), *classes) ||
			       tre_isctype(tre_tolower(wc), *classes))))
			return 1; /* Match. */
		else
			classes++;
	return 0; /* No match. */
}

/***********************************************************************
 from tre-match-parallel.c
***********************************************************************/

/*
  This algorithm searches for matches basically by reading characters
  in the searched string one by one, starting at the beginning.	 All
  matching paths in the TNFA are traversed in parallel.	 When two or
  more paths reach the same state, exactly one is chosen according to
  tag ordering rules; if returning submatches is not required it does
  not matter which path is chosen.

  The worst case time required for finding the leftmost and longest
  match, or determining that there is no match, is always linearly
  dependent on the length of the text being searched.

  This algorithm cannot handle TNFAs with back referencing nodes.
  See `tre-match-backtrack.c'.
*/

typedef struct {
	regoff_t pos;
	regoff_t **tags;
} tre_reach_pos_t;

static reg_errcode_t
tre_tnfa_run_parallel(const tre_tnfa_t *tnfa, const void *string,
		      regoff_t *match_tags, int num_tags, int eflags,
		      regoff_t *match_end_ofs)
{
	/* State variables required by GET_NEXT_WCHAR. */
	tre_char_t prev_c = 0, next_c = 0;
	const char *str_byte = string;
	regoff_t pos = -1;
	regoff_t pos_add_next = 1;
#ifdef TRE_MBSTATE
	mbstate_t mbstate;
#endif /* TRE_MBSTATE */
	int reg_notbol = eflags & REG_NOTBOL;
	int reg_noteol = eflags & REG_NOTEOL;
	int reg_newline = tnfa->cflags & REG_NEWLINE;
	reg_errcode_t ret;

	char *buf;
	tre_tnfa_transition_t *trans_i;
	tre_tnfa_reach_t *reach, *reach_next, *reach_i, *reach_next_i;
	tre_reach_pos_t *reach_pos;
	int i;
	/* Whether the round tags are kept, the steps their values have room for
	   between two numberings, and the steps left. */
	int ranked = 0;
	int rank_steps = 0, rank_left = 0;
	regoff_t *scratch = NULL;

	regoff_t match_eo =
	    -1; /* end offset of match (-1 if no match found yet) */
	int new_match = 0;
	regoff_t *tmp_tags = NULL;
	regoff_t *tmp_iptr;

#ifdef TRE_MBSTATE
	memset(&mbstate, '\0', sizeof(mbstate));
#endif /* TRE_MBSTATE */

	if (!match_tags)
		num_tags = 0;
	if (num_tags == tnfa->num_tags && tnfa->num_rounds > 0) {
		ranked = 1;

		/* A rank is less than the number of states. */
		rank_steps = ROUND_VALUE_BITS;
		for (i = tnfa->num_states; i > 0; i >>= 1)
			rank_steps--;
		rank_steps /= ROUND_BITS;
		rank_left = rank_steps;
	}

	/* Allocate memory for temporary data required for matching.	This
	   needs to be done for every matching operation to be thread safe. This
	   allocates everything in a single large block with calloc(). */
	{
		size_t tbytes, rbytes, pbytes, xbytes, sbytes, total_bytes;
		char *tmp_buf;

		/* Ensure that tbytes and xbytes*num_states cannot overflow, and
		 * that they don't contribute more than 1/8 of SIZE_MAX to
		 * total_bytes. */
		if (num_tags >
		    SIZE_MAX / (8 * sizeof(regoff_t) * tnfa->num_states))
			return REG_ESPACE;

		/* Likewise check rbytes. */
		if (tnfa->num_states + 1 > SIZE_MAX / (8 * sizeof(*reach_next)))
			return REG_ESPACE;

		/* Likewise check pbytes. */
		if (tnfa->num_states > SIZE_MAX / (8 * sizeof(*reach_pos)))
			return REG_ESPACE;

		/* Compute the length of the block we need. */
		tbytes = sizeof(*tmp_tags) * num_tags;
		rbytes = sizeof(*reach_next) * (tnfa->num_states + 1);
		pbytes = sizeof(*reach_pos) * tnfa->num_states;
		xbytes = sizeof(regoff_t) * num_tags;
		sbytes = ranked ? sizeof(regoff_t) * tnfa->num_states : 0;
		total_bytes =
		    (sizeof(long) - 1) * 4 /* for alignment paddings */
		    + (rbytes + xbytes * tnfa->num_states) * 2 + tbytes +
		    pbytes + sbytes;

		/* Allocate the memory. */
		buf = calloc(total_bytes, 1);
		if (buf == NULL)
			return REG_ESPACE;

		/* Get the various pointers within tmp_buf (properly aligned).
		 */
		tmp_tags = (void *)buf;
		tmp_buf = buf + tbytes;
		tmp_buf += ALIGN(tmp_buf, long);
		reach_next = (void *)tmp_buf;
		tmp_buf += rbytes;
		tmp_buf += ALIGN(tmp_buf, long);
		reach = (void *)tmp_buf;
		tmp_buf += rbytes;
		tmp_buf += ALIGN(tmp_buf, long);
		reach_pos = (void *)tmp_buf;
		tmp_buf += pbytes;
		tmp_buf += ALIGN(tmp_buf, long);
		for (i = 0; i < tnfa->num_states; i++) {
			reach[i].tags = (void *)tmp_buf;
			tmp_buf += xbytes;
			reach_next[i].tags = (void *)tmp_buf;
			tmp_buf += xbytes;
		}
		scratch = (void *)tmp_buf;
	}

	for (i = 0; i < tnfa->num_states; i++)
		reach_pos[i].pos = -1;

	GET_NEXT_WCHAR();
	pos = 0;

	reach_next_i = reach_next;
	while (1) {
		/* If no match found yet, add the initial states to
		 * `reach_next'. */
		if (match_eo < 0) {
			trans_i = tnfa->initial;
			while (trans_i->state != NULL) {
				if (reach_pos[trans_i->state_id].pos < pos) {
					if (trans_i->assertions &&
					    CHECK_ASSERTIONS(
						trans_i->assertions)) {
						trans_i++;
						continue;
					}

					reach_next_i->state = trans_i->state;
					for (i = 0; i < num_tags; i++)
						reach_next_i->tags[i] = -1;
					if (num_tags > 0)
						tre_set_tags(tnfa, trans_i->tags,
							     reach_next_i->tags,
							     num_tags, pos,
							     ranked);
					if (reach_next_i->state ==
					    tnfa->final) {
						match_eo = pos;
						new_match = 1;
						for (i = 0; i < num_tags; i++)
							match_tags[i] =
							    reach_next_i
								->tags[i];
					}
					reach_pos[trans_i->state_id].pos = pos;
					reach_pos[trans_i->state_id].tags =
					    &reach_next_i->tags;
					reach_next_i++;
				}
				trans_i++;
			}
			reach_next_i->state = NULL;
		} else {
			if (num_tags == 0 || reach_next_i == reach_next)
				/* We have found a match. */
				break;
		}

		/* Check for end of string. */
		if (!next_c)
			break;

		GET_NEXT_WCHAR();

		/* Swap `reach' and `reach_next'. */
		reach_i = reach;
		reach = reach_next;
		reach_next = reach_i;

		/* For each state in `reach', weed out states that don't fulfill
		   the minimal matching conditions. */
		if (tnfa->num_minimals && new_match) {
			new_match = 0;
			reach_next_i = reach_next;
			for (reach_i = reach; reach_i->state; reach_i++) {
				int skip = 0;
				for (i = 0; tnfa->minimal_tags[i] >= 0;
				     i += 2) {
					int end = tnfa->minimal_tags[i];
					int start = tnfa->minimal_tags[i + 1];
					if (end >= num_tags) {
						skip = 1;
						break;
					} else if (reach_i->tags[start] ==
						       match_tags[start] &&
						   reach_i->tags[end] <
						       match_tags[end]) {
						skip = 1;
						break;
					}
				}
				if (!skip) {
					reach_next_i->state = reach_i->state;
					tmp_iptr = reach_next_i->tags;
					reach_next_i->tags = reach_i->tags;
					reach_i->tags = tmp_iptr;
					reach_next_i++;
				}
			}
			reach_next_i->state = NULL;

			/* Swap `reach' and `reach_next'. */
			reach_i = reach;
			reach = reach_next;
			reach_next = reach_i;
		}

		/* For each state in `reach' see if there is a transition
		   leaving with the current input symbol to a state not yet in
		   `reach_next', and add the destination states to `reach_next'.
		 */
		reach_next_i = reach_next;
		for (reach_i = reach; reach_i->state; reach_i++) {
			if (ranked)
				tre_step_rounds(tnfa, reach_i->tags);

			for (trans_i = reach_i->state; trans_i->state;
			     trans_i++) {
				/* Does this transition match the input symbol?
				 */
				if (trans_i->code_min <= (tre_cint_t)prev_c &&
				    trans_i->code_max >= (tre_cint_t)prev_c) {
					if (trans_i->assertions &&
					    (CHECK_ASSERTIONS(
						 trans_i->assertions) ||
					     CHECK_CHAR_CLASSES(trans_i, tnfa,
								eflags))) {
						continue;
					}

					/* Compute the tags after this
					 * transition. */
					for (i = 0; i < num_tags; i++)
						tmp_tags[i] = reach_i->tags[i];
					if (num_tags > 0)
						tre_set_tags(tnfa, trans_i->tags,
							     tmp_tags, num_tags,
							     pos, ranked);

					if (reach_pos[trans_i->state_id].pos <
					    pos) {
						/* Found an unvisited node. */
						reach_next_i->state =
						    trans_i->state;
						tmp_iptr = reach_next_i->tags;
						reach_next_i->tags = tmp_tags;
						tmp_tags = tmp_iptr;
						reach_pos[trans_i->state_id]
						    .pos = pos;
						reach_pos[trans_i->state_id]
						    .tags = &reach_next_i->tags;

						if (reach_next_i->state ==
							tnfa->final &&
						    (match_eo == -1 ||
						     (num_tags > 0 &&
						      reach_next_i->tags[0] <=
							  match_tags[0]))) {
							match_eo = pos;
							new_match = 1;
							for (i = 0;
							     i < num_tags; i++)
								match_tags[i] =
								    reach_next_i
									->tags
									    [i];
						}
						reach_next_i++;

					} else {
						assert(
						    reach_pos[trans_i->state_id]
							.pos == pos);
						/* Another path has also reached
						   this state.  We choose the
						   winner by examining the tag
						   values for both paths. */
						if (tre_tag_order(
							num_tags,
							tnfa->tag_directions,
							tmp_tags,
							*reach_pos
							     [trans_i->state_id]
								 .tags)) {
							/* The new path wins. */
							tmp_iptr =
							    *reach_pos
								 [trans_i
								      ->state_id]
								     .tags;
							*reach_pos
							     [trans_i->state_id]
								 .tags =
							    tmp_tags;
							/* A match that starts later
							   than the one found does not
							   replace it, as above. */
							if (trans_i->state ==
								tnfa->final &&
							    (match_eo == -1 ||
							     tmp_tags[0] <=
								 match_tags[0])) {
								match_eo = pos;
								new_match = 1;
								for (i = 0;
								     i <
								     num_tags;
								     i++)
									match_tags
									    [i] = tmp_tags
										[i];
							}
							tmp_tags = tmp_iptr;
						}
					}
				}
			}
		}
		reach_next_i->state = NULL;

		/* Makes room for the next steps in the round tags. */
		if (ranked && --rank_left == 0) {
			tre_renumber_rounds(tnfa, reach_next, scratch);
			rank_left = rank_steps;
		}
	}

	*match_end_ofs = match_eo;
	ret = match_eo >= 0 ? REG_OK : REG_NOMATCH;
error_exit:
	xfree(buf);
	return ret;
}

/***********************************************************************
 from tre-match-backtrack.c
***********************************************************************/

/*
  This matcher is for regexps that use back referencing.  Regexp matching
  with back referencing is an NP-complete problem on the number of back
  references.  The easiest way to match them is to use a backtracking
  routine which basically goes through all possible paths in the TNFA
  and chooses the one which results in the best (leftmost and longest)
  match.  This can be spectacularly expensive and may run out of stack
  space, but there really is no better known generic algorithm.	 Quoting
  Henry Spencer from comp.compilers:
  <URL: http://compilers.iecc.com/comparch/article/93-03-102>

    POSIX.2 REs require longest match, which is really exciting to
    implement since the obsolete ("basic") variant also includes
    \<digit>.  I haven't found a better way of tackling this than doing
    a preliminary match using a DFA (or simulation) on a modified RE
    that just replicates subREs for \<digit>, and then doing a
    backtracking match to determine whether the subRE matches were
    right.  This can be rather slow, but I console myself with the
    thought that people who use \<digit> deserve very slow execution.
    (Pun unintentional but very appropriate.)

*/

typedef struct {
	regoff_t pos;
	const char *str_byte;
	/* The state to go on from, or for a mark the back reference that matched an empty string at pos. */
	tre_tnfa_transition_t *state;
	int is_mark;
	int prev_c;
	int next_c;
	regoff_t *tags;
#ifdef TRE_MBSTATE
	mbstate_t mbstate;
#endif /* TRE_MBSTATE */
} tre_backtrack_item_t;

typedef struct tre_backtrack_struct {
	tre_backtrack_item_t item;
	struct tre_backtrack_struct *prev;
	struct tre_backtrack_struct *next;
} *tre_backtrack_t;

#ifdef TRE_MBSTATE
#define BT_STACK_MBSTATE_IN stack->item.mbstate = (mbstate)
#define BT_STACK_MBSTATE_OUT (mbstate) = stack->item.mbstate
#else /* !TRE_MBSTATE */
#define BT_STACK_MBSTATE_IN
#define BT_STACK_MBSTATE_OUT
#endif /* !TRE_MBSTATE */

#define tre_bt_mem_new tre_mem_new
#define tre_bt_mem_alloc tre_mem_alloc
#define tre_bt_mem_destroy tre_mem_destroy

#define BT_STACK_PUSH(_pos, _str_byte, _str_wide, _state, _is_mark, _next_c,   \
		      _tags, _mbstate)                                         \
	do {                                                                   \
		int i;                                                         \
		if (!stack->next) {                                            \
			tre_backtrack_t s;                                     \
			s = tre_bt_mem_alloc(mem, sizeof(*s));                 \
			if (!s) {                                              \
				tre_bt_mem_destroy(mem);                       \
				if (tags)                                      \
					xfree(tags);                           \
				if (pmatch)                                    \
					xfree(pmatch);                         \
				return REG_ESPACE;                             \
			}                                                      \
			s->prev = stack;                                       \
			s->next = NULL;                                        \
			s->item.tags = tre_bt_mem_alloc(                       \
			    mem, sizeof(*tags) * num_values);                  \
			if (!s->item.tags) {                                   \
				tre_bt_mem_destroy(mem);                       \
				if (tags)                                      \
					xfree(tags);                           \
				if (pmatch)                                    \
					xfree(pmatch);                         \
				return REG_ESPACE;                             \
			}                                                      \
			stack->next = s;                                       \
			stack = s;                                             \
		} else                                                         \
			stack = stack->next;                                   \
		stack->item.pos = (_pos);                                      \
		stack->item.str_byte = (_str_byte);                            \
		stack->item.state = (_state);                                  \
		stack->item.is_mark = (_is_mark);                              \
		stack->item.prev_c = prev_c;                                   \
		stack->item.next_c = (_next_c);                                \
		for (i = 0; i < num_values; i++)                               \
			stack->item.tags[i] = (_tags)[i];                      \
		BT_STACK_MBSTATE_IN;                                           \
	} while (0)

#define BT_STACK_POP()                                                         \
	do {                                                                   \
		int i;                                                         \
		assert(stack->prev);                                           \
		pos = stack->item.pos;                                         \
		str_byte = stack->item.str_byte;                               \
		state = stack->item.state;                                     \
		prev_c = stack->item.prev_c;                                   \
		next_c = stack->item.next_c;                                   \
		pos_add_next = str_byte - (const char *)string - pos;          \
		for (i = 0; i < num_values; i++)                               \
			tags[i] = stack->item.tags[i];                         \
		BT_STACK_MBSTATE_OUT;                                          \
		stack = stack->prev;                                           \
	} while (0)

#undef MIN
#define MIN(a, b) ((a) <= (b) ? (a) : (b))

static reg_errcode_t
tre_tnfa_run_backtrack(const tre_tnfa_t *tnfa, const void *string,
		       regoff_t *match_tags, int eflags,
		       regoff_t *match_end_ofs)
{
	/* State variables required by GET_NEXT_WCHAR. */
	tre_char_t prev_c = 0, next_c = 0;
	const char *str_byte = string;
	regoff_t pos = 0;
	regoff_t pos_add_next = 1;
#ifdef TRE_MBSTATE
	mbstate_t mbstate;
#endif /* TRE_MBSTATE */
	int reg_notbol = eflags & REG_NOTBOL;
	int reg_noteol = eflags & REG_NOTEOL;
	int reg_newline = tnfa->cflags & REG_NEWLINE;

	/* These are used to remember the necessary values of the above
	   variables to return to the position where the current search
	   started from. */
	int next_c_start;
	const char *str_byte_start;
	regoff_t pos_start = -1;
#ifdef TRE_MBSTATE
	mbstate_t mbstate_start;
#endif /* TRE_MBSTATE */

	/* End offset of best match so far, or -1 if no match found yet. */
	regoff_t match_eo = -1;
	/* Tag arrays. */
	int *next_tags;
	regoff_t *tags = NULL;
	/* The tags of a path, and the start and the end kept of each subexpression. */
	int num_values = tnfa->num_tags + 2 * MIN(REF_SUBMATCHES, (int)tnfa->num_submatches);
	/* Current TNFA state. */
	tre_tnfa_transition_t *state;

	/* Memory allocator to for allocating the backtracking stack. */
	tre_mem_t mem = tre_bt_mem_new();

	/* The backtracking stack. */
	tre_backtrack_t stack;

	tre_tnfa_transition_t *trans_i;
	regmatch_t *pmatch = NULL;
	int ret;

#ifdef TRE_MBSTATE
	memset(&mbstate, '\0', sizeof(mbstate));
#endif /* TRE_MBSTATE */

	if (!mem)
		return REG_ESPACE;
	stack = tre_bt_mem_alloc(mem, sizeof(*stack));
	if (!stack) {
		ret = REG_ESPACE;
		goto error_exit;
	}
	stack->prev = NULL;
	stack->next = NULL;

	if (num_values) {
		tags = xmalloc(sizeof(*tags) * num_values);
		if (!tags) {
			ret = REG_ESPACE;
			goto error_exit;
		}
	}
	if (tnfa->num_submatches) {
		pmatch = xmalloc(sizeof(*pmatch) * tnfa->num_submatches);
		if (!pmatch) {
			ret = REG_ESPACE;
			goto error_exit;
		}
	}

retry: {
	int i;
	for (i = 0; i < num_values; i++) {
		tags[i] = -1;
		if (match_tags && i < tnfa->num_tags)
			match_tags[i] = -1;
	}
}

	state = NULL;
	pos = pos_start;
	GET_NEXT_WCHAR();
	pos_start = pos;
	next_c_start = next_c;
	str_byte_start = str_byte;
#ifdef TRE_MBSTATE
	mbstate_start = mbstate;
#endif /* TRE_MBSTATE */

	/* Handle initial states. */
	next_tags = NULL;
	for (trans_i = tnfa->initial; trans_i->state; trans_i++) {
		if (trans_i->assertions &&
		    CHECK_ASSERTIONS(trans_i->assertions)) {
			continue;
		}
		if (state == NULL) {
			/* Start from this state. */
			state = trans_i->state;
			next_tags = trans_i->tags;
		} else {
			/* Backtrack to this state. */
			BT_STACK_PUSH(pos, str_byte, 0, trans_i->state,
				      0, next_c, tags, mbstate);
			tre_set_tags(tnfa, trans_i->tags, stack->item.tags,
				     tnfa->num_tags, pos, 0);
		}
	}

	tre_set_tags(tnfa, next_tags, tags, tnfa->num_tags, pos, 0);

	if (state == NULL)
		goto backtrack;

	while (1) {
		tre_tnfa_transition_t *next_state;

		if (state == tnfa->final) {
			if (match_eo < pos ||
			    (match_eo == pos && match_tags &&
			     tre_tag_order(tnfa->num_tags, tnfa->tag_directions,
					   tags, match_tags))) {
				int i;
				/* This match wins the previous match. */
				match_eo = pos;
				if (match_tags)
					for (i = 0; i < tnfa->num_tags; i++)
						match_tags[i] = tags[i];
			}
			/* Our TNFAs never have transitions leaving from the
			   final state, so we jump right to backtracking. */
			goto backtrack;
		}

		/* Go to the next character in the input string. */
		trans_i = state;
		if (trans_i->state && trans_i->assertions & ASSERT_BACKREF) {
			/* This is a back reference state.  All transitions
			   leaving from this state have the same back reference
			   "assertion".  Instead of reading the next character,
			   we match the back reference. */
			regoff_t so, eo;
			int bt = trans_i->u.backref;
			tre_backtrack_t seen;
			const char *ref, *ref_end;
			wchar_t ref_c;

			/* Get the substring we need to match against.  Remember
			   to turn off REG_NOSUB temporarily. */
			tre_fill_pmatch(bt + 1, pmatch,
					tnfa->cflags & ~REG_NOSUB, tnfa, tags,
					pos);
			so = pmatch[bt].rm_so;
			eo = pmatch[bt].rm_eo;

			/* The last string can be from an earlier round. */
			if (so < 0) {
				so = tags[tnfa->num_tags + 2 * bt];
				eo = tags[tnfa->num_tags + 2 * bt + 1];
			}

			/* A subexpression that took no part has no string to match. */
			if (so < 0)
				goto backtrack;

			/* An empty string leaves the position as it is.  The
			   same back reference again at this position would go
			   on for ever.  The items of the stack are all of this
			   path, and those at one position are together. */
			if (so == eo) {
				for (seen = stack; seen->prev && seen->item.pos == pos; seen = seen->prev) {
					if (seen->item.is_mark && seen->item.state == state)
						goto backtrack;
				}
				BT_STACK_PUSH(pos, str_byte, 0, state, 1, next_c,
					      tags, mbstate);
			}

			/* Match its characters one by one, which keeps `prev_c',
			   `next_c' and pos right. */
			ref = (const char *)string + so;
			ref_end = (const char *)string + eo;
			while (ref < ref_end) {
				ref += mbtowc(&ref_c, ref, MB_LEN_MAX);
				if (ref_c != (wchar_t)next_c &&
				    (!(tnfa->cflags & REG_ICASE) ||
				     (tre_toupper(ref_c) != (tre_cint_t)next_c &&
				      tre_tolower(ref_c) != (tre_cint_t)next_c)))
					goto backtrack;
				GET_NEXT_WCHAR();
			}
		} else {
			/* Check for end of string. */
			if (next_c == L'\0')
				goto backtrack;

			/* Read the next character. */
			GET_NEXT_WCHAR();
		}

		next_state = NULL;
		for (trans_i = state; trans_i->state; trans_i++) {
			if (trans_i->code_min <= (tre_cint_t)prev_c &&
			    trans_i->code_max >= (tre_cint_t)prev_c) {
				if (trans_i->assertions &&
				    (CHECK_ASSERTIONS(trans_i->assertions) ||
				     CHECK_CHAR_CLASSES(trans_i, tnfa,
							eflags))) {
					continue;
				}

				if (next_state == NULL) {
					/* First matching transition. */
					next_state = trans_i->state;
					next_tags = trans_i->tags;
				} else {
					/* Second matching transition.  We may
					   need to backtrack here to take this
					   transition instead of the first one,
					   so we push this transition in the
					   backtracking stack so we can jump
					   back here if needed. */
					BT_STACK_PUSH(pos, str_byte, 0,
						      trans_i->state,
						      0, next_c,
						      tags, mbstate);
					tre_set_tags(tnfa, trans_i->tags,
						     stack->item.tags,
						     tnfa->num_tags, pos, 0);
#if 0 /* XXX - it's important not to look at all transitions here to keep      \
	 the stack small! */
		  break;
#endif
				}
			}
		}

		if (next_state != NULL) {
			/* Matching transitions were found.  Take the first one.
			 */
			state = next_state;

			/* Update the tag values. */
			tre_set_tags(tnfa, next_tags, tags, tnfa->num_tags,
				     pos, 0);
		} else {
		backtrack:
			/* A matching transition was not found.  Try to
			 * backtrack. */
			while (stack->prev && stack->item.is_mark)
				stack = stack->prev;
			if (stack->prev) {
				BT_STACK_POP();
			} else if (match_eo < 0) {
				/* Try starting from a later position in the
				 * input string. */
				/* Check for end of string. */
				if (next_c_start == L'\0') {
					break;
				}
				next_c = next_c_start;
#ifdef TRE_MBSTATE
				mbstate = mbstate_start;
#endif /* TRE_MBSTATE */
				str_byte = str_byte_start;
				pos_add_next = str_byte - (const char *)string - pos_start;
				goto retry;
			} else {
				break;
			}
		}
	}

	ret = match_eo >= 0 ? REG_OK : REG_NOMATCH;
	*match_end_ofs = match_eo;

error_exit:
	tre_bt_mem_destroy(mem);
#ifndef TRE_USE_ALLOCA
	if (tags)
		xfree(tags);
	if (pmatch)
		xfree(pmatch);
#endif /* !TRE_USE_ALLOCA */

	return ret;
}

/***********************************************************************
 from regexec.c
***********************************************************************/

/* Fills the POSIX.2 regmatch_t array according to the TNFA tag and match
   endpoint values. */
static void
tre_fill_pmatch(size_t nmatch, regmatch_t pmatch[], int cflags,
		const tre_tnfa_t *tnfa, regoff_t *tags, regoff_t match_eo)
{
	tre_submatch_data_t *submatch_data;
	unsigned int i, j;
	int *parents;

	i = 0;
	if (match_eo >= 0 && !(cflags & REG_NOSUB)) {
		/* Construct submatch offsets from the tags. */
		submatch_data = tnfa->submatch_data;
		while (i < tnfa->num_submatches && i < nmatch) {
			/* A subexpression no path can take has no tags. */
			if (submatch_data[i].so_tag < 0) {
				pmatch[i].rm_so = pmatch[i].rm_eo = -1;
				i++;
				continue;
			}

			if (submatch_data[i].so_tag == tnfa->end_tag)
				pmatch[i].rm_so = match_eo;
			else
				pmatch[i].rm_so = tags[submatch_data[i].so_tag];

			if (submatch_data[i].eo_tag == tnfa->end_tag)
				pmatch[i].rm_eo = match_eo;
			else
				pmatch[i].rm_eo = tags[submatch_data[i].eo_tag];

			/* If either of the endpoints were not used, this
			   submatch was not part of the match. */
			if (pmatch[i].rm_so == -1 || pmatch[i].rm_eo == -1)
				pmatch[i].rm_so = pmatch[i].rm_eo = -1;

			i++;
		}
		/* Reset all submatches that are not within all of their parent
		   submatches. */
		i = 0;
		while (i < tnfa->num_submatches && i < nmatch) {
			if (pmatch[i].rm_eo == -1)
				assert(pmatch[i].rm_so == -1);
			assert(pmatch[i].rm_so <= pmatch[i].rm_eo);

			parents = submatch_data[i].parents;
			if (parents != NULL)
				for (j = 0; parents[j] >= 0; j++) {
					if (pmatch[i].rm_so <
						pmatch[parents[j]].rm_so ||
					    pmatch[i].rm_eo >
						pmatch[parents[j]].rm_eo)
						pmatch[i].rm_so =
						    pmatch[i].rm_eo = -1;
				}
			i++;
		}
	}

	while (i < nmatch) {
		pmatch[i].rm_so = -1;
		pmatch[i].rm_eo = -1;
		i++;
	}
}

/*
  Wrapper functions for POSIX compatible regexp matching.
*/

int
regexec(const regex_t *restrict preg, const char *restrict string,
	size_t nmatch, regmatch_t pmatch[restrict], int eflags)
{
	tre_tnfa_t *tnfa = (void *)preg->TRE_REGEX_T_FIELD;
	reg_errcode_t status;
	regoff_t *tags = NULL, eo;
	int num_tags;
	char *bounded = NULL;
	regoff_t base = 0;
	if (eflags & REG_STARTEND) {
		size_t length;
		if (nmatch == 0 || pmatch == NULL || pmatch[0].rm_so < 0 ||
		    pmatch[0].rm_eo < pmatch[0].rm_so ||
		    (size_t)pmatch[0].rm_eo > strlen(string))
			return REG_NOMATCH;
		base = pmatch[0].rm_so;
		length = (size_t)(pmatch[0].rm_eo - pmatch[0].rm_so);
		bounded = malloc(length + 1U);
		if (bounded == NULL)
			return REG_ESPACE;
		memcpy(bounded, string + base, length);
		bounded[length] = '\0';
		string = bounded;
		eflags &= ~REG_STARTEND;
	}
	if (tnfa->cflags & REG_NOSUB)
		nmatch = 0;
	if (tnfa->num_tags > 0 && nmatch > 0) {
		tags = xmalloc(sizeof(*tags) * tnfa->num_tags);
		if (tags == NULL) {
			free(bounded);
			return REG_ESPACE;
		}
	}

	/* Dispatch to the appropriate matcher. */
	if (tnfa->have_backrefs) {
		/* The regex has back references, use the backtracking matcher.
		 */
		status =
		    tre_tnfa_run_backtrack(tnfa, string, tags, eflags, &eo);
	} else {
		/* Exact matching, no back references, use the parallel matcher.
		 */
		num_tags = tnfa->num_tags;

		/* The whole match alone needs its start, which is the first
		   tag; the other tags only choose between the paths inside. */
		if (nmatch == 1 && !(tnfa->cflags & REG_MINIMAL) && num_tags > 1)
			num_tags = 1;

		status = tre_tnfa_run_parallel(tnfa, string, tags, num_tags,
					       eflags, &eo);
	}

	if (status == REG_OK) {
		size_t index;
		tre_fill_pmatch(nmatch, pmatch, tnfa->cflags, tnfa, tags, eo);
		if (base != 0)
			for (index = 0; index < nmatch; index++)
				if (pmatch[index].rm_so >= 0) {
					pmatch[index].rm_so += base;
					pmatch[index].rm_eo += base;
				}
	}
	if (tags)
		xfree(tags);
	free(bounded);
	return status;
}
