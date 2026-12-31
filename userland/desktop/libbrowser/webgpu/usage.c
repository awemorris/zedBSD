/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The record of how WebGPU's buffers and textures are used, the check of
 * the uses that cannot be together, and the barriers between scopes.
 */

#include "webgpu/usage.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The size of a scope's first table of resources; a power of two. */
#define SCOPE_TABLE_MIN		16U

/*
 * The layouts a texture's part can be in for its uses; the storage uses
 * share one, and reads that need more than one are served by the common one.
 */
enum part_layout {
	LAYOUT_NONE,
	LAYOUT_COPY_SRC,
	LAYOUT_COPY_DST,
	LAYOUT_SAMPLED,
	LAYOUT_DEPTH_READ,
	LAYOUT_STORAGE,
	LAYOUT_ATTACHMENT,
	LAYOUT_COMMON
};

/*
 * What one scope recorded of one resource.
 *
 * It lasts until the scope is emptied.  While every part has had the same
 * uses, whole holds them and parts is NULL.  The first use of a box smaller
 * than the resource makes parts, one set of uses for each part, and whole is
 * not read after that.
 */
struct scope_item {
	void *resource;
	struct webgpu_shape shape;
	uint16_t whole;
	uint16_t *parts;		/* [aspect][level][layer] */
};

/*
 * The items in the order their resources were first added, and a table from
 * a resource's address to its item.
 *
 * The table has open addressing: a slot holds the item's number plus one, or
 * zero when it is empty, and its size is a power of two at least twice the
 * number of items, so a search always ends.  failed is set by a refused use
 * and cleared when the scope is emptied.
 */
struct webgpu_scope {
	struct wb_vector items;
	uint32_t *table;
	size_t table_size;
	int failed;
};

static int use_joins(uint16_t before, uint16_t added);
static int item_join(struct webgpu_scope *scope, const struct scope_item *item, const struct webgpu_range *range, uint16_t uses, struct webgpu_conflict *conflict);
static int range_is_whole(const struct webgpu_shape *shape, const struct webgpu_range *range);
static int parts_create(const struct webgpu_shape *shape, uint16_t use, uint16_t **parts);
static size_t part_index(const struct webgpu_shape *shape, uint32_t aspect, uint32_t level, uint32_t layer);
static size_t scope_slot(const struct webgpu_scope *scope, const void *resource);
static struct scope_item *scope_find(const struct webgpu_scope *scope, const void *resource);
static int scope_reserve(struct webgpu_scope *scope);
static void scope_publish(struct webgpu_scope *scope, const struct scope_item *item);
static int item_check(const struct scope_item *item, const struct webgpu_range *range, uint16_t use, struct webgpu_conflict *conflict);
static void item_record(struct scope_item *item, const struct webgpu_range *range, uint16_t use);
static enum part_layout use_layout(uint16_t uses);
static int use_next(int texture, uint16_t before, uint16_t use, uint16_t *after);
static int barrier_push(struct wb_vector *barriers, void *resource, const struct webgpu_range *range, uint16_t before, uint16_t after);
static int item_barriers(const struct scope_item *item, struct webgpu_track *track, struct wb_vector *barriers);
static void item_apply(const struct scope_item *item, struct webgpu_track *track);
static void barriers_cut(struct wb_vector *barriers, size_t count);
static int barriers_same(const struct webgpu_barrier *one, const struct webgpu_barrier *other);
static int barriers_join_levels(struct wb_vector *barriers, size_t group_start, size_t level_start);
static void barriers_join_aspects(struct wb_vector *barriers, size_t first_start, size_t second_start);
static void track_join(struct webgpu_track *track);

/*
 * Makes an empty scope.
 */
int
webgpu_scope_create(
	struct webgpu_scope **scope)
{
	struct webgpu_scope *made;

	/* Nothing is made yet. */
	*scope = NULL;

	/* Allocates the scope; its table comes with the first resource. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	wb_vector_init(&made->items, sizeof(struct scope_item));
	*scope = made;

	/* Succeeded: the caller owns an empty scope. */
	return 0;
}

/*
 * Frees a scope and what it recorded.
 */
void
webgpu_scope_free(
	struct webgpu_scope *scope)
{
	/* A scope that was never made. */
	if (scope == NULL)
		return;

	/* Frees each item's parts, then the storage and the scope. */
	webgpu_scope_clear(scope);
	wb_vector_release(&scope->items);
	free(scope->table);
	free(scope);
}

/*
 * Empties a scope and keeps its storage for the next one.
 */
void
webgpu_scope_clear(
	struct webgpu_scope *scope)
{
	struct scope_item *item;
	size_t index;

	/* Frees the parts of each item. */
	for (index = 0; index < scope->items.count; index++) {
		item = wb_vector_at(&scope->items, index);
		free(item->parts);
	}

	/* Forgets the items, their places in the table and any refusal. */
	wb_vector_clear(&scope->items);
	if (scope->table != NULL)
		memset(scope->table, 0, scope->table_size * sizeof(*scope->table));
	scope->failed = 0;
}

/*
 * Records one use of a box of a resource's parts in a scope.
 *
 * It refuses with EINVAL a use that cannot be with one already recorded on a
 * part of the box, and then records nothing of the call, writes the first
 * such part to *conflict and marks the scope.  It reports ENOMEM, with
 * nothing recorded, when memory runs out.
 */
int
webgpu_scope_add(
	struct webgpu_scope *scope,
	void *resource,
	const struct webgpu_shape *shape,
	const struct webgpu_range *range,
	uint16_t use,
	struct webgpu_conflict *conflict)
{
	struct scope_item fresh;
	struct scope_item *item;
	int whole;
	int error;

	assert(use != WEBGPU_USE_NONE);
	assert((use & (use - 1U)) == 0);
	assert((use & (WEBGPU_USE_READS | WEBGPU_USE_WRITES)) != 0);
	assert(shape->aspects == 1U || shape->aspects == 2U);
	assert(range->base_level <= shape->levels);
	assert(range->levels <= shape->levels - range->base_level);
	assert(range->base_layer <= shape->layers);
	assert(range->layers <= shape->layers - range->base_layer);
	assert((range->aspects >> shape->aspects) == 0);

	/* A resource already named is checked first; a new one gets room before anything is recorded. */
	item = scope_find(scope, resource);
	if (item != NULL) {
		assert(item->shape.levels == shape->levels);
		assert(item->shape.layers == shape->layers);
		assert(item->shape.aspects == shape->aspects);

		/* Refuses the use before any part of the box is changed. */
		error = item_check(item, range, use, conflict);
		if (error != 0) {
			scope->failed = 1;
			return error;
		}
	} else {
		/* Makes room for the item, so that publishing it cannot fail. */
		error = scope_reserve(scope);
		if (error != 0)
			return error;

		/* The new item has no use yet. */
		fresh.resource = resource;
		fresh.shape = *shape;
		fresh.whole = WEBGPU_USE_NONE;
		fresh.parts = NULL;
		item = &fresh;
	}

	/* A box smaller than the resource needs the uses part by part. */
	whole = range_is_whole(shape, range);
	if (whole == 0 && item->parts == NULL) {
		error = parts_create(shape, item->whole, &item->parts);
		if (error != 0)
			return error;
	}

	/* Records the use, then publishes a new item. */
	item_record(item, range, use);
	if (item == &fresh)
		scope_publish(scope, &fresh);

	/* Succeeded: the use is part of the scope. */
	return 0;
}

/*
 * Adds every use of another scope to a scope, part by part, as executeBundles
 * adds a bundle's.  0, ENOMEM, or EINVAL with conflict when two uses cannot be
 * together; the scope is marked failed then.
 */
int
webgpu_scope_join(
	struct webgpu_scope *scope,
	const struct webgpu_scope *other,
	struct webgpu_conflict *conflict)
{
	const struct scope_item *item;
	struct webgpu_range range;
	uint16_t uses;
	uint32_t aspect;
	uint32_t level;
	uint32_t layer;
	size_t index;
	int error;

	/* Each resource the other names. */
	error = 0;
	for (index = 0; index < other->items.count && error == 0; index++) {
		item = wb_vector_at(&other->items, index);

		/* One set of uses is for the whole resource. */
		if (item->parts == NULL) {
			memset(&range, 0, sizeof(range));
			range.levels = item->shape.levels;
			range.layers = item->shape.layers;
			range.aspects = (1U << item->shape.aspects) - 1U;
			error = item_join(scope, item, &range, item->whole, conflict);
			continue;
		}

		/* Otherwise each part has its own. */
		for (aspect = 0; aspect < item->shape.aspects && error == 0; aspect++) {
			for (level = 0; level < item->shape.levels && error == 0; level++) {
				for (layer = 0; layer < item->shape.layers && error == 0; layer++) {
					uses = item->parts[part_index(&item->shape, aspect, level, layer)];
					range.base_level = level;
					range.levels = 1;
					range.base_layer = layer;
					range.layers = 1;
					range.aspects = 1U << aspect;
					error = item_join(scope, item, &range, uses, conflict);
				}
			}
		}
	}

	/* The error of the first use that could not join. */
	return error;
}

/*
 * Reports whether a use was refused since the scope was last emptied.
 */
int
webgpu_scope_failed(
	const struct webgpu_scope *scope)
{
	/* The mark a refusal leaves. */
	return scope->failed;
}

/*
 * Reports how many resources the scope names.
 */
uint32_t
webgpu_scope_count(
	const struct webgpu_scope *scope)
{
	/* One item stands for one resource. */
	return (uint32_t)scope->items.count;
}

/*
 * Reports the resource at a number below the count, in the order of their first use.
 */
void *
webgpu_scope_resource(
	const struct webgpu_scope *scope,
	uint32_t index)
{
	const struct scope_item *item;

	/* Reports the item's resource. */
	item = wb_vector_at(&scope->items, index);
	return item->resource;
}

/*
 * The uses a scope recorded of one part of one of its resources: 0 when the
 * scope does not use the part.  A buffer's part is 0 of each.
 */
uint16_t
webgpu_scope_use(
	const struct webgpu_scope *scope,
	uint32_t index,
	uint32_t level,
	uint32_t layer,
	uint32_t aspect)
{
	const struct scope_item *item;
	size_t part;

	assert(index < scope->items.count);
	item = wb_vector_at(&scope->items, index);

	/* One set of uses for every part. */
	if (item->parts == NULL)
		return item->whole;

	/* The part's own. */
	part = part_index(&item->shape, aspect, level, layer);
	return item->parts[part];
}

/*
 * Starts the record of a resource that has not been used.
 */
void
webgpu_track_init(
	struct webgpu_track *track,
	const struct webgpu_shape *shape)
{
	assert(shape->levels > 0);
	assert(shape->layers > 0);
	assert(shape->aspects == 1U || shape->aspects == 2U);

	/* Every part is unused. */
	track->shape = *shape;
	track->whole = WEBGPU_USE_NONE;
	track->parts = NULL;
}

/*
 * Frees what a resource's record holds.
 */
void
webgpu_track_release(
	struct webgpu_track *track)
{
	/* Frees the parts and leaves a record that holds nothing. */
	free(track->parts);
	track->parts = NULL;
}

/*
 * The uses a part of a resource was last put to, as entering a scope left
 * them: WEBGPU_USE_NONE for a part never used.  A buffer's part is 0 of each.
 */
uint16_t
webgpu_track_use(
	const struct webgpu_track *track,
	uint32_t level,
	uint32_t layer,
	uint32_t aspect)
{
	size_t part;

	/* One set of uses for every part. */
	if (track->parts == NULL)
		return track->whole;

	/* The part's own. */
	part = part_index(&track->shape, aspect, level, layer);
	return track->parts[part];
}

/*
 * Lists the barriers a scope needs before it starts, after those already in
 * barriers, and records the new uses in each resource's track.
 *
 * track_of gives the track of each resource the scope names, whose shape is
 * the one the scope was given.  It reports ENOMEM, with barriers and every
 * track's uses as they were, when memory runs out.  A scope with a refused
 * use is not entered.
 */
int
webgpu_scope_enter(
	const struct webgpu_scope *scope,
	webgpu_track_of track_of,
	struct wb_vector *barriers)
{
	const struct scope_item *item;
	struct webgpu_track *track;
	size_t start;
	size_t index;
	int error;

	assert(scope->failed == 0);
	assert(barriers->item_size == sizeof(struct webgpu_barrier));

	/* Does everything that can fail: the room for each track's parts and the barriers, with no use changed. */
	start = barriers->count;
	for (index = 0; index < scope->items.count; index++) {
		item = wb_vector_at(&scope->items, index);
		track = track_of(item->resource);
		error = item_barriers(item, track, barriers);
		if (error != 0) {
			/* Takes back the barriers of this call. */
			barriers_cut(barriers, start);
			return error;
		}
	}

	/* Records the new uses, which cannot fail. */
	for (index = 0; index < scope->items.count; index++) {
		item = wb_vector_at(&scope->items, index);
		track = track_of(item->resource);
		item_apply(item, track);
	}

	/* Succeeded: the barriers are listed and the tracks hold the new uses. */
	return 0;
}

/*
 * Names a use.  For a set of uses it names the first one.
 */
const char *
webgpu_use_name(
	uint16_t use)
{
	/* The names in the order of the bits. */
	static const char *const names[] = {
		"copy-src",
		"index",
		"vertex",
		"indirect",
		"uniform",
		"storage-read",
		"sampled",
		"depth-read",
		"copy-dst",
		"storage",
		"storage-write",
		"storage-both",
		"attachment"
	};
	size_t bit;

	/* Looks for the lowest bit that is set. */
	for (bit = 0; bit < sizeof(names) / sizeof(names[0]); bit++) {
		if ((use & (1U << bit)) != 0)
			return names[bit];
	}

	/* No use at all. */
	return "none";
}

/* Reports whether a use may join the uses a part already has in one scope. */
static int
use_joins(
	uint16_t before,
	uint16_t added)
{
	/* An unused part takes anything. */
	if (before == WEBGPU_USE_NONE)
		return 1;

	/* Reads join reads. */
	if (((before | added) & WEBGPU_USE_WRITES) == 0)
		return 1;

	/* A write joins no other use. */
	if (before != added)
		return 0;

	/* The storage writes may be repeated; a copy destination and an attachment may not. */
	switch (added) {
	case WEBGPU_USE_STORAGE:
	case WEBGPU_USE_STORAGE_WRITE:
	case WEBGPU_USE_STORAGE_BOTH:
		return 1;
	default:
		break;
	}

	/* A repeated copy or attachment is refused. */
	return 0;
}

/* Reports whether a box is every part of a resource. */
static int
range_is_whole(
	const struct webgpu_shape *shape,
	const struct webgpu_range *range)
{
	/* Every level, every layer and every aspect. */
	if (range->base_level != 0 || range->levels != shape->levels)
		return 0;
	if (range->base_layer != 0 || range->layers != shape->layers)
		return 0;
	if (range->aspects != (1U << shape->aspects) - 1U)
		return 0;

	/* The box leaves nothing out. */
	return 1;
}

/* Makes the uses part by part, each the same one. */
static int
parts_create(
	const struct webgpu_shape *shape,
	uint16_t use,
	uint16_t **parts)
{
	uint16_t *made;
	size_t count;
	size_t index;

	/* Refuses a size that does not fit in memory. */
	if (shape->levels != 0 && shape->layers > SIZE_MAX / sizeof(*made) / shape->aspects / shape->levels)
		return ENOMEM;
	count = (size_t)shape->aspects * shape->levels * shape->layers;

	/* Allocates the parts. */
	made = malloc(count * sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Gives every part the one use. */
	for (index = 0; index < count; index++)
		made[index] = use;
	*parts = made;

	/* Succeeded: the caller owns the parts. */
	return 0;
}

/* Reports the place of a part, [aspect][level][layer]. */
static size_t
part_index(
	const struct webgpu_shape *shape,
	uint32_t aspect,
	uint32_t level,
	uint32_t layer)
{
	/* The layers of one level lie together, and the levels of one aspect. */
	return ((size_t)aspect * shape->levels + level) * shape->layers + layer;
}

/* Finds the table's slot that holds a resource's item, or the empty one where it would go. */
static size_t
scope_slot(
	const struct webgpu_scope *scope,
	const void *resource)
{
	const struct scope_item *item;
	size_t mask;
	size_t slot;
	uint32_t hash;

	/* Starts at the address's hash and walks past other resources. */
	hash = wb_hash_bytes(&resource, sizeof(resource));
	mask = scope->table_size - 1U;
	for (slot = hash & mask; scope->table[slot] != 0; slot = (slot + 1U) & mask) {
		item = wb_vector_at(&scope->items, scope->table[slot] - 1U);
		if (item->resource == resource)
			break;
	}

	/* Reports the slot. */
	return slot;
}

/* Finds a resource's item, or NULL when the scope does not name it. */
static struct scope_item *
scope_find(
	const struct webgpu_scope *scope,
	const void *resource)
{
	struct scope_item *item;
	size_t slot;

	/* A scope that never held anything has no table. */
	if (scope->table == NULL)
		return NULL;

	/* An empty slot means the resource is not named. */
	slot = scope_slot(scope, resource);
	if (scope->table[slot] == 0)
		return NULL;

	/* Reports the item. */
	item = wb_vector_at(&scope->items, scope->table[slot] - 1U);
	return item;
}

/* Makes room for one more item, in the array and in the table. */
static int
scope_reserve(
	struct webgpu_scope *scope)
{
	const struct scope_item *item;
	uint32_t *table;
	size_t size;
	size_t index;
	size_t slot;
	int error;

	/* Keeps the table at least twice the number of items, placing the items again in a larger one. */
	if ((scope->items.count + 1U) * 2U > scope->table_size) {
		size = scope->table_size * 2U;
		if (size < SCOPE_TABLE_MIN)
			size = SCOPE_TABLE_MIN;
		table = calloc(size, sizeof(*table));
		if (table == NULL)
			return ENOMEM;

		/* Publishes the larger table and fills it. */
		free(scope->table);
		scope->table = table;
		scope->table_size = size;
		for (index = 0; index < scope->items.count; index++) {
			item = wb_vector_at(&scope->items, index);
			slot = scope_slot(scope, item->resource);
			scope->table[slot] = (uint32_t)index + 1U;
		}
	}

	/* Makes room in the array. */
	error = wb_vector_reserve(&scope->items, 1U);
	if (error != 0)
		return error;

	/* Succeeded: one more item can be published. */
	return 0;
}

/* Puts a new item at the end of the array and in the table; scope_reserve has made room. */
static void
scope_publish(
	struct webgpu_scope *scope,
	const struct scope_item *item)
{
	size_t slot;
	int error;

	/* Finds the free slot before the item is in the array. */
	slot = scope_slot(scope, item->resource);

	/* Appends the item, which cannot fail now, and names it in the slot. */
	error = wb_vector_push(&scope->items, item);
	assert(error == 0);
	UNUSED_PARAMETER(error);
	scope->table[slot] = (uint32_t)scope->items.count;
}

/* Looks for a part of a box whose uses a new one cannot join. */
static int
item_check(
	const struct scope_item *item,
	const struct webgpu_range *range,
	uint16_t use,
	struct webgpu_conflict *conflict)
{
	uint32_t aspect;
	uint32_t level;
	uint32_t layer;
	uint16_t before;
	int joins;

	/* One set of uses for every part is checked once, and only a refusal needs the walk to name a part. */
	if (item->parts == NULL) {
		joins = use_joins(item->whole, use);
		if (joins != 0)
			return 0;
	}

	/* Walks the box by aspect, level and layer. */
	for (aspect = 0; aspect < item->shape.aspects; aspect++) {
		if ((range->aspects & (1U << aspect)) == 0)
			continue;
		for (level = range->base_level; level < range->base_level + range->levels; level++) {
			for (layer = range->base_layer; layer < range->base_layer + range->layers; layer++) {
				before = item->whole;
				if (item->parts != NULL)
					before = item->parts[part_index(&item->shape, aspect, level, layer)];
				joins = use_joins(before, use);
				if (joins != 0)
					continue;

				/* Reports the first part in the way. */
				conflict->resource = item->resource;
				conflict->level = level;
				conflict->layer = layer;
				conflict->aspect = aspect;
				conflict->before = before;
				conflict->added = use;
				return EINVAL;
			}
		}
	}

	/* Succeeded: the use joins every part of the box. */
	return 0;
}

/* Adds a use to the parts of a box; a box that is not the whole resource needs parts. */
static void
item_record(
	struct scope_item *item,
	const struct webgpu_range *range,
	uint16_t use)
{
	uint32_t aspect;
	uint32_t level;
	uint32_t layer;

	/* With one set for every part the box is the whole resource. */
	if (item->parts == NULL) {
		item->whole |= use;
		return;
	}

	/* Adds the use to each part of the box. */
	for (aspect = 0; aspect < item->shape.aspects; aspect++) {
		if ((range->aspects & (1U << aspect)) == 0)
			continue;
		for (level = range->base_level; level < range->base_level + range->levels; level++) {
			for (layer = range->base_layer; layer < range->base_layer + range->layers; layer++)
				item->parts[part_index(&item->shape, aspect, level, layer)] |= use;
		}
	}
}

/* Adds each use of a set to the parts of a box of another scope's resource. */
static int
item_join(
	struct webgpu_scope *scope,
	const struct scope_item *item,
	const struct webgpu_range *range,
	uint16_t uses,
	struct webgpu_conflict *conflict)
{
	uint16_t use;
	int error;

	/* One use at a time, as webgpu_scope_add takes them. */
	for (use = 1; use <= uses && use != 0; use = (uint16_t)(use << 1)) {
		if ((uses & use) == 0)
			continue;

		/* The use joins as one of this scope's own would. */
		error = webgpu_scope_add(scope, item->resource, &item->shape, range, use, conflict);
		if (error != 0)
			return error;
	}

	/* Succeeded: every use joined. */
	return 0;
}

/* Reports the layout a texture's part needs for a set of uses. */
static enum part_layout
use_layout(
	uint16_t uses)
{
	/* One layout serves each use alone; a depth attachment that is only read can be sampled too. */
	switch (uses) {
	case WEBGPU_USE_NONE:
		return LAYOUT_NONE;
	case WEBGPU_USE_COPY_SRC:
		return LAYOUT_COPY_SRC;
	case WEBGPU_USE_COPY_DST:
		return LAYOUT_COPY_DST;
	case WEBGPU_USE_SAMPLED:
		return LAYOUT_SAMPLED;
	case WEBGPU_USE_DEPTH_READ:
	case WEBGPU_USE_DEPTH_READ | WEBGPU_USE_SAMPLED:
		return LAYOUT_DEPTH_READ;
	case WEBGPU_USE_STORAGE_READ:
	case WEBGPU_USE_STORAGE_WRITE:
	case WEBGPU_USE_STORAGE_BOTH:
		return LAYOUT_STORAGE;
	case WEBGPU_USE_ATTACHMENT:
		return LAYOUT_ATTACHMENT;
	default:
		break;
	}

	/* Reads that span several layouts. */
	return LAYOUT_COMMON;
}

/*
 * Reports whether a part that was used as before needs a barrier for a scope
 * that uses it as use, and the uses it has after.
 */
static int
use_next(
	int texture,
	uint16_t before,
	uint16_t use,
	uint16_t *after)
{
	enum part_layout old_layout;
	enum part_layout new_layout;

	/* The scope's uses are what the part has after, unless reads are added below. */
	*after = use;

	/* An unused texture part must still get a layout; an unused buffer has nothing to wait for. */
	if (before == WEBGPU_USE_NONE) {
		if (texture != 0)
			return 1;
		return 0;
	}

	/* A write before or after is waited for. */
	if (((before | use) & WEBGPU_USE_WRITES) != 0)
		return 1;

	/* Reads after reads of a buffer are added, so that a later write waits for all of them. */
	if (texture == 0) {
		*after = before | use;
		return 0;
	}

	/* A texture's reads are added only while its layout can stay. */
	old_layout = use_layout(before);
	new_layout = use_layout(before | use);
	if (old_layout != new_layout)
		return 1;

	/* The layout stays, so the new reads are added with no barrier. */
	*after = before | use;
	return 0;
}

/* Appends one barrier. */
static int
barrier_push(
	struct wb_vector *barriers,
	void *resource,
	const struct webgpu_range *range,
	uint16_t before,
	uint16_t after)
{
	struct webgpu_barrier barrier;
	int error;

	/* Fills the barrier. */
	barrier.resource = resource;
	barrier.range = *range;
	barrier.before = before;
	barrier.after = after;

	/* Appends it. */
	error = wb_vector_push(barriers, &barrier);
	if (error != 0)
		return error;

	/* Succeeded: the barrier is listed. */
	return 0;
}

/*
 * Lists one resource's barriers and makes the parts its track needs; the
 * track's uses stay as they are.
 *
 * Neighbouring layers with the same change share a barrier, then
 * neighbouring levels with the same layers and changes, then the two aspects
 * when their barriers are alike.
 */
static int
item_barriers(
	const struct scope_item *item,
	struct webgpu_track *track,
	struct wb_vector *barriers)
{
	struct webgpu_range range;
	struct webgpu_barrier *last;
	size_t aspect_start[2];
	size_t group_start;
	size_t level_start;
	uint32_t aspect;
	uint32_t level;
	uint32_t layer;
	uint16_t before;
	uint16_t after;
	uint16_t use;
	size_t part;
	int needed;
	int joined;
	int error;

	assert(track->shape.levels == item->shape.levels);
	assert(track->shape.layers == item->shape.layers);
	assert(track->shape.aspects == item->shape.aspects);

	/* One set of uses on both sides moves the whole resource at once. */
	if (item->parts == NULL && track->parts == NULL) {
		if (item->whole == WEBGPU_USE_NONE)
			return 0;
		needed = use_next(item->shape.texture, track->whole, item->whole, &after);
		if (needed == 0)
			return 0;

		/* The barrier covers every part. */
		range.base_level = 0;
		range.levels = item->shape.levels;
		range.base_layer = 0;
		range.layers = item->shape.layers;
		range.aspects = (1U << item->shape.aspects) - 1U;
		error = barrier_push(barriers, item->resource, &range, track->whole, after);
		if (error != 0)
			return error;

		/* Succeeded: one barrier for the whole resource. */
		return 0;
	}

	/* Uses that differ by part need the track part by part; a part keeps its one use until it is changed. */
	if (track->parts == NULL) {
		error = parts_create(&track->shape, track->whole, &track->parts);
		if (error != 0)
			return error;
	}

	/* Lists each aspect's barriers, level by level. */
	for (aspect = 0; aspect < item->shape.aspects; aspect++) {
		aspect_start[aspect] = barriers->count;
		group_start = barriers->count;
		for (level = 0; level < item->shape.levels; level++) {
			/* One run of layers with the same change becomes one barrier. */
			level_start = barriers->count;
			for (layer = 0; layer < item->shape.layers; layer++) {
				part = part_index(&item->shape, aspect, level, layer);
				use = item->whole;
				if (item->parts != NULL)
					use = item->parts[part];
				if (use == WEBGPU_USE_NONE)
					continue;

				before = track->parts[part];
				needed = use_next(item->shape.texture, before, use, &after);
				if (needed == 0)
					continue;

				/* Extends the run that ends just before this layer. */
				if (barriers->count > level_start) {
					last = wb_vector_at(barriers, barriers->count - 1U);
					if (last->range.base_layer + last->range.layers == layer && last->before == before && last->after == after) {
						last->range.layers++;
						continue;
					}
				}

				/* Starts a new run. */
				range.base_level = level;
				range.levels = 1U;
				range.base_layer = layer;
				range.layers = 1U;
				range.aspects = 1U << aspect;
				error = barrier_push(barriers, item->resource, &range, before, after);
				if (error != 0)
					return error;
			}

			/* A level with the same runs as the levels before it extends them. */
			joined = barriers_join_levels(barriers, group_start, level_start);
			if (joined == 0)
				group_start = level_start;
		}
	}

	/* Two aspects with the same boxes share them. */
	if (item->shape.aspects == 2U)
		barriers_join_aspects(barriers, aspect_start[0], aspect_start[1]);

	/* Succeeded: the barriers of this resource are listed. */
	return 0;
}

/* Records in a track the uses a scope leaves on its resource; item_barriers has made the parts it needs. */
static void
item_apply(
	const struct scope_item *item,
	struct webgpu_track *track)
{
	uint32_t aspect;
	uint32_t level;
	uint32_t layer;
	uint16_t after;
	uint16_t use;
	size_t part;

	/* One set of uses on both sides moves the whole resource at once. */
	if (item->parts == NULL && track->parts == NULL) {
		if (item->whole == WEBGPU_USE_NONE)
			return;
		use_next(item->shape.texture, track->whole, item->whole, &after);
		track->whole = after;
		return;
	}

	/* Moves each part the scope uses; the others keep their uses. */
	for (aspect = 0; aspect < item->shape.aspects; aspect++) {
		for (level = 0; level < item->shape.levels; level++) {
			for (layer = 0; layer < item->shape.layers; layer++) {
				part = part_index(&item->shape, aspect, level, layer);
				use = item->whole;
				if (item->parts != NULL)
					use = item->parts[part];
				if (use == WEBGPU_USE_NONE)
					continue;

				use_next(item->shape.texture, track->parts[part], use, &after);
				track->parts[part] = after;
			}
		}
	}

	/* A track whose parts all match keeps one set again. */
	track_join(track);
}

/* Drops the barriers after the first count. */
static void
barriers_cut(
	struct wb_vector *barriers,
	size_t count)
{
	/* Pops from the end. */
	while (barriers->count > count)
		wb_vector_pop(barriers);
}

/* Reports whether two barriers cover the same layers of the same resource and make the same change. */
static int
barriers_same(
	const struct webgpu_barrier *one,
	const struct webgpu_barrier *other)
{
	/* The layers and the change; the callers compare the levels and aspects they need. */
	if (one->range.base_layer != other->range.base_layer)
		return 0;
	if (one->range.layers != other->range.layers)
		return 0;
	if (one->before != other->before)
		return 0;
	if (one->after != other->after)
		return 0;

	/* The same layers make the same change. */
	return 1;
}

/*
 * Extends the barriers from group_start up to level_start by one level when
 * the barriers from level_start on are the same runs, and drops those.
 */
static int
barriers_join_levels(
	struct wb_vector *barriers,
	size_t group_start,
	size_t level_start)
{
	struct webgpu_barrier *group;
	const struct webgpu_barrier *next;
	size_t count;
	size_t index;
	int same;

	/* There must be a group just before, with as many runs. */
	count = barriers->count - level_start;
	if (count == 0 || level_start - group_start != count)
		return 0;

	/* Each run must match. */
	for (index = 0; index < count; index++) {
		group = wb_vector_at(barriers, group_start + index);
		next = wb_vector_at(barriers, level_start + index);
		same = barriers_same(group, next);
		if (same == 0)
			return 0;
	}

	/* Grows the group and drops the level's own barriers. */
	for (index = 0; index < count; index++) {
		group = wb_vector_at(barriers, group_start + index);
		group->range.levels++;
	}
	barriers_cut(barriers, level_start);

	/* Succeeded: the group covers the level. */
	return 1;
}

/*
 * Gives the first aspect's barriers both aspects when the second aspect's,
 * from second_start on, are the same boxes, and drops those.
 */
static void
barriers_join_aspects(
	struct wb_vector *barriers,
	size_t first_start,
	size_t second_start)
{
	struct webgpu_barrier *first;
	const struct webgpu_barrier *second;
	size_t count;
	size_t index;
	int same;

	/* The two lists must be as long. */
	count = barriers->count - second_start;
	if (second_start - first_start != count)
		return;

	/* Each box must match. */
	for (index = 0; index < count; index++) {
		first = wb_vector_at(barriers, first_start + index);
		second = wb_vector_at(barriers, second_start + index);
		if (first->range.base_level != second->range.base_level || first->range.levels != second->range.levels)
			return;
		same = barriers_same(first, second);
		if (same == 0)
			return;
	}

	/* Names both aspects in the first list and drops the second. */
	for (index = 0; index < count; index++) {
		first = wb_vector_at(barriers, first_start + index);
		first->range.aspects |= 2U;
	}
	barriers_cut(barriers, second_start);
}

/* Keeps one set of uses for a track whose parts all have the same. */
static void
track_join(
	struct webgpu_track *track)
{
	size_t count;
	size_t index;

	/* Looks for a part that differs from the first. */
	count = (size_t)track->shape.aspects * track->shape.levels * track->shape.layers;
	for (index = 1U; index < count; index++) {
		if (track->parts[index] != track->parts[0])
			return;
	}

	/* The parts are no longer needed. */
	track->whole = track->parts[0];
	free(track->parts);
	track->parts = NULL;
}
