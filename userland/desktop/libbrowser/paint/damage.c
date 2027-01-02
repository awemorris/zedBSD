/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The damage of a frame against the frame submitted before it (paint/damage.h
 * says how it is found).  The list is read from the renderer's CPU memory
 * (the staged instances and the commands), and the values of a picture's
 * filters from the mapped uniform block the host wrote them into.  Nothing
 * here calls the GPU.
 */

#include "paint/damage.h"
#include "paint/instance.h"
#include "paint/layer-key.h"
#include "paint/layer.h"
#include "paint/texture.h"

#include <math.h>
#include <string.h>

/* How many frames of whole damage in a row before a list is made only for two frames of every DAMAGE_FULL_EVERY. */
#define DAMAGE_FULL_RUN		8UL
#define DAMAGE_FULL_EVERY	4UL

/* How far ahead the comparison looks for where the two lists meet again. */
#define DAMAGE_AHEAD		64U

/* The largest pixel coordinate a box holds (a rectangle is cut to the target after). */
#define DAMAGE_PIXEL_MAX	1000000.0f

/* The start of every thing's hash, before its kind (FNV-1a's offset basis). */
#define DAMAGE_HASH_SEED	14695981039346656037ULL

static void damage_list_instances(const struct paint_gpu *gpu, struct paint_damage_tracker *tracker, const struct paint_gpu_command *command);
static void damage_image_element(const struct paint_gpu *gpu, const struct paint_gpu_command *command, const struct gpu_instance *instance, struct paint_damage_element *element);
static int damage_pixel(float value);
static int damage_reason(const struct paint_damage_tracker *tracker);
static void damage_compare(const struct paint_damage_tracker *tracker, struct paint_damage *damage);
static int damage_same(const struct paint_damage_element *first, const struct paint_damage_element *second);
static int damage_patches(const struct paint_damage_element *old, const struct paint_damage_element *new);
static int damage_boxes_equal(const int *first, const int *second);
static void damage_boxes(struct paint_damage *damage, const struct wb_vector *list, size_t from, size_t to, int width, int height);
static void damage_box(struct paint_damage *damage, const int *box, int width, int height);
static int damage_contains(const int *outer, const int *inner);
static int64_t damage_area(const int *box);
static void damage_join(int *into, const int *other);
static void damage_merge(struct paint_damage *damage, const int *box);

/*
 * Prepares a tracker with no frame before the first one.
 */
void
paint_damage_open(
	struct paint_damage_tracker *tracker)
{
	memset(tracker, 0, sizeof(*tracker));
	wb_vector_init(&tracker->current, sizeof(struct paint_damage_element));
	wb_vector_init(&tracker->previous, sizeof(struct paint_damage_element));
}

/*
 * Releases the tracker's lists.
 */
void
paint_damage_close(
	struct paint_damage_tracker *tracker)
{
	wb_vector_release(&tracker->current);
	wb_vector_release(&tracker->previous);
	memset(tracker, 0, sizeof(*tracker));
}

/*
 * Starts the frame of a state.  Returns 1 when its list is to be given with
 * paint_damage_add, 0 when it is not made: after many frames of whole damage
 * a list is made for two frames in a row of every few, which is enough to
 * compare the second with the first.
 */
int
paint_damage_start(
	struct paint_damage_tracker *tracker,
	const struct paint_damage_state *state)
{
	unsigned long phase;

	/* The frame's state, and an empty list. */
	tracker->state = *state;
	wb_vector_clear(&tracker->current);
	tracker->overflow = 0;
	tracker->failed = 0;

	/* Whether this frame's list is wanted. */
	tracker->listed = 1;
	if (tracker->full_run >= DAMAGE_FULL_RUN) {
		phase = tracker->full_run % DAMAGE_FULL_EVERY;
		if (phase + 2UL < DAMAGE_FULL_EVERY)
			tracker->listed = 0;
	}

	/* Succeeded: whether to list it. */
	return tracker->listed;
}

/*
 * Adds the next thing of the frame's list, in painting order.
 */
void
paint_damage_add(
	struct paint_damage_tracker *tracker,
	const struct paint_damage_element *element)
{
	int status;

	/* A list that already cannot be compared takes no more. */
	if (tracker->overflow || tracker->failed)
		return;
	if (tracker->current.count >= PAINT_DAMAGE_ELEMENTS_MAX) {
		tracker->overflow = 1;
		return;
	}

	/* The thing, at the list's end. */
	status = wb_vector_push(&tracker->current, element);
	if (status != 0)
		tracker->failed = 1;
}

/*
 * Tells the damage of the frame started last against the frame submitted
 * before it.
 */
void
paint_damage_finish(
	struct paint_damage_tracker *tracker,
	struct paint_damage *damage)
{
	int reason;

	/* The whole target when the two cannot be compared, else what differs. */
	memset(damage, 0, sizeof(*damage));
	reason = damage_reason(tracker);
	if (reason == PAINT_DAMAGE_PART) {
		damage_compare(tracker, damage);
	} else {
		damage->full = 1;
		damage->reason = reason;
	}

	/* The run of whole frames, which spaces out the lists of the next ones. */
	if (damage->full)
		tracker->full_run++;
	else
		tracker->full_run = 0UL;
	tracker->pending = 1;
}

/*
 * Takes note of how the frame finished last ended: submitted (1), it is the
 * one the next frame is compared with; else no frame is (the history is
 * discarded, as what the target shows is not known).
 */
void
paint_damage_submitted(
	struct paint_damage_tracker *tracker,
	int submitted)
{
	struct wb_vector list;

	/* No frame waits to be told of. */
	if (!tracker->pending)
		return;
	tracker->pending = 0;

	/* A frame that did not run leaves nothing to compare with. */
	if (submitted <= 0) {
		tracker->has_last = 0;
		tracker->has_previous = 0;
		return;
	}

	/* Its state, and its list when a whole one was made, take the previous frame's place. */
	tracker->last = tracker->state;
	tracker->has_last = 1;
	tracker->has_previous = 0;
	if (!tracker->listed || tracker->overflow || tracker->failed)
		return;
	list = tracker->previous;
	tracker->previous = tracker->current;
	tracker->current = list;
	tracker->has_previous = 1;
}

/*
 * Lists the things the renderer's staged frame draws: each instance of a
 * range, an image or a video's hole, and each composition of a picture.
 */
void
paint_damage_list(
	const struct paint_gpu *gpu,
	struct paint_damage_tracker *tracker)
{
	const struct paint_gpu_command *command;
	const struct paint_gpu_job *job;
	struct paint_damage_element element;
	uint32_t kind;
	uint64_t hash;
	size_t index;
	int named;
	int edge;

	/* Each command of the page's drawing, in order. */
	for (index = 0; index < gpu->commands.count; index++) {
		command = wb_vector_at(&gpu->commands, index);
		if (command->kind != GPU_COMMAND_LAYER && command->kind != GPU_COMMAND_BACKDROP && command->kind != GPU_COMMAND_BLEND) {
			damage_list_instances(gpu, tracker, command);
			continue;
		}

		/* A composition: what makes its picture and where it is composed, within its scissor. */
		job = wb_vector_at(&gpu->jobs, command->first);
		kind = GPU_COMMAND_LAYER;
		hash = layer_key_mix(DAMAGE_HASH_SEED, &kind, sizeof(kind));
		named = paint_damage_job_hash(gpu, job, &hash);
		memset(&element, 0, sizeof(element));
		element.hash = hash;
		element.shape = hash;
		element.unnamed = !named;
		for (edge = 0; edge < 4; edge++)
			element.box[edge] = job->scissor[edge];
		paint_damage_add(tracker, &element);
	}
}

/*
 * Adds to a hash what makes a composition of a picture and where it is put.
 * Returns 0, leaving the hash as it was, when the picture is not one that is
 * kept (what it shows cannot then be named).
 */
int
paint_damage_job_hash(
	const struct paint_gpu *gpu,
	const struct paint_gpu_job *job,
	uint64_t *hash)
{
	const struct paint_gpu_layer *picture;
	uint32_t picture_tag;
	uint64_t mixed;

	/* A picture that is not kept cannot be named. */
	picture = wb_vector_at(&gpu->layers->table, job->layer);
	if (picture->temp || picture->key == 0U || picture->discard)
		return 0;

	/* A picture and a backdrop's picture compose the same way, so a backdrop that is kept now is not told from one that was not. */
	picture_tag = 0x50494354U;
	mixed = *hash;
	mixed = layer_key_mix(mixed, &picture_tag, sizeof(picture_tag));
	mixed = layer_key_mix(mixed, &picture->key, sizeof(picture->key));
	mixed = layer_key_mix(mixed, &picture->picture_width, sizeof(picture->picture_width));
	mixed = layer_key_mix(mixed, &picture->picture_height, sizeof(picture->picture_height));
	mixed = layer_key_mix(mixed, &job->origin_x, sizeof(job->origin_x));
	mixed = layer_key_mix(mixed, &job->origin_y, sizeof(job->origin_y));
	mixed = layer_key_mix(mixed, &job->width, sizeof(job->width));
	mixed = layer_key_mix(mixed, &job->height, sizeof(job->height));
	mixed = layer_key_mix(mixed, job->map, sizeof(job->map));
	mixed = layer_key_mix(mixed, &job->map_x, sizeof(job->map_x));
	mixed = layer_key_mix(mixed, &job->map_y, sizeof(job->map_y));
	mixed = layer_key_mix(mixed, job->scissor, sizeof(job->scissor));
	mixed = layer_key_mix(mixed, job->clip, sizeof(job->clip));
	mixed = layer_key_mix(mixed, job->edges, sizeof(job->edges));
	mixed = layer_key_mix(mixed, job->radius_x, sizeof(job->radius_x));
	mixed = layer_key_mix(mixed, job->radius_y, sizeof(job->radius_y));
	mixed = layer_key_mix(mixed, &job->functions, sizeof(job->functions));

	/* The values of its filters are in the uniform block. */
	if (job->functions > 0)
		mixed = layer_key_mix(mixed, gpu->layers->uniform_map + job->block / sizeof(float), (size_t)job->functions * LAYER_FUNCTION_FLOATS * sizeof(float));
	mixed = layer_key_mix(mixed, &job->fade, sizeof(job->fade));
	mixed = layer_key_mix(mixed, &job->backdrop, sizeof(job->backdrop));
	mixed = layer_key_mix(mixed, &job->blend, sizeof(job->blend));

	/* A backdrop's composition adds the part it covers, its opacity and its shape. */
	if (job->backdrop) {
		mixed = layer_key_mix(mixed, &job->part_x, sizeof(job->part_x));
		mixed = layer_key_mix(mixed, &job->part_y, sizeof(job->part_y));
		mixed = layer_key_mix(mixed, &job->opacity, sizeof(job->opacity));
		mixed = layer_key_mix(mixed, job->shape, sizeof(job->shape));
		mixed = layer_key_mix(mixed, job->shape_x, sizeof(job->shape_x));
		mixed = layer_key_mix(mixed, job->shape_y, sizeof(job->shape_y));
	}

	/* Succeeded: the composition is in the hash. */
	*hash = mixed;
	return 1;
}

/* Lists the instances of a command that draws them (a range, an image or a video's hole). */
static void
damage_list_instances(
	const struct paint_gpu *gpu,
	struct paint_damage_tracker *tracker,
	const struct paint_gpu_command *command)
{
	const struct gpu_instance *instance;
	struct paint_damage_element element;
	uint32_t kind;
	uint64_t seed;
	size_t at;

	/* The command's kind starts every one's hash. */
	kind = (uint32_t)command->kind;
	seed = layer_key_mix(DAMAGE_HASH_SEED, &kind, sizeof(kind));

	/* Each instance: its values say its pixels (the atlas holds them while its generation stays), within its quad. */
	for (at = command->first; at < command->first + command->count; at++) {
		instance = wb_vector_at(&gpu->staged, at);
		memset(&element, 0, sizeof(element));
		element.hash = layer_key_mix_words(seed, instance, sizeof(*instance));
		element.shape = element.hash;
		element.box[0] = damage_pixel(floorf(instance->rect[0]));
		element.box[1] = damage_pixel(floorf(instance->rect[1]));
		element.box[2] = damage_pixel(ceilf(instance->rect[2]));
		element.box[3] = damage_pixel(ceilf(instance->rect[3]));

		/* An image of a texture of its own also has the texture's serial, and where its pixels changed. */
		if (command->kind == GPU_COMMAND_IMAGE)
			damage_image_element(gpu, command, instance, &element);
		paint_damage_add(tracker, &element);
	}
}

/*
 * Adds a texture's serial to an image's element, and, when the texture says
 * where its pixels changed, that part of the target: the pixels whose
 * bilinear samples reach a changed texel (the texels read around the place
 * of a pixel's centre, at the instance's texels to a pixel).
 */
static void
damage_image_element(
	const struct paint_gpu *gpu,
	const struct paint_gpu_command *command,
	const struct gpu_instance *instance,
	struct paint_damage_element *element)
{
	const struct paint_gpu_texture *texture;
	float low;
	float high;
	int axis;
	int box;

	/* The serial names the pixels. */
	texture = wb_vector_at(&gpu->textures->table, command->texture);
	element->hash = layer_key_mix(element->shape, &texture->serial, sizeof(texture->serial));

	/* An image drawn as one that cannot be mapped back is only its whole box. */
	if (instance->atlas[2] != GPU_KIND_IMAGE || instance->source[2] <= 0.0f || instance->source[3] <= 0.0f)
		return;
	element->lineage = texture->lineage;
	element->serial = texture->serial;
	element->changed_since = texture->changed_since;

	/* Nowhere changed: an empty box. */
	if (texture->changed[2] <= texture->changed[0] || texture->changed[3] <= texture->changed[1])
		return;

	/* The changed texels, a texel wider on each side, mapped to the pixels and cut to the image's box. */
	for (axis = 0; axis < 2; axis++) {
		low = instance->source[axis] + ((float)texture->changed[axis] - instance->atlas[axis] - 1.0f) / instance->source[axis + 2];
		high = instance->source[axis] + ((float)texture->changed[axis + 2] - instance->atlas[axis] + 1.0f) / instance->source[axis + 2];
		box = damage_pixel(floorf(low));
		element->changed[axis] = box > element->box[axis] ? box : element->box[axis];
		box = damage_pixel(ceilf(high));
		element->changed[axis + 2] = box < element->box[axis + 2] ? box : element->box[axis + 2];
	}
}

/* A pixel coordinate as an integer, held to a range no target passes. */
static int
damage_pixel(
	float value)
{
	/* A value beyond the range, or one that is not a number, is held to it. */
	if (!(value > -DAMAGE_PIXEL_MAX))
		return (int)-DAMAGE_PIXEL_MAX;
	if (value > DAMAGE_PIXEL_MAX)
		return (int)DAMAGE_PIXEL_MAX;

	/* Succeeded: the whole value. */
	return (int)value;
}

/* Why the current frame cannot be compared with the one submitted before it, or PAINT_DAMAGE_PART when it can. */
static int
damage_reason(
	const struct paint_damage_tracker *tracker)
{
	const struct paint_damage_state *state;
	const struct paint_damage_state *last;
	unsigned long phase;

	/* The two frames' states. */
	state = &tracker->state;
	last = &tracker->last;

	/* What stops the list itself. */
	if (tracker->overflow)
		return PAINT_DAMAGE_MANY;
	if (tracker->failed)
		return PAINT_DAMAGE_MEMORY;

	/* What the frame or the change from the last one stops. */
	if (!tracker->has_last)
		return PAINT_DAMAGE_FIRST;
	if (state->turned)
		return PAINT_DAMAGE_TURNED;
	if (state->split)
		return PAINT_DAMAGE_SPLIT;
	if (state->video || last->video)
		return PAINT_DAMAGE_VIDEO;
	if (state->dropped)
		return PAINT_DAMAGE_DROPPED;
	if (state->width != last->width || state->height != last->height)
		return PAINT_DAMAGE_SIZE;
	if (state->atlas_generation != last->atlas_generation)
		return PAINT_DAMAGE_ATLAS;
	if (state->canvas != last->canvas)
		return PAINT_DAMAGE_CANVAS;
	if (state->scroll_y != last->scroll_y || state->pin_scroll != last->pin_scroll)
		return PAINT_DAMAGE_SCROLL;
	if (state->roll_y != last->roll_y || state->roll_set != last->roll_set)
		return PAINT_DAMAGE_SCROLL;

	/* A list that was not made, or a run of whole frames whose turn to compare this is not. */
	if (!tracker->listed || !tracker->has_previous)
		return PAINT_DAMAGE_SKIPPED;
	if (tracker->full_run >= DAMAGE_FULL_RUN) {
		phase = tracker->full_run % DAMAGE_FULL_EVERY;
		if (phase + 1UL != DAMAGE_FULL_EVERY)
			return PAINT_DAMAGE_SKIPPED;
	}

	/* Succeeded: the two lists can be compared. */
	return PAINT_DAMAGE_PART;
}

/*
 * Compares the previous frame's list with the current one: the things common
 * to the two, in order, are found by their common start and end and, between
 * them, by looking a bounded way ahead for where they meet again; every other
 * thing of either puts its box into the damage.
 */
static void
damage_compare(
	const struct paint_damage_tracker *tracker,
	struct paint_damage *damage)
{
	const struct paint_damage_element *old;
	const struct paint_damage_element *new;
	const struct paint_damage_element *ahead;
	size_t old_end;
	size_t new_end;
	size_t at_old;
	size_t at_new;
	size_t step;
	size_t deleted;
	size_t inserted;
	int width;
	int height;
	int same;
	int patches;

	/* The target's size, which cuts the boxes, and the lists' lengths. */
	width = tracker->state.width;
	height = tracker->state.height;
	old_end = tracker->previous.count;
	new_end = tracker->current.count;

	/* The common start. */
	at_old = 0;
	while (at_old < old_end && at_old < new_end) {
		old = wb_vector_at(&tracker->previous, at_old);
		new = wb_vector_at(&tracker->current, at_old);
		same = damage_same(old, new);
		if (!same)
			break;
		at_old++;
	}
	at_new = at_old;

	/* The common end. */
	while (old_end > at_old && new_end > at_new) {
		old = wb_vector_at(&tracker->previous, old_end - 1U);
		new = wb_vector_at(&tracker->current, new_end - 1U);
		same = damage_same(old, new);
		if (!same)
			break;
		old_end--;
		new_end--;
	}

	/* Between them, thing by thing. */
	while (at_old < old_end && at_new < new_end) {
		old = wb_vector_at(&tracker->previous, at_old);
		new = wb_vector_at(&tracker->current, at_new);
		same = damage_same(old, new);
		if (same) {
			at_old++;
			at_new++;
			continue;
		}

		/* The same picture drawn again with some of its pixels changed: only those. */
		patches = damage_patches(old, new);
		if (patches) {
			damage_box(damage, new->changed, width, height);
			at_old++;
			at_new++;
			continue;
		}

		/* The nearest place where one list meets the other again: things taken out of the old one, or put into the new one. */
		deleted = 0;
		inserted = 0;
		for (step = 1U; step <= DAMAGE_AHEAD && deleted == 0 && inserted == 0; step++) {
			if (at_old + step < old_end) {
				ahead = wb_vector_at(&tracker->previous, at_old + step);
				same = damage_same(ahead, new);
				if (same)
					deleted = step;
			}
			if (deleted == 0 && at_new + step < new_end) {
				ahead = wb_vector_at(&tracker->current, at_new + step);
				same = damage_same(old, ahead);
				if (same)
					inserted = step;
			}
		}

		/* Without such a place, one of each differs. */
		if (deleted == 0 && inserted == 0) {
			deleted = 1;
			inserted = 1;
		}
		damage_boxes(damage, &tracker->previous, at_old, at_old + deleted, width, height);
		damage_boxes(damage, &tracker->current, at_new, at_new + inserted, width, height);
		at_old += deleted;
		at_new += inserted;
	}

	/* What one list has left over. */
	damage_boxes(damage, &tracker->previous, at_old, old_end, width, height);
	damage_boxes(damage, &tracker->current, at_new, new_end, width, height);
}

/* Tells whether two things are the same: named, of one hash and one box. */
static int
damage_same(
	const struct paint_damage_element *first,
	const struct paint_damage_element *second)
{
	int boxes;

	/* A thing that cannot be named is the same as none. */
	if (first->unnamed || second->unnamed)
		return 0;
	if (first->hash != second->hash)
		return 0;

	/* Succeeded: whether they are in the same place. */
	boxes = damage_boxes_equal(first->box, second->box);
	return boxes;
}

/*
 * Tells whether a new thing is an old one's picture drawn again, whose pixels
 * differ only in its changed box: the same but for the serial, of the same
 * lineage, and the changes counted from a serial the old one was not past.
 */
static int
damage_patches(
	const struct paint_damage_element *old,
	const struct paint_damage_element *new)
{
	int boxes;

	/* Both named, of one lineage that tells its changes, drawn the same way. */
	if (old->unnamed || new->unnamed || new->lineage == 0U)
		return 0;
	if (old->lineage != new->lineage || old->shape != new->shape)
		return 0;

	/* The changes are since a serial the old one has or passed, and the new one is later. */
	if (new->changed_since == 0U || old->serial < new->changed_since || old->serial >= new->serial)
		return 0;

	/* Succeeded: whether they are in the same place. */
	boxes = damage_boxes_equal(old->box, new->box);
	return boxes;
}

/* Tells whether two boxes are the same. */
static int
damage_boxes_equal(
	const int *first,
	const int *second)
{
	int edge;

	/* Each of the four edges. */
	for (edge = 0; edge < 4; edge++) {
		if (first[edge] != second[edge])
			return 0;
	}

	/* Succeeded: they are the same. */
	return 1;
}

/* Puts the boxes of a list's things from one index to another (not included) into the damage. */
static void
damage_boxes(
	struct paint_damage *damage,
	const struct wb_vector *list,
	size_t from,
	size_t to,
	int width,
	int height)
{
	const struct paint_damage_element *element;
	size_t at;

	/* Each thing's box. */
	for (at = from; at < to; at++) {
		element = wb_vector_at(list, at);
		damage_box(damage, element->box, width, height);
	}
}

/* Puts a box, cut to the target, into the damage's rectangles. */
static void
damage_box(
	struct paint_damage *damage,
	const int *box,
	int width,
	int height)
{
	int cut[4];
	int index;
	int kept;
	int inside;

	/* The box inside the target; an empty one changes nothing. */
	cut[0] = box[0] > 0 ? box[0] : 0;
	cut[1] = box[1] > 0 ? box[1] : 0;
	cut[2] = box[2] < width ? box[2] : width;
	cut[3] = box[3] < height ? box[3] : height;
	if (cut[2] <= cut[0] || cut[3] <= cut[1])
		return;

	/* A box a rectangle already holds adds nothing. */
	for (index = 0; index < damage->count; index++) {
		inside = damage_contains(damage->rects[index], cut);
		if (inside)
			return;
	}

	/* The rectangles the box holds go. */
	kept = 0;
	for (index = 0; index < damage->count; index++) {
		inside = damage_contains(cut, damage->rects[index]);
		if (inside)
			continue;
		memmove(damage->rects[kept], damage->rects[index], sizeof(damage->rects[kept]));
		kept++;
	}
	damage->count = kept;

	/* A free rectangle takes it; else the pair that costs least is joined. */
	if (damage->count < PAINT_DAMAGE_RECTS) {
		memcpy(damage->rects[damage->count], cut, sizeof(cut));
		damage->count++;
		return;
	}
	damage_merge(damage, cut);
}

/* Tells whether a box holds another whole. */
static int
damage_contains(
	const int *outer,
	const int *inner)
{
	/* Each edge of the inner one inside the outer one. */
	if (inner[0] < outer[0] || inner[1] < outer[1])
		return 0;
	if (inner[2] > outer[2] || inner[3] > outer[3])
		return 0;

	/* Succeeded: it is inside. */
	return 1;
}

/* The pixels of a box. */
static int64_t
damage_area(
	const int *box)
{
	return (int64_t)(box[2] - box[0]) * (int64_t)(box[3] - box[1]);
}

/* Grows a box to hold another. */
static void
damage_join(
	int *into,
	const int *other)
{
	/* Each edge to the outer of the two. */
	if (other[0] < into[0])
		into[0] = other[0];
	if (other[1] < into[1])
		into[1] = other[1];
	if (other[2] > into[2])
		into[2] = other[2];
	if (other[3] > into[3])
		into[3] = other[3];
}

/* Fits a box into full rectangles: of the rectangles and the box, the two whose join adds the fewest pixels become one. */
static void
damage_merge(
	struct paint_damage *damage,
	const int *box)
{
	int all[PAINT_DAMAGE_RECTS + 1][4];
	int joined[4];
	int64_t added;
	int64_t least;
	int64_t area_first;
	int64_t area_second;
	int first;
	int second;
	int best_first;
	int best_second;
	int index;
	int kept;

	/* The candidates. */
	memcpy(all, damage->rects, sizeof(damage->rects));
	memcpy(all[PAINT_DAMAGE_RECTS], box, sizeof(all[PAINT_DAMAGE_RECTS]));

	/* The pair whose join adds the least. */
	least = INT64_MAX;
	best_first = 0;
	best_second = 1;
	for (first = 0; first <= PAINT_DAMAGE_RECTS; first++) {
		for (second = first + 1; second <= PAINT_DAMAGE_RECTS; second++) {
			memcpy(joined, all[first], sizeof(joined));
			damage_join(joined, all[second]);
			added = damage_area(joined);
			area_first = damage_area(all[first]);
			area_second = damage_area(all[second]);
			added -= area_first + area_second;
			if (added < least) {
				least = added;
				best_first = first;
				best_second = second;
			}
		}
	}

	/* The two become one, and the rectangles are the rest. */
	damage_join(all[best_first], all[best_second]);
	kept = 0;
	for (index = 0; index <= PAINT_DAMAGE_RECTS; index++) {
		if (index == best_second)
			continue;
		memcpy(damage->rects[kept], all[index], sizeof(all[index]));
		kept++;
	}
	damage->count = kept;
}
