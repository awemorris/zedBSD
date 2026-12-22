/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Computing the styles ahead of the walks that need them (ahead.h).
 */

#include "layout/layout.h"
#include "layout/ahead.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The constants of the 64-bit FNV-1a hash of the marks on the nodes. */
#define AHEAD_HASH_BASIS 0xcbf29ce484222325ULL
#define AHEAD_HASH_PRIME 0x100000001b3ULL

/* How many styles a lane computed that came out different from the engine's are told on standard error in a pass. */
#define AHEAD_DIFFERS_TOLD 8U

/* The marks a selector leaves on a node when it asks of the node's place or of its :has(): what the hash of the marks takes in. */
#define AHEAD_NODE_MARKS (DOM_NODE_PLACE_FIRST | DOM_NODE_PLACE_LAST | DOM_NODE_PLACE_TYPE_FIRST | DOM_NODE_PLACE_TYPE_LAST | \
	DOM_NODE_PLACE_PREVIOUS | DOM_NODE_PLACE_PREVIOUS2 | DOM_NODE_PLACE_PRECEDING | DOM_NODE_PLACE_SCAN | \
	DOM_NODE_PLACE_OF | DOM_NODE_PLACE_FROM_END | DOM_NODE_HAS_ASKED)

/*
 * What a pass counted: the styles computed on a lane, how many of them were given up and why, and what the walk did
 * with them.  Its meanings in inline mode:
 *  - computed: styles computed on a lane
 *  - compared: lane styles compared with the engine's own
 *  - lane_differs: of those, the ones that differed
 *  - consumed: lane styles committed (the elements with motions)
 *  - own: styles the engine computed (those compared are among them)
 *  - hits: styles the engine gave from the ones it kept
 * The root of a build, which a lane never computes, is among the unvisited ones.
 */
struct ahead_counts {
	uint64_t computed;
	uint64_t kept;
	uint64_t stopped;
	uint64_t stops[CSS_STOPS];
	uint64_t failed;
	uint64_t hits;
	uint64_t consumed;
	uint64_t own;
	uint64_t compared;
	uint64_t lane_differs;
	uint64_t mispredicted;
	uint64_t parent_differs;
	uint64_t unused;
	uint64_t unvisited;
	uint64_t capped;
	uint64_t skipped;
	uint64_t discarded;
	uint64_t lane_violations;
	size_t bytes;
	uint64_t results_max;
	int64_t us;
};

/*
 * One pass's computing ahead: how it was asked for, what the engine's log held when it began, the buffer inline mode
 * computes into, and what the pass counted.  It lives from the pass's open to its close.
 */
struct layout_ahead {
	struct css_engine *css;
	struct dom_document *document;
	enum layout_ahead_pass pass;
	enum layout_ahead_mode mode;
	int log;
	int images;
	/* Whether the engine kept no style when a build began: only then can the styles all be computed ahead. */
	int fresh;
	/* How many differences between a lane's style and the engine's were told. */
	unsigned differs_told;
	/* The style and the record of a lane's computation in inline mode; they stay here, not on the stack, which a worker's is small. */
	struct css_style lane_style;
	struct css_cascade_record lane_record;
	struct ahead_counts counts;
};

static enum layout_ahead_mode ahead_mode_read(void);
static int ahead_log_read(void);
static int ahead_lane(struct layout_ahead *ahead, struct css_engine *css, struct dom_element *element, const struct css_style *parent);
static void ahead_compare(struct layout_ahead *ahead, const struct dom_element *element, const struct css_style *style);
static void ahead_hash_word(uint64_t *hash, uint32_t value);
static void ahead_hash_tree(uint64_t *hash, const struct dom_node *root);
static const char *ahead_mode_name(enum layout_ahead_mode mode);

/*
 * Opens a pass's computing ahead.
 */
int
layout_ahead_open(
	struct css_engine *css,
	struct dom_document *document,
	enum layout_ahead_pass pass,
	int images,
	struct layout_ahead **ahead)
{
	struct layout_ahead *opened;
	enum layout_ahead_mode mode;
	int log;

	/* Nothing is done when the styles are not computed ahead and no log is asked for. */
	*ahead = NULL;
	mode = ahead_mode_read();
	log = ahead_log_read();
	if (mode == LAYOUT_AHEAD_OFF && log == 0)
		return 0;

	/* Allocates the pass's state. */
	opened = calloc(1, sizeof(*opened));
	if (opened == NULL)
		return ENOMEM;

	/* Notes how the pass was asked for, and whether the engine keeps no style yet (before anything is computed: the root's commit would keep one). */
	opened->css = css;
	opened->document = document;
	opened->pass = pass;
	opened->mode = mode;
	opened->log = log;
	opened->images = images;
	opened->fresh = 0;
	if (pass == LAYOUT_AHEAD_BUILD && css_engine_kept_styles(css) == 0U)
		opened->fresh = 1;

	/* The engine's log of the styles given and committed in this pass. */
	if (log != 0)
		css_engine_style_log_begin(css, log);

	/* Succeeded: the pass has its computing ahead. */
	*ahead = opened;
	return 0;
}

/*
 * Closes a pass's computing ahead.
 */
void
layout_ahead_close(
	struct layout_ahead *ahead)
{
	const struct ahead_counts *counts;
	uint64_t entries;
	uint64_t hash;
	uint64_t marks;

	/* A NULL ahead is nothing to close. */
	if (ahead == NULL)
		return;

	/* The log of what the engine gave and committed, and the marks the cascades left on the nodes. */
	if (ahead->log != 0) {
		css_engine_style_log_end(ahead->css, &entries, &hash);
		marks = AHEAD_HASH_BASIS;
		ahead_hash_tree(&marks, &ahead->document->node);
		fprintf(stderr, "layout-style-log: pass=%s mode=%s entries=%llu hash=%016llx dom=%016llx\n",
		    ahead->pass == LAYOUT_AHEAD_BUILD ? "build" : "restyle", ahead_mode_name(ahead->mode),
		    (unsigned long long)entries, (unsigned long long)hash, (unsigned long long)marks);

		/* What the pass counted. */
		counts = &ahead->counts;
		fprintf(stderr, "layout-style-ahead: pass=%s mode=%s computed=%llu kept=%llu stopped=%llu stop_container=%llu stop_clock=%llu "
		    "stop_visited=%llu stop_root=%llu stop_record=%llu stop_suppressed=%llu failed=%llu hits=%llu consumed=%llu own=%llu "
		    "compared=%llu lane_differs=%llu mispredicted=%llu parent_differs=%llu unused=%llu unvisited=%llu capped=%llu "
		    "skipped=%llu discarded=%llu lane_violations=%llu bytes=%zu results_max=%llu us=%lld\n",
		    ahead->pass == LAYOUT_AHEAD_BUILD ? "build" : "restyle", ahead_mode_name(ahead->mode),
		    (unsigned long long)counts->computed, (unsigned long long)counts->kept, (unsigned long long)counts->stopped,
		    (unsigned long long)counts->stops[CSS_STOP_CONTAINER], (unsigned long long)counts->stops[CSS_STOP_CLOCK],
		    (unsigned long long)counts->stops[CSS_STOP_VISITED], (unsigned long long)counts->stops[CSS_STOP_ROOT],
		    (unsigned long long)counts->stops[CSS_STOP_RECORD], (unsigned long long)counts->stops[CSS_STOP_SUPPRESSED],
		    (unsigned long long)counts->failed, (unsigned long long)counts->hits, (unsigned long long)counts->consumed,
		    (unsigned long long)counts->own, (unsigned long long)counts->compared, (unsigned long long)counts->lane_differs,
		    (unsigned long long)counts->mispredicted, (unsigned long long)counts->parent_differs, (unsigned long long)counts->unused,
		    (unsigned long long)counts->unvisited, (unsigned long long)counts->capped, (unsigned long long)counts->skipped,
		    (unsigned long long)counts->discarded, (unsigned long long)counts->lane_violations, counts->bytes,
		    (unsigned long long)counts->results_max, (long long)counts->us);
	}

	/* Frees the pass's state. */
	free(ahead);
}

/*
 * Gives an element its style for the building of the boxes.
 */
int
layout_ahead_compute(
	struct layout_ahead *ahead,
	struct css_engine *css,
	struct dom_element *element,
	const struct css_style *parent,
	struct css_style *style)
{
	int kept;
	int good;
	int moves;
	int error;

	/* Without a computing ahead, or with it off, the engine computes the style as it is asked. */
	if (ahead == NULL || ahead->mode == LAYOUT_AHEAD_OFF) {
		error = css_engine_compute(css, element, parent, style);
		if (error != 0)
			return error;
		return 0;
	}

	/* A lane does not compute the root, whose values are the engine's. */
	if (parent == NULL) {
		ahead->counts.own++;
		error = css_engine_compute(css, element, parent, style);
		if (error != 0)
			return error;
		return 0;
	}

	/* A style the engine keeps is given as it is. */
	kept = css_engine_kept(css, element, style);
	if (kept) {
		ahead->counts.hits++;
		return 0;
	}

	/* Animations suppressed on the thread leave values out that a lane would not: the engine computes. */
	if (css_animation_is_off()) {
		ahead->counts.own++;
		error = css_engine_compute(css, element, parent, style);
		if (error != 0)
			return error;
		return 0;
	}

	/* The style on a lane; one that is not to be used is computed by the engine. */
	good = ahead_lane(ahead, css, element, parent);
	if (!good) {
		ahead->counts.own++;
		error = css_engine_compute(css, element, parent, style);
		if (error != 0)
			return error;
		return 0;
	}

	/* The page's motions change a style after the cascade, so the lane's is not comparable: the lane's style is the one committed. */
	moves = css_engine_moves(css, element, &ahead->lane_style);
	if (moves) {
		*style = ahead->lane_style;
		ahead->counts.consumed++;
		error = css_engine_commit(css, element, style, &ahead->lane_record);
		if (error != 0)
			return error;
		return 0;
	}

	/* The engine's own style is the one used; the lane's is checked against it. */
	ahead->counts.own++;
	error = css_engine_compute(css, element, parent, style);
	if (error != 0)
		return error;
	ahead_compare(ahead, element, style);

	/* Succeeded: the engine's style, checked against the lane's. */
	return 0;
}

/*
 * Gives an element its style for the restyle walk.
 */
int
layout_ahead_restyle(
	struct layout_ahead *ahead,
	struct css_engine *css,
	struct dom_element *element,
	const struct css_style *parent,
	struct css_style *scratch,
	const struct css_style **style)
{
	int current;
	int good;
	int moves;
	int error;

	/* Without a computing ahead, or with it off, the engine brings the style current as it is asked. */
	if (ahead == NULL || ahead->mode == LAYOUT_AHEAD_OFF) {
		error = css_engine_restyle(css, element, parent, scratch, style);
		return error;
	}

	/* A style that is current is the one to give (the engine counts it). */
	current = css_engine_style_current(css, element);
	if (current) {
		ahead->counts.hits++;
		error = css_engine_restyle(css, element, parent, scratch, style);
		return error;
	}

	/* A lane does not compute the root, and computes nothing while animations are suppressed. */
	if (parent == NULL || css_animation_is_off()) {
		ahead->counts.own++;
		error = css_engine_restyle(css, element, parent, scratch, style);
		return error;
	}

	/* The style on a lane; one that is not to be used is computed by the engine. */
	good = ahead_lane(ahead, css, element, parent);
	if (!good) {
		ahead->counts.own++;
		error = css_engine_restyle(css, element, parent, scratch, style);
		return error;
	}

	/* The page's motions change a style after the cascade, so the lane's style is the one committed. */
	moves = css_engine_moves(css, element, &ahead->lane_style);
	if (moves) {
		*scratch = ahead->lane_style;
		ahead->counts.consumed++;
		error = css_engine_restyle_commit(css, element, scratch, &ahead->lane_record, style);
		return error;
	}

	/* The engine's own style is the one kept; the lane's is checked against it. */
	ahead->counts.own++;
	error = css_engine_restyle(css, element, parent, scratch, style);
	if (error != 0)
		return error;
	if (*style != NULL)
		ahead_compare(ahead, element, *style);

	/* Succeeded: the engine keeps the style. */
	return 0;
}

/* Reads how the styles are given (BROWSER_LAYOUT_STYLE_AHEAD); a value that is not a mode's name is the default. */
static enum layout_ahead_mode
ahead_mode_read(void)
{
	const char *value;

	/* The environment's choice, if it names a mode. */
	value = getenv("BROWSER_LAYOUT_STYLE_AHEAD");
	if (value != NULL && strcmp(value, "off") == 0)
		return LAYOUT_AHEAD_OFF;
	if (value != NULL && strcmp(value, "inline") == 0)
		return LAYOUT_AHEAD_INLINE;
	if (value != NULL && strcmp(value, "serial") == 0)
		return LAYOUT_AHEAD_SERIAL;

	/* The mode used when nothing is asked for. */
	return LAYOUT_AHEAD_DEFAULT;
}

/* Reads how much of the log of the styles is asked for (BROWSER_LAYOUT_STYLE_LOG: 1 the lines of a pass, 2 a line for each style too); anything else is 0. */
static int
ahead_log_read(void)
{
	const char *value;

	/* The environment's choice. */
	value = getenv("BROWSER_LAYOUT_STYLE_LOG");
	if (value != NULL && strcmp(value, "1") == 0)
		return 1;
	if (value != NULL && strcmp(value, "2") == 0)
		return 2;

	/* No log. */
	return 0;
}

/* Names a mode for the lines of the log. */
static const char *
ahead_mode_name(
	enum layout_ahead_mode mode)
{
	/* Each mode has its name. */
	if (mode == LAYOUT_AHEAD_INLINE)
		return "inline";
	if (mode == LAYOUT_AHEAD_SERIAL)
		return "serial";
	return "off";
}

/*
 * Computes an element's style on a lane of its own into the pass's buffer.  Returns 1 when the style is good, and 0
 * when it is not to be used (the lane did not open, wrote what it should not have, failed or gave up), which it counts.
 */
static int
ahead_lane(
	struct layout_ahead *ahead,
	struct css_engine *css,
	struct dom_element *element,
	const struct css_style *parent)
{
	struct css_lane *lane;
	int cascade_error;
	int closed;
	int error;

	/* A lane for this style. */
	error = css_lane_open(css, &lane);
	if (error != 0)
		return 0;

	/* The cascade on it, and the check that it left the engine's shared part as it found it. */
	cascade_error = css_lane_cascade(lane, element, parent, &ahead->lane_style, &ahead->lane_record);
	closed = css_lane_close(lane);
	ahead->counts.computed++;

	/* A lane that wrote the engine's fields gives nothing that can be used. */
	if (closed != 0) {
		ahead->counts.lane_violations++;
		return 0;
	}

	/* A cascade that failed. */
	if (cascade_error != 0) {
		ahead->counts.failed++;
		return 0;
	}

	/* A cascade that gave up, and why. */
	if (ahead->lane_record.stop != CSS_STOP_NONE) {
		ahead->counts.stopped++;
		if (ahead->lane_record.stop > 0 && ahead->lane_record.stop < CSS_STOPS)
			ahead->counts.stops[ahead->lane_record.stop]++;
		return 0;
	}

	/* Succeeded: the style in the buffer is good. */
	return 1;
}

/* Compares the style a lane computed with the one the engine computed for the same element, and tells the first differences. */
static void
ahead_compare(
	struct layout_ahead *ahead,
	const struct dom_element *element,
	const struct css_style *style)
{
	int same;

	/* One more style compared. */
	ahead->counts.compared++;
	same = css_style_equal(&ahead->lane_style, style);
	if (same)
		return;

	/* A difference is a fault of the lane (or of what it shares); the first ones are told. */
	ahead->counts.lane_differs++;
	if (ahead->differs_told < AHEAD_DIFFERS_TOLD) {
		ahead->differs_told++;
		fprintf(stderr, "css-lane: differs from the engine tag=%d ns=%d\n", (int)element->tag, (int)element->ns);
	}
}

/* Mixes a 32-bit value, as four bytes (the low one first), into a 64-bit FNV-1a hash. */
static void
ahead_hash_word(
	uint64_t *hash,
	uint32_t value)
{
	int byte;

	/* Each byte of the word. */
	for (byte = 0; byte < 4; byte++) {
		*hash ^= (uint64_t)(value & 0xffU);
		*hash *= AHEAD_HASH_PRIME;
		value >>= 8;
	}
}

/*
 * Mixes the marks of every node of a tree into a hash: the node, then the tree of its shadow root when it is an element
 * with one, then its children.  The tree's own nodes are walked without recursion; only a shadow tree inside it is.
 */
static void
ahead_hash_tree(
	uint64_t *hash,
	const struct dom_node *root)
{
	const struct dom_element *element;
	const struct dom_node *node;

	/* Each node of the tree, in the order of the document. */
	node = root;
	while (node != NULL) {
		/* The marks the cascades left on it, and an element's anchor option. */
		ahead_hash_word(hash, node->flags & AHEAD_NODE_MARKS);
		if (node->type == DOM_ELEMENT) {
			element = (const struct dom_element *)node;
			ahead_hash_word(hash, (uint32_t)element->anchor_last);
			if (element->shadow_root != NULL)
				ahead_hash_tree(hash, element->shadow_root);
		}

		/* Down to the first child, or on to the next node that is not below the root. */
		if (node->first_child != NULL) {
			node = node->first_child;
			continue;
		}
		while (node != root && node->next == NULL)
			node = node->parent;
		if (node == root)
			break;
		node = node->next;
	}
}
