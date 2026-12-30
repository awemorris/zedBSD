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
struct dom_element;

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
 *
 * Only for a window just made, which no script has ever reached: a script
 * that held its document before keeps reaching it past the origin given
 * here, the password form too.  A detached window, a document that has a
 * viewer already or holds any node is refused with EINVAL.
 */
int pdf_view_attach(struct bind_window *window, struct dom_document *document, struct wb_buffer *body, const char *location, struct page_pdf **list, const void *owner, void (*wake)(void *context), void *context);

/* Takes what the readers answered and what the windows' sizes became, and writes them into the viewers. */
void pdf_view_process(struct page_pdf *first);

/*
 * Puts at most one tile that came into its record, for one frame; returns 1
 * when one did (the pictures of the list moved on).
 */
int pdf_view_apply(struct page_pdf *first);

/*
 * Brings the viewers up to where their screens are: whether each shows (for a
 * frame's, seen(context, frame) says so), the number of the page at the top
 * (not written while its field is the focused element), and the tiles it
 * asks.  Returns 1 when a list is to be painted again.
 */
int pdf_view_step(struct page_pdf *first, int (*seen)(void *context, const struct dom_element *frame), void *context, const struct dom_element *focused);

/*
 * Does what a button of a viewer does, or goes to the page its number's field
 * holds (Enter in it).  Nothing else of the viewer's controls does anything.
 */
void pdf_view_activate(struct page_pdf *pdf, struct dom_element *element);

/* What a finger did, for pdf_view_finger (the numbers of PAGE_TOUCH_*). */
#define PDF_VIEW_FINGER_DOWN	0
#define PDF_VIEW_FINGER_MOVE	1
#define PDF_VIEW_FINGER_UP	2
#define PDF_VIEW_FINGER_CANCEL	3

/* The password field of a viewer of the page's own document that is to be focused (given once), or NULL. */
struct dom_element *pdf_view_focus_take(struct page_pdf *first);

/*
 * Takes what a finger did on a viewer's window, at a place of its viewport in
 * device pixels; on_pages says that one going down went down on the box of the
 * pages.  Two fingers pinch (the zoom follows their distance, around the point
 * between them; taken away, it goes back), and two taps in a row on the pages
 * switch between the window's width and 200 %.  Returns 1 when another finger
 * of the viewer's is down too: the fingers are then not to scroll the page.
 */
int pdf_view_finger(struct page_pdf *pdf, int what, uint32_t contact, double x, double y, int on_pages);

/* The document whose viewer follows a finger of the number, or NULL. */
struct dom_document *pdf_view_finger_document(const struct page_pdf *first, uint32_t contact);

/* Zooms for a turn of the wheel under Control, around the pointer (device pixels of the viewport; delta_y as the wheel event's). */
void pdf_view_wheel(struct page_pdf *pdf, double x, double y, double delta_y);

/* How long in milliseconds until a viewer's zoom has rested and its tiles are asked, or -1. */
int pdf_view_timeout(const struct page_pdf *first);

/*
 * Takes a key the viewer of the focused document has an action for: zooming
 * with Control, and the left and right arrows when the pages are wider than
 * the window.  modifiers are BIND_MOD_*.  Returns 1 when it took it.
 */
int pdf_view_key(struct page_pdf *pdf, const char *key, unsigned modifiers);

/*
 * Carries out a click or a tap at a place of the viewer's viewport, in device
 * pixels, on the box of the pages: a link into the document moves to its
 * place, and one to an http or https URL puts it in url for the caller to
 * open.  Returns 1 when a link was there, 0 when none was.
 */
int pdf_view_click(struct page_pdf *pdf, double x, double y, struct wb_buffer *url);

/*
 * Takes a press on the box of the pages, at a place of the viewer's viewport
 * in device pixels: the selection begins there (by words on the second press
 * in a row, by lines on the third), or with extend its end moves there from
 * where it began.
 */
void pdf_view_select_press(struct page_pdf *pdf, double x, double y, int clicks, int extend);

/* Moves the selection's end to a place of the viewer's viewport, in device pixels, as a drag after a press goes. */
void pdf_view_select_drag(struct page_pdf *pdf, double x, double y);

/* Selects the whole document, as far as its pages are shown. */
void pdf_view_select_all(struct page_pdf *pdf);

/* Says whether text of the viewer is selected: 1 or 0. */
int pdf_view_selected(const struct page_pdf *pdf);

/* Begins a copy of the selection: its pages not read yet are asked for, and pdf_view_copy_take gives the text once all are. */
void pdf_view_copy(struct page_pdf *pdf);

/*
 * Gives the text of a copy whose pages are all read, once: 1 with it in text,
 * or 0.  A copy too long is given up with a note in its viewer.
 */
int pdf_view_copy_take(struct page_pdf *first, struct wb_buffer *text);

/*
 * Whether a viewer's window has a size or scale other than the one its pages
 * were arranged for (a frame's box after its parent's layout): 1 or 0.  The
 * next pdf_view_process arranges them anew.
 */
int pdf_view_resized(const struct page_pdf *first);

/* Whether a tile that came waits to be put into its record. */
int pdf_view_waiting(const struct page_pdf *first);

/* Ends the helpers of a page put away, keeping the bytes and the places. */
void pdf_view_suspend(struct page_pdf *first);

/*
 * Whether the page's own document lost its bytes for other documents (or found no room for them), so that the page
 * has to be loaded again: 1 or 0.  A frame's that lost its bytes says so in its viewer and keeps the page's.
 */
int pdf_view_lost(const struct page_pdf *first);

/* Lets the documents of a page shown again be read again. */
void pdf_view_resume(struct page_pdf *first);

/* Lets every viewer of a page go, as the page goes, and joins the readers already ended. */
void pdf_view_release_all(struct page_pdf **list);

/*
 * Waits for the readers let go to end, as the browser's last part goes: those
 * of every page of the process, for at most two seconds.
 */
void pdf_view_wait_all(void);

#endif
