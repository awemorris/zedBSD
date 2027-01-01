/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One document read on a thread of its own, so that the window never waits
 * for the helper: the window puts one question and takes its answer later.
 * Only the worker's thread touches the reader (reader.h).  No call here
 * waits, but pv_workers_wait().
 */

#ifndef KEILAND_PDFVIEWER_WORKER_H
#define KEILAND_PDFVIEWER_WORKER_H

#include <pdf.h>
#include <stddef.h>
#include <stdint.h>

/* What a worker is asked. */
enum pv_ask_kind {
	PV_ASK_OPEN = 1,	/* asked by pv_worker_start itself */
	PV_ASK_DRAW,
	PV_ASK_TEXT,
	PV_ASK_IMAGE
};

/* One question: a page, and for a drawing its scale, its size in pixels and whether it is a thumbnail; for an image the point. */
struct pv_ask {
	enum pv_ask_kind kind;
	size_t page;
	double scale;
	int width;
	int height;
	int thumbnail;
	double x;
	double y;
	uint64_t mark;		/* the asker's own, given back */
};

/* One answer, what it holds the taker's until pv_answer_release. */
struct pv_answer {
	struct pv_ask ask;
	int error;
	int locked;		/* OPEN: a password is needed, or the one given is wrong */
	size_t count;		/* OPEN: the pages, and their sizes in points, two floats each */
	float *sides;
	struct pdf_document_outline *outline;
	unsigned mode;
	uint32_t *pixels;	/* DRAW and IMAGE */
	int width;
	int height;
	unsigned flags;
	struct pdf_page_text *text;
	int found;		/* IMAGE */
	double quad[8];
};

/*
 * The thread of one document and what passes between it and the window.  It
 * lives from pv_worker_start until its thread has ended, which is after
 * pv_worker_close; the window holds it until that call.
 */
struct pv_worker;

/*
 * Starts a worker that opens a PDF file with a password (NULL: none); both
 * are copied.  wake (NULL: nobody) is called with context, on the worker's
 * thread, whenever an answer is there to be taken; it must not call a worker.
 * The first answer is that of PV_ASK_OPEN: error and locked as
 * pv_reader_open() gives them, and with no error the pages, their sizes (0 by
 * 0 for one that cannot be read) and the table of contents.
 *
 * Returns 0 with the worker, or ENOMEM or EAGAIN with *worker NULL.
 */
int pv_worker_start(const char *path, const char *password, void (*wake)(void *context), void *context, struct pv_worker **worker);

/*
 * Puts a question (DRAW, TEXT or IMAGE).  Returns 0, EBUSY while another one
 * is being worked on or its answer waits to be taken (the opening too), EIO
 * for a document that did not open, or EINVAL for another kind.
 */
int pv_worker_ask(struct pv_worker *worker, const struct pv_ask *ask);

/* 1 while a question is being worked on or its answer waits to be taken, 0 otherwise. */
int pv_worker_busy(struct pv_worker *worker);

/* Takes the answer that is there: 1 with it, 0 with answer left as it was. */
int pv_worker_take(struct pv_worker *worker, struct pv_answer *answer);

/*
 * Gives the worker up without waiting: its thread lets go of the document and
 * of an answer not taken, and wake is not called once this returns.  The
 * pointer is dead afterwards.  NULL does nothing.
 */
void pv_worker_close(struct pv_worker *worker);

/* Waits until no worker's thread is left, at most milliseconds; for the program's end. */
void pv_workers_wait(unsigned milliseconds);

/* Frees what a taken answer holds and empties it. */
void pv_answer_release(struct pv_answer *answer);

#endif
