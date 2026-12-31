/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Prints a document's links, page by page, for the shell script to compare
 * with what the document should give.  With "count" only each page's number
 * of links is printed.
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
	struct pdf_page_links *links;
	const struct pdf_link *link;
	size_t pages;
	size_t page;
	size_t at;
	int counting;
	int error;

	/* Takes the file and whether only to count. */
	if (argc < 2) {
		fprintf(stderr, "usage: %s file.pdf [count]\n", argv[0]);
		return 1;
	}

	counting = argc > 2 && strcmp(argv[2], "count") == 0;

	/* Opens the document. */
	error = pdf_document_open(argv[1], &document);
	if (error != 0) {
		fprintf(stderr, "open: %s\n", strerror(error));
		return 1;
	}

	/* Prints each page's links. */
	pages = pdf_document_page_count(document);
	for (page = 0; page < pages; page++) {
		error = pdf_page_links_open(document, page, &links);
		if (error != 0) {
			printf("page %zu error %s\n", page, strerror(error));
			continue;
		}

		printf("page %zu links %zu\n", page, links->count);
		for (at = 0; at < links->count && !counting; at++) {
			link = &links->links[at];
			if (link->kind == PDF_LINK_URI)
				printf("uri %.1f %.1f %.1f %.1f %s\n", link->left, link->top, link->right, link->bottom, link->uri);
			else
				printf("to %.1f %.1f %.1f %.1f page %zu top %.1f\n", link->left, link->top, link->right, link->bottom, link->page, link->page_top);
		}

		pdf_page_links_close(links);
	}

	/* A page past the last one is a misuse. */
	error = pdf_page_links_open(document, pages, &links);
	printf("past %s %s\n", error == EINVAL ? "EINVAL" : "other", links == NULL ? "null" : "set");
	pdf_page_links_close(NULL);

	/* Succeeded: everything was printed. */
	pdf_document_close(document);
	return 0;
}
