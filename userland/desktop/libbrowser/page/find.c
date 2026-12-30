/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The search in the page (browser_view_find).
 *
 * The text of the page is gathered once from its layout boxes (the page's
 * own and those of the frames of its agent, in the order of the boxes, with
 * a unit of 0 wherever a block, a line break, a control or a picture parts
 * it, and the annotations of a ruby after the text around them) into a shot
 * that stays readable after the layout is gone.  The shot is folded into
 * keys and the words are matched over them a few milliseconds a round
 * (page/find-text.h).  When the page changes it is read again after a rest,
 * and the old result stands until the new one is done.
 */

#include "page/find.h"

#include "base/stats.h"
#include "bind/internal.h"
#include "page/find-text.h"
#include "page/page.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The most units of text one search takes from a page, and the most documents. */
#define FIND_UNITS_MAX		4000000U
#define FIND_DOCUMENTS_MAX	256U

/* How long one round searches, in microseconds, and how many units and keys it takes between looks at the clock. */
#define FIND_BUDGET_US		8000
#define FIND_STEP		4096U

/* How often the count of a search not done is told, and how long a changed page rests before it is read again (at least, and in times of the last reading). */
#define FIND_TELL_US		200000
#define FIND_REST_US		250000
#define FIND_REST_TIMES		20

/* The map of a part whose units follow each other in the node's data. */
#define FIND_NO_MAP		UINT32_MAX

/*
 * The part of the shot's text one text node's box gave: node's data, count
 * units from at; the unit i of them is at from + i of the data, or at
 * maps[map + i] when map is not FIND_NO_MAP.
 */
struct find_part {
	struct dom_node *node;
	uint32_t at;
	uint32_t count;
	uint32_t from;
	uint32_t map;
};

/* A run of text no break parts: where it starts in the shot's text, and how far down the block it is in reaches (device pixels), or -1 in a frame. */
struct find_run {
	uint32_t at;
	double bottom;
};

/* A document whose text is in the shot, and its shape when it was read. */
struct find_document {
	struct dom_document *document;
	uint32_t shape;
};

/* The text of a page at one time, and the search in it. */
struct find_shot {
	struct wb_units text;
	struct wb_vector parts;		/* struct find_part, by at */
	struct wb_vector maps;		/* uint32_t */
	struct wb_vector runs;		/* struct find_run, by at */
	struct wb_vector documents;	/* struct find_document */
	int cut;			/* the page has more text than is taken */
	int failed;			/* memory ran short: the page is read again when the words change */
	uint32_t layout_serial;		/* the page as it was read */
	uint32_t generation;
	uint64_t frames;
	struct find_folding folding;
	struct find_keys keys;
	int folded;
	struct find_matching matching;
	struct wb_vector places;	/* struct find_place, by from */
	int done;
};

/* The search of one page: the words it looks for, the shot it tells of and the one it is reading after a change. */
struct page_find {
	uint64_t serial;		/* the ask's number the words are of */
	unsigned flags;
	struct find_words words;
	struct find_shot *shot;		/* what is shown and told */
	struct find_shot *next;		/* the page read again, not yet done */
	int stale;			/* the page changed since the last reading */
	int64_t read_us;		/* when the last reading began */
	int64_t spent_us;		/* what it and its search took */
	int told;			/* something was told for these words in this page */
	int64_t told_us;
	struct browser_find last;
};

/* A box whose following siblings wait while its children are walked, and whether the text is parted after them. */
struct find_level {
	const struct layout_box *next;
	int breaks;
};

/* What one walk over the layouts gathers into a shot. */
struct find_gather {
	struct page *page;
	struct find_shot *shot;
	struct dom_document *document;	/* the document walked */
	struct wb_vector ruby;		/* const struct layout_box *: the annotations waiting for the next break */
	int annotating;
	int full;			/* the text took all it takes */
};

static void find_take_words(struct page_find *find, const struct page_find_ask *ask, int64_t now);
static int find_read(struct page *page, struct page_find *find, int64_t now);
static int find_search(struct page_find *find);
static void find_give_up(struct page *page, struct page_find *find);
static int find_tell(struct page_find *find, int64_t now, struct browser_find *found);
static int64_t find_rest_us(const struct page_find *find);
static struct find_shot *find_shot_new(void);
static void find_shot_free(struct find_shot *shot);
static void find_shot_restart(struct find_shot *shot, unsigned flags);
static void find_shot_trace(struct vm_heap *heap, const struct find_shot *shot);
static int find_gather(struct page *page, struct find_shot *shot, unsigned flags);
static int find_gather_document(struct find_gather *gather, const struct layout_box *root);
static int find_gather_boxes(struct find_gather *gather, const struct layout_box *box);
static int find_gather_box(struct find_gather *gather, const struct layout_box *box, int *descend, int *breaks);
static int find_part_text(struct find_gather *gather);
static int find_break(struct find_gather *gather);
static int find_frame(struct find_gather *gather, const struct layout_box *box);
static int find_document_add(struct find_shot *shot, struct dom_document *document);
static int find_take_text(struct find_gather *gather, const struct layout_box *box);
static double find_bottom(const struct find_gather *gather, const struct layout_box *box);

/*
 * Does a round of the search: takes new words, reads the page when it has to,
 * and searches for a few milliseconds.  Returns 1 with *found when there is
 * something to tell, or 0.
 */
int
page_find_round(
	struct page *page,
	struct page_find_ask *ask,
	struct browser_find *found)
{
	struct page_find *find;
	int64_t now;
	int error;
	int told;

	/* A search that ended lets its copy of the page go. */
	if (!ask->on) {
		page_find_release(page);
		return 0;
	}

	/* The page's search, made at the first round (without memory it is tried again at the next). */
	now = wb_stats_now_us();
	find = page->find;
	if (find == NULL) {
		find = calloc(1, sizeof(*find));
		if (find == NULL)
			return 0;

		/* A number that is not the ask's makes the words be taken. */
		find->serial = ask->serial - 1U;
		page->find = find;
	}

	/* New words are taken in. */
	if (find->serial != ask->serial)
		find_take_words(find, ask, now);

	/* Words that find nothing do not read the page. */
	if (find->words.keys.count != 0) {
		error = find_read(page, find, now);
		if (error == 0)
			error = find_search(find);

		/* Memory ran short: this round's work is let go and nothing is found. */
		if (error != 0)
			find_give_up(page, find);
	}

	/* Tells what is new. */
	told = find_tell(find, now, found);
	return told;
}

/*
 * Reports how many milliseconds may pass before the search has work: 0 at
 * once, or -1 when it has none.
 */
int
page_find_timeout(
	struct page *page,
	const struct page_find_ask *ask)
{
	const struct page_find *find;
	const struct find_shot *target;
	uint32_t generation;
	int64_t wait;

	/* A search that was ended has its copy to let go; one that began needs a first round. */
	find = page->find;
	if (find == NULL && !ask->on)
		return -1;
	if (find == NULL || !ask->on)
		return 0;

	/* New words, or a search not done, are work at once. */
	if (find->serial != ask->serial)
		return 0;
	if (find->words.keys.count == 0)
		return -1;
	target = find->next;
	if (target == NULL)
		target = find->shot;
	if (target == NULL)
		return -1;
	if (!target->done)
		return 0;

	/* A page that changed is read again after its rest. */
	generation = page_generation(page);
	if (!find->stale && page->layout_serial == target->layout_serial && generation == target->generation)
		return -1;
	wait = find->read_us + find_rest_us(find) - wb_stats_now_us();
	if (wait <= 0)
		return 0;

	/* Succeeded: the time until the rest is over, rounded up. */
	return (int)((wait + 999) / 1000);
}

/*
 * Marks what the search of a page keeps alive: the documents it read, and the
 * nodes it names when a document's tree changed since.
 */
void
page_find_trace(
	struct vm_heap *heap,
	const struct page *page)
{
	/* The shot that is shown and the one being read. */
	if (page->find == NULL)
		return;
	find_shot_trace(heap, page->find->shot);
	find_shot_trace(heap, page->find->next);
}

/*
 * Lets the search of a page and its copy of the text go.
 */
void
page_find_release(
	struct page *page)
{
	struct page_find *find;

	/* Nothing to let go. */
	find = page->find;
	if (find == NULL)
		return;

	/* The words, both shots and the search. */
	find_words_release(&find->words);
	find_shot_free(find->shot);
	find_shot_free(find->next);
	free(find);
	page->find = NULL;
}

/* Takes the ask's words and starts their search over the shot there is. */
static void
find_take_words(
	struct page_find *find,
	const struct page_find_ask *ask,
	int64_t now)
{
	struct find_words words;
	struct find_shot *shot;
	int flags_changed;
	int error;

	/* The words' keys; without memory the words are empty and nothing is found until others come. */
	error = find_words_make(&words, ask->words.data, (uint32_t)ask->words.length, ask->flags);
	if (error != 0)
		memset(&words, 0, sizeof(words));
	find_words_release(&find->words);
	find->words = words;
	flags_changed = 0;
	if (find->flags != ask->flags)
		flags_changed = 1;
	find->flags = ask->flags;
	find->serial = ask->serial;

	/* A reading of the page again takes the place of the one shown. */
	if (find->next != NULL) {
		find_shot_free(find->shot);
		find->shot = find->next;
		find->next = NULL;
	}

	/* The places of the old words go; other flags fold the text otherwise. */
	shot = find->shot;
	if (shot != NULL && shot->failed) {
		find_shot_free(shot);
		find->shot = NULL;
	} else if (shot != NULL) {
		wb_vector_clear(&shot->places);
		memset(&shot->matching, 0, sizeof(shot->matching));
		shot->done = 0;
		if (flags_changed)
			find_shot_restart(shot, find->flags);
	}

	/* The first report of the new words is told, and a quick search is not told on its way. */
	find->told = 0;
	find->told_us = now;
}

/* Reads the page when there is no shot of it, or again when it changed and has rested. */
static int
find_read(
	struct page *page,
	struct page_find *find,
	int64_t now)
{
	struct find_shot *shot;
	struct find_shot *next;
	uint64_t frames;
	uint32_t generation;
	int64_t rest;
	int error;

	/* The first reading.  The shot is in the page before it is filled, so that a collection sees it. */
	if (find->shot == NULL) {
		shot = find_shot_new();
		if (shot == NULL)
			return ENOMEM;
		find->shot = shot;
		find->read_us = now;
		find->spent_us = 0;
		find->stale = 0;
		error = find_gather(page, shot, find->flags);
		find->spent_us += wb_stats_now_us() - now;
		if (error != 0)
			return error;
		return 0;
	}

	/* Whether the page is as it was read. */
	shot = find->shot;
	generation = page_generation(page);
	frames = page_frames_generation(page);
	find->stale = 0;
	if (shot->layout_serial != page->layout_serial || shot->generation != generation || shot->frames != frames)
		find->stale = 1;
	if (!find->stale || !shot->done || find->next != NULL)
		return 0;

	/* A changed page rests before it is read again. */
	rest = find_rest_us(find);
	if (now - find->read_us < rest)
		return 0;
	next = find_shot_new();
	if (next == NULL)
		return ENOMEM;
	find->next = next;
	find->read_us = now;
	find->spent_us = 0;
	find->stale = 0;
	error = find_gather(page, next, find->flags);
	find->spent_us += wb_stats_now_us() - now;
	if (error != 0)
		return error;

	/* Succeeded: the page is being read again. */
	return 0;
}

/* Folds and matches for a few milliseconds; a reading that is done takes the place of the one shown. */
static int
find_search(
	struct page_find *find)
{
	struct find_shot *target;
	int64_t start;
	int64_t now;
	int error;

	/* The shot being searched: the reading again when there is one. */
	target = find->next;
	if (target == NULL)
		target = find->shot;
	if (target == NULL || target->done)
		return 0;

	/* A step of folding and one of matching at a time, until the budget or the end. */
	start = wb_stats_now_us();
	now = start;
	while (!target->done && now - start < FIND_BUDGET_US) {
		if (!target->folded) {
			error = find_text_fold(&target->folding, &target->keys, FIND_STEP, &target->folded);
			if (error != 0)
				return error;
		}
		error = find_text_match(&target->matching, &target->keys, &find->words, FIND_STEP, &target->places);
		if (error != 0)
			return error;
		if (target->matching.capped || (target->folded && target->matching.at >= target->keys.count))
			target->done = 1;
		now = wb_stats_now_us();
	}
	find->spent_us += now - start;

	/* A reading again that is done is what is shown from now on. */
	if (target == find->next && target->done) {
		find_shot_free(find->shot);
		find->shot = target;
		find->next = NULL;
	}

	/* Succeeded: the search went on. */
	return 0;
}

/* Lets the readings go after memory ran short and keeps an empty, done one of the page as it is now. */
static void
find_give_up(
	struct page *page,
	struct page_find *find)
{
	struct find_shot *shot;

	/* The shots. */
	find_shot_free(find->shot);
	find_shot_free(find->next);
	find->next = NULL;

	/* The empty one, so that the page is not read again before it or the words change. */
	shot = find_shot_new();
	find->shot = shot;
	if (shot == NULL)
		return;
	shot->done = 1;
	shot->failed = 1;
	shot->layout_serial = page->layout_serial;
	shot->generation = page_generation(page);
	shot->frames = page_frames_generation(page);
}

/* Reports 1 with *found when what the search has found is to be told. */
static int
find_tell(
	struct page_find *find,
	int64_t now,
	struct browser_find *found)
{
	const struct find_shot *shot;
	struct browser_find report;
	int differs;

	/* What the shot shown has found; words that find nothing, or no shot, are done with none. */
	memset(&report, 0, sizeof(report));
	report.done = 1;
	shot = find->shot;
	if (find->words.keys.count != 0 && shot != NULL) {
		report.count = (unsigned)shot->places.count;
		report.done = shot->done;
		if (shot->matching.capped || (shot->done && shot->cut))
			report.capped = 1;
	}

	/* A done search is told once and when it changes; one on its way now and then. */
	differs = 0;
	if (report.count != find->last.count || report.current != find->last.current || report.done != find->last.done || report.capped != find->last.capped)
		differs = 1;
	if (report.done) {
		if (find->told && !differs)
			return 0;
	} else if (now - find->told_us < FIND_TELL_US || !differs) {
		return 0;
	}
	find->told = 1;
	find->told_us = now;
	find->last = report;
	*found = report;

	/* Succeeded: there is something to tell. */
	return 1;
}

/* How long a changed page rests after the last reading before it is read again. */
static int64_t
find_rest_us(
	const struct page_find *find)
{
	int64_t rest;

	/* A multiple of what the reading took, so that a page that always moves costs little. */
	rest = find->spent_us * FIND_REST_TIMES;
	if (rest < FIND_REST_US)
		rest = FIND_REST_US;
	return rest;
}

/* Makes an empty shot, or NULL without memory. */
static struct find_shot *
find_shot_new(void)
{
	struct find_shot *shot;

	/* Every field zero, and the arrays with the sizes of their items. */
	shot = calloc(1, sizeof(*shot));
	if (shot == NULL)
		return NULL;
	wb_units_init(&shot->text);
	wb_vector_init(&shot->parts, sizeof(struct find_part));
	wb_vector_init(&shot->maps, sizeof(uint32_t));
	wb_vector_init(&shot->runs, sizeof(struct find_run));
	wb_vector_init(&shot->documents, sizeof(struct find_document));
	wb_vector_init(&shot->places, sizeof(struct find_place));

	/* Succeeded: the shot holds nothing yet. */
	return shot;
}

/* Frees a shot; NULL is none. */
static void
find_shot_free(
	struct find_shot *shot)
{
	/* No shot. */
	if (shot == NULL)
		return;

	/* The text, what names it, the keys and the places. */
	wb_units_release(&shot->text);
	wb_vector_release(&shot->parts);
	wb_vector_release(&shot->maps);
	wb_vector_release(&shot->runs);
	wb_vector_release(&shot->documents);
	wb_vector_release(&shot->places);
	find_keys_release(&shot->keys);
	free(shot);
}

/* Folds a shot's text anew, with the flags given. */
static void
find_shot_restart(
	struct find_shot *shot,
	unsigned flags)
{
	/* The keys go and the folding starts over. */
	find_keys_release(&shot->keys);
	find_text_begin(&shot->folding, shot->text.data, (uint32_t)shot->text.length, flags);
	shot->folded = 0;
}

/* Marks the documents of a shot, and the nodes it names when a tree of one changed since it was read. */
static void
find_shot_trace(
	struct vm_heap *heap,
	const struct find_shot *shot)
{
	const struct find_document *document;
	const struct find_part *part;
	size_t index;
	int changed;

	/* No shot. */
	if (shot == NULL)
		return;

	/* The documents, which hold their trees as long as the shape is the same. */
	changed = 0;
	for (index = 0; index < shot->documents.count; index++) {
		document = wb_vector_at(&shot->documents, index);
		vm_heap_mark(heap, &document->document->node.cell);
		if (document->document->shape_generation != document->shape)
			changed = 1;
	}
	if (!changed)
		return;

	/* A tree that changed may have let a node of a part go. */
	for (index = 0; index < shot->parts.count; index++) {
		part = wb_vector_at(&shot->parts, index);
		vm_heap_mark(heap, &part->node->cell);
	}
}

/* Reads the text of the page's documents into an empty shot, and starts its folding. */
static int
find_gather(
	struct page *page,
	struct find_shot *shot,
	unsigned flags)
{
	struct find_gather gather;
	struct page_tree_lease lease;
	const struct layout_tree *tree;
	struct dom_document *document;
	const struct find_document *entry;
	size_t index;
	int current;
	int error;

	/* The page as it is laid out now, and what it was at the reading. */
	current = page_layout_current(page);
	shot->layout_serial = page->layout_serial;
	shot->generation = page_generation(page);
	shot->frames = page_frames_generation(page);
	find_shot_restart(shot, flags);
	if (!current)
		return 0;

	/* The page's own document and, as they are met, those of its frames. */
	memset(&gather, 0, sizeof(gather));
	gather.page = page;
	gather.shot = shot;
	wb_vector_init(&gather.ruby, sizeof(const struct layout_box *));
	error = find_document_add(shot, page->document);
	for (index = 0; error == 0 && index < shot->documents.count && !gather.full; index++) {
		entry = wb_vector_at(&shot->documents, index);
		document = entry->document;

		/* A PDF's document is not a page of text. */
		if (document->pdf != NULL)
			continue;
		gather.document = document;
		if (document == page->document) {
			error = find_gather_document(&gather, page->layout.root);
			continue;
		}
		tree = page_tree_lend(page, document, &lease);
		if (tree != NULL)
			error = find_gather_document(&gather, tree->root);
		page_tree_return(page, &lease);
	}
	wb_vector_release(&gather.ruby);

	/* The text does not move any more, so the folding can read it. */
	find_shot_restart(shot, flags);
	if (error != 0)
		return error;

	/* Succeeded: the shot holds the page's text. */
	return 0;
}

/* Walks one document's boxes and parts its text at the end. */
static int
find_gather_document(
	struct find_gather *gather,
	const struct layout_box *root)
{
	int error;

	/* The boxes, then the break at the end, which also writes the annotations waiting. */
	error = find_gather_boxes(gather, root);
	if (error == 0)
		error = find_break(gather);

	/* No box of this layout is kept past it. */
	wb_vector_clear(&gather->ruby);
	if (error != 0)
		return error;

	/* Succeeded: the document's text is in the shot. */
	return 0;
}

/* Walks a box and its following siblings with all below them, in tree order. */
static int
find_gather_boxes(
	struct find_gather *gather,
	const struct layout_box *box)
{
	struct find_level pending[LAYOUT_DEPTH_MAX + 1];
	unsigned depth;
	int descend;
	int breaks;
	int error;

	/* Each box, its children first, then the next of its parent's. */
	depth = 0;
	while (box != NULL && !gather->full) {
		error = find_gather_box(gather, box, &descend, &breaks);
		if (error != 0)
			return error;
		if (descend && box->first_child != NULL && depth < LAYOUT_DEPTH_MAX) {
			pending[depth].next = box->next;
			pending[depth].breaks = breaks;
			depth++;
			box = box->first_child;
			continue;
		}
		if (breaks) {
			error = find_break(gather);
			if (error != 0)
				return error;
		}
		box = box->next;
		while (box == NULL && depth > 0) {
			depth--;
			if (pending[depth].breaks) {
				error = find_break(gather);
				if (error != 0)
					return error;
			}
			box = pending[depth].next;
		}
	}

	/* Succeeded: the boxes are walked. */
	return 0;
}

/* Does what one box gives the text: *descend says to walk its children, *breaks that the text is parted after them. */
static int
find_gather_box(
	struct find_gather *gather,
	const struct layout_box *box,
	int *descend,
	int *breaks)
{
	int error;

	*descend = 0;
	*breaks = 0;

	/* The text of a node that is seen (hidden text parts nothing; generated text has no node). */
	if (box->kind == LAYOUT_TEXT) {
		if (box->node == NULL || box->style->visibility != 0 || box->style->inert != 0)
			return 0;
		error = find_take_text(gather, box);
		if (error != 0)
			return error;
		return 0;
	}

	/* A forced line break parts the text. */
	if (box->kind == LAYOUT_LINE_BREAK) {
		error = find_break(gather);
		if (error != 0)
			return error;
		return 0;
	}

	/* An annotation waits for the text around its base to be read. */
	if (box->ruby_text) {
		if (gather->annotating)
			return 0;
		error = wb_vector_push(&gather->ruby, &box);
		if (error != 0)
			return error;
		return 0;
	}

	/* A control but a button, a skipped content and a replaced box part the text and are not walked into. */
	if ((box->control != DOM_CONTROL_NONE && box->control != DOM_CONTROL_BUTTON) || box->unskipped) {
		error = find_break(gather);
		if (error != 0)
			return error;
		return 0;
	}
	if (box->kind == LAYOUT_REPLACED) {
		error = find_break(gather);
		if (error != 0)
			return error;
		error = find_frame(gather, box);
		if (error != 0)
			return error;
		return 0;
	}

	/* An inline box joins the text around it; a block and an atomic inline box part it. */
	*descend = 1;
	if (box->kind == LAYOUT_INLINE && !box->atomic)
		return 0;
	*breaks = 1;
	error = find_break(gather);
	if (error != 0)
		return error;

	/* Succeeded: its children follow. */
	return 0;
}

/* Parts the text: a unit of 0 after what is there, unless it is parted already. */
static int
find_part_text(
	struct find_gather *gather)
{
	static const uint16_t parting = 0;
	struct wb_units *text;
	int error;

	/* Nothing to part. */
	text = &gather->shot->text;
	if (text->length == 0 || text->data[text->length - 1U] == 0)
		return 0;
	error = wb_units_append(text, &parting, 1);
	if (error != 0)
		return error;

	/* Succeeded: the text is parted. */
	return 0;
}

/* Parts the text, then adds the annotations waiting, each annotated ruby apart from the next. */
static int
find_break(
	struct find_gather *gather)
{
	struct wb_vector ruby;
	const struct layout_box *box;
	const struct layout_box *parent;
	size_t index;
	int error;

	/* The break itself. */
	error = find_part_text(gather);
	if (error != 0)
		return error;
	if (gather->annotating || gather->ruby.count == 0)
		return 0;

	/* The annotations are taken out, so that those met while walking them are not queued again. */
	ruby = gather->ruby;
	wb_vector_init(&gather->ruby, sizeof(const struct layout_box *));
	gather->annotating = 1;
	parent = NULL;
	for (index = 0; index < ruby.count && error == 0; index++) {
		box = *(const struct layout_box **)wb_vector_at(&ruby, index);
		if (parent != NULL && box->parent != parent)
			error = find_part_text(gather);
		parent = box->parent;
		if (error == 0)
			error = find_gather_boxes(gather, box->first_child);
	}
	if (error == 0)
		error = find_part_text(gather);
	gather->annotating = 0;
	wb_vector_release(&ruby);
	if (error != 0)
		return error;

	/* Succeeded: the annotations follow the text. */
	return 0;
}

/* Adds the document of the frame a replaced box shows, when it is of the page's agent and seen. */
static int
find_frame(
	struct find_gather *gather,
	const struct layout_box *box)
{
	const struct dom_element *element;
	struct bind_window *window;
	int error;

	/* Only a box of an element with a frame. */
	if (box->node == NULL)
		return 0;
	window = bind_frame_child(box->node);
	if (window == NULL)
		return 0;

	/* A frame of another agent has its own page; a hidden one is not searched. */
	element = (const struct dom_element *)box->node;
	if (element->frame_remote != NULL || box->style->visibility != 0 || window->document == NULL)
		return 0;
	error = find_document_add(gather->shot, window->document);
	if (error != 0)
		return error;

	/* Succeeded: the frame's text follows. */
	return 0;
}

/* Puts a document at the end of those the shot reads. */
static int
find_document_add(
	struct find_shot *shot,
	struct dom_document *document)
{
	struct find_document entry;
	int error;

	/* A page with very many frames is cut. */
	if (shot->documents.count >= FIND_DOCUMENTS_MAX) {
		shot->cut = 1;
		return 0;
	}
	entry.document = document;
	entry.shape = document->shape_generation;
	error = wb_vector_push(&shot->documents, &entry);
	if (error != 0)
		return error;

	/* Succeeded: the document is queued. */
	return 0;
}

/* Adds the text of a text node's box, as much of it as there is room for. */
static int
find_take_text(
	struct find_gather *gather,
	const struct layout_box *box)
{
	struct find_shot *shot;
	struct find_run run;
	struct find_part part;
	size_t count;
	size_t room;
	size_t i;
	uint32_t mapped;
	uint16_t unit;
	int broken;
	int error;

	/* As many units as the search still takes. */
	shot = gather->shot;
	count = box->text_length;
	room = 0;
	if (shot->text.length < FIND_UNITS_MAX)
		room = FIND_UNITS_MAX - shot->text.length;
	if (count > room) {
		count = room;
		shot->cut = 1;
		gather->full = 1;
	}
	if (count == 0)
		return 0;

	/* A run begins at the start of the text and after a break. */
	if (shot->text.length == 0 || shot->text.data[shot->text.length - 1U] == 0) {
		run.at = (uint32_t)shot->text.length;
		run.bottom = find_bottom(gather, box);
		error = wb_vector_push(&shot->runs, &run);
		if (error != 0)
			return error;
	}

	/* The part that names where the units came from in the node's data, by a map when the text was transformed. */
	part.node = box->node;
	part.at = (uint32_t)shot->text.length;
	part.count = (uint32_t)count;
	part.from = (uint32_t)box->text_source;
	part.map = FIND_NO_MAP;
	if (box->text_map != NULL) {
		part.from = 0;
		part.map = (uint32_t)shot->maps.count;
		for (i = 0; i <= count; i++) {
			mapped = (uint32_t)box->text_map[i];
			error = wb_vector_push(&shot->maps, &mapped);
			if (error != 0)
				return error;
		}
	}
	error = wb_vector_push(&shot->parts, &part);
	if (error != 0)
		return error;

	/* The units: 0 would part the text, and a line feed that breaks the line does. */
	broken = css_white_space_breaks(box->style->white_space);
	error = wb_units_reserve(&shot->text, count);
	if (error != 0)
		return error;
	for (i = 0; i < count; i++) {
		unit = box->text[i];
		if (unit == 0)
			unit = (uint16_t)WB_REPLACEMENT;
		else if (unit == '\n' && broken)
			unit = 0;
		error = wb_units_append(&shot->text, &unit, 1);
		if (error != 0)
			return error;
	}

	/* Succeeded: the text is in the shot. */
	return 0;
}

/* How far down the block a text box is in reaches, in device pixels; -1 in a frame. */
static double
find_bottom(
	const struct find_gather *gather,
	const struct layout_box *box)
{
	const struct layout_box *block;
	double bottom;

	/* A frame's boxes are not placed in the page. */
	if (gather->document != gather->page->document)
		return -1.0;

	/* The first box above the text that is not an inline one. */
	block = box->parent;
	while (block != NULL && block->kind == LAYOUT_INLINE && !block->atomic)
		block = block->parent;
	if (block == NULL)
		return -1.0;
	bottom = (double)layout_to_px(block->y + block->height);

	/* Succeeded: the bottom of the block. */
	return bottom;
}
