/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A scene (paint/paint.h): a display list taken from the page that built
 * it, made to point at nothing the page may change or free afterwards, so
 * that a drawing thread can draw it while the page goes on.
 *
 * The list's own arena (its glyphs, its gradients, its filters) comes with
 * it, and the documents of its frames stay held by it.  What its items
 * point at outside it is held or copied: each image the page keeps becomes
 * a copy of the bitmap's record in the list's arena, over the same pixels,
 * which the scene holds (img_hold_retain); and the font files of the text
 * system it was built with are held face by face, so that the drawing
 * thread opens faces of its own on the same bytes.
 */

#include "paint/paint.h"
#include "paint/layer-filter.h"
#include "base/base.h"
#include "base/stats.h"
#include "canvas/canvas-log.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The fewest slots of the table that tells the images of a list apart while a scene is made. */
#define SCENE_IMAGES_MIN	16U

/* The scenes made of others whose changes are kept (a room of a scene before them is written whole). */
#define SCENE_STEPS		8U

/* How long the rooms for the next scenes are kept after the last one was made, in milliseconds. */
#define SCENE_SPARE_KEEP_MS	2000

/*
 * One image of the list while its scene is made: the bitmap the page keeps
 * (the key) and the scene's copy of its record.
 */
struct scene_image {
	const struct img_bitmap *bitmap;
	struct img_bitmap *copy;
	/*
	 * Whether the items that show the record are live: in a renewal, whether they stay live (the picture may still
	 * change); while a scene is made of a list, whether only live items show it, and the hold on its pixels.
	 */
	int live;
	struct img_hold *hold;
};

/*
 * The record of a picture that stopped waiting for its pixels while a
 * list's scenes were renewed, with its pixels held: the scenes renewed
 * since point at it, each holding it (refs, changed atomically: a scene is
 * let go on the drawing thread too).
 */
struct paint_scene_picture {
	unsigned refs;
	struct img_bitmap bitmap;
	struct img_hold *hold;
};

/*
 * What a scene made of another changed in its items: the numbers of the
 * two (paint_scene.state) and the items (struct paint_edit), those of
 * every other index being the same in both.
 */
struct scene_step {
	uint64_t state;
	uint64_t prior;
	struct wb_vector edits;
};

/*
 * What the last scenes that lead back to a scene made of a list changed,
 * kept by that scene: the room of one of them no one draws any longer
 * becomes the next one's by writing what changed since.  It is used only
 * by the thread that makes the scenes.
 */
struct paint_scene_history {
	/* The number the next scene is given. */
	uint64_t next;
	/* When the last scene was made (wb_stats_now_us; 0: the rooms kept since went). */
	int64_t made_us;
	/* The place in steps of the next one noted, over the oldest. */
	size_t at;
	struct scene_step steps[SCENE_STEPS];
};

/* The lineage the next scene made of a list is given (0 is none). */
static uint64_t scene_next_lineage = 1U;

/* The deepest frames committed apart inside one another a drawing resolves. */
#define SCENE_FRAME_DEPTH	8

/* The items a run of a list takes before it ends where the clips and groups are as at its start, and the groups deep inside one another it follows. */
#define SCENE_SPAN_ITEMS	64U
#define SCENE_SPAN_DEPTH	16

static int scene_images(struct paint_scene *scene, size_t first, size_t end, int grouped);
static int scene_damage_reframed(const struct paint_scene *drawn, const struct paint_scene *scene, const struct paint_scroll *scroll, int width, int height, struct paint_clip *damage);
static int scene_damage_part(const struct paint_scene *scene, const struct paint_scroll *scroll, int left, int top, int right, int bottom, struct paint_clip *damage);
static int scene_items_apart(const struct paint_item *items, size_t count);
static int scene_live_moved(const struct paint_scene_live *live, const struct paint_item *item);
static int scene_live_keep(struct paint_scene *scene, const struct paint_scene *old, size_t *next, size_t end, size_t old_at, size_t new_at);
static void scene_items_copy(struct wb_vector *items, const struct wb_vector *from, size_t first, size_t end);
static struct paint_scene *scene_first(const struct paint_scene *scene);
static int scene_room(struct paint_scene *scene, size_t count);
static int scene_items_take(struct paint_scene *scene, const struct paint_scene *old, int slots, size_t *written);
static int scene_items_follow(struct paint_scene *scene, const struct paint_scene *old, int slots, size_t *written);
static const struct scene_step *scene_step_find(const struct paint_scene_history *history, uint64_t state);
static int scene_step_note(struct paint_scene *scene, const struct paint_scene *old, struct wb_vector *edits);
static void scene_history_release(struct paint_scene_history *history);
static void scene_spares_release(struct paint_scene *first);
static void scene_sheet_release(struct paint_sheet *sheet);
static void scene_spans(struct paint_list *list);
static int scene_spans_follow(struct paint_list *list, const struct paint_list *old, const struct wb_vector *edits);
static size_t scene_span_at(const struct paint_list *list, size_t index);
static void scene_span_rows(const struct paint_list *list, struct paint_span *span);
static int scene_span_push(struct wb_vector *runs, struct paint_span *span);
static int scene_clip_far(const struct paint_list *list, size_t index);
static inline int scene_reach(const struct paint_item *item, int64_t *top, int64_t *bottom);
static void scene_pictures_release(struct paint_scene *scene);
static int scene_pictures_take(struct paint_scene *scene, const struct paint_scene *old);
static void scene_regions_release(struct paint_scene *scene);
static int scene_regions_take(struct paint_scene *scene, const struct paint_scene *old, const struct wb_vector *painted);
static int scene_region_covered(const struct paint_region *region, const struct wb_vector *painted);
static int scene_regions_put(struct paint_scene *scene, const struct paint_list *root, size_t first, struct wb_vector *edits);
static size_t scene_region_place(const struct paint_list *list, const struct paint_list *root, size_t at);
static int scene_live_keep_regions(struct paint_scene *scene, const struct paint_scene *old, size_t *next, const struct wb_vector *painted,
    size_t *region_index, size_t limit, size_t old_at, size_t new_at);
static void scene_damage_add(const struct paint_item *item, layout_unit scroll_y, int width, int height, int *left, int *top, int *right, int *bottom);
static void scene_damage_picture(const struct paint_item *item, const struct img_bitmap *before, layout_unit scroll_y, int width, int height, int *left,
    int *top, int *right, int *bottom);
static int scene_damage_meets(const struct paint_item *item, layout_unit scroll_y, int left, int top, int right, int bottom);
static int scene_resolve(const struct paint_list *list, paint_frame_lookup lookup, void *context, struct paint_drawing *drawing,
    const int *faces, layout_unit dx, layout_unit dy, unsigned depth, uint32_t pin, int frame_ok);
static int scene_face(struct paint_drawing *drawing, const struct paint_scene *scene, int face);
static int scene_resolve_held(const struct paint_item *held, paint_frame_lookup lookup, void *context, struct paint_drawing *drawing, unsigned depth);
static struct scene_image *scene_slot(struct scene_image *table, size_t capacity, const struct img_bitmap *bitmap);
static void scene_put(struct paint_scene *scene);
static void scene_holds_release(struct wb_vector *holds);
static size_t scene_item_drawn(const struct paint_list *list, size_t index);
static void scene_item_placed(const struct paint_list *list, struct paint_item *item, layout_unit scroll_y);
static int scene_group_grown(const struct paint_list *list, size_t start, const struct paint_item *group, const struct paint_item *whole);
static int scene_item_repainted(const struct paint_scene *scene, size_t index);

/*
 * Makes a scene of a list: the list's contents are taken (it is left empty
 * and ready for the next one), its images are held and copied, and the
 * font files of the text system are held (text NULL: none, for a list
 * without text).  Reports 0, or ENOMEM (the list is then released).
 */
int
paint_scene_make(
	struct paint_list *list,
	const struct text_system *text,
	struct paint_scene **out)
{
	struct paint_scene *scene;
	int face;
	int error;

	/* The scene, with the list's contents. */
	*out = NULL;
	scene = calloc(1, sizeof(*scene));
	if (scene == NULL) {
		paint_release(list);
		paint_list_init(list);
		return ENOMEM;
	}
	scene->refs = 1U;
	scene->users = 1U;
	scene->list = *list;
	scene->state = 1U;
	paint_list_init(list);

	/* Whether items were added after those built, which is asked once the items may be gone. */
	if (scene->list.cuts != NULL)
		scene->list.cuts->tail = scene->list.items.count > scene->list.cuts->built;
	wb_vector_init(&scene->holds, sizeof(struct img_hold *));
	wb_vector_init(&scene->live_holds, sizeof(struct img_hold *));
	wb_vector_init(&scene->live, sizeof(struct paint_scene_live));
	wb_vector_init(&scene->pictures, sizeof(struct paint_scene_picture *));
	wb_vector_init(&scene->regions, sizeof(struct paint_region *));
	scene->renewable = 1;
	scene->partial = 1;

	/* The images its items draw, held and copied. */
	error = scene_images(scene, 0, scene->list.items.count, 0);
	if (error != 0) {
		paint_scene_release(scene);
		return error;
	}

	/* Only a scene that may be renewed is drawn again in part. */
	if (!scene->renewable)
		scene->partial = 0;

	/* The font files the glyphs are drawn from, face by face. */
	if (text != NULL) {
		for (face = 0; face < TEXT_FACES; face++)
			scene->faces[face] = text_face_bytes(text, face);
		for (face = 0; face < TEXT_FACES; face++)
			text_face_adjust(text, face, &scene->adjust[face]);
	}

	/* The runs of its items a drawing may pass over (none without memory: every item is walked). */
	scene_spans(&scene->list);

	/* A lineage of its own when it may be renewed (no videos), which the scenes renewed from it share, and its live items. */
	if (scene->renewable)
		scene->list.lineage = portable_atomic_fetch_add(&scene_next_lineage, 1U, PORTABLE_RELAXED);
	scene->list.live = scene->live.items;
	scene->list.live_count = scene->live.count;

	/* Succeeded: the scene points at nothing the page changes. */
	*out = scene;
	return 0;
}

/* Holds a scene once more, from any thread. */
void
paint_scene_retain(
	struct paint_scene *scene)
{
	/* One user more, and one hold more. */
	portable_atomic_fetch_add(&scene->users, 1U, PORTABLE_RELAXED);
	portable_atomic_fetch_add(&scene->refs, 1U, PORTABLE_RELAXED);
}

/*
 * Lets go of a hold on a scene, from any thread (NULL is nothing).  When
 * no one draws or keeps it any longer, its items and the pixels of its
 * live images go even while scenes made of it still share its arena, frames
 * and pins (theirs are their own), the room of the items to the next scene
 * made (paint_scene.spares); the last hold frees it.
 */
void
paint_scene_release(
	struct paint_scene *scene)
{
	struct paint_sheet *sheet;
	struct paint_scene *first;
	int64_t started;
	size_t bytes;
	size_t index;
	unsigned users;

	/* Nothing held. */
	if (scene == NULL)
		return;

	/*
	 * The last user: the items, the bytes counted for them, and the pixels only its live images show.  The room of
	 * the items of a scene made of another is kept for the next ones (still counted), in place of the oldest kept;
	 * that of a scene that could not be made goes.
	 */
	users = portable_atomic_sub_fetch(&scene->users, 1U, PORTABLE_ACQ_REL);
	if (users == 0U) {
		bytes = scene->list.items.capacity * scene->list.items.item_size;
		if (bytes > scene->list.stats_bytes)
			bytes = scene->list.stats_bytes;
		scene->list.stats_bytes -= bytes;
		sheet = scene->sheet;
		if (sheet != NULL) {
			sheet->count = scene->list.items.count;
			scene->sheet = NULL;
			wb_vector_init(&scene->list.items, sizeof(struct paint_item));
			if (scene->state != 0U) {
				sheet->state = scene->state;
				first = scene_first(scene);
				for (index = 0; index < PAINT_SCENE_SPARES && sheet != NULL; index++)
					sheet = portable_atomic_exchange(&first->spares[index], sheet, PORTABLE_ACQ_REL);
			}

			/* What went out of use is freed, which is timed for a scene made again. */
			started = wb_stats_now_us();
			scene_sheet_release(sheet);
			if (scene->reframed)
				wb_stats_add(WB_STAT_PAINT_REFRAME_FREE_US, wb_stats_now_us() - started);
		} else {
			wb_stats_memory_add(WB_MEMORY_LIST, -(int64_t)bytes);
			wb_vector_release(&scene->list.items);
		}
		scene_holds_release(&scene->live_holds);
	}

	/* The hold. */
	scene_put(scene);
}

/* Lets go of a hold on a scene, a user's or a renewed scene's; the last frees it. */
static void
scene_put(
	struct paint_scene *scene)
{
	unsigned refs;
	int face;

	/* Held by others still. */
	refs = portable_atomic_sub_fetch(&scene->refs, 1U, PORTABLE_ACQ_REL);
	if (refs != 0U)
		return;

	/* The pixels of its images. */
	scene_holds_release(&scene->holds);
	scene_holds_release(&scene->live_holds);
	wb_vector_release(&scene->live);
	scene_pictures_release(scene);
	scene_regions_release(scene);

	/* The font files. */
	for (face = 0; face < TEXT_FACES; face++)
		text_bytes_release(scene->faces[face]);

	/* The rooms kept for the next scenes, and what the last ones changed. */
	scene_spares_release(scene);
	scene_history_release(scene->history);

	/* The list, its frames' documents with it, and the scene it shares them with. */
	paint_release(&scene->list);
	if (scene->base != NULL)
		scene_put(scene->base);
	free(scene);
}

/* Lets go of the holds on pixels in a vector (struct img_hold *), which is left empty. */
static void
scene_holds_release(
	struct wb_vector *holds)
{
	size_t index;

	for (index = 0; index < holds->count; index++)
		img_hold_release(*(struct img_hold **)wb_vector_at(holds, index));
	wb_vector_release(holds);
}

/*
 * Makes a scene of the same items as old, a scene the page renews in place
 * of painting its list again when only the pixels of its canvases and
 * videos changed, or pictures got the pixels of the size they had: each
 * live image item takes the picture its record has now (held, one copy a
 * record), every other item is old's as it was.  A picture that stopped
 * waiting for its pixels goes into a record of the scene's pictures,
 * which the scenes renewed later share, and its items are live no longer.
 * The new scene holds the scene whose arena, frames and pins it shares.
 * Called on the thread of the page, whose records the live items were
 * copied from and which still stand (the layout the list was made of
 * stands).  Reports 0 (with
 * *out NULL when no picture changed since old took it: old stands as it
 * is), EAGAIN when old may not be renewed or a picture is no longer of the
 * shape the list has (the page paints its list again), or ENOMEM.
 */
int
paint_scene_renew(
	const struct paint_scene *old,
	const struct text_system *text,
	struct paint_scene **out)
{
	const struct paint_scene_live *live;
	const struct img_bitmap *source;
	const struct img_bitmap *shown;
	struct paint_scene *scene;
	struct scene_image *table;
	struct scene_image *slot;
	struct paint_item *item;
	struct img_bitmap *copy;
	struct img_hold *hold;
	struct paint_scene_picture *picture;
	struct wb_vector edits;
	size_t capacity;
	size_t written;
	size_t index;
	int changed;
	int face;
	int error;

	/* Only a scene without video holes, whose pictures keep their shape. */
	*out = NULL;
	if (!old->renewable)
		return EAGAIN;
	changed = 0;
	for (index = 0; index < old->live.count; index++) {
		live = wb_vector_at(&old->live, index);
		item = wb_vector_at(&old->list.items, live->index);
		source = live->source;
		shown = item->image;
		if (source->width != shown->width || source->height != shown->height || source->layer != shown->layer)
			return EAGAIN;
		/* A picture waiting for its pixels may get them (or stop waiting), as long as nothing the list was made of changed with them. */
		if (live->pending && (source->vector != shown->vector || source->no_ratio != shown->no_ratio || source->has_natural != shown->has_natural ||
		    source->natural_width != shown->natural_width || source->natural_height != shown->natural_height))
			return EAGAIN;
		if (!live->pending && (source->pixels == NULL) != (shown->pixels == NULL))
			return EAGAIN;
		if (source->serial != shown->serial || source->pixels != shown->pixels || source->waiting != shown->waiting)
			changed = 1;
	}

	/* No live picture changed (what changed is not in the list, such as a canvas it does not show): old stands. */
	if (!changed)
		return 0;

	/* The table of the records copied, at least twice as large as the live items, a power of two. */
	capacity = SCENE_IMAGES_MIN;
	while (capacity < old->live.count * 2U)
		capacity *= 2U;
	table = calloc(capacity, sizeof(*table));
	if (table == NULL)
		return ENOMEM;

	/* The scene: old's place, its items copied, sharing the root scene. */
	scene = calloc(1, sizeof(*scene));
	if (scene == NULL) {
		free(table);
		return ENOMEM;
	}
	scene->refs = 1U;
	scene->users = 1U;
	paint_list_init(&scene->list);
	wb_vector_init(&scene->holds, sizeof(struct img_hold *));
	wb_vector_init(&scene->live_holds, sizeof(struct img_hold *));
	wb_vector_init(&scene->live, sizeof(struct paint_scene_live));
	wb_vector_init(&scene->pictures, sizeof(struct paint_scene_picture *));
	wb_vector_init(&scene->regions, sizeof(struct paint_region *));
	scene->renewable = 1;
	scene->partial = old->partial;
	scene->step = old->step;
	scene->pictured = old->pictured;
	scene->backdrops = old->backdrops;
	scene->base = old->base != NULL && !old->reframed ? old->base : (struct paint_scene *)old;
	portable_atomic_fetch_add(&scene->base->refs, 1U, PORTABLE_RELAXED);
	scene->list.canvas_color = old->list.canvas_color;
	scene->list.width = old->list.width;
	scene->list.height = old->list.height;
	scene->list.canvas_own = old->list.canvas_own;
	scene->list.canvas_base = old->list.canvas_base;
	scene->list.pin_flags = old->list.pin_flags;
	scene->list.pins_apart = old->list.pins_apart;
	scene->list.pins = old->list.pins;
	scene->list.pin_count = old->list.pin_count;
	scene->list.roll = old->list.roll;
	scene->list.roll_flags = old->list.roll_flags;
	scene->list.roll_low = old->list.roll_low;
	scene->list.roll_high = old->list.roll_high;
	/* Where the frames are in the items, the same as old's (the scene shared holds the frames). */
	for (index = 0; index < old->list.slots.count; index++) {
		if (wb_vector_push(&scene->list.slots, wb_vector_at(&old->list.slots, index)) != 0) {
			free(table);
			paint_scene_release(scene);
			return ENOMEM;
		}
	}
	scene->list.spans = old->list.spans;
	scene->list.span_count = old->list.span_count;
	scene->list.lineage = old->list.lineage;
	scene->framed = old->framed;
	for (face = 0; face < TEXT_FACES; face++) {
		scene->faces[face] = text_face_bytes(text, face);
		text_face_adjust(text, face, &scene->adjust[face]);
	}

	/* The items: old's, in a room of the scene's own. */
	written = 0;
	error = scene_items_take(scene, old, 0, &written);
	if (error != 0) {
		free(table);
		paint_scene_release(scene);
		return error;
	}

	/* The pictures that stopped waiting before and the runs painted again, which old's items point at too. */
	error = scene_pictures_take(scene, old);
	if (error == 0)
		error = scene_regions_take(scene, old, NULL);

	/*
	 * Each live item: the record as the page has it now, held, copied once (the tiles of a background share it).  A
	 * picture that stopped waiting goes into a record of the scene's pictures, its items live no longer.
	 */
	wb_vector_init(&edits, sizeof(struct paint_edit));
	for (index = 0; index < old->live.count && error == 0; index++) {
		live = wb_vector_at(&old->live, index);
		item = wb_vector_at(&scene->list.items, live->index);
		error = paint_edit_add(&edits, live->index, live->index + 1U, 0);
		if (error != 0)
			break;
		slot = scene_slot(table, capacity, live->source);
		if (slot->bitmap != NULL) {
			item->image = slot->copy;
			if (slot->live)
				error = wb_vector_push(&scene->live, live);
			continue;
		}

		/* A canvas's record takes a frame of itself, which the scene holds. */
		error = canvas_present(live->source);
		if (error != 0)
			break;
		if (live->pending && !live->source->waiting) {
			picture = calloc(1, sizeof(*picture));
			if (picture == NULL) {
				error = ENOMEM;
				break;
			}
			picture->refs = 1U;
			error = wb_vector_push(&scene->pictures, &picture);
			if (error != 0) {
				free(picture);
				break;
			}
			picture->hold = img_hold_retain(live->source);
			picture->bitmap = *live->source;
			picture->bitmap.hold = NULL;
			picture->bitmap.record = NULL;
			slot->bitmap = live->source;
			slot->copy = &picture->bitmap;
			slot->live = 0;
			item->image = &picture->bitmap;
			continue;
		}
		copy = wb_arena_alloc(&scene->list.arena, sizeof(*copy));
		if (copy == NULL) {
			error = ENOMEM;
			break;
		}
		hold = img_hold_retain(live->source);
		if (hold != NULL) {
			error = wb_vector_push(&scene->holds, &hold);
			if (error != 0) {
				img_hold_release(hold);
				break;
			}
		}
		*copy = *live->source;
		copy->hold = NULL;
		copy->record = NULL;
		slot->bitmap = live->source;
		slot->copy = copy;
		slot->live = 1;
		item->image = copy;
		error = wb_vector_push(&scene->live, live);
	}
	free(table);

	/* What it changed, for the scenes made later in the room of one before it. */
	if (error == 0)
		error = scene_step_note(scene, old, &edits);
	wb_vector_release(&edits);
	if (error != 0) {
		paint_scene_release(scene);
		return error;
	}
	scene->list.live = scene->live.items;
	scene->list.live_count = scene->live.count;

	/* Succeeded: the scene points at nothing the page changes. */
	*out = scene;
	return 0;
}

/*
 * Finds the part of a picture of drawn that scene draws otherwise, scene
 * drawn at the same scroll into a target of a size: scene is drawn's or
 * one renewed from the same list (the same items), and differs from it
 * only in the pictures of its live images.  Reports 1 with the part
 * (empty when nothing differs), or 0 when scene must be drawn whole: another
 * list, a scene not drawn in part, other faces, a picture whose change shows
 * beyond its rectangle, or a backdrop over the part (which reads what is
 * drawn around it).
 */
int
paint_scene_damage(
	const struct paint_scene *drawn,
	const struct paint_scene *scene,
	const struct paint_scroll *scroll,
	int width,
	int height,
	struct paint_clip *damage)
{
	const struct paint_scene_live *live;
	const struct paint_item *before;
	const struct paint_item *item;
	layout_unit item_scroll;
	size_t index;
	int left;
	int top;
	int right;
	int bottom;
	int face;

	/* The same list, drawn in part, on the same faces. */
	if (!scene->partial || !drawn->partial)
		return 0;
	if (scene->reframed || (drawn->reframed && scene->base != drawn))
		return scene_damage_reframed(drawn, scene, scroll, width, height, damage);
	if ((drawn->base != NULL && !drawn->reframed ? drawn->base : drawn) != (scene->base != NULL ? scene->base : scene))
		return 0;
	if (drawn->list.items.count != scene->list.items.count || drawn->live.count < scene->live.count)
		return 0;
	for (face = 0; face < TEXT_FACES; face++) {
		if (drawn->faces[face] != scene->faces[face] || memcmp(&drawn->adjust[face], &scene->adjust[face], sizeof(scene->adjust[face])) != 0)
			return 0;
	}

	/*
	 * The rectangles of the live images whose picture changed, together: drawn's, whose live items are scene's and
	 * those whose pictures stopped waiting since.
	 */
	left = width;
	top = height;
	right = 0;
	bottom = 0;
	for (index = 0; index < drawn->live.count; index++) {
		live = wb_vector_at(&drawn->live, index);
		item = wb_vector_at(&scene->list.items, live->index);
		before = wb_vector_at(&drawn->list.items, live->index);
		if (item->image == before->image || (item->image->serial == before->image->serial && item->image->pixels == before->image->pixels))
			continue;
		if (live->spread)
			return 0;
		item_scroll = paint_item_scroll(scroll, item);
		scene_damage_picture(item, before->image, item_scroll, width, height, &left, &top, &right, &bottom);
	}

	return scene_damage_part(scene, scroll, left, top, right, bottom, damage);
}

/*
 * paint_scene_damage for scenes of a list and those made of it with their frames painted anew, one after another
 * (paint_scene_reframe, always of the view's latest scene, so that a step later is made of the scene of the step
 * before): the content boxes of the slots whose frames were painted anew since drawn, or 0 when one is in a group, or
 * when what is around the frames differs (the pictures of live items, or the maps of groups: the scene's pictured).
 */
static int
scene_damage_reframed(
	const struct paint_scene *drawn,
	const struct paint_scene *scene,
	const struct paint_scroll *scroll,
	int width,
	int height,
	struct paint_clip *damage)
{
	const struct paint_frame_slot *slot;
	struct paint_item box;
	size_t index;
	int left;
	int top;
	int right;
	int bottom;
	int face;

	/* scene made of drawn, or of a scene made of it, or the same: not a renewed one. */
	if (!scene->reframed || scene->base != (drawn->base != NULL ? drawn->base : drawn) || (drawn->base != NULL && !drawn->reframed) ||
	    drawn->step > scene->step || scene->pictured > drawn->step || drawn->list.slots.count != scene->list.slots.count)
		return 0;
	for (face = 0; face < TEXT_FACES; face++) {
		if (drawn->faces[face] != scene->faces[face] || memcmp(&drawn->adjust[face], &scene->adjust[face], sizeof(scene->adjust[face])) != 0)
			return 0;
	}

	/* The content boxes the frames painted since are clipped to, at their pin's scroll. */
	left = width;
	top = height;
	right = 0;
	bottom = 0;
	for (index = 0; index < scene->list.slots.count; index++) {
		slot = wb_vector_at(&scene->list.slots, index);
		if (slot->changed <= drawn->step)
			continue;
		if (slot->grouped)
			return 0;
		memset(&box, 0, sizeof(box));
		box.x = slot->x;
		box.y = slot->y;
		box.width = slot->width;
		box.height = slot->height;
		box.pin = slot->pin;
		scene_damage_add(&box, paint_item_scroll(scroll, &box), width, height, &left, &top, &right, &bottom);
	}
	return scene_damage_part(scene, scroll, left, top, right, bottom, damage);
}

/* Sets a part found of a scene, on whole pixels (none when it is empty); 0 when a backdrop or a group that blends over it reads what is drawn around it. */
static int
scene_damage_part(
	const struct paint_scene *scene,
	const struct paint_scroll *scroll,
	int left,
	int top,
	int right,
	int bottom,
	struct paint_clip *damage)
{
	const struct paint_item *item;
	size_t index;

	/* A backdrop, or a group that blends, over the part reads what is drawn around it. */
	if (left < right && top < bottom && scene->backdrops) {
		for (index = 0; index < scene->list.items.count; index++) {
			item = wb_vector_at(&scene->list.items, index);
			if ((item->kind == PAINT_BACKDROP || (item->kind == PAINT_GROUP && item->blend != 0)) && scene_damage_meets(item, paint_item_scroll(scroll, item), left, top, right, bottom))
				return 0;
		}
	}

	/* The part, on whole pixels (none when nothing changed). */
	memset(damage, 0, sizeof(*damage));
	if (left >= right || top >= bottom)
		return 1;
	damage->left = (float)left;
	damage->top = (float)top;
	damage->right = (float)right;
	damage->bottom = (float)bottom;
	damage->pixel_left = left;
	damage->pixel_top = top;
	damage->pixel_right = right;
	damage->pixel_bottom = bottom;
	return 1;
}

/* Grows a part by the pixels an item's rectangle touches, inside the target. */
static void
scene_damage_add(
	const struct paint_item *item,
	layout_unit scroll_y,
	int width,
	int height,
	int *left,
	int *top,
	int *right,
	int *bottom)
{
	float first_x;
	float first_y;
	float last_x;
	float last_y;

	/* The pixels the rectangle crosses, cut to the target. */
	first_x = floorf(layout_to_px(item->x));
	first_y = floorf(layout_to_px(item->y - scroll_y));
	last_x = ceilf(layout_to_px(item->x + item->width));
	last_y = ceilf(layout_to_px(item->y - scroll_y + item->height));
	if (first_x < 0.0f)
		first_x = 0.0f;
	if (first_y < 0.0f)
		first_y = 0.0f;
	if (last_x > (float)width)
		last_x = (float)width;
	if (last_y > (float)height)
		last_y = (float)height;
	if (first_x >= last_x || first_y >= last_y)
		return;

	/* The part grown by them. */
	if ((int)first_x < *left)
		*left = (int)first_x;
	if ((int)first_y < *top)
		*top = (int)first_y;
	if ((int)last_x > *right)
		*right = (int)last_x;
	if ((int)last_y > *bottom)
		*bottom = (int)last_y;
}

/*
 * Grows a part by the pixels of an image item that show the texels its
 * picture changed since before's picture (with a texel and a pixel more
 * around, for the filtering that mixes neighbours), or by all its pixels
 * when what changed since is not known.
 */
static void
scene_damage_picture(
	const struct paint_item *item,
	const struct img_bitmap *before,
	layout_unit scroll_y,
	int width,
	int height,
	int *left,
	int *top,
	int *right,
	int *bottom)
{
	const struct img_bitmap *image;
	float origin_x;
	float origin_y;
	float far_x;
	float far_y;
	float first_x;
	float first_y;
	float last_x;
	float last_y;
	int texel_x;
	int texel_y;
	int texel_width;
	int texel_height;
	int from_x;
	int from_y;
	int to_x;
	int to_y;

	/* The whole item, unless the picture tells what changed since a picture of its lineage at most as old as before's. */
	image = item->image;
	if (image->changed_since == 0U || image->lineage == 0U || image->lineage != before->lineage || before->serial < image->changed_since ||
	    image->width != before->width || image->height != before->height) {
		scene_damage_add(item, scroll_y, width, height, left, top, right, bottom);
		return;
	}

	/* The texels the item stretches over it, as software_image takes them. */
	texel_x = 0;
	texel_y = 0;
	texel_width = image->width;
	texel_height = image->height;
	if (paint_item_texels(item)) {
		texel_x = item->texel_x;
		texel_y = item->texel_y;
		texel_width = item->texel_width;
		texel_height = item->texel_height;
	}

	/* Those that changed, a texel more around, among them (none: nothing it shows changed). */
	from_x = image->changed[0] - 1 > texel_x ? image->changed[0] - 1 : texel_x;
	from_y = image->changed[1] - 1 > texel_y ? image->changed[1] - 1 : texel_y;
	to_x = image->changed[2] + 1 < texel_x + texel_width ? image->changed[2] + 1 : texel_x + texel_width;
	to_y = image->changed[3] + 1 < texel_y + texel_height ? image->changed[3] + 1 : texel_y + texel_height;
	if (from_x >= to_x || from_y >= to_y)
		return;

	/* The item's edges on whole pixels, as software_image puts them, and the pixels the texels fall on, a pixel more around. */
	origin_x = floorf(layout_to_px(item->x) + 0.5f);
	origin_y = floorf(layout_to_px(item->y - scroll_y) + 0.5f);
	far_x = floorf(layout_to_px(item->x + item->width) + 0.5f);
	far_y = floorf(layout_to_px(item->y - scroll_y + item->height) + 0.5f);
	if (far_x <= origin_x || far_y <= origin_y)
		return;
	first_x = floorf(origin_x + (float)(from_x - texel_x) * (far_x - origin_x) / (float)texel_width) - 1.0f;
	first_y = floorf(origin_y + (float)(from_y - texel_y) * (far_y - origin_y) / (float)texel_height) - 1.0f;
	last_x = ceilf(origin_x + (float)(to_x - texel_x) * (far_x - origin_x) / (float)texel_width) + 1.0f;
	last_y = ceilf(origin_y + (float)(to_y - texel_y) * (far_y - origin_y) / (float)texel_height) + 1.0f;

	/* Cut to the item's pixels and to the target. */
	if (first_x < origin_x)
		first_x = origin_x;
	if (first_y < origin_y)
		first_y = origin_y;
	if (last_x > far_x)
		last_x = far_x;
	if (last_y > far_y)
		last_y = far_y;
	if (first_x < 0.0f)
		first_x = 0.0f;
	if (first_y < 0.0f)
		first_y = 0.0f;
	if (last_x > (float)width)
		last_x = (float)width;
	if (last_y > (float)height)
		last_y = (float)height;
	if (first_x >= last_x || first_y >= last_y)
		return;

	/* The part grown by them. */
	if ((int)first_x < *left)
		*left = (int)first_x;
	if ((int)first_y < *top)
		*top = (int)first_y;
	if ((int)last_x > *right)
		*right = (int)last_x;
	if ((int)last_y > *bottom)
		*bottom = (int)last_y;
}

/* Tells whether an item's rectangle touches a part. */
static int
scene_damage_meets(
	const struct paint_item *item,
	layout_unit scroll_y,
	int left,
	int top,
	int right,
	int bottom)
{
	/* Apart on an axis, or not. */
	if (layout_to_px(item->x + item->width) <= (float)left || layout_to_px(item->x) >= (float)right)
		return 0;
	if (layout_to_px(item->y - scroll_y + item->height) <= (float)top || layout_to_px(item->y - scroll_y) >= (float)bottom)
		return 0;
	return 1;
}

/*
 * Makes a scene of old with other paintings of the frames painted into it, the maps of the groups of boxes whose
 * transforms alone changed since old was made (paint_list_remap; none when box_count is 0), and the runs of its list
 * painted again (paint_regions_make of paint_scene_root; none when regions is empty): frames holds, for each of old's
 * slots in order, the frame the page paints there now (the same as the slot's when it did not change).  The items of
 * each plain slot are made of its frame again (its pictures the new scene's own), those of the others are old's, and so
 * are all the items around them, which point into the scene made of the list (the new one holds it); then the runs
 * painted again take their places, and the new scene holds them and those of old it still uses.  Items painted
 * now of a box a pin moved since old's list was painted are taken back to the list's places (tree).  The scene
 * holds the frames itself, and copies of the records of old's live items elsewhere, as the page has them now (old may
 * be renewed or made again itself).  When every slot keeps as many items as it had, only the items that change are
 * written over those of a scene before old that no one draws any longer.  Called on the thread of the page, whose layout
 * the slots were painted of still stands.  Reports 0, EAGAIN when a frame that changed is not in a plain slot, or it or
 * the items it leaves show a frame committed apart or a video's layer, a view transition is shown, a map cannot be
 * given, a live picture is no longer of the shape the list has, or it would hold too many runs painted again (the page
 * paints its list again), or ENOMEM.
 */
int
paint_scene_reframe(
	const struct paint_scene *old,
	const struct text_system *text,
	struct paint_frame *const *frames,
	const struct layout_box *const *boxes,
	size_t box_count,
	const struct wb_vector *regions,
	const struct layout_tree *tree,
	struct paint_scene **out)
{
	const struct paint_frame_slot *slot;
	const struct paint_scene_live *live;
	const struct paint_scene *root;
	const struct paint_list *listed;
	struct paint_region *const *painted;
	struct paint_frame_slot *made_slot;
	struct paint_frame_slot made;
	struct paint_scene *scene;
	struct paint_frame *frame;
	size_t cursor;
	size_t index;
	size_t total;
	size_t next;
	size_t end;
	size_t region_index;
	size_t written;
	size_t count;
	struct wb_vector edits;
	int64_t started;
	int followed;
	int whole;
	int same;
	int face;
	int error;

	/* Only frames that changed in plain slots, nothing in them or in the frames' lists that a drawing resolves or a layer shows. */
	*out = NULL;
	if ((old->list.slots.count == 0 && box_count == 0 && regions->count == 0) || (old->list.pin_flags & PAINT_PIN_TRANSITION) != 0U)
		return EAGAIN;
	cursor = 0;
	for (index = 0; index < old->list.slots.count; index++) {
		slot = wb_vector_at(&old->list.slots, index);
		if (slot->first < cursor || slot->first > old->list.items.count || slot->count > old->list.items.count - slot->first)
			return EAGAIN;
		cursor = slot->first + slot->count;
		if (frames[index] == slot->frame)
			continue;
		if (!slot->plain || frames[index] == NULL)
			return EAGAIN;
		if (slot->count != 0 && scene_items_apart(wb_vector_at(&old->list.items, slot->first), slot->count))
			return EAGAIN;
		if (frames[index]->list.items.count != 0 && scene_items_apart(frames[index]->list.items.items, frames[index]->list.items.count))
			return EAGAIN;
	}

	/* The scene, sharing the scene made of the list for the items around the frames (renewals may be made of it in turn). */
	scene = calloc(1, sizeof(*scene));
	if (scene == NULL)
		return ENOMEM;
	scene->refs = 1U;
	scene->users = 1U;
	paint_list_init(&scene->list);
	wb_vector_init(&scene->holds, sizeof(struct img_hold *));
	wb_vector_init(&scene->live_holds, sizeof(struct img_hold *));
	wb_vector_init(&scene->live, sizeof(struct paint_scene_live));
	wb_vector_init(&scene->pictures, sizeof(struct paint_scene_picture *));
	wb_vector_init(&scene->regions, sizeof(struct paint_region *));
	scene->renewable = old->renewable;
	scene->partial = old->partial;
	scene->reframed = 1;
	scene->step = old->step + 1U;
	scene->pictured = box_count != 0 || regions->count != 0 || (old->base != NULL && !old->reframed) ? scene->step : old->pictured;
	scene->backdrops = old->backdrops;
	scene->framed = old->framed;
	root = old;
	while (root->base != NULL)
		root = root->base;
	scene->base = (struct paint_scene *)root;
	portable_atomic_fetch_add(&scene->base->refs, 1U, PORTABLE_RELAXED);
	scene->list.canvas_color = old->list.canvas_color;
	scene->list.width = old->list.width;
	scene->list.height = old->list.height;
	scene->list.canvas_own = old->list.canvas_own;
	scene->list.canvas_base = old->list.canvas_base;
	scene->list.pin_flags = old->list.pin_flags;
	scene->list.pins_apart = old->list.pins_apart;
	scene->list.pins = old->list.pins;
	scene->list.pin_count = old->list.pin_count;
	scene->list.roll = old->list.roll;
	scene->list.roll_flags = old->list.roll_flags;
	scene->list.roll_low = old->list.roll_low;
	scene->list.roll_high = old->list.roll_high;
	for (face = 0; face < TEXT_FACES; face++) {
		scene->faces[face] = text_face_bytes(text, face);
		text_face_adjust(text, face, &scene->adjust[face]);
	}

	/* The runs painted again that the items point into: old's that are not painted over, and those painted now. */
	error = scene_regions_take(scene, old, regions);
	if (error != 0) {
		paint_scene_release(scene);
		return error;
	}

	/* How many items it has: old's, less those of the plain slots, with those of their frames; and whether each is where old has it. */
	started = wb_stats_now_us();
	wb_vector_init(&edits, sizeof(struct paint_edit));
	total = old->list.items.count;
	same = 1;
	for (index = 0; index < old->list.slots.count; index++) {
		slot = wb_vector_at(&old->list.slots, index);
		if (!slot->plain)
			continue;
		count = paint_frame_count(slot, frames[index]);
		if (count != slot->count)
			same = 0;
		total = total - slot->count + count;
	}

	/* Their room, with old's items in it but for those of the plain slots when they all stay where they are. */
	written = 0;
	if (same) {
		error = scene_items_take(scene, old, 1, &written);
	} else {
		error = scene_room(scene, total);
		written = total;
	}
	whole = written == total;

	/*
	 * The items: old's up to each slot, the slot's (made again when plain), and old's after the last; only those of the
	 * plain slots when the others are there.
	 */
	cursor = 0;
	for (index = 0; index < old->list.slots.count && error == 0; index++) {
		slot = wb_vector_at(&old->list.slots, index);
		if (same)
			scene->list.items.count = slot->first;
		else
			scene_items_copy(&scene->list.items, &old->list.items, cursor, slot->first);
		frame = frames[index];
		made = *slot;
		made.frame = frame;
		if (frame != slot->frame)
			made.changed = scene->step;
		made.first = scene->list.items.count;
		if (slot->plain) {
			error = paint_frame_items(&scene->list.items, &made, frame);
			if (error == 0 && same)
				error = paint_edit_add(&edits, slot->first, slot->first + slot->count, 1);
			if (same)
				written += slot->count;
		} else if (same) {
			scene->list.items.count = slot->first + slot->count;
		} else {
			scene_items_copy(&scene->list.items, &old->list.items, slot->first, slot->first + slot->count);
		}
		if (error != 0)
			break;
		made.count = scene->list.items.count - made.first;
		if (frame != NULL) {
			portable_atomic_fetch_add(&frame->refs, 1U, PORTABLE_RELAXED);
			error = wb_vector_push(&scene->list.frames, &frame);
			if (error != 0) {
				paint_frame_release(frame);
				break;
			}
		}
		error = wb_vector_push(&scene->list.slots, &made);
		cursor = slot->first + slot->count;
	}
	if (error == 0 && same)
		scene->list.items.count = total;
	else if (error == 0)
		scene_items_copy(&scene->list.items, &old->list.items, cursor, old->list.items.count);
	if (error != 0)
		goto failed;
	wb_stats_add(WB_STAT_PAINT_REFRAME_COPY_US, wb_stats_now_us() - started);

	/* The maps of the groups of the boxes that turned, and the groups around them, found in old's runs while the items stay where they are. */
	if (same) {
		scene->list.spans = old->list.spans;
		scene->list.span_count = old->list.span_count;
	}
	if (box_count != 0) {
		error = paint_list_remap(&scene->list, tree, boxes, box_count, &edits);
		if (error != 0)
			goto failed;
	}

	/* The runs painted again, over the items they stand for (their maps are as the page has them now). */
	listed = paint_scene_root(old);
	error = scene_regions_put(scene, listed, scene->repainted, &edits);
	if (error != 0)
		goto failed;
	for (index = scene->repainted; index < scene->regions.count; index++) {
		painted = wb_vector_at(&scene->regions, index);
		written += (*painted)->items.count;
	}

	/*
	 * The pictures, in the order of the items: those of the items made again held and copied by the scene, and so the
	 * live ones old has elsewhere (its own copies, or those of the scene made of the list, may go before this one does);
	 * the pictures that stopped waiting are shared, and the rest are those of the scene made of the list.  The live
	 * pictures of old in the runs painted again go, as those runs have none.
	 */
	error = scene_pictures_take(scene, old);
	next = 0;
	cursor = 0;
	end = 0;
	region_index = 0;
	for (index = 0; index < scene->list.slots.count && error == 0; index++) {
		slot = wb_vector_at(&old->list.slots, index);
		made_slot = wb_vector_at(&scene->list.slots, index);
		error = scene_live_keep_regions(scene, old, &next, regions, &region_index, slot->first, cursor, end);
		if (error == 0)
			error = scene_live_keep(scene, old, &next, slot->first, cursor, end);
		if (error == 0 && made_slot->plain) {
			/* A frame that is the same but for the pixels of its live pictures (a canvas drawn on) is drawn anew too. */
			for (; next < old->live.count; next++) {
				live = wb_vector_at(&old->live, next);
				if (live->index >= slot->first + slot->count)
					break;
				if (made_slot->frame == slot->frame && scene_live_moved(live, wb_vector_at(&old->list.items, live->index)))
					made_slot->changed = scene->step;
			}
			error = scene_images(scene, made_slot->first, made_slot->first + made_slot->count, made_slot->grouped != 0);
		} else if (error == 0) {
			error = scene_live_keep(scene, old, &next, slot->first + slot->count, slot->first, made_slot->first);
		}
		cursor = slot->first + slot->count;
		end = made_slot->first + made_slot->count;
	}
	if (error == 0)
		error = scene_live_keep_regions(scene, old, &next, regions, &region_index, old->list.items.count, cursor, end);
	if (error == 0)
		error = scene_live_keep(scene, old, &next, old->list.items.count, cursor, end);
	for (index = 0; index < scene->live.count && error == 0; index++) {
		live = wb_vector_at(&scene->live, index);
		error = paint_edit_add(&edits, live->index, live->index + 1U, 0);
	}
	if (error != 0)
		goto failed;
	if (scene->renewable)
		scene->list.lineage = portable_atomic_fetch_add(&scene_next_lineage, 1U, PORTABLE_RELAXED);

	/* The runs of its items a drawing may pass over, in its own arena: old's, with new rows where the changes need them, or all made again. */
	started = wb_stats_now_us();
	followed = 0;
	if (same)
		followed = scene_spans_follow(&scene->list, &old->list, &edits);
	if (!followed)
		scene_spans(&scene->list);
	wb_stats_add(WB_STAT_PAINT_REFRAME_SPANS_US, wb_stats_now_us() - started);
	scene->list.live = scene->live.items;
	scene->list.live_count = scene->live.count;

	/* What it changed, for the scenes made later in the room of one before it (items that moved are not followed). */
	error = scene_step_note(scene, old, same ? &edits : NULL);
	if (error != 0)
		goto failed;
	wb_vector_release(&edits);

	/* Succeeded. */
	wb_stats_add(WB_STAT_PAINT_REFRAME_COUNT, 1);
	wb_stats_add(WB_STAT_PAINT_REFRAME_BYTES, (int64_t)(written * sizeof(struct paint_item)));
	if (whole)
		wb_stats_add(WB_STAT_PAINT_REFRAME_WHOLE_COUNT, 1);
	*out = scene;
	return 0;

failed:
	/* What was made goes; the page is painted whole. */
	wb_vector_release(&edits);
	paint_scene_release(scene);
	return error;
}

/*
 * Gives the list a scene and those it was made of were first made of: its
 * cuts and slots are those of the page's list.  Its items may be gone when no
 * one draws that scene any longer, so ask only for the cuts and the slots.
 */
const struct paint_list *
paint_scene_root(
	const struct paint_scene *scene)
{
	const struct paint_scene *root;

	/* The scene made of the list, which the others are made of. */
	root = scene;
	while (root->base != NULL)
		root = root->base;

	/* Succeeded: its list. */
	return &root->list;
}

/*
 * Tells whether the runs of a list's items hold its items: they follow one
 * another from the first item to the last, and each item of a run that may
 * be passed over draws within the run's rows.  A list without runs holds
 * them: every item is walked.
 */
int
paint_spans_hold(
	const struct paint_list *list)
{
	const struct paint_span *span;
	const struct paint_item *item;
	int64_t top;
	int64_t bottom;
	size_t run;
	size_t index;
	size_t next;
	int reach;

	/* Without runs every item is walked. */
	if (list->span_count == 0)
		return 1;

	/* Each run, where the one before ended. */
	next = 0;
	for (run = 0; run < list->span_count; run++) {
		span = &list->spans[run];
		if (span->first != next)
			return 0;
		if (span->end <= span->first || span->end > list->items.count)
			return 0;
		next = span->end;

		/* A run that is always walked needs no rows. */
		if (!span->reach)
			continue;

		/* Each item of a run that may be passed over, within its rows (none may draw anywhere). */
		for (index = span->first; index < span->end; index++) {
			item = wb_vector_at(&list->items, index);
			reach = scene_reach(item, &top, &bottom);
			if (reach == 0)
				return 0;
			if (reach < 0)
				continue;
			if (top < span->top || bottom > span->bottom)
				return 0;
		}
	}

	/* The last run ends with the list. */
	if (next != list->items.count)
		return 0;

	/* Succeeded: the runs hold the items. */
	return 1;
}

/*
 * Names the first thing a scene made again differs in from the page painted
 * whole, the item's index in the scene's list in *at (SIZE_MAX: not an
 * item), or NULL when they draw the same at scroll_y.  Each item is compared
 * where the drawing puts it at that scroll: one a pin holds is moved by what
 * the pin moved since it was painted, so the two may be painted at different
 * scrolls.  Items that draw nothing are passed over on both sides.  *grown
 * counts the groups let through with a larger rectangle than the whole
 * painting gives them: the maps given again (paint_list_remap) grow a group
 * around a turned one and never shrink it.
 */
const char *
paint_scene_differs(
	const struct paint_scene *scene,
	const struct paint_list *whole,
	layout_unit scroll_y,
	size_t *at,
	size_t *grown)
{
	const struct paint_item *items;
	const struct paint_item *others;
	struct paint_item item;
	struct paint_item whole_item;
	const char *name;
	size_t index;
	size_t other;
	int larger;
	int painted;
	int holds;

	/* The document, the canvas and the pins. */
	*at = SIZE_MAX;
	name = paint_heads_differ(&scene->list, whole);
	if (name != NULL)
		return name;

	/* The items that draw, one by one from the first to the last. */
	items = scene->list.items.items;
	others = whole->items.items;
	index = 0;
	other = 0;
	for (;;) {
		index = scene_item_drawn(&scene->list, index);
		other = scene_item_drawn(whole, other);
		if (index == scene->list.items.count && other == whole->items.count)
			break;

		/* One side has items the other does not. */
		*at = index;
		if (index == scene->list.items.count || other == whole->items.count)
			return "items.count";

		/* The two where the drawing puts them at this scroll. */
		item = items[index];
		scene_item_placed(&scene->list, &item, scroll_y);
		whole_item = others[other];
		scene_item_placed(whole, &whole_item, scroll_y);

		/*
		 * A group grown around a turned one is compared with the whole painting's rectangle, but not in a run painted
		 * again for this scene, which the maps are not given to.
		 */
		larger = scene_group_grown(&scene->list, index, &item, &whole_item);
		if (larger) {
			painted = scene_item_repainted(scene, index);
			if (painted)
				larger = 0;
		}
		if (larger) {
			item.x = whole_item.x;
			item.y = whole_item.y;
			item.width = whole_item.width;
			item.height = whole_item.height;
			(*grown)++;
		}

		/* The two items, the boxes they name too (both were painted of the page's tree). */
		name = paint_items_differ(&item, &whole_item, 1);
		if (name != NULL)
			return name;
		index++;
		other++;
	}

	/* The runs a drawing may pass over. */
	*at = SIZE_MAX;
	holds = paint_spans_hold(&scene->list);
	if (!holds)
		return "spans";

	/* Succeeded: the scene draws what the whole painting draws. */
	return NULL;
}

/* Tells the index of the first item from index on that draws or opens something (the count when none does). */
static size_t
scene_item_drawn(
	const struct paint_list *list,
	size_t index)
{
	const struct paint_item *items;
	int empty;

	/* Passes over the items that draw nothing. */
	items = list->items.items;
	for (; index < list->items.count; index++) {
		empty = paint_item_empty(&items[index]);
		if (!empty)
			break;
	}

	/* Succeeded: the item, or the end. */
	return index;
}

/*
 * Moves a copy of an item of a list to where the drawing puts it at a scroll
 * of the page: an item of a pin that moves stands further by what that pin
 * moved since the item was painted.
 */
static void
scene_item_placed(
	const struct paint_list *list,
	struct paint_item *item,
	layout_unit scroll_y)
{
	layout_unit shift;

	/* The end of a clip or a group has no place. */
	if (item->kind == PAINT_UNCLIP || item->kind == PAINT_GROUP_END)
		return;

	/* An item no pin moves stands where it was painted. */
	shift = layout_pin_moved(list->pins, list->pin_count, item->pin, scroll_y);
	if (shift == 0)
		return;
	item->y += shift;
	if (item->transformed)
		item->map_y += shift;
}

/*
 * Tells whether the group of a list that starts at start has a larger
 * rectangle than the group of the whole painting it stands for, around it,
 * and holds a group a box turns (whose map given again grows it).  group and
 * whole are those two as the drawing places them.
 */
static int
scene_group_grown(
	const struct paint_list *list,
	size_t start,
	const struct paint_item *group,
	const struct paint_item *whole)
{
	const struct paint_item *item;
	size_t index;
	size_t depth;

	/* Two groups, the one of the list around the whole painting's and larger. */
	if (group->kind != PAINT_GROUP || whole->kind != PAINT_GROUP)
		return 0;
	if (group->x == whole->x && group->y == whole->y && group->width == whole->width && group->height == whole->height)
		return 0;
	if (group->x > whole->x || group->y > whole->y)
		return 0;
	if ((int64_t)group->x + group->width < (int64_t)whole->x + whole->width)
		return 0;
	if ((int64_t)group->y + group->height < (int64_t)whole->y + whole->height)
		return 0;

	/* A group turned by a box between it and its end. */
	depth = 0;
	for (index = start + 1U; index < list->items.count; index++) {
		item = wb_vector_at(&list->items, index);
		if (item->kind == PAINT_GROUP) {
			if (item->turned_by != NULL)
				return 1;
			depth++;
		} else if (item->kind == PAINT_GROUP_END) {
			if (depth == 0)
				break;
			depth--;
		}
	}

	/* None: the rectangles are to be the same. */
	return 0;
}

/* Tells whether an item of a scene's list is in a run painted again for that scene. */
static int
scene_item_repainted(
	const struct paint_scene *scene,
	size_t index)
{
	struct paint_region *const *region;
	const struct paint_list *root;
	size_t place;
	size_t at;

	/* Each run painted for it, at its place in the scene's list. */
	root = paint_scene_root(scene);
	for (at = scene->repainted; at < scene->regions.count; at++) {
		region = wb_vector_at(&scene->regions, at);
		place = scene_region_place(&scene->list, root, (*region)->at);
		if (index >= place && index - place < (*region)->items.count)
			return 1;
	}

	/* None of them. */
	return 0;
}

/*
 * Has a scene hold the runs painted again that its items point into: those of
 * old that no run of painted covers whole (all of them when painted is NULL),
 * then painted's (repainted tells where they start).  Reports 0, EAGAIN past
 * PAINT_REGIONS_MAX, or ENOMEM.
 */
static int
scene_regions_take(
	struct paint_scene *scene,
	const struct paint_scene *old,
	const struct wb_vector *painted)
{
	struct paint_region *const *made;
	struct paint_region *region;
	size_t index;
	int covered;
	int error;

	/* Old's that are not painted over. */
	for (index = 0; index < old->regions.count; index++) {
		made = wb_vector_at(&old->regions, index);
		region = *made;
		covered = 0;
		if (painted != NULL)
			covered = scene_region_covered(region, painted);
		if (covered)
			continue;
		error = wb_vector_push(&scene->regions, &region);
		if (error != 0)
			return error;
		portable_atomic_fetch_add(&region->refs, 1U, PORTABLE_RELAXED);
	}
	scene->repainted = scene->regions.count;

	/* The ones painted now. */
	for (index = 0; painted != NULL && index < painted->count; index++) {
		made = wb_vector_at(painted, index);
		region = *made;
		error = wb_vector_push(&scene->regions, &region);
		if (error != 0)
			return error;
		portable_atomic_fetch_add(&region->refs, 1U, PORTABLE_RELAXED);
		if (region->backdrops)
			scene->backdrops = 1;
	}
	if (scene->regions.count > PAINT_REGIONS_MAX)
		return EAGAIN;

	/* Succeeded: the scene holds them. */
	return 0;
}

/* Tells whether a run painted again is inside one of painted (all in the indices of the page's list). */
static int
scene_region_covered(
	const struct paint_region *region,
	const struct wb_vector *painted)
{
	struct paint_region *const *made;
	const struct paint_region *over;
	size_t index;

	/* Each run painted now. */
	for (index = 0; index < painted->count; index++) {
		made = wb_vector_at(painted, index);
		over = *made;
		if (over->at <= region->at && region->at + region->items.count <= over->at + over->items.count)
			return 1;
	}

	/* None covers it. */
	return 0;
}

/* Lets go of the runs painted again a scene holds. */
static void
scene_regions_release(
	struct paint_scene *scene)
{
	struct paint_region **region;
	size_t index;

	/* Each one. */
	for (index = 0; index < scene->regions.count; index++) {
		region = wb_vector_at(&scene->regions, index);
		paint_region_release(*region);
	}
	wb_vector_release(&scene->regions);
}

/*
 * Puts the items of the runs painted for a scene (from first on among its
 * regions) over those they stand for in its items, noted in edits.
 * Reports 0, EAGAIN when one does not fit, or ENOMEM.
 */
static int
scene_regions_put(
	struct paint_scene *scene,
	const struct paint_list *root,
	size_t first,
	struct wb_vector *edits)
{
	struct paint_region *const *made;
	const struct paint_region *region;
	struct paint_item *items;
	size_t index;
	size_t place;
	int error;

	/* Each one at its place, moved by the frames before it. */
	items = scene->list.items.items;
	for (index = first; index < scene->regions.count; index++) {
		made = wb_vector_at(&scene->regions, index);
		region = *made;
		place = scene_region_place(&scene->list, root, region->at);
		if (place > scene->list.items.count || region->items.count > scene->list.items.count - place)
			return EAGAIN;
		if (region->items.count == 0)
			continue;
		memcpy(&items[place], region->items.items, region->items.count * sizeof(*items));
		error = paint_edit_add(edits, place, place + region->items.count, 0);
		if (error != 0)
			return error;
	}

	/* Succeeded: the runs are in the items. */
	return 0;
}

/*
 * Tells where the item at an index of the page's list (root) is in a list
 * made again of it, whose slots before the item may hold frames of other
 * sizes.  No run holds a slot, so a run is not moved inside itself.
 */
static size_t
scene_region_place(
	const struct paint_list *list,
	const struct paint_list *root,
	size_t at)
{
	const struct paint_frame_slot *slot;
	const struct paint_frame_slot *first_slot;
	size_t made;
	size_t painted;
	size_t index;

	/* What the frames before it hold now, and held in the page's list. */
	made = 0;
	painted = 0;
	for (index = 0; index < root->slots.count && index < list->slots.count; index++) {
		first_slot = wb_vector_at(&root->slots, index);
		if (first_slot->first + first_slot->count > at)
			break;
		slot = wb_vector_at(&list->slots, index);
		made += slot->count;
		painted += first_slot->count;
	}

	/* Succeeded: moved by the difference. */
	return at + made - painted;
}

/*
 * Keeps the live pictures of old up to each run painted now that starts
 * before the item limit of old's list, and drops those in it (old's items
 * from old_at on are at new_at on in the scene).  Reports 0, or as
 * scene_live_keep does.
 */
static int
scene_live_keep_regions(
	struct paint_scene *scene,
	const struct paint_scene *old,
	size_t *next,
	const struct wb_vector *painted,
	size_t *region_index,
	size_t limit,
	size_t old_at,
	size_t new_at)
{
	const struct paint_scene_live *live;
	struct paint_region *const *made;
	const struct paint_region *region;
	const struct paint_list *root;
	size_t place;
	int error;

	/* Each run before the limit, in order. */
	root = paint_scene_root(old);
	for (; *region_index < painted->count; (*region_index)++) {
		made = wb_vector_at(painted, *region_index);
		region = *made;
		place = scene_region_place(&old->list, root, region->at);
		if (place >= limit)
			break;

		/* The pictures before it stay. */
		error = scene_live_keep(scene, old, next, place, old_at, new_at);
		if (error != 0)
			return error;

		/* Those in it go. */
		for (; *next < old->live.count; (*next)++) {
			live = wb_vector_at(&old->live, *next);
			if (live->index >= place + region->items.count)
				break;
		}
	}

	/* Succeeded: the runs before the limit are passed. */
	return 0;
}

/* Tells whether the record of a live item has other pixels now than the picture the item shows. */
static int
scene_live_moved(
	const struct paint_scene_live *live,
	const struct paint_item *item)
{
	return live->source->serial != item->image->serial || live->source->pixels != item->image->pixels || live->source->waiting != item->image->waiting;
}

/*
 * Copies into a scene made again of old the records of old's live items from *next up to the item end, which went to
 * the scene's items from old_at on at new_at on, each held once more (they are as the page has them still): the scene
 * draws them while old and the scene old shares go.  Pixels that changed since old took a record are taken, and noted in
 * pictured.  Reports 0, EAGAIN when a record has another size or layer, got or lost its pixels, or is of a picture that
 * was waiting for its pixels and moved on, or ENOMEM.
 */
static int
scene_live_keep(
	struct paint_scene *scene,
	const struct paint_scene *old,
	size_t *next,
	size_t end,
	size_t old_at,
	size_t new_at)
{
	const struct paint_scene_live *live;
	const struct img_bitmap *source;
	struct paint_scene_live kept;
	struct paint_item *item;
	struct img_bitmap *copy;
	struct img_hold *hold;
	int error;

	for (; *next < old->live.count; (*next)++) {
		live = wb_vector_at(&old->live, *next);
		if (live->index >= end)
			break;
		kept = *live;
		kept.index = live->index - old_at + new_at;
		item = wb_vector_at(&scene->list.items, kept.index);
		source = live->source;
		if (source->width != item->image->width || source->height != item->image->height || source->layer != item->image->layer)
			return EAGAIN;
		if (live->pending ? source->waiting != item->image->waiting || source->pixels != item->image->pixels :
		    img_bitmap_drawn(source) != img_bitmap_drawn(item->image))
			return EAGAIN;
		if (scene_live_moved(live, item))
			scene->pictured = scene->step;
		error = canvas_present(source);
		if (error != 0)
			return error;
		copy = wb_arena_alloc(&scene->list.arena, sizeof(*copy));
		if (copy == NULL)
			return ENOMEM;
		hold = img_hold_retain(source);
		if (hold != NULL) {
			error = wb_vector_push(&scene->live_holds, &hold);
			if (error != 0) {
				img_hold_release(hold);
				return error;
			}
		}
		*copy = *source;
		copy->hold = NULL;
		copy->record = NULL;
		item->image = copy;
		error = wb_vector_push(&scene->live, &kept);
		if (error != 0)
			return error;
	}
	return 0;
}

/* Appends the items of a list from first to end to a vector that has the room for them. */
static void
scene_items_copy(
	struct wb_vector *items,
	const struct wb_vector *from,
	size_t first,
	size_t end)
{
	if (end <= first)
		return;
	memcpy((unsigned char *)items->items + items->count * items->item_size, (const unsigned char *)from->items + first * from->item_size,
	    (end - first) * from->item_size);
	items->count += end - first;
}

/* Finds the scene made of a list that a scene leads back to (itself when it was made of one). */
static struct paint_scene *
scene_first(
	const struct paint_scene *scene)
{
	const struct paint_scene *first;

	/* From each to the one it shares, which it holds. */
	first = scene;
	while (first->base != NULL)
		first = first->base;

	/* Succeeded: the one made of a list. */
	return (struct paint_scene *)first;
}

/*
 * Gives a scene made of another the room for count items, none in it yet:
 * one a scene before it left, the oldest that is large enough and not far
 * too large, or a new one.  Reports 0 or ENOMEM.
 */
static int
scene_room(
	struct paint_scene *scene,
	size_t count)
{
	struct paint_scene *first;
	struct paint_sheet *sheet;
	size_t index;

	/* No items need none. */
	if (count == 0)
		return 0;

	/* A room left by a scene no one draws any longer, the oldest first (each is used again before its scene's changes are forgotten). */
	first = scene_first(scene);
	sheet = NULL;
	for (index = PAINT_SCENE_SPARES; index > 0 && sheet == NULL; index--) {
		sheet = portable_atomic_exchange(&first->spares[index - 1U], NULL, PORTABLE_ACQ_REL);
		if (sheet != NULL && (sheet->capacity < count || sheet->capacity / 2U > count)) {
			scene_sheet_release(sheet);
			sheet = NULL;
		}
	}

	/* None, or not of the size: a new one. */
	if (sheet == NULL) {
		if (count > SIZE_MAX / sizeof(struct paint_item))
			return ENOMEM;
		sheet = calloc(1, sizeof(*sheet));
		if (sheet == NULL)
			return ENOMEM;
		sheet->items = malloc(count * sizeof(struct paint_item));
		if (sheet->items == NULL) {
			free(sheet);
			return ENOMEM;
		}
		sheet->capacity = count;
		wb_stats_memory_add(WB_MEMORY_LIST, (int64_t)(count * sizeof(struct paint_item)));
	}

	/* Succeeded: the scene's items go into it. */
	scene->sheet = sheet;
	scene->list.items.items = sheet->items;
	scene->list.items.count = 0;
	scene->list.items.capacity = sheet->capacity;
	scene->list.stats_bytes = sheet->capacity * sizeof(struct paint_item);
	return 0;
}

/*
 * Gives a scene made of old items that are old's, in a room of its own:
 * over the items of a scene before old, only those that changed since are
 * written.  slots tells that the caller writes the items of the plain
 * slots itself, which may then be anything.  *written is how many items
 * were written.  Reports 0 or ENOMEM.
 */
static int
scene_items_take(
	struct paint_scene *scene,
	const struct paint_scene *old,
	int slots,
	size_t *written)
{
	size_t count;
	int followed;
	int error;

	/* The room. */
	*written = 0;
	count = old->list.items.count;
	error = scene_room(scene, count);
	if (error != 0)
		return error;
	if (count == 0)
		return 0;

	/* What changed since the scene that left it, or every item. */
	followed = scene_items_follow(scene, old, slots, written);
	if (!followed) {
		memcpy(scene->list.items.items, old->list.items.items, count * sizeof(struct paint_item));
		*written = count;
	}
	scene->list.items.count = count;

	/* Succeeded: the items are old's. */
	return 0;
}

/*
 * Writes old's items over those a scene before it left in a scene's room
 * where any scene since changed them; reports whether it did: not when
 * the room is new, when the scene that left it is not one old was made of
 * whose changes since are kept, or when they are as many as the items.
 */
static int
scene_items_follow(
	struct paint_scene *scene,
	const struct paint_scene *old,
	int slots,
	size_t *written)
{
	const struct scene_step *steps[SCENE_STEPS];
	const struct scene_step *step;
	const struct paint_scene *first;
	const struct paint_edit *edit;
	const struct paint_item *from;
	struct paint_item *items;
	uint64_t state;
	size_t step_count;
	size_t total;
	size_t index;
	size_t at;

	/* Items of a scene of as many as old's. */
	first = scene_first(scene);
	if (scene->sheet->state == 0U || scene->sheet->count != old->list.items.count || first->history == NULL)
		return 0;

	/* The scenes from old back to the one that left them. */
	step_count = 0;
	total = 0;
	for (state = old->state; state != scene->sheet->state; state = step->prior) {
		if (step_count == SCENE_STEPS)
			return 0;
		step = scene_step_find(first->history, state);
		if (step == NULL)
			return 0;
		steps[step_count++] = step;
		for (at = 0; at < step->edits.count; at++) {
			edit = wb_vector_at(&step->edits, at);
			if (!slots || !edit->slot)
				total += edit->end - edit->first;
		}
	}
	if (total >= old->list.items.count)
		return 0;

	/* What each changed, as old has it. */
	items = scene->list.items.items;
	from = old->list.items.items;
	for (index = 0; index < step_count; index++) {
		for (at = 0; at < steps[index]->edits.count; at++) {
			edit = wb_vector_at(&steps[index]->edits, at);
			if (slots && edit->slot)
				continue;
			memcpy(&items[edit->first], &from[edit->first], (edit->end - edit->first) * sizeof(*items));
		}
	}

	/* Succeeded: the items are old's. */
	*written = total;
	return 1;
}

/*
 * Reports how long the caller may wait before paint_scene_spare_sweep lets
 * the rooms kept for the next scenes go (ms), or -1 when none is kept.
 */
int
paint_scene_spare_timeout(
	const struct paint_scene *scene)
{
	const struct paint_scene *first;
	int64_t left;

	/* Only while scenes are made of another. */
	if (scene == NULL)
		return -1;
	first = scene_first(scene);
	if (first->history == NULL || first->history->made_us == 0)
		return -1;

	/* What is left of the time it is kept. */
	left = SCENE_SPARE_KEEP_MS - (wb_stats_now_us() - first->history->made_us) / 1000;
	if (left < 0)
		left = 0;
	return (int)left;
}

/* Lets the rooms kept for the next scenes go when none was made for a while (nothing moves any longer). */
void
paint_scene_spare_sweep(
	const struct paint_scene *scene)
{
	struct paint_scene *first;
	int left;

	/* Not yet, or none. */
	left = paint_scene_spare_timeout(scene);
	if (left != 0)
		return;

	/* The items, which no scene has. */
	first = scene_first(scene);
	first->history->made_us = 0;
	scene_spares_release(first);
}

/* Finds what the scene of a number changed of the one it was made of, or NULL when it is not kept. */
static const struct scene_step *
scene_step_find(
	const struct paint_scene_history *history,
	uint64_t state)
{
	size_t index;

	/* Each one kept (a place not used yet has the number 0, no scene's). */
	for (index = 0; index < SCENE_STEPS; index++) {
		if (history->steps[index].state == state)
			return &history->steps[index];
	}

	/* None. */
	return NULL;
}

/*
 * Gives a scene made of old its number, and keeps what it changed of old's
 * items (edits, whose contents are taken; NULL: not told, no room of a
 * scene before it can be followed to one after it).  Reports 0 or ENOMEM.
 */
static int
scene_step_note(
	struct paint_scene *scene,
	const struct paint_scene *old,
	struct wb_vector *edits)
{
	struct paint_scene_history *history;
	struct paint_scene *first;
	struct scene_step *step;

	/* The history, made with the first scene made of another. */
	first = scene_first(scene);
	history = first->history;
	if (history == NULL) {
		history = calloc(1, sizeof(*history));
		if (history == NULL)
			return ENOMEM;
		history->next = first->state + 1U;
		first->history = history;
	}

	/* The number. */
	scene->state = history->next;
	history->next++;
	history->made_us = wb_stats_now_us();
	if (edits == NULL)
		return 0;

	/* What it changed, over the oldest kept. */
	step = &history->steps[history->at];
	history->at = (history->at + 1U) % SCENE_STEPS;
	if (step->state != 0U)
		wb_vector_release(&step->edits);
	step->state = scene->state;
	step->prior = old->state;
	step->edits = *edits;
	wb_vector_init(edits, sizeof(struct paint_edit));

	/* Succeeded: it is kept. */
	return 0;
}

/* Frees what the last scenes changed (NULL is nothing). */
static void
scene_history_release(
	struct paint_scene_history *history)
{
	size_t index;

	/* None was made. */
	if (history == NULL)
		return;

	/* Each one kept. */
	for (index = 0; index < SCENE_STEPS; index++) {
		if (history->steps[index].state != 0U)
			wb_vector_release(&history->steps[index].edits);
	}
	free(history);
}

/* Frees the rooms a scene made of a list keeps for the next ones. */
static void
scene_spares_release(
	struct paint_scene *first)
{
	struct paint_sheet *sheet;
	size_t index;

	/* Each one, taken as the next scene would (another may be left by the drawing thread meanwhile). */
	for (index = 0; index < PAINT_SCENE_SPARES; index++) {
		sheet = portable_atomic_exchange(&first->spares[index], NULL, PORTABLE_ACQ_REL);
		scene_sheet_release(sheet);
	}
}

/* Frees the room of a scene's items (NULL is nothing), and the bytes counted for it. */
static void
scene_sheet_release(
	struct paint_sheet *sheet)
{
	/* None. */
	if (sheet == NULL)
		return;

	/* The items, then the record of them. */
	wb_stats_memory_add(WB_MEMORY_LIST, -(int64_t)(sheet->capacity * sizeof(struct paint_item)));
	free(sheet->items);
	free(sheet);
}

/* Notes that a scene being made changed its items from first to end (one more run, or the last one longer).  0 or ENOMEM. */
int
paint_edit_add(
	struct wb_vector *edits,
	size_t first,
	size_t end,
	int slot)
{
	struct paint_edit edit;
	struct paint_edit *last;
	int error;

	/* Right after the last one, or the same again. */
	if (edits->count != 0) {
		last = wb_vector_at(edits, edits->count - 1U);
		if (last->slot == slot && first >= last->first && first <= last->end) {
			if (end > last->end)
				last->end = end;
			return 0;
		}
	}

	/* One more. */
	edit.first = first;
	edit.end = end;
	edit.slot = slot;
	error = wb_vector_push(edits, &edit);
	if (error != 0)
		return error;

	/* Succeeded: it is noted. */
	return 0;
}

/* Tells whether items hold a frame committed apart, a video, or a picture a layer shows (a scene made again of a frame's items leaves them to a whole paint). */
static int
scene_items_apart(
	const struct paint_item *items,
	size_t count)
{
	size_t index;

	for (index = 0; index < count; index++) {
		if (items[index].kind == PAINT_FRAME || items[index].kind == PAINT_VIDEO)
			return 1;
		if (items[index].image != NULL && items[index].image->layer != 0)
			return 1;
	}
	return 0;
}

/*
 * Makes the scene's items point at copies of the records of the images
 * the page keeps (in the list's arena), whose pixels it holds; an image
 * of an arena (a gradient's) already lives as long as the list.  grouped
 * tells that the items from first on are in a group begun before them (the
 * slot of a frame inside one): what changes of their live pictures shows
 * beyond their rectangles too.  An item of a moving picture is made live,
 * as a canvas's is.
 */
static int
scene_images(
	struct paint_scene *scene,
	size_t first,
	size_t end,
	int grouped)
{
	struct scene_image *table;
	struct scene_image *slot;
	struct paint_item *item;
	struct img_hold *hold;
	struct img_bitmap *copy;
	struct paint_scene_live live;
	size_t capacity;
	size_t index;
	size_t groups;
	int error;
	int pushed;

	/* The table, at least twice as large as the items, a power of two. */
	capacity = SCENE_IMAGES_MIN;
	while (capacity < (end - first) * 2U)
		capacity *= 2U;
	table = calloc(capacity, sizeof(*table));
	if (table == NULL)
		return ENOMEM;

	/* Each image item, its bitmap copied once. */
	error = 0;
	groups = grouped ? 1U : 0U;
	for (index = first; index < end; index++) {
		item = wb_vector_at(&scene->list.items, index);
		if (item->kind == PAINT_FRAME)
			scene->framed = 1;

		/* The groups the item is in, and the backdrops and blending groups (both for a drawing in part). */
		if (item->kind == PAINT_GROUP)
			groups++;
		if (item->kind == PAINT_GROUP_END && groups != 0)
			groups--;
		if (item->kind == PAINT_BACKDROP || (item->kind == PAINT_GROUP && item->blend != 0))
			scene->backdrops = 1;

		/* A video item has no image: the picture it stands for is not the scene's (nor can a renewed scene follow it). */
		if (item->kind == PAINT_VIDEO) {
			scene->renewable = 0;
			scene->partial = 0;
		}
		if (item->kind == PAINT_VIDEO || item->image == NULL)
			continue;

		/* A moving picture takes its frames in the same record, which a renewed scene reads again (a video's hole is the layer's). */
		if (item->image->moving != 0 && item->image->layer == 0)
			item->live = 1;

		/* A layer's hole is not drawn in part. */
		if (item->image->layer != 0)
			scene->partial = 0;

		/* A live item, or a picture of the page that waits for its pixels: the record it was copied from, for a renewed scene to read again. */
		live.pending = !item->live && item->image->waiting && item->image->hold == NULL && item->image->pixels == NULL && item->image->layer == 0;
		if (item->live || live.pending) {
			live.index = index;
			live.source = item->image;
			live.spread = groups != 0 || item->kind != PAINT_IMAGE;
			error = wb_vector_push(&scene->live, &live);
			if (error != 0)
				break;
		}

		/* A canvas's record takes a frame of itself, which the scene holds. */
		error = canvas_present(item->image);
		if (error != 0)
			break;

		/* An image of an arena lives as long as the list; one that has its size and no pixels yet is copied (the page puts them into its own record later, while the scene is drawn). */
		if (item->image->hold == NULL && (item->image->pixels != NULL || item->image->layer != 0))
			continue;

		/* One copied before. */
		slot = scene_slot(table, capacity, item->image);
		if (slot->bitmap != NULL) {
			item->image = slot->copy;
			slot->live = slot->live && item->live;
			continue;
		}

		/* The record in the arena, without the hold, which the scene keeps. */
		copy = wb_arena_alloc(&scene->list.arena, sizeof(*copy));
		if (copy == NULL) {
			error = ENOMEM;
			break;
		}
		slot->hold = img_hold_retain(item->image);
		*copy = *item->image;
		copy->hold = NULL;
		copy->record = NULL;
		slot->bitmap = item->image;
		slot->copy = copy;
		slot->live = item->live;
		item->image = copy;
	}

	/*
	 * The holds, kept by the scene: those of the records only live items show go when no one draws it any longer
	 * (a scene renewed from it shows pictures it holds itself), the others with the scene.
	 */
	for (index = 0; index < capacity; index++) {
		hold = table[index].hold;
		if (hold == NULL)
			continue;
		pushed = wb_vector_push(table[index].live ? &scene->live_holds : &scene->holds, &hold);
		if (pushed != 0) {
			img_hold_release(hold);
			if (error == 0)
				error = pushed;
		}
	}

	/* The table goes. */
	free(table);
	if (error != 0)
		return error;

	/* Succeeded: every image is the scene's. */
	return 0;
}

/*
 * Divides a list's items into runs (struct paint_span) in its arena: a run
 * ends where the clips and groups are as at its start once it has
 * SCENE_SPAN_ITEMS items, or before an item of another pin, or before an
 * end of a clip it did not open.  A run may start inside clips, which only
 * narrow where it draws, but not inside groups, whose levels move what it
 * draws: outside groups, a clip that does not end within SCENE_SPAN_ITEMS
 * items is a run of its own (walked), and the runs after it start inside
 * it.  A run that closes a clip or a group it did not open, or holds an
 * item that may draw anywhere, or does not end where it started, is never
 * passed over.  Without memory the list has none.
 */
static void
scene_spans(
	struct paint_list *list)
{
	const struct paint_item *item;
	struct wb_vector runs;
	struct paint_span *spans;
	struct paint_span span;
	int opened[SCENE_SPAN_DEPTH];
	int64_t top;
	int64_t bottom;
	size_t index;
	uint32_t pin;
	int open;
	int lone;
	int far;
	int base;
	int clips;
	int groups;
	int reach;

	list->spans = NULL;
	list->span_count = 0;
	if (list->items.count == 0)
		return;

	/* Each item, into the run that is open. */
	wb_vector_init(&runs, sizeof(struct paint_span));
	memset(&span, 0, sizeof(span));
	open = 0;
	lone = 0;
	pin = 0;
	base = 0;
	clips = 0;
	groups = 0;
	for (index = 0; index < list->items.count; index++) {
		item = wb_vector_at(&list->items, index);

		/* Outside groups, at the start of a run or where the clips are as at its start, a clip that ends far away. */
		far = item->kind == PAINT_CLIP && groups == 0 && (!open || lone || clips <= base) && scene_clip_far(list, index);

		/*
		 * Outside groups, a run that is long enough, or before an item of another pin, the end of a clip it did not
		 * open or a clip that ends far away, ends where the clips are as at its start; one left with fewer, or a clip
		 * that ends far away (both walked), ends at once.
		 */
		if (open && groups == 0 &&
		    (lone || clips < base ||
		    (clips == base && (index - span.first >= SCENE_SPAN_ITEMS || item->pin != pin || item->kind == PAINT_UNCLIP || far)))) {
			span.end = index;
			if (scene_span_push(&runs, &span) != 0)
				goto done;
			open = 0;
		}
		if (!open) {
			span.first = index;
			span.end = index;
			span.top = INT64_MAX;
			span.bottom = INT64_MIN;
			span.reach = 1;
			span.loose = 0;
			span.grouped = 0;
			pin = item->pin;
			base = clips;
			lone = far;
			open = 1;
		}

		/* An item of another pin inside clips or groups: the run may be anywhere. */
		if (item->pin != pin)
			span.loose = 1;

		/* The clips and groups it opens and closes; one it did not open, or a group that leaves a clip open, makes the run walked. */
		if (item->kind == PAINT_CLIP) {
			if (lone)
				span.loose = 1;
			clips++;
		} else if (item->kind == PAINT_UNCLIP) {
			if (clips <= base || (groups > 0 && groups <= SCENE_SPAN_DEPTH && clips <= opened[groups - 1]))
				span.loose = 1;
			if (clips > 0)
				clips--;
		} else if (item->kind == PAINT_GROUP) {
			if (groups < SCENE_SPAN_DEPTH)
				opened[groups] = clips;
			else
				span.loose = 1;
			span.grouped = 1;
			groups++;
		} else if (item->kind == PAINT_GROUP_END) {
			if (groups == 0 || (groups <= SCENE_SPAN_DEPTH && clips != opened[groups - 1]))
				span.loose = 1;
			if (groups > 0)
				groups--;
		}

		/* The rows it can draw in. */
		reach = scene_reach(item, &top, &bottom);
		if (reach == 0)
			span.reach = 0;
		if (reach > 0) {
			if (top < span.top)
				span.top = top;
			if (bottom > span.bottom)
				span.bottom = bottom;
		}
	}

	/* The last run, which ends with the list (left open, it is walked). */
	span.end = list->items.count;
	if (clips != base || groups != 0)
		span.loose = 1;
	if (scene_span_push(&runs, &span) != 0)
		goto done;

	/* Succeeded: the runs, in the arena at the size they came to. */
	spans = wb_arena_alloc(&list->arena, runs.count * sizeof(*spans));
	if (spans != NULL) {
		memcpy(spans, runs.items, runs.count * sizeof(*spans));
		list->spans = spans;
		list->span_count = runs.count;
	}

done:
	wb_vector_release(&runs);
}

/* Puts a run that ended after those before it (a loose one draws anywhere).  0 or ENOMEM. */
static int
scene_span_push(
	struct wb_vector *runs,
	struct paint_span *span)
{
	/* What its clips, groups and pins do not let be passed over. */
	if (span->loose)
		span->reach = 0;
	return wb_vector_push(runs, span);
}

/*
 * Gives a list the runs of old, a list of as many items that differ only
 * where edits says, in the list's own arena, those the differences touch
 * with the rows their items draw in now.  Reports whether it did: not when
 * old has none, when an item is of another kind or another pin than old's
 * (where the runs start and end follows from these alone), or without
 * memory; the list's runs are then to be made (scene_spans).
 */
static int
scene_spans_follow(
	struct paint_list *list,
	const struct paint_list *old,
	const struct wb_vector *edits)
{
	const struct paint_edit *edit;
	const struct paint_item *items;
	const struct paint_item *before;
	struct paint_span *spans;
	int64_t top;
	int64_t bottom;
	int64_t top_before;
	int64_t bottom_before;
	size_t index;
	size_t run;
	size_t looked;
	size_t at;
	int reach;
	int reach_before;

	/* The runs of old, whose items are of the kinds and the pins of the list's. */
	if (old->spans == NULL || old->items.count != list->items.count)
		return 0;
	items = list->items.items;
	before = old->items.items;
	for (at = 0; at < edits->count; at++) {
		edit = wb_vector_at(edits, at);
		for (index = edit->first; index < edit->end; index++) {
			if (items[index].kind != before[index].kind || items[index].pin != before[index].pin)
				return 0;
		}
	}

	/* A copy of them. */
	spans = wb_arena_alloc(&list->arena, old->span_count * sizeof(*spans));
	if (spans == NULL)
		return 0;
	memcpy(spans, old->spans, old->span_count * sizeof(*spans));
	list->spans = spans;
	list->span_count = old->span_count;

	/* The rows of each run that holds an item that draws in other rows now. */
	looked = SIZE_MAX;
	for (at = 0; at < edits->count; at++) {
		edit = wb_vector_at(edits, at);
		for (index = edit->first; index < edit->end; index++) {
			top = 0;
			bottom = 0;
			top_before = 0;
			bottom_before = 0;
			reach = scene_reach(&items[index], &top, &bottom);
			reach_before = scene_reach(&before[index], &top_before, &bottom_before);
			if (reach == reach_before && top == top_before && bottom == bottom_before)
				continue;
			run = scene_span_at(list, index);
			if (run != looked)
				scene_span_rows(list, &spans[run]);
			looked = run;
		}
	}

	/* Succeeded: the runs are those the list would be given. */
	return 1;
}

/* Finds the run of a list that holds the item at an index (the runs hold every item). */
static size_t
scene_span_at(
	const struct paint_list *list,
	size_t index)
{
	size_t low;
	size_t high;
	size_t middle;

	/* The last run that starts at it or before it. */
	low = 0;
	high = list->span_count;
	while (high - low > 1U) {
		middle = low + (high - low) / 2U;
		if (list->spans[middle].first <= index)
			low = middle;
		else
			high = middle;
	}

	/* Succeeded: the run. */
	return low;
}

/* Finds again the rows a run's items can draw in, and whether it may be passed over. */
static void
scene_span_rows(
	const struct paint_list *list,
	struct paint_span *span)
{
	const struct paint_item *item;
	int64_t top;
	int64_t bottom;
	size_t index;
	int reach;

	/* Each item's, as they are found when the runs are made. */
	span->top = INT64_MAX;
	span->bottom = INT64_MIN;
	span->reach = !span->loose;
	for (index = span->first; index < span->end; index++) {
		item = wb_vector_at(&list->items, index);
		reach = scene_reach(item, &top, &bottom);
		if (reach == 0)
			span->reach = 0;
		if (reach <= 0)
			continue;
		if (top < span->top)
			span->top = top;
		if (bottom > span->bottom)
			span->bottom = bottom;
	}
}

/* Tells whether the clip at an index of a list does not end within SCENE_SPAN_ITEMS items. */
static int
scene_clip_far(
	const struct paint_list *list,
	size_t index)
{
	const struct paint_item *item;
	size_t at;
	int clips;

	/* Each item after it, until the end that matches it. */
	clips = 0;
	for (at = index; at < list->items.count && at - index <= SCENE_SPAN_ITEMS; at++) {
		item = wb_vector_at(&list->items, at);
		if (item->kind == PAINT_CLIP) {
			clips++;
		} else if (item->kind == PAINT_UNCLIP) {
			clips--;
			if (clips == 0)
				return 0;
		}
	}
	return 1;
}

/*
 * Finds the rows of the document an item can draw in, as the renderers cut
 * it (layout units at the list's scroll): 1 with them, -1 for an item that
 * draws nothing itself (a clip, an end), 0 for one that may draw anywhere
 * (a vertical run, a turned group, a backdrop, a frame, a video).
 */
static inline int
scene_reach(
	const struct paint_item *item,
	int64_t *top,
	int64_t *bottom)
{
	int64_t reach;
	int left;
	int up;
	int right;
	int down;

	switch (item->kind) {
	case PAINT_CLIP:
	case PAINT_UNCLIP:
	case PAINT_GROUP_END:
		return -1;
	case PAINT_RECT:
	case PAINT_IMAGE:
		/* Its rectangle (a piece of a shadow is the rectangle of the piece). */
		*top = item->y;
		*bottom = (int64_t)item->y + item->height;
		return 1;
	case PAINT_TEXT:
		/* A line's glyphs, within twice the font's size of the baseline, as the renderers pass a run over. */
		if (item->vertical)
			return 0;
		reach = (int64_t)paint_item_glyph_pixels(item) * 2 * LAYOUT_UNIT;
		*top = (int64_t)item->y - reach;
		*bottom = (int64_t)item->y + reach;
		return 1;
	case PAINT_GROUP:
		/* Its rectangle, grown by how far its filters spread it; a turned one may be anywhere. */
		if (item->transformed)
			return 0;
		layer_filter_outset(item->filters, item->filter_count, 1, &left, &up, &right, &down);
		*top = (int64_t)item->y - (int64_t)up * LAYOUT_UNIT;
		*bottom = (int64_t)item->y + item->height + (int64_t)down * LAYOUT_UNIT;
		return 1;
	default:
		return 0;
	}
}

/* Finds a bitmap's slot in the table (open addressing): its own, or the empty one it goes in. */
static struct scene_image *
scene_slot(
	struct scene_image *table,
	size_t capacity,
	const struct img_bitmap *bitmap)
{
	size_t slot;

	/* From the pointer's hash, on until it or an empty slot. */
	slot = (size_t)(((uint64_t)(uintptr_t)bitmap * 0x9e3779b97f4a7c15ULL) >> 20) & (capacity - 1U);
	while (table[slot].bitmap != NULL && table[slot].bitmap != bitmap)
		slot = (slot + 1U) & (capacity - 1U);

	/* Succeeded: the slot. */
	return &table[slot];
}

/* Starts a drawing that resolves nothing (its scene's own list is drawn). */
void
paint_drawing_init(
	struct paint_drawing *drawing)
{
	/* Nothing held. */
	memset(drawing, 0, sizeof(*drawing));
	paint_list_init(&drawing->list);
	wb_vector_init(&drawing->held, sizeof(struct paint_scene *));
}

/*
 * Resolves the frame items of a scene for one drawing: when it has any,
 * the drawing's list is the scene's with each frame item replaced by the
 * latest scene of its frame (lookup), its canvas under it when its
 * document gave one, its items moved to the item's box less the frame's
 * scroll, inside the item's clip; a frame without a scene yet (or with no
 * lookup) shows nothing.  An item that holds its scene (a view
 * transition's picture) is replaced by that scene's items, drawn over its
 * rectangle.  The drawing holds the scenes.  Reports 0, or ENOMEM
 * (the drawing is then left resolving nothing).
 */
int
paint_frames_resolve(
	const struct paint_scene *scene,
	paint_frame_lookup lookup,
	void *context,
	struct paint_drawing *drawing)
{
	int faces[TEXT_FACES];
	int face;
	int error;

	/* The scene's faces are the drawing's first. */
	for (face = 0; face < TEXT_FACES; face++) {
		drawing->faces[face] = scene->faces[face];
		drawing->adjust[face] = scene->adjust[face];
		faces[face] = face;
	}

	/* A scene without frame items is drawn as it is. */
	if (!scene->framed)
		return 0;

	/* The list, its canvas the scene's, with the frames' items in place of theirs. */
	drawing->resolved = 1;
	drawing->list.canvas_color = scene->list.canvas_color;
	drawing->list.canvas_own = scene->list.canvas_own;
	drawing->list.canvas_base = scene->list.canvas_base;
	drawing->list.width = scene->list.width;
	drawing->list.height = scene->list.height;
	error = scene_resolve(&scene->list, lookup, context, drawing, faces, 0, 0, 0, 0U, 1);
	if (error != 0) {
		paint_drawing_release(drawing);
		paint_drawing_init(drawing);
		for (face = 0; face < TEXT_FACES; face++) {
			drawing->faces[face] = scene->faces[face];
			drawing->adjust[face] = scene->adjust[face];
		}
		return error;
	}

	/* The runs of the drawing's items a renderer may pass over (none without memory: every item is walked). */
	scene_spans(&drawing->list);

	/* Succeeded: the drawing's list shows the frames too. */
	return 0;
}

/* The list a drawing draws: its own when it resolved frames, else the scene's. */
const struct paint_list *
paint_drawing_list(
	const struct paint_scene *scene,
	const struct paint_drawing *drawing)
{
	/* The resolved one, or the scene's. */
	if (drawing->resolved)
		return &drawing->list;
	return &scene->list;
}

/* Lets go of what a drawing holds (its list's items and the frames' scenes). */
void
paint_drawing_release(
	struct paint_drawing *drawing)
{
	struct paint_scene **held;
	size_t index;

	/* The scenes, then the items (they point into the scenes). */
	for (index = 0; index < drawing->held.count; index++) {
		held = wb_vector_at(&drawing->held, index);
		paint_scene_release(*held);
	}
	wb_vector_release(&drawing->held);
	wb_vector_release(&drawing->list.items);
	wb_arena_release(&drawing->list.arena);
	wb_vector_release(&drawing->list.frames);
	memset(drawing, 0, sizeof(*drawing));
}

/*
 * Copies a list's items into the drawing's, moved by dx and dy, with its
 * faces as faces maps them, each frame item replaced by its frame's scene
 * (no deeper than SCENE_FRAME_DEPTH).  The items of a frame take the pin of
 * the frame's item in the list of the page (pin; the page's own items keep
 * theirs): a frame's boxes are placed in the frame, which moves as one.
 * frame_ok says whether the frames above allow a layer below the window
 * (the frame's item has layer_ok): the videos of a frame it does not allow
 * are drawn by the page.
 */
static int
scene_resolve(
	const struct paint_list *list,
	paint_frame_lookup lookup,
	void *context,
	struct paint_drawing *drawing,
	const int *faces,
	layout_unit dx,
	layout_unit dy,
	unsigned depth,
	uint32_t pin,
	int frame_ok)
{
	const struct paint_item *source;
	struct paint_scene *frame;
	struct paint_item item;
	layout_unit scroll_x;
	layout_unit scroll_y;
	int inner[TEXT_FACES];
	size_t index;
	uint32_t canvas;
	int face;
	int error;

	for (index = 0; index < list->items.count; index++) {
		source = wb_vector_at(&list->items, index);
		item = *source;
		item.x += dx;
		item.y += dy;
		if (item.kind == PAINT_GROUP && item.transformed) {
			item.map_x += dx;
			item.map_y += dy;
		}

		/* A video inside a frame's document is shown by a layer only where the frame's item lets it, and its box moves as the frame's item does. */
		if (depth != 0) {
			item.layer_ok = item.layer_ok && frame_ok;
			item.pin = pin;
		}

		/* An item of the list itself (a text run's face as the drawing has it). */
		if (item.kind != PAINT_FRAME) {
			if (item.kind == PAINT_TEXT && item.font.face >= 0 && item.font.face < TEXT_FACES)
				item.font.face = faces[item.font.face];
			error = wb_vector_push(&drawing->list.items, &item);
			if (error != 0)
				return error;
			continue;
		}

		/* A view transition's picture, or a frame's scene a picture keeps: the list holds it. */
		if ((item.frame & PAINT_FRAME_HELD) != 0U) {
			error = scene_resolve_held(&item, lookup, context, drawing, depth);
			if (error != 0)
				return error;
			continue;
		}

		/* A frame: its latest scene, held by the drawing (none yet, or too deep, shows nothing). */
		if (depth >= SCENE_FRAME_DEPTH || lookup == NULL)
			continue;
		scroll_x = 0;
		scroll_y = 0;
		frame = lookup(context, item.frame, &scroll_x, &scroll_y);
		if (frame == NULL)
			continue;
		error = wb_vector_push(&drawing->held, &frame);
		if (error != 0) {
			paint_scene_release(frame);
			return error;
		}

		/* Its canvas, then its items, its web faces taken into the drawing's. */
		canvas = paint_frame_canvas(&frame->list, source->color);
		if ((canvas >> 24) != 0U) {
			memset(&item, 0, sizeof(item));
			item.kind = PAINT_RECT;
			item.x = source->x + dx;
			item.y = source->y + dy;
			item.width = source->width;
			item.height = source->height;
			item.color = canvas;
			item.pin = depth == 0 ? source->pin : pin;
			error = wb_vector_push(&drawing->list.items, &item);
			if (error != 0)
				return error;
		}
		for (face = 0; face < TEXT_FACES; face++)
			inner[face] = scene_face(drawing, frame, face);
		error = scene_resolve(&frame->list, lookup, context, drawing, inner, source->x + dx - scroll_x, source->y + dy - scroll_y, depth + 1U, depth == 0 ? source->pin : pin, frame_ok && source->layer_ok);
		if (error != 0)
			return error;
	}

	/* Succeeded: the items are copied. */
	return 0;
}

/*
 * Copies into the drawing the items of a scene a frame item holds (PAINT_FRAME_HELD): the scene's rectangle of the
 * item (fill) drawn over the item's, in a group that scales and fades it when the item is scaled or faded (the group
 * is the picture, drawn apart).  Its videos are drawn by the page: a picture has no layers.  0 or ENOMEM.
 */
static int
scene_resolve_held(
	const struct paint_item *held,
	paint_frame_lookup lookup,
	void *context,
	struct paint_drawing *drawing,
	unsigned depth)
{
	struct paint_scene *scene;
	struct paint_item item;
	struct paint_item *painted;
	int inner[TEXT_FACES];
	size_t first;
	size_t index;
	int faded;
	int face;
	int error;

	/* Nothing of a picture drawn over no area, taken of none, or too deep. */
	if (depth >= SCENE_FRAME_DEPTH || held->width == 0 || held->height == 0 || held->fill_width <= 0 || held->fill_height <= 0)
		return 0;

	/* The scene, held by the drawing. */
	scene = (struct paint_scene *)(uintptr_t)(held->frame & ~PAINT_FRAME_HELD);
	paint_scene_retain(scene);
	error = wb_vector_push(&drawing->held, &scene);
	if (error != 0) {
		paint_scene_release(scene);
		return error;
	}

	/* A group over the rectangle, when the picture is faded. */
	faded = held->faded && held->fade < 1.0f;
	if (faded) {
		memset(&item, 0, sizeof(item));
		item.kind = PAINT_GROUP;
		item.x = held->x;
		item.y = held->y;
		item.width = held->width;
		item.height = held->height;
		item.pin = held->pin;
		item.faded = 1;
		item.fade = held->fade;
		error = wb_vector_push(&drawing->list.items, &item);
		if (error != 0)
			return error;
	}

	/* A frame's canvas, under its items (a picture has none). */
	first = drawing->list.items.count;
	if ((scene->list.canvas_own >> 24) != 0U) {
		memset(&item, 0, sizeof(item));
		item.kind = PAINT_RECT;
		item.x = held->x;
		item.y = held->y;
		item.width = held->fill_width;
		item.height = held->fill_height;
		item.color = scene->list.canvas_own;
		item.pin = held->pin;
		error = wb_vector_push(&drawing->list.items, &item);
		if (error != 0)
			return error;
	}

	/* Its items, its web faces taken into the drawing's. */
	for (face = 0; face < TEXT_FACES; face++)
		inner[face] = scene_face(drawing, scene, face);
	error = scene_resolve(&scene->list, lookup, context, drawing, inner, held->x - held->fill_x, held->y - held->fill_y, depth + 1U, held->pin, 0);
	if (error != 0)
		return error;

	/* A picture's videos are drawn in it: no layer below the window shows one. */
	for (index = first; index < drawing->list.items.count; index++) {
		painted = wb_vector_at(&drawing->list.items, index);
		painted->layer_ok = 0;
	}

	/* Its items as the rectangle scales them about its corner, as a box's own scale scales what it paints. */
	if (held->width != held->fill_width || held->height != held->fill_height) {
		error = paint_list_scale(&drawing->list, first, (float)held->width / (float)held->fill_width,
		    (float)held->height / (float)held->fill_height, held->x, held->y);
		if (error != 0)
			return error;
	}

	/* The end of the group. */
	if (faded) {
		memset(&item, 0, sizeof(item));
		item.kind = PAINT_GROUP_END;
		error = wb_vector_push(&drawing->list.items, &item);
		if (error != 0)
			return error;
	}
	return 0;
}

/*
 * Resolves the pictures a list of the caller's holds (PAINT_FRAME_HELD) into a drawing, which the caller has
 * initialized and keeps until what is drawn from the list is done: the list's items with each such item replaced by
 * its scene's, its faces text's and the pictures' web faces put in the ones text leaves free.  A list holding none is
 * not resolved (it is drawn as it is).  Reports 0, or ENOMEM (the drawing then resolves nothing).
 */
int
paint_list_open_held(
	const struct paint_list *list,
	const struct text_system *text,
	struct paint_drawing *drawing)
{
	const struct paint_item *item;
	struct text_bytes *bytes;
	int faces[TEXT_FACES];
	size_t index;
	int face;
	int held;
	int error;

	/* Only a list that holds a scene. */
	held = 0;
	for (index = 0; index < list->items.count && !held; index++) {
		item = wb_vector_at(&list->items, index);
		held = item->kind == PAINT_FRAME && (item->frame & PAINT_FRAME_HELD) != 0U;
	}
	if (!held)
		return 0;

	/* The text system's faces are the drawing's first (it holds them while the drawing is used). */
	for (face = 0; face < TEXT_FACES; face++) {
		bytes = text_face_bytes(text, face);
		drawing->faces[face] = bytes;
		text_bytes_release(bytes);
		text_face_adjust(text, face, &drawing->adjust[face]);
		faces[face] = face;
	}

	/* The list, with the pictures' items in place of the items holding them. */
	drawing->resolved = 1;
	drawing->list.canvas_color = list->canvas_color;
	drawing->list.canvas_own = list->canvas_own;
	drawing->list.canvas_base = list->canvas_base;
	drawing->list.width = list->width;
	drawing->list.height = list->height;
	error = scene_resolve(list, NULL, NULL, drawing, faces, 0, 0, 0, 0U, 1);
	if (error != 0) {
		paint_drawing_release(drawing);
		paint_drawing_init(drawing);
		return error;
	}

	/* The runs of the drawing's items a renderer may pass over. */
	scene_spans(&drawing->list);
	return 0;
}

/*
 * Gives the drawing's face for a face of a frame's scene: a base face is
 * the same; a web face is the drawing's that has the same font file and
 * overrides, or
 * a free web face of the drawing it is put in, or the sans face when none
 * is free.
 */
static int
scene_face(
	struct paint_drawing *drawing,
	const struct paint_scene *scene,
	int face)
{
	int slot;
	int differs;

	/* The base faces are the view's in every scene. */
	if (face < TEXT_FACE_WEB || scene->faces[face] == NULL)
		return face;

	/* The same file, or a free face. */
	for (slot = TEXT_FACE_WEB; slot < TEXT_FACES; slot++) {
		if (drawing->faces[slot] != scene->faces[face])
			continue;
		differs = memcmp(&drawing->adjust[slot], &scene->adjust[face], sizeof(scene->adjust[face]));
		if (differs == 0)
			return slot;
	}
	for (slot = TEXT_FACE_WEB; slot < TEXT_FACES; slot++) {
		if (drawing->faces[slot] == NULL) {
			drawing->faces[slot] = scene->faces[face];
			drawing->adjust[slot] = scene->adjust[face];
			return slot;
		}
	}

	/* None free. */
	return TEXT_FACE_SANS;
}

/* Lets go of a scene's holds on the records of its pictures that stopped waiting (the last frees one with its pixels). */
static void
scene_pictures_release(
	struct paint_scene *scene)
{
	struct paint_scene_picture *picture;
	size_t index;

	/* Each record, then the table of them. */
	for (index = 0; index < scene->pictures.count; index++) {
		picture = *(struct paint_scene_picture **)wb_vector_at(&scene->pictures, index);
		if (portable_atomic_sub_fetch(&picture->refs, 1U, PORTABLE_ACQ_REL) != 0U)
			continue;
		img_hold_release(picture->hold);
		free(picture);
	}
	wb_vector_release(&scene->pictures);
}

/* Holds for a renewed scene the records of old's pictures that stopped waiting.  0, or ENOMEM. */
static int
scene_pictures_take(
	struct paint_scene *scene,
	const struct paint_scene *old)
{
	struct paint_scene_picture *picture;
	size_t index;
	int error;

	/* Each one, held once more. */
	for (index = 0; index < old->pictures.count; index++) {
		picture = *(struct paint_scene_picture **)wb_vector_at(&old->pictures, index);
		error = wb_vector_push(&scene->pictures, &picture);
		if (error != 0)
			return error;
		portable_atomic_fetch_add(&picture->refs, 1U, PORTABLE_RELAXED);
	}
	return 0;
}
