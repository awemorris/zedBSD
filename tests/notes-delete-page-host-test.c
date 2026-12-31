/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of deleting a page of a Notes notebook (document.c, journal.c):
 * the page goes with its strokes, Undo brings it back and Redo takes it out
 * again, the journal replays to the notebook as it stands after each, and a
 * page that may not go stays.
 *
 *   notes-delete-page-host-test FOLDER
 *
 * The journals go under FOLDER (XDG_DATA_HOME).
 */

#include "notes.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;
static unsigned checks;

#define CHECK(ok, ...) do { checks++; if (!(ok)) { failures++; printf("FAIL %s:%d ", __func__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* Makes a short stroke of one point and puts it on a page. */
static void
add_stroke(
	struct notes_document *document,
	size_t page,
	float x)
{
	struct notes_stroke *stroke;
	struct notes_point point;
	int error;

	stroke = notes_stroke_create(document->next_id++, NOTES_TOOL_PEN, 0x000000ffU, 2.0f, 0U);
	CHECK(stroke != NULL, "stroke");
	if (stroke == NULL)
		return;
	memset(&point, 0, sizeof(point));
	point.x = x;
	point.y = x;
	point.pressure = NOTES_PRESSURE_MAX;
	error = notes_stroke_append(stroke, &point);
	CHECK(error == 0, "append %d", error);
	error = notes_document_add_stroke(document, page, stroke);
	CHECK(error == 0, "add %d", error);
}

/* Checks the journal replays to the document: the pages and the strokes of each. */
static void
check_journal(
	const struct notes_document *document,
	const char *path,
	const char *when)
{
	struct notes_document recovered;
	char journal[4096];
	char named[4096];
	size_t records;
	size_t page;
	int error;

	error = notes_journal_path(path, journal, sizeof(journal));
	CHECK(error == 0, "%s: path %d", when, error);
	memset(&recovered, 0, sizeof(recovered));
	error = notes_journal_recover(journal, &recovered, named, sizeof(named), &records);
	CHECK(error == 0, "%s: recover %d", when, error);
	if (error != 0)
		return;
	CHECK(recovered.page_count == document->page_count, "%s: pages %lu want %lu", when,
	      (unsigned long)recovered.page_count, (unsigned long)document->page_count);
	for (page = 0; page < recovered.page_count && page < document->page_count; page++) {
		CHECK(recovered.pages[page]->stroke_count == document->pages[page]->stroke_count, "%s: page %lu strokes %lu want %lu", when,
		      (unsigned long)page, (unsigned long)recovered.pages[page]->stroke_count,
		      (unsigned long)document->pages[page]->stroke_count);
	}

	notes_document_free(&recovered);
}

/* Starts a notebook of three pages with a journal, two strokes on the second page. */
static int
start(
	struct notes_document *document,
	const char *path)
{
	int error;

	error = notes_document_init(document, 1000U);
	CHECK(error == 0, "init %d", error);
	if (error != 0)
		return error;
	document->journal = notes_journal_create(path);
	CHECK(document->journal != NULL, "journal");
	error = notes_document_add_page(document, 1U);
	CHECK(error == 0, "page %d", error);
	error = notes_document_add_page(document, 2U);
	CHECK(error == 0, "page %d", error);
	add_stroke(document, 1U, 10.0f);
	add_stroke(document, 1U, 20.0f);
	add_stroke(document, 2U, 30.0f);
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

/* The deletion, its Undo and Redo, and the journal after each. */
static void
test_delete(
	const char *path)
{
	struct notes_document document;
	const struct notes_page *second;
	const struct notes_page *third;
	uint32_t first_id;
	uint32_t second_id;
	size_t page;
	int error;

	if (start(&document, path) != 0)
		return;
	second = document.pages[1];
	third = document.pages[2];
	first_id = second->strokes[0]->id;
	second_id = second->strokes[1]->id;

	error = notes_document_delete_page(&document, 1U);
	CHECK(error == 0, "delete %d", error);
	CHECK(document.page_count == 2U && document.pages[1] == third, "deleted: %lu", (unsigned long)document.page_count);
	check_journal(&document, path, "after delete");

	error = notes_document_undo(&document, &page);
	CHECK(error == 0 && page == 1U, "undo %d %lu", error, (unsigned long)page);
	CHECK(document.page_count == 3U && document.pages[1] == second && document.pages[2] == third, "undone: %lu",
	      (unsigned long)document.page_count);
	CHECK(document.pages[1]->stroke_count == 2U && document.pages[1]->strokes[0]->id == first_id &&
	      document.pages[1]->strokes[1]->id == second_id, "strokes back");
	check_journal(&document, path, "after undo");

	/* A change after the Undo goes on the journal written anew. */
	add_stroke(&document, 1U, 40.0f);
	check_journal(&document, path, "after a change");
	error = notes_document_undo(&document, &page);
	CHECK(error == 0, "undo stroke %d", error);

	finish(&document);

	/* Redo of the deletion itself. */
	if (start(&document, path) != 0)
		return;
	error = notes_document_delete_page(&document, 1U);
	CHECK(error == 0, "delete %d", error);
	error = notes_document_undo(&document, &page);
	CHECK(error == 0, "undo %d", error);
	error = notes_document_redo(&document, &page);
	CHECK(error == 0 && page == 1U, "redo %d", error);
	CHECK(document.page_count == 2U, "redone: %lu", (unsigned long)document.page_count);
	check_journal(&document, path, "after redo");

	/* A change after the deletion drops the redo, and the held page goes with its entry. */
	error = notes_document_undo(&document, &page);
	CHECK(error == 0, "undo %d", error);
	add_stroke(&document, 0U, 50.0f);
	check_journal(&document, path, "after dropping the redo");
	error = notes_document_delete_page(&document, 2U);
	CHECK(error == 0, "delete last %d", error);
	check_journal(&document, path, "after deleting the last");
	finish(&document);
}

/* The pages that stay. */
static void
test_refused(
	const char *path)
{
	struct notes_document document;
	int error;

	if (start(&document, path) != 0)
		return;
	document.pages[0]->origin = NOTES_ORIGIN_OVER;
	error = notes_document_delete_page(&document, 0U);
	CHECK(error == EINVAL && document.page_count == 3U, "over: %d", error);
	document.pages[0]->origin = NOTES_ORIGIN_NEW;
	error = notes_document_delete_page(&document, 3U);
	CHECK(error == EINVAL && document.page_count == 3U, "past: %d", error);
	finish(&document);

	/* The only page. */
	error = notes_document_init(&document, 1000U);
	CHECK(error == 0, "init %d", error);
	error = notes_document_delete_page(&document, 0U);
	CHECK(error == EINVAL && document.page_count == 1U && document.undo_count == 0U, "only: %d", error);
	notes_document_free(&document);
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
	test_delete(path);
	test_refused(path);
	printf("%u checks, %d failed\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
