/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Opening documents in PDF Viewer's helper and reading their pages' sizes and
 * text (pdfviewer/reader.h), on a Linux host.  The same program is built three times, with PV_HELPER_PROGRAM naming
 * the real keiland-pdf, a file that is not there and a helper that
 * misbehaves (pdfviewer-fake-helper.c); the first argument says which (real,
 * missing or fake) and the second where the documents are.  Run by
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
#include <pdf.h>
#include <pthread.h>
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

/* How many checks have failed in this run; the exit status follows it. */
static int test_failures;

/* Where the documents are, as the second argument names it. */
static const char *test_documents;

/* The cancel word of the readers that are never given up, which has to outlive them. */
static int test_cancel;

int main(int argc, char **argv);
static void test_real(void);
static void test_missing(void);
static void test_fake(void);
static void test_short_file(void);
static void test_sizes(void);
static void test_text(void);
static void test_same_as_library(const struct pdf_page_text *text, const char *path, size_t index);
static void test_text_dies(void);
static void test_text_silent(void);
static void test_text_bad(void);
static void test_die_once(void);
static void test_pages_change(void);
static void test_rewritten(void);
static struct pv_reader *test_begin(const char *name, long *descriptors);
static void test_end(struct pv_reader *reader, long descriptors, const char *name);
static void test_ask(struct pv_reader *reader, size_t index, int expected, const char *what);
static void test_opens(const char *name, long expected, const char *what);
static void test_open(const char *name, const char *password, int expected, int expected_locked, size_t expected_pages, int cancel_ms, long long most_ms);
static void test_path(char *path, size_t size, const char *name);
static void *test_cancel_later(void *argument);
static long test_descriptors(void);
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

	/* The cases of that program. */
	if (real == 0) {
		test_real();
		test_short_file();
		test_sizes();
		test_text();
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
	} else {
		test_check(0, "the mode is real, missing or fake");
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
	int cancel;
	int failed;
	int file;
	int error;

	/* The document, and a helper to send it to. */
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

	/* Lets go of both. */
	pv_helper_stop(&helper);
	(void)close(file);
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
	after = test_descriptors();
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
	after = test_descriptors();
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
