/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The browser's side of a PDF document read by the helper keiland-pdf
 * (userland/desktop/pdfhelper): one client per document, with one thread
 * of its own that starts the helper, sends it the document's bytes and the
 * requests, checks every answer, watches the time and ends it.  The helper
 * is not trusted: whatever it answers, how late, or whether it answers at
 * all, the browser goes on.
 *
 * Every function a page's thread calls (all but the thread's own work)
 * only puts something on a list or takes something off one and never
 * touches the helper's pipes; none waits for the helper, and only
 * wb_pdf_client_collect waits at all (it joins threads that have ended).
 *
 * What the caller has to keep to:
 *
 * - The wake function given at creation may be called before
 *   wb_pdf_client_create returns, so its context has to be ready.  It is
 *   called under the client's mutex: it calls no function of the client,
 *   and no lock it takes is held while one of them is called.
 * - One client is used by one thread only.  wb_pdf_client_detach is called
 *   before the page goes away, and the client is not touched after it.
 * - The OPEN state comes again (after a restart, after a wait for a place);
 *   the page count does not change, so the zoom and the position are kept.
 * - LOCKED may come after the document opened: a document with a password
 *   asks for it again after a restart or being put away.  It asks only when
 *   something is wanted of it, so what is visible is asked again after
 *   wb_pdf_client_resume.
 * - A failure of TOO_MANY may be followed by OPEN; after LOST the document
 *   has to be loaded again, and so it has after NO_ROOM.
 * - A SIZES of count 0 and a TILE not drawn are failures: the same thing is
 *   not asked again at once, since the answer would come back at once.
 *   A SIZES may also hold fewer pages than were asked.
 * - A page's links and text are asked one at a time.  Once the helper fails
 *   while reading them, the links and text of the document are not asked of
 *   it again (every such question is answered at once, not read), while the
 *   pages go on being drawn.
 * - Only what is visible and about a screen beyond is asked; after a new
 *   layout the tiles are cancelled and asked again.  When
 *   wb_pdf_client_cancel returns 0, the answer still comes.
 * - wb_pdf_client_take is called until it returns 0; only the last state is
 *   kept.  An answer's arrays are freed with wb_pdf_answer_release.
 */

#ifndef KEILAND_BROWSER_PDF_CLIENT_H
#define KEILAND_BROWSER_PDF_CLIENT_H

#include "base/base.h"

#include <stddef.h>
#include <stdint.h>

/* The most pages of a document the browser shows; a document with more says so in pages_total. */
#define WB_PDF_PAGES_SHOWN_MAX		100000U

/* The longest password, in bytes. */
#define WB_PDF_PASSWORD_MAX		127U

/* One document's client. */
struct wb_pdf_client;

/* How far the document has come, as an answer of kind WB_PDF_ANSWER_STATE says it. */
enum wb_pdf_state {
	WB_PDF_STATE_LOCKED = 1,	/* a password is needed (or the one given is wrong) */
	WB_PDF_STATE_OPEN = 2,		/* open: page_count pages */
	WB_PDF_STATE_FAILED = 3		/* not shown: failure says why */
};

/* Why a document is not shown. */
enum wb_pdf_failure {
	WB_PDF_FAILURE_NONE = 0,
	WB_PDF_FAILURE_FORMAT,		/* not a PDF, or a damaged one */
	WB_PDF_FAILURE_UNSUPPORTED,	/* a PDF the reader does not read */
	WB_PDF_FAILURE_EMPTY,		/* a document of no page */
	WB_PDF_FAILURE_TOO_LARGE,	/* too large for the helper */
	WB_PDF_FAILURE_TOO_MANY,	/* no helper is free for it (may recover: OPEN follows) */
	WB_PDF_FAILURE_LOST,		/* its bytes were given up for other documents: it has to be loaded again */
	WB_PDF_FAILURE_START,		/* the helper could not be started */
	WB_PDF_FAILURE_CRASHED,		/* the helper failed too often, or failed while opening */
	WB_PDF_FAILURE_NO_ROOM		/* no room for its bytes beside the other documents' */
};

/* The kinds of answer. */
enum wb_pdf_answer_kind {
	WB_PDF_ANSWER_STATE = 1,
	WB_PDF_ANSWER_SIZES = 2,
	WB_PDF_ANSWER_TILE = 3,
	WB_PDF_ANSWER_LINKS = 4,
	WB_PDF_ANSWER_TEXT = 5
};

/* A tile asked for: a rectangle of a page at a scale, in the page's pixels, and the caller's own tag. */
struct wb_pdf_tile {
	uint32_t page;
	float scale;		/* pixels a point */
	int32_t x;
	int32_t y;
	uint32_t width;		/* at most PDFP_TILE_WIDTH_MAX */
	uint32_t height;	/* at most PDFP_TILE_HEIGHT_MAX */
	uint64_t tag;
};

/*
 * A link of a page: its place on the page as shown (points, the top left the
 * origin, y downward), and its URI, or with uri NULL the page it goes to and
 * how far down that page (-1 when the link does not say).
 */
struct wb_pdf_link {
	float left;
	float top;
	float right;
	float bottom;
	const char *uri;	/* into the answer's uris */
	uint32_t page;
	float page_top;
};

/* A character of a page's text, in the order of its lines, with the box it covers as shown. */
struct wb_pdf_character {
	uint32_t character;
	int line_end;		/* 1: the last character of its line */
	float left;
	float top;
	float right;
	float bottom;
};

/*
 * One answer taken from a client.  The fields of its kind are set, the
 * others are zero.  The arrays belong to the caller once taken, until
 * wb_pdf_answer_release (a caller that keeps one sets the pointer to NULL
 * first).
 */
struct wb_pdf_answer {
	int kind;			/* enum wb_pdf_answer_kind */

	/* WB_PDF_ANSWER_STATE */
	int state;			/* enum wb_pdf_state */
	int failure;			/* enum wb_pdf_failure, when failed */
	uint32_t page_count;		/* the pages shown, when open */
	uint32_t pages_total;		/* the pages the document has */
	int password_wrong;		/* 1: locked after a password was tried */

	/* WB_PDF_ANSWER_SIZES: count pages from first; 2 * count points (width, height), NULL when count is 0 */
	uint32_t first;
	uint32_t count;
	float *sizes;

	/* WB_PDF_ANSWER_TILE */
	struct wb_pdf_tile tile;	/* as asked */
	int drawn;			/* 0: not drawn (the page is shown plain, with a note) */
	unsigned flags;			/* the reader's PDF_DISPLAY_* flags */
	int blank;			/* 1: all white; no pixels */
	uint32_t *pixels;		/* width * height pixels 0xffRRGGBB, or NULL */

	/* WB_PDF_ANSWER_LINKS and WB_PDF_ANSWER_TEXT: count of them on the page, NULL when count is 0 */
	uint32_t page;
	int read;			/* 1: the page was read; 0: it could not be, and is not asked again */
	struct wb_pdf_link *links;
	char *uris;			/* what the links' uri point into */
	struct wb_pdf_character *characters;
};

/* The limits of the clients of the whole process; wb_pdf_client_limits gives the ones in force. */
struct wb_pdf_limits {
	const char *helper;		/* the path of the helper program */
	uint64_t memory_max;		/* one helper's address space, in bytes */
	uint64_t cpu_seconds;		/* one helper's processor time */
	uint64_t file_max;		/* the largest document */
	uint64_t bytes_max;		/* the documents' bytes of all clients */
	unsigned children_max;		/* helpers running at once */
	unsigned page_children_max;	/* helpers running for one page */
	unsigned open_ms;		/* the time an OPEN may take */
	unsigned request_ms;		/* the time another request may take */
};

/* Counts over the whole process, for diagnosis and tests. */
struct wb_pdf_statistics {
	unsigned clients;		/* clients whose thread has not ended */
	unsigned children;		/* helpers running */
	uint64_t bytes;			/* the documents' bytes counted */
	unsigned long spawns;		/* helpers started */
	unsigned long writes;		/* writes to helpers */
	unsigned long waits;		/* waits of the clients' threads */
};

/*
 * Makes the client of a document whose bytes are body's (taken over on
 * success and left empty; still the caller's on a failure).  owner names the
 * page for the limits of clients and helpers a page may have: it is the top
 * page, the same for all its frames, since a frame's own would escape them.
 * wake(context) is called when an answer waits.
 * Nothing is started until the document is visible.  Returns 0, EINVAL,
 * ENOTSUP (no isolated process here, or no threads), ENOMEM, EAGAIN (the
 * page or the process already has as many clients as it may, or no thread
 * can be made; shown as TOO_MANY is), EMFILE or EIO.
 */
int wb_pdf_client_create(struct wb_buffer *body, const void *owner, void (*wake)(void *context), void *context, struct wb_pdf_client **client);

/* Says whether the document is visible; a helper is started only for a visible one. */
void wb_pdf_client_set_visible(struct wb_pdf_client *client, int visible);

/* Gives the password for a locked document; 0, or EINVAL for one longer than WB_PDF_PASSWORD_MAX bytes. */
int wb_pdf_client_password(struct wb_pdf_client *client, const char *password);

/* Asks the sizes of count pages from first; 0, EINVAL or ENOMEM. */
int wb_pdf_client_ask_sizes(struct wb_pdf_client *client, uint32_t first, uint32_t count);

/* Asks a tile; 0, EINVAL (the tile is outside the protocol's range) or ENOMEM. */
int wb_pdf_client_ask_tile(struct wb_pdf_client *client, const struct wb_pdf_tile *tile);

/* Asks the links of a page; 0, EINVAL or ENOMEM. */
int wb_pdf_client_ask_links(struct wb_pdf_client *client, uint32_t page);

/* Asks the text of a page; 0, EINVAL or ENOMEM. */
int wb_pdf_client_ask_text(struct wb_pdf_client *client, uint32_t page);

/* Takes back a tile not sent yet; 1 when one of that tag was taken back, 0 when it was sent, answered or never asked. */
int wb_pdf_client_cancel(struct wb_pdf_client *client, uint64_t tag);

/* Takes the oldest answer; 1 with *answer filled, or 0 when none waits. */
int wb_pdf_client_take(struct wb_pdf_client *client, struct wb_pdf_answer *answer);

/* Frees the arrays of an answer taken and clears it. */
void wb_pdf_answer_release(struct wb_pdf_answer *answer);

/* Ends the helper and keeps the bytes and what is known, but not a password typed (a page put away). */
void wb_pdf_client_suspend(struct wb_pdf_client *client);

/*
 * Whether the document's bytes were given up, or are being given up, for
 * other documents (WB_PDF_FAILURE_LOST): 1 or 0.  It has to be loaded again.
 */
int wb_pdf_client_lost(struct wb_pdf_client *client);

/* Lets the document be shown again. */
void wb_pdf_client_resume(struct wb_pdf_client *client);

/* Lets the client go: nothing is woken after, its thread ends the helper and frees all; *client becomes NULL. */
void wb_pdf_client_detach(struct wb_pdf_client **client);

/* Joins the threads of clients let go that have ended; returns how many clients let go are still not gone. */
unsigned wb_pdf_client_collect(void);

/* The limits in force. */
void wb_pdf_client_limits(struct wb_pdf_limits *limits);

/*
 * Whether a helper can be started here at all: the system can start an
 * isolated child, and the helper's program is there.  1 or 0.
 */
int wb_pdf_client_available(void);

/* Replaces the limits (tests); helper's text is kept by the caller. */
void wb_pdf_client_set_limits(const struct wb_pdf_limits *limits);

/* The counts. */
void wb_pdf_client_statistics(struct wb_pdf_statistics *statistics);

#endif
