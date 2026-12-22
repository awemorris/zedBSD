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
#include "layout/profile.h"
#include "base/stats.h"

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

/* How many elements the table of a pass's slots holds at first (a power of two); it doubles when half full. */
#define AHEAD_TABLE_INITIAL 1024U

/* The hash of an element's address in the table of slots (the engine's own table of styles hashes the same way). */
#define AHEAD_TABLE_MULTIPLIER 0x9e3779b97f4a7c15ULL

/*
 * What a pass counted: the styles computed on a lane, how many of them were given up and why, and what the walk did
 * with them.  Its meanings in inline mode:
 *  - computed: styles computed on a lane
 *  - compared: lane styles compared with the engine's own
 *  - lane_differs: of those, the ones that differed
 *  - consumed: lane styles committed (the elements with motions)
 *  - own: styles the engine computed (those compared are among them)
 *  - hits: styles the engine gave from the ones it kept
 * In serial mode:
 *  - computed: styles computed on the lane by the walk that computes ahead; kept: styles it predicted to be given from the kept ones
 *  - stopped, failed: styles the lane gave up or could not make (the elements below them are left to the pass: unvisited)
 *  - hits: styles the engine gave from the ones it kept; consumed: styles computed ahead that were committed
 *  - own: styles the engine computed; of them mispredicted: the slot was predicted kept, or computed from another parent style
 *    (parent_differs); unvisited: no slot (the walk did not reach the element)
 *  - unused: styles computed ahead that were not committed
 * The root, which a lane never computes, is among the unvisited ones.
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

/* What the walk that computes ahead knows of an element. */
enum ahead_state {
	AHEAD_ROOT,		/* the root of the pass: its style was given by the walk that keeps the styles */
	AHEAD_KEPT,		/* the engine keeps a style that is current and the prediction is that the walk gets it */
	AHEAD_COMPUTED,		/* computed on the lane */
	AHEAD_STOPPED,		/* the lane gave it up */
	AHEAD_FAILED		/* no memory, or the lane failed */
};

/* What the walk that keeps the styles did with an element (AHEAD_UNSET: it did not ask for it). */
enum ahead_outcome {
	AHEAD_UNSET,
	AHEAD_HIT,		/* the engine gave its kept style */
	AHEAD_CONSUMED,		/* the style computed ahead was committed */
	AHEAD_OWN		/* the engine computed the style itself */
};

/* A style computed ahead with what its cascade left for css_engine_commit; it is never written after it was made. */
struct ahead_result {
	struct css_style style;
	struct css_cascade_record record;
};

/* An element of the walk that computes ahead (in the arena of the pass). */
struct ahead_slot {
	const struct dom_element *element;
	/* The flat parent's slot (the root's own for the root's children). */
	const struct ahead_slot *parent;
	/* The style the children were computed from (NULL: none were). */
	const struct css_style *children;
	struct ahead_result *result;
	unsigned char state;
	/* Whether the commit of this element retires the styles the engine keeps for what inherits from it. */
	unsigned char retires;
	unsigned char outcome;
	unsigned char stop;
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
	/* The times of the cascade go to the profile (NULL: not measured); whether the parts of the build are measured. */
	struct css_cascade_times *times;
	int profile;
	/* Whether the walk that computes ahead ran and its slots may be used. */
	int ran;
	/* The style and the record of a lane's computation in inline mode; they stay here, not on the stack, which a worker's is small. */
	struct css_style lane_style;
	struct css_cascade_record lane_record;
	/* The walk that computes ahead: its lane (only while it runs), the root, the slots (by element) and the arena they and their results are in. */
	struct css_lane *lane;
	const struct dom_element *root;
	struct ahead_slot **table;
	size_t capacity;
	size_t count;
	struct wb_arena arena;
	int arena_used;
	size_t taken;
	struct ahead_slot root_slot;
	/* Stands for the slot of a host that was not visited: the styles of its light children are not predicted kept. */
	struct ahead_slot unknown_host;
	struct ahead_counts counts;
};

static enum layout_ahead_mode ahead_mode_read(void);
static int ahead_log_read(void);
static int ahead_compute_plain(struct layout_ahead *ahead, struct css_engine *css, struct dom_element *element, const struct css_style *parent, struct css_style *style, enum layout_construct_part *part);
static int ahead_compute_inline(struct layout_ahead *ahead, struct css_engine *css, struct dom_element *element, const struct css_style *parent, struct css_style *style, enum layout_construct_part *part);
static int ahead_compute_serial(struct layout_ahead *ahead, struct css_engine *css, struct dom_element *element, const struct css_style *parent, struct css_style *style, enum layout_construct_part *part);
static int ahead_restyle_inline(struct layout_ahead *ahead, struct css_engine *css, struct dom_element *element, const struct css_style *parent, struct css_style *scratch, const struct css_style **style);
static int ahead_restyle_serial(struct layout_ahead *ahead, struct css_engine *css, struct dom_element *element, const struct css_style *parent, struct css_style *scratch, const struct css_style **style);
static int ahead_lane(struct layout_ahead *ahead, struct css_engine *css, struct dom_element *element, const struct css_style *parent);
static void ahead_compare(struct layout_ahead *ahead, const struct dom_element *element, const struct css_style *style);
static int ahead_parent_ok(const struct ahead_slot *slot, const struct css_style *parent);
static void ahead_count_unconsumed(struct layout_ahead *ahead, struct ahead_slot *slot);
static struct ahead_slot *ahead_find(struct layout_ahead *ahead, const struct dom_element *element);
static struct ahead_slot *ahead_slot_new(struct layout_ahead *ahead, const struct dom_element *element, const struct ahead_slot *parent);
static int ahead_table_grow(struct layout_ahead *ahead);
static size_t ahead_hash(const struct dom_element *element);
static void *ahead_alloc(struct layout_ahead *ahead, size_t size, int zero);
static void ahead_children_walk(struct layout_ahead *ahead, struct dom_node *node, const struct ahead_slot *slot, const struct css_style *style, int depth);
static void ahead_child(struct layout_ahead *ahead, struct dom_node *node, const struct ahead_slot *slot, const struct css_style *style, const struct ahead_slot *host_slot, int depth);
static void ahead_element(struct layout_ahead *ahead, struct dom_element *element, const struct ahead_slot *parent_slot, const struct css_style *parent_style, const struct ahead_slot *host_slot, int depth);
static int ahead_children_wanted(const struct layout_ahead *ahead, const struct dom_element *element, const struct css_style *given);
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
	int profile;
	int log;

	/* Nothing is done when the styles are not computed ahead, no log is asked for and no part of the build is measured. */
	*ahead = NULL;
	mode = ahead_mode_read();
	log = ahead_log_read();
	profile = 0;
	if (pass == LAYOUT_AHEAD_BUILD)
		profile = layout_profile_on();
	if (mode == LAYOUT_AHEAD_OFF && log == 0 && !profile)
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
	opened->profile = profile;
	opened->fresh = 0;
	if (pass == LAYOUT_AHEAD_BUILD && css_engine_kept_styles(css) == 0U)
		opened->fresh = 1;
	opened->unknown_host.retires = 1;

	/* The engine's log of the styles given and committed in this pass. */
	if (log != 0)
		css_engine_style_log_begin(css, log);

	/* The times of the cascades the build asks for go to the profile. */
	if (profile) {
		opened->times = layout_profile_cascade_times();
		css_engine_set_times(css, opened->times);
	}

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
	struct ahead_counts *counts;
	uint64_t entries;
	uint64_t hash;
	uint64_t marks;
	size_t at;

	/* A NULL ahead is nothing to close. */
	if (ahead == NULL)
		return;
	counts = &ahead->counts;

	/* The slots of the walk that computes ahead the walk that keeps the styles did not take, and how much memory they held. */
	if (ahead->table != NULL) {
		for (at = 0; at < ahead->capacity; at++) {
			if (ahead->table[at] != NULL)
				ahead_count_unconsumed(ahead, ahead->table[at]);
		}
	}
	if (ahead->arena_used)
		counts->bytes = wb_arena_bytes(&ahead->arena);

	/* The log of what the engine gave and committed, and the marks the cascades left on the nodes. */
	if (ahead->log != 0) {
		css_engine_style_log_end(ahead->css, &entries, &hash);
		marks = AHEAD_HASH_BASIS;
		ahead_hash_tree(&marks, &ahead->document->node);
		fprintf(stderr, "layout-style-log: pass=%s mode=%s entries=%llu hash=%016llx dom=%016llx\n",
		    ahead->pass == LAYOUT_AHEAD_BUILD ? "build" : "restyle", ahead_mode_name(ahead->mode),
		    (unsigned long long)entries, (unsigned long long)hash, (unsigned long long)marks);

		/* What the pass counted. */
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

	/* The process's counters get what the pass counted. */
	wb_stats_add(WB_STAT_LAYOUT_STYLE_AHEAD_US, counts->us);
	wb_stats_add(WB_STAT_LAYOUT_STYLE_AHEAD_COMPUTED_COUNT, (int64_t)counts->computed);
	wb_stats_add(WB_STAT_LAYOUT_STYLE_AHEAD_KEPT_COUNT, (int64_t)counts->kept);
	wb_stats_add(WB_STAT_LAYOUT_STYLE_AHEAD_STOPPED_COUNT, (int64_t)counts->stopped);
	wb_stats_add(WB_STAT_LAYOUT_STYLE_AHEAD_CONSUMED_COUNT, (int64_t)counts->consumed);
	wb_stats_add(WB_STAT_LAYOUT_STYLE_AHEAD_MISPREDICTED_COUNT, (int64_t)counts->mispredicted);
	wb_stats_add(WB_STAT_LAYOUT_STYLE_AHEAD_UNUSED_COUNT, (int64_t)counts->unused);
	wb_stats_add(WB_STAT_LAYOUT_STYLE_AHEAD_UNVISITED_COUNT, (int64_t)counts->unvisited);
	wb_stats_add(WB_STAT_LAYOUT_STYLE_AHEAD_FAILED_COUNT, (int64_t)counts->failed);

	/* The times of the cascades are the engine's own again. */
	if (ahead->times != NULL)
		css_engine_set_times(ahead->css, NULL);

	/* Frees the pass's state. */
	if (ahead->arena_used)
		wb_arena_release(&ahead->arena);
	free(ahead->table);
	free(ahead);
}

/* Tells how the styles are given in a pass. */
enum layout_ahead_mode
layout_ahead_mode_of(
	const struct layout_ahead *ahead)
{
	if (ahead == NULL)
		return LAYOUT_AHEAD_OFF;
	return ahead->mode;
}

/*
 * Computes ahead the styles of the elements below the root.
 */
void
layout_ahead_run(
	struct layout_ahead *ahead,
	struct dom_element *root,
	const struct css_style *children,
	int depth)
{
	struct css_lane *lane;
	int64_t began;
	int closed;
	int off;
	int error;

	/* Only serial mode computes ahead, once in a pass, and not while animations are suppressed on the thread (a lane leaves values out then). */
	if (ahead == NULL || ahead->mode != LAYOUT_AHEAD_SERIAL || ahead->table != NULL)
		return;
	off = css_animation_is_off();
	if (off)
		return;

	/* A build computes ahead only when the engine kept no style: the other styles are mostly kept already. */
	if (ahead->pass == LAYOUT_AHEAD_BUILD && !ahead->fresh) {
		ahead->counts.skipped++;
		return;
	}

	/* The lane the styles are computed on, and the table of the slots. */
	began = wb_stats_now_us();
	error = css_lane_open(ahead->css, &lane);
	if (error != 0)
		return;
	if (ahead->times != NULL)
		css_lane_set_times(lane, ahead->times);
	wb_arena_init(&ahead->arena, 0);
	ahead->arena_used = 1;
	ahead->table = calloc(AHEAD_TABLE_INITIAL, sizeof(*ahead->table));
	if (ahead->table == NULL) {
		(void)css_lane_close(lane);
		return;
	}
	ahead->capacity = AHEAD_TABLE_INITIAL;

	/* The root's own slot: its children are computed from the style the pass gave them. */
	ahead->root = root;
	ahead->root_slot.element = root;
	ahead->root_slot.state = AHEAD_ROOT;
	ahead->root_slot.outcome = AHEAD_HIT;
	ahead->root_slot.children = children;
	ahead->lane = lane;

	/* The walk, as the pass walks the flat tree. */
	ahead_children_walk(ahead, &root->node, &ahead->root_slot, children, depth);
	ahead->lane = NULL;
	ahead->counts.results_max = ahead->counts.computed;

	/* A lane that wrote the engine's fields gave nothing that can be used: the pass computes every style itself. */
	closed = css_lane_close(lane);
	if (closed != 0) {
		ahead->counts.lane_violations++;
		ahead->counts.discarded = 1;
	} else {
		ahead->ran = 1;
	}
	ahead->counts.us += wb_stats_now_us() - began;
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
	enum layout_construct_part part;
	int64_t started;
	int error;

	/* Without a computing ahead the engine computes the style as it is asked. */
	if (ahead == NULL)
		return css_engine_compute(css, element, parent, style);

	/* How the pass was asked to give the styles; the part of the build this one is counted in is told by the way it was given. */
	started = 0;
	if (ahead->profile)
		started = layout_profile_construct_start();
	part = LAYOUT_CONSTRUCT_MISS;
	if (ahead->mode == LAYOUT_AHEAD_SERIAL)
		error = ahead_compute_serial(ahead, css, element, parent, style, &part);
	else if (ahead->mode == LAYOUT_AHEAD_INLINE)
		error = ahead_compute_inline(ahead, css, element, parent, style, &part);
	else
		error = ahead_compute_plain(ahead, css, element, parent, style, &part);
	if (ahead->profile)
		layout_profile_construct_add(part, started);
	return error;
}

/* The engine computes the style (mode off, with a log or a profile): what it keeps is told apart from what it computes only for the profile. */
static int
ahead_compute_plain(
	struct layout_ahead *ahead,
	struct css_engine *css,
	struct dom_element *element,
	const struct css_style *parent,
	struct css_style *style,
	enum layout_construct_part *part)
{
	int kept;
	int error;

	/* The kept style is what the engine would give first (a miss changes nothing). */
	if (ahead->profile) {
		kept = css_engine_kept(css, element, style);
		if (kept) {
			ahead->counts.hits++;
			*part = LAYOUT_CONSTRUCT_KEPT;
			return 0;
		}
	}

	/* The engine computes. */
	ahead->counts.own++;
	error = css_engine_compute(css, element, parent, style);
	return error;
}

/* Each style that is not kept is computed on a lane as a check, and the engine's own is the one used. */
static int
ahead_compute_inline(
	struct layout_ahead *ahead,
	struct css_engine *css,
	struct dom_element *element,
	const struct css_style *parent,
	struct css_style *style,
	enum layout_construct_part *part)
{
	int kept;
	int good;
	int moves;
	int off;
	int error;

	/* A lane does not compute the root, whose values are the engine's. */
	if (parent == NULL) {
		ahead->counts.own++;
		error = css_engine_compute(css, element, parent, style);
		return error;
	}

	/* A style the engine keeps is given as it is. */
	kept = css_engine_kept(css, element, style);
	if (kept) {
		ahead->counts.hits++;
		*part = LAYOUT_CONSTRUCT_KEPT;
		return 0;
	}

	/* Animations suppressed on the thread leave values out that a lane would not: the engine computes. */
	off = css_animation_is_off();
	if (off) {
		ahead->counts.own++;
		error = css_engine_compute(css, element, parent, style);
		return error;
	}

	/* The style on a lane; one that is not to be used is computed by the engine. */
	good = ahead_lane(ahead, css, element, parent);
	if (!good) {
		ahead->counts.own++;
		error = css_engine_compute(css, element, parent, style);
		return error;
	}

	/* The page's motions change a style after the cascade, so the lane's is not comparable: the lane's style is the one committed. */
	moves = css_engine_moves(css, element, &ahead->lane_style);
	if (moves) {
		*style = ahead->lane_style;
		ahead->counts.consumed++;
		*part = LAYOUT_CONSTRUCT_COMMIT;
		error = css_engine_commit(css, element, style, &ahead->lane_record);
		return error;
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
 * The styles were computed ahead on one lane: the style is the kept one, or the one computed ahead when the style it
 * was computed from is the parent's, or one the engine computes now.
 */
static int
ahead_compute_serial(
	struct layout_ahead *ahead,
	struct css_engine *css,
	struct dom_element *element,
	const struct css_style *parent,
	struct css_style *style,
	enum layout_construct_part *part)
{
	struct ahead_slot *slot;
	int hit;
	int usable;
	int off;
	int error;

	/* The root is not computed ahead: it is the one style the walk that computes ahead starts from. */
	if (parent == NULL) {
		ahead->counts.own++;
		ahead->counts.unvisited++;
		error = css_engine_compute(css, element, parent, style);
		return error;
	}

	/* Nothing was computed ahead (it was skipped, or a lane's writes made it useless), or animations are suppressed now (a lane computed them): the engine computes. */
	off = css_animation_is_off();
	if (!ahead->ran || off) {
		ahead->counts.own++;
		error = css_engine_compute(css, element, parent, style);
		return error;
	}

	/* A style the engine keeps is given as it is. */
	slot = ahead_find(ahead, element);
	hit = css_engine_kept(css, element, style);
	if (hit) {
		if (slot != NULL)
			slot->outcome = AHEAD_HIT;
		ahead->counts.hits++;
		*part = LAYOUT_CONSTRUCT_KEPT;
		return 0;
	}

	/* The style computed ahead, when it was computed from the style the parent has now. */
	if (slot != NULL && slot->state == AHEAD_COMPUTED) {
		usable = ahead_parent_ok(slot, parent);
		if (usable) {
			*style = slot->result->style;
			slot->outcome = AHEAD_CONSUMED;
			ahead->counts.consumed++;
			*part = LAYOUT_CONSTRUCT_COMMIT;
			error = css_engine_commit(css, element, style, &slot->result->record);
			return error;
		}
	}

	/* The prediction was wrong, or there was none: the engine computes, and it is told why. */
	if (slot == NULL) {
		ahead->counts.unvisited++;
	} else if (slot->state == AHEAD_KEPT) {
		ahead->counts.mispredicted++;
	} else if (slot->state == AHEAD_COMPUTED) {
		ahead->counts.mispredicted++;
		ahead->counts.parent_differs++;
	}
	if (slot != NULL)
		slot->outcome = AHEAD_OWN;
	ahead->counts.own++;
	error = css_engine_compute(css, element, parent, style);
	return error;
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
	int error;

	/* Without a computing ahead, or with it off, the engine brings the style current as it is asked. */
	if (ahead == NULL || ahead->mode == LAYOUT_AHEAD_OFF) {
		error = css_engine_restyle(css, element, parent, scratch, style);
		return error;
	}
	if (ahead->mode == LAYOUT_AHEAD_SERIAL) {
		error = ahead_restyle_serial(ahead, css, element, parent, scratch, style);
		return error;
	}
	error = ahead_restyle_inline(ahead, css, element, parent, scratch, style);
	return error;
}

/* Each style that is not current is computed on a lane as a check, and the engine's own is the one kept. */
static int
ahead_restyle_inline(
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
	int off;
	int error;

	/* A style that is current is the one to give (the engine counts it). */
	current = css_engine_style_current(css, element);
	if (current) {
		ahead->counts.hits++;
		error = css_engine_restyle(css, element, parent, scratch, style);
		return error;
	}

	/* A lane does not compute the root, and computes nothing while animations are suppressed. */
	off = css_animation_is_off();
	if (parent == NULL || off) {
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

/* The styles were computed ahead on one lane: a style that is current stays, one computed ahead is committed when its parent's style is the one it was computed from. */
static int
ahead_restyle_serial(
	struct layout_ahead *ahead,
	struct css_engine *css,
	struct dom_element *element,
	const struct css_style *parent,
	struct css_style *scratch,
	const struct css_style **style)
{
	struct ahead_slot *slot;
	int current;
	int usable;
	int off;
	int error;

	/* The root is not computed ahead; nor is anything when no lane's result can be used, or animations are suppressed now (a lane computed them). */
	if (parent == NULL) {
		ahead->counts.own++;
		ahead->counts.unvisited++;
		error = css_engine_restyle(css, element, parent, scratch, style);
		return error;
	}
	off = css_animation_is_off();
	if (!ahead->ran || off) {
		ahead->counts.own++;
		error = css_engine_restyle(css, element, parent, scratch, style);
		return error;
	}

	/* A style that is current is the one to give (the engine counts it). */
	slot = ahead_find(ahead, element);
	current = css_engine_style_current(css, element);
	if (current) {
		if (slot != NULL)
			slot->outcome = AHEAD_HIT;
		ahead->counts.hits++;
		error = css_engine_restyle(css, element, parent, scratch, style);
		return error;
	}

	/* The style computed ahead, when it was computed from the style the parent has now. */
	if (slot != NULL && slot->state == AHEAD_COMPUTED) {
		usable = ahead_parent_ok(slot, parent);
		if (usable) {
			*scratch = slot->result->style;
			slot->outcome = AHEAD_CONSUMED;
			ahead->counts.consumed++;
			error = css_engine_restyle_commit(css, element, scratch, &slot->result->record, style);
			return error;
		}
	}

	/* The prediction was wrong, or there was none: the engine computes, and it is told why. */
	if (slot == NULL) {
		ahead->counts.unvisited++;
	} else if (slot->state == AHEAD_KEPT) {
		ahead->counts.mispredicted++;
	} else if (slot->state == AHEAD_COMPUTED) {
		ahead->counts.mispredicted++;
		ahead->counts.parent_differs++;
	}
	if (slot != NULL)
		slot->outcome = AHEAD_OWN;
	ahead->counts.own++;
	error = css_engine_restyle(css, element, parent, scratch, style);
	return error;
}

/*
 * Tells whether the style computed ahead for a slot's element was computed from the style its parent has now.  A parent
 * whose style the engine kept is trusted only when the walk took it as it was kept: the walk that computes it again
 * writes the place the slot's children point to.
 */
static int
ahead_parent_ok(
	const struct ahead_slot *slot,
	const struct css_style *parent)
{
	const struct ahead_slot *up;
	int same;

	/* A parent whose children were not computed from a style gave none to this one. */
	up = slot->parent;
	if (up == NULL || up->children == NULL)
		return 0;

	/* The root's style is the one the pass gave. */
	if (up->state == AHEAD_ROOT)
		return up->children == parent;

	/* A kept style that the walk took as it was kept, or a style computed ahead: the same content. */
	if (up->state == AHEAD_KEPT && up->outcome != AHEAD_HIT)
		return 0;
	if (up->state != AHEAD_KEPT && up->state != AHEAD_COMPUTED)
		return 0;
	if (up->children == parent)
		return 1;
	same = memcmp(up->children, parent, sizeof(*parent)) == 0;
	return same;
}

/* Counts a slot whose style was computed ahead and not committed. */
static void
ahead_count_unconsumed(
	struct layout_ahead *ahead,
	struct ahead_slot *slot)
{
	if (slot->state == AHEAD_COMPUTED && slot->outcome != AHEAD_CONSUMED)
		ahead->counts.unused++;
}

/* The slot of an element, or NULL when the walk that computes ahead did not visit it. */
static struct ahead_slot *
ahead_find(
	struct layout_ahead *ahead,
	const struct dom_element *element)
{
	struct ahead_slot *slot;
	size_t mask;
	size_t at;

	/* The root is not in the table. */
	if (ahead->table == NULL)
		return NULL;
	if (element == ahead->root)
		return &ahead->root_slot;

	/* Linear probing from the element's place. */
	mask = ahead->capacity - 1U;
	at = ahead_hash(element) & mask;
	while (ahead->table[at] != NULL) {
		slot = ahead->table[at];
		if (slot->element == element)
			return slot;
		at = (at + 1U) & mask;
	}
	return NULL;
}

/* Makes the slot of an element (NULL for no memory, or when it has one already). */
static struct ahead_slot *
ahead_slot_new(
	struct layout_ahead *ahead,
	const struct dom_element *element,
	const struct ahead_slot *parent)
{
	struct ahead_slot *slot;
	size_t mask;
	size_t at;
	int grown;

	/* The table keeps at most half full. */
	if ((ahead->count + 1U) * 2U > ahead->capacity) {
		grown = ahead_table_grow(ahead);
		if (!grown)
			return NULL;
	}

	/* An element the walk reached twice (a slot that stands twice) keeps its first slot. */
	mask = ahead->capacity - 1U;
	at = ahead_hash(element) & mask;
	while (ahead->table[at] != NULL) {
		if (ahead->table[at]->element == element)
			return NULL;
		at = (at + 1U) & mask;
	}
	slot = ahead_alloc(ahead, sizeof(*slot), 1);
	if (slot == NULL)
		return NULL;
	slot->element = element;
	slot->parent = parent;
	ahead->table[at] = slot;
	ahead->count++;
	return slot;
}

/* Doubles the table of the slots. */
static int
ahead_table_grow(
	struct layout_ahead *ahead)
{
	struct ahead_slot **table;
	size_t capacity;
	size_t mask;
	size_t at;
	size_t to;

	/* The new table. */
	capacity = ahead->capacity * 2U;
	table = calloc(capacity, sizeof(*table));
	if (table == NULL)
		return 0;

	/* Each slot in its new place. */
	mask = capacity - 1U;
	for (at = 0; at < ahead->capacity; at++) {
		if (ahead->table[at] == NULL)
			continue;
		to = ahead_hash(ahead->table[at]->element) & mask;
		while (table[to] != NULL)
			to = (to + 1U) & mask;
		table[to] = ahead->table[at];
	}
	free(ahead->table);
	ahead->table = table;
	ahead->capacity = capacity;
	return 1;
}

/* Hashes an element's address as the engine's table of styles does. */
static size_t
ahead_hash(
	const struct dom_element *element)
{
	uint64_t value;

	value = (uint64_t)(uintptr_t)element >> 4;
	return (size_t)((value * AHEAD_TABLE_MULTIPLIER) >> 20);
}

/* Takes memory from the pass's arena, counting it against the pass's limit. */
static void *
ahead_alloc(
	struct layout_ahead *ahead,
	size_t size,
	int zero)
{
	ahead->taken += size;
	if (zero)
		return wb_arena_zalloc(&ahead->arena, size);
	return wb_arena_alloc(&ahead->arena, size);
}

/*
 * Walks the children of a node as box_build_children does (and restyle_children): a shadow tree's children, the nodes
 * a slot was given (its own children when none), or the ordinary children.
 */
static void
ahead_children_walk(
	struct layout_ahead *ahead,
	struct dom_node *node,
	const struct ahead_slot *slot,
	const struct css_style *style,
	int depth)
{
	const struct ahead_slot *host_slot;
	struct dom_element *host;
	struct dom_node *child;
	int assigned;

	/* An element with a shadow tree stands for the shadow tree's children. */
	if (node->type == DOM_ELEMENT && ((struct dom_element *)node)->shadow_root != NULL) {
		for (child = ((struct dom_element *)node)->shadow_root->first_child; child != NULL; child = child->next)
			ahead_child(ahead, child, slot, style, NULL, depth);
		return;
	}

	/* A slot of a shadow tree stands for the nodes its host gave it; the host's style is what they were kept under. */
	if (dom_element_is(node, DOM_NS_HTML, DOM_TAG_SLOT)) {
		host = dom_shadow_host(dom_tree_root(node));
		if (host != NULL) {
			host_slot = ahead_find(ahead, host);
			if (host_slot == NULL)
				host_slot = &ahead->unknown_host;
			assigned = 0;
			for (child = host->node.first_child; child != NULL; child = child->next) {
				if (dom_slot_of(child) != (struct dom_element *)node)
					continue;
				assigned = 1;
				ahead_child(ahead, child, slot, style, host_slot, depth);
			}
			if (assigned)
				return;
		}
	}

	/* Each child. */
	for (child = node->first_child; child != NULL; child = child->next)
		ahead_child(ahead, child, slot, style, NULL, depth);
}

/* Computes the style of the element a child stands for (only elements have styles), and of what is below it. */
static void
ahead_child(
	struct layout_ahead *ahead,
	struct dom_node *node,
	const struct ahead_slot *slot,
	const struct css_style *style,
	const struct ahead_slot *host_slot,
	int depth)
{
	if (node->type != DOM_ELEMENT)
		return;
	ahead_element(ahead, (struct dom_element *)node, slot, style, host_slot, depth);
}

/*
 * Computes the style of an element on the lane unless it is predicted to be kept, then goes on to its children when
 * the pass will build them.  What the lane gives up or fails is left to the pass, with the elements below it.
 */
static void
ahead_element(
	struct layout_ahead *ahead,
	struct dom_element *element,
	const struct ahead_slot *parent_slot,
	const struct css_style *parent_style,
	const struct ahead_slot *host_slot,
	int depth)
{
	struct ahead_result *result;
	struct ahead_slot *slot;
	const struct css_style *kept;
	const struct css_style *style;
	const struct css_style *given;
	struct css_style *fixed;
	int predicted;
	int wanted;
	int error;

	/* Boxes past the depth limit are dropped. */
	if (depth > LAYOUT_DEPTH_MAX)
		return;

	/* The pass's memory is limited: past it the elements are left to the pass, with what is below them. */
	if (ahead->taken + sizeof(*slot) + sizeof(*result) > LAYOUT_AHEAD_BYTES_MAX) {
		ahead->counts.capped++;
		return;
	}
	slot = ahead_slot_new(ahead, element, parent_slot);
	if (slot == NULL)
		return;

	/* A style the engine keeps that is current is predicted to be given as it is, unless the commit of an element it inherits from is predicted to retire it. */
	kept = css_engine_kept_style(ahead->css, element);
	predicted = kept != NULL && parent_slot->retires == 0;
	if (predicted && host_slot != NULL && host_slot->retires != 0)
		predicted = 0;
	if (predicted) {
		slot->state = AHEAD_KEPT;
		ahead->counts.kept++;
		style = kept;
	} else {
		/* Otherwise it is computed on the lane. */
		result = ahead_alloc(ahead, sizeof(*result), 0);
		if (result == NULL) {
			slot->state = AHEAD_FAILED;
			ahead->counts.failed++;
			return;
		}
		error = css_lane_cascade(ahead->lane, element, parent_style, &result->style, &result->record);
		if (error != 0) {
			slot->state = AHEAD_FAILED;
			ahead->counts.failed++;
			return;
		}
		if (result->record.stop != CSS_STOP_NONE) {
			slot->state = AHEAD_STOPPED;
			slot->stop = (unsigned char)result->record.stop;
			ahead->counts.stopped++;
			if (result->record.stop > 0 && result->record.stop < CSS_STOPS)
				ahead->counts.stops[result->record.stop]++;
			return;
		}
		slot->state = AHEAD_COMPUTED;
		slot->result = result;
		slot->retires = (unsigned char)css_engine_retires(ahead->css, element, &result->style);
		ahead->counts.computed++;
		style = &result->style;
	}

	/* What the children inherit from: the style, with a button's change when the pass builds boxes. */
	given = style;
	if (ahead->pass == LAYOUT_AHEAD_BUILD && style->display == CSS_DISPLAY_INLINE && element->ns == DOM_NS_HTML &&
	    element->tag == DOM_TAG_BUTTON) {
		fixed = ahead_alloc(ahead, sizeof(*fixed), 0);
		if (fixed == NULL)
			return;
		*fixed = *style;
		layout_button_style(element, fixed);
		given = fixed;
	}

	/* Whether the pass builds the children, and from what style the walk goes on below. */
	wanted = ahead_children_wanted(ahead, element, given);
	if (!wanted)
		return;
	slot->children = given;
	ahead_children_walk(ahead, &element->node, slot, given, depth + 1);
}

/*
 * Tells whether the pass asks for the styles of an element's children, as box_build_element builds its children
 * (given is its style with the button's change made) or restyle_element walks them.
 */
static int
ahead_children_wanted(
	const struct layout_ahead *ahead,
	const struct dom_element *element,
	const struct css_style *given)
{
	struct layout_kind kind;
	int imaged_kind;
	int contents;
	int childless;

	/* display: none makes no box, for the element or its children; a table column neither (the pass computes the columns itself). */
	if (given->display == CSS_DISPLAY_NONE || given->display == CSS_DISPLAY_TABLE_COLUMN)
		return 0;

	/* The restyle walk goes below everything but what has no boxes for its children. */
	if (ahead->pass == LAYOUT_AHEAD_RESTYLE) {
		contents = given->display == CSS_DISPLAY_CONTENTS;
		childless = layout_element_childless(element, contents);
		return !childless;
	}

	/* display: contents makes no box, and its children's go to the parent (but an iframe's and a loaded object's stay in the document). */
	if (given->display == CSS_DISPLAY_CONTENTS) {
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_IFRAME)
			return 0;
		childless = layout_element_loaded_object(element);
		return !childless;
	}

	/* An <svg> or an <object> may be shown as an image, which only the pass knows (its children are left to it). */
	imaged_kind = (element->ns == DOM_NS_SVG && element->tag == DOM_TAG_SVG) || (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_OBJECT);
	if (ahead->images && imaged_kind)
		return 0;

	/* A replaced box, an iframe, a loaded object and a bare checkbox or radio build no children. */
	layout_kind_of(element, given, 0, 0, &kind);
	if (kind.replaced || kind.is_iframe || kind.is_loaded_object || kind.is_bare)
		return 0;

	/* The content of a box with content-visibility hidden is skipped. */
	if (given->content_visibility == 2)
		return 0;
	return 1;
}

/* Reads how the styles are given (BROWSER_LAYOUT_STYLE_AHEAD); a value that is not a mode's name is the default. */
static enum layout_ahead_mode
ahead_mode_read(void)
{
	const char *value;
	int same;

	/* The environment's choice, if it names a mode. */
	value = getenv("BROWSER_LAYOUT_STYLE_AHEAD");
	if (value == NULL)
		return LAYOUT_AHEAD_DEFAULT;
	same = strcmp(value, "off") == 0;
	if (same)
		return LAYOUT_AHEAD_OFF;
	same = strcmp(value, "inline") == 0;
	if (same)
		return LAYOUT_AHEAD_INLINE;
	same = strcmp(value, "serial") == 0;
	if (same)
		return LAYOUT_AHEAD_SERIAL;

	/* The mode used when nothing is asked for. */
	return LAYOUT_AHEAD_DEFAULT;
}

/* Reads how much of the log of the styles is asked for (BROWSER_LAYOUT_STYLE_LOG: 1 the lines of a pass, 2 a line for each style too); anything else is 0. */
static int
ahead_log_read(void)
{
	const char *value;
	int same;

	/* The environment's choice. */
	value = getenv("BROWSER_LAYOUT_STYLE_LOG");
	if (value == NULL)
		return 0;
	same = strcmp(value, "1") == 0;
	if (same)
		return 1;
	same = strcmp(value, "2") == 0;
	if (same)
		return 2;

	/* No log. */
	return 0;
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
	if (ahead->times != NULL)
		css_lane_set_times(lane, ahead->times);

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
