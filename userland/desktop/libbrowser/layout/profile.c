/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The measuring of the layout (see profile.h).
 */

#include "layout/layout.h"
#include "layout/profile.h"
#include "layout/ahead.h"
#include "base/os-time.h"
#include "base/stats.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The containers nested in one another that are recorded at once (a deeper one is not recorded). */
#define PROFILE_NEST		64

/* The buckets of the histograms: of a subtree's weight (by the bit length, up to 2^15 and above) and of its height (up to 2^7 and above). */
#define PROFILE_WEIGHT_BUCKETS	16
#define PROFILE_HEIGHT_BUCKETS	8

/* The stack the high-water mark is looked for in: the pattern's block, the pattern, the margin left below the build's frame, and the window in KiB by default. */
#define PROFILE_FILL_BLOCK	4096U
#define PROFILE_PATTERN		0xA5U
#define PROFILE_MARGIN		512U
#define PROFILE_WINDOW_KIB	1024U

/*
 * The cases the longest chain of work of a parallel layout (its span, the time it takes on as many lanes as
 * there are items) is worked out for: whether a phase must have as much work as a threshold to be forked,
 * and whether the automatic minimums (M2) stay on the calling thread.  A case's number is mode * 2 + threshold.
 * On a number of lanes the time is at least the larger of the work over the lanes and the span, and at most
 * the span plus what is left of the work over the lanes.
 */
#define PROFILE_VARIANTS	4
#define PROFILE_THRESHOLDS	2
#define PROFILE_MIN_US		100

/* The cases of the model that takes a subtree's weight for its time: with no threshold, and with a group of this weight at least forked. */
#define PROFILE_MODEL		2
#define PROFILE_MIN_WEIGHT	48U

/* A text counts as this many characters to a box in a subtree's weight (a text's width is measured, which a box's count does not show). */
#define PROFILE_TEXT_UNIT	32U

/* A container's record while it is laid out. */
struct layout_profile {
	enum layout_profile_kind kind;
	size_t nest;
	size_t box_depth;
	size_t items;
	size_t first;
	size_t second;
	uint64_t weight_sum;
	uint64_t weight_max;
	uint64_t weight_second;
	uint64_t height_max;
	uint64_t stack;
	int64_t start;
	int64_t phase[LAYOUT_PROFILE_PHASES];
	/* The task of an item that is under way, and what the containers inside it would save (per case). */
	int in_task;
	int64_t task_saved[PROFILE_VARIANTS];
	/* What the containers inside the container's own code, outside the tasks, would save. */
	int64_t serial_saved[PROFILE_VARIANTS];
	/* The time the containers inside the task under way took, and the time those outside the tasks took. */
	int64_t task_nested;
	int64_t serial_nested;
	/* The time of each phase less what the containers inside it took. */
	int64_t phase_own[LAYOUT_PROFILE_PHASES];
	/* The tasks of each phase: the time they took, and per case the sum and the longest of their spans. */
	int64_t task_work[LAYOUT_PROFILE_PHASES];
	int64_t span_sum[LAYOUT_PROFILE_PHASES][PROFILE_VARIANTS];
	int64_t span_max[LAYOUT_PROFILE_PHASES][PROFILE_VARIANTS];
};

/* The sizes of the parts of a build's tree, as histograms and totals. */
struct profile_sizes {
	uint64_t count;
	uint64_t weight_bucket[PROFILE_WEIGHT_BUCKETS];
	uint64_t height_bucket[PROFILE_HEIGHT_BUCKETS];
};

/* What a build has counted so far. */
struct profile_build {
	uint64_t flex;
	uint64_t grid;
	struct profile_sizes items;
	uint64_t stack_max;
	uint64_t stack_boxes;
	int stack_boxes_whole;
	size_t depth_max;
	/* The totals of the containers no other container encloses (the process's counters get them too). */
	int64_t outer_us[2];
	/* The time of those containers' layout, and per case the time it would take when their items were laid out on several lanes. */
	int64_t outer_work;
	int64_t outer_span[PROFILE_VARIANTS];
};

/* The parts of the building of the boxes: the time each took and how many times, the cascade's parts, and the tree and the way the styles were given. */
struct profile_construct {
	int64_t ns[LAYOUT_CONSTRUCT_PARTS];
	uint64_t count[LAYOUT_CONSTRUCT_PARTS];
	struct css_cascade_times cascade;
	uint64_t tree;
	int mode;
};

static struct layout_profile profile_records[PROFILE_NEST];
static size_t profile_nest;
static int64_t profile_overhead;
static struct profile_build profile_build;
static struct profile_construct profile_construct;

/* The stack of the build: the address its frame is taken at, the lowest and highest address of the pattern, and the window. */
static uintptr_t profile_base;
static uintptr_t profile_floor;
static uintptr_t profile_top;

/* What the recursion of the fill leaves, so that a compiler cannot take its frames away. */
static volatile unsigned char profile_sink;

static void (*volatile profile_fill_function)(unsigned levels);

/* The stats' counters each phase is added to (the first four of a flex container; the last four of a grid container's). */
static const enum wb_stat profile_flex_stats[] = {
	WB_STAT_LAYOUT_FLEX_M1_US, WB_STAT_LAYOUT_FLEX_M2_US, WB_STAT_LAYOUT_FLEX_L_US, WB_STAT_LAYOUT_FLEX_S_US
};
static const enum wb_stat profile_grid_stats[] = {
	WB_STAT_LAYOUT_GRID_COLUMNS_US, WB_STAT_LAYOUT_GRID_L_US, WB_STAT_LAYOUT_GRID_ROWS_US, WB_STAT_LAYOUT_GRID_S_US
};

/* What the walk of the finished tree counts. */
struct profile_tree {
	uint64_t boxes;
	uint64_t height;
	uint64_t parents;
	uint64_t siblings;
	uint64_t floats;
	uint64_t flow_weight;
	uint64_t floatless_weight;
	struct profile_sizes children;
	uint64_t span[PROFILE_MODEL];
};

static int64_t profile_real(void);
static void profile_write_construct(int64_t build_us);
static int64_t profile_threshold(int index);
static int64_t profile_span(const struct layout_profile *profile, int64_t total, int variant);
static unsigned profile_log2(uint64_t value);
static void profile_count(struct profile_sizes *sizes, uint64_t weight, uint64_t height);
static void profile_write_buckets(const uint64_t *bucket, size_t count);
static uint64_t profile_own_weight(const struct layout_box *box);
static void profile_measure(const struct layout_box *root, uint64_t *weight, uint64_t *height);
static size_t profile_window(void);
static void profile_fill(unsigned levels);
static void profile_stack_clear(uintptr_t base);
static uint64_t profile_stack_used(int *whole);
static int profile_block_parent(const struct layout_box *box);
static uint64_t profile_walk(struct profile_tree *tree, const struct layout_box *box, int inside, uint64_t *height, int *floats, uint64_t *span);
static int profile_model_parent(const struct layout_box *box);

/* Tells whether the profile is on, read once (a race writes the same value). */
int
layout_profile_on(
	void)
{
	static int state = -1;
	const char *value;
	int made;

	made = state;
	if (made >= 0)
		return made;
	value = getenv("BROWSER_LAYOUT_PAR_PROFILE");
	made = value != NULL && strcmp(value, "1") == 0;
	state = made;
	return made;
}

/* The clock less the time of the measuring. */
int64_t
layout_profile_now(
	void)
{
	if (!layout_profile_on())
		return wb_stats_now_us();
	return profile_real() - profile_overhead;
}

/* Starts a build's measuring. */
void
layout_profile_build_begin(
	void)
{
	volatile unsigned char marker;

	if (!layout_profile_on())
		return;
	memset(&profile_build, 0, sizeof(profile_build));
	memset(&profile_construct, 0, sizeof(profile_construct));
	profile_nest = 0;
	profile_stack_clear((uintptr_t)&marker);
}

/* Ends the building of the boxes and starts the layout proper: the stack the building used is noted, and the pattern laid again. */
void
layout_profile_layout_begin(
	void)
{
	volatile unsigned char marker;
	int whole;

	if (!layout_profile_on())
		return;
	profile_build.stack_boxes = profile_stack_used(&whole);
	profile_build.stack_boxes_whole = whole;
	profile_stack_clear((uintptr_t)&marker);
}

/* Ends a build's measuring and writes its line. */
void
layout_profile_build_end(
	const struct layout_tree *tree,
	int64_t build_us,
	int64_t pass1_us,
	int64_t absolute_us,
	int64_t pass2_us,
	int64_t post_us)
{
	const struct wb_arena_block *block;
	struct profile_tree walked;
	uint64_t used;
	uint64_t held;
	uint64_t stack;
	uint64_t weight;
	uint64_t height;
	int64_t began;
	size_t index;
	int whole;
	int floats;

	if (!layout_profile_on())
		return;
	began = profile_real();

	/* The arena's bytes (held: the blocks' sizes; used: what was taken from them). */
	used = 0;
	held = 0;
	for (block = tree->arena.head; block != NULL; block = block->next) {
		held += block->size;
		used += block->used;
	}

	/* The stack the layout used, before anything else uses more. */
	stack = profile_stack_used(&whole);

	/* The tree, and the parts of it that are independent. */
	memset(&walked, 0, sizeof(walked));
	weight = 0;
	height = 0;
	floats = 0;
	if (tree->root != NULL)
		weight = profile_walk(&walked, tree->root, 0, &height, &floats, walked.span);
	fprintf(stderr,
	    "layout-profile-build: serial=%llu build_us=%lld pass1_us=%lld absolute_us=%lld pass2_us=%lld post_us=%lld "
	    "boxes=%llu weight=%llu height=%llu floats=%llu arena_used=%llu arena_held=%llu "
	    "stack_boxes=%llu%s stack_layout=%llu%s stack_container_max=%llu depth_container_max=%llu flex=%llu grid=%llu "
	    "outer_flex_us=%lld outer_grid_us=%lld outer_work=%lld "
	    "item_count=%llu item_weight=",
	    (unsigned long long)tree->serial, (long long)build_us, (long long)pass1_us, (long long)absolute_us,
	    (long long)pass2_us, (long long)post_us, (unsigned long long)walked.boxes, (unsigned long long)weight,
	    (unsigned long long)height, (unsigned long long)walked.floats, (unsigned long long)used,
	    (unsigned long long)held, (unsigned long long)profile_build.stack_boxes, profile_build.stack_boxes_whole ? "+" : "",
	    (unsigned long long)stack, whole ? "+" : "",
	    (unsigned long long)profile_build.stack_max, (unsigned long long)profile_build.depth_max,
	    (unsigned long long)profile_build.flex, (unsigned long long)profile_build.grid,
	    (long long)profile_build.outer_us[LAYOUT_PROFILE_FLEX], (long long)profile_build.outer_us[LAYOUT_PROFILE_GRID],
	    (long long)profile_build.outer_work, (unsigned long long)profile_build.items.count);
	profile_write_buckets(profile_build.items.weight_bucket, PROFILE_WEIGHT_BUCKETS);
	fprintf(stderr, " item_height=");
	profile_write_buckets(profile_build.items.height_bucket, PROFILE_HEIGHT_BUCKETS);
	fprintf(stderr, " flow_parents=%llu flow_siblings=%llu flow_weight=%llu floatless_weight=%llu sibling_weight=",
	    (unsigned long long)walked.parents, (unsigned long long)walked.siblings,
	    (unsigned long long)walked.flow_weight, (unsigned long long)walked.floatless_weight);
	profile_write_buckets(walked.children.weight_bucket, PROFILE_WEIGHT_BUCKETS);
	fprintf(stderr, " sibling_height=");
	profile_write_buckets(walked.children.height_bucket, PROFILE_HEIGHT_BUCKETS);
	fprintf(stderr, " weight_span=");
	for (index = 0; index < PROFILE_MODEL; index++)
		fprintf(stderr, "%s%llu", index == 0 ? "" : ",", (unsigned long long)walked.span[index]);
	fprintf(stderr, " outer_span=");
	for (index = 0; index < PROFILE_VARIANTS; index++)
		fprintf(stderr, "%s%lld", index == 0 ? "" : ",", (long long)profile_build.outer_span[index]);
	fprintf(stderr, "\n");
	profile_write_construct(build_us);
	profile_overhead += profile_real() - began;
}

/* The names of the parts of the building of the boxes, in the order of enum layout_construct_part. */
static const char *const profile_construct_names[LAYOUT_CONSTRUCT_PARTS] = {
	"ahead", "kept", "commit", "miss", "reuse", "box", "text", "image", "pseudo", "fix"
};

/* Reads the clock for a part of the building of the boxes that starts now (0 when the profile is off). */
int64_t
layout_profile_construct_start(
	void)
{
	if (!layout_profile_on())
		return 0;
	return wb_os_monotonic_ns();
}

/* Adds the time since start to a part. */
void
layout_profile_construct_add(
	enum layout_construct_part part,
	int64_t start)
{
	if (!layout_profile_on())
		return;
	profile_construct.ns[part] += wb_os_monotonic_ns() - start;
	profile_construct.count[part]++;
}

/* Where the cascades of the build add their times. */
struct css_cascade_times *
layout_profile_cascade_times(
	void)
{
	if (!layout_profile_on())
		return NULL;
	return &profile_construct.cascade;
}

/* Notes the tree and the way the styles are given. */
void
layout_profile_construct_note(
	uint64_t tree,
	int mode)
{
	if (!layout_profile_on())
		return;
	profile_construct.tree = tree;
	profile_construct.mode = mode;
}

/* Writes the line of the parts of the building of the boxes (one line, key=value). */
static void
profile_write_construct(
	int64_t build_us)
{
	const struct css_cascade_times *times;
	size_t index;

	/* The tree's number, how the styles were given, the build's own time, and each part. */
	times = &profile_construct.cascade;
	fprintf(stderr, "layout-profile-construct: tree=%llu mode=%s build_us=%lld", (unsigned long long)profile_construct.tree,
	    profile_construct.mode == LAYOUT_AHEAD_PARALLEL ? "parallel" : profile_construct.mode == LAYOUT_AHEAD_SERIAL ? "serial" :
	    profile_construct.mode == LAYOUT_AHEAD_INLINE ? "inline" : "off",
	    (long long)build_us);
	for (index = 0; index < LAYOUT_CONSTRUCT_PARTS; index++)
		fprintf(stderr, " %s_ns=%lld %s_n=%llu", profile_construct_names[index], (long long)profile_construct.ns[index],
		    profile_construct_names[index], (unsigned long long)profile_construct.count[index]);

	/* The parts of the cascade the styles computed took, and what it looked at. */
	fprintf(stderr, " c_collect_ns=%llu c_candidates_ns=%llu c_inline_ns=%llu c_sort_ns=%llu c_custom_ns=%llu c_apply_ns=%llu "
	    "c_tail_ns=%llu c_cascades=%llu c_candidates=%llu c_matches=%llu\n",
	    (unsigned long long)times->collect_ns, (unsigned long long)times->candidates_ns, (unsigned long long)times->inline_ns,
	    (unsigned long long)times->sort_ns, (unsigned long long)times->custom_ns, (unsigned long long)times->apply_ns,
	    (unsigned long long)times->tail_ns, (unsigned long long)times->cascades, (unsigned long long)times->candidates,
	    (unsigned long long)times->matches);
}

/* Starts a container's record. */
struct layout_profile *
layout_profile_begin(
	const struct layout_tree *tree,
	const struct layout_box *box,
	enum layout_profile_kind kind)
{
	struct layout_profile *profile;
	const struct layout_box *up;
	volatile unsigned char marker;
	int64_t began;

	(void)tree;
	if (!layout_profile_on() || profile_nest >= PROFILE_NEST)
		return NULL;
	began = profile_real();
	profile = &profile_records[profile_nest];
	memset(profile, 0, sizeof(*profile));
	profile->kind = kind;
	profile->nest = profile_nest;
	profile_nest++;
	for (up = box->parent; up != NULL; up = up->parent)
		profile->box_depth++;
	if (profile_base != 0 && profile_base > (uintptr_t)&marker)
		profile->stack = profile_base - (uintptr_t)&marker;
	if (profile->stack > profile_build.stack_max)
		profile_build.stack_max = profile->stack;
	if (profile->box_depth > profile_build.depth_max)
		profile_build.depth_max = profile->box_depth;
	profile_overhead += profile_real() - began;
	profile->start = profile_real() - profile_overhead;
	return profile;
}

/* Counts an item of the container. */
void
layout_profile_item(
	struct layout_profile *profile,
	const struct layout_box *item)
{
	uint64_t weight;
	uint64_t height;
	int64_t began;

	if (profile == NULL)
		return;
	began = profile_real();
	profile_measure(item, &weight, &height);
	profile->items++;
	profile->weight_sum += weight;
	if (weight > profile->weight_max) {
		profile->weight_second = profile->weight_max;
		profile->weight_max = weight;
	} else if (weight > profile->weight_second) {
		profile->weight_second = weight;
	}
	if (height > profile->height_max)
		profile->height_max = height;
	profile_count(&profile_build.items, weight, height);
	profile_overhead += profile_real() - began;
}

/* Gives the shape of the container's lines or tracks. */
void
layout_profile_shape(
	struct layout_profile *profile,
	size_t first,
	size_t second)
{
	if (profile == NULL)
		return;
	profile->first = first;
	profile->second = second;
}

/* Reads the clock for a phase. */
int64_t
layout_profile_start(
	struct layout_profile *profile)
{
	if (profile == NULL)
		return 0;
	profile->in_task = 1;
	profile->task_nested = 0;
	memset(profile->task_saved, 0, sizeof(profile->task_saved));
	return profile_real() - profile_overhead;
}

/* Gives the record of the container whose layout is under way (NULL when there is none or the profile is off). */
struct layout_profile *
layout_profile_current(
	void)
{
	if (profile_nest == 0 || !layout_profile_on())
		return NULL;
	return &profile_records[profile_nest - 1];
}

/* Adds the time since start to a phase. */
void
layout_profile_add(
	struct layout_profile *profile,
	enum layout_profile_phase phase,
	int64_t start)
{
	int64_t work;
	int64_t span;
	int variant;

	if (profile == NULL)
		return;
	work = profile_real() - profile_overhead - start;
	profile->phase[phase] += work;
	profile->phase_own[phase] += work - profile->task_nested;
	profile->in_task = 0;

	/* The sizing of the tracks stays on one thread; what is inside it is the container's own. */
	if (phase == LAYOUT_PROFILE_COLUMNS || phase == LAYOUT_PROFILE_ROWS) {
		for (variant = 0; variant < PROFILE_VARIANTS; variant++)
			profile->serial_saved[variant] += profile->task_saved[variant];
		return;
	}

	/* An item's task: its span is the time left of it when the containers inside it use the lanes. */
	profile->task_work[phase] += work;
	for (variant = 0; variant < PROFILE_VARIANTS; variant++) {
		span = work - profile->task_saved[variant];
		if (span < 0)
			span = 0;
		profile->span_sum[phase][variant] += span;
		if (span > profile->span_max[phase][variant])
			profile->span_max[phase][variant] = span;
	}
}

/* Ends a container's record. */
void
layout_profile_end(
	struct layout_profile *profile,
	int error)
{
	const enum wb_stat *stats;
	struct layout_profile *parent;
	int64_t began;
	int64_t total;
	int64_t span;
	int64_t own;
	size_t index;
	int variant;

	if (profile == NULL)
		return;
	began = profile_real();
	total = began - profile_overhead - profile->start;
	profile_nest--;

	/* What the container's items on several lanes would save is the enclosing container's (in the task it is in), or the sum is the outer total. */
	parent = profile->nest > 0 ? &profile_records[profile->nest - 1] : NULL;
	for (variant = 0; error == 0 && variant < PROFILE_VARIANTS; variant++) {
		span = profile_span(profile, total, variant);
		if (parent == NULL)
			profile_build.outer_span[variant] += span;
		else if (parent->in_task)
			parent->task_saved[variant] += total - span;
		else
			parent->serial_saved[variant] += total - span;
	}
	if (parent != NULL && parent->in_task)
		parent->task_nested += total;
	else if (parent != NULL)
		parent->serial_nested += total;
	own = total - profile->serial_nested;
	for (index = 0; index < LAYOUT_PROFILE_PHASES; index++)
		own -= profile->phase[index];
	if (parent == NULL && error == 0)
		profile_build.outer_work += total;
	if (profile->kind == LAYOUT_PROFILE_FLEX)
		profile_build.flex++;
	else
		profile_build.grid++;

	/* A container that no other encloses adds to the process's counters. */
	if (profile->nest == 0 && error == 0) {
		profile_build.outer_us[profile->kind] += total;
		if (profile->kind == LAYOUT_PROFILE_FLEX) {
			wb_stats_add(WB_STAT_LAYOUT_FLEX_COUNT, 1);
			wb_stats_add(WB_STAT_LAYOUT_FLEX_US, total);
			stats = profile_flex_stats;
			for (index = 0; index < 4; index++)
				wb_stats_add(stats[index], profile->phase[index]);
		} else {
			wb_stats_add(WB_STAT_LAYOUT_GRID_COUNT, 1);
			wb_stats_add(WB_STAT_LAYOUT_GRID_US, total);
			stats = profile_grid_stats;
			wb_stats_add(stats[0], profile->phase[LAYOUT_PROFILE_COLUMNS]);
			wb_stats_add(stats[1], profile->phase[LAYOUT_PROFILE_L]);
			wb_stats_add(stats[2], profile->phase[LAYOUT_PROFILE_ROWS]);
			wb_stats_add(stats[3], profile->phase[LAYOUT_PROFILE_S]);
		}
	}
	if (profile->kind == LAYOUT_PROFILE_FLEX) {
		fprintf(stderr,
		    "layout-profile: flex nest=%zu depth=%zu stack=%llu items=%zu lines=%zu weight=%llu max=%llu second=%llu height=%llu "
		    "us=%lld m1=%lld m2=%lld l=%lld s=%lld own_m1=%lld own_m2=%lld own_l=%lld own_s=%lld own_rest=%lld error=%d\n",
		    profile->nest, profile->box_depth, (unsigned long long)profile->stack, profile->items, profile->first,
		    (unsigned long long)profile->weight_sum, (unsigned long long)profile->weight_max,
		    (unsigned long long)profile->weight_second, (unsigned long long)profile->height_max, (long long)total,
		    (long long)profile->phase[LAYOUT_PROFILE_M1], (long long)profile->phase[LAYOUT_PROFILE_M2],
		    (long long)profile->phase[LAYOUT_PROFILE_L], (long long)profile->phase[LAYOUT_PROFILE_S],
		    (long long)profile->phase_own[LAYOUT_PROFILE_M1], (long long)profile->phase_own[LAYOUT_PROFILE_M2],
		    (long long)profile->phase_own[LAYOUT_PROFILE_L], (long long)profile->phase_own[LAYOUT_PROFILE_S], (long long)own, error);
	} else {
		fprintf(stderr,
		    "layout-profile: grid nest=%zu depth=%zu stack=%llu items=%zu columns=%zu rows=%zu weight=%llu max=%llu second=%llu height=%llu "
		    "us=%lld columns_us=%lld l=%lld rows_us=%lld s=%lld own_columns=%lld own_l=%lld own_rows=%lld own_s=%lld own_rest=%lld error=%d\n",
		    profile->nest, profile->box_depth, (unsigned long long)profile->stack, profile->items, profile->first,
		    profile->second, (unsigned long long)profile->weight_sum, (unsigned long long)profile->weight_max,
		    (unsigned long long)profile->weight_second, (unsigned long long)profile->height_max, (long long)total,
		    (long long)profile->phase[LAYOUT_PROFILE_COLUMNS], (long long)profile->phase[LAYOUT_PROFILE_L],
		    (long long)profile->phase[LAYOUT_PROFILE_ROWS], (long long)profile->phase[LAYOUT_PROFILE_S],
		    (long long)profile->phase_own[LAYOUT_PROFILE_COLUMNS], (long long)profile->phase_own[LAYOUT_PROFILE_L],
		    (long long)profile->phase_own[LAYOUT_PROFILE_ROWS], (long long)profile->phase_own[LAYOUT_PROFILE_S], (long long)own, error);
	}
	profile_overhead += profile_real() - began;
}

/* The threshold of the work a phase needs to be forked, in microseconds: none, or BROWSER_LAYOUT_PAR_PROFILE_MIN_US (100 by default). */
static int64_t
profile_threshold(
	int index)
{
	const char *value;
	long micro;

	if (index == 0)
		return 0;
	micro = PROFILE_MIN_US;
	value = getenv("BROWSER_LAYOUT_PAR_PROFILE_MIN_US");
	if (value != NULL) {
		micro = strtol(value, NULL, 10);
		if (micro < 0 || micro > 1000000)
			micro = PROFILE_MIN_US;
	}
	return micro;
}

/*
 * Works out the span of a container in a case: its own time, less what its tasks take, plus the longest of the
 * tasks of each phase (their sum for a phase that is not forked), less what the containers outside its tasks
 * would save.
 */
static int64_t
profile_span(
	const struct layout_profile *profile,
	int64_t total,
	int variant)
{
	int64_t span;
	int phase;
	int mode;
	int threshold;

	mode = variant / PROFILE_THRESHOLDS;
	threshold = variant % PROFILE_THRESHOLDS;
	span = total;
	for (phase = LAYOUT_PROFILE_M1; phase <= LAYOUT_PROFILE_S; phase++) {
		if (profile->task_work[phase] == 0)
			continue;
		span -= profile->task_work[phase];

		/* A phase that is not forked has its items one after another, each as short as the containers inside it make it. */
		if ((phase == LAYOUT_PROFILE_M2 && mode == 1) || profile->task_work[phase] < profile_threshold(threshold)) {
			span += profile->span_sum[phase][variant];
			continue;
		}
		span += profile->span_max[phase][variant];
	}
	span -= profile->serial_saved[variant];
	if (span < 0)
		span = 0;
	return span;
}

/* The engine's clock. */
static int64_t
profile_real(
	void)
{
	return wb_stats_now_us();
}

/* The index of the highest bit of a number, or 0 for zero. */
static unsigned
profile_log2(
	uint64_t value)
{
	unsigned bit;

	bit = 0;
	while (value > 1) {
		value >>= 1;
		bit++;
	}
	return bit;
}

/* Puts a subtree's weight and height into a histogram. */
static void
profile_count(
	struct profile_sizes *sizes,
	uint64_t weight,
	uint64_t height)
{
	unsigned bucket;

	sizes->count++;
	bucket = profile_log2(weight);
	if (bucket >= PROFILE_WEIGHT_BUCKETS)
		bucket = PROFILE_WEIGHT_BUCKETS - 1;
	sizes->weight_bucket[bucket]++;
	bucket = profile_log2(height);
	if (bucket >= PROFILE_HEIGHT_BUCKETS)
		bucket = PROFILE_HEIGHT_BUCKETS - 1;
	sizes->height_bucket[bucket]++;
}

/* Writes a histogram's buckets, comma separated, on a line. */
static void
profile_write_buckets(
	const uint64_t *bucket,
	size_t count)
{
	size_t index;

	for (index = 0; index < count; index++)
		fprintf(stderr, "%s%llu", index == 0 ? "" : ",", (unsigned long long)bucket[index]);
}

/* The weight of a box on its own: one, and its text's length in the units of a text. */
static uint64_t
profile_own_weight(
	const struct layout_box *box)
{
	return 1U + (uint64_t)box->text_length / PROFILE_TEXT_UNIT;
}

/*
 * Measures the subtree of a box without recursing (the measuring must not
 * add to the stack it watches): the weight (the boxes in it and their text)
 * and the height (1 for a box without children).
 */
static void
profile_measure(
	const struct layout_box *root,
	uint64_t *weight,
	uint64_t *height)
{
	const struct layout_box *node;
	uint64_t level;
	uint64_t total;
	uint64_t tallest;

	total = profile_own_weight(root);
	tallest = 1;
	level = 1;
	node = root->first_child;
	if (node != NULL)
		level = 2;
	while (node != NULL) {
		total += profile_own_weight(node);
		if (level > tallest)
			tallest = level;
		if (node->first_child != NULL) {
			node = node->first_child;
			level++;
			continue;
		}
		while (node != root && node->next == NULL) {
			node = node->parent;
			level--;
		}
		if (node == root)
			break;
		node = node->next;
	}
	*weight = total;
	*height = tallest;
}

/* The bytes of stack the pattern covers (BROWSER_LAYOUT_PAR_PROFILE_STACK_KIB, in KiB). */
static size_t
profile_window(
	void)
{
	const char *value;
	long kib;

	kib = (long)PROFILE_WINDOW_KIB;
	value = getenv("BROWSER_LAYOUT_PAR_PROFILE_STACK_KIB");
	if (value != NULL) {
		kib = strtol(value, NULL, 10);
		if (kib < 8 || kib > 4096)
			kib = (long)PROFILE_WINDOW_KIB;
	}
	return (size_t)kib * 1024U;
}

/* One level of the walk down the stack that touches its pages: the lowest block of the pattern is where the last level stands. */
static void
profile_fill(
	unsigned levels)
{
	volatile unsigned char block[PROFILE_FILL_BLOCK];

	block[0] = 0;
	if (levels > 1) {
		profile_fill_function(levels - 1);
		profile_sink = block[0];
	} else {
		profile_floor = (uintptr_t)block;
	}
}

/* Fills the stack below the build's frame with a pattern; what is used of it shows afterwards. */
static void
profile_stack_clear(
	uintptr_t base)
{
	size_t window;

	profile_base = base;
	window = profile_window();
	profile_fill_function = profile_fill;
	profile_floor = 0;
	profile_fill_function((unsigned)(window / PROFILE_FILL_BLOCK));
	profile_floor = (profile_floor + 15U) & ~(uintptr_t)15U;
	profile_top = (profile_base - PROFILE_MARGIN) & ~(uintptr_t)15U;
	if (profile_floor < profile_top)
		memset((void *)profile_floor, (int)PROFILE_PATTERN, profile_top - profile_floor);
	else
		profile_floor = profile_top = 0;
}

/* How many bytes of the stack below the build's frame the layout used (the window's size when it used all of it). */
static uint64_t
profile_stack_used(
	int *whole)
{
	const unsigned char *at;
	const unsigned char *end;

	*whole = 0;
	if (profile_floor == 0 || profile_top <= profile_floor)
		return 0;
	at = (const unsigned char *)profile_floor;
	end = (const unsigned char *)profile_top;
	while (at < end && *at == PROFILE_PATTERN)
		at++;
	if (at == (const unsigned char *)profile_floor)
		*whole = 1;
	return profile_base - (uintptr_t)at;
}

/* Tells whether a box is a block that stacks block-level children in the normal flow. */
static int
profile_block_parent(
	const struct layout_box *box)
{
	int display;

	if (box->kind != LAYOUT_BLOCK && box->kind != LAYOUT_ANONYMOUS_BLOCK)
		return 0;
	if (box->children_inline || box->first_child == NULL)
		return 0;
	display = box->style->display;
	return display == CSS_DISPLAY_BLOCK || display == CSS_DISPLAY_LIST_ITEM || display == CSS_DISPLAY_INLINE_BLOCK;
}

/* Tells whether a box lays its children out independently of one another when no float is in the way: a flex or grid container, a table row. */
static int
profile_model_parent(
	const struct layout_box *box)
{
	int display;

	display = box->style->display;
	return display == CSS_DISPLAY_FLEX || display == CSS_DISPLAY_INLINE_FLEX || display == CSS_DISPLAY_GRID ||
	    display == CSS_DISPLAY_INLINE_GRID || display == CSS_DISPLAY_TABLE_ROW;
}

/*
 * Walks the subtree of a box, counting the siblings of the plain block
 * parents: the weight and the height of every child of a block that has two
 * or more children in the normal flow, and, of the outermost such blocks, the
 * weight of the subtree (all, and the part whose subtree has no float).
 * Returns the subtree's weight; sets its height, whether a float is in it,
 * and the weight the subtree would be as the time of it when the children of
 * the flex and grid containers, the table rows, and the blocks with two or
 * more children in the flow and no float below (the parents) were laid out
 * on several lanes (span).
 */
static uint64_t
profile_walk(
	struct profile_tree *tree,
	const struct layout_box *box,
	int inside,
	uint64_t *height,
	int *floats,
	uint64_t *span)
{
	const struct layout_box *child;
	uint64_t weight;
	uint64_t tallest;
	uint64_t child_weight;
	uint64_t child_height;
	uint64_t child_span[PROFILE_MODEL];
	uint64_t serial[PROFILE_MODEL];
	uint64_t group[PROFILE_MODEL];
	uint64_t longest[PROFILE_MODEL];
	uint64_t group_weight;
	uint64_t own;
	int child_floats;
	size_t flow;
	int parent;
	int model;
	int found;
	int index;

	tree->boxes++;
	own = profile_own_weight(box);
	weight = own;
	tallest = 0;
	found = box->floating != 0;
	if (found)
		tree->floats++;

	/* A block with two or more children in the flow. */
	flow = 0;
	parent = 0;
	if (profile_block_parent(box)) {
		for (child = box->first_child; child != NULL; child = child->next) {
			if (!child->out_of_flow && !child->floating)
				flow++;
		}
		parent = flow >= 2;
	}
	if (parent)
		tree->parents++;
	model = profile_model_parent(box);
	memset(serial, 0, sizeof(serial));
	memset(group, 0, sizeof(group));
	memset(longest, 0, sizeof(longest));
	group_weight = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		child_weight = profile_walk(tree, child, inside || parent, &child_height, &child_floats, child_span);
		weight += child_weight;
		if (child_height > tallest)
			tallest = child_height;
		if (child_floats)
			found = 1;
		if (parent && !child->out_of_flow && !child->floating) {
			profile_count(&tree->children, child_weight, child_height);
			tree->siblings++;
		}

		/* The children laid out independently, and the others one after the other. */
		for (index = 0; index < PROFILE_MODEL; index++) {
			serial[index] += child_span[index];
			if (child->out_of_flow || child->floating || (!parent && !model))
				continue;
			group[index] += child_span[index];
			if (child_span[index] > longest[index])
				longest[index] = child_span[index];
		}
		if (!child->out_of_flow && !child->floating && (parent || model))
			group_weight += child_weight;
	}
	if (parent && !inside) {
		tree->flow_weight += weight;
		if (!found)
			tree->floatless_weight += weight;
	}

	/* The time of the subtree: its own weight, and its children's as they would be laid out. */
	for (index = 0; index < PROFILE_MODEL; index++) {
		span[index] = own + serial[index];
		if (!(model || (parent && !found)) || group_weight == 0)
			continue;
		if (index != 0 && group_weight < PROFILE_MIN_WEIGHT)
			continue;
		span[index] = own + (serial[index] - group[index]) + longest[index];
	}
	*height = tallest + 1;
	*floats = found;
	return weight;
}
