/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The viewer of a PDF document: a fixed page of HTML (a bar of controls, a
 * note, a form for a password and one box that holds every page) attached
 * to a document and its window, the client of the helper that reads the
 * PDF, and the arrangement of the pages in the box.  The document is
 * sandboxed, with an origin of its own and no scripts, so only the engine
 * changes it.
 *
 * A document's viewer lasts until its window is detached, its page goes, or
 * at last its document is collected; letting it go waits for nothing.  All
 * the functions here are the page's thread's.
 */

#ifndef KEILAND_BROWSER_PDF_VIEW_H
#define KEILAND_BROWSER_PDF_VIEW_H

#include "base/base.h"

struct bind_window;
struct dom_document;

/* The viewer of one document; a page keeps those of its documents in a list. */
struct page_pdf;

/*
 * Makes a window's empty document the viewer of a PDF whose bytes are
 * body's, and adds it to the page's list.  The window is sandboxed, the
 * markup parsed, and the document's type is application/pdf.  body is taken
 * over when the reader takes it; what is left of it is the caller's either
 * way.  owner names the top page for the reader's limits (the same for all
 * its frames), and wake(context) is called from the reader's thread when an
 * answer waits (pdf_view_process takes them).  A reader that cannot be had
 * leaves a note in the document and succeeds.  Returns 0, ENOMEM or EINVAL.
 */
int pdf_view_attach(struct bind_window *window, struct dom_document *document, struct wb_buffer *body, const char *location, struct page_pdf **list, const void *owner, void (*wake)(void *context), void *context);

/* Takes what the readers answered and what the windows' sizes became, and writes them into the viewers. */
void pdf_view_process(struct page_pdf *first);

/* Ends the helpers of a page put away, keeping the bytes and the places. */
void pdf_view_suspend(struct page_pdf *first);

/* Lets the documents of a page shown again be read again. */
void pdf_view_resume(struct page_pdf *first);

/* Lets every viewer of a page go, as the page goes, and joins the readers already ended. */
void pdf_view_release_all(struct page_pdf **list);

/* Waits for the readers let go to end, for at most two seconds, as the browser's last part goes. */
void pdf_view_wait_all(void);

#endif
