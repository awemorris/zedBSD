/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of PDF Viewer's worker (userland/desktop/pdfviewer/worker.c):
 * what the window puts and takes, and what closing a worker costs.  Run by
 * pdfviewer-worker-host-test.sh with the real keiland-pdf (mode real) and
 * with tests/pdfviewer-fake-helper.c (mode fake), each with the thread and
 * with the address sanitizer.
 */

#include "worker.h"

#include "userland/desktop/pdfhelper/protocol.h"
#include "userland/desktop/portable.h"

#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <pdf.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* The longest an answer is waited for, in milliseconds. */
#define TEST_ANSWER_MS		20000LL

/* The most a close may take, and the most its thread may take to end, in milliseconds. */
#define TEST_CLOSE_MS		20LL
#define TEST_ENDED_MS		400LL

/* A wait that has to run out while a worker is still there, in milliseconds. */
#define TEST_SHORT_MS		100

/* The starts and closes of the repeated case. */
#define TEST_REPEATS		200

/* The opaque colours of the drawing document: its paper, its rectangle and its images. */
#define TEST_WHITE		0xffffffffU
#define TEST_RED		0xffff0000U
#define TEST_BLUE		0xff0000ffU

/* The directory of the documents, from the script. */
static const char *test_documents;

/* The checks that did not hold. */
static int test_failures;

/* The calls of wake, added to on a worker's thread. */
static int test_wakes;

static void test_real(void);
static void test_pages(void);
static void test_drawing(void);
static void test_draw_refused(struct pv_worker *worker, int *wakes);
static void test_draw_page(struct pv_worker *worker, int *wakes);
static void test_draw_text(struct pv_worker *worker, int *wakes);
static void test_draw_images(struct pv_worker *worker, int *wakes);
static int test_put(struct pv_worker *worker, const struct pv_ask *ask, int *wakes, struct pv_answer *answer, const char *what);
static uint32_t test_pixel(const struct pv_answer *answer, int x, int y);
static void test_tile_dies(void);
static void test_contents(void);
static void test_passwords(void);
static void test_refused(const char *name, const char *password, int expected, int expected_locked);
static void test_untaken(void);
static void test_silent(const char *name);
static void test_repeat(const char *name);
static struct pv_worker *test_start(const char *name, const char *password);
static int test_answer(struct pv_worker *worker, int wakes, struct pv_answer *answer);
static int test_woken(int wakes);
static void test_end(struct pv_worker *worker, long descriptors, const char *name);
static void test_wake(void *context);
static void test_sleep(long milliseconds);
static long test_descriptors(void);
static long long test_now_ms(void);
static void test_check(int holds, const char *what);

int
main(
	int argc,
	char **argv)
{
	int real;
	int fake;

	/* A hung case ends the program rather than the run. */
	(void)alarm(110U);

	/* The mode and the documents' directory. */
	if (argc != 3) {
		test_check(0, "the arguments are the mode and the documents' directory");
		return 1;
	}
	test_documents = argv[2];

	/* Which program this build starts; each comparison is 0 for its own. */
	real = strcmp(argv[1], "real");
	fake = strcmp(argv[1], "fake");

	/* The cases of that program. */
	if (real == 0) {
		test_real();
	} else if (fake == 0) {
		test_silent("silent.pdf");
		test_silent("silent-small.pdf");
		test_repeat("silent-small.pdf");
		test_tile_dies();
	} else {
		test_check(0, "the mode is real or fake");
	}

	/* A failed check fails the program. */
	if (test_failures != 0)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/* The cases that need a helper that reads documents. */
static void
test_real(void)
{
	/* What opening gives and what may be asked after it. */
	test_pages();
	test_drawing();
	test_contents();
	test_passwords();
	test_refused("no-such.pdf", NULL, ENOENT, 0);

	/* What closing costs. */
	test_untaken();
	test_repeat("one.pdf");

	/* No worker closes nothing. */
	pv_worker_close(NULL);
}

/* A document of two pages: its sizes, then a question and its answer. */
static void
test_pages(void)
{
	struct pv_worker *worker;
	struct pv_answer answer;
	struct pv_ask ask;
	long descriptors;
	int taken;
	int busy;
	int error;
	int wakes;

	/* The document opens and says its two pages. */
	descriptors = test_descriptors();
	test_wakes = 0;
	worker = test_start("two.pdf", NULL);
	if (worker == NULL)
		return;
	taken = test_woken(1);
	test_check(taken == 1, "two: the opening wakes");

	/* An answer not taken keeps the worker busy. */
	memset(&ask, 0, sizeof(ask));
	ask.kind = PV_ASK_DRAW;
	error = pv_worker_ask(worker, &ask);
	test_check(error == EBUSY, "two: no question before the opening is taken");
	busy = pv_worker_busy(worker);
	test_check(busy == 1, "two: busy before the opening is taken");

	/* The opening's answer. */
	taken = pv_worker_take(worker, &answer);
	test_check(taken == 1, "two: the opening is taken");
	test_check(answer.ask.kind == PV_ASK_OPEN, "two: the answer is of the opening");
	test_check(answer.error == 0 && answer.locked == 0, "two: it opens without a password");
	test_check(answer.count == 2U, "two: two pages");
	if (answer.count == 2U && answer.sides != NULL) {
		test_check(answer.sides[0] == 200.0f && answer.sides[1] == 100.0f, "two: the first page is 200 by 100");
		test_check(answer.sides[2] == 612.0f && answer.sides[3] == 792.0f, "two: the second page is 612 by 792");
	}
	test_check(answer.outline == NULL && answer.mode == PDF_PAGE_MODE_NONE, "two: no table of contents");
	pv_answer_release(&answer);
	test_check(answer.sides == NULL && answer.count == 0U, "two: a released answer is empty");

	/* Nothing more to take, and the worker is free. */
	taken = pv_worker_take(worker, &answer);
	test_check(taken == 0, "two: one answer is taken once");
	busy = pv_worker_busy(worker);
	test_check(busy == 0, "two: idle after the opening");

	/* The opening is not a question the window puts. */
	ask.kind = PV_ASK_OPEN;
	error = pv_worker_ask(worker, &ask);
	test_check(error == EINVAL, "two: the opening cannot be asked");

	/* A drawing is taken, a second question at once is not. */
	ask.kind = PV_ASK_DRAW;
	ask.page = 1U;
	ask.scale = 1.0;
	ask.width = 612;
	ask.height = 792;
	ask.thumbnail = 1;
	ask.mark = 0x1234U;
	error = pv_worker_ask(worker, &ask);
	test_check(error == 0, "two: a drawing is asked");
	error = pv_worker_ask(worker, &ask);
	test_check(error == EBUSY, "two: a second question at once is refused");

	/* Its answer gives the question back. */
	taken = test_answer(worker, 2, &answer);
	test_check(taken == 1, "two: the drawing is answered");
	if (taken == 1) {
		test_check(answer.ask.kind == PV_ASK_DRAW && answer.ask.page == 1U && answer.ask.mark == 0x1234U, "two: the answer carries the question");
		test_check(answer.ask.thumbnail == 1, "two: the answer carries the thumbnail mark");
		test_check(answer.error == 0 && answer.pixels != NULL, "two: the page is drawn");
		test_check(answer.width == 612 && answer.height == 792, "two: at the size asked for");
		pv_answer_release(&answer);
	}

	/* Then another may be put. */
	ask.kind = PV_ASK_TEXT;
	error = pv_worker_ask(worker, &ask);
	test_check(error == 0, "two: a question after the answer");
	taken = test_answer(worker, 3, &answer);
	test_check(taken == 1, "two: the text is answered");
	if (taken == 1)
		pv_answer_release(&answer);

	/* Closed, with a wake for each answer and no other. */
	test_end(worker, descriptors, "two");
	wakes = portable_atomic_load(&test_wakes, PORTABLE_ACQUIRE);
	test_check(wakes == 3, "two: one wake an answer");
}

/* A page with a rectangle, text and images: what drawing, text and images give. */
static void
test_drawing(void)
{
	struct pv_worker *worker;
	struct pv_answer answer;
	long descriptors;
	int wakes;
	int taken;

	/* The document opens. */
	descriptors = test_descriptors();
	test_wakes = 0;
	worker = test_start("draw.pdf", NULL);
	if (worker == NULL)
		return;
	wakes = 1;
	taken = test_answer(worker, wakes, &answer);
	test_check(taken == 1, "draw: the opening is answered");
	if (taken == 1) {
		test_check(answer.error == 0 && answer.count == 1U, "draw: one page");
		pv_answer_release(&answer);
	}

	/* Each question in turn, one at a time. */
	test_draw_page(worker, &wakes);
	test_draw_text(worker, &wakes);
	test_draw_images(worker, &wakes);
	test_draw_refused(worker, &wakes);
	test_end(worker, descriptors, "draw");
}

/* A drawing asked at a size it may not have is refused, with no pixels. */
static void
test_draw_refused(
	struct pv_worker *worker,
	int *wakes)
{
	struct pv_answer answer;
	struct pv_ask ask;
	int taken;

	/* Too wide, though its pixels are few. */
	memset(&ask, 0, sizeof(ask));
	ask.kind = PV_ASK_DRAW;
	ask.scale = 1.0;
	ask.width = 9000;
	ask.height = 1;
	taken = test_put(worker, &ask, wakes, &answer, "draw: too wide is answered");
	if (taken == 1) {
		test_check(answer.error == EINVAL && answer.pixels == NULL, "draw: 9000 by 1 is EINVAL");
		pv_answer_release(&answer);
	}

	/* No pixels at all. */
	ask.width = 0;
	taken = test_put(worker, &ask, wakes, &answer, "draw: empty is answered");
	if (taken == 1) {
		test_check(answer.error == EINVAL && answer.pixels == NULL, "draw: 0 by 1 is EINVAL");
		pv_answer_release(&answer);
	}
}

/* The whole page at scale 1: the rectangle's colour on white, and no flags. */
static void
test_draw_page(
	struct pv_worker *worker,
	int *wakes)
{
	struct pv_answer answer;
	struct pv_ask ask;
	uint32_t inside;
	uint32_t outside;
	int taken;

	/* The page as a thumbnail, with a mark of the asker's. */
	memset(&ask, 0, sizeof(ask));
	ask.kind = PV_ASK_DRAW;
	ask.scale = 1.0;
	ask.width = 612;
	ask.height = 792;
	ask.thumbnail = 1;
	ask.mark = 0x55U;
	taken = test_put(worker, &ask, wakes, &answer, "draw: the page is answered");
	if (taken != 1)
		return;

	/* The question back, and the pixels. */
	test_check(answer.ask.thumbnail == 1 && answer.ask.mark == 0x55U, "draw: the thumbnail and the mark come back");
	test_check(answer.error == 0 && answer.pixels != NULL, "draw: pixels");
	test_check(answer.width == 612 && answer.height == 792, "draw: 612 by 792");
	test_check(answer.flags == 0U, "draw: no flags");

	/* The rectangle covers 100 to 300 across and 92 to 192 down. */
	if (answer.pixels != NULL) {
		inside = test_pixel(&answer, 200, 140);
		outside = test_pixel(&answer, 20, 20);
		test_check(inside == TEST_RED, "draw: the rectangle is red");
		test_check(outside == TEST_WHITE, "draw: the paper is white");
	}
	pv_answer_release(&answer);
}

/* The page's text: the two characters it draws. */
static void
test_draw_text(
	struct pv_worker *worker,
	int *wakes)
{
	struct pv_answer answer;
	struct pv_ask ask;
	int taken;

	/* Asks for the first page's characters. */
	memset(&ask, 0, sizeof(ask));
	ask.kind = PV_ASK_TEXT;
	taken = test_put(worker, &ask, wakes, &answer, "draw: the text is answered");
	if (taken != 1)
		return;

	/* AB, and nothing else. */
	test_check(answer.error == 0 && answer.text != NULL, "draw: a text");
	if (answer.text != NULL) {
		test_check(answer.text->count == 2U, "draw: two characters");
		if (answer.text->count == 2U) {
			test_check(answer.text->characters[0].character == 'A', "draw: the first is A");
			test_check(answer.text->characters[1].character == 'B', "draw: the second is B");
		}
	}
	pv_answer_release(&answer);
}

/* The images at points: one inside the page, none, and one half past the left edge. */
static void
test_draw_images(
	struct pv_worker *worker,
	int *wakes)
{
	struct pv_answer answer;
	struct pv_ask ask;
	uint32_t first;
	uint32_t middle;
	uint32_t last;
	int taken;

	/* The first image covers 100 to 200 across and 592 to 692 down. */
	memset(&ask, 0, sizeof(ask));
	ask.kind = PV_ASK_IMAGE;
	ask.x = 150.0;
	ask.y = 642.0;
	taken = test_put(worker, &ask, wakes, &answer, "draw: the image is answered");
	if (taken == 1) {
		test_check(answer.error == 0 && answer.found == 1, "image: found");
		test_check(fabs(answer.quad[0] - 100.0) < 0.01 || fabs(answer.quad[0] - 200.0) < 0.01, "image: a corner at its side");
		test_check(answer.width == 200 && answer.height == 200, "image: twice its points");
		if (answer.pixels != NULL) {
			first = test_pixel(&answer, 10, 10);
			middle = test_pixel(&answer, 100, 100);
			last = test_pixel(&answer, 189, 189);
			test_check(first == TEST_BLUE && middle == TEST_BLUE && last == TEST_BLUE, "image: its colour");
		}
		test_check(answer.pixels != NULL, "image: pixels");
		pv_answer_release(&answer);
	}

	/* Nothing is at this point. */
	ask.x = 300.0;
	ask.y = 300.0;
	taken = test_put(worker, &ask, wakes, &answer, "draw: the empty point is answered");
	if (taken == 1) {
		test_check(answer.error == 0 && answer.found == 0 && answer.pixels == NULL, "image: none outside");
		pv_answer_release(&answer);
	}

	/* The second image runs from 50 points left of the page to 50 inside it. */
	ask.x = 10.0;
	ask.y = 442.0;
	taken = test_put(worker, &ask, wakes, &answer, "draw: the overhanging image is answered");
	if (taken == 1) {
		test_check(answer.error == 0 && answer.found == 1, "image: the overhanging one found");
		test_check(answer.width == 200 && answer.height == 200, "image: the whole of it");
		if (answer.pixels != NULL) {
			first = test_pixel(&answer, 50, 100);
			last = test_pixel(&answer, 150, 100);
			test_check(first == TEST_BLUE, "image: the part past the page's left edge is drawn too");
			test_check(last == TEST_BLUE, "image: inside the page is its colour");
		}
		pv_answer_release(&answer);
	}
}

/* Puts a question and takes its answer, counting the wake; 1 with the answer. */
static int
test_put(
	struct pv_worker *worker,
	const struct pv_ask *ask,
	int *wakes,
	struct pv_answer *answer,
	const char *what)
{
	int error;
	int taken;

	/* The question, which an idle worker takes. */
	error = pv_worker_ask(worker, ask);
	test_check(error == 0, what);
	if (error != 0)
		return 0;

	/* Its answer. */
	(*wakes)++;
	taken = test_answer(worker, *wakes, answer);
	test_check(taken == 1, what);

	/* Reports whether there was one. */
	return taken;
}

/* The pixel at (x, y) of an answer. */
static uint32_t
test_pixel(
	const struct pv_answer *answer,
	int x,
	int y)
{
	/* Rows have no padding. */
	return answer->pixels[(size_t)y * (size_t)answer->width + (size_t)x];
}

/* A helper that ends at every tile: the drawing fails, and the text is still read. */
static void
test_tile_dies(void)
{
	struct pv_worker *worker;
	struct pv_answer answer;
	struct pv_ask ask;
	long descriptors;
	int wakes;
	int taken;

	/* The document opens, its helper answering the pages. */
	descriptors = test_descriptors();
	test_wakes = 0;
	worker = test_start("tile-die.pdf", NULL);
	if (worker == NULL)
		return;
	wakes = 1;
	taken = test_answer(worker, wakes, &answer);
	test_check(taken == 1, "tile-die: the opening is answered");
	if (taken == 1) {
		test_check(answer.error == 0 && answer.count == 3U, "tile-die: three pages");
		pv_answer_release(&answer);
	}

	/* The helper ends at the tile, and so does the one started to ask again. */
	memset(&ask, 0, sizeof(ask));
	ask.kind = PV_ASK_DRAW;
	ask.scale = 1.0;
	ask.width = 64;
	ask.height = 64;
	taken = test_put(worker, &ask, &wakes, &answer, "tile-die: the drawing is answered");
	if (taken == 1) {
		test_check(answer.error == EIO && answer.pixels == NULL, "tile-die: EIO with no pixels");
		pv_answer_release(&answer);
	}

	/* The next helper reads the text. */
	memset(&ask, 0, sizeof(ask));
	ask.kind = PV_ASK_TEXT;
	taken = test_put(worker, &ask, &wakes, &answer, "tile-die: the text is answered");
	if (taken == 1) {
		test_check(answer.error == 0 && answer.text != NULL && answer.text->count == 1U, "tile-die: the text is read after it");
		pv_answer_release(&answer);
	}
	test_end(worker, descriptors, "tile-die");
}

/* A document with a table of contents, which it asks to be shown. */
static void
test_contents(void)
{
	struct pv_worker *worker;
	struct pv_answer answer;
	long descriptors;
	int taken;

	/* The document opens. */
	descriptors = test_descriptors();
	test_wakes = 0;
	worker = test_start("outline.pdf", NULL);
	if (worker == NULL)
		return;
	taken = test_answer(worker, 1, &answer);
	test_check(taken == 1, "outline: the opening is answered");

	/* The five rows and the wish. */
	if (taken == 1) {
		test_check(answer.error == 0 && answer.count == 1U, "outline: one page");
		test_check(answer.outline != NULL && answer.outline->count == 5U, "outline: five rows");
		test_check(answer.mode == PDF_PAGE_MODE_OUTLINE, "outline: asked to be shown");
		pv_answer_release(&answer);
	}
	test_end(worker, descriptors, "outline");
}

/* An encrypted document without a password, with wrong ones and with the right one. */
static void
test_passwords(void)
{
	struct pv_worker *worker;
	struct pv_answer answer;
	char long_password[PDFP_PASSWORD_MAX + 40U];
	long descriptors;
	int taken;

	/* None, a wrong one and one too long for any document. */
	test_refused("locked.pdf", NULL, PDF_EPASSWORD, 1);
	test_refused("locked.pdf", "zq-wrong", PDF_EPASSWORD, 1);
	memset(long_password, 'a', sizeof(long_password));
	long_password[sizeof(long_password) - 1U] = '\0';
	test_refused("locked.pdf", long_password, PDF_EPASSWORD, 1);

	/* The right one. */
	descriptors = test_descriptors();
	test_wakes = 0;
	worker = test_start("locked.pdf", "zq-user");
	if (worker == NULL)
		return;
	taken = test_answer(worker, 1, &answer);
	test_check(taken == 1, "locked: the opening is answered");
	if (taken == 1) {
		test_check(answer.error == 0 && answer.locked == 0 && answer.count == 1U, "locked: the right password opens it");
		pv_answer_release(&answer);
	}
	test_end(worker, descriptors, "locked");
}

/* A document that does not open: the answer says why, and no question is taken. */
static void
test_refused(
	const char *name,
	const char *password,
	int expected,
	int expected_locked)
{
	struct pv_worker *worker;
	struct pv_answer answer;
	struct pv_ask ask;
	char what[256];
	long descriptors;
	int taken;
	int error;

	/* The opening. */
	descriptors = test_descriptors();
	test_wakes = 0;
	worker = test_start(name, password);
	if (worker == NULL)
		return;
	taken = test_woken(1);
	(void)snprintf(what, sizeof(what), "%s: the opening wakes", name);
	test_check(taken == 1, what);

	/* Already before the answer is taken, there is nothing to ask. */
	memset(&ask, 0, sizeof(ask));
	ask.kind = PV_ASK_DRAW;
	error = pv_worker_ask(worker, &ask);
	(void)snprintf(what, sizeof(what), "%s: a question before the take is EIO (%d)", name, error);
	test_check(error == EIO, what);

	/* The answer says why. */
	taken = pv_worker_take(worker, &answer);
	(void)snprintf(what, sizeof(what), "%s: the refusal is taken", name);
	test_check(taken == 1, what);
	if (taken == 1) {
		(void)snprintf(what, sizeof(what), "%s: result %d, expected %d", name, answer.error, expected);
		test_check(answer.error == expected, what);
		(void)snprintf(what, sizeof(what), "%s: locked %d, expected %d", name, answer.locked, expected_locked);
		test_check(answer.locked == expected_locked, what);
		(void)snprintf(what, sizeof(what), "%s: nothing of a document", name);
		test_check(answer.count == 0U && answer.sides == NULL && answer.outline == NULL, what);
		pv_answer_release(&answer);
	}

	/* And none after it either. */
	error = pv_worker_ask(worker, &ask);
	(void)snprintf(what, sizeof(what), "%s: a question after the failure is EIO (%d)", name, error);
	test_check(error == EIO, what);
	test_end(worker, descriptors, name);
}

/* An answer never taken is let go of by the thread. */
static void
test_untaken(void)
{
	struct pv_worker *worker;
	long descriptors;
	int woken;

	/* The answer holds sizes and a table of contents; the leak check sees them if they stay. */
	descriptors = test_descriptors();
	test_wakes = 0;
	worker = test_start("outline.pdf", NULL);
	if (worker == NULL)
		return;
	woken = test_woken(1);
	test_check(woken == 1, "untaken: the opening is answered");
	test_end(worker, descriptors, "untaken");
}

/* A helper that says nothing: every call returns at once and closing ends it all. */
static void
test_silent(
	const char *name)
{
	struct pv_worker *worker;
	struct pv_answer answer;
	struct pv_ask ask;
	long long start;
	long long passed;
	long descriptors;
	long after;
	pid_t waited;
	char what[256];
	int taken;
	int busy;
	int error;
	int wakes;

	/* The opening goes on for as long as the helper is silent. */
	descriptors = test_descriptors();
	test_wakes = 0;
	worker = test_start(name, NULL);
	if (worker == NULL)
		return;

	/* While it does, there is nothing to take and nothing may be asked. */
	memset(&ask, 0, sizeof(ask));
	ask.kind = PV_ASK_DRAW;
	error = pv_worker_ask(worker, &ask);
	(void)snprintf(what, sizeof(what), "%s: a question while opening is EBUSY (%d)", name, error);
	test_check(error == EBUSY, what);
	busy = pv_worker_busy(worker);
	(void)snprintf(what, sizeof(what), "%s: busy while opening", name);
	test_check(busy == 1, what);
	taken = pv_worker_take(worker, &answer);
	(void)snprintf(what, sizeof(what), "%s: nothing to take while opening", name);
	test_check(taken == 0, what);

	/* A wait for a worker that is still open runs out. */
	start = test_now_ms();
	pv_workers_wait(TEST_SHORT_MS);
	passed = test_now_ms() - start;
	(void)snprintf(what, sizeof(what), "%s: the wait runs out (%lld ms)", name, passed);
	test_check(passed >= TEST_SHORT_MS - 1 && passed < TEST_ENDED_MS, what);

	/* Closing does not wait for the helper. */
	start = test_now_ms();
	pv_worker_close(worker);
	passed = test_now_ms() - start;
	(void)snprintf(what, sizeof(what), "%s: close returns (%lld ms)", name, passed);
	test_check(passed <= TEST_CLOSE_MS, what);

	/* The thread sees the cancel soon and takes its helper with it. */
	start = test_now_ms();
	pv_workers_wait(1000U);
	passed = test_now_ms() - start;
	(void)snprintf(what, sizeof(what), "%s: the thread ends (%lld ms)", name, passed);
	test_check(passed <= TEST_ENDED_MS, what);
	waited = waitpid(-1, NULL, WNOHANG);
	(void)snprintf(what, sizeof(what), "%s: no child is left", name);
	test_check(waited == -1 && errno == ECHILD, what);
	after = test_descriptors();
	(void)snprintf(what, sizeof(what), "%s: no descriptor is left", name);
	test_check(after == descriptors, what);

	/* Nobody was woken, then or later. */
	test_sleep(200L);
	wakes = portable_atomic_load(&test_wakes, PORTABLE_ACQUIRE);
	(void)snprintf(what, sizeof(what), "%s: no wake (%d)", name, wakes);
	test_check(wakes == 0, what);
}

/* Starts and closes at every stage of an opening leave nothing behind. */
static void
test_repeat(
	const char *name)
{
	struct pv_worker *worker;
	long long start;
	long long passed;
	long descriptors;
	long after;
	pid_t waited;
	char what[256];
	int turn;

	/* Each closed after 0 to 3 milliseconds. */
	descriptors = test_descriptors();
	for (turn = 0; turn < TEST_REPEATS; turn++) {
		worker = test_start(name, NULL);
		if (worker == NULL)
			return;
		test_sleep((long)(turn % 4));
		pv_worker_close(worker);
	}

	/* All of their threads end. */
	start = test_now_ms();
	pv_workers_wait(30000U);
	passed = test_now_ms() - start;
	(void)snprintf(what, sizeof(what), "%s repeated: the threads end (%lld ms)", name, passed);
	test_check(passed < 30000, what);
	after = test_descriptors();
	(void)snprintf(what, sizeof(what), "%s repeated: %ld descriptors, %ld before", name, after, descriptors);
	test_check(after == descriptors, what);
	waited = waitpid(-1, NULL, WNOHANG);
	(void)snprintf(what, sizeof(what), "%s repeated: no child is left", name);
	test_check(waited == -1 && errno == ECHILD, what);
}

/* Starts a worker for a document; NULL, with the failure counted, when it does not start. */
static struct pv_worker *
test_start(
	const char *name,
	const char *password)
{
	struct pv_worker *worker;
	char path[1024];
	char what[256];
	int error;

	/* The document in the directory the script made. */
	(void)snprintf(path, sizeof(path), "%s/%s", test_documents, name);
	worker = NULL;
	error = pv_worker_start(path, password, test_wake, &test_wakes, &worker);
	(void)snprintf(what, sizeof(what), "%s: starts (%d)", name, error);
	test_check(error == 0 && worker != NULL, what);

	/* The path was copied: the worker does not need this one. */
	memset(path, 0, sizeof(path));

	/* The worker, or NULL from the failed start. */
	return worker;
}

/* Waits for the wake of the answer number wakes, then takes it; 1 with the answer. */
static int
test_answer(
	struct pv_worker *worker,
	int wakes,
	struct pv_answer *answer)
{
	int woken;
	int taken;

	/* The answer is there once its wake has come. */
	woken = test_woken(wakes);
	if (woken == 0)
		return 0;

	/* Takes it. */
	taken = pv_worker_take(worker, answer);

	/* Reports whether there was one. */
	return taken;
}

/* Waits until wake was called wakes times; 1 when it was, 0 after too long. */
static int
test_woken(
	int wakes)
{
	long long start;
	long long passed;
	int seen;

	/* Looks again every millisecond. */
	start = test_now_ms();
	for (;;) {
		seen = portable_atomic_load(&test_wakes, PORTABLE_ACQUIRE);
		if (seen >= wakes)
			break;
		passed = test_now_ms() - start;
		if (passed > TEST_ANSWER_MS)
			return 0;
		test_sleep(1L);
	}

	/* Succeeded: it was called. */
	return 1;
}

/* Closes a worker and checks that no thread, descriptor or child is left. */
static void
test_end(
	struct pv_worker *worker,
	long descriptors,
	const char *name)
{
	char what[256];
	long after;
	pid_t waited;

	/* Closed, and its thread waited for. */
	pv_worker_close(worker);
	pv_workers_wait(5000U);
	after = test_descriptors();
	(void)snprintf(what, sizeof(what), "%s: no descriptor is left", name);
	test_check(after == descriptors, what);
	waited = waitpid(-1, NULL, WNOHANG);
	(void)snprintf(what, sizeof(what), "%s: no child is left", name);
	test_check(waited == -1 && errno == ECHILD, what);
}

/* Counts one call of wake. */
static void
test_wake(
	void *context)
{
	int *wakes;

	/* On the worker's thread. */
	wakes = context;
	(void)portable_atomic_add_fetch(wakes, 1, PORTABLE_RELEASE);
}

/* Sleeps for a short time, less than a second. */
static void
test_sleep(
	long milliseconds)
{
	struct timespec pause_time;

	/* One short sleep. */
	pause_time.tv_sec = 0;
	pause_time.tv_nsec = milliseconds * 1000000L;
	(void)nanosleep(&pause_time, NULL);
}

/* Counts the open descriptors (the one that reads the list is counted every time). */
static long
test_descriptors(void)
{
	struct dirent *entry;
	DIR *directory;
	long count;

	/* The list of this process's descriptors. */
	directory = opendir("/proc/self/fd");
	if (directory == NULL) {
		test_check(0, "the descriptors can be listed");
		return -1;
	}

	/* Counts every entry. */
	count = 0;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		count++;
	}
	(void)closedir(directory);

	/* Reports how many there are. */
	return count;
}

/* The monotonic clock, in milliseconds. */
static long long
test_now_ms(void)
{
	struct timespec now;

	/* Reads the clock, which does not jump. */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);

	/* Reports it in milliseconds. */
	return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* Counts and names a check that did not hold. */
static void
test_check(
	int holds,
	const char *what)
{
	/* A check that holds says nothing. */
	if (holds)
		return;

	/* Names the failure and counts it. */
	printf("failed: %s\n", what);
	test_failures++;
}
