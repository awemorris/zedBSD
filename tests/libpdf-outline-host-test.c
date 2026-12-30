/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Prints a document's outline, row by row, for the shell script to compare
 * with what the document should give.  With "count" only the number of rows
 * and the deepest of them are printed.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <pdf.h>

int
main(
	int argc,
	char **argv)
{
	struct pdf_document *document;
	struct pdf_document_outline *outline;
	const struct pdf_outline_row *row;
	unsigned deepest;
	unsigned mode;
	size_t at;
	int counting;
	int error;

	/* Takes the file and whether only to count. */
	if (argc < 2) {
		fprintf(stderr, "usage: %s file.pdf [count]\n", argv[0]);
		return 1;
	}

	counting = argc > 2 && strcmp(argv[2], "count") == 0;

	/* Opens the document and reads its outline. */
	error = pdf_document_open(argv[1], &document);
	if (error != 0) {
		fprintf(stderr, "open: %s\n", strerror(error));
		return 1;
	}

	error = pdf_document_outline_open(document, &outline);
	if (error != 0) {
		printf("error %s\n", strerror(error));
		pdf_document_close(document);
		return 0;
	}

	/* Prints the rows: depth, flags, page, top and title. */
	printf("rows %zu\n", outline->count);
	deepest = 0;
	for (at = 0; at < outline->count; at++) {
		row = &outline->rows[at];
		if (row->depth > deepest)
			deepest = row->depth;
		if (counting)
			continue;
		if (row->page == PDF_OUTLINE_NO_PAGE)
			printf("%u %u - %.1f [%s]\n", row->depth, row->flags, row->top, row->title);
		else
			printf("%u %u %zu %.1f [%s]\n", row->depth, row->flags, row->page, row->top, row->title);
	}

	if (counting)
		printf("deepest %u\n", deepest);
	pdf_document_outline_close(outline);

	/* What the document asks to be shown beside its pages, and a missing document. */
	mode = pdf_document_page_mode(document);
	printf("mode %u\n", mode);
	mode = pdf_document_page_mode(NULL);
	if (mode != 0U)
		printf("mode-null wrong\n");

	/* A missing place for the answer is a misuse. */
	error = pdf_document_outline_open(document, NULL);
	printf("null %s\n", error == EINVAL ? "EINVAL" : "other");
	pdf_document_outline_close(NULL);

	/* Succeeded: everything was printed. */
	pdf_document_close(document);
	return 0;
}
