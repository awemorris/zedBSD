/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The thread of the browser's library (library.c): nothing until a visit,
 * visits written together, the list dropping what comes beyond its most,
 * failures said once, what waits written at the end, and loads and erases
 * answered in the order asked; reads and changes of the bookmarks, their
 * failures, and a change still waiting at the end written.  The argument is an
 * empty folder the test works in.  The appends are counted through --wrap of history_store_append.
 */

#include "shell/history-store.h"
#include "shell/library.h"
#include "shell/library-file.h"

#include <sys/stat.h>
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The moment the visits are made at. */
#define TEST_NOW	1767052800000LL

/* The number of failed checks, and the folder the test works in. */
static int failures;
static char root[512];

/* The appends the library's thread made, and the times it woke the program. */
static atomic_int appends;
static atomic_int wakes;

int __real_history_store_append(const char *folder, const char *lines, size_t length, int64_t now_ms);
int __wrap_history_store_append(const char *folder, const char *lines, size_t length, int64_t now_ms);

static void check(int ok, const char *what);
static void wake(void *context);
static int wait_for(atomic_int *count, int wanted);
static int wait_answer(struct shell_library *library, struct shell_library_answer *answer);
static struct shell_library *open_in(const char *name, char *folder, size_t size);
static void visit_many(struct shell_library *library, int count, int first);
static int log_begin(void);
static void log_end(int saved, char *out, size_t size);
static int count_of(const char *text, const char *word);
static void test_idle(void);
static void test_together(void);
static void test_full(void);
static void test_failing(void);
static void test_closing(void);
static void test_none(void);
static void test_answers(void);
static void test_after_erase(void);
static void test_bookmarks(void);
static void write_file(const char *path, const char *text);
static int file_holds(const char *path, const char *words);
static int import_file(struct shell_library *library, const char *path, struct shell_library_answer *answer);
static void test_transfers(void);

/* Counts the appends, then does the real one. */
int
__wrap_history_store_append(
	const char *folder,
	const char *lines,
	size_t length,
	int64_t now_ms)
{
	atomic_fetch_add(&appends, 1);
	return __real_history_store_append(folder, lines, length, now_ms);
}

/* Records one check's outcome and says it. */
static void
check(
	int ok,
	const char *what)
{
	if (ok) {
		printf("ok   %s\n", what);
		return;
	}
	printf("FAIL %s\n", what);
	failures++;
}

/* The library's wake. */
static void
wake(
	void *context)
{
	(void)context;
	atomic_fetch_add(&wakes, 1);
}

/* Waits up to ten seconds for a count to reach what is wanted. */
static int
wait_for(
	atomic_int *count,
	int wanted)
{
	int i;

	for (i = 0; i < 1000; i++) {
		if (atomic_load(count) >= wanted)
			return 1;
		usleep(10000);
	}
	return 0;
}

/* Waits up to ten seconds for an answer. */
static int
wait_answer(
	struct shell_library *library,
	struct shell_library_answer *answer)
{
	int got;
	int i;

	for (i = 0; i < 1000; i++) {
		got = shell_library_take(library, answer);
		if (got)
			return 1;
		usleep(10000);
	}
	return 0;
}

/* Opens a library in a new data directory of the test's folder and gives its folder. */
static struct shell_library *
open_in(
	const char *name,
	char *folder,
	size_t size)
{
	struct shell_library *library;
	char directory[600];
	int error;

	snprintf(directory, sizeof(directory), "%s/%s", root, name);
	snprintf(folder, size, "%s/library", directory);
	if (mkdir(directory, 0700) != 0)
		exit(1);
	error = shell_library_open(&library, directory, wake, NULL);
	if (error != 0)
		exit(1);
	return library;
}

/* Records count visits of pages numbered from first. */
static void
visit_many(
	struct shell_library *library,
	int count,
	int first)
{
	char url[64];
	int i;

	for (i = 0; i < count; i++) {
		snprintf(url, sizeof(url), "https://e.org/%d", first + i);
		shell_library_visit(library, TEST_NOW + i, url, "T");
	}
}

/* Sends what is printed to a file; returns the saved output. */
static int
log_begin(void)
{
	char path[600];
	int saved;
	int descriptor;

	fflush(stdout);
	saved = dup(1);
	snprintf(path, sizeof(path), "%s/log", root);
	descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (saved < 0 || descriptor < 0)
		exit(1);
	dup2(descriptor, 1);
	close(descriptor);
	return saved;
}

/* Gives back the output and reads what was printed. */
static void
log_end(
	int saved,
	char *out,
	size_t size)
{
	char path[600];
	FILE *file;
	size_t got;

	fflush(stdout);
	dup2(saved, 1);
	close(saved);
	snprintf(path, sizeof(path), "%s/log", root);
	file = fopen(path, "r");
	if (file == NULL)
		exit(1);
	got = fread(out, 1U, size - 1U, file);
	out[got] = '\0';
	fclose(file);
}

/* How often a word comes in a text. */
static int
count_of(
	const char *text,
	const char *word)
{
	const char *at;
	int count;

	count = 0;
	for (at = strstr(text, word); at != NULL; at = strstr(at + 1, word))
		count++;
	return count;
}

/* Case 6: nothing is made before a visit. */
static void
test_idle(void)
{
	struct shell_library *library;
	struct stat information;
	char folder[640];

	library = open_in("idle", folder, sizeof(folder));
	shell_library_close(library);
	check(stat(folder, &information) != 0, "6 no folder without a visit");
}

/* Case 7: visits that come one after another are written together. */
static void
test_together(void)
{
	struct history_list list;
	struct shell_library *library;
	char folder[640];
	int held;
	int error;

	library = open_in("together", folder, sizeof(folder));
	error = library_folder_make(folder);
	check(error == 0, "7 the folder");
	error = library_lock(folder, &held);
	check(error == 0, "7 the lock holds the thread");
	atomic_store(&appends, 0);
	visit_many(library, 1, 0);
	check(wait_for(&appends, 1), "7 the thread takes the first visit");
	visit_many(library, 20, 1);
	library_unlock(held);
	shell_library_close(library);
	error = history_store_load(folder, &list);
	check(error == 0 && list.count == 21U, "7 all the visits are written");
	check(atomic_load(&appends) == 2, "7 the twenty that waited are one append");
	history_release(&list);
}

/* Case 8: a full list drops the newest and says so once. */
static void
test_full(void)
{
	struct history_list list;
	struct shell_library *library;
	char folder[640];
	char log[2000];
	int saved;
	int held;
	int error;

	library = open_in("full", folder, sizeof(folder));
	error = library_folder_make(folder);
	check(error == 0, "8 the folder");
	error = library_lock(folder, &held);
	check(error == 0, "8 the disk is held");
	atomic_store(&appends, 0);
	saved = log_begin();
	visit_many(library, 1, 0);
	wait_for(&appends, 1);
	visit_many(library, (int)SHELL_LIBRARY_QUEUE_MOST + 5, 1);
	log_end(saved, log, sizeof(log));
	library_unlock(held);
	shell_library_close(library);
	check(count_of(log, "ZBROWSER ERROR history-queue") == 1, "8 the full list is said once");
	error = history_store_load(folder, &list);
	check(error == 0 && list.count == SHELL_LIBRARY_QUEUE_MOST + 1U, "8 what was beyond the most is dropped");
	history_release(&list);
}

/* Case 9: each failure of writing is said once. */
static void
test_failing(void)
{
	struct shell_library *library;
	char folder[640];
	char log[2000];
	char expected[64];
	int saved;
	int descriptor;

	library = open_in("failing", folder, sizeof(folder));
	descriptor = open(folder, O_WRONLY | O_CREAT, 0600);
	check(descriptor >= 0, "9 a file is where the folder should be");
	close(descriptor);
	atomic_store(&appends, 0);
	saved = log_begin();
	visit_many(library, 1, 0);
	wait_for(&appends, 1);
	usleep(100000);
	visit_many(library, 1, 1);
	wait_for(&appends, 2);
	shell_library_close(library);
	log_end(saved, log, sizeof(log));
	snprintf(expected, sizeof(expected), "ZBROWSER ERROR history-write error=%d\n", ENOTDIR);
	check(count_of(log, expected) == 1 && count_of(log, "history-write") == 1, "9 the failure is said once");
}

/* Case 10: what waits is written before the end. */
static void
test_closing(void)
{
	struct history_list list;
	struct shell_library *library;
	char folder[640];
	int error;

	library = open_in("closing", folder, sizeof(folder));
	visit_many(library, 500, 0);
	shell_library_close(library);
	error = history_store_load(folder, &list);
	check(error == 0 && list.count == 500U, "10 the visits are written before the end");
	history_release(&list);
}

/* Case 11: no library does nothing. */
static void
test_none(void)
{
	struct shell_library_answer answer;
	struct history_erase erase;

	erase.from_ms = INT64_MIN;
	erase.to_ms = INT64_MAX;
	erase.url = NULL;
	erase.host = NULL;
	shell_library_visit(NULL, TEST_NOW, "https://e.org/", "T");
	shell_library_title(NULL, TEST_NOW, "https://e.org/", "T");
	check(shell_library_load(NULL) == ENOTSUP, "11 no library loads nothing");
	check(shell_library_erase(NULL, &erase) == ENOTSUP, "11 no library erases nothing");
	check(shell_library_take(NULL, &answer) == 0, "11 no library has no answer");
	shell_library_close(NULL);
	check(1, "11 closing no library");
}

/* Case 12: loads and erases answer in the order asked. */
static void
test_answers(void)
{
	struct shell_library_answer answer;
	struct shell_library *library;
	struct history_erase erase;
	char folder[640];
	int got;

	library = open_in("answers", folder, sizeof(folder));
	atomic_store(&wakes, 0);
	shell_library_visit(library, TEST_NOW, "https://e.org/a", "A");
	shell_library_title(library, TEST_NOW, "https://e.org/a", "Later");
	shell_library_visit(library, TEST_NOW + 1, "https://e.org/b", "B");
	check(shell_library_load(library) == 0, "12 a load is asked");
	erase.from_ms = INT64_MIN;
	erase.to_ms = INT64_MAX;
	erase.url = "https://e.org/a";
	erase.host = NULL;
	check(shell_library_erase(library, &erase) == 0, "12 an erase is asked");
	check(shell_library_load(library) == 0, "12 another load is asked");

	check(wait_for(&wakes, 3), "12 the program is woken for each");
	got = wait_answer(library, &answer);
	check(got && answer.kind == SHELL_LIBRARY_HISTORY && answer.error == 0 && answer.list.count == 2U, "12 the first load has both");
	check(got && answer.list.count == 2U && strcmp(answer.list.visits[0].title, "Later") == 0, "12 with the later title");
	if (got)
		history_release(&answer.list);
	got = wait_answer(library, &answer);
	check(got && answer.kind == SHELL_LIBRARY_ERASED && answer.error == 0 && answer.removed == 1U, "12 the erase takes one out");
	got = wait_answer(library, &answer);
	check(got && answer.kind == SHELL_LIBRARY_HISTORY && answer.list.count == 1U, "12 the second load has one");
	if (got)
		history_release(&answer.list);
	got = shell_library_take(library, &answer);
	check(got == 0, "12 no more answers");

	/* An answer nobody takes is freed by the close. */
	shell_library_load(library);
	wait_for(&wakes, 4);
	shell_library_close(library);
}

/* Case 14: a visit that comes after an erase was asked stays, one of this program or of another on the same folder. */
static void
test_after_erase(void)
{
	struct shell_library_answer answer;
	struct shell_library *first;
	struct shell_library *second;
	struct history_erase erase;
	char directory[600];
	char folder[640];
	int error;
	int got;

	first = open_in("after", folder, sizeof(folder));
	snprintf(directory, sizeof(directory), "%s/after", root);
	error = shell_library_open(&second, directory, wake, NULL);
	check(error == 0, "14 another program's library on the same folder");
	shell_library_visit(first, TEST_NOW, "https://e.org/old", "Old");
	erase.from_ms = INT64_MIN;
	erase.to_ms = INT64_MAX;
	erase.url = NULL;
	erase.host = NULL;
	check(shell_library_erase(first, &erase) == 0, "14 everything is erased");
	shell_library_visit(first, TEST_NOW + 1, "https://e.org/own", "Own");
	got = wait_answer(first, &answer);
	check(got && answer.kind == SHELL_LIBRARY_ERASED && answer.error == 0 && answer.removed == 1U, "14 the old visit is gone");
	shell_library_visit(second, TEST_NOW + 2, "https://e.org/other", "Other");
	shell_library_close(second);
	check(shell_library_load(first) == 0, "14 a load after");
	got = wait_answer(first, &answer);
	check(got && answer.kind == SHELL_LIBRARY_HISTORY && answer.list.count == 2U, "14 the visits that came after stay");
	if (got)
		history_release(&answer.list);
	shell_library_close(first);
}

/* Case 15: the bookmarks are read and changed on the thread, a failed change gives none, and a change waiting at the end is made. */
static void
test_bookmarks(void)
{
	struct shell_library_answer answer;
	struct shell_library *library;
	struct bookmark_change change;
	struct bookmark_list list;
	char folder[640];
	uint32_t made_folder;
	uint32_t first;
	uint32_t second;
	int error;
	int got;

	/* A new library has none. */
	library = open_in("bookmarks", folder, sizeof(folder));
	atomic_store(&wakes, 0);
	check(shell_library_bookmarks(library) == 0, "15 a read is asked");
	got = wait_answer(library, &answer);
	check(got && answer.kind == SHELL_LIBRARY_BOOKMARKS && answer.error == 0 && answer.changed == 0 && answer.bookmarks.count == 0U, "15 none yet");
	if (got)
		bookmark_release(&answer.bookmarks);

	/* A folder, then a page in it. */
	memset(&change, 0, sizeof(change));
	change.kind = BOOKMARK_ADD;
	change.parent = BOOKMARK_ROOT;
	change.title = "Work";
	change.when_ms = TEST_NOW;
	check(shell_library_change(library, &change, 0U) == 0, "15 a folder is asked");
	got = wait_answer(library, &answer);
	check(got && answer.kind == SHELL_LIBRARY_BOOKMARKS && answer.error == 0 && answer.changed == 1 && answer.made != 0U && answer.bookmarks.count == 1U, "15 the folder is made");
	made_folder = 0U;
	if (got) {
		made_folder = answer.made;
		bookmark_release(&answer.bookmarks);
	}
	change.parent = made_folder;
	change.url = "https://e.org/w";
	change.title = "Page";
	check(shell_library_change(library, &change, 5U) == 0, "15 a page is asked");
	got = wait_answer(library, &answer);
	check(got && answer.error == 0 && answer.bookmarks.count == 2U, "15 the page is added");
	check(got && answer.ticket == 5U, "15 the answer holds the asker's number");
	if (got)
		bookmark_release(&answer.bookmarks);

	/* A folder that is not there cannot hold one. */
	change.parent = made_folder + 100U;
	check(shell_library_change(library, &change, 0U) == 0, "15 a page in no folder is asked");
	got = wait_answer(library, &answer);
	check(got && answer.kind == SHELL_LIBRARY_BOOKMARKS && answer.error != 0 && answer.changed == 1 && answer.bookmarks.count == 0U, "15 a failed change gives no bookmarks");
	if (got)
		bookmark_release(&answer.bookmarks);

	/* A program that has not read the bookmarks adds to what the file holds, not to an empty list. */
	shell_library_close(library);
	library = NULL;
	{
		char directory[600];

		snprintf(directory, sizeof(directory), "%s/bookmarks", root);
		error = shell_library_open(&library, directory, wake, NULL);
		check(error == 0, "15 the library opens again");
	}
	change.parent = BOOKMARK_ROOT;
	change.title = "Unread";
	check(shell_library_change(library, &change, 0U) == 0, "15 an addition before any read");
	got = wait_answer(library, &answer);
	check(got && answer.error == 0 && answer.bookmarks.count == 3U, "15 the others are kept");
	if (got)
		bookmark_release(&answer.bookmarks);

	/*
	 * The library's window asks with numbers no browser window has; a window
	 * opened again gets another, so that the answer to the closed one is not
	 * its.
	 */
	first = shell_library_ticket(library);
	second = shell_library_ticket(library);
	check(first != second && (first & SHELL_LIBRARY_TICKET) != 0U && (second & SHELL_LIBRARY_TICKET) != 0U, "16 the library window's numbers are its own");
	change.parent = BOOKMARK_ROOT;
	change.title = "Closed window";
	check(shell_library_change(library, &change, first) == 0, "16 a change of a window then closed");
	got = wait_answer(library, &answer);
	check(got && shell_library_answers(&answer, first) == 1 && shell_library_answers(&answer, second) == 0, "16 the new window does not take it");
	check(got && shell_library_answers(&answer, 0U) == 0, "16 nobody waiting takes none");
	if (got)
		bookmark_release(&answer.bookmarks);
	check(shell_library_bookmarks(library) == 0, "16 a read");
	got = wait_answer(library, &answer);
	check(got && shell_library_answers(&answer, 0U) == 0 && shell_library_answers(&answer, first) == 0, "16 a read is no change's answer");
	if (got)
		bookmark_release(&answer.bookmarks);
	check(shell_library_ticket(NULL) == 0U, "16 no library gives no number");

	/* An answer nobody takes is freed by the close, and a change still waiting is made. */
	change.parent = BOOKMARK_ROOT;
	change.title = "Last";
	check(shell_library_bookmarks(library) == 0, "15 a read nobody takes");
	check(shell_library_change(library, &change, 0U) == 0, "15 a last change");
	shell_library_close(library);
	error = bookmark_store_load(folder, &list);
	check(error == 0 && list.count == 5U, "15 the last change is in the file");
	bookmark_release(&list);

	/* No library reads and changes nothing. */
	check(shell_library_bookmarks(NULL) == ENOTSUP, "15 no library reads no bookmarks");
	check(shell_library_change(NULL, &change, 0U) == ENOTSUP, "15 no library changes none");
}

/* Writes a whole file of the test's. */
static void
write_file(
	const char *path,
	const char *text)
{
	FILE *file;

	file = fopen(path, "w");
	if (file == NULL)
		return;
	(void)fputs(text, file);
	(void)fclose(file);
}

/* Tells whether a file's first bytes hold words. */
static int
file_holds(
	const char *path,
	const char *words)
{
	static char text[8192];
	FILE *file;
	size_t length;
	char *found;

	file = fopen(path, "r");
	if (file == NULL)
		return 0;
	length = fread(text, 1U, sizeof(text) - 1U, file);
	(void)fclose(file);
	text[length] = '\0';
	found = strstr(text, words);
	return found != NULL;
}

/* Asks to read a file and gives the answer; 0 when none comes. */
static int
import_file(
	struct shell_library *library,
	const char *path,
	struct shell_library_answer *answer)
{
	int error;
	int got;

	error = shell_library_import(library, path, "In", TEST_NOW, 7U);
	if (error != 0)
		return 0;
	got = wait_answer(library, answer);
	return got;
}

/* Reading another browser's file of bookmarks, and writing one. */
static void
test_transfers(void)
{
	static const char two[] =
	    "<DL><p><DT><H3>F</H3><DL><p><DT><A HREF=\"https://a.example/\">a</A></DL><p>"
	    "<DT><A HREF=\"https://b.example/\">b</A></DL><p>";
	struct shell_library_answer answer;
	struct shell_library *library;
	struct bookmark_list list;
	char folder[640];
	char source[640];
	char target[640];
	char beside[660];
	int error;
	int status;
	int got;
	int answers;
	int held;
	int descriptor;

	library = open_in("transfers", folder, sizeof(folder));
	snprintf(source, sizeof(source), "%s/from.html", root);
	snprintf(target, sizeof(target), "%s/bookmarks.html", root);
	snprintf(beside, sizeof(beside), "%s.new", target);

	/* The pages of a file go into a new folder, and the answer counts them. */
	write_file(source, two);
	got = import_file(library, source, &answer);
	check(got && answer.kind == SHELL_LIBRARY_BOOKMARKS && answer.import == 1 && answer.changed == 1 && answer.error == 0, "17 a file is read");
	check(got && answer.outcome == BOOKMARK_IMPORTED && answer.imported == 2U && answer.bookmarks.count == 4U, "17 two pages are counted and in");
	answers = 0;
	if (got)
		answers = shell_library_answers(&answer, 7U);
	check(answers == 1, "17 the answer is the asker's");
	if (got)
		bookmark_release(&answer.bookmarks);

	/* A file that is not there, one too large, and one with nothing change nothing. */
	got = import_file(library, "/nowhere/at/all.html", &answer);
	check(got && answer.error != 0 && answer.outcome == BOOKMARK_IMPORT_UNREADABLE && answer.bookmarks.count == 0U, "17 a file not there cannot be read");
	write_file(source, "");
	descriptor = open(source, O_WRONLY);
	status = -1;
	if (descriptor >= 0) {
		status = ftruncate(descriptor, (off_t)64 * 1024 * 1024 + 1);
		close(descriptor);
	}
	got = import_file(library, source, &answer);
	check(status == 0 && got && answer.error == EFBIG && answer.outcome == BOOKMARK_IMPORT_UNREADABLE, "17 a file over 64 MB cannot be read");
	write_file(source, "<DL><p></DL><p>");
	got = import_file(library, source, &answer);
	check(got && answer.outcome == BOOKMARK_IMPORT_NONE && answer.imported == 0U, "17 a file with no bookmark says so");
	error = bookmark_store_load(folder, &list);
	check(error == 0 && list.count == 4U, "17 and none of them changes the bookmarks");
	bookmark_release(&list);

	/* The bookmarks go out as a file that reads back. */
	error = shell_library_export(library, target, 9U);
	got = wait_answer(library, &answer);
	answers = 0;
	if (got)
		answers = shell_library_answers(&answer, 9U);
	check(error == 0 && got && answer.kind == SHELL_LIBRARY_EXPORTED && answer.error == 0 && answers == 1, "18 the bookmarks are written");
	held = file_holds(target, "<DT><A HREF=\"https://b.example/\"");
	check(held, "18 as a file of the form");
	got = import_file(library, target, &answer);
	check(got && answer.outcome == BOOKMARK_IMPORTED && answer.imported == 2U, "18 which reads back");
	if (got)
		bookmark_release(&answer.bookmarks);

	/* A file already beside the target is not written over. */
	write_file(beside, "the person's own");
	error = shell_library_export(library, target, 9U);
	got = wait_answer(library, &answer);
	check(error == 0 && got && answer.kind == SHELL_LIBRARY_EXPORTED && answer.error == EEXIST, "18 a file in the way of the writing is an error");
	held = file_holds(beside, "the person's own");
	check(held, "18 and it is left alone");

	/* A write into no folder fails. */
	error = shell_library_export(library, "/nowhere/at/all.html", 9U);
	got = wait_answer(library, &answer);
	check(error == 0 && got && answer.error != 0, "18 a file that cannot be written is an error");

	shell_library_close(library);
	check(shell_library_import(NULL, source, "In", TEST_NOW, 7U) == ENOTSUP, "17 no library reads no file");
	check(shell_library_export(NULL, target, 9U) == ENOTSUP, "18 no library writes none");
}

int
main(
	int argc,
	char **argv)
{
	if (argc != 2 || strlen(argv[1]) >= sizeof(root))
		return 2;
	strcpy(root, argv[1]);

	test_idle();
	test_together();
	test_full();
	test_failing();
	test_closing();
	test_none();
	test_answers();
	test_after_erase();
	test_bookmarks();
	test_transfers();
	if (failures != 0) {
		printf("browser-library-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("browser-library-host-test: PASS\n");
	return 0;
}
