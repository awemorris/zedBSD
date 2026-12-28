/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The view's side of the lines of the times of a page's loading
 * (view/watch.h).
 *
 * A committed frame is told apart from the one before by its items: each
 * item the viewport shows has two keys, one of its kind and its place in
 * whole pixels (layout) and one that adds what it draws (content: the
 * glyphs, the colors, the picture).  The keys of a frame are kept sorted, and
 * the items whose key only one of the two frames has are the change, counted
 * by the pixels of their rectangles.
 */

#include "view/watch.h"
#include "base/base.h"
#include "base/stats.h"
#include "base/watch.h"
#include "paint/paint.h"
#include "svg/svg-filter-program.h"
#include "userland/desktop/portable.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The 64-bit FNV-1a's starting value and prime. */
#define WATCH_FNV_BASIS		UINT64_C(0xcbf29ce484222325)
#define WATCH_FNV_PRIME		UINT64_C(0x100000001b3)

/* The least size of a picture that counts as a thumbnail, in pixels. */
#define WATCH_THUMB_WIDTH	120
#define WATCH_THUMB_HEIGHT	60

/*
 * The least change that ends the stillness, in pixels: of places (an icon
 * that came), and of what is drawn in the same places (not a clock that
 * counts or a caret).
 */
#define WATCH_STILL_LAYOUT	400
#define WATCH_STILL_CONTENT	2048

/* The least time between two looks at the page's elements, in microseconds. */
#define WATCH_LOOK_US		200000

/* The least time between two looks while the page is to be laid out again, in microseconds. */
#define WATCH_AGAIN_US		20000

/* How long the viewport stands still before the link to click is looked for, in microseconds. */
#define WATCH_LINK_US		1000000

/* The least time between two lines of a media that goes on, in microseconds. */
#define WATCH_MEDIA_US		1000000

/* A wait of the script thread shorter than this has no line, in microseconds. */
#define WATCH_IDLE_US		5000

/* The looks take at most one part in so many of the time: a look that took long puts the next one off. */
#define WATCH_LOOK_SHARE	32

/* One look at the elements in so many has a line of their cost so far. */
#define WATCH_LOOKS_TOLD	20U

/* A rectangle in the viewport's pixels: its edges. */
struct watch_box {
	int left;
	int top;
	int right;
	int bottom;
};

/* One key of a frame: the hash of an item, and the part of its rectangle the viewport shows. */
struct watch_key {
	uint64_t hash;
	struct watch_box box;
};

/* The keys of the items one frame shows, sorted by hash: of the places (layout) and of what is drawn (content). */
struct watch_frame {
	struct wb_vector layout;
	struct wb_vector content;
};

/*
 * What the lines need to remember of a view.  The script thread's alone but
 * for the fields read and written atomically: serial_told (the latest frame
 * with a commit line) and serial_shown (the latest with a present line, the
 * drawing thread's), presented and presented_us (the latest frame presented,
 * with or without a line, and when), and the times the program asks
 * (changed_us, when the viewport last changed, 0 before anything of the page
 * asked for was shown; round_us, when the script thread last came by;
 * known_us, when the last look that could tell the places was; waits,
 * whether pictures of the viewport were waited for then; play_us, when the
 * player began to play since the last press, 0 not yet).  The program's
 * thread writes changed_us and play_us too, as it asks for a load or
 * presses.
 *
 * frames holds the frame before and the one being read, current telling
 * which is the one before, and lineage and scroll_y tell its list and its
 * place.  spent_us is what the comparing of frames took.  look_us is when the
 * next look at the elements may come, and look_cost_us what all of them
 * took.
 *
 * serial is the page shown at the last round, navigating whether a load was
 * asked for or went on since then, texts whether a text was ever shown, and
 * told whether the pictures of the page had a line.
 *
 * out are the rectangles left out, as the last look that could tell them
 * saw them: where the elements stood at the frame before.  A frame is
 * compared before the page is looked at again, so an element that went is
 * still left out of the frame it went in, and no longer of the next.
 */
struct view_watch {
	struct watch_frame frames[2];
	int current;
	int64_t nav;
	uint64_t lineage;
	layout_unit scroll_y;
	int64_t spent_us;
	unsigned waiting;
	int video;
	struct watch_box out[PAGE_WATCH_OUT_MAX];
	unsigned out_count;
	uint32_t serial;
	int navigating;
	int texts;
	int told;
	struct page_watch seen;
	int64_t look_us;
	int64_t look_cost_us;
	unsigned looks;
	int64_t link_us;
	int64_t media_us[PAGE_WATCH_MEDIA_MAX];
	double play_from;
	uint64_t serial_told;
	uint64_t serial_shown;
	uint64_t presented;
	int64_t presented_us;
	int64_t changed_us;
	int64_t round_us;
	int64_t known_us;
	int64_t play_us;
	int waits;
};

/* What a frame showed, counted while its items are read. */
struct watch_count {
	unsigned items;
	unsigned text;
	unsigned images;
	unsigned waiting;
	unsigned thumbs;
	unsigned frames;
	int video;
};

static void watch_read(struct view_watch *watch, struct watch_frame *frame, const struct view_commit *commit, struct watch_count *count);
static void watch_item(struct watch_frame *frame, const struct paint_item *item, const struct watch_box *box, uint64_t group, struct watch_count *count);
static int watch_item_box(const struct paint_item *item, layout_unit scroll_y, const struct watch_box *clip, struct watch_box *box);
static uint64_t watch_mix(uint64_t hash, uint64_t value);
static uint64_t watch_mix_group(uint64_t hash, const struct paint_item *item);
static int watch_key_order(const void *left, const void *right);
static int64_t watch_differ(const struct view_watch *watch, const struct wb_vector *before, const struct wb_vector *after);
static int64_t watch_key_pixels(const struct view_watch *watch, const struct watch_key *key);
static void watch_loading(struct view_watch *watch, uint32_t serial, int loading, int64_t now);
static void watch_pictures(struct view_watch *watch, const struct page_watch *seen, int64_t now);
static void watch_media_told(struct view_watch *watch, const struct page_watch *seen, int64_t now);

/*
 * Makes the memory of a view's lines, or NULL (not asked for, or no memory:
 * the lines are then only the engine's others).
 */
struct view_watch *
view_watch_create(void)
{
	struct view_watch *watch;
	unsigned index;
	int asked;

	/* Nothing unless asked for. */
	asked = wb_watch_on();
	if (!asked)
		return NULL;

	/* Two frames without items. */
	watch = calloc(1, sizeof(*watch));
	if (watch == NULL)
		return NULL;
	for (index = 0; index < 2U; index++) {
		wb_vector_init(&watch->frames[index].layout, sizeof(struct watch_key));
		wb_vector_init(&watch->frames[index].content, sizeof(struct watch_key));
	}

	/* Succeeded: no navigation is known yet, and no video was seen. */
	watch->nav = -1;
	watch->play_from = -1.0;
	return watch;
}

/*
 * Frees the memory of a view's lines (NULL: none).
 */
void
view_watch_destroy(
	struct view_watch *watch)
{
	unsigned index;

	/* Never made. */
	if (watch == NULL)
		return;

	/* The keys, and the rest. */
	for (index = 0; index < 2U; index++) {
		wb_vector_release(&watch->frames[index].layout);
		wb_vector_release(&watch->frames[index].content);
	}
	free(watch);
}

/*
 * Tells of a button's press as the page is given it: the player's playing
 * is waited for anew.
 */
void
view_watch_input(
	struct view_watch *watch,
	int64_t made_us)
{
	int64_t now;

	/* The line, and the player as if it had not played. */
	now = wb_stats_now_us();
	wb_watch_line("input at=%lld run=%lld", (long long)made_us, (long long)now);
	portable_atomic_store(&watch->play_us, 0, PORTABLE_RELAXED);
	watch->play_from = -1.0;

	/* The stillness counts from the press: what it changes has not come yet. */
	view_watch_pressed(watch);
}

/*
 * Counts the stillness anew from a press of a button or a key, on the
 * program's thread as it is queued and on the script thread as the page is
 * given it.
 */
void
view_watch_pressed(
	struct view_watch *watch)
{
	int64_t changed;

	/* Nothing of the page asked for was shown yet: its stillness has not begun. */
	changed = portable_atomic_load(&watch->changed_us, PORTABLE_RELAXED);
	if (changed == 0)
		return;
	portable_atomic_store(&watch->changed_us, wb_stats_now_us(), PORTABLE_RELAXED);
}

/*
 * Ends the stillness and the playing of the page shown, on the program's
 * thread, as a load is asked for: neither is the page's to come.
 */
void
view_watch_left(
	struct view_watch *watch)
{
	/* As before anything was shown. */
	portable_atomic_store(&watch->changed_us, 0, PORTABLE_RELAXED);
	portable_atomic_store(&watch->play_us, 0, PORTABLE_RELAXED);
}

/*
 * Notes that the script thread carries out a load: the stillness begins at
 * the first text of its page, or anew when no page comes of it.
 */
void
view_watch_navigate(
	struct view_watch *watch)
{
	/* The next round looks what became of it. */
	watch->navigating = 1;
}

/*
 * Tells of a wait of the script thread that is long enough to matter.
 */
void
view_watch_idle(
	int64_t from_us,
	int64_t to_us)
{
	/* A short wait has no line. */
	if (to_us - from_us < WATCH_IDLE_US)
		return;
	wb_watch_line("idle from=%lld to=%lld", (long long)from_us, (long long)to_us);
}

/*
 * Tells what a committed frame changed of what the viewport shows (shown:
 * the window showed its picture already).  A frame that changed nothing has
 * no line.
 */
void
view_watch_commit(
	struct view_watch *watch,
	const struct view_commit *commit,
	int shown)
{
	struct watch_frame *before;
	struct watch_frame *after;
	struct watch_count count;
	int64_t began;
	int64_t ended;
	int64_t content;
	int64_t layout;
	int64_t shown_us;
	int64_t still_us;
	uint64_t presented;
	int changed;

	/* The first frame of a navigation. */
	began = wb_stats_now_us();
	if (commit->nav != watch->nav) {
		wb_watch_line("nav at=%lld nav=%lld rules=%d", (long long)began, (long long)commit->nav, VIEW_WATCH_RULES);
		watch->nav = commit->nav;
		watch->lineage = 0;
	}

	/* The list of the frame before at the same scroll, with only its canvases drawn again, shows nothing new (unless a picture was waited for). */
	if (commit->scene->list.lineage != 0 && commit->scene->list.lineage == watch->lineage && commit->scroll_y == watch->scroll_y && watch->waiting == 0U)
		return;
	watch->lineage = commit->scene->list.lineage;
	watch->scroll_y = commit->scroll_y;

	/* The items it shows, against the frame before. */
	before = &watch->frames[watch->current];
	after = &watch->frames[1 - watch->current];
	watch_read(watch, after, commit, &count);
	layout = watch_differ(watch, &before->layout, &after->layout);
	content = watch_differ(watch, &before->content, &after->content);
	watch->current = 1 - watch->current;

	/* Whether anything a line tells changed. */
	changed = 0;
	if (layout != 0 || content != 0)
		changed = 1;
	if (count.waiting != watch->waiting || count.video != watch->video)
		changed = 1;
	watch->waiting = count.waiting;
	watch->video = count.video;
	ended = wb_stats_now_us();
	watch->spent_us += ended - began;

	/* The stillness ends at a change that is large enough, once the page shows some text; the first text of a page begins it. */
	still_us = portable_atomic_load(&watch->changed_us, PORTABLE_RELAXED);
	if (count.text != 0U) {
		watch->texts = 1;
		if (still_us == 0 || layout >= WATCH_STILL_LAYOUT || content >= WATCH_STILL_CONTENT)
			portable_atomic_store(&watch->changed_us, ended, PORTABLE_RELAXED);
	}
	if (!changed)
		return;

	/* The line, and the frame whose present is to be told. */
	wb_watch_line("commit at=%lld serial=%llu shown=%d nav=%lld items=%u text=%u images=%u waiting=%u thumbs=%u video=%d frames=%u content=%lld layout=%lld cost=%lld spent=%lld",
		      (long long)ended,
		      (unsigned long long)commit->serial,
		      shown,
		      (long long)commit->nav,
		      count.items,
		      count.text,
		      count.images,
		      count.waiting,
		      count.thumbs,
		      count.video,
		      count.frames,
		      (long long)content,
		      (long long)layout,
		      (long long)(ended - began),
		      (long long)watch->spent_us);
	portable_atomic_store(&watch->serial_told, commit->serial, PORTABLE_SEQ_CST);

	/* The drawing thread may have presented it while it was being read (a line told twice is the same present). */
	presented = portable_atomic_load(&watch->presented, PORTABLE_SEQ_CST);
	if (presented >= commit->serial) {
		shown_us = portable_atomic_load(&watch->presented_us, PORTABLE_RELAXED);
		wb_watch_line("present at=%lld serial=%llu", (long long)shown_us, (unsigned long long)commit->serial);
	}
}

/*
 * Looks at the page's elements now and then, on the script thread with
 * nothing of a task under way.  serial is the number of the page shown and
 * loading whether another is on its way.  Reports 1 with the console line of
 * the place of the link to click (rect, VIEW_WATCH_RECT_MAX bytes) when the
 * viewport has just stood still for a while, or 0.
 */
int
view_watch_round(
	struct view_watch *watch,
	struct page *page,
	uint32_t serial,
	int loading,
	char *rect)
{
	struct page_watch seen;
	double link[4];
	int64_t now;
	int64_t ended;
	int64_t changed;
	int found;

	/* What became of a load, then that the thread came by. */
	now = wb_stats_now_us();
	watch_loading(watch, serial, loading, now);
	portable_atomic_store(&watch->round_us, now, PORTABLE_RELAXED);
	if (page == NULL || now < watch->look_us)
		return 0;

	/* The elements, and how long the look took. */
	page_watch_look(page, &seen);
	ended = wb_stats_now_us();
	watch->look_us = ended + (ended - now) * WATCH_LOOK_SHARE;
	if (seen.known && watch->look_us < ended + WATCH_LOOK_US)
		watch->look_us = ended + WATCH_LOOK_US;
	if (!seen.known && watch->look_us < ended + WATCH_AGAIN_US)
		watch->look_us = ended + WATCH_AGAIN_US;
	watch->look_cost_us += ended - now;
	if (watch->looks % WATCH_LOOKS_TOLD == 0U)
		wb_watch_line("look at=%lld looks=%u cost=%lld", (long long)ended, watch->looks + 1U, (long long)watch->look_cost_us);
	watch->looks++;

	/* The videos. */
	watch_media_told(watch, &seen, ended);
	memcpy(watch->seen.media, seen.media, sizeof(seen.media));
	watch->seen.media_count = seen.media_count;

	/* A look that could not tell the places leaves what the one before told, and the link for later. */
	if (!seen.known)
		return 0;

	/* The pictures and the elements left out. */
	watch_pictures(watch, &seen, ended);

	/* The link to click, once for each stillness. */
	changed = portable_atomic_load(&watch->changed_us, PORTABLE_RELAXED);
	if (changed == 0 || changed == watch->link_us || ended - changed < WATCH_LINK_US)
		return 0;
	watch->link_us = changed;
	found = page_watch_link(page, link);
	if (!found)
		return 0;

	/* Succeeded: the line of its place. */
	(void)snprintf(rect, VIEW_WATCH_RECT_MAX, "@@RECT watch-link %.1f %.1f %.1f %.1f", link[0], link[1], link[2], link[3]);
	return 1;
}

/*
 * Tells of a present, on the drawing thread: the first of each frame since
 * the last that had a commit line and was not shown yet.
 */
void
view_watch_presented(
	struct view_watch *watch,
	uint64_t serial,
	int64_t at_us)
{
	uint64_t told;
	uint64_t shown;

	/* The latest presented, for a frame whose line is still being made. */
	portable_atomic_store(&watch->presented_us, at_us, PORTABLE_RELAXED);
	portable_atomic_store(&watch->presented, serial, PORTABLE_SEQ_CST);

	/* Every frame with a line was shown already, or this one was. */
	told = portable_atomic_load(&watch->serial_told, PORTABLE_SEQ_CST);
	shown = portable_atomic_load(&watch->serial_shown, PORTABLE_RELAXED);
	if (shown >= told || serial <= shown)
		return;

	/* The line. */
	portable_atomic_store(&watch->serial_shown, serial, PORTABLE_RELAXED);
	wb_watch_line("present at=%lld serial=%llu", (long long)at_us, (unsigned long long)serial);
}

/*
 * Tells the program how long the viewport has stood still, up to when the
 * script thread last came by (-1 before the page asked for showed a text; 0
 * while a picture is waited for, or no look since the change could tell
 * whether one is), and how long the player has played since the last press
 * (-1: it has not).
 */
void
view_watch_times(
	const struct view_watch *watch,
	int64_t *still_ms,
	int64_t *play_ms)
{
	int64_t changed;
	int64_t round;
	int64_t known;
	int64_t play;
	int waits;

	/* The stillness. */
	*still_ms = -1;
	changed = portable_atomic_load(&watch->changed_us, PORTABLE_RELAXED);
	round = portable_atomic_load(&watch->round_us, PORTABLE_RELAXED);
	known = portable_atomic_load(&watch->known_us, PORTABLE_ACQUIRE);
	waits = portable_atomic_load(&watch->waits, PORTABLE_RELAXED);
	if (changed != 0) {
		*still_ms = 0;
		if (known > changed && round > changed && !waits)
			*still_ms = (round - changed) / 1000;
	}

	/* The playing. */
	*play_ms = -1;
	play = portable_atomic_load(&watch->play_us, PORTABLE_RELAXED);
	if (play != 0)
		*play_ms = (wb_stats_now_us() - play) / 1000;
}

/* Reads the items a frame shows into its sorted keys, and counts them. */
static void
watch_read(
	struct view_watch *watch,
	struct watch_frame *frame,
	const struct view_commit *commit,
	struct watch_count *count)
{
	struct watch_box clips[PAINT_CLIP_DEPTH];
	uint64_t groups[PAINT_CLIP_DEPTH];
	const struct paint_list *list;
	const struct paint_item *item;
	struct watch_box view;
	struct watch_box box;
	const struct watch_box *clip;
	uint64_t group;
	size_t index;
	unsigned clip_depth;
	unsigned group_depth;
	int inside;

	UNUSED_PARAMETER(watch);

	/* A frame without items yet, and the viewport. */
	memset(count, 0, sizeof(*count));
	wb_vector_clear(&frame->layout);
	wb_vector_clear(&frame->content);
	view.left = 0;
	view.top = 0;
	view.right = (int)commit->width;
	view.bottom = (int)commit->height;

	/* Each item, inside the clips and the groups open at it (those deeper than the renderers keep do not cut). */
	list = &commit->scene->list;
	clip_depth = 0U;
	group_depth = 0U;
	for (index = 0; index < list->items.count; index++) {
		item = wb_vector_at(&list->items, index);
		clip = &view;
		if (clip_depth != 0U && clip_depth <= PAINT_CLIP_DEPTH)
			clip = &clips[clip_depth - 1U];

		/* A clip or a group that ends. */
		if (item->kind == PAINT_UNCLIP) {
			if (clip_depth != 0U)
				clip_depth--;
			continue;
		}
		if (item->kind == PAINT_GROUP_END) {
			if (group_depth != 0U)
				group_depth--;
			continue;
		}

		/* A clip that begins: what the one around it leaves of it, on the axes it cuts. */
		if (item->kind == PAINT_CLIP) {
			inside = watch_item_box(item, commit->scroll_y, clip, &box);
			if (!inside)
				memset(&box, 0, sizeof(box));
			if ((item->open & PAINT_CLIP_OPEN_X) != 0U || (item->open & PAINT_CLIP_OPEN_Y) != 0U)
				box = *clip;
			if (clip_depth < PAINT_CLIP_DEPTH)
				clips[clip_depth] = box;
			clip_depth++;
			continue;
		}

		/* A group that begins: what it does to its items is part of what they draw. */
		group = 0;
		if (group_depth != 0U && group_depth <= PAINT_CLIP_DEPTH)
			group = groups[group_depth - 1U];
		if (item->kind == PAINT_GROUP) {
			if (group_depth < PAINT_CLIP_DEPTH)
				groups[group_depth] = watch_mix_group(group, item);
			group_depth++;
			continue;
		}

		/* An item the viewport shows. */
		inside = watch_item_box(item, commit->scroll_y, clip, &box);
		if (inside)
			watch_item(frame, item, &box, group, count);
	}

	/* The keys in order. */
	if (frame->layout.count != 0)
		qsort(frame->layout.items, frame->layout.count, sizeof(struct watch_key), watch_key_order);
	if (frame->content.count != 0)
		qsort(frame->content.items, frame->content.count, sizeof(struct watch_key), watch_key_order);
}

/* Counts one item the viewport shows and adds its keys (a video, a canvas and a frame of another agent have none). */
static void
watch_item(
	struct watch_frame *frame,
	const struct paint_item *item,
	const struct watch_box *box,
	uint64_t group,
	struct watch_count *count)
{
	struct watch_key key;
	uint64_t content;
	size_t index;
	int ready;

	/* A video: its picture, or the hole a layer below the window shows through. */
	count->items++;
	if (item->kind == PAINT_VIDEO) {
		count->video = 2;
		return;
	}
	if (item->kind == PAINT_IMAGE && (item->layer != 0 || (item->image != NULL && item->image->layer != 0))) {
		if (count->video == 0 && item->image != NULL && img_bitmap_drawn(item->image))
			count->video = 1;
		return;
	}

	/* A canvas, whose picture the page draws again, and a frame of another agent, which commits apart. */
	if (item->live)
		return;
	if (item->kind == PAINT_FRAME) {
		count->frames++;
		return;
	}

	/* The place, in whole pixels as the viewport shows it. */
	key.box = *box;
	key.hash = watch_mix(WATCH_FNV_BASIS, (uint64_t)item->kind);
	key.hash = watch_mix(key.hash, (uint64_t)(uint32_t)box->left | (uint64_t)(uint32_t)box->top << 32);
	key.hash = watch_mix(key.hash, (uint64_t)(uint32_t)box->right | (uint64_t)(uint32_t)box->bottom << 32);
	(void)wb_vector_push(&frame->layout, &key);

	/* What it draws there: its color and its group's effects, */
	content = watch_mix(key.hash, (uint64_t)item->color);
	content = watch_mix(content, group);

	/* its glyphs, */
	if (item->kind == PAINT_TEXT && item->glyph_count != 0) {
		count->text++;
		for (index = 0; index < item->glyph_count; index++)
			content = watch_mix(content, (uint64_t)item->glyphs[index].code_point);
	}

	/* and its picture, once it has pixels. */
	if (item->kind == PAINT_IMAGE && item->image != NULL) {
		ready = img_bitmap_drawn(item->image);
		if (ready) {
			count->images++;
			content = watch_mix(content, item->image->serial);
			if (!item->image->vector && !item->tint && box->right - box->left >= WATCH_THUMB_WIDTH && box->bottom - box->top >= WATCH_THUMB_HEIGHT)
				count->thumbs++;
		} else {
			count->waiting++;
		}
	}
	key.hash = content;
	(void)wb_vector_push(&frame->content, &key);
}

/* Finds the part of an item's rectangle a clip shows, in the viewport's pixels: 1 with it, or 0 when it shows none. */
static int
watch_item_box(
	const struct paint_item *item,
	layout_unit scroll_y,
	const struct watch_box *clip,
	struct watch_box *box)
{
	int64_t left;
	int64_t top;
	int64_t right;
	int64_t bottom;
	int64_t size;

	/* The rectangle the item gives; a horizontal text stands on its baseline, a vertical one goes down from its place. */
	left = (int64_t)item->x;
	top = (int64_t)item->y - (int64_t)scroll_y;
	right = left + (int64_t)item->width;
	bottom = top + (int64_t)item->height;
	if (item->kind == PAINT_TEXT) {
		size = (int64_t)(item->font.size * (float)LAYOUT_UNIT);
		if (item->vertical) {
			right = left + size;
			bottom = top + (int64_t)item->width;
		} else {
			bottom = top;
			top -= size;
		}
	}

	/* In whole pixels, cut to the clip. */
	box->left = (int)((left + LAYOUT_UNIT / 2) >> 6);
	box->top = (int)((top + LAYOUT_UNIT / 2) >> 6);
	box->right = (int)((right + LAYOUT_UNIT / 2) >> 6);
	box->bottom = (int)((bottom + LAYOUT_UNIT / 2) >> 6);
	if (box->left < clip->left)
		box->left = clip->left;
	if (box->top < clip->top)
		box->top = clip->top;
	if (box->right > clip->right)
		box->right = clip->right;
	if (box->bottom > clip->bottom)
		box->bottom = clip->bottom;

	/* Nothing of it is shown. */
	if (box->left >= box->right || box->top >= box->bottom)
		return 0;
	return 1;
}

/* Adds a value to a hash (FNV-1a over the value's two halves). */
static uint64_t
watch_mix(
	uint64_t hash,
	uint64_t value)
{
	/* The low half, then the high one. */
	hash = (hash ^ (value & 0xffffffffU)) * WATCH_FNV_PRIME;
	hash = (hash ^ (value >> 32)) * WATCH_FNV_PRIME;
	return hash ^ (hash >> 29);
}

/* Adds what a group does to its items to the hash of the group around it: its fade, its blend and its map. */
static uint64_t
watch_mix_group(
	uint64_t hash,
	const struct paint_item *item)
{
	const struct svg_filter_program *program;
	uint32_t bits;
	unsigned index;
	size_t at;

	/* The fade, the blend and the number of filters. */
	hash = watch_mix(hash, (uint64_t)item->color | (uint64_t)item->blend << 32);
	hash = watch_mix(hash, (uint64_t)(unsigned)item->filter_count);

	/* A <filter>'s program, where its lengths are from and the opacity of its pixels. */
	for (index = 0; index < (unsigned)item->filter_count; index++) {
		program = item->filters[index].program;
		if (program == NULL)
			continue;
		for (at = 0; at < program->bytes; at++)
			hash = watch_mix(hash, (uint64_t)((const unsigned char *)program)[at]);
		hash = watch_mix(hash, (uint64_t)(uint32_t)item->filter_x | (uint64_t)(uint32_t)item->filter_y << 32);
		memcpy(&bits, &item->filter_fade, sizeof(bits));
		hash = watch_mix(hash, (uint64_t)bits);
	}
	if (!item->transformed)
		return hash;

	/* The map, by the bits of its numbers, and the point it is about. */
	for (index = 0; index < 4U; index++) {
		memcpy(&bits, &item->map[index], sizeof(bits));
		hash = watch_mix(hash, (uint64_t)bits);
	}
	hash = watch_mix(hash, (uint64_t)(uint32_t)item->map_x | (uint64_t)(uint32_t)item->map_y << 32);
	return hash;
}

/* Orders two keys by their hashes (qsort). */
static int
watch_key_order(
	const void *left,
	const void *right)
{
	const struct watch_key *first;
	const struct watch_key *second;

	first = left;
	second = right;
	if (first->hash < second->hash)
		return -1;
	if (first->hash > second->hash)
		return 1;
	return 0;
}

/* Adds up the pixels of the keys only one of two sorted tables has. */
static int64_t
watch_differ(
	const struct view_watch *watch,
	const struct wb_vector *before,
	const struct wb_vector *after)
{
	const struct watch_key *old_keys;
	const struct watch_key *new_keys;
	size_t old_index;
	size_t new_index;
	int64_t pixels;

	/* Walks both in the order of their hashes. */
	old_keys = (const struct watch_key *)before->items;
	new_keys = (const struct watch_key *)after->items;
	old_index = 0;
	new_index = 0;
	pixels = 0;
	while (old_index < before->count || new_index < after->count) {
		if (new_index >= after->count) {
			/* The rest went. */
			pixels += watch_key_pixels(watch, &old_keys[old_index]);
			old_index++;
		} else if (old_index >= before->count) {
			/* The rest came. */
			pixels += watch_key_pixels(watch, &new_keys[new_index]);
			new_index++;
		} else if (old_keys[old_index].hash < new_keys[new_index].hash) {
			/* One that went. */
			pixels += watch_key_pixels(watch, &old_keys[old_index]);
			old_index++;
		} else if (old_keys[old_index].hash > new_keys[new_index].hash) {
			/* One that came. */
			pixels += watch_key_pixels(watch, &new_keys[new_index]);
			new_index++;
		} else {
			/* One both have. */
			old_index++;
			new_index++;
		}
	}

	/* The pixels' worth of the change. */
	return pixels;
}

/* Counts the pixels of a key's rectangle, none for one inside an element left out. */
static int64_t
watch_key_pixels(
	const struct view_watch *watch,
	const struct watch_key *key)
{
	const struct watch_box *out;
	unsigned index;

	/* Inside an element left out. */
	for (index = 0; index < watch->out_count; index++) {
		out = &watch->out[index];
		if (key->box.left >= out->left && key->box.right <= out->right &&
		    key->box.top >= out->top && key->box.bottom <= out->bottom)
			return 0;
	}

	/* Its pixels. */
	return (int64_t)(key->box.right - key->box.left) * (int64_t)(key->box.bottom - key->box.top);
}

/* Follows a load: nothing stands still and no player plays while a page is on its way, and the page that came is seen for the first time. */
static void
watch_loading(
	struct view_watch *watch,
	uint32_t serial,
	int loading,
	int64_t now)
{
	int64_t changed;
	int same;

	/* Another page is shown: nothing of it was told. */
	same = serial == watch->serial;
	if (!same) {
		watch->serial = serial;
		watch->told = 0;
		watch->seen.media_count = 0;
		portable_atomic_store(&watch->known_us, 0, PORTABLE_RELAXED);
	}

	/* The page to come is not shown yet. */
	if (loading || !same) {
		portable_atomic_store(&watch->play_us, 0, PORTABLE_RELAXED);
		watch->play_from = -1.0;
	}
	if (loading) {
		watch->navigating = 1;
		portable_atomic_store(&watch->changed_us, 0, PORTABLE_RELAXED);
		return;
	}
	if (!watch->navigating)
		return;
	watch->navigating = 0;

	/* A load no page came of (a place in the page, a download) leaves the one shown, which stands still from now. */
	changed = portable_atomic_load(&watch->changed_us, PORTABLE_RELAXED);
	if (same && changed == 0 && watch->texts)
		portable_atomic_store(&watch->changed_us, now, PORTABLE_RELAXED);
}

/* Takes what a look told of the pictures in the viewport, with a line when it is new, and of the elements left out. */
static void
watch_pictures(
	struct view_watch *watch,
	const struct page_watch *seen,
	int64_t now)
{
	unsigned index;

	/* The pictures, when their counts changed or a page has none yet. */
	if (!watch->told ||
	    seen->images != watch->seen.images ||
	    seen->missing != watch->seen.missing ||
	    seen->blank != watch->seen.blank ||
	    seen->failed != watch->seen.failed ||
	    seen->out_count != watch->seen.out_count) {
		wb_watch_line("page at=%lld images=%u missing=%u blank=%u failed=%u out=%u",
			      (long long)now,
			      seen->images,
			      seen->missing,
			      seen->blank,
			      seen->failed,
			      seen->out_count);
	}
	watch->told = 1;
	watch->seen = *seen;

	/* Whether some are waited for, then that it is known. */
	portable_atomic_store(&watch->waits, seen->missing != 0U, PORTABLE_RELAXED);
	portable_atomic_store(&watch->known_us, now, PORTABLE_RELEASE);

	/* The elements left out, in the viewport's pixels. */
	watch->out_count = seen->out_count;
	for (index = 0; index < seen->out_count; index++) {
		watch->out[index].left = (int)(seen->out[index][0] * seen->zoom);
		watch->out[index].top = (int)(seen->out[index][1] * seen->zoom);
		watch->out[index].right = (int)((seen->out[index][0] + seen->out[index][2]) * seen->zoom + 1.0);
		watch->out[index].bottom = (int)((seen->out[index][1] + seen->out[index][3]) * seen->zoom + 1.0);
	}
}

/* Tells of the videos whose state changed or that go on, and notes when the player's own video began to play. */
static void
watch_media_told(
	struct view_watch *watch,
	const struct page_watch *seen,
	int64_t now)
{
	const struct page_watch_media *media;
	const struct page_watch_media *old;
	unsigned index;
	int told;

	/* Each of them, by its place in the look. */
	for (index = 0; index < seen->media_count; index++) {
		media = &seen->media[index];
		old = &watch->seen.media[index];
		told = 0;
		if (index >= watch->seen.media_count || media->number != old->number || media->ready != old->ready ||
		    media->paused != old->paused || media->layer != old->layer || media->advertisement != old->advertisement || media->width != old->width)
			told = 1;

		/* A position that starts to move, or goes on moving for a while. */
		if (!told && media->time != old->time && (old->time < 1.0 || now - watch->media_us[index] >= WATCH_MEDIA_US))
			told = 1;
		if (told) {
			watch->media_us[index] = now;
			wb_watch_line("media at=%lld n=%u layer=%u time=%.3f ready=%d paused=%d width=%d height=%d player=%d ad=%d",
				      (long long)now,
				      media->number,
				      (unsigned)media->layer,
				      media->time,
				      media->ready,
				      media->paused,
				      media->width,
				      media->height,
				      media->player,
				      media->advertisement);
		}

		/* The player's own video plays when its position moved since it was first seen without an advertisement. */
		if (!media->player || media->advertisement || media->paused || watch->play_us != 0)
			continue;
		if (watch->play_from < 0.0 || media->time < watch->play_from)
			watch->play_from = media->time;
		else if (media->time > watch->play_from)
			portable_atomic_store(&watch->play_us, now, PORTABLE_RELAXED);
	}
}
