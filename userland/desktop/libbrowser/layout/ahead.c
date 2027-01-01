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
#include "layout/parallel.h"
#include "base/forkjoin.h"
#include "base/os-time.h"
#include "base/stats.h"
#include "userland/desktop/portable.h"

#include <assert.h>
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

/* What the weighing walk learned of an element's history: it is not a link (or was not asked), a link the page has not visited, or one it has. */
#define AHEAD_LINK_NONE 0
#define AHEAD_LINK_UNVISITED 1
#define AHEAD_LINK_VISITED 2

/* How many elements a build computes itself before it computes ahead, when nothing is known yet of what the engine's own style takes on the document (what it learns is the gain's measure), and the longest that takes (a safety limit) in nanoseconds. */
#define AHEAD_PILOT_ELEMENTS 256U
#define AHEAD_PILOT_NS_MAX 20000000ULL

/* One in how many of the pilot's styles is timed (the clock is read twice for one: the others are told by them). */
#define AHEAD_PILOT_TIMED_EVERY 4U

/* How many times the time of a taking a sample may be at most, and how often the engine's own styles and the ones it takes from the walk that computes ahead are timed (one in this many). */
#define AHEAD_SAMPLE_EVERY 8U
#define AHEAD_SAMPLE_CAP 8U

/*
 * One in how many builds the gain decides measures the engine's own style again when the others learned nothing of it:
 * a walk that takes almost every style leaves too few of the engine's own to time, and the pilot's first elements take
 * longer than the page's on the whole.  That build computes every style itself (the walk is skipped) and times some.
 */
#define AHEAD_OWN_REMEASURE 8U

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
 *    (parent_differs); unvisited: no slot, or one the walk that computes ahead did not reach
 *  - unused: styles computed ahead that were not committed
 *  - parent_retired: of the own ones in a restyle, the ones the walk that computes ahead did not reach, whose flat parent or host
 *    retires the styles that inherit from it, or was computed by the engine itself (the weight of a restyle the walk could not take)
 * In parallel mode as in serial mode, and:
 *  - forks, tasks: the groups the walk forked and the chunks they were made of; locks: the times the lanes took the engine's lock
 *  - skip_small, skip_serial, skip_gain: passes that did not compute ahead for there was too little to gain, no thread to run it on, or no gain in it per element
 *  - pilot: styles of a build the engine computed itself before the walk that computes ahead began (what the gain is measured on)
 *  - remeasure: builds that skipped the walk to time the engine's own styles again (AHEAD_OWN_REMEASURE)
 *  - style_verified, style_differ: the styles computed ahead that were computed again on a lane of their own (a check), and the ones that differed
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
	uint64_t parent_retired;
	uint64_t unused;
	uint64_t unvisited;
	uint64_t capped;
	uint64_t skipped;
	uint64_t skip_small;
	uint64_t skip_serial;
	uint64_t discarded;
	uint64_t lane_violations;
	uint64_t forks;
	uint64_t tasks;
	uint64_t lanes;
	uint64_t lane_ns;
	uint64_t locks;
	uint64_t atom_locks;
	uint64_t style_verified;
	uint64_t style_differ;
	uint64_t links;
	uint64_t pilot;
	uint64_t skip_gain;
	uint64_t remeasure;
	size_t bytes;
	uint64_t results_max;
	int64_t weigh_us;
	int64_t us;
};

/* What the walk that computes ahead knows of an element. */
enum ahead_state {
	AHEAD_NONE,		/* the walk that computes ahead has not reached it (a slot made by the weighing walk) */
	AHEAD_ROOT,		/* the root of the pass: its style was given by the walk that keeps the styles */
	AHEAD_KEPT,		/* the engine keeps a style that is current and the prediction is that the walk gets it */
	AHEAD_COMPUTED,		/* computed on the lane */
	AHEAD_STOPPED,		/* the lane gave it up */
	AHEAD_FAILED		/* no memory, or the lane failed */
};

/* Which of an element's children the walk that computes ahead goes to. */
enum ahead_below {
	AHEAD_BELOW_NONE,	/* none: the pass asks for no style below the element */
	AHEAD_BELOW_SUMMARY,	/* the first summary child only (a closed details element) */
	AHEAD_BELOW_ALL		/* every child */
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

/*
 * An element of the walk that computes ahead (in the arena of the pass): the weighing walk makes it with what is known
 * of the element before any style is computed, the walk that computes ahead fills in what it did.
 */
struct ahead_slot {
	struct dom_element *element;
	/* The flat parent's slot (the root's own for the root's children). */
	const struct ahead_slot *parent;
	/* The first child in the walk's order, the next sibling, and (while the weighing walk builds the list) the last child so far. */
	struct ahead_slot *first;
	struct ahead_slot *next;
	struct ahead_slot *last;
	/* For a light child given to a slot: its host's slot (unknown_host when it has none); else NULL. */
	const struct ahead_slot *host;
	/* The kept style that was current when the pass began (NULL: none), which a style predicted kept is. */
	const struct css_style *kept;
	/* The style the children were computed from (NULL: none were). */
	const struct css_style *children;
	struct ahead_result *result;
	/* The weight of the element itself, of its subtree (itself included), and the elements of its subtree (itself included). */
	uint32_t own;
	uint32_t sub;
	uint32_t all;
	/* Its number in the weighing walk's preorder (the root's first child is 0). */
	uint32_t order;
	int16_t depth;
	/* AHEAD_NONE until the walk that computes ahead reaches it. */
	unsigned char state;
	/* Whether the commit of this element retires the styles the engine keeps for what inherits from it; 1 until it is known (an element not reached does not let its children be predicted kept). */
	unsigned char retires;
	unsigned char outcome;
	unsigned char stop;
	/* What the page's history says of the element when it is a link (AHEAD_LINK_*), asked by the weighing walk before any lane runs. */
	unsigned char link;
};

/*
 * What one lane of a pass keeps: the lane itself, whether it was used, the memory its results are in and what it counted
 * and timed.  The pass adds these up when the lanes are done.
 */
struct ahead_lane {
	/* The lane of the engine (NULL once closed, or when it could not be opened: broken). */
	struct css_lane *lane;
	int broken;
	/* Whether the lane computed anything in the pass. */
	int used;
	/* The results of the lane's computations, the copies of buttons' styles, and what else the lane makes: kept until the pass closes. */
	struct wb_arena arena;
	int arena_used;
	/* The parts of the cascades that ran on the lane. */
	struct css_cascade_times times;
	struct ahead_counts counts;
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
	/* Whether the pass builds the content that content-visibility hidden skips too. */
	int unskip;
	/* Whether the engine kept no style when a build began: only then can the styles all be computed ahead. */
	int fresh;
	/* How many differences between a lane's style and the engine's were told. */
	unsigned differs_told;
	/* The times of the cascade go to the profile (NULL: not measured); whether the parts of the build are measured. */
	struct css_cascade_times *times;
	int profile;
	/* Whether this pass began the engine's log and the engine's times (an outer pass's are left as they are). */
	int log_owned;
	int times_owned;
	/* Whether the walk that computes ahead was asked for (once in a pass), and whether it ran and its slots may be used. */
	int walked;
	int ran;
	/* Whether the engine computes every style as it is asked (ahead_direct_update), and whether animations were suppressed on the thread when the pass began (they are not while it runs). */
	int direct;
	int animation_off;
	/*
	 * A build computes some styles itself first (the pilot), to learn what the engine's own style of an element takes on
	 * this page; the walk that computes ahead begins with the last of them, from the root, children and depth it was asked for.
	 * Of the styles computed (pilot_count), pilot_timed were timed: they took pilot_ns, the ones sharing did not give of them
	 * (pilot_misses) pilot_miss_ns.
	 */
	int pilot_pending;
	unsigned pilot_count;
	unsigned pilot_timed;
	uint64_t pilot_ns;
	uint64_t pilot_miss_ns;
	uint64_t pilot_misses;
	struct dom_element *pilot_root;
	const struct css_style *pilot_children;
	int pilot_depth;
	/* How many of the engine's own styles and of the styles it took from the walk were met, and the sampled ones' times. */
	unsigned own_tick;
	unsigned consume_tick;
	uint64_t own_sample_ns;
	uint32_t own_samples;
	uint64_t consume_sample_ns;
	uint32_t consume_samples;
	/* The nanoseconds the gain of the pass was figured from (for the log), the gain of an element, and the time the deferred walk took when it is profiled. */
	uint64_t kappa_own;
	uint64_t kappa_cons;
	uint64_t kappa_lane;
	int64_t gain_ns;
	int64_t profile_walk_ns;
	/* Whether the gain decided the walk of this build (such a build that learned nothing of the engine's own style is counted in the memo's own_stale). */
	int gain_decided;
	/* Whether the engine is shared among lanes on several threads in the walk that computes ahead, and the pass's checks of the styles computed ahead. */
	int concurrent;
	int verify;
	/* What the environment says of the layout's threads, the least times of a group worth forking, and the nanoseconds the style of an element takes. */
	struct layout_parallel_env env;
	struct layout_grain grain;
	uint64_t kappa;
	/* How many styles that were not the engine's were told. */
	unsigned style_told;
	/* The style and the record of a lane's computation in inline mode and in a check, made when first wanted (ahead_scratch); they stay here, not on the stack, which a worker's is small. */
	struct css_style *lane_style;
	struct css_cascade_record *lane_record;
	/* The lanes of the walk that computes ahead (lane_count of them; NULL before the walk). */
	struct ahead_lane *lanes;
	unsigned lane_count;
	/* The walk that computes ahead: the root, the slots (by element) and the arena they are in. */
	const struct dom_element *root;
	struct ahead_slot **table;
	size_t capacity;
	size_t count;
	struct wb_arena arena;
	int arena_used;
	/* The bytes the pass took for slots and results, against LAYOUT_AHEAD_BYTES_MAX; atomic, as the lanes add to it at once. */
	size_t taken;
	/* The number the weighing walk gives the next slot. */
	uint32_t order_next;
	struct ahead_slot root_slot;
	/* Stands for the slot of a host that was not visited: the styles of its light children are not predicted kept. */
	struct ahead_slot unknown_host;
	struct ahead_counts counts;
};

/* A group of chunks of the children of a slot, forked together (on the stack of the lane that forks it). */
struct ahead_group {
	struct layout_ahead *ahead;
	/* The children in the walk's order, and where each chunk of them ends (the index after its last child). */
	struct ahead_slot *const *children;
	const uint32_t *ends;
	/* The style the children inherit from. */
	const struct css_style *given;
};

/*
 * How the styles are given and how much of the log is asked for, as the environment says: -1 until it was read, then the
 * value.  They are read once for the process; a race between two readers writes the same value.
 */
static int ahead_mode_state = -1;
static int ahead_log_state = -1;

static enum layout_ahead_mode ahead_mode_read(void);
static int ahead_log_read(void);
static int ahead_compute_plain(struct layout_ahead *ahead, struct css_engine *css, struct dom_element *element, const struct css_style *parent, struct css_style *style, enum layout_construct_part *part);
static int ahead_compute_inline(struct layout_ahead *ahead, struct css_engine *css, struct dom_element *element, const struct css_style *parent, struct css_style *style, enum layout_construct_part *part);
static int ahead_compute_serial(struct layout_ahead *ahead, struct css_engine *css, struct dom_element *element, const struct css_style *parent, struct css_style *style, enum layout_construct_part *part);
static int ahead_restyle_inline(struct layout_ahead *ahead, struct css_engine *css, struct dom_element *element, const struct css_style *parent, int current, struct css_style *scratch, const struct css_style **style);
static int ahead_restyle_serial(struct layout_ahead *ahead, struct css_engine *css, struct dom_element *element, const struct css_style *parent, int current, struct css_style *scratch, const struct css_style **style);
static int ahead_lane(struct layout_ahead *ahead, struct css_engine *css, struct dom_element *element, const struct css_style *parent);
static void ahead_compare(struct layout_ahead *ahead, const struct dom_element *element, const struct css_style *style);
static void ahead_walk(struct layout_ahead *ahead, struct dom_element *root, const struct css_style *children, int depth, uint64_t drops);
static int ahead_pilot_compute(struct layout_ahead *ahead, struct css_engine *css, struct dom_element *element, const struct css_style *parent, struct css_style *style);
static void ahead_pilot_end(struct layout_ahead *ahead);
static int ahead_own_restyle(struct layout_ahead *ahead, struct css_engine *css, struct dom_element *element, const struct css_style *parent, struct css_style *scratch, const struct css_style **style);
static int ahead_own_compute(struct layout_ahead *ahead, struct css_engine *css, struct dom_element *element, const struct css_style *parent, struct css_style *style);
static int64_t ahead_gain(struct layout_ahead *ahead, unsigned lanes);
static uint64_t ahead_ema(uint64_t old, uint32_t samples, uint64_t sample);
static void ahead_memo_elements(struct css_ahead_memo *memo, uint64_t elements);
static void ahead_give(struct layout_ahead *ahead, size_t size);
static void ahead_consume_sample(struct layout_ahead *ahead, uint64_t took);
static int ahead_scratch(struct layout_ahead *ahead);
static void ahead_direct_update(struct layout_ahead *ahead);
static int ahead_parent_ok(const struct ahead_slot *slot, const struct css_style *parent);
static int ahead_visited_read(void *context, const struct dom_element *element, int *visited);
static int ahead_verify_visited(void *context, const struct dom_element *element, int *visited);
static int ahead_retired_above(const struct ahead_slot *above);
static void ahead_count_unconsumed(struct layout_ahead *ahead, struct ahead_slot *slot);
static struct ahead_slot *ahead_find(struct layout_ahead *ahead, const struct dom_element *element);
static struct ahead_slot *ahead_slot_new(struct layout_ahead *ahead, const struct dom_element *element, const struct ahead_slot *parent);
static int ahead_table_grow(struct layout_ahead *ahead);
static size_t ahead_hash(const struct dom_element *element);
static int ahead_take(struct layout_ahead *ahead, size_t size);
static void *ahead_alloc(struct wb_arena *arena, size_t size, int zero);
static void ahead_weigh(struct layout_ahead *ahead, struct dom_element *root, int depth);
static void ahead_weigh_children(struct layout_ahead *ahead, struct dom_node *node, struct ahead_slot *slot, int depth);
static void ahead_weigh_child(struct layout_ahead *ahead, struct dom_node *node, struct ahead_slot *slot, const struct ahead_slot *host_slot, int depth);
static void ahead_weigh_element(struct layout_ahead *ahead, struct dom_element *element, struct ahead_slot *parent_slot, const struct ahead_slot *host_slot, int depth);
static void ahead_visit(struct layout_ahead *ahead, struct ahead_lane *lc, struct ahead_slot *slot, const struct css_style *parent_style);
static void ahead_visit_children(struct layout_ahead *ahead, struct ahead_lane *lc, struct ahead_slot *slot, const struct css_style *given);
static int ahead_child_skipped(const struct layout_ahead *ahead, const struct ahead_slot *slot, const struct ahead_slot *child);
static void ahead_visit_chunk(const struct ahead_group *group, size_t chunk, struct ahead_lane *lc);
static int ahead_task(void *context, size_t index, unsigned lane);
static void ahead_order_make(const struct layout_ahead *ahead, const struct ahead_slot *slot, uint32_t *order, size_t chunks);
static uint64_t ahead_mix(uint64_t seed, uint64_t key);
static void ahead_spin(const struct layout_ahead *ahead, uint64_t key);
static void ahead_prepare_tree(struct layout_ahead *ahead, struct dom_node *root, uint64_t *nodes);
static void ahead_verify(struct layout_ahead *ahead, struct css_engine *css, struct dom_element *element, const struct css_style *parent, const struct ahead_result *result);
static int ahead_record_equal(const struct css_cascade_record *a, const struct css_cascade_record *b);
static void ahead_lanes_join(struct layout_ahead *ahead);
static void ahead_times_add(struct css_cascade_times *to, const struct css_cascade_times *from);
static enum ahead_below ahead_children_wanted(const struct layout_ahead *ahead, const struct dom_element *element, const struct css_style *given, const struct css_style *parent_style);
static struct ahead_slot *ahead_summary(const struct ahead_slot *slot);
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
	int unskip,
	struct layout_ahead **ahead)
{
	struct layout_ahead *opened;
	struct css_cascade_times *current;
	enum layout_ahead_mode mode;
	int profile;
	int level;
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
	opened->unskip = unskip;
	opened->profile = profile;
	opened->fresh = 0;
	if (pass == LAYOUT_AHEAD_BUILD && css_engine_kept_styles(css) == 0U)
		opened->fresh = 1;
	opened->unknown_host.retires = 1;

	/* What the environment says of the layout's threads, and whether the styles computed ahead are computed again to be checked. */
	layout_parallel_env(&opened->env);
	if ((mode == LAYOUT_AHEAD_SERIAL || mode == LAYOUT_AHEAD_PARALLEL) && opened->env.kind >= LAYOUT_PARALLEL_VERIFY)
		opened->verify = 1;

	/* The root's children are predicted kept from the style the pass gave them: the root's own commit is not asked about. */
	opened->root_slot.retires = 0;

	/* The engine's log of the styles given and committed in this pass, unless a pass this one is inside of has begun it (that one ends it). */
	level = css_engine_style_log_level(css);
	if (log != 0 && level == 0) {
		css_engine_style_log_begin(css, log);
		opened->log_owned = 1;
	}

	/* The times of the cascades the build asks for go to the profile; an outer pass's are kept, and what this pass's lanes took is added to them. */
	if (profile) {
		current = css_engine_times(css);
		if (current == NULL) {
			opened->times = layout_profile_cascade_times();
			css_engine_set_times(css, opened->times);
			opened->times_owned = 1;
		} else {
			opened->times = current;
		}
	}

	/* Whether animations are suppressed does not change while the pass runs (nothing else runs in it). */
	opened->animation_off = css_animation_is_off();
	ahead_direct_update(opened);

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
	struct css_ahead_memo *memo;
	uint64_t entries;
	uint64_t hash;
	uint64_t marks;
	uint64_t sample;
	size_t at;
	unsigned lane;

	/* A NULL ahead is nothing to close. */
	if (ahead == NULL)
		return;
	counts = &ahead->counts;
	assert(ahead->animation_off == css_animation_is_off());

	/* What the pass learned of the time of a style: the engine's own (a pass that ended in its pilot gives that), and what taking one from the walk took. */
	memo = css_engine_ahead_memo(ahead->css);
	if (ahead->pilot_pending && ahead->pilot_timed != 0U) {
		memo->own_ns = ahead_ema(memo->own_ns, memo->own_samples, ahead->pilot_ns / ahead->pilot_timed);
		memo->own_samples++;
		ahead_memo_elements(memo, ahead->pilot_count);
	}
	if (ahead->consume_samples >= AHEAD_SAMPLE_EVERY)
		layout_kappa_note(LAYOUT_KAPPA_CONSUME, ahead->consume_sample_ns * AHEAD_SAMPLE_EVERY, (uint64_t)ahead->consume_samples * AHEAD_SAMPLE_EVERY);
	if (ahead->own_samples >= AHEAD_SAMPLE_EVERY) {
		/*
		 * The first build that skipped its walk to time styles of the whole page gives the memo what they took, not
		 * averaged with what the pilot's first elements took; the ones after it are averaged with it.
		 */
		sample = ahead->own_sample_ns / ahead->own_samples;
		if (counts->remeasure != 0U && memo->own_measured == 0U)
			memo->own_ns = sample;
		else
			memo->own_ns = ahead_ema(memo->own_ns, memo->own_samples, sample);
		if (counts->remeasure != 0U && memo->own_measured < UINT32_MAX)
			memo->own_measured++;
		memo->own_samples++;
		ahead_memo_elements(memo, (uint64_t)ahead->own_samples * AHEAD_SAMPLE_EVERY);
		layout_kappa_note(LAYOUT_KAPPA_OWN, ahead->own_sample_ns * AHEAD_SAMPLE_EVERY, (uint64_t)ahead->own_samples * AHEAD_SAMPLE_EVERY);
	}

	/* How many builds the gain decided in a row learned nothing of the engine's own style (a pilot, timed styles, or a build that measured them: none is counted then). */
	if (counts->pilot != 0U || ahead->own_samples >= AHEAD_SAMPLE_EVERY || counts->remeasure != 0U)
		memo->own_stale = 0;
	else if (ahead->gain_decided && memo->own_stale < UINT32_MAX)
		memo->own_stale++;

	/* The slots of the walk that computes ahead the walk that keeps the styles did not take, and how much memory they held. */
	if (ahead->table != NULL) {
		for (at = 0; at < ahead->capacity; at++) {
			if (ahead->table[at] != NULL)
				ahead_count_unconsumed(ahead, ahead->table[at]);
		}
	}
	if (ahead->arena_used)
		counts->bytes = wb_arena_bytes(&ahead->arena);
	for (lane = 0; lane < ahead->lane_count; lane++) {
		if (ahead->lanes[lane].arena_used)
			counts->bytes += wb_arena_bytes(&ahead->lanes[lane].arena);
	}

	/* The log of what the engine gave and committed, and the marks the cascades left on the nodes: told by the pass that began the log. */
	if (ahead->log != 0) {
		if (ahead->log_owned) {
			css_engine_style_log_end(ahead->css, &entries, &hash);
			marks = AHEAD_HASH_BASIS;
			ahead_hash_tree(&marks, &ahead->document->node);
			fprintf(stderr, "layout-style-log: pass=%s mode=%s entries=%llu hash=%016llx dom=%016llx\n",
			    ahead->pass == LAYOUT_AHEAD_BUILD ? "build" : "restyle", ahead_mode_name(ahead->mode),
			    (unsigned long long)entries, (unsigned long long)hash, (unsigned long long)marks);
		}

		/* What the pass counted. */
		fprintf(stderr, "layout-style-ahead: pass=%s mode=%s computed=%llu kept=%llu stopped=%llu stop_container=%llu stop_clock=%llu "
		    "stop_visited=%llu stop_root=%llu stop_record=%llu stop_suppressed=%llu stop_form=%llu failed=%llu hits=%llu consumed=%llu own=%llu "
		    "compared=%llu lane_differs=%llu mispredicted=%llu parent_differs=%llu unused=%llu unvisited=%llu capped=%llu "
		    "skipped=%llu discarded=%llu lane_violations=%llu bytes=%zu results_max=%llu us=%lld "
		    "stop_readonly=%llu forks=%llu tasks=%llu lanes=%u lane_ns=%llu weigh_us=%lld locks=%llu atom_locks=%llu "
		    "style_verified=%llu style_differ=%llu skip_small=%llu skip_serial=%llu kappa_ns=%llu task_ns=%llu group_ns=%llu "
		    "parent_retired=%llu links=%llu pilot=%llu kappa_own=%llu kappa_cons=%llu kappa_lane=%llu gain_ns=%lld skip_gain=%llu remeasure=%llu\n",
		    ahead->pass == LAYOUT_AHEAD_BUILD ? "build" : "restyle", ahead_mode_name(ahead->mode),
		    (unsigned long long)counts->computed, (unsigned long long)counts->kept, (unsigned long long)counts->stopped,
		    (unsigned long long)counts->stops[CSS_STOP_CONTAINER], (unsigned long long)counts->stops[CSS_STOP_CLOCK],
		    (unsigned long long)counts->stops[CSS_STOP_VISITED], (unsigned long long)counts->stops[CSS_STOP_ROOT],
		    (unsigned long long)counts->stops[CSS_STOP_RECORD], (unsigned long long)counts->stops[CSS_STOP_SUPPRESSED],
		    (unsigned long long)counts->stops[CSS_STOP_FORM],
		    (unsigned long long)counts->failed, (unsigned long long)counts->hits, (unsigned long long)counts->consumed,
		    (unsigned long long)counts->own, (unsigned long long)counts->compared, (unsigned long long)counts->lane_differs,
		    (unsigned long long)counts->mispredicted, (unsigned long long)counts->parent_differs, (unsigned long long)counts->unused,
		    (unsigned long long)counts->unvisited, (unsigned long long)counts->capped, (unsigned long long)counts->skipped,
		    (unsigned long long)counts->discarded, (unsigned long long)counts->lane_violations, counts->bytes,
		    (unsigned long long)counts->results_max, (long long)counts->us,
		    (unsigned long long)counts->stops[CSS_STOP_READONLY], (unsigned long long)counts->forks,
		    (unsigned long long)counts->tasks, (unsigned)counts->lanes, (unsigned long long)counts->lane_ns,
		    (long long)counts->weigh_us, (unsigned long long)counts->locks, (unsigned long long)counts->atom_locks,
		    (unsigned long long)counts->style_verified, (unsigned long long)counts->style_differ,
		    (unsigned long long)counts->skip_small, (unsigned long long)counts->skip_serial,
		    (unsigned long long)ahead->kappa, (unsigned long long)ahead->grain.task_ns, (unsigned long long)ahead->grain.group_ns,
		    (unsigned long long)counts->parent_retired, (unsigned long long)counts->links,
		    (unsigned long long)counts->pilot, (unsigned long long)ahead->kappa_own, (unsigned long long)ahead->kappa_cons,
		    (unsigned long long)ahead->kappa_lane, (long long)ahead->gain_ns, (unsigned long long)counts->skip_gain,
		    (unsigned long long)counts->remeasure);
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
	wb_stats_add(WB_STAT_LAYOUT_STYLE_AHEAD_FORKS_COUNT, (int64_t)counts->forks);
	wb_stats_add(WB_STAT_LAYOUT_STYLE_AHEAD_TASKS_COUNT, (int64_t)counts->tasks);
	wb_stats_add(WB_STAT_LAYOUT_STYLE_AHEAD_LOCKS_COUNT, (int64_t)counts->locks);
	wb_stats_add(WB_STAT_LAYOUT_STYLE_AHEAD_DIFFER_COUNT, (int64_t)counts->style_differ);

	/* The times of the cascades are the engine's own again (an outer pass's are left as they are). */
	if (ahead->times_owned)
		css_engine_set_times(ahead->css, NULL);

	/* The styles that are dropped from now on are the ones the next pass has to look at. */
	(void)css_engine_drops_since(ahead->css, 1);

	/* Frees the pass's state. */
	for (lane = 0; lane < ahead->lane_count; lane++) {
		if (ahead->lanes[lane].arena_used)
			wb_arena_release(&ahead->lanes[lane].arena);
	}
	free(ahead->lanes);
	free(ahead->lane_style);
	free(ahead->lane_record);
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
	uint64_t drops;
	unsigned lanes;
	int off;

	/* Serial and parallel modes compute ahead, once in a pass, and not while animations are suppressed on the thread (a lane leaves values out then). */
	if (ahead == NULL || (ahead->mode != LAYOUT_AHEAD_SERIAL && ahead->mode != LAYOUT_AHEAD_PARALLEL) || ahead->walked)
		return;
	off = ahead->animation_off;
	if (off)
		return;
	ahead->walked = 1;

	/* A build computes ahead only when the engine kept no style: the other styles are mostly kept already. */
	if (ahead->pass == LAYOUT_AHEAD_BUILD && !ahead->fresh) {
		ahead->counts.skipped++;
		return;
	}

	/* A restyle has something to compute only when styles were dropped or invalidated since the last pass: otherwise every style is current. */
	drops = 0;
	if (ahead->pass == LAYOUT_AHEAD_RESTYLE) {
		drops = css_engine_drops_since(ahead->css, 0);
		if (drops == 0) {
			ahead->counts.skipped++;
			return;
		}
	}

	/* Parallel mode needs threads to run on: the walk is not made without them, the pass computes every style itself. */
	if (ahead->mode == LAYOUT_AHEAD_PARALLEL) {
		lanes = wb_fork_lanes();
		if (layout_serial_forced() || lanes <= 1U) {
			ahead->counts.skip_serial++;
			return;
		}
	}

	/*
	 * A build computes its next styles itself first, and the walk begins after them (what they took says whether the walk
	 * gains), unless the engine already learned what its own style takes on this document from as many elements as the
	 * pilot computes: in a build before (its pilot, or the styles it computed itself besides the walk), or the page's engine
	 * before this one (with the same sheets) did.
	 */
	if (ahead->pass == LAYOUT_AHEAD_BUILD && css_engine_ahead_memo(ahead->css)->own_elements < AHEAD_PILOT_ELEMENTS) {
		ahead->pilot_pending = 1;
		ahead->pilot_count = 0;
		ahead->pilot_timed = 0;
		ahead->pilot_ns = 0;
		ahead->pilot_miss_ns = 0;
		ahead->pilot_misses = 0;
		ahead->pilot_root = root;
		ahead->pilot_children = children;
		ahead->pilot_depth = depth;
		ahead_direct_update(ahead);
		return;
	}
	ahead_walk(ahead, root, children, depth, drops);
}

/*
 * The walk that computes ahead (layout_ahead_run, or the end of the pilot of a build).  drops is how many styles a restyle
 * found dropped.
 */
static void
ahead_walk(
	struct layout_ahead *ahead,
	struct dom_element *root,
	const struct css_style *children,
	int depth,
	uint64_t drops)
{
	struct css_ahead_memo *memo;
	struct ahead_lane *lc;
	uint64_t least;
	uint64_t prepare_ns;
	uint64_t nodes;
	uint64_t weight;
	uint64_t atoms_before;
	int64_t began;
	int64_t weighed;
	int64_t prepared;
	int64_t gain;
	unsigned lanes;
	unsigned index;
	int parallel;
	int gated;
	int violated;
	int closed;
	int error;

	/* What the walk may do: whether it is made for a check, and whether the gain decides it. */
	atoms_before = 0;
	parallel = ahead->mode == LAYOUT_AHEAD_PARALLEL;
	lanes = 1U;
	gated = 0;
	gain = 0;
	if (parallel) {
		lanes = wb_fork_lanes();

		/*
		 * The gain of computing a style ahead decides, unless the pass is run for a check or the environment leaves it out
		 * (first: a walk it leaves out does not measure what a fork costs).
		 */
		gated = ahead->env.kind < LAYOUT_PARALLEL_VERIFY && ahead->env.gate != LAYOUT_GATE_OFF;
		if (gated) {
			gain = ahead_gain(ahead, lanes);
			ahead->gain_ns = gain;
			ahead->gain_decided = ahead->pass == LAYOUT_AHEAD_BUILD;
			if (gain <= 0 || ahead->env.gate == LAYOUT_GATE_SKIP) {
				ahead->counts.skip_gain++;
				goto out;
			}

			/*
			 * A build that has a gain but followed AHEAD_OWN_REMEASURE - 1 that learned nothing of the engine's own style
			 * (the walk took almost every style) computes every style itself, to time them: unless it ended a pilot now.
			 */
			if (ahead->gain_decided && ahead->counts.pilot == 0U &&
			    css_engine_ahead_memo(ahead->css)->own_stale >= AHEAD_OWN_REMEASURE - 1U) {
				ahead->counts.remeasure++;
				goto out;
			}
		}

		/* What a fork has to gain: the least times of a group (none when the walk is run for a check) and what an element takes. */
		layout_grain_style(&ahead->grain);
		if (ahead->env.kind == LAYOUT_PARALLEL_SHUFFLE) {
			ahead->grain.task_ns = 0;
			ahead->grain.group_ns = 0;
		}
		ahead->kappa = layout_kappa(LAYOUT_KAPPA_STYLE);

		/*
		 * A restyle that dropped few styles gains less than the walks that make ready what the lanes read cost (they run
		 * on one thread over every element the engine keeps a style of).
		 */
		if (ahead->pass == LAYOUT_AHEAD_RESTYLE) {
			least = 2U * layout_kappa(LAYOUT_KAPPA_PREPARE) * css_engine_kept_styles(ahead->css);
			if (least < ahead->grain.group_ns)
				least = ahead->grain.group_ns;
			if (gated) {
				if ((uint64_t)gain * drops < least) {
					ahead->counts.skip_small++;
					goto out;
				}
			} else if (drops * ahead->kappa < least) {
				ahead->counts.skip_small++;
				goto out;
			}
		}
	}

	/* The table of the slots, and the memory of the pass. */
	began = wb_stats_now_us();
	wb_arena_init(&ahead->arena, 0);
	ahead->arena_used = 1;
	ahead->table = calloc(AHEAD_TABLE_INITIAL, sizeof(*ahead->table));
	if (ahead->table == NULL)
		goto out;
	ahead->capacity = AHEAD_TABLE_INITIAL;

	/* The root's own slot: its children are computed from the style the pass gave them. */
	ahead->root = root;
	ahead->root_slot.element = root;
	ahead->root_slot.state = AHEAD_ROOT;
	ahead->root_slot.outcome = AHEAD_HIT;
	ahead->root_slot.children = children;

	/* The weighing walk makes the slots of the flat tree and says what each is worth. */
	ahead_weigh(ahead, root, depth);
	weighed = wb_stats_now_us();
	ahead->counts.weigh_us += weighed - began;

	/* A build with too little in it to fork leaves every style to the pass (the slots stay, none reached). */
	if (parallel && ahead->pass == LAYOUT_AHEAD_BUILD) {
		if (gated) {
			weight = (uint64_t)ahead->root_slot.sub;
			if (weight * (uint64_t)gain < ahead->grain.group_ns + layout_kappa(LAYOUT_KAPPA_PREPARE) * (uint64_t)ahead->root_slot.all) {
				ahead->counts.skip_small++;
				goto done;
			}
		} else if ((uint64_t)ahead->root_slot.sub * ahead->kappa < ahead->grain.group_ns) {
			ahead->counts.skip_small++;
			goto done;
		}
	}

	/* What the lanes only read is made ready: every class attribute's entry of the class table (one thread, before any lane). */
	if (parallel) {
		nodes = 0;
		ahead_prepare_tree(ahead, &ahead->document->node, &nodes);
		prepared = wb_stats_now_us();
		ahead->counts.weigh_us += prepared - weighed;
		weight = ahead->root_slot.all;
		if (nodes > weight)
			weight = nodes;
		prepare_ns = (uint64_t)(prepared - began) * 1000U;
		layout_kappa_note(LAYOUT_KAPPA_PREPARE, prepare_ns, weight);

		/* The engine is shared among the lanes from now until they are closed. */
		error = css_engine_concurrent_begin(ahead->css);
		if (error != 0) {
			ahead->counts.skip_serial++;
			goto done;
		}
		ahead->concurrent = 1;
		dom_lookup_ids_hold(&ahead->document->node);
		atoms_before = css_atom_locks();
	}

	/* The lanes, every one opened here before the first fork (a lane copies the engine's shared part: no lane may write it by then). */
	ahead->lanes = calloc(lanes, sizeof(*ahead->lanes));
	if (ahead->lanes == NULL) {
		ahead->counts.skip_serial += parallel;
		goto done;
	}
	ahead->lane_count = lanes;
	for (index = 0; index < lanes; index++) {
		lc = &ahead->lanes[index];
		wb_arena_init(&lc->arena, 0);
		lc->arena_used = 1;
		error = css_lane_open(ahead->css, &lc->lane);
		if (error != 0) {
			lc->broken = 1;
			lc->lane = NULL;
			continue;
		}
		if (ahead->times != NULL)
			css_lane_set_times(lc->lane, &lc->times);
		css_lane_set_visited(lc->lane, ahead_visited_read, ahead);
	}

	/* The walk is begun by the lane of the caller: with no lane it cannot be, and the pass computes every style itself. */
	lc = &ahead->lanes[0];
	if (lc->broken) {
		ahead->counts.skip_serial += parallel;
		goto lanes_end;
	}
	lc->used = 1;

	/* The walk that computes ahead, as the pass walks the flat tree. */
	ahead_visit_children(ahead, lc, &ahead->root_slot, children);

	/* The walk is over (every group it forked is joined). */
lanes_end:
	violated = 0;
	for (index = 0; index < ahead->lane_count; index++) {
		lc = &ahead->lanes[index];
		if (lc->lane == NULL)
			continue;
		lc->counts.locks = css_lane_locks(lc->lane);
		closed = css_lane_close(lc->lane);
		lc->lane = NULL;
		if (closed != 0)
			violated = 1;
	}

	/* A lane that wrote the engine's fields gave nothing that can be used: the pass computes every style itself. */
	if (violated) {
		ahead->counts.lane_violations++;
		ahead->counts.discarded = 1;
	} else if (!ahead->lanes[0].broken) {
		ahead->ran = 1;
	}

	/* What the lanes counted and timed is the pass's. */
	ahead_lanes_join(ahead);
	ahead->counts.results_max = ahead->counts.computed;
	if (parallel)
		layout_kappa_note(LAYOUT_KAPPA_STYLE, ahead->counts.lane_ns, ahead->counts.computed);

	/* What a lane's style takes on this page is the engine's memo's (the lanes are closed: nothing of the engine's is shared now). */
	if (parallel && ahead->counts.computed != 0U) {
		memo = css_engine_ahead_memo(ahead->css);
		memo->lane_ns = ahead_ema(memo->lane_ns, memo->lane_samples, ahead->counts.lane_ns / ahead->counts.computed);
		memo->lane_samples++;
		if (memo->miss_ns != 0U)
			layout_kappa_note(LAYOUT_KAPPA_RATIO, 1024U * (ahead->counts.lane_ns / ahead->counts.computed) / memo->miss_ns * ahead->counts.computed, ahead->counts.computed);
	}

done:
	/* The engine is the pass's alone again (after the lanes were closed: what they compared is the engine's shared part as they found it). */
	if (ahead->concurrent) {
		css_engine_concurrent_end(ahead->css);
		dom_lookup_ids_release(&ahead->document->node);
		ahead->concurrent = 0;
		ahead->counts.atom_locks += css_atom_locks() - atoms_before;
	}
	ahead->counts.us += wb_stats_now_us() - began;

	/* Every way out of the walk: whether the pass now hands the styles to the engine as they are asked for. */
out:
	ahead_direct_update(ahead);
}

/*
 * The engine's own style of an element, for the pilot of a build: one in AHEAD_PILOT_TIMED_EVERY of them is timed, for
 * what it takes on this page is what the gain is figured from.  The pilot ends after AHEAD_PILOT_ELEMENTS of them (or,
 * when the gain decides, after the longest it may take), and the walk that computes ahead begins.
 */
static int
ahead_pilot_compute(
	struct layout_ahead *ahead,
	struct css_engine *css,
	struct dom_element *element,
	const struct css_style *parent,
	struct css_style *style)
{
	uint64_t began;
	uint64_t took;
	uint64_t hits;
	int timed;
	int checked;
	int done;
	int error;

	/* Counted as the engine's own; a timed one's time of a style sharing gave is told from the time of one it did not. */
	timed = (ahead->pilot_count % AHEAD_PILOT_TIMED_EVERY) == 0U;
	hits = 0;
	began = 0;
	if (timed) {
		hits = css_engine_share_hits(css);
		began = wb_os_monotonic_ns();
	}
	ahead->counts.own++;
	ahead->counts.pilot++;
	error = css_engine_compute(css, element, parent, style);
	ahead->pilot_count++;
	if (timed) {
		took = wb_os_monotonic_ns() - began;
		ahead->pilot_ns += took;
		ahead->pilot_timed++;
		if (css_engine_share_hits(css) == hits) {
			ahead->pilot_miss_ns += took;
			ahead->pilot_misses++;
		}
	}
	if (error != 0)
		return error;

	/* The pilot is a number of elements, so that the walks of a serial and a parallel pass (and of a slow run) begin after the same ones; the time (as the timed ones tell it) is a limit for a page whose elements take too long. */
	done = ahead->pilot_count >= AHEAD_PILOT_ELEMENTS;
	checked = ahead->env.kind < LAYOUT_PARALLEL_VERIFY && ahead->env.gate == LAYOUT_GATE_ON;
	if (!done && ahead->mode == LAYOUT_AHEAD_PARALLEL && checked && ahead->pilot_ns / ahead->pilot_timed * ahead->pilot_count >= AHEAD_PILOT_NS_MAX)
		done = 1;
	if (done)
		ahead_pilot_end(ahead);
	return 0;
}

/* Ends the pilot: what it took goes to the engine's memo, and the walk that computes ahead is made. */
static void
ahead_pilot_end(
	struct layout_ahead *ahead)
{
	struct css_ahead_memo *memo;
	int64_t began;

	/* What the engine's own style of an element took here (the moving averages begin with their first sample). */
	ahead->pilot_pending = 0;
	memo = css_engine_ahead_memo(ahead->css);
	memo->own_ns = ahead_ema(memo->own_ns, memo->own_samples, ahead->pilot_ns / ahead->pilot_timed);
	memo->own_samples++;
	ahead_memo_elements(memo, ahead->pilot_count);
	layout_kappa_note(LAYOUT_KAPPA_OWN, ahead->pilot_ns / ahead->pilot_timed * ahead->pilot_count, ahead->pilot_count);

	/* What one that sharing did not give took (the ones it gave may take much less, or not: they are timed apart). */
	if (ahead->pilot_misses != 0U)
		memo->miss_ns = ahead_ema(memo->miss_ns, memo->miss_ns != 0U, ahead->pilot_miss_ns / ahead->pilot_misses);

	/* The walk, from what the build asked for (and its time, when the construct is profiled). */
	began = 0;
	if (ahead->profile)
		began = (int64_t)wb_os_monotonic_ns();
	ahead_walk(ahead, ahead->pilot_root, ahead->pilot_children, ahead->pilot_depth, 0);
	if (ahead->profile) {
		ahead->profile_walk_ns = (int64_t)wb_os_monotonic_ns() - began;
		layout_profile_construct_add(LAYOUT_CONSTRUCT_AHEAD, began);
	}
	ahead_direct_update(ahead);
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

	/* Without a computing ahead the engine computes the style as it is asked; so it does while nothing is computed ahead (what the log counts is told all the same). */
	if (ahead == NULL)
		return css_engine_compute(css, element, parent, style);
	if (ahead->direct) {
		if (ahead->log != 0) {
			ahead->counts.own++;
			if (parent == NULL && ahead->mode != LAYOUT_AHEAD_OFF)
				ahead->counts.unvisited++;
		}

		/*
		 * A parallel build that computes nothing ahead (its walk was skipped, or has not begun) times some of the engine's
		 * own styles all the same: what they take keeps the memo the gain is figured from that of this page, not only of
		 * the pilot that once measured it.
		 */
		if (ahead->mode == LAYOUT_AHEAD_PARALLEL && ahead->fresh && parent != NULL)
			return ahead_own_compute(ahead, css, element, parent, style);
		return css_engine_compute(css, element, parent, style);
	}

	/* How the pass was asked to give the styles; the part of the build this one is counted in is told by the way it was given. */
	started = 0;
	if (ahead->profile)
		started = layout_profile_construct_start();
	part = LAYOUT_CONSTRUCT_MISS;
	if (ahead->mode == LAYOUT_AHEAD_SERIAL || ahead->mode == LAYOUT_AHEAD_PARALLEL)
		error = ahead_compute_serial(ahead, css, element, parent, style, &part);
	else if (ahead->mode == LAYOUT_AHEAD_INLINE)
		error = ahead_compute_inline(ahead, css, element, parent, style, &part);
	else
		error = ahead_compute_plain(ahead, css, element, parent, style, &part);
	if (ahead->profile) {
		/* The walk that computes ahead a pilot's last style began is not part of that style (it is told of its own). */
		layout_profile_construct_add(part, started + ahead->profile_walk_ns);
		ahead->profile_walk_ns = 0;
	}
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
	off = ahead->animation_off;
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
	moves = css_engine_moves(css, element, ahead->lane_style);
	if (moves) {
		*style = *ahead->lane_style;
		ahead->counts.consumed++;
		*part = LAYOUT_CONSTRUCT_COMMIT;
		error = css_engine_commit(css, element, parent, style, ahead->lane_record);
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
	uint64_t began;
	int hit;
	int usable;
	int sample;
	int off;
	int error;

	/* The root is not computed ahead: it is the one style the walk that computes ahead starts from. */
	if (parent == NULL) {
		ahead->counts.own++;
		ahead->counts.unvisited++;
		error = css_engine_compute(css, element, parent, style);
		return error;
	}

	/* The first styles of a build are the engine's own, timed: the walk that computes ahead begins after them. */
	if (ahead->pilot_pending)
		return ahead_pilot_compute(ahead, css, element, parent, style);

	/* Nothing was computed ahead (it was skipped, or a lane's writes made it useless), or animations are suppressed now (a lane computed them): the engine computes. */
	off = ahead->animation_off;
	if (!ahead->ran || off) {
		ahead->counts.own++;
		error = ahead_own_compute(ahead, css, element, parent, style);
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
			if (ahead->verify)
				ahead_verify(ahead, css, element, parent, slot->result);
			sample = (++ahead->consume_tick % AHEAD_SAMPLE_EVERY) == 0U;
			began = 0;
			if (sample)
				began = wb_os_monotonic_ns();
			*style = slot->result->style;
			slot->outcome = AHEAD_CONSUMED;
			ahead->counts.consumed++;
			*part = LAYOUT_CONSTRUCT_COMMIT;
			error = css_engine_commit(css, element, parent, style, &slot->result->record);
			if (sample)
				ahead_consume_sample(ahead, wb_os_monotonic_ns() - began);
			return error;
		}
	}

	/* The prediction was wrong, or there was none: the engine computes, and it is told why. */
	if (slot == NULL || slot->state == AHEAD_NONE) {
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
	error = ahead_own_compute(ahead, css, element, parent, style);
	return error;
}

/*
 * The engine's own style of an element when the pass computes it (one in AHEAD_SAMPLE_EVERY is timed, the others are
 * not, so that the timing costs little): what it takes is the gain's measure for the next walk.  Only a build that kept
 * no style before this pass has a time worth keeping (a kept style is given in no time).
 */
static int
ahead_own_compute(
	struct layout_ahead *ahead,
	struct css_engine *css,
	struct dom_element *element,
	const struct css_style *parent,
	struct css_style *style)
{
	uint64_t began;
	int error;

	/* Not timed. */
	if (!ahead->fresh || (++ahead->own_tick % AHEAD_SAMPLE_EVERY) != 0U)
		return css_engine_compute(css, element, parent, style);

	/* Timed. */
	began = wb_os_monotonic_ns();
	error = css_engine_compute(css, element, parent, style);
	ahead->own_sample_ns += wb_os_monotonic_ns() - began;
	ahead->own_samples++;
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
	int current,
	struct css_style *scratch,
	const struct css_style **style)
{
	int error;

	/* Without a computing ahead, or with it off, the engine brings the style current as it is asked. */
	if (ahead == NULL || ahead->mode == LAYOUT_AHEAD_OFF) {
		error = css_engine_restyle(css, element, parent, scratch, style);
		return error;
	}

	/* So it does while nothing is computed ahead (what the log counts is told all the same). */
	if (ahead->direct) {
		if (ahead->log != 0) {
			if (parent == NULL) {
				ahead->counts.own++;
				ahead->counts.unvisited++;
			} else if (current) {
				ahead->counts.hits++;
			} else {
				ahead->counts.own++;
			}
		}
		error = css_engine_restyle(css, element, parent, scratch, style);
		return error;
	}
	if (ahead->mode == LAYOUT_AHEAD_SERIAL || ahead->mode == LAYOUT_AHEAD_PARALLEL) {
		error = ahead_restyle_serial(ahead, css, element, parent, current, scratch, style);
		return error;
	}
	error = ahead_restyle_inline(ahead, css, element, parent, current, scratch, style);
	return error;
}

/* Each style that is not current is computed on a lane as a check, and the engine's own is the one kept. */
static int
ahead_restyle_inline(
	struct layout_ahead *ahead,
	struct css_engine *css,
	struct dom_element *element,
	const struct css_style *parent,
	int current,
	struct css_style *scratch,
	const struct css_style **style)
{
	int good;
	int moves;
	int off;
	int error;

	/* A style that is current is the one to give (the engine counts it). */
	if (current) {
		ahead->counts.hits++;
		error = css_engine_restyle(css, element, parent, scratch, style);
		return error;
	}

	/* A lane does not compute the root, and computes nothing while animations are suppressed. */
	off = ahead->animation_off;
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
	moves = css_engine_moves(css, element, ahead->lane_style);
	if (moves) {
		*scratch = *ahead->lane_style;
		ahead->counts.consumed++;
		error = css_engine_restyle_commit(css, element, parent, scratch, ahead->lane_record, style);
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
	int current,
	struct css_style *scratch,
	const struct css_style **style)
{
	struct ahead_slot *slot;
	uint64_t began;
	int unreached;
	int retired;
	int usable;
	int sample;
	int off;
	int error;

	/* The root is not computed ahead; nor is anything when no lane's result can be used, or animations are suppressed now (a lane computed them). */
	if (parent == NULL) {
		ahead->counts.own++;
		ahead->counts.unvisited++;
		error = css_engine_restyle(css, element, parent, scratch, style);
		return error;
	}
	off = ahead->animation_off;
	if (!ahead->ran || off) {
		/* What the engine keeps current is a hit. */
		if (current) {
			ahead->counts.hits++;
			error = css_engine_restyle(css, element, parent, scratch, style);
			return error;
		}
		ahead->counts.own++;
		error = ahead_own_restyle(ahead, css, element, parent, scratch, style);
		return error;
	}
	unreached = 0;

	/* A style that is current is the one to give (the engine counts it). */
	slot = ahead_find(ahead, element);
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
			if (ahead->verify)
				ahead_verify(ahead, css, element, parent, slot->result);
			sample = (++ahead->consume_tick % AHEAD_SAMPLE_EVERY) == 0U;
			began = 0;
			if (sample)
				began = wb_os_monotonic_ns();
			*scratch = slot->result->style;
			slot->outcome = AHEAD_CONSUMED;
			ahead->counts.consumed++;
			error = css_engine_restyle_commit(css, element, parent, scratch, &slot->result->record, style);
			if (sample)
				ahead_consume_sample(ahead, wb_os_monotonic_ns() - began);
			return error;
		}
	}

	/* The prediction was wrong, or there was none: the engine computes, and it is told why. */
	if (slot == NULL || slot->state == AHEAD_NONE) {
		ahead->counts.unvisited++;
		unreached = 1;
	} else if (slot->state == AHEAD_KEPT) {
		ahead->counts.mispredicted++;
	} else if (slot->state == AHEAD_COMPUTED) {
		ahead->counts.mispredicted++;
		ahead->counts.parent_differs++;
	}

	/*
	 * An element the walk did not reach whose flat parent or host was computed and retires what inherits from it, or
	 * that the engine computed itself (a style predicted kept that it did not keep), is a restyle the walk could not take.
	 */
	if (unreached && slot != NULL) {
		retired = ahead_retired_above(slot->parent);
		if (!retired)
			retired = ahead_retired_above(slot->host);
		if (retired)
			ahead->counts.parent_retired++;
	}
	if (slot != NULL)
		slot->outcome = AHEAD_OWN;
	ahead->counts.own++;
	error = ahead_own_restyle(ahead, css, element, parent, scratch, style);
	return error;
}

/* The engine's own style of an element a restyle brings current (one in AHEAD_SAMPLE_EVERY is timed, as ahead_own_compute does). */
static int
ahead_own_restyle(
	struct layout_ahead *ahead,
	struct css_engine *css,
	struct dom_element *element,
	const struct css_style *parent,
	struct css_style *scratch,
	const struct css_style **style)
{
	uint64_t began;
	int error;

	/* Not timed. */
	if ((++ahead->own_tick % AHEAD_SAMPLE_EVERY) != 0U)
		return css_engine_restyle(css, element, parent, scratch, style);

	/* Timed. */
	began = wb_os_monotonic_ns();
	error = css_engine_restyle(css, element, parent, scratch, style);
	ahead->own_sample_ns += wb_os_monotonic_ns() - began;
	ahead->own_samples++;
	return error;
}

/*
 * Tells whether the commit of a slot that stands above an element (its flat parent or its host) changed what the element
 * inherits: the walk computed it and it retires, or the pass computed it itself.
 */
static int
ahead_retired_above(
	const struct ahead_slot *above)
{
	/* No such slot. */
	if (above == NULL)
		return 0;

	/* Computed by the walk, and retiring. */
	if (above->state == AHEAD_COMPUTED && above->retires != 0)
		return 1;

	/* Computed by the engine itself. */
	return above->outcome == AHEAD_OWN;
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

/* Makes the slot of an element (NULL for no memory, past the limit of the pass's memory, or when it has one already). */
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
	int fitted;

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

	/* The pass's memory is limited: past it the elements are left to the pass, with what is below them. */
	fitted = ahead_take(ahead, sizeof(*slot));
	if (!fitted) {
		ahead->counts.capped++;
		return NULL;
	}
	slot = ahead_alloc(&ahead->arena, sizeof(*slot), 1);
	if (slot == NULL) {
		ahead_give(ahead, sizeof(*slot));
		return NULL;
	}
	slot->element = (struct dom_element *)element;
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

/*
 * Counts bytes against the pass's limit (LAYOUT_AHEAD_BYTES_MAX) before they are taken; returns 0, taking nothing, when
 * they would pass it.  The lanes count at once, so the count is atomic.
 */
static int
ahead_take(
	struct layout_ahead *ahead,
	size_t size)
{
	size_t total;

	/* The bytes are counted first, and given back when they do not fit. */
	total = portable_atomic_add_fetch(&ahead->taken, size, PORTABLE_RELAXED);
	if (total > LAYOUT_AHEAD_BYTES_MAX) {
		portable_atomic_sub_fetch(&ahead->taken, size, PORTABLE_RELAXED);
		return 0;
	}

	/* The bytes fit. */
	return 1;
}

/*
 * Keeps the time of one taking of a style from the walk.  A sample is kept at most a few times the time a taking has
 * taken so far: the engine's tables grow now and then, and a thread that is preempted takes a long time, and neither is
 * what a taking costs (one such sample in a few dozen would be the whole of the average).
 */
static void
ahead_consume_sample(
	struct layout_ahead *ahead,
	uint64_t took)
{
	uint64_t most;

	most = AHEAD_SAMPLE_CAP * layout_kappa(LAYOUT_KAPPA_CONSUME);
	if (took > most)
		took = most;
	ahead->consume_sample_ns += took;
	ahead->consume_samples++;
}

/* Makes the style and the record a lane's computation is made into (the first time they are wanted); 0 when there is no memory. */
static int
ahead_scratch(
	struct layout_ahead *ahead)
{
	if (ahead->lane_style == NULL)
		ahead->lane_style = malloc(sizeof(*ahead->lane_style));
	if (ahead->lane_record == NULL)
		ahead->lane_record = malloc(sizeof(*ahead->lane_record));
	return ahead->lane_style != NULL && ahead->lane_record != NULL;
}

/*
 * Tells whether the pass hands the styles to the engine as they are asked for, with nothing to keep or take: the engine
 * computes every style itself and nothing of the pass is computed ahead (or the pass has not begun to, or it did not,
 * or it is over).  It is what the pass's state says, never set by itself.
 */
static void
ahead_direct_update(
	struct layout_ahead *ahead)
{
	int idle;

	idle = ahead->mode == LAYOUT_AHEAD_OFF;
	if (ahead->mode == LAYOUT_AHEAD_SERIAL || ahead->mode == LAYOUT_AHEAD_PARALLEL)
		idle = !ahead->ran && !ahead->pilot_pending;
	ahead->direct = !ahead->profile && idle;
}

/* Gives back bytes ahead_take counted that were not used (the memory for them could not be had). */
static void
ahead_give(
	struct layout_ahead *ahead,
	size_t size)
{
	portable_atomic_sub_fetch(&ahead->taken, size, PORTABLE_RELAXED);
}

/* A moving average of 3/4 of the old value and 1/4 of the new sample; the first sample (have is 0) is the value. */
static uint64_t
ahead_ema(
	uint64_t old,
	uint32_t have,
	uint64_t sample)
{
	if (have == 0U)
		return sample;
	return (3U * old + sample) / 4U;
}

/* Counts the elements the memo's own time was learned from (it stops at the most it holds). */
static void
ahead_memo_elements(
	struct css_ahead_memo *memo,
	uint64_t elements)
{
	uint64_t sum;

	sum = (uint64_t)memo->own_elements + elements;
	memo->own_elements = sum > UINT32_MAX ? UINT32_MAX : (uint32_t)sum;
}

/*
 * What computing the style of one element ahead gains the pass, in nanoseconds (negative when it loses): the engine's own
 * style of it, less what it costs the engine to take the style from the walk, less the lanes' share of computing it.
 * What the engine's own style takes and what a lane's takes are the memo's (this page's), or the process's when the
 * engine has none yet.
 */
static int64_t
ahead_gain(
	struct layout_ahead *ahead,
	unsigned lanes)
{
	const struct css_ahead_memo *memo;
	uint64_t own;
	uint64_t cons;
	uint64_t lane;

	/* Each in its order of what is known. */
	memo = css_engine_ahead_memo(ahead->css);
	own = layout_kappa(LAYOUT_KAPPA_OWN);
	if (memo->own_samples != 0U)
		own = memo->own_ns;
	cons = layout_kappa(LAYOUT_KAPPA_CONSUME);
	lane = layout_kappa(LAYOUT_KAPPA_STYLE);
	if (memo->lane_samples != 0U)
		lane = memo->lane_ns;
	else if (memo->miss_ns != 0U)
		lane = memo->miss_ns * layout_kappa(LAYOUT_KAPPA_RATIO) / 1024U;
	ahead->kappa_own = own;
	ahead->kappa_cons = cons;
	ahead->kappa_lane = lane;
	return (int64_t)own - (int64_t)cons - (int64_t)(lane / (lanes != 0U ? lanes : 1U));
}

/* Takes memory from an arena of the pass (the bytes were counted by ahead_take). */
static void *
ahead_alloc(
	struct wb_arena *arena,
	size_t size,
	int zero)
{
	/* Zeroed or not, as asked. */
	if (zero)
		return wb_arena_zalloc(arena, size);
	return wb_arena_alloc(arena, size);
}

/*
 * Makes the slots of the flat tree below the root, and says what each is worth: the weighing walk, which runs on the
 * thread that makes the pass before any style is computed (the slots are only read afterwards).
 */
static void
ahead_weigh(
	struct layout_ahead *ahead,
	struct dom_element *root,
	int depth)
{
	/* The root's children hang from the root's own slot, which is the sum of theirs. */
	ahead_weigh_children(ahead, &root->node, &ahead->root_slot, depth);
}

/*
 * Walks the children of a node as box_build_children does (and restyle_children): a shadow tree's children, the nodes
 * a slot was given (its own children when none), or the ordinary children.
 */
static void
ahead_weigh_children(
	struct layout_ahead *ahead,
	struct dom_node *node,
	struct ahead_slot *slot,
	int depth)
{
	const struct ahead_slot *host_slot;
	struct dom_element *host;
	struct dom_node *child;
	int assigned;

	/* An element with a shadow tree stands for the shadow tree's children. */
	if (node->type == DOM_ELEMENT && ((struct dom_element *)node)->shadow_root != NULL) {
		for (child = ((struct dom_element *)node)->shadow_root->first_child; child != NULL; child = child->next)
			ahead_weigh_child(ahead, child, slot, NULL, depth);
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
			for (child = dom_slot_next_assigned((struct dom_element *)node, NULL); child != NULL;
			    child = dom_slot_next_assigned((struct dom_element *)node, child)) {
				assigned = 1;
				ahead_weigh_child(ahead, child, slot, host_slot, depth);
			}
			if (assigned)
				return;
		}
	}

	/* Each child. */
	for (child = node->first_child; child != NULL; child = child->next)
		ahead_weigh_child(ahead, child, slot, NULL, depth);
}

/* Weighs the element a child stands for (only elements have styles), and what is below it. */
static void
ahead_weigh_child(
	struct layout_ahead *ahead,
	struct dom_node *node,
	struct ahead_slot *slot,
	const struct ahead_slot *host_slot,
	int depth)
{
	if (node->type != DOM_ELEMENT)
		return;
	ahead_weigh_element(ahead, (struct dom_element *)node, slot, host_slot, depth);
}

/*
 * Makes the slot of an element: its kept style when it is current, its weight (what computing it costs: 1 for an
 * element with no current kept style), and the sums over what is below it.  Whether the walk that computes ahead goes
 * below is not known yet (it depends on the style), so every element below counts.
 */
static void
ahead_weigh_element(
	struct layout_ahead *ahead,
	struct dom_element *element,
	struct ahead_slot *parent_slot,
	const struct ahead_slot *host_slot,
	int depth)
{
	struct ahead_slot *slot;
	struct css_style *copy;
	int visited;
	int asked;
	int fitted;

	/* Boxes past the depth limit are dropped. */
	if (depth > LAYOUT_ELEMENT_DEPTH_MAX)
		return;
	slot = ahead_slot_new(ahead, element, parent_slot);
	if (slot == NULL)
		return;

	/* The style the engine keeps for it that is current now: nothing writes the engine's styles while the lanes run, so it is what the lane will see. */
	slot->kept = css_engine_kept_style(ahead->css, element);
	slot->depth = (int16_t)depth;
	slot->order = ahead->order_next;
	ahead->order_next++;
	slot->host = host_slot;
	slot->retires = 1;

	/*
	 * A restyle computes only the styles that have no current kept style.  A build kept none when it began: the ones it
	 * has kept now are those it computed itself in the pilot, which stay as they are (given to the walk as a copy, as the
	 * engine writes what it keeps when it commits the element again, and the styles computed from the copy must be told
	 * from the ones the pass has now).
	 */
	slot->own = 1;
	if (slot->kept != NULL) {
		if (ahead->pass == LAYOUT_AHEAD_RESTYLE) {
			slot->own = 0;
		} else {
			fitted = ahead_take(ahead, sizeof(*copy));
			copy = NULL;
			if (fitted)
				copy = ahead_alloc(&ahead->arena, sizeof(*copy), 0);
			if (copy != NULL) {
				*copy = *slot->kept;
				slot->kept = copy;
				slot->outcome = AHEAD_HIT;
				slot->own = 0;
			} else {
				if (fitted)
					ahead_give(ahead, sizeof(*copy));
				slot->kept = NULL;
			}
		}
	}
	slot->sub = slot->own;
	slot->all = 1;

	/* It is the parent's last child so far. */
	if (parent_slot->last == NULL)
		parent_slot->first = slot;
	else
		parent_slot->last->next = slot;
	parent_slot->last = slot;

	/* What is below it, and then its sums go to its parent's. */
	ahead_weigh_children(ahead, &element->node, slot, depth + 1);

	/*
	 * What the page's history says of a link the walk that computes ahead will compute (or computes something below):
	 * a lane reads it from here, as it may not ask the page.  A link no lane reaches is not asked.
	 */
	if (slot->own != 0U || slot->sub != 0U) {
		visited = 0;
		asked = css_engine_link_visited(ahead->css, element, &visited);
		if (asked == 0) {
			slot->link = visited ? AHEAD_LINK_VISITED : AHEAD_LINK_UNVISITED;
			ahead->counts.links++;
		}
	}
	parent_slot->sub += slot->sub;
	parent_slot->all += slot->all;
}

/*
 * Tells whether the walk that computes ahead leaves a child alone: in a restyle, a child whose subtree has every style
 * kept and current, and that is predicted to be given as kept, because neither its parent's nor its host's commit
 * retires what it inherits.  The pass finds those styles current.
 */
static int
ahead_child_skipped(
	const struct layout_ahead *ahead,
	const struct ahead_slot *slot,
	const struct ahead_slot *child)
{
	/* A build computes every style. */
	if (ahead->pass != LAYOUT_AHEAD_RESTYLE)
		return 0;

	/* Something in the subtree has no current kept style. */
	if (child->sub != 0U)
		return 0;

	/* The child's own style is kept, and the commit of its parent (or its host) may retire it. */
	if (child->kept == NULL)
		return 0;
	if (slot->retires != 0)
		return 0;
	if (child->host != NULL && child->host->retires != 0)
		return 0;

	/* The child's subtree is left to the pass. */
	return 1;
}

/*
 * Computes the style of an element's slot on the lane unless it is predicted to be kept, then goes on to its children
 * when the pass will build them.  What the lane gives up or fails is left to the pass, with the elements below it.
 */
static void
ahead_visit(
	struct layout_ahead *ahead,
	struct ahead_lane *lc,
	struct ahead_slot *slot,
	const struct css_style *parent_style)
{
	const struct ahead_slot *parent_slot;
	struct ahead_result *result;
	const struct css_style *style;
	const struct css_style *given;
	struct css_style *fixed;
	struct ahead_slot *summary;
	uint64_t began;
	enum ahead_below wanted;
	int predicted;
	int fitted;
	int error;

	/* A style the engine keeps that is current is predicted to be given as it is, unless the commit of an element it inherits from is predicted to retire it. */
	parent_slot = slot->parent;
	predicted = slot->kept != NULL && parent_slot->retires == 0;
	if (predicted && slot->host != NULL && slot->host->retires != 0)
		predicted = 0;
	if (predicted) {
		slot->state = AHEAD_KEPT;
		slot->retires = 0;
		lc->counts.kept++;
		style = slot->kept;
	} else {
		/* Otherwise it is computed on the lane: where the result is kept counts against the pass's memory. */
		if (lc->lane == NULL) {
			slot->state = AHEAD_FAILED;
			lc->counts.failed++;
			return;
		}
		fitted = ahead_take(ahead, sizeof(*result));
		if (!fitted) {
			lc->counts.capped++;
			return;
		}
		result = ahead_alloc(&lc->arena, sizeof(*result), 0);
		if (result == NULL) {
			ahead_give(ahead, sizeof(*result));
			slot->state = AHEAD_FAILED;
			lc->counts.failed++;
			return;
		}
		began = wb_os_monotonic_ns();
		error = css_lane_cascade(lc->lane, slot->element, parent_style, &result->style, &result->record);
		lc->counts.lane_ns += wb_os_monotonic_ns() - began;
		if (error != 0) {
			slot->state = AHEAD_FAILED;
			lc->counts.failed++;
			return;
		}
		if (result->record.stop != CSS_STOP_NONE) {
			slot->state = AHEAD_STOPPED;
			slot->stop = (unsigned char)result->record.stop;
			lc->counts.stopped++;
			if (result->record.stop > 0 && result->record.stop < CSS_STOPS)
				lc->counts.stops[result->record.stop]++;
			return;
		}
		slot->state = AHEAD_COMPUTED;
		slot->result = result;
		slot->retires = (unsigned char)css_engine_retires(ahead->css, slot->element, &result->style);
		lc->counts.computed++;
		style = &result->style;
	}

	/* What the children inherit from: the style, with a button's change when the pass builds boxes. */
	given = style;
	if (ahead->pass == LAYOUT_AHEAD_BUILD && style->display == CSS_DISPLAY_INLINE && slot->element->ns == DOM_NS_HTML &&
	    slot->element->tag == DOM_TAG_BUTTON) {
		fitted = ahead_take(ahead, sizeof(*fixed));
		if (!fitted) {
			lc->counts.capped++;
			return;
		}
		fixed = ahead_alloc(&lc->arena, sizeof(*fixed), 0);
		if (fixed == NULL) {
			ahead_give(ahead, sizeof(*fixed));
			return;
		}
		*fixed = *style;
		layout_button_style(slot->element, fixed);
		given = fixed;
	}

	/* Whether the pass builds the children, and from what style the walk goes on below. */
	wanted = ahead_children_wanted(ahead, slot->element, given, parent_style);
	if (wanted == AHEAD_BELOW_NONE)
		return;
	slot->children = given;

	/* A closed details element has boxes for its first summary only. */
	if (wanted == AHEAD_BELOW_SUMMARY) {
		summary = ahead_summary(slot);
		if (summary != NULL)
			ahead_visit(ahead, lc, summary, given);
		return;
	}
	ahead_visit_children(ahead, lc, slot, given);
}

/*
 * Visits the children of a slot in the walk's order, but those a restyle leaves alone.  When the engine is shared among
 * lanes and the children are worth it, they are cut into chunks that run on the pool's threads as one group.
 */
static void
ahead_visit_children(
	struct layout_ahead *ahead,
	struct ahead_lane *lc,
	struct ahead_slot *slot,
	const struct css_style *given)
{
	struct ahead_group group;
	struct ahead_slot *child;
	struct ahead_slot **children;
	uint64_t *est;
	uint32_t *ends;
	uint32_t *order;
	size_t count;
	size_t most;
	size_t chunks;
	size_t index;
	size_t bytes;
	uint64_t weight;
	unsigned from;
	int skipped;
	int fitted;
	int error;

	/* The children the walk goes to: a restyle leaves some alone. */
	count = 0;
	for (child = slot->first; child != NULL; child = child->next) {
		skipped = ahead_child_skipped(ahead, slot, child);
		if (!skipped)
			count++;
	}

	/* Without sharing, or with one child, they are visited one after another, in the order the weighing walk met them. */
	if (!ahead->concurrent || count < 2U) {
		for (child = slot->first; child != NULL; child = child->next) {
			skipped = ahead_child_skipped(ahead, slot, child);
			if (skipped)
				continue;
			ahead_visit(ahead, lc, child, given);
		}
		return;
	}

	/* The room for what the group takes (counted against the pass's memory): the children, their estimates, and the chunks' ends and order. */
	most = (size_t)4U * ahead->lane_count;
	if (most > count)
		most = count;
	bytes = count * (sizeof(*children) + sizeof(*est)) + most * 2U * sizeof(*ends);
	fitted = ahead_take(ahead, bytes);
	children = NULL;
	if (fitted)
		children = ahead_alloc(&lc->arena, bytes, 0);
	if (fitted && children == NULL)
		ahead_give(ahead, bytes);
	if (children == NULL) {
		for (child = slot->first; child != NULL; child = child->next) {
			skipped = ahead_child_skipped(ahead, slot, child);
			if (skipped)
				continue;
			ahead_visit(ahead, lc, child, given);
		}
		return;
	}
	est = (uint64_t *)(void *)(children + count);
	ends = (uint32_t *)(void *)(est + count);
	order = ends + most;

	/* What each child is estimated to take: its weight (the elements below it when a commit above it retires what it inherits). */
	index = 0;
	for (child = slot->first; child != NULL; child = child->next) {
		skipped = ahead_child_skipped(ahead, slot, child);
		if (skipped)
			continue;
		weight = child->sub;
		if (ahead->pass == LAYOUT_AHEAD_RESTYLE && (slot->retires != 0 || (child->host != NULL && child->host->retires != 0)))
			weight = child->all;
		children[index] = child;
		est[index] = weight * ahead->kappa;
		index++;
	}

	/* The chunks; none when they are not worth a fork. */
	chunks = layout_chunks(est, count, &ahead->grain, ahead->lane_count, ends, order, most);
	if (chunks == 0U) {
		for (index = 0; index < count; index++)
			ahead_visit(ahead, lc, children[index], given);
		return;
	}

	/* The order the chunks are handed out in: the heaviest first, or the one a check asks for. */
	ahead_order_make(ahead, slot, order, chunks);

	/* The group, on this stack: it ends when every chunk has run. */
	group.ahead = ahead;
	group.children = children;
	group.ends = ends;
	group.given = given;
	lc->counts.forks++;
	lc->counts.tasks += chunks;
	if (ahead->env.kind == LAYOUT_PARALLEL_SERIAL_COPY) {
		/* A check: the chunks run on this thread, each on a lane of its own, in the order asked for. */
		for (index = 0; index < chunks; index++) {
			from = (unsigned)(order[index] % ahead->lane_count);
			ahead->lanes[from].used = 1;
			ahead_visit_chunk(&group, order[index], &ahead->lanes[from]);
		}
		return;
	}
	error = wb_fork_run(chunks, order, ahead_task, &group, (unsigned)(lc - ahead->lanes));
	if (error != 0)
		fprintf(stderr, "layout-ahead: a group of chunks failed: %d\n", error);
}

/* Visits the children of one chunk of a group, in order. */
static void
ahead_visit_chunk(
	const struct ahead_group *group,
	size_t chunk,
	struct ahead_lane *lc)
{
	size_t index;
	size_t end;

	/* From where the chunk before it ended to where it ends. */
	index = 0;
	if (chunk != 0U)
		index = group->ends[chunk - 1U];
	end = group->ends[chunk];
	for (; index < end; index++)
		ahead_visit(group->ahead, lc, group->children[index], group->given);
}

/* A task of a group (wb_fork_task): one chunk, on the lane of the thread that runs it.  It never fails: what a lane cannot do is left to the pass. */
static int
ahead_task(
	void *context,
	size_t index,
	unsigned lane)
{
	const struct ahead_group *group;
	struct layout_ahead *ahead;
	struct ahead_lane *lc;
	size_t first;

	/* The lane's own state: a lane is exclusive among the pool's threads. */
	group = context;
	ahead = group->ahead;
	assert(lane < ahead->lane_count);
	lc = &ahead->lanes[lane];
	lc->used = 1;

	/* A check that shuffles waits a little first, so that the chunks of a group do not begin in the order they were handed out in. */
	if (ahead->env.kind == LAYOUT_PARALLEL_SHUFFLE) {
		first = 0;
		if (index != 0U)
			first = group->ends[index - 1U];
		ahead_spin(ahead, group->children[first]->order);
	}
	ahead_visit_chunk(group, index, lc);
	return 0;
}

/*
 * Puts the order a group's chunks are handed out in as the environment asks: shuffled by the seed (always for a shuffling
 * check, and when the order is a seed), or reversed; the heaviest first is what it was given.  The seed of a group is
 * made of the seed of the environment and the number of the slot that forks it, not of the time or the thread.
 */
static void
ahead_order_make(
	const struct layout_ahead *ahead,
	const struct ahead_slot *slot,
	uint32_t *order,
	size_t chunks)
{
	uint64_t state;
	uint32_t keep;
	size_t index;
	size_t other;

	/* A shuffle, or a seed: the chunks in a random order that the seed makes. */
	if (ahead->env.kind == LAYOUT_PARALLEL_SHUFFLE || ahead->env.order == LAYOUT_ORDER_SEED) {
		for (index = 0; index < chunks; index++)
			order[index] = (uint32_t)index;
		state = ahead_mix(ahead->env.seed, slot == &ahead->root_slot ? 0U : (uint64_t)slot->order + 1U);
		for (index = chunks - 1U; index > 0U; index--) {
			state = ahead_mix(state, index);
			other = (size_t)(state % (index + 1U));
			keep = order[index];
			order[index] = order[other];
			order[other] = keep;
		}
		return;
	}

	/* Backwards. */
	if (ahead->env.order == LAYOUT_ORDER_REVERSE) {
		for (index = 0; index < chunks / 2U; index++) {
			keep = order[index];
			order[index] = order[chunks - 1U - index];
			order[chunks - 1U - index] = keep;
		}
	}
}

/* Mixes a seed and a number into a number that has no order to it (a step of splitmix64); it keeps no state. */
static uint64_t
ahead_mix(
	uint64_t seed,
	uint64_t key)
{
	uint64_t z;

	z = seed + (key + 1U) * 0x9e3779b97f4a7c15ULL;
	z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
	z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
	return z ^ (z >> 31);
}

/* Waits up to 20 microseconds, as many as the seed and the number of the element say. */
static void
ahead_spin(
	const struct layout_ahead *ahead,
	uint64_t key)
{
	uint64_t until;
	uint64_t now;

	/* The pool has no way to yield, so the wait runs the clock. */
	now = wb_os_monotonic_ns();
	until = now + ahead_mix(ahead->env.seed, key) % 20000U;
	while (now < until)
		now = wb_os_monotonic_ns();
}

/* Adds what the lanes counted and timed to the pass's. */
static void
ahead_lanes_join(
	struct layout_ahead *ahead)
{
	struct ahead_counts *to;
	struct ahead_counts *from;
	unsigned lane;
	unsigned stop;

	/* Each lane in turn: the pass was the only reader of the lanes' numbers, and the lanes are done. */
	to = &ahead->counts;
	for (lane = 0; lane < ahead->lane_count; lane++) {
		from = &ahead->lanes[lane].counts;
		to->computed += from->computed;
		to->kept += from->kept;
		to->stopped += from->stopped;
		for (stop = 0; stop < CSS_STOPS; stop++)
			to->stops[stop] += from->stops[stop];
		to->failed += from->failed;
		to->capped += from->capped;
		to->forks += from->forks;
		to->tasks += from->tasks;
		to->locks += from->locks;
		to->lane_ns += from->lane_ns;
		if (ahead->lanes[lane].used)
			to->lanes++;
		if (ahead->times != NULL)
			ahead_times_add(ahead->times, &ahead->lanes[lane].times);
	}
}

/* Adds the times of one lane's cascades to another's. */
static void
ahead_times_add(
	struct css_cascade_times *to,
	const struct css_cascade_times *from)
{
	/* Each part. */
	to->collect_ns += from->collect_ns;
	to->candidates_ns += from->candidates_ns;
	to->inline_ns += from->inline_ns;
	to->sort_ns += from->sort_ns;
	to->custom_ns += from->custom_ns;
	to->apply_ns += from->apply_ns;
	to->tail_ns += from->tail_ns;
	to->cascades += from->cascades;
	to->candidates += from->candidates;
	to->matches += from->matches;
}

/*
 * Tells which of an element's children the pass asks for the styles of, as box_build_element builds its children
 * (given is its style with the button's change made, parent_style the one it inherits from) or restyle_element walks
 * them.  What is told wrong only costs time: the pass computes a style that is missing, and leaves one it does not need.
 */
static enum ahead_below
ahead_children_wanted(
	const struct layout_ahead *ahead,
	const struct dom_element *element,
	const struct css_style *given,
	const struct css_style *parent_style)
{
	struct layout_kind kind;
	int closed;
	int imaged_kind;
	int contents;
	int childless;

	/* display: none makes no box, for the element or its children; a table column neither (the pass computes the columns itself). */
	if (given->display == CSS_DISPLAY_NONE || given->display == CSS_DISPLAY_TABLE_COLUMN)
		return AHEAD_BELOW_NONE;

	/*
	 * A details element without the open attribute has its content hidden by the user agent's sheet.  A page's rule for
	 * ::details-content may show it: the lanes compute no pseudo-element's style, so its styles are left to the pass.
	 */
	closed = element->ns == DOM_NS_HTML && element->tag == DOM_TAG_DETAILS &&
	    (given->pseudo_elements & (1 << CSS_PSEUDO_ELEMENT_DETAILS_CONTENT)) != 0 && dom_attribute_ascii(element, "open") == NULL;

	/* The restyle walk goes below everything but what has no boxes for its children (a list box's options it does). */
	if (ahead->pass == LAYOUT_AHEAD_RESTYLE) {
		contents = given->display == CSS_DISPLAY_CONTENTS;
		childless = layout_element_restyle_childless(element, contents);
		if (!childless)
			childless = layout_element_skips(element, given, parent_style);
		if (childless)
			return AHEAD_BELOW_NONE;
		return closed && !contents ? AHEAD_BELOW_SUMMARY : AHEAD_BELOW_ALL;
	}

	/* display: contents makes no box, and its children's go to the parent (but an iframe's and a loaded object's stay in the document). */
	if (given->display == CSS_DISPLAY_CONTENTS) {
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_IFRAME)
			return AHEAD_BELOW_NONE;
		childless = layout_element_loaded_object(element);
		return childless ? AHEAD_BELOW_NONE : AHEAD_BELOW_ALL;
	}

	/* An <svg> or an <object> may be shown as an image, which only the pass knows (its children are left to it). */
	imaged_kind = (element->ns == DOM_NS_SVG && element->tag == DOM_TAG_SVG) ||
	    (element->ns == DOM_NS_HTML && (element->tag == DOM_TAG_OBJECT || element->tag == DOM_TAG_EMBED));
	if (ahead->images && imaged_kind)
		return AHEAD_BELOW_NONE;

	/* A replaced box, an iframe, a loaded object and a bare checkbox or radio build no children. */
	layout_kind_of(element, given, 0, 0, &kind);
	if (kind.replaced || kind.is_iframe || kind.is_loaded_object || kind.is_bare)
		return AHEAD_BELOW_NONE;

	/* A build for what is asked of skipped content skips none. */
	if (ahead->unskip)
		return AHEAD_BELOW_ALL;

	/* The content of a box with content-visibility hidden is skipped; an item of a flex or grid container is a block (one whose parent is display: contents is not told, and has its children's styles computed for nothing). */
	if (layout_element_skips(element, given, parent_style))
		return AHEAD_BELOW_NONE;

	/* A closed details element has boxes for its summary, any other element for every child. */
	return closed ? AHEAD_BELOW_SUMMARY : AHEAD_BELOW_ALL;
}

/* Finds the slot of a details element's first summary child (NULL when it has none, or the weighing made no slot for it). */
static struct ahead_slot *
ahead_summary(
	const struct ahead_slot *slot)
{
	struct dom_node *child;
	struct ahead_slot *below;

	/* The first summary among the children: a later one is content. */
	for (child = slot->element->node.first_child; child != NULL; child = child->next) {
		if (dom_element_is(child, DOM_NS_HTML, DOM_TAG_SUMMARY))
			break;
	}
	if (child == NULL)
		return NULL;

	/* Its slot, among the details element's. */
	for (below = slot->first; below != NULL; below = below->next) {
		if (&below->element->node == child)
			return below;
	}
	return NULL;
}

/* Reads how the styles are given (BROWSER_LAYOUT_STYLE_AHEAD); a value that is not a mode's name is the default. */
static enum layout_ahead_mode
ahead_mode_read(void)
{
	const char *value;
	int mode;
	int same;

	/* Read once: what was read before is given. */
	mode = portable_atomic_load(&ahead_mode_state, PORTABLE_ACQUIRE);
	if (mode >= 0)
		return (enum layout_ahead_mode)mode;

	/* The environment's choice, if it names a mode; otherwise the mode used when nothing is asked for. */
	mode = LAYOUT_AHEAD_DEFAULT;
	value = getenv("BROWSER_LAYOUT_STYLE_AHEAD");
	if (value != NULL) {
		same = strcmp(value, "off") == 0;
		if (same)
			mode = LAYOUT_AHEAD_OFF;
		same = strcmp(value, "inline") == 0;
		if (same)
			mode = LAYOUT_AHEAD_INLINE;
		same = strcmp(value, "serial") == 0;
		if (same)
			mode = LAYOUT_AHEAD_SERIAL;
		same = strcmp(value, "parallel") == 0;
		if (same)
			mode = LAYOUT_AHEAD_PARALLEL;
	}

	/* Keeps it for the next pass. */
	portable_atomic_store(&ahead_mode_state, mode, PORTABLE_RELEASE);
	return (enum layout_ahead_mode)mode;
}

/* Reads how much of the log of the styles is asked for (BROWSER_LAYOUT_STYLE_LOG: 1 the lines of a pass, 2 a line for each style too); anything else is 0. */
static int
ahead_log_read(void)
{
	const char *value;
	int log;
	int same;

	/* Read once: what was read before is given. */
	log = portable_atomic_load(&ahead_log_state, PORTABLE_ACQUIRE);
	if (log >= 0)
		return log;

	/* The environment's choice; anything else is no log. */
	log = 0;
	value = getenv("BROWSER_LAYOUT_STYLE_LOG");
	if (value != NULL) {
		same = strcmp(value, "1") == 0;
		if (same)
			log = 1;
		same = strcmp(value, "2") == 0;
		if (same)
			log = 2;
	}

	/* Keeps it for the next pass. */
	portable_atomic_store(&ahead_log_state, log, PORTABLE_RELEASE);
	return log;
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
	if (!ahead_scratch(ahead))
		return 0;
	error = css_lane_open(css, &lane);
	if (error != 0)
		return 0;
	if (ahead->times != NULL)
		css_lane_set_times(lane, ahead->times);

	/* The cascade on it, and the check that it left the engine's shared part as it found it. */
	cascade_error = css_lane_cascade(lane, element, parent, ahead->lane_style, ahead->lane_record);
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
	if (ahead->lane_record->stop != CSS_STOP_NONE) {
		ahead->counts.stopped++;
		if (ahead->lane_record->stop > 0 && ahead->lane_record->stop < CSS_STOPS)
			ahead->counts.stops[ahead->lane_record->stop]++;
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
	if (mode == LAYOUT_AHEAD_PARALLEL)
		return "parallel";
	return "off";
}

/*
 * What a lane reads of a link's history (css_lane_set_visited): what the weighing walk asked of the page for the element.
 * An element the walk did not ask about is not answered (the lane gives the style up).
 */
static int
ahead_visited_read(
	void *context,
	const struct dom_element *element,
	int *visited)
{
	struct layout_ahead *ahead;
	const struct ahead_slot *slot;

	ahead = context;
	slot = ahead_find(ahead, element);
	if (slot == NULL || slot->link == AHEAD_LINK_NONE)
		return ENOENT;
	*visited = slot->link == AHEAD_LINK_VISITED;
	return 0;
}

/* What the lane of a check reads of a link's history: the page's own answer, as the lane runs on the thread of the pass with no other lane. */
static int
ahead_verify_visited(
	void *context,
	const struct dom_element *element,
	int *visited)
{
	struct layout_ahead *ahead;

	ahead = context;
	return css_engine_link_visited(ahead->css, (struct dom_element *)element, visited);
}

/*
 * Makes ready what the lanes only read, for every element of the document (the elements of the shadow trees and the
 * light children no slot was given to too: a selector looks at them all): the class table's entry of the element.  No
 * lane is open, so nothing else is using the engine.
 */
static void
ahead_prepare_tree(
	struct layout_ahead *ahead,
	struct dom_node *root,
	uint64_t *nodes)
{
	struct dom_element *element;
	struct dom_node *node;

	/* Each node of the tree, in the order of the document. */
	node = root;
	while (node != NULL) {
		if (node->type == DOM_ELEMENT) {
			element = (struct dom_element *)node;
			(*nodes)++;

			/* A failure is left to the lanes: an entry that is missing gives the style up. */
			(void)css_engine_prepare_element(ahead->css, element);
			if (element->shadow_root != NULL)
				ahead_prepare_tree(ahead, element->shadow_root, nodes);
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

/*
 * Computes the style of an element again on a lane of its own, on the thread of the pass and from the parent the pass
 * has now, and compares it with the one computed ahead (the style and what the cascade left in its record): a check
 * that the walk that computed ahead on other threads made what one thread makes.  A lane per style, as the lane of
 * the inline mode: the engine's tables grow as the pass keeps styles, and a lane opened once would copy them early.
 */
static void
ahead_verify(
	struct layout_ahead *ahead,
	struct css_engine *css,
	struct dom_element *element,
	const struct css_style *parent,
	const struct ahead_result *result)
{
	struct css_lane *lane;
	int cascade_error;
	int closed;
	int same;
	int error;

	/* A lane for this style. */
	if (!ahead_scratch(ahead))
		return;
	error = css_lane_open(css, &lane);
	if (error != 0)
		return;
	css_lane_set_visited(lane, ahead_verify_visited, ahead);
	cascade_error = css_lane_cascade(lane, element, parent, ahead->lane_style, ahead->lane_record);
	closed = css_lane_close(lane);
	if (closed != 0) {
		ahead->counts.lane_violations++;
		return;
	}

	/* What the lane did not make is not compared. */
	if (cascade_error != 0 || ahead->lane_record->stop != CSS_STOP_NONE)
		return;

	/* The style and the record are the ones the walk computed ahead made. */
	ahead->counts.style_verified++;
	same = css_style_equal(&result->style, ahead->lane_style);
	if (same)
		same = ahead_record_equal(&result->record, ahead->lane_record);
	if (same)
		return;
	ahead->counts.style_differ++;
	if (ahead->style_told < AHEAD_DIFFERS_TOLD) {
		ahead->style_told++;
		fprintf(stderr, "css-lane: parallel style differs tag=%d ns=%d\n", (int)element->tag, (int)element->ns);
	}
}

/*
 * Tells whether two records leave the same behind: the same facts, and the same marks that the commit would still put on
 * a node (a cascade that finds a mark on a node already does not record it, so what the node has is taken away from
 * both: the marks of the elements committed before this one are on the nodes by now, and were not when the other record
 * was made).
 */
static int
ahead_record_equal(
	const struct css_cascade_record *a,
	const struct css_cascade_record *b)
{
	uint32_t left_flags;
	uint32_t right_flags;
	unsigned left;
	unsigned right;
	unsigned a_marks;
	unsigned b_marks;
	int found;

	/* The facts. */
	if (a->stop != b->stop || a->anchor_clear != b->anchor_clear || a->contained != b->contained ||
	    a->container_missed != b->container_missed)
		return 0;

	/* Each mark of one that would still change its node is among the other's, and no other. */
	a_marks = 0;
	for (left = 0; left < a->flag_count; left++) {
		left_flags = a->flags[left].flags & ~a->flags[left].node->flags;
		if (left_flags == 0U)
			continue;
		a_marks++;
		found = 0;
		for (right = 0; right < b->flag_count; right++) {
			right_flags = b->flags[right].flags & ~b->flags[right].node->flags;
			if (a->flags[left].node == b->flags[right].node && left_flags == right_flags) {
				found = 1;
				break;
			}
		}
		if (!found)
			return 0;
	}
	b_marks = 0;
	for (right = 0; right < b->flag_count; right++) {
		right_flags = b->flags[right].flags & ~b->flags[right].node->flags;
		if (right_flags != 0U)
			b_marks++;
	}
	return a_marks == b_marks;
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
	same = css_style_equal(ahead->lane_style, style);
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
