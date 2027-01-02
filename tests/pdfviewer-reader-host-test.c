/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Opening documents in PDF Viewer's helper and reading their pages' sizes,
 * text, pixels, outline and images (pdfviewer/reader.h), on a Linux host.  The same program is built three times, with PV_HELPER_PROGRAM naming
 * the real keiland-pdf, a file that is not there and a helper that
 * misbehaves (pdfviewer-fake-helper.c); the first argument says which (real,
 * missing or fake) and the second where the documents are.  A fourth mode,
 * thread, is a build whose helper is a thread of this process: it runs the
 * cases of the real helper and starts and stops one many times.  Run by
 * pdfviewer-reader-host-test.sh.
 */

#include "helper.h"
#include "reader.h"
#include "talk.h"

#include "userland/desktop/pdfhelper/protocol.h"
#include "userland/desktop/portable.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <pdf.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* When the canceller gives up, and how soon after its start the open has to end. */
#define TEST_CANCEL_MS		200
#define TEST_CANCELLED_MS	400

/* How far a box read through the helper may be from the one libpdf gives, in points. */
#define TEST_PLACE_SLACK	0.01

/* How far past its limit a silent helper may be given up on, and how much before it, in milliseconds. */
#define TEST_SILENT_LATE_MS	3000
#define TEST_SILENT_EARLY_MS	50

/* A case whose time is not looked at, and the longest a refused file may take. */
#define TEST_ANY_MS		60000
#define TEST_REFUSED_MS		1000

/* How long the descriptors of a helper's thread may stay after it is stopped, and how often it is stopped. */
#define TEST_SETTLE_MS		1000
#define TEST_CHURN		100

/* How far a corner of an image may be from where the document puts it, in points. */
#define TEST_CORNER_SLACK	0.01

/* The pixel the fake helper draws, as the reader has to give it: opaque. */
#define TEST_FAKE_PIXEL		0xff123456U

/* How many checks have failed in this run; the exit status follows it. */
static int test_failures;

/* Where the documents are, as the second argument names it. */
static const char *test_documents;

/* 1 when the helper is a thread, whose descriptors go a moment after it is stopped. */
static int test_threaded;

/* The cancel word of the readers that are never given up, which has to outlive them. */
static int test_cancel;

int main(int argc, char **argv);
static void test_real(void);
static void test_missing(void);
static void test_fake(void);
static void test_short_file(void);
static void test_churn(void);
static void test_sizes(void);
static void test_text(void);
static void test_same_as_library(const struct pdf_page_text *text, const char *path, size_t index);
static void test_text_dies(void);
static void test_text_silent(void);
static void test_text_bad(void);
static void test_die_once(void);
static void test_pages_change(void);
static void test_rewritten(void);
static void test_draw(void);
static void test_draw_refused(struct pv_reader *reader);
static void test_draw_white(void);
static void test_draw_area(struct pv_reader *reader, struct pdf_document *document, double scale, int left, int top, int width, int height);
static uint32_t *test_direct(struct pdf_document *document, double scale, int left, int top, int width, int height, unsigned *flags);
static void test_outline(void);
static void test_image(void);
static void test_tile_clear(void);
static void test_tile_flags(void);
static void test_outline_bad(void);
static void test_quad_nan(void);
static struct pv_reader *test_begin(const char *name, long *descriptors);
static void test_end(struct pv_reader *reader, long descriptors, const char *name);
static void test_ask(struct pv_reader *reader, size_t index, int expected, const char *what);
static void test_opens(const char *name, long expected, const char *what);
static void test_open(const char *name, const char *password, int expected, int expected_locked, size_t expected_pages, int cancel_ms, long long most_ms);
static void test_path(char *path, size_t size, const char *name);
static void *test_cancel_later(void *argument);
static long test_descriptors(void);
static long test_descriptors_after(long before);
static long long test_now_ms(void);
static void test_check(int holds, const char *what);

/*
 * Runs the cases of the program the helper was built to start.
 */
int
main(
	int argc,
	char **argv)
{
	int real;
	int missing;
	int fake;
	int thread;

	/* A hung case ends the program rather than the run. */
	(void)alarm(110U);

	/* The program to start and the documents' directory. */
	if (argc != 3) {
		test_check(0, "the arguments are the mode and the documents' directory");
		return 1;
	}
	test_documents = argv[2];

	/* Which program this build starts; each comparison is 0 for its own. */
	real = strcmp(argv[1], "real");
	missing = strcmp(argv[1], "missing");
	fake = strcmp(argv[1], "fake");
	thread = strcmp(argv[1], "thread");
	if (thread == 0)
		test_threaded = 1;

	/* The cases of that program. */
	if (real == 0 || thread == 0) {
		test_real();
		test_short_file();
		test_sizes();
		test_text();
		test_draw();
		test_draw_white();
		test_outline();
		test_image();
		if (thread == 0)
			test_churn();
	} else if (missing == 0) {
		test_missing();
	} else if (fake == 0) {
		test_fake();
		test_text_dies();
		test_text_silent();
		test_text_bad();
		test_die_once();
		test_pages_change();
		test_rewritten();
		test_tile_clear();
		test_tile_flags();
		test_outline_bad();
		test_quad_nan();
	} else {
		test_check(0, "the mode is real, missing, fake or thread");
	}

	/* A failed check fails the program. */
	if (test_failures != 0)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/* Documents opened by the real helper, and files that are no document. */
static void
test_real(void)
{
	char long_password[PDFP_PASSWORD_MAX + 2U];
	uid_t user;

	/* A document of one page, and the same one made large. */
	test_open("one.pdf", NULL, 0, 0, 1U, 0, TEST_ANY_MS);
	test_open("large.pdf", NULL, 0, 0, 1U, 0, TEST_ANY_MS);

	/* A password: none, a wrong one, one too long for any document, and the right one. */
	test_open("locked.pdf", NULL, PDF_EPASSWORD, 1, 0U, 0, TEST_ANY_MS);
	test_open("locked.pdf", "zq-wrong", PDF_EPASSWORD, 1, 0U, 0, TEST_ANY_MS);
	memset(long_password, 'a', sizeof(long_password));
	long_password[sizeof(long_password) - 1U] = '\0';
	test_open("locked.pdf", long_password, PDF_EPASSWORD, 1, 0U, 0, TEST_ANY_MS);
	test_open("locked.pdf", "zq-user", 0, 0, 1U, 0, TEST_ANY_MS);

	/* Files that are not PDF documents. */
	test_open("text.pdf", NULL, PDF_EFORMAT, 0, 0U, 0, TEST_ANY_MS);
	test_open("empty.pdf", NULL, PDF_EFORMAT, 0, 0U, 0, TEST_ANY_MS);

	/* A file the viewer may not read, which root always may. */
	user = geteuid();
	if (user == 0)
		printf("skipped: the unreadable file (running as root)\n");
	else
		test_open("unreadable.pdf", NULL, EACCES, 0, 0U, 0, TEST_ANY_MS);

	/* What is not a regular file, what is not there, and what is too large. */
	test_open("directory.pdf", NULL, EISDIR, 0, 0U, 0, TEST_REFUSED_MS);
	test_open("fifo.pdf", NULL, PDF_EFORMAT, 0, 0U, 0, TEST_REFUSED_MS);
	test_open("no-such.pdf", NULL, ENOENT, 0, 0U, 0, TEST_REFUSED_MS);
	test_open("huge.pdf", NULL, EFBIG, 0, 0U, 0, TEST_REFUSED_MS);
}

/*
 * With no helper program, a document cannot be opened, and what is refused
 * before a helper is started is still refused as itself.
 */
static void
test_missing(void)
{
	char long_password[PDFP_PASSWORD_MAX + 2U];

	/* No helper can be started. */
	test_open("one.pdf", NULL, ECHILD, 0, 0U, 0, TEST_ANY_MS);

	/* A file too large never gets as far as a helper. */
	test_open("huge.pdf", NULL, EFBIG, 0, 0U, 0, TEST_REFUSED_MS);

	/* Nor does a password too long to be sent. */
	memset(long_password, 'a', sizeof(long_password));
	long_password[sizeof(long_password) - 1U] = '\0';
	test_open("one.pdf", long_password, PDF_EPASSWORD, 1, 0U, 0, TEST_REFUSED_MS);
}

/* A helper that answers too soon, ends, says nothing or lies. */
static void
test_fake(void)
{
	/* Answers before the document was sent, one refusing it and one not. */
	test_open("early-nomem.pdf", NULL, ENOMEM, 0, 0U, 0, TEST_ANY_MS);
	test_open("early-ok.pdf", NULL, PDF_EFORMAT, 0, 0U, 0, TEST_ANY_MS);

	/* The end without an answer, and answers no document can have. */
	test_open("die.pdf", NULL, PDF_EFORMAT, 0, 0U, 0, TEST_ANY_MS);
	test_open("pages-max.pdf", NULL, PDF_EFORMAT, 0, 0U, 0, TEST_ANY_MS);
	test_open("no-pages.pdf", NULL, EINVAL, 0, 0U, 0, TEST_ANY_MS);

	/* Given up while the document is being sent, and while the answer is awaited. */
	test_open("silent.pdf", NULL, ECANCELED, 0, 0U, TEST_CANCEL_MS, TEST_CANCELLED_MS);
	test_open("silent-small.pdf", NULL, ECANCELED, 0, 0U, TEST_CANCEL_MS, TEST_CANCELLED_MS);
}

/* A file that gives fewer bytes than its length said is EIO. */
static void
test_short_file(void)
{
	struct pv_helper helper;
	struct pdfp_message reply;
	struct stat information;
	char path[1024];
	long before;
	long after;
	int cancel;
	int failed;
	int file;
	int error;

	/* The descriptors before, the document, and a helper to send it to. */
	before = test_descriptors();
	test_path(path, sizeof(path), "one.pdf");
	file = open(path, O_RDONLY);
	test_check(file >= 0, "the document of the short case opens");
	if (file < 0)
		return;
	failed = fstat(file, &information);
	test_check(failed == 0, "the document of the short case has a size");
	cancel = 0;
	error = pv_helper_start(&helper, &cancel);
	test_check(error == 0, "the helper of the short case starts");
	if (failed != 0 || error != 0) {
		pv_helper_stop(&helper);
		(void)close(file);
		return;
	}

	/* Says ten bytes more than the file has. */
	error = pv_talk_open(&helper, file, (uint64_t)information.st_size + 10U, "", &reply);
	test_check(error == EIO, "a file shorter than said is EIO");

	/* Lets go of both, and waits for the helper to be gone before the next case. */
	pv_helper_stop(&helper);
	(void)close(file);
	after = test_descriptors_after(before);
	test_check(after == before, "the short case leaves no descriptor");
}

/* Starting and stopping a helper many times leaves no descriptor. */
static void
test_churn(void)
{
	struct pv_helper helper;
	long before;
	long after;
	int started;
	int index;
	int error;

	/* The descriptors before. */
	before = test_descriptors();

	/* One helper after another, each stopped without a question. */
	started = 0;
	for (index = 0; index < TEST_CHURN; index++) {
		error = pv_helper_start(&helper, &test_cancel);
		if (error == 0)
			started++;
		pv_helper_stop(&helper);
	}
	test_check(started == TEST_CHURN, "churn: every helper starts");

	/* Their descriptors go as their threads end. */
	after = test_descriptors_after(before);
	test_check(after == before, "churn: no descriptor is left");
}

/* The sizes of the three pages, whole and in part, and of pages there are not. */
static void
test_sizes(void)
{
	struct pv_reader *reader;
	float sides[6];
	long descriptors;
	int error;

	/* The document of three pages. */
	reader = test_begin("three.pdf", &descriptors);
	if (reader == NULL)
		return;

	/* All of them; the third has no size that can be read. */
	memset(sides, 0x7f, sizeof(sides));
	error = pv_reader_sizes(reader, 0U, 3U, sides);
	test_check(error == 0, "the sizes of all pages are read");
	test_check(sides[0] == 200.0f && sides[1] == 100.0f, "the first page is 200 by 100");
	test_check(sides[2] == 612.0f && sides[3] == 792.0f, "the second page is 612 by 792");
	test_check(sides[4] == 0.0f && sides[5] == 0.0f, "a page without a readable box is 0 by 0");

	/* A part of them, none of them, and more than there are. */
	memset(sides, 0x7f, sizeof(sides));
	error = pv_reader_sizes(reader, 1U, 2U, sides);
	test_check(error == 0, "the sizes of the last two pages are read");
	test_check(sides[0] == 612.0f && sides[1] == 792.0f, "the first of the part is the second page");
	test_check(sides[2] == 0.0f && sides[3] == 0.0f, "the second of the part is the third page");
	error = pv_reader_sizes(reader, 3U, 0U, sides);
	test_check(error == 0, "no pages are no question");
	error = pv_reader_sizes(reader, 2U, 2U, sides);
	test_check(error == EINVAL, "a run past the last page is EINVAL");
	error = pv_reader_sizes(reader, 4U, 0U, sides);
	test_check(error == EINVAL, "a run from past the last page is EINVAL");

	/* Lets go of the document. */
	test_end(reader, descriptors, "three.pdf");
}

/* The text of a page with none, of one that draws AB, and of a page there is not. */
static void
test_text(void)
{
	struct pv_reader *reader;
	struct pdf_page_text *text;
	struct pdf_text_character *characters;
	char path[1024];
	long descriptors;
	int error;

	/* The document of three pages. */
	reader = test_begin("three.pdf", &descriptors);
	if (reader == NULL)
		return;

	/* A page without text has an empty one. */
	text = NULL;
	error = pv_reader_text(reader, 0U, &text);
	test_check(error == 0 && text != NULL, "a page without text has a text");
	if (text != NULL)
		test_check(text->count == 0U, "and it has no characters");
	pv_text_free(text);

	/* The page that draws two letters. */
	text = NULL;
	error = pv_reader_text(reader, 1U, &text);
	test_check(error == 0 && text != NULL, "the text of the second page is read");
	if (text != NULL) {
		test_check(text->count == 2U, "it has two characters");
		if (text->count == 2U) {
			characters = text->characters;
			test_check(characters[0].character == 'A' && characters[1].character == 'B', "they are A and B");
			test_check(characters[0].flags == 0U && characters[1].flags == PDF_TEXT_LINE_END, "the second ends the line");
			test_check(characters[0].quad[2] > characters[0].quad[0], "the box has a width");
			test_check(characters[0].quad[7] > characters[0].quad[1], "the box has a height");
		}
		test_path(path, sizeof(path), "three.pdf");
		test_same_as_library(text, path, 1U);
	}
	pv_text_free(text);

	/* A page the document does not have. */
	text = (struct pdf_page_text *)path;
	error = pv_reader_text(reader, 3U, &text);
	test_check(error == EINVAL && text == NULL, "a page past the last is EINVAL with no text");

	/* Lets go of the document; freeing no text does nothing. */
	pv_text_free(NULL);
	test_end(reader, descriptors, "three.pdf");
}

/* Compares a page's text with the one libpdf reads here: characters, flags and the boxes of the corners. */
static void
test_same_as_library(
	const struct pdf_page_text *text,
	const char *path,
	size_t index)
{
	struct pdf_document *document;
	struct pdf_page_text *direct;
	const struct pdf_text_character *mine;
	const struct pdf_text_character *theirs;
	static const size_t places[4] = { 0U, 1U, 4U, 5U };
	double edges[4];
	size_t at;
	size_t corner;
	size_t side;
	int error;

	/* The same page, read by the library in this process. */
	error = pdf_document_open(path, &document);
	test_check(error == 0, "the library opens the document");
	if (error != 0)
		return;
	error = pdf_page_text_open(document, index, &direct);
	test_check(error == 0, "the library reads the page's text");
	if (error != 0) {
		pdf_document_close(document);
		return;
	}

	/* The same characters in the same order. */
	test_check(direct->count == text->count, "the library has as many characters");
	for (at = 0U; at < direct->count && at < text->count; at++) {
		mine = &text->characters[at];
		theirs = &direct->characters[at];
		test_check(mine->character == theirs->character, "the same character");
		test_check(mine->flags == theirs->flags, "the same flags");

		/* The least and most of the library's corners: left, top, right, bottom. */
		edges[0] = theirs->quad[0];
		edges[1] = theirs->quad[1];
		edges[2] = theirs->quad[0];
		edges[3] = theirs->quad[1];
		for (corner = 1U; corner < 4U; corner++) {
			if (theirs->quad[2U * corner] < edges[0])
				edges[0] = theirs->quad[2U * corner];
			if (theirs->quad[2U * corner + 1U] < edges[1])
				edges[1] = theirs->quad[2U * corner + 1U];
			if (theirs->quad[2U * corner] > edges[2])
				edges[2] = theirs->quad[2U * corner];
			if (theirs->quad[2U * corner + 1U] > edges[3])
				edges[3] = theirs->quad[2U * corner + 1U];
		}

		/* The box read through the helper is that one: its top left and bottom right corners. */
		for (side = 0U; side < 4U; side++) {
			test_check(mine->quad[places[side]] - edges[side] <= TEST_PLACE_SLACK &&
				   edges[side] - mine->quad[places[side]] <= TEST_PLACE_SLACK, "the same box");
		}
	}

	/* Lets go of the library's reading. */
	pdf_page_text_close(direct);
	pdf_document_close(document);
}

/* A page that ends its helper costs that page only, and eight failed helpers cost the document. */
static void
test_text_dies(void)
{
	struct pv_reader *reader;
	float sides[2];
	long descriptors;
	int dead;
	int error;

	/* Opened by the first helper, which answers the other pages. */
	reader = test_begin("text-die.pdf", &descriptors);
	if (reader == NULL)
		return;
	test_ask(reader, 0U, 0, "text-die: the first page is read");

	/* The bad page ends the helper and the one started to ask again. */
	test_ask(reader, 1U, EIO, "text-die: the bad page is EIO");
	test_opens("text-die", 2, "text-die: one more helper for asking again");
	test_ask(reader, 0U, 0, "text-die: the first page is read after it");
	test_ask(reader, 2U, 0, "text-die: the last page is read after it");
	test_opens("text-die", 3, "text-die: one more helper after the bad page");

	/* Six more failures: eight helpers, and the document is given up. */
	test_ask(reader, 1U, EIO, "text-die: the bad page again");
	test_ask(reader, 1U, EIO, "text-die: the bad page a third time");
	dead = pv_reader_dead(reader);
	test_check(dead == 0, "text-die: six failures leave the document");
	test_ask(reader, 1U, EIO, "text-die: the bad page a fourth time");
	dead = pv_reader_dead(reader);
	test_check(dead == 1, "text-die: eight failures give the document up");
	test_opens("text-die", 8, "text-die: eight helpers");

	/* A document given up starts no helper. */
	test_ask(reader, 0U, EIO, "text-die: a dead document has no text");
	error = pv_reader_sizes(reader, 0U, 1U, sides);
	test_check(error == EIO, "text-die: a dead document has no sizes");
	test_opens("text-die", 8, "text-die: no helper after the last failure");

	/* Lets go of the document. */
	test_end(reader, descriptors, "text-die.pdf");
}

/* A page the helper says nothing about is given up on in time, and not asked again. */
static void
test_text_silent(void)
{
	struct pv_reader *reader;
	long long start;
	long long passed;
	long descriptors;

	/* Opened, and the other pages answered. */
	reader = test_begin("text-silent.pdf", &descriptors);
	if (reader == NULL)
		return;

	/* The silent page, after about its limit. */
	start = test_now_ms();
	test_ask(reader, 1U, EIO, "text-silent: the silent page is EIO");
	passed = test_now_ms() - start;
	test_check(passed >= (long long)PV_TALK_ASK_MS - TEST_SILENT_EARLY_MS, "text-silent: the helper had its time");
	test_check(passed <= (long long)PV_TALK_ASK_MS + TEST_SILENT_LATE_MS, "text-silent: and not much more");
	test_opens("text-silent", 1, "text-silent: it is not asked again");

	/* The next question has a new helper. */
	test_ask(reader, 0U, 0, "text-silent: the first page is read after it");
	test_opens("text-silent", 2, "text-silent: by a new helper");

	/* Lets go of the document. */
	test_end(reader, descriptors, "text-silent.pdf");
}

/* A character that cannot be spoils the answer and costs the helper. */
static void
test_text_bad(void)
{
	struct pv_reader *reader;
	long descriptors;

	/* Opened. */
	reader = test_begin("text-bad.pdf", &descriptors);
	if (reader == NULL)
		return;

	/* The bad character is EIO, and the helper that sent it is not asked again. */
	test_ask(reader, 1U, EIO, "text-bad: the bad character is EIO");
	test_opens("text-bad", 1, "text-bad: no helper yet");
	test_ask(reader, 0U, 0, "text-bad: the first page is read after it");
	test_opens("text-bad", 2, "text-bad: by a new helper");

	/* Lets go of the document. */
	test_end(reader, descriptors, "text-bad.pdf");
}

/* A helper that ended once is replaced, and the question answered. */
static void
test_die_once(void)
{
	struct pv_reader *reader;
	long descriptors;

	/* Opened. */
	reader = test_begin("die-once.pdf", &descriptors);
	if (reader == NULL)
		return;

	/* The first helper ends at the question; the second answers it. */
	test_ask(reader, 0U, 0, "die-once: the question is answered");
	test_opens("die-once", 2, "die-once: by a second helper");

	/* Lets go of the document. */
	test_end(reader, descriptors, "die-once.pdf");
}

/* A second helper that finds another number of pages gives the document up. */
static void
test_pages_change(void)
{
	struct pv_reader *reader;
	long descriptors;
	int dead;

	/* Opened with three pages. */
	reader = test_begin("pages-change.pdf", &descriptors);
	if (reader == NULL)
		return;

	/* The first helper ends and the second has four pages. */
	test_ask(reader, 0U, EIO, "pages-change: the question is EIO");
	dead = pv_reader_dead(reader);
	test_check(dead == 1, "pages-change: the document is given up");
	test_ask(reader, 0U, EIO, "pages-change: and stays so");
	test_opens("pages-change", 2, "pages-change: no third helper");

	/* Lets go of the document. */
	test_end(reader, descriptors, "pages-change.pdf");
}

/* A file that changed its length while open gets no second helper. */
static void
test_rewritten(void)
{
	struct pv_reader *reader;
	char path[1024];
	long descriptors;
	ssize_t wrote;
	int dead;
	int file;

	/* Opened. */
	reader = test_begin("rewritten.pdf", &descriptors);
	if (reader == NULL)
		return;

	/* The file grows by a byte. */
	test_path(path, sizeof(path), "rewritten.pdf");
	file = open(path, O_WRONLY | O_APPEND);
	test_check(file >= 0, "rewritten: the file opens for writing");
	if (file >= 0) {
		wrote = write(file, "x", 1U);
		test_check(wrote == 1, "rewritten: the file grows");
		(void)close(file);
	}

	/* The first helper ends, and no other is given the changed file. */
	test_ask(reader, 0U, EIO, "rewritten: the question is EIO");
	dead = pv_reader_dead(reader);
	test_check(dead == 1, "rewritten: the document is given up");
	test_opens("rewritten", 1, "rewritten: no second helper");

	/* Lets go of the document. */
	test_end(reader, descriptors, "rewritten.pdf");
}

/* The pixels of a drawn page are the ones libpdf draws here, whole and in part. */
static void
test_draw(void)
{
	struct pv_reader *reader;
	struct pdf_document *document;
	char path[1024];
	uint32_t pixel;
	unsigned flags;
	unsigned red;
	unsigned green;
	long descriptors;
	int error;

	/* The page with a drawing, in a helper and read here. */
	reader = test_begin("draw.pdf", &descriptors);
	if (reader == NULL)
		return;
	test_path(path, sizeof(path), "draw.pdf");
	error = pdf_document_open(path, &document);
	test_check(error == 0, "the library opens the drawing");
	if (error != 0) {
		test_end(reader, descriptors, "draw.pdf");
		return;
	}

	/* The whole page at three scales, the larger ones in several tiles. */
	test_draw_area(reader, document, 1.0, 0, 0, 612, 792);
	test_draw_area(reader, document, 1.5, 0, 0, 918, 1188);
	test_draw_area(reader, document, 2.7, 0, 0, 1652, 2138);

	/* Just past one tile each way, one pixel, past the bottom right and past the top left. */
	test_draw_area(reader, document, 2.7, 100, 200, 1025, 513);
	test_draw_area(reader, document, 2.7, 400, 900, 1, 1);
	test_draw_area(reader, document, 2.7, 1352, 1938, 600, 400);
	test_draw_area(reader, document, 1.0, -30, -20, 200, 100);

	/* The red rectangle covers (40, 242) to (240, 392): the pages compared are not empty ones. */
	pixel = 0U;
	error = pv_reader_draw(reader, 0U, 1.0, 140, 300, 1, 1, &pixel, &flags);
	red = (pixel >> 16) & 0xffU;
	green = (pixel >> 8) & 0xffU;
	test_check(error == 0 && red > 180U && green < 60U, "draw: the red rectangle is there");

	/* What cannot be drawn is refused, and the document stays. */
	test_draw_refused(reader);
	test_draw_area(reader, document, 1.0, 0, 0, 612, 792);

	/* Lets go of both. */
	pdf_document_close(document);
	test_end(reader, descriptors, "draw.pdf");
}

/* Pages, scales and areas that are not drawn. */
static void
test_draw_refused(
	struct pv_reader *reader)
{
	uint32_t pixel;
	unsigned flags;
	double none;
	int error;

	/* A page the document does not have. */
	error = pv_reader_draw(reader, 1U, 1.0, 0, 0, 1, 1, &pixel, &flags);
	test_check(error == EINVAL, "draw: a page past the last is EINVAL");

	/* Scales below, above and not a number. */
	none = strtod("nan", NULL);
	error = pv_reader_draw(reader, 0U, 0.001, 0, 0, 1, 1, &pixel, &flags);
	test_check(error == EINVAL, "draw: scale 0.001 is EINVAL");
	error = pv_reader_draw(reader, 0U, 65.0, 0, 0, 1, 1, &pixel, &flags);
	test_check(error == EINVAL, "draw: scale 65 is EINVAL");
	error = pv_reader_draw(reader, 0U, none, 0, 0, 1, 1, &pixel, &flags);
	test_check(error == EINVAL, "draw: a scale that is not a number is EINVAL");

	/* An area without pixels, and one past what an int holds. */
	error = pv_reader_draw(reader, 0U, 1.0, 0, 0, 0, 1, &pixel, &flags);
	test_check(error == EINVAL, "draw: no columns is EINVAL");
	error = pv_reader_draw(reader, 0U, 1.0, 0, 0, 1, -1, &pixel, &flags);
	test_check(error == EINVAL, "draw: rows below 0 is EINVAL");
	error = pv_reader_draw(reader, 0U, 1.0, INT_MAX, 0, 1, 1, &pixel, &flags);
	test_check(error == EINVAL, "draw: a right edge past an int is EINVAL");
	error = pv_reader_draw(reader, 0U, 1.0, 0, INT_MAX, 1, 1, &pixel, &flags);
	test_check(error == EINVAL, "draw: a bottom edge past an int is EINVAL");
}

/* A page that draws nothing is all white. */
static void
test_draw_white(void)
{
	struct pv_reader *reader;
	uint32_t *pixels;
	unsigned flags;
	long descriptors;
	size_t count;
	size_t other;
	size_t at;
	int error;

	/* The first of the three pages has nothing on it. */
	reader = test_begin("three.pdf", &descriptors);
	if (reader == NULL)
		return;
	count = (size_t)1025 * 513;
	pixels = calloc(count, sizeof(*pixels));
	test_check(pixels != NULL, "white: the pixels are made");
	if (pixels == NULL) {
		test_end(reader, descriptors, "three.pdf");
		return;
	}

	/* Four tiles, none of them written to the shared file. */
	flags = 0x7fU;
	error = pv_reader_draw(reader, 0U, 1.0, 0, 0, 1025, 513, pixels, &flags);
	test_check(error == 0 && flags == 0U, "white: the page is drawn without flags");
	other = 0U;
	for (at = 0U; at < count; at++) {
		if (pixels[at] != 0xffffffffU)
			other++;
	}
	test_check(other == 0U, "white: every pixel is white");

	/* Lets go of both. */
	free(pixels);
	test_end(reader, descriptors, "three.pdf");
}

/*
 * Draws an area of the first page through the helper and with libpdf here and
 * compares every pixel; outside the page the pixels have to be white.
 */
static void
test_draw_area(
	struct pv_reader *reader,
	struct pdf_document *document,
	double scale,
	int left,
	int top,
	int width,
	int height)
{
	uint32_t *mine;
	uint32_t *theirs;
	unsigned flags;
	unsigned direct_flags;
	long long start;
	long long helped;
	long long direct;
	size_t count;
	size_t differ;
	size_t outside;
	size_t at;
	double across;
	double down;
	char what[256];
	int error;

	/* Through the helper, over pixels that are none of the page's. */
	count = (size_t)width * (size_t)height;
	mine = calloc(count, sizeof(*mine));
	test_check(mine != NULL, "draw: the pixels are made");
	if (mine == NULL)
		return;
	start = test_now_ms();
	error = pv_reader_draw(reader, 0U, scale, left, top, width, height, mine, &flags);
	helped = test_now_ms() - start;
	(void)snprintf(what, sizeof(what), "draw %g at %d,%d %dx%d: result %d", scale, left, top, width, height, error);
	test_check(error == 0, what);

	/* The same area drawn here. */
	start = test_now_ms();
	theirs = test_direct(document, scale, left, top, width, height, &direct_flags);
	direct = test_now_ms() - start;
	if (theirs == NULL) {
		free(mine);
		return;
	}
	printf("draw %g at %d,%d %dx%d: helper %lld ms, direct %lld ms\n", scale, left, top, width, height, helped, direct);

	/* Pixel by pixel, naming the first few that differ, and those outside the page that are not white. */
	differ = 0U;
	outside = 0U;
	for (at = 0U; at < count; at++) {
		across = (double)left + (double)(at % (size_t)width);
		down = (double)top + (double)(at / (size_t)width);
		if (across + 1.0 <= 0.0 || down + 1.0 <= 0.0 || across >= 612.0 * scale + 1.0 || down >= 792.0 * scale + 1.0) {
			if (mine[at] != 0xffffffffU)
				outside++;
		}
		if (mine[at] == theirs[at])
			continue;
		if (differ < 5U)
			printf("differs at %zu,%zu: %08x, direct %08x\n", at % (size_t)width, at / (size_t)width, mine[at], theirs[at]);
		differ++;
	}
	(void)snprintf(what, sizeof(what), "draw %g at %d,%d %dx%d: %zu of %zu pixels differ", scale, left, top, width, height, differ, count);
	test_check(differ == 0U, what);
	(void)snprintf(what, sizeof(what), "draw %g at %d,%d %dx%d: %zu pixels outside the page are not white", scale, left, top, width, height, outside);
	test_check(outside == 0U, what);
	(void)snprintf(what, sizeof(what), "draw %g: flags %u, direct %u", scale, flags, direct_flags);
	test_check(flags == direct_flags, what);

	/* Lets go of the pixels. */
	free(theirs);
	free(mine);
}

/*
 * The area of the first page as libpdf draws it on white, moved so that
 * (left, top) is the first pixel; the caller frees it.  The protocol carries
 * the scale as a float, so that is the scale drawn at.
 */
static uint32_t *
test_direct(
	struct pdf_document *document,
	double scale,
	int left,
	int top,
	int width,
	int height,
	unsigned *flags)
{
	struct pdf_display_list *list;
	uint32_t *pixels;
	size_t count;
	size_t at;
	int error;

	/* White pixels. */
	count = (size_t)width * (size_t)height;
	pixels = malloc(count * sizeof(*pixels));
	test_check(pixels != NULL, "draw: the direct pixels are made");
	if (pixels == NULL)
		return NULL;
	for (at = 0U; at < count; at++)
		pixels[at] = 0xffffffffU;

	/* The page's drawing over them. */
	error = pdf_page_render(document, 0U, &list);
	test_check(error == 0, "draw: the library reads the page");
	if (error != 0) {
		free(pixels);
		return NULL;
	}
	*flags = list->flags;
	error = pdf_display_list_rasterize(list, pixels, (size_t)width, (size_t)width, (size_t)height,
					   (double)(float)scale, -(double)left, -(double)top);
	test_check(error == 0, "draw: the library draws the page");
	pdf_display_list_destroy(list);

	/* Succeeded: the caller holds the pixels. */
	return pixels;
}

/* The outline of a document that has one and of one that has none. */
static void
test_outline(void)
{
	static const char *const titles[5] = { "A", "B", "C", "D", "E" };
	static const unsigned depths[5] = { 0U, 1U, 2U, 0U, 1U };
	struct pv_reader *reader;
	struct pdf_document_outline *outline;
	const struct pdf_outline_row *row;
	unsigned flags;
	unsigned mode;
	long descriptors;
	size_t at;
	int same;
	int error;

	/* The five rows, which the document asks to be shown. */
	reader = test_begin("outline.pdf", &descriptors);
	if (reader == NULL)
		return;
	outline = NULL;
	mode = 99U;
	error = pv_reader_outline(reader, &outline, &mode);
	test_check(error == 0 && outline != NULL, "outline: it is read");
	test_check(mode == PDF_PAGE_MODE_OUTLINE, "outline: the document asks for it");
	if (outline != NULL) {
		test_check(outline->count == 5U, "outline: five rows");
		for (at = 0U; at < outline->count && at < 5U; at++) {
			row = &outline->rows[at];
			same = strcmp(row->title, titles[at]);
			test_check(same == 0, "outline: the title");
			test_check(row->depth == depths[at], "outline: the depth");
			test_check(row->page == 0U && row->top < 0.0, "outline: the first page, no place said");
			flags = 0U;
			if (at == 3U)
				flags = PDF_OUTLINE_CLOSED;
			test_check(row->flags == flags, "outline: only the fourth row is closed");
		}
	}
	pv_outline_free(outline);
	pv_outline_free(NULL);
	test_end(reader, descriptors, "outline.pdf");

	/* A document without one. */
	reader = test_begin("one.pdf", &descriptors);
	if (reader == NULL)
		return;
	outline = (struct pdf_document_outline *)titles;
	mode = 99U;
	error = pv_reader_outline(reader, &outline, &mode);
	test_check(error == 0 && outline == NULL, "outline: none is no rows");
	test_check(mode == PDF_PAGE_MODE_NONE, "outline: and nothing is asked for");
	test_end(reader, descriptors, "one.pdf");
}

/* The image of the drawing is found at its middle and nowhere else. */
static void
test_image(void)
{
	struct pv_reader *reader;
	double quad[8];
	double none;
	long descriptors;
	unsigned seen;
	unsigned corner;
	unsigned place;
	int right;
	int lower;
	int found;
	int error;

	/* The image covers 100 to 200 from the left and, 792 down, 592 to 692. */
	reader = test_begin("draw.pdf", &descriptors);
	if (reader == NULL)
		return;
	found = -1;
	memset(quad, 0, sizeof(quad));
	error = pv_reader_image(reader, 0U, 150.0, 642.0, quad, &found);
	test_check(error == 0 && found == 1, "image: found at its middle");

	/* Each corner is one of the four, and all four are there. */
	seen = 0U;
	for (corner = 0U; corner < 4U; corner++) {
		right = -1;
		lower = -1;
		if (fabs(quad[2U * corner] - 100.0) <= TEST_CORNER_SLACK)
			right = 0;
		if (fabs(quad[2U * corner] - 200.0) <= TEST_CORNER_SLACK)
			right = 1;
		if (fabs(quad[2U * corner + 1U] - 592.0) <= TEST_CORNER_SLACK)
			lower = 0;
		if (fabs(quad[2U * corner + 1U] - 692.0) <= TEST_CORNER_SLACK)
			lower = 1;
		test_check(right >= 0 && lower >= 0, "image: a corner is at 100 or 200 by 592 or 692");
		if (right >= 0 && lower >= 0) {
			place = (unsigned)(right + 2 * lower);
			seen |= 1U << place;
		}
	}
	test_check(seen == 0xfU, "image: the four corners");

	/* Nothing away from it, and no question about places there are not. */
	found = -1;
	error = pv_reader_image(reader, 0U, 10.0, 10.0, quad, &found);
	test_check(error == 0 && found == 0, "image: none at (10, 10)");
	none = strtod("nan", NULL);
	found = -1;
	error = pv_reader_image(reader, 0U, none, 10.0, quad, &found);
	test_check(error == 0 && found == 0, "image: none at a place that is not a number");
	found = -1;
	error = pv_reader_image(reader, 0U, 10.0, 2000000.0, quad, &found);
	test_check(error == 0 && found == 0, "image: none past the protocol's places");
	found = -1;
	error = pv_reader_image(reader, 1U, 10.0, 10.0, quad, &found);
	test_check(error == EINVAL && found == 0, "image: a page past the last is EINVAL");
	test_end(reader, descriptors, "draw.pdf");
}

/* A helper's alpha is not believed: every pixel comes opaque. */
static void
test_tile_clear(void)
{
	struct pv_reader *reader;
	uint32_t pixels[32];
	unsigned flags;
	long descriptors;
	size_t other;
	size_t at;
	int error;

	/* Opened. */
	reader = test_begin("tile-clear.pdf", &descriptors);
	if (reader == NULL)
		return;

	/* Eight by four pixels the helper wrote without alpha. */
	memset(pixels, 0, sizeof(pixels));
	error = pv_reader_draw(reader, 0U, 1.0, 0, 0, 8, 4, pixels, &flags);
	test_check(error == 0, "tile-clear: the tile is drawn");
	other = 0U;
	for (at = 0U; at < 32U; at++) {
		if (pixels[at] != TEST_FAKE_PIXEL)
			other++;
	}
	test_check(other == 0U, "tile-clear: every pixel is opaque");
	test_end(reader, descriptors, "tile-clear.pdf");
}

/* Flags no display list has are an answer that cannot be, and cost the helper. */
static void
test_tile_flags(void)
{
	struct pv_reader *reader;
	uint32_t pixels[32];
	unsigned flags;
	long descriptors;
	int error;

	/* Opened. */
	reader = test_begin("tile-flags.pdf", &descriptors);
	if (reader == NULL)
		return;

	/* The tile is EIO, and the next question has a new helper. */
	error = pv_reader_draw(reader, 0U, 1.0, 0, 0, 8, 4, pixels, &flags);
	test_check(error == EIO, "tile-flags: EIO");
	test_ask(reader, 0U, 0, "tile-flags: the first page is read after it");
	test_opens("tile-flags", 2, "tile-flags: by a new helper");
	test_end(reader, descriptors, "tile-flags.pdf");
}

/* A row whose title ends past the titles spoils the whole outline and costs the helper. */
static void
test_outline_bad(void)
{
	struct pv_reader *reader;
	struct pdf_document_outline *outline;
	unsigned mode;
	long descriptors;
	int error;

	/* Opened. */
	reader = test_begin("outline-bad.pdf", &descriptors);
	if (reader == NULL)
		return;

	/* No outline at all, and the next question has a new helper. */
	outline = NULL;
	mode = 99U;
	error = pv_reader_outline(reader, &outline, &mode);
	test_check(error == EIO && outline == NULL, "outline-bad: EIO and no outline");
	test_check(mode == PDF_PAGE_MODE_NONE, "outline-bad: and no wish");
	pv_outline_free(outline);
	test_ask(reader, 0U, 0, "outline-bad: the first page is read after it");
	test_opens("outline-bad", 2, "outline-bad: by a new helper");
	test_end(reader, descriptors, "outline-bad.pdf");
}

/* A corner that is not a number is an answer that cannot be, and costs the helper. */
static void
test_quad_nan(void)
{
	struct pv_reader *reader;
	double quad[8];
	long descriptors;
	int found;
	int error;

	/* Opened. */
	reader = test_begin("quad-nan.pdf", &descriptors);
	if (reader == NULL)
		return;

	/* Nothing found, and the next question has a new helper. */
	found = -1;
	error = pv_reader_image(reader, 0U, 1.0, 1.0, quad, &found);
	test_check(error == EIO && found == 0, "quad-nan: EIO and nothing found");
	test_ask(reader, 0U, 0, "quad-nan: the first page is read after it");
	test_opens("quad-nan", 2, "quad-nan: by a new helper");
	test_end(reader, descriptors, "quad-nan.pdf");
}

/* Opens a document that has to open; NULL, with the failure counted, when it does not. */
static struct pv_reader *
test_begin(
	const char *name,
	long *descriptors)
{
	struct pv_reader *reader;
	char path[1024];
	char what[256];
	int locked;
	int error;

	/* The descriptors before, and the document. */
	test_path(path, sizeof(path), name);
	*descriptors = test_descriptors();
	error = pv_reader_open(path, NULL, &test_cancel, &reader, &locked);
	(void)snprintf(what, sizeof(what), "%s: opens (%d)", name, error);
	test_check(error == 0, what);

	/* The reader, or NULL from the failed open. */
	return reader;
}

/* Closes a document and checks that no descriptor and no child is left. */
static void
test_end(
	struct pv_reader *reader,
	long descriptors,
	const char *name)
{
	char what[256];
	long after;
	pid_t waited;

	/* Closed. */
	pv_reader_close(reader);
	after = test_descriptors_after(descriptors);
	(void)snprintf(what, sizeof(what), "%s: no descriptor is left", name);
	test_check(after == descriptors, what);
	waited = waitpid(-1, NULL, WNOHANG);
	(void)snprintf(what, sizeof(what), "%s: no child is left", name);
	test_check(waited == -1 && errno == ECHILD, what);
}

/* Asks for one page's text of the fake documents and checks the result and what came with it. */
static void
test_ask(
	struct pv_reader *reader,
	size_t index,
	int expected,
	const char *what)
{
	struct pdf_page_text *text;
	char line[256];
	int error;

	/* Asks for the text. */
	text = NULL;
	error = pv_reader_text(reader, index, &text);
	(void)snprintf(line, sizeof(line), "%s (result %d)", what, error);
	test_check(error == expected, line);

	/* The one character the fake helper sends, or no text at all. */
	if (error == 0) {
		test_check(text != NULL && text->count == 1U, what);
		if (text != NULL && text->count == 1U)
			test_check(text->characters[0].character == 'A', what);
	} else {
		test_check(text == NULL, what);
	}
	pv_text_free(text);
}

/* Checks how many helpers of a fake document have opened it. */
static void
test_opens(
	const char *name,
	long expected,
	const char *what)
{
	struct stat information;
	char path[1024];
	char line[256];
	int failed;

	/* The log beside the document has a byte for each helper. */
	(void)snprintf(path, sizeof(path), "%s/%s.opens", test_documents, name);
	failed = stat(path, &information);
	if (failed != 0) {
		test_check(0, what);
		return;
	}
	(void)snprintf(line, sizeof(line), "%s (%ld helpers)", what, (long)information.st_size);
	test_check((long)information.st_size == expected, line);
}

/*
 * Opens one document and checks what came back and when, and that nothing of
 * the attempt is left; cancel_ms more than 0 gives it up from another thread.
 */
static void
test_open(
	const char *name,
	const char *password,
	int expected,
	int expected_locked,
	size_t expected_pages,
	int cancel_ms,
	long long most_ms)
{
	struct pv_reader *reader;
	pthread_t canceller;
	char path[1024];
	char what[256];
	size_t pages;
	long long start;
	long long passed;
	long before;
	long after;
	pid_t waited;
	int cancel;
	int cancelling;
	int created;
	int locked;
	int error;

	/* The descriptors before, and the canceller of a case that has one. */
	test_path(path, sizeof(path), name);
	before = test_descriptors();
	cancel = 0;
	cancelling = 0;
	start = test_now_ms();
	if (cancel_ms > 0) {
		created = pthread_create(&canceller, NULL, test_cancel_later, &cancel);
		test_check(created == 0, "the canceller starts");
		if (created == 0)
			cancelling = 1;
	}

	/* Opens it, with answers that have to be set. */
	locked = -1;
	reader = (struct pv_reader *)path;
	error = pv_reader_open(path, password, &cancel, &reader, &locked);
	passed = test_now_ms() - start;
	if (cancelling == 1)
		(void)pthread_join(canceller, NULL);

	/* The result, the lock and the time. */
	(void)snprintf(what, sizeof(what), "%s: result %d, expected %d", name, error, expected);
	test_check(error == expected, what);
	(void)snprintf(what, sizeof(what), "%s: locked %d, expected %d", name, locked, expected_locked);
	test_check(locked == expected_locked, what);
	(void)snprintf(what, sizeof(what), "%s: after %lld ms, at most %lld", name, passed, most_ms);
	test_check(passed <= most_ms, what);

	/* A reader only with success, with the document's pages. */
	if (error == 0) {
		pages = pv_reader_page_count(reader);
		(void)snprintf(what, sizeof(what), "%s: %zu pages, expected %zu", name, pages, expected_pages);
		test_check(pages == expected_pages, what);
	} else {
		(void)snprintf(what, sizeof(what), "%s: no reader", name);
		test_check(reader == NULL, what);
	}

	/* Closed: no descriptor and no child is left. */
	pv_reader_close(reader);
	after = test_descriptors_after(before);
	(void)snprintf(what, sizeof(what), "%s: no descriptor is left", name);
	test_check(after == before, what);
	waited = waitpid(-1, NULL, WNOHANG);
	(void)snprintf(what, sizeof(what), "%s: no child is left", name);
	test_check(waited == -1 && errno == ECHILD, what);
}

/* The path of one document. */
static void
test_path(
	char *path,
	size_t size,
	const char *name)
{
	/* In the directory the script made. */
	(void)snprintf(path, size, "%s/%s", test_documents, name);
}

/* Sets the cancel word, a moment after it is started. */
static void *
test_cancel_later(
	void *argument)
{
	struct timespec pause_time;
	int *cancel;

	/* Waits while the open waits for the helper. */
	pause_time.tv_sec = 0;
	pause_time.tv_nsec = TEST_CANCEL_MS * 1000000L;
	(void)nanosleep(&pause_time, NULL);

	/* The document is no longer wanted. */
	cancel = argument;
	portable_atomic_store(cancel, 1, PORTABLE_RELEASE);
	return NULL;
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

/*
 * Counts the open descriptors once they are back to before: at once for a
 * helper that is a process, and for a thread waits a moment for it to end.
 */
static long
test_descriptors_after(
	long before)
{
	struct timespec pause_time;
	long long start;
	long long passed;
	long count;

	/* A process's descriptors are gone when it is stopped. */
	count = test_descriptors();
	if (test_threaded == 0)
		return count;

	/* Looks again until the thread has closed its ends, or too long has passed. */
	pause_time.tv_sec = 0;
	pause_time.tv_nsec = 1000000L;
	start = test_now_ms();
	while (count != before) {
		passed = test_now_ms() - start;
		if (passed > TEST_SETTLE_MS)
			break;
		(void)nanosleep(&pause_time, NULL);
		count = test_descriptors();
	}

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
