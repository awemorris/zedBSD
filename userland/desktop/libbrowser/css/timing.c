/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Timing functions (the easing of a transition or an animation).
 *
 * The style keeps a timing function as its computed text: a keyword,
 * steps(), cubic-bezier() or linear() with every point's position written.
 * A text is read once into a form that gives values quickly, and kept in a
 * table that every engine and style thread of the program shares; a form is
 * never changed or freed once made, so its pointer can be held.
 */

#include "css/css.h"
#include "base/thread.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The table's buckets, and the most it keeps: a page that makes a new easing every time must not grow it for ever. */
#define TIMING_BUCKETS		256U
#define TIMING_MOST		4096U
#define TIMING_MOST_TEXT	(4U * 1024U * 1024U)

/* The longest item of a list read without an allocation. */
#define TIMING_SHORT		128U

/* What a timing function is. */
enum timing_kind {
	TIMING_LINEAR,
	TIMING_BEZIER,
	TIMING_STEPS,
	TIMING_STEP_START,
	TIMING_STEP_END,
	TIMING_POINTS
};

/* Where steps() jumps. */
enum timing_jump {
	TIMING_JUMP_END,
	TIMING_JUMP_START,
	TIMING_JUMP_BOTH,
	TIMING_JUMP_NONE
};

/* A point of linear(): the input (a part of the whole, 1 being 100%) and the output there. */
struct timing_point {
	float input;
	float output;
};

/* A timing function read from its computed text, in a chain of its table's bucket. */
struct css_timing {
	struct css_timing *next;
	const char *text;
	size_t length;
	enum timing_kind kind;
	float bezier[4];
	int steps;
	enum timing_jump jump;
	const struct timing_point *points;
	size_t count;
};

/* The keywords, which need no table. */
static const struct css_timing timing_keywords[] = {
	{ NULL, "linear", 6, TIMING_LINEAR, { 0.0f, 0.0f, 0.0f, 0.0f }, 0, TIMING_JUMP_END, NULL, 0 },
	{ NULL, "ease", 4, TIMING_BEZIER, { 0.25f, 0.1f, 0.25f, 1.0f }, 0, TIMING_JUMP_END, NULL, 0 },
	{ NULL, "ease-in", 7, TIMING_BEZIER, { 0.42f, 0.0f, 1.0f, 1.0f }, 0, TIMING_JUMP_END, NULL, 0 },
	{ NULL, "ease-out", 8, TIMING_BEZIER, { 0.0f, 0.0f, 0.58f, 1.0f }, 0, TIMING_JUMP_END, NULL, 0 },
	{ NULL, "ease-in-out", 11, TIMING_BEZIER, { 0.42f, 0.0f, 0.58f, 1.0f }, 0, TIMING_JUMP_END, NULL, 0 }
};

/* The table, its counts, and the lock of all three. */
static struct css_timing *timing_table[TIMING_BUCKETS];
static size_t timing_entries;
static size_t timing_text_total;
static struct wb_static_mutex timing_mutex = WB_STATIC_MUTEX_INIT;

static float timing_bezier(float progress, float x1, float y1, float x2, float y2);
static struct css_timing *timing_make(const char *text, size_t length);
static int timing_read(struct css_timing *timing, const char *text, struct timing_point *points);
static int timing_read_points(struct css_timing *timing, const char *text, struct timing_point *points);
static float timing_step(const struct css_timing *timing, float progress);
static float timing_between(const struct css_timing *timing, float progress);
static size_t timing_list_item(const struct vm_string *string, size_t wanted, size_t *start, size_t *end);

/* Finds the timing function of a computed text (one item), reading it the first time; NULL when there is none. */
const struct css_timing *
css_timing_of(
	const char *text,
	size_t length)
{
	struct css_timing *entry;
	uint32_t hash;
	size_t bucket;
	size_t index;

	/* The keywords are always there. */
	for (index = 0; index < sizeof(timing_keywords) / sizeof(timing_keywords[0]); index++) {
		if (timing_keywords[index].length == length && memcmp(timing_keywords[index].text, text, length) == 0)
			return &timing_keywords[index];
	}

	/* The text's bucket (FNV-1a). */
	hash = 2166136261U;
	for (index = 0; index < length; index++)
		hash = (hash ^ (unsigned char)text[index]) * 16777619U;
	bucket = hash % TIMING_BUCKETS;

	/* The one already read, or a new one while the table has room. */
	if (wb_static_mutex_lock(&timing_mutex) != 0)
		return NULL;
	for (entry = timing_table[bucket]; entry != NULL; entry = entry->next) {
		if (entry->length == length && memcmp(entry->text, text, length) == 0)
			break;
	}
	if (entry == NULL && timing_entries < TIMING_MOST && length <= TIMING_MOST_TEXT - timing_text_total) {
		entry = timing_make(text, length);
		if (entry != NULL) {
			entry->next = timing_table[bucket];
			timing_table[bucket] = entry;
			timing_entries++;
			timing_text_total += length;
		}
	}
	wb_static_mutex_unlock(&timing_mutex);
	return entry;
}

/* Finds the timing function of an item of a list a style keeps (NULL: ease); the index repeats past the list's end. */
const struct css_timing *
css_timing_item(
	const struct vm_string *string,
	size_t index)
{
	const struct css_timing *timing;
	char local[TIMING_SHORT];
	char *text;
	size_t items;
	size_t start;
	size_t end;
	size_t at;
	uint16_t unit;

	if (string == NULL)
		return css_timing_of("ease", 4);

	/* How many items the list has, then the bounds of the one wanted. */
	items = timing_list_item(string, SIZE_MAX, &start, &end);
	(void)timing_list_item(string, index % items, &start, &end);
	while (start < end && vm_string_at(string, start) == ' ')
		start++;
	while (end > start && vm_string_at(string, end - 1U) == ' ')
		end--;

	/* Its text, copied before anything can move the string (only malloc is used until then). */
	text = local;
	if (end - start > sizeof(local)) {
		text = malloc(end - start);
		if (text == NULL)
			return NULL;
	}
	for (at = start; at < end; at++) {
		unit = vm_string_at(string, at);
		text[at - start] = unit < 128U ? (char)unit : '?';
	}
	timing = css_timing_of(text, end - start);
	if (text != local)
		free(text);
	return timing;
}

/* Reports the computed text of a timing function. */
const char *
css_timing_text(
	const struct css_timing *timing)
{
	if (timing == NULL)
		return "linear";
	return timing->text;
}

/* Gives a timing function's value at a progress (none: the progress itself). */
float
css_timing_apply(
	const struct css_timing *timing,
	float progress)
{
	if (timing == NULL)
		return progress;
	switch (timing->kind) {
	case TIMING_BEZIER:
		return timing_bezier(progress, timing->bezier[0], timing->bezier[1], timing->bezier[2], timing->bezier[3]);
	case TIMING_STEPS:
		return timing_step(timing, progress);
	case TIMING_STEP_START:
		return 1.0f;
	case TIMING_STEP_END:
		return progress >= 1.0f ? 1.0f : 0.0f;
	case TIMING_POINTS:
		return timing_between(timing, progress);
	case TIMING_LINEAR:
		break;
	}
	return progress;
}

/* Applies a timing function (the text of one transition-timing-function item; NULL is ease) to a progress from 0 to 1. */
float
css_timing_ease(
	float progress,
	const char *text)
{
	if (text == NULL)
		text = "ease";
	return css_timing_apply(css_timing_of(text, strlen(text)), progress);
}

/* Solves a cubic bezier easing (control points x1 y1 x2 y2) at a progress. */
static float
timing_bezier(
	float progress,
	float x1,
	float y1,
	float x2,
	float y2)
{
	float low;
	float high;
	float mid;
	float x;
	int step;

	/* A curve's ends are its end points exactly, which the bisection only comes near. */
	if (progress == 0.0f)
		return 0.0f;
	if (progress == 1.0f)
		return 1.0f;

	/* Solves x(t) = progress by bisection; then y(t). */
	low = 0.0f;
	high = 1.0f;
	mid = progress;
	for (step = 0; step < 40; step++) {
		mid = (low + high) / 2.0f;
		x = 3.0f * (1.0f - mid) * (1.0f - mid) * mid * x1 + 3.0f * (1.0f - mid) * mid * mid * x2 + mid * mid * mid;
		if (x < progress)
			low = mid;
		else
			high = mid;
	}
	return 3.0f * (1.0f - mid) * (1.0f - mid) * mid * y1 + 3.0f * (1.0f - mid) * mid * mid * y2 + mid * mid * mid;
}

/* Makes the form of a text in one allocation (the form, its points and its text); NULL when it is none or without memory. */
static struct css_timing *
timing_make(
	const char *text,
	size_t length)
{
	struct css_timing *timing;
	struct timing_point *points;
	char *kept;
	size_t room;
	size_t index;

	/* linear() has at most one point more than it has commas. */
	room = 1;
	for (index = 0; index < length; index++) {
		if (text[index] == ',')
			room++;
	}
	timing = calloc(1, sizeof(*timing) + room * sizeof(*points) + length + 1U);
	if (timing == NULL)
		return NULL;
	points = (struct timing_point *)(timing + 1);
	kept = (char *)(points + room);
	memcpy(kept, text, length);
	timing->text = kept;
	timing->length = length;

	/* A text that is no timing function is not kept. */
	if (timing_read(timing, kept, points) != 0) {
		free(timing);
		return NULL;
	}
	return timing;
}

/* Reads a computed text that is not a keyword into a form; -1 when it is none. */
static int
timing_read(
	struct css_timing *timing,
	const char *text,
	struct timing_point *points)
{
	char *end;
	int part;

	if (strcmp(text, "step-start") == 0) {
		timing->kind = TIMING_STEP_START;
		return 0;
	}
	if (strcmp(text, "step-end") == 0) {
		timing->kind = TIMING_STEP_END;
		return 0;
	}
	if (strncmp(text, "cubic-bezier(", 13) == 0) {
		timing->kind = TIMING_BEZIER;
		timing->bezier[0] = strtof(text + 13, &end);
		for (part = 1; part < 4; part++)
			timing->bezier[part] = strtof(end + (*end == ',' ? 1 : 0), &end);
		return 0;
	}
	if (strncmp(text, "steps(", 6) == 0) {
		timing->kind = TIMING_STEPS;
		timing->steps = (int)strtol(text + 6, &end, 10);
		while (*end == ',' || *end == ' ')
			end++;
		if (timing->steps < 1)
			return -1;
		if (strncmp(end, "start", 5) == 0 || strncmp(end, "jump-start", 10) == 0)
			timing->jump = TIMING_JUMP_START;
		else if (strncmp(end, "jump-both", 9) == 0)
			timing->jump = TIMING_JUMP_BOTH;
		else if (strncmp(end, "jump-none", 9) == 0)
			timing->jump = TIMING_JUMP_NONE;
		return 0;
	}
	if (strncmp(text, "linear(", 7) == 0)
		return timing_read_points(timing, text, points);
	return -1;
}

/* Reads the points of a computed linear(), each an output and its position in percent; -1 when the text is not so. */
static int
timing_read_points(
	struct css_timing *timing,
	const char *text,
	struct timing_point *points)
{
	const char *next;
	char *end;
	size_t count;

	next = text + 7;
	count = 0;
	for (;;) {
		points[count].output = strtof(next, &end);
		if (end == next)
			return -1;
		next = end;
		points[count].input = strtof(next, &end) / 100.0f;
		if (end == next || *end != '%')
			return -1;
		end++;
		count++;
		if (*end != ',')
			break;
		next = end + 1;
	}
	if (*end != ')' || count < 2)
		return -1;
	timing->kind = TIMING_POINTS;
	timing->points = points;
	timing->count = count;
	return 0;
}

/* The value of steps() at a progress. */
static float
timing_step(
	const struct css_timing *timing,
	float progress)
{
	int steps;
	float step;

	/* An end's output is 1 whatever the jump (jump-both and jump-none have another count of them than of steps). */
	steps = timing->steps;
	step = (float)(int)(progress * (float)steps);
	if (progress >= 1.0f && (timing->jump == TIMING_JUMP_BOTH || timing->jump == TIMING_JUMP_NONE))
		return 1.0f;
	if (progress >= 1.0f)
		step = (float)steps;
	if (timing->jump == TIMING_JUMP_START) {
		step = progress >= 1.0f ? (float)steps : step + 1.0f;
		return step / (float)steps;
	}
	if (timing->jump == TIMING_JUMP_BOTH)
		return (step + (progress >= 1.0f ? 0.0f : 1.0f)) / (float)(steps + 1);
	if (timing->jump == TIMING_JUMP_NONE)
		return steps > 1 ? step / (float)(steps - 1) : progress;
	return step / (float)steps;
}

/*
 * The value of linear() at a progress: on the line from the last point at or
 * before it to the next.  Before the first point and after the last the
 * nearest line goes on; two points at one position give the later's output.
 */
static float
timing_between(
	const struct css_timing *timing,
	float progress)
{
	const struct timing_point *from;
	const struct timing_point *to;
	size_t low;
	size_t high;
	size_t middle;

	/* How many points are at or before the progress. */
	low = 0;
	high = timing->count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (timing->points[middle].input <= progress)
			low = middle + 1U;
		else
			high = middle;
	}

	/* The line that starts at the last of them. */
	if (low > 0)
		low--;
	if (low > timing->count - 2U)
		low = timing->count - 2U;
	from = &timing->points[low];
	to = &timing->points[low + 1U];
	if (from->input == to->input)
		return to->output;
	return from->output + (progress - from->input) / (to->input - from->input) * (to->output - from->output);
}

/* Reports how many items a comma list has (commas outside parentheses), and the bounds of the one wanted. */
static size_t
timing_list_item(
	const struct vm_string *string,
	size_t wanted,
	size_t *start,
	size_t *end)
{
	size_t index;
	size_t items;
	size_t from;
	int depth;
	uint16_t unit;

	items = 0;
	from = 0;
	depth = 0;
	for (index = 0; index <= string->length; index++) {
		unit = index < string->length ? vm_string_at(string, index) : ',';
		if (unit == '(')
			depth++;
		else if (unit == ')' && depth > 0)
			depth--;
		if (index < string->length && (unit != ',' || depth != 0))
			continue;
		if (items == wanted) {
			*start = from;
			*end = index;
		}
		items++;
		from = index + 1U;
	}
	return items;
}
