/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table of the shared values of a style engine's computed styles (see
 * css/intern.h): a hash table of the values, found by their kind and the bytes
 * of their items (grid tracks, filter functions or box shadows), with a
 * mark-and-sweep that frees the values no style holds.
 */

#include "css/intern.h"
#include "base/stats.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* How many slots a table has when it is made (a power of two). */
#define INTERN_FIRST_CAPACITY	64U

/* The fewest values added since a sweep that makes the next one due. */
#define INTERN_SWEEP_MINIMUM	1024U

/* The basis and the prime of the 64-bit FNV-1a hash of a value's bytes. */
#define INTERN_HASH_BASIS	0xcbf29ce484222325ULL
#define INTERN_HASH_PRIME	0x100000001b3ULL

/* What a value is a run of: the kind is part of what makes two values the same. */
enum intern_kind {
	INTERN_TRACKS,
	INTERN_FILTERS,
	INTERN_SHADOWS,
	INTERN_TRANSFORMS,
	INTERN_BACKGROUNDS,
	INTERN_OFFSET_PATH,
	INTERN_OFFSET_DATA,
	INTERN_SHAPE,
	INTERN_SHAPE_POINTS,
	INTERN_SHAPE_COMMANDS,
	INTERN_BORDER_IMAGE,
	INTERN_NAME_LINES,
	INTERN_MASK_LAYERS
};

/* Only aligns the items: a value's items are count items of its kind, one after another, from the start of items. */
union intern_item {
	struct css_track track;
	struct css_filter filter;
	struct css_shadow shadow;
	struct css_transform_op transform;
	struct css_background_more background;
	struct css_offset_path offset_path;
	char offset_data;
	struct css_shape shape;
	struct css_length point[2];
	struct css_shape_command command;
	struct css_border_image border_image;
	struct css_mask_more mask_layers;
};

/*
 * One shared run of items: what a style's pointer points into.
 *
 * It is found by the hash, the kind and the bytes of its items, kept until a
 * sweep finds that no style marked it, and freed as one allocation.  The mark
 * is only set between css_intern_mark_begin and css_intern_sweep.
 */
struct intern_value {
	uint64_t hash;
	int count;
	unsigned char kind;
	unsigned char marked;
	union intern_item items[];
};

/*
 * The values of one engine.
 *
 * The slots are an open-addressing hash table whose capacity is a power of
 * two and which is never more than half used, so a probe always ends at an
 * empty slot.  A removal happens only in a sweep, which builds the slots
 * again, so no slot is ever a tombstone.
 */
struct css_intern {
	struct intern_value **slots;
	size_t capacity;
	size_t used;
	size_t added_since_sweep;
	size_t live_after_sweep;
};

/*
 * The initial value of grid-auto-columns and grid-auto-rows: one auto track.
 * It is constant, lives for the whole process, and is in no table, so no sweep
 * frees it and no style needs to mark it.
 */
const struct css_track css_intern_auto_track = { CSS_TRACK_AUTO, { 0.0f, 0, 0.0f }, 0.0f, { 0.0f, 0, 0.0f }, 0, 0, { 0.0f, 0, 0.0f } };

static size_t intern_item_bytes(int kind);
static uint64_t intern_hash(int kind, const void *items, int count);
static size_t intern_value_bytes(int kind, int count);
static void intern_insert(struct css_intern *table, struct intern_value *value);
static int intern_grow(struct css_intern *table);
static struct intern_value *intern_find(const struct css_intern *table, uint64_t hash, int kind, const void *items, int count);
static int intern_add(struct css_intern *table, int kind, const void *items, int count, const void **found);
static void intern_mark(struct css_intern *table, int kind, const void *items, int count);
static void intern_release_value(struct intern_value *value);
static void intern_mark_shape(struct css_intern *table, const struct css_shape *shape);

/*
 * Makes an empty table.
 */
int
css_intern_create(
	struct css_intern **table)
{
	struct css_intern *created;

	/* Allocates the table and its first slots. */
	created = calloc(1, sizeof(*created));
	if (created == NULL)
		return ENOMEM;
	created->slots = calloc(INTERN_FIRST_CAPACITY, sizeof(*created->slots));
	if (created->slots == NULL) {
		free(created);
		return ENOMEM;
	}
	created->capacity = INTERN_FIRST_CAPACITY;

	/* Succeeded: the table is empty. */
	*table = created;
	return 0;
}

/*
 * Frees a table and every value in it.
 */
void
css_intern_destroy(
	struct css_intern *table)
{
	size_t index;

	/* A NULL table is nothing to free. */
	if (table == NULL)
		return;

	/* Frees each value, taking its bytes and its count out of the counters. */
	for (index = 0; index < table->capacity; index++) {
		if (table->slots[index] != NULL)
			intern_release_value(table->slots[index]);
	}

	/* Frees the slots and the table. */
	free(table->slots);
	free(table);
}

/*
 * Finds or adds the value of count tracks and gives its first track.
 */
int
css_intern_tracks(
	struct css_intern *table,
	const struct css_track *tracks,
	int count,
	const struct css_track **items)
{
	const void *found;
	int error;

	/* No track is the empty value. */
	*items = NULL;
	if (count <= 0)
		return 0;

	/* The one auto track is the static initial value, which no table holds. */
	if (count == 1 && memcmp(tracks, &css_intern_auto_track, sizeof(*tracks)) == 0) {
		*items = &css_intern_auto_track;
		return 0;
	}

	/* Any other run is a value of the table. */
	error = intern_add(table, INTERN_TRACKS, tracks, count, &found);
	if (error != 0)
		return error;

	/* Succeeded: the value is in the table. */
	*items = found;
	return 0;
}

/*
 * Finds or adds the value of count filter functions and gives the first of them.
 */
int
css_intern_filters(
	struct css_intern *table,
	const struct css_filter *filters,
	int count,
	const struct css_filter **items)
{
	const void *found;
	int error;

	/* No function is the empty value. */
	*items = NULL;
	if (count <= 0)
		return 0;

	/* Any other run is a value of the table. */
	error = intern_add(table, INTERN_FILTERS, filters, count, &found);
	if (error != 0)
		return error;

	/* Succeeded: the value is in the table. */
	*items = found;
	return 0;
}

/*
 * Finds or adds the value of count transform functions and gives the first of them.
 */
int
css_intern_transforms(
	struct css_intern *table,
	const struct css_transform_op *ops,
	int count,
	const struct css_transform_op **items)
{
	const void *found;
	int error;

	/* No function is the empty value. */
	*items = NULL;
	if (count <= 0)
		return 0;

	/* Any other run is a value of the table. */
	error = intern_add(table, INTERN_TRANSFORMS, ops, count, &found);
	if (error != 0)
		return error;

	/* Succeeded: the value is in the table. */
	*items = found;
	return 0;
}

/*
 * Finds or adds the value of count box shadows and gives the first of them.
 */
int
css_intern_shadows(
	struct css_intern *table,
	const struct css_shadow *shadows,
	int count,
	const struct css_shadow **items)
{
	const void *found;
	int error;

	/* No shadow is the empty value. */
	*items = NULL;
	if (count <= 0)
		return 0;

	/* Any other run is a value of the table. */
	error = intern_add(table, INTERN_SHADOWS, shadows, count, &found);
	if (error != 0)
		return error;

	/* Succeeded: the value is in the table. */
	*items = found;
	return 0;
}

/*
 * Starts a sweep: every value is unmarked until an owner marks it.
 */
void
css_intern_mark_begin(
	struct css_intern *table)
{
	size_t index;

	/* Clears the mark of every value. */
	for (index = 0; index < table->capacity; index++) {
		if (table->slots[index] != NULL)
			table->slots[index]->marked = 0;
	}
}

/*
 * Finds or adds the value of the lists of a background's layers and gives it.
 */
int
css_intern_backgrounds(
	struct css_intern *table,
	const struct css_background_more *more,
	const struct css_background_more **kept)
{
	const void *found;
	int error;

	/* The lists are one item of the table. */
	*kept = NULL;
	error = intern_add(table, INTERN_BACKGROUNDS, more, 1, &found);
	if (error != 0)
		return error;

	/* Succeeded: the value is in the table. */
	*kept = found;
	return 0;
}

/*
 * Finds or adds one computed offset-path descriptor and gives it.
 */
int
css_intern_offset_path(
	struct css_intern *table,
	const struct css_offset_path *path,
	const struct css_offset_path **kept)
{
	const void *found;
	int error;

	/* One offset-path descriptor is one item of the table. */
	*kept = NULL;
	error = intern_add(table, INTERN_OFFSET_PATH, path, 1, &found);
	if (error != 0)
		return error;

	/* Succeeded: the descriptor is in the table. */
	*kept = found;
	return 0;
}

/*
 * Finds or adds a NUL-terminated path() data string of length bytes (excluding NUL).
 */
int
css_intern_offset_data(
	struct css_intern *table,
	const char *data,
	size_t length,
	const char **kept)
{
	const void *found;
	int error;

	/* Rejects an empty or oversized string that cannot fit in an int item count. */
	*kept = NULL;
	if (data == NULL || length >= (size_t)INT_MAX)
		return EINVAL;

	/* Stores length + 1 bytes including the NUL terminator. */
	error = intern_add(table, INTERN_OFFSET_DATA, data, (int)(length + 1U), &found);
	if (error != 0)
		return error;

	/* Succeeded: the NUL-terminated string is in the table. */
	*kept = found;
	return 0;
}

/*
 * Finds or adds a basic shape and the points, commands and path() text it points at.
 */
int
css_intern_shape(
	struct css_intern *table,
	const struct css_shape *shape,
	const struct css_shape **kept)
{
	struct css_shape copy;
	const void *found;
	const char *text;
	int error;

	/* Its bytes, pointing at no memory of the caller's once its parts are kept. */
	*kept = NULL;
	memcpy(&copy, shape, sizeof(copy));
	copy.points = NULL;
	copy.commands = NULL;
	copy.path_data = NULL;

	/* The points. */
	if (shape->point_count != 0U) {
		error = intern_add(table, INTERN_SHAPE_POINTS, shape->points, (int)shape->point_count, &found);
		if (error != 0)
			return error;
		copy.points = found;
	}

	/* The commands of shape(). */
	if (shape->command_count != 0U) {
		error = intern_add(table, INTERN_SHAPE_COMMANDS, shape->commands, (int)shape->command_count, &found);
		if (error != 0)
			return error;
		copy.commands = found;
	}

	/* The text of path(). */
	if (shape->path_data != NULL) {
		error = css_intern_offset_data(table, shape->path_data, strlen(shape->path_data), &text);
		if (error != 0)
			return error;
		copy.path_data = text;
	}

	/* The shape itself. */
	error = intern_add(table, INTERN_SHAPE, &copy, 1, &found);
	if (error != 0)
		return error;

	/* Succeeded: the shape is in the table. */
	*kept = found;
	return 0;
}

/*
 * Finds or adds a border image.  Its image, gradient and image-set pointers
 * are the caller's and are kept as they are (they live as long as the engine).
 */
int
css_intern_border_image(
	struct css_intern *table,
	const struct css_border_image *image,
	const struct css_border_image **kept)
{
	const void *found;
	int error;

	/* One value of the whole struct. */
	*kept = NULL;
	error = intern_add(table, INTERN_BORDER_IMAGE, image, 1, &found);
	if (error != 0)
		return error;

	/* Succeeded: the border image is in the table. */
	*kept = found;
	return 0;
}

/*
 * Finds or adds the lists of a mask's layers.  Their image, gradient and
 * image-set pointers are the caller's and are kept as they are.
 */
int
css_intern_mask_layers(
	struct css_intern *table,
	const struct css_mask_more *more,
	const struct css_mask_more **kept)
{
	const void *found;
	int error;

	/* One value of the whole struct. */
	*kept = NULL;
	error = intern_add(table, INTERN_MASK_LAYERS, more, 1, &found);
	if (error != 0)
		return error;

	/* Succeeded: the lists are in the table. */
	*kept = found;
	return 0;
}

/*
 * Finds or adds the line names of a template's tracks, the whole run of them
 * (the value's count is its bytes).
 */
int
css_intern_name_lines(
	struct css_intern *table,
	const struct css_name_lines *names,
	const struct css_name_lines **kept)
{
	const void *found;
	size_t bytes;
	int error;

	*kept = NULL;
	bytes = sizeof(*names) + (size_t)names->count * sizeof(names->lines[0]);
	error = intern_add(table, INTERN_NAME_LINES, names, (int)bytes, &found);
	if (error != 0)
		return error;

	/* Succeeded: the names are in the table. */
	*kept = found;
	return 0;
}

/*
 * Marks the values a style points at as held.
 */
void
css_intern_mark_style(
	struct css_intern *table,
	const struct css_style *style)
{
	/* The templates' tracks, then the implicit tracks. */
	intern_mark(table, INTERN_TRACKS, style->columns, style->column_count);
	intern_mark(table, INTERN_TRACKS, style->rows, style->row_count);
	intern_mark(table, INTERN_TRACKS, style->auto_columns, style->auto_column_count);
	intern_mark(table, INTERN_TRACKS, style->auto_rows, style->auto_row_count);

	/* The filters, the backdrop filters and the box shadows. */
	intern_mark(table, INTERN_FILTERS, style->filters, style->filter_count);
	intern_mark(table, INTERN_FILTERS, style->backdrop_filters, style->backdrop_filter_count);
	intern_mark(table, INTERN_SHADOWS, style->shadows, style->shadow_count);
	intern_mark(table, INTERN_TRANSFORMS, style->transform_ops, style->transform_op_count);

	/* The background's lists an animation mixed (the others are the engine's arena's, which no sweep frees). */
	intern_mark(table, INTERN_BACKGROUNDS, style->background_more, style->background_more != NULL ? 1 : 0);

	/* The border image a transition or an animation mixed (the others are the engine's arena's). */
	intern_mark(table, INTERN_BORDER_IMAGE, style->border_image, style->border_image != NULL ? 1 : 0);

	/* The mask's lists a transition mixed (the others are the engine's arena's). */
	intern_mark(table, INTERN_MASK_LAYERS, style->mask_more, style->mask_more != NULL ? 1 : 0);

	/* The shapes of clip-path and shape-outside a transition mixed (the others are the engine's arena's). */
	intern_mark_shape(table, style->clip_shape);
	intern_mark_shape(table, style->shape_outside);

	/* The line names a transition or an animation kept (the others are the engine's arena's, or the layout's). */
	if (style->column_names != NULL)
		intern_mark(table, INTERN_NAME_LINES, style->column_names,
		    (int)(sizeof(*style->column_names) + (size_t)style->column_names->count * sizeof(style->column_names->lines[0])));
	if (style->row_names != NULL)
		intern_mark(table, INTERN_NAME_LINES, style->row_names,
		    (int)(sizeof(*style->row_names) + (size_t)style->row_names->count * sizeof(style->row_names->lines[0])));

	/* The written track lists a transition mixed (the others are the engine's arena's). */
	if (style->column_declared != NULL)
		intern_mark(table, INTERN_OFFSET_DATA, style->column_declared, (int)(strlen(style->column_declared) + 1U));
	if (style->row_declared != NULL)
		intern_mark(table, INTERN_OFFSET_DATA, style->row_declared, (int)(strlen(style->row_declared) + 1U));

	/* The offset-path an animation mixed: mark both descriptor and path() data string (arena values are skipped). */
	if (style->offset_path != NULL) {
		intern_mark(table, INTERN_OFFSET_PATH, style->offset_path, 1);
		if (style->offset_path->kind == CSS_OFFSET_PATH_DATA && style->offset_path->data != NULL)
			intern_mark(table, INTERN_OFFSET_DATA, style->offset_path->data, (int)(strlen(style->offset_path->data) + 1U));
		if (style->offset_path->kind == CSS_OFFSET_SHAPE)
			intern_mark_shape(table, style->offset_path->shape);
	}
}

/*
 * Frees the values no owner marked and builds the table again from the others.
 */
size_t
css_intern_sweep(
	struct css_intern *table)
{
	struct intern_value **slots;
	struct intern_value *value;
	size_t capacity;
	size_t freed;
	size_t live;
	size_t index;
	size_t at;

	/* Counts the values that stay. */
	live = 0;
	for (index = 0; index < table->capacity; index++) {
		if (table->slots[index] != NULL && table->slots[index]->marked != 0)
			live++;
	}

	/* The new slots: the smallest table the live values fill no more than half of. */
	capacity = INTERN_FIRST_CAPACITY;
	while (live * 2U > capacity)
		capacity *= 2U;
	slots = calloc(capacity, sizeof(*slots));
	if (slots == NULL) {
		/* Nothing is freed this time: the marks are cleared and the sweep is still due. */
		css_intern_mark_begin(table);
		return 0;
	}

	/* Frees the unmarked values and moves the marked into the new slots. */
	freed = 0;
	for (index = 0; index < table->capacity; index++) {
		value = table->slots[index];
		if (value == NULL)
			continue;
		if (value->marked == 0) {
			intern_release_value(value);
			freed++;
			continue;
		}

		/* Keeps the value: moves it to the slot its hash probes to in the new slots. */
		value->marked = 0;
		at = (size_t)value->hash & (capacity - 1U);
		while (slots[at] != NULL)
			at = (at + 1U) & (capacity - 1U);
		slots[at] = value;
	}

	/* The new slots replace the old ones, and the next sweep counts from here. */
	free(table->slots);
	table->slots = slots;
	table->capacity = capacity;
	table->used = live;
	table->live_after_sweep = live;
	table->added_since_sweep = 0;

	/* Succeeded: reports how many values were freed. */
	return freed;
}

/*
 * Tells whether enough values were added since the last sweep to sweep again.
 */
int
css_intern_sweep_due(
	const struct css_intern *table)
{
	size_t threshold;

	/* The table must have grown by the minimum, or by half of what the last sweep left. */
	threshold = table->live_after_sweep / 2U;
	if (threshold < INTERN_SWEEP_MINIMUM)
		threshold = INTERN_SWEEP_MINIMUM;
	if (table->added_since_sweep >= threshold)
		return 1;

	/* Not enough has been added. */
	return 0;
}

/*
 * Reports how many values the table holds.
 */
size_t
css_intern_count(
	const struct css_intern *table)
{
	/* The slots in use are the values. */
	return table->used;
}

/* The size of one item of a kind. */
static size_t
intern_item_bytes(
	int kind)
{
	/* The kinds' items differ in size. */
	switch (kind) {
	case INTERN_FILTERS:
		return sizeof(struct css_filter);
	case INTERN_SHADOWS:
		return sizeof(struct css_shadow);
	case INTERN_TRANSFORMS:
		return sizeof(struct css_transform_op);
	case INTERN_BACKGROUNDS:
		return sizeof(struct css_background_more);
	case INTERN_OFFSET_PATH:
		return sizeof(struct css_offset_path);
	case INTERN_OFFSET_DATA:
	case INTERN_NAME_LINES:
		return sizeof(char);
	case INTERN_SHAPE:
		return sizeof(struct css_shape);
	case INTERN_SHAPE_POINTS:
		return sizeof(struct css_length[2]);
	case INTERN_SHAPE_COMMANDS:
		return sizeof(struct css_shape_command);
	case INTERN_BORDER_IMAGE:
		return sizeof(struct css_border_image);
	case INTERN_MASK_LAYERS:
		return sizeof(struct css_mask_more);
	default:
		return sizeof(struct css_track);
	}
}

/* Hashes the kind and the bytes of count items of it (FNV-1a, 64 bits). */
static uint64_t
intern_hash(
	int kind,
	const void *items,
	int count)
{
	const unsigned char *bytes;
	uint64_t hash;
	size_t length;
	size_t index;

	/* The kind first, then every byte of the items. */
	hash = INTERN_HASH_BASIS;
	hash ^= (unsigned char)kind;
	hash *= INTERN_HASH_PRIME;
	bytes = items;
	length = (size_t)count * intern_item_bytes(kind);
	for (index = 0; index < length; index++) {
		hash ^= bytes[index];
		hash *= INTERN_HASH_PRIME;
	}

	/* Succeeded: the hash of the value. */
	return hash;
}

/* The size of the allocation of a value of count items of a kind. */
static size_t
intern_value_bytes(
	int kind,
	int count)
{
	/* The header, then the items. */
	return offsetof(struct intern_value, items) + (size_t)count * intern_item_bytes(kind);
}

/* Puts a value in its place in the slots (the table has room: no more than half is used). */
static void
intern_insert(
	struct css_intern *table,
	struct intern_value *value)
{
	size_t at;

	/* Probes linearly from the hash to an empty slot. */
	at = (size_t)value->hash & (table->capacity - 1U);
	while (table->slots[at] != NULL)
		at = (at + 1U) & (table->capacity - 1U);
	table->slots[at] = value;
	table->used++;
}

/* Doubles the slots and moves every value to the slot its hash probes to. */
static int
intern_grow(
	struct css_intern *table)
{
	struct intern_value **old;
	size_t old_capacity;
	size_t index;
	size_t at;

	/* The larger, empty slots. */
	old = table->slots;
	old_capacity = table->capacity;
	table->slots = calloc(old_capacity * 2U, sizeof(*table->slots));
	if (table->slots == NULL) {
		table->slots = old;
		return ENOMEM;
	}
	table->capacity = old_capacity * 2U;

	/* Moves each value to its place in the larger slots. */
	for (index = 0; index < old_capacity; index++) {
		if (old[index] == NULL)
			continue;
		at = (size_t)old[index]->hash & (table->capacity - 1U);
		while (table->slots[at] != NULL)
			at = (at + 1U) & (table->capacity - 1U);
		table->slots[at] = old[index];
	}

	/* The old slots are no longer needed. */
	free(old);

	/* Succeeded: the slots have room. */
	return 0;
}

/* Finds the value with the same hash, kind, count and bytes (NULL when there is none). */
static struct intern_value *
intern_find(
	const struct css_intern *table,
	uint64_t hash,
	int kind,
	const void *items,
	int count)
{
	struct intern_value *value;
	size_t at;

	/* Probes from the hash to the empty slot that ends the run. */
	at = (size_t)hash & (table->capacity - 1U);
	for (;;) {
		value = table->slots[at];
		if (value == NULL)
			return NULL;
		if (value->hash == hash && value->kind == kind && value->count == count &&
		    memcmp((const void *)value->items, items, (size_t)count * intern_item_bytes(kind)) == 0)
			return value;
		at = (at + 1U) & (table->capacity - 1U);
	}
}

/* Finds or adds the value of count items of a kind and gives its first item (ENOMEM leaves the table as it was). */
static int
intern_add(
	struct css_intern *table,
	int kind,
	const void *items,
	int count,
	const void **found)
{
	struct intern_value *existing;
	struct intern_value *added;
	uint64_t hash;
	int error;

	/* A value with the same bytes added before is the one to share. */
	hash = intern_hash(kind, items, count);
	existing = intern_find(table, hash, kind, items, count);
	if (existing != NULL) {
		*found = (const void *)existing->items;
		return 0;
	}

	/* Makes room for one more value before adding it. */
	if ((table->used + 1U) * 2U > table->capacity) {
		error = intern_grow(table);
		if (error != 0)
			return error;
	}

	/* Copies the items into a value of their own. */
	added = malloc(intern_value_bytes(kind, count));
	if (added == NULL)
		return ENOMEM;
	added->hash = hash;
	added->count = count;
	added->kind = (unsigned char)kind;
	added->marked = 0;
	memcpy((void *)added->items, items, (size_t)count * intern_item_bytes(kind));

	/* Puts it in the table and counts it. */
	intern_insert(table, added);
	table->added_since_sweep++;
	wb_stats_memory_add(WB_MEMORY_STYLE, (int64_t)intern_value_bytes(kind, count));
	wb_stats_add(WB_STAT_INTERN_ENTRIES_COUNT, 1);

	/* Succeeded: the value is in the table. */
	*found = (const void *)added->items;
	return 0;
}

/* Marks the value a run of items is the first of, when the table has it (a pointer to anything else is skipped). */
static void
intern_mark(
	struct css_intern *table,
	int kind,
	const void *items,
	int count)
{
	struct intern_value *value;
	uint64_t hash;
	size_t at;

	/* No items, and the static initial value, are in no table. */
	if (items == NULL || count <= 0)
		return;
	if (kind == INTERN_TRACKS && items == &css_intern_auto_track)
		return;

	/* Probes from the hash of the bytes for the value that starts at this very address. */
	hash = intern_hash(kind, items, count);
	at = (size_t)hash & (table->capacity - 1U);
	for (;;) {
		value = table->slots[at];
		if (value == NULL)
			return;
		if ((const void *)value->items == items) {
			value->marked = 1;
			return;
		}
		at = (at + 1U) & (table->capacity - 1U);
	}
}

/* Marks a shape and the points, commands and path() text it points at (NULL, and what is not the table's, are skipped). */
static void
intern_mark_shape(
	struct css_intern *table,
	const struct css_shape *shape)
{
	if (shape == NULL)
		return;
	intern_mark(table, INTERN_SHAPE, shape, 1);
	intern_mark(table, INTERN_SHAPE_POINTS, shape->points, (int)shape->point_count);
	intern_mark(table, INTERN_SHAPE_COMMANDS, shape->commands, (int)shape->command_count);
	if (shape->path_data != NULL)
		intern_mark(table, INTERN_OFFSET_DATA, shape->path_data, (int)(strlen(shape->path_data) + 1U));
}

/* Frees a value and takes its bytes and its count out of the counters. */
static void
intern_release_value(
	struct intern_value *value)
{
	/* The counters hold what intern_value_bytes gave when it was added. */
	wb_stats_memory_add(WB_MEMORY_STYLE, -(int64_t)intern_value_bytes(value->kind, value->count));
	wb_stats_add(WB_STAT_INTERN_ENTRIES_COUNT, -1);
	free(value);
}
