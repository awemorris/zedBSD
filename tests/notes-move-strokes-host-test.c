/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of moving, deleting and pasting several strokes of a Notes
 * notebook (document.c): the order of the strokes and their baked values are
 * kept, one Undo takes back one change and Redo makes it again, the journal
 * replays to the notebook as it stands, and the saved edit data reads back
 * the same.
 *
 *   notes-move-strokes-host-test FOLDER
 *
 * The journals go under FOLDER (XDG_DATA_HOME).
 */

#include "notes.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STROKES		5U

static int failures;
static unsigned checks;

#define CHECK(ok, ...) do { checks++; if (!(ok)) { failures++; printf("FAIL %s:%d ", __func__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* Puts a stroke of a tool on a page, of a few samples (two contours for a fill). */
static void
add_stroke(
	struct notes_document *document,
	unsigned tool,
	float at)
{
	struct notes_stroke *stroke;
	struct notes_point point;
	unsigned sample;
	int fill;
	int error;

	/*
	 * A fill is made as the fill tool makes it: opaque, its own width, no
	 * sample times or pressure.  The saved data gives it the notebook's
	 * time (1000) as its start, so it starts with that.
	 */
	fill = tool == NOTES_TOOL_FILL;
	stroke = notes_stroke_create(document->next_id++, tool, 0x3366ccffU, fill ? NOTES_FILL_WIDTH : 6.0f, fill ? 1000U : 1234U);
	CHECK(stroke != NULL, "stroke");
	if (stroke == NULL)
		return;
	for (sample = 0; sample < 4U; sample++) {
		memset(&point, 0, sizeof(point));
		point.x = at + (sample == 1U || sample == 2U ? 40.0f : 0.0f);
		point.y = at + (sample >= 2U ? 30.0f : 0.0f);
		point.pressure = fill ? 0U : 40000U;
		point.time_ms = fill ? 0U : sample * 20U;
		error = notes_stroke_append(stroke, &point);
		CHECK(error == 0, "append %d", error);
	}

	if (fill) {
		stroke->contour_count = 1U;
		stroke->contours = malloc(sizeof(stroke->contours[0]));
		CHECK(stroke->contours != NULL, "contours");
		stroke->contours[0] = 4U;
	}

	error = notes_document_add_stroke(document, 0U, stroke);
	CHECK(error == 0, "add %d", error);
}

/* A notebook of one page with five strokes: a pen, a watercolour, a pencil, a fill and a pen. */
static int
start(
	struct notes_document *document,
	const char *path)
{
	static const unsigned tools[STROKES] = {
		NOTES_TOOL_PEN, NOTES_TOOL_WATERCOLOR, NOTES_TOOL_PENCIL, NOTES_TOOL_FILL, NOTES_TOOL_PEN
	};
	unsigned at;
	int error;

	error = notes_document_init(document, 1000U);
	CHECK(error == 0, "init %d", error);
	if (error != 0)
		return error;
	document->journal = notes_journal_create(path);
	CHECK(document->journal != NULL, "journal");
	for (at = 0; at < STROKES; at++)
		add_stroke(document, tools[at], 50.0f + (float)at * 60.0f);
	return 0;
}

/* Lets the notebook and its journal go. */
static void
finish(
	struct notes_document *document)
{
	if (document->journal != NULL) {
		(void)notes_journal_discard(document->journal);
		notes_journal_destroy(document->journal);
		document->journal = NULL;
	}

	notes_document_free(document);
}

/* Compares two strokes: the values, the samples and the baked values. */
static void
compare_strokes(
	const struct notes_stroke *a,
	const struct notes_stroke *b,
	float dx,
	float dy,
	int numbers,
	const char *when,
	size_t at)
{
	size_t index;
	size_t values;
	int same;

	CHECK(a->tool == b->tool && a->color == b->color && a->width == b->width && a->start_ms == b->start_ms &&
	      a->constants == b->constants && a->has_tilt == b->has_tilt, "%s: stroke %lu values", when, (unsigned long)at);
	if (numbers)
		CHECK(a->id == b->id, "%s: stroke %lu id %u want %u", when, (unsigned long)at, b->id, a->id);
	CHECK(a->point_count == b->point_count && a->contour_count == b->contour_count && a->factor_columns == b->factor_columns,
	      "%s: stroke %lu counts", when, (unsigned long)at);
	if (a->point_count != b->point_count)
		return;
	for (index = 0; index < a->point_count; index++) {
		same = b->points[index].x == notes_quantize(a->points[index].x + dx) && b->points[index].y == notes_quantize(a->points[index].y + dy) &&
		       b->points[index].pressure == a->points[index].pressure && b->points[index].time_ms == a->points[index].time_ms;
		CHECK(same, "%s: stroke %lu point %lu %f,%f want %f,%f", when, (unsigned long)at, (unsigned long)index,
		      (double)b->points[index].x, (double)b->points[index].y, (double)notes_quantize(a->points[index].x + dx), (double)notes_quantize(a->points[index].y + dy));
		CHECK(b->points[index].x == notes_quantize(b->points[index].x), "%s: stroke %lu off the grid", when, (unsigned long)at);
	}

	values = a->point_count * a->factor_columns;
	if (a->factors != NULL)
		CHECK(b->factors != NULL && memcmp(a->factors, b->factors, values * sizeof(a->factors[0])) == 0, "%s: stroke %lu factors", when, (unsigned long)at);
	if (a->steps != NULL)
		CHECK(b->steps != NULL && memcmp(a->steps, b->steps, a->point_count) == 0, "%s: stroke %lu steps", when, (unsigned long)at);
	if (a->contours != NULL)
		CHECK(b->contours != NULL && memcmp(a->contours, b->contours, a->contour_count * sizeof(a->contours[0])) == 0, "%s: stroke %lu contours", when, (unsigned long)at);
}

/* A copy of the first page's strokes, to compare with later. */
static struct notes_stroke **
snapshot(
	const struct notes_document *document,
	size_t *count)
{
	const struct notes_page *page;
	struct notes_stroke **copies;
	size_t index;

	page = document->pages[0];
	*count = page->stroke_count;
	copies = calloc(page->stroke_count + 1U, sizeof(copies[0]));
	CHECK(copies != NULL, "snapshot");
	for (index = 0; index < page->stroke_count; index++) {
		copies[index] = notes_stroke_copy(page->strokes[index], page->strokes[index]->id, 0.0f, 0.0f);
		CHECK(copies[index] != NULL, "copy %lu", (unsigned long)index);
	}

	return copies;
}

static void
snapshot_free(
	struct notes_stroke **copies,
	size_t count)
{
	size_t index;

	for (index = 0; index < count; index++)
		notes_stroke_free(copies[index]);
	free(copies);
}

/* Checks the first page is the snapshot. */
static void
expect(
	const struct notes_document *document,
	struct notes_stroke **copies,
	size_t count,
	const char *when)
{
	const struct notes_page *page;
	size_t index;

	page = document->pages[0];
	CHECK(page->stroke_count == count, "%s: strokes %lu want %lu", when, (unsigned long)page->stroke_count, (unsigned long)count);
	for (index = 0; index < page->stroke_count && index < count; index++)
		compare_strokes(copies[index], page->strokes[index], 0.0f, 0.0f, 1, when, index);
}

/* Checks the journal replays to the document. */
static void
check_journal(
	const struct notes_document *document,
	const char *path,
	const char *when)
{
	struct notes_document recovered;
	char journal[4096];
	char named[4096];
	struct notes_stroke **copies;
	size_t count;
	size_t records;
	int error;

	error = notes_journal_path(path, journal, sizeof(journal));
	CHECK(error == 0, "%s: path %d", when, error);
	memset(&recovered, 0, sizeof(recovered));
	error = notes_journal_recover(journal, &recovered, named, sizeof(named), &records);
	CHECK(error == 0, "%s: recover %d", when, error);
	if (error != 0)
		return;
	copies = snapshot(document, &count);
	expect(&recovered, copies, count, when);
	snapshot_free(copies, count);
	notes_document_free(&recovered);
}

/* Checks the edit data written from the document reads back the same. */
static void
check_saved(
	const struct notes_document *document,
	const char *when)
{
	struct notes_document loaded;
	struct notes_buffer out;
	struct notes_stroke **copies;
	size_t count;
	int error;

	notes_buffer_init(&out);
	error = notes_encode_document(document, &out);
	CHECK(error == 0, "%s: encode %d", when, error);
	memset(&loaded, 0, sizeof(loaded));
	error = notes_decode_document(out.data, out.length, &loaded);
	CHECK(error == 0, "%s: decode %d", when, error);
	notes_buffer_free(&out);
	if (error != 0)
		return;
	copies = snapshot(document, &count);
	expect(&loaded, copies, count, when);
	snapshot_free(copies, count);
	notes_document_free(&loaded);
}

/* Two strokes moved, undone and redone three times. */
static void
test_move(
	const char *path)
{
	struct notes_document document;
	struct notes_stroke **before;
	struct notes_stroke **moved;
	const struct notes_page *page;
	uint32_t ids[3];
	size_t count;
	size_t moved_count;
	size_t done;
	unsigned round;
	float dx;
	float dy;
	int error;

	if (start(&document, path) != 0)
		return;
	before = snapshot(&document, &count);
	page = document.pages[0];
	ids[0] = page->strokes[1]->id;
	ids[1] = 9999U;
	ids[2] = page->strokes[3]->id;
	/* Off the 1/64 point grid, onto which the copy puts its samples. */
	dx = 10.3f;
	dy = -7.51f;
	error = notes_document_move_strokes(&document, 0U, ids, 3U, dx, dy);
	CHECK(error == 0, "move %d", error);
	CHECK(ids[0] != before[1]->id && ids[2] != before[3]->id && ids[1] == 9999U, "numbers %u %u %u", ids[0], ids[1], ids[2]);
	CHECK(page->stroke_count == STROKES, "count");
	CHECK(page->strokes[1]->id == ids[0] && page->strokes[3]->id == ids[2], "order");
	compare_strokes(before[0], page->strokes[0], 0.0f, 0.0f, 1, "move", 0U);
	compare_strokes(before[1], page->strokes[1], dx, dy, 0, "move", 1U);
	compare_strokes(before[2], page->strokes[2], 0.0f, 0.0f, 1, "move", 2U);
	compare_strokes(before[3], page->strokes[3], dx, dy, 0, "move", 3U);
	compare_strokes(before[4], page->strokes[4], 0.0f, 0.0f, 1, "move", 4U);
	check_journal(&document, path, "moved");
	check_saved(&document, "moved");
	moved = snapshot(&document, &moved_count);
	CHECK(document.undo_done == STROKES + 1U, "one entry %lu", (unsigned long)document.undo_done);

	for (round = 0; round < 3U; round++) {
		error = notes_document_undo(&document, &done);
		CHECK(error == 0, "undo %d", error);
		expect(&document, before, count, "undone");
		check_journal(&document, path, "undone");
		error = notes_document_redo(&document, &done);
		CHECK(error == 0, "redo %d", error);
		expect(&document, moved, moved_count, "redone");
		check_journal(&document, path, "redone");
	}

	/* A move that finds nothing makes no entry. */
	ids[0] = 9999U;
	error = notes_document_move_strokes(&document, 0U, ids, 1U, 1.0f, 1.0f);
	CHECK(error == 0 && document.undo_done == STROKES + 1U, "nothing: %d %lu", error, (unsigned long)document.undo_done);

	snapshot_free(moved, moved_count);
	snapshot_free(before, count);
	finish(&document);
}

/* Deleting and pasting, their Undo and Redo, and a change after an Undo. */
static void
test_delete_paste(
	const char *path)
{
	struct notes_document document;
	struct notes_stroke **before;
	struct notes_stroke **after;
	struct notes_stroke *pasted[2];
	const struct notes_page *page;
	uint32_t ids[2];
	size_t count;
	size_t after_count;
	size_t added;
	size_t done;
	int error;

	if (start(&document, path) != 0)
		return;
	before = snapshot(&document, &count);
	page = document.pages[0];
	ids[0] = page->strokes[0]->id;
	ids[1] = page->strokes[2]->id;
	error = notes_document_remove_strokes(&document, 0U, ids, 2U);
	CHECK(error == 0 && page->stroke_count == 3U, "delete %d %lu", error, (unsigned long)page->stroke_count);
	check_journal(&document, path, "deleted");
	error = notes_document_undo(&document, &done);
	CHECK(error == 0, "undo %d", error);
	expect(&document, before, count, "delete undone");
	check_journal(&document, path, "delete undone");
	error = notes_document_redo(&document, &done);
	CHECK(error == 0 && page->stroke_count == 3U, "redo %d", error);
	check_journal(&document, path, "delete redone");

	pasted[0] = notes_stroke_copy(before[0], 0U, 12.0f, 12.0f);
	pasted[1] = notes_stroke_copy(before[2], 0U, 12.0f, 12.0f);
	CHECK(pasted[0] != NULL && pasted[1] != NULL, "copies");
	added = 0;
	error = notes_document_add_strokes(&document, 0U, pasted, 2U, &added);
	CHECK(error == 0 && added == 2U && page->stroke_count == 5U, "paste %d %lu", error, (unsigned long)added);
	CHECK(pasted[0]->id != before[0]->id && pasted[1]->id != pasted[0]->id, "new numbers");
	compare_strokes(before[0], page->strokes[3], 12.0f, 12.0f, 0, "pasted", 3U);
	compare_strokes(before[2], page->strokes[4], 12.0f, 12.0f, 0, "pasted", 4U);
	check_journal(&document, path, "pasted");
	check_saved(&document, "pasted");
	after = snapshot(&document, &after_count);
	error = notes_document_undo(&document, &done);
	CHECK(error == 0 && page->stroke_count == 3U, "paste undo %d", error);
	check_journal(&document, path, "paste undone");
	error = notes_document_redo(&document, &done);
	CHECK(error == 0, "paste redo %d", error);
	expect(&document, after, after_count, "paste redone");

	/* A change after an Undo drops the Redo, and what the entry held goes. */
	error = notes_document_undo(&document, &done);
	CHECK(error == 0, "undo %d", error);
	add_stroke(&document, NOTES_TOOL_PEN, 400.0f);
	check_journal(&document, path, "change after undo");

	/* Nothing to delete or paste makes no entry. */
	ids[0] = 9999U;
	done = document.undo_done;
	error = notes_document_remove_strokes(&document, 0U, ids, 1U);
	CHECK(error == 0 && document.undo_done == done, "no delete");
	error = notes_document_add_strokes(&document, 0U, pasted, 0U, &added);
	CHECK(error == 0 && added == 0U && document.undo_done == done, "no paste");

	snapshot_free(after, after_count);
	snapshot_free(before, count);
	finish(&document);
}

int
main(
	int argc,
	char **argv)
{
	char path[4096];

	if (argc != 2)
		return 2;
	if (setenv("XDG_DATA_HOME", argv[1], 1) != 0)
		return 2;
	(void)snprintf(path, sizeof(path), "%s/notebook.pdf", argv[1]);
	test_move(path);
	test_delete_paste(path);
	printf("%u checks, %d failed\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
