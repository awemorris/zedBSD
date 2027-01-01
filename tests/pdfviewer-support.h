/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What PDF Viewer's host tests share: opening a document as the view does,
 * but waiting for the worker, collecting what it answers, and reading a
 * page's words.
 */

#ifndef PDFVIEWER_TEST_SUPPORT_H
#define PDFVIEWER_TEST_SUPPORT_H

#include "viewer.h"
#include "worker.h"

#include <errno.h>
#include <unistd.h>

/* The longest an answer is waited for, in milliseconds. */
#define SUPPORT_WAIT_MS		5000

/* Opens a file with a worker and makes the document of it; returns 0 or why not. */
static inline int
support_open(
	struct pv_document *document,
	const char *path)
{
	struct pv_worker *worker;
	struct pv_answer answer;
	int waited;
	int taken;
	int error;

	/* Starts the worker, which opens the file. */
	error = pv_worker_start(path, NULL, NULL, NULL, &worker);
	if (error != 0)
		return error;

	/* Waits for its first answer. */
	taken = 0;
	for (waited = 0; waited < SUPPORT_WAIT_MS; waited++) {
		taken = pv_worker_take(worker, &answer);
		if (taken != 0)
			break;
		(void)usleep(1000);
	}
	if (taken == 0) {
		pv_worker_close(worker);
		return ETIMEDOUT;
	}

	/* Makes the document of it. */
	error = answer.error;
	if (error == 0)
		error = pv_document_adopt(document, path, worker, &answer);
	pv_answer_release(&answer);
	if (error != 0) {
		pv_worker_close(worker);
		return error;
	}

	/* Succeeded: the document holds the worker. */
	return 0;
}

/* Collects the worker's answers until it has no question. */
static inline void
support_settle(
	struct pv_document *document)
{
	struct pv_answer answer;
	int waited;
	int taken;
	int busy;

	/* Takes what comes until the worker is idle. */
	for (waited = 0; waited < SUPPORT_WAIT_MS; waited++) {
		taken = pv_document_collect(document, &answer);
		if (taken == 2)
			pv_answer_release(&answer);
		busy = pv_worker_busy(document->worker);
		if (!busy)
			return;
		(void)usleep(1000);
	}
}

/* Gives a page's words, waiting for the worker (NULL: they cannot be read). */
static inline const struct pdf_page_text *
support_text(
	struct pv_document *document,
	size_t index)
{
	const struct pdf_page_text *text;
	int error;

	/* Asks for them, and asks again once the worker has answered. */
	error = pv_document_text(document, index, &text);
	if (error == EAGAIN) {
		support_settle(document);
		error = pv_document_text(document, index, &text);
	}
	if (error != 0)
		return NULL;

	/* Succeeded: the page's words. */
	return text;
}

#endif
