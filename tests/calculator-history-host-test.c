/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the calculator's history and its file (calculator/history.c):
 * reading good and broken files, adding, removing and clearing, two windows
 * saving into one file, two processes saving at the same time, and a folder that cannot be written.  Every folder is
 * made new under the directory named by the argument and left there.
 *
 *   calculator-history-host-test OUTDIR
 */

#include "userland/desktop/calculator/history.h"

#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The room of a test's folder and of its file. */
#define TEST_PATH_ROOM		1024
#define TEST_FILE_PATH_ROOM	(TEST_PATH_ROOM + 16)

/* The room of a file read back. */
#define TEST_FILE_ROOM		(2L * 1024L * 1024L)

/* The processes saving at the same time, and the calculations each adds: all fit in a history. */
#define TEST_SAVERS		2
#define TEST_SAVES		80

/* The first line of a history file. */
#define TEST_FIRST_LINE		"calculator-history 1\n"

/* The failures counted so far; the run fails when it is not zero. */
static int test_failures;

/* The directory the folders are made in. */
static const char *test_base;

/* The histories under test, and the file read back. */
static struct calc_history test_history;
static struct calc_history test_other;
static struct calc_history test_third;
static char test_file[TEST_FILE_ROOM];

static void check(int good, const char *what);
static void folder_new(char *path);
static void file_path(char *path, const char *folder);
static void file_write(const char *path, const char *bytes, size_t length);
static const char *file_read(const char *folder);
static void history_file_write(const char *folder, const char *bytes, size_t length);
static void add(struct calc_history *history, long when, enum number_angle unit, const char *expression, const char *answer);
static const char *entry_text(const struct calc_history *history, int index);
static void expect(const struct calc_history *history, const char *const *expressions, int count, const char *what);
static void expect_file(const char *folder, const char *text, const char *what);
static void test_form(void);
static void test_broken(void);
static void test_locked(void);
static void test_repeat(void);
static void test_full(void);
static void test_remove(void);
static void test_two_windows(void);
static void test_two_processes(void);
static int save_many(const char *folder, int saver);
static void test_unwritable(void);
static void test_forget(void);
static void test_keep(void);
static void test_random(void);

/*
 * Runs the checks and reports the result.
 */
int
main(
	int argc,
	char **argv)
{
	if (argc != 2) {
		printf("usage: calculator-history-host-test OUTDIR\n");
		return 2;
	}

	/* The scratch directory of the test. */
	test_base = argv[1];

	/* Each group of cases. */
	test_form();
	test_broken();
	test_locked();
	test_repeat();
	test_full();
	test_remove();
	test_two_windows();
	test_two_processes();
	test_unwritable();
	test_forget();
	test_keep();
	test_random();

	/* Reports how many failed. */
	if (test_failures != 0) {
		printf("calculator-history-host-test: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded: every case held. */
	printf("calculator-history-host-test: PASS\n");
	return 0;
}

/* Records a check that did not hold. */
static void
check(
	int good,
	const char *what)
{
	if (good)
		return;

	/* Counts it and says which. */
	test_failures++;
	printf("FAIL: %s\n", what);
}

/* Makes a new folder under the base. */
static void
folder_new(
	char *path)
{
	char *made;

	/* A new directory of its own under the scratch one. */
	(void)snprintf(path, TEST_PATH_ROOM, "%s/h-XXXXXX", test_base);
	made = mkdtemp(path);
	if (made == NULL) {
		printf("FAIL: no folder can be made\n");
		exit(2);
	}
}

/* Gives the path of a folder's history file. */
static void
file_path(
	char *path,
	const char *folder)
{
	(void)snprintf(path, TEST_FILE_PATH_ROOM, "%s/history", folder);
}

/* Puts bytes in a file. */
static void
file_write(
	const char *path,
	const char *bytes,
	size_t length)
{
	FILE *file;

	/* Replaces the file. */
	file = fopen(path, "wb");
	if (file == NULL) {
		printf("FAIL: the file cannot be written\n");
		exit(2);
	}

	/* With the bytes given. */
	(void)fwrite(bytes, 1U, length, file);
	(void)fclose(file);
}

/* Reads a folder's history file, or "" when there is none. */
static const char *
file_read(
	const char *folder)
{
	char path[TEST_FILE_PATH_ROOM];
	FILE *file;
	size_t length;

	/* The text stays empty for a file that is not there. */
	test_file[0] = '\0';
	file_path(path, folder);
	file = fopen(path, "rb");
	if (file == NULL)
		return test_file;

	/* Reads it. */
	length = fread(test_file, 1U, sizeof(test_file) - 1U, file);
	test_file[length] = '\0';
	(void)fclose(file);
	return test_file;
}

/* Puts bytes in a folder's history file. */
static void
history_file_write(
	const char *folder,
	const char *bytes,
	size_t length)
{
	char path[TEST_FILE_PATH_ROOM];

	/* Writes the bytes as the folder's history file. */
	file_path(path, folder);
	file_write(path, bytes, length);
}

/* Adds a calculation written as text. */
static void
add(
	struct calc_history *history,
	long when,
	enum number_angle unit,
	const char *expression,
	const char *answer)
{
	static struct calc_expression parsed;
	struct number number;
	enum number_status status;
	int read;

	/* Reads the expression of the test. */
	calc_expression_clear(&parsed);
	read = calc_expression_read(&parsed, expression, strlen(expression));
	check(read == 1, "the test's expression reads");
	status = number_from_text(&number, answer, strlen(answer));
	check(status == NUMBER_OK, "the test's answer reads");
	calc_history_add(history, (int64_t)when, unit, &parsed, &number);
}

/* Writes an entry's expression. */
static const char *
entry_text(
	const struct calc_history *history,
	int index)
{
	static char text[CALC_TEXT_ROOM];

	/* The text is empty past the last entry. */
	text[0] = '\0';
	if (index < history->count)
		(void)calc_expression_write(&history->entries[index].expression, text, sizeof(text));

	/* Succeeded: the entry's text. */
	return text;
}

/* Checks that a history's expressions are the given ones, newest first. */
static void
expect(
	const struct calc_history *history,
	const char *const *expressions,
	int count,
	const char *what)
{
	const char *got;
	int order;
	int i;

	/* The count first. */
	if (history->count != count) {
		printf("FAIL: %s: %d entries, not %d\n", what, history->count, count);
		test_failures++;
		return;
	}

	/* Then each expression. */
	for (i = 0; i < count; i++) {
		got = entry_text(history, i);
		order = strcmp(got, expressions[i]);
		if (order != 0) {
			printf("FAIL: %s: entry %d is %s, not %s\n", what, i, got, expressions[i]);
			test_failures++;
		}
	}
}

/* Checks the whole text of a folder's file. */
static void
expect_file(
	const char *folder,
	const char *text,
	const char *what)
{
	const char *file;
	int order;

	/* The whole file against the text. */
	file = file_read(folder);
	order = strcmp(file, text);
	if (order != 0) {
		printf("FAIL: %s: the file is\n%s\n", what, file);
		test_failures++;
	}
}

/* The file of two calculations in its form, and its mode. */
static void
test_form(
	void)
{
	static const char *const both[] = { "12.5*4+10", "sin(1)" };
	static const char expected[] =
		TEST_FIRST_LINE
		"1798675200\td\t12.5*4+10\t6e1\n"
		"1798675100\tr\tsin(1)\t~8.41470984807896506652502321630299e-1\n";
	char folder[TEST_PATH_ROOM];
	char path[TEST_FILE_PATH_ROOM];
	struct stat status;
	int error;

	/* A folder without a file. */
	folder_new(folder);
	error = calc_history_open(&test_history, folder);
	check(error == 0 && test_history.count == 0, "no file is an empty history");
	add(&test_history, 1798675100L, NUMBER_RADIANS, "sin(1)", "~8.41470984807896506652502321630299e-1");
	add(&test_history, 1798675200L, NUMBER_DEGREES, "12.5*4+10", "6e1");
	expect(&test_history, both, 2, "added newest first");
	error = calc_history_save(&test_history);
	check(error == 0, "the save succeeds");
	expect_file(folder, expected, "the form");
	expect(&test_history, both, 2, "the memory after the save");
	check(test_history.entries[0].added == 0 && test_history.changed == 0, "nothing waits after a save");
	file_path(path, folder);
	error = stat(path, &status);
	check(error == 0 && (status.st_mode & 0777) == 0600, "the file's mode is 0600");

	/* Another history reads it back. */
	error = calc_history_open(&test_other, folder);
	check(error == 0, "the file opens");
	expect(&test_other, both, 2, "read back");
	check(test_other.entries[0].when == 1798675200 && test_other.entries[0].unit == NUMBER_DEGREES, "the time and unit");
	check(test_other.entries[1].unit == NUMBER_RADIANS && test_other.entries[1].added == 0, "read entries are not new");
}

/* Lines that are broken are skipped, one at a time. */
static void
test_broken(
	void)
{
	static const char *const kept[] = { "1+1", "2+2", "3+3" };
	static const char good_and_broken[] =
		TEST_FIRST_LINE
		"9\td\t1+1\t2\n"
		"8\td\t1+1\n"
		"8\td\t1+1\t2\tx\n"
		"x\td\t1+1\t2\n"
		"\td\t1+1\t2\n"
		"99999999999999999999\td\t1+1\t2\n"
		"8\tq\t1+1\t2\n"
		"8\tdd\t1+1\t2\n"
		"8\td\t1+&\t2\n"
		"8\td\t\t2\n"
		"8\td\t1+1\ttwo\n"
		"8\td\t1+1\t\n"
		"7\td\t";
	static const char tail[] =
		"\t1\n"
		"6\tr\t2+2\t4\n"
		"\n"
		"5\td\t3+3\t6";
	static char bytes[16384];
	char folder[TEST_PATH_ROOM];
	size_t length;
	int error;

	/* The broken lines, one too long, and the last without its newline. */
	length = sizeof(good_and_broken) - 1U;
	memcpy(bytes, good_and_broken, length);
	memset(bytes + length, '1', 5000U);
	length += 5000U;
	memcpy(bytes + length, tail, sizeof(tail) - 1U);
	length += sizeof(tail) - 1U;

	/* The file is written and read. */
	folder_new(folder);
	history_file_write(folder, bytes, length);
	error = calc_history_open(&test_history, folder);
	check(error == 0 && test_history.locked == 0, "broken lines do not lock");
	expect(&test_history, kept, 3, "only the good lines");
}

/* Files that are not ours are not read, and never written. */
static void
test_locked(
	void)
{
	static const char other[] = "calculator-history 2\n9\td\t1+1\t2\n";
	static const char ours[] = TEST_FIRST_LINE "9\td\t1+1\t2\n";
	static char big[1200000];
	char folder[TEST_PATH_ROOM];
	char path[TEST_FILE_PATH_ROOM];
	char target[TEST_FILE_PATH_ROOM];
	int made;
	int error;

	/* Another version. */
	folder_new(folder);
	history_file_write(folder, other, strlen(other));
	error = calc_history_open(&test_history, folder);
	check(error != 0 && test_history.locked == 1 && test_history.count == 0, "another first line locks");
	add(&test_history, 10L, NUMBER_DEGREES, "1+2", "3");
	check(test_history.count == 1, "a locked history still keeps in memory");
	error = calc_history_save(&test_history);
	check(error != 0, "a locked history does not save");
	error = calc_history_forget_file(&test_history);
	check(error != 0, "nor empty the file");
	expect_file(folder, other, "the other file is left");

	/* An empty file. */
	folder_new(folder);
	history_file_write(folder, "", 0U);
	error = calc_history_open(&test_history, folder);
	check(error != 0 && test_history.locked == 1, "an empty file locks");

	/* Too large. */
	folder_new(folder);
	memset(big, 'a', sizeof(big));
	memcpy(big, TEST_FIRST_LINE, strlen(TEST_FIRST_LINE));
	history_file_write(folder, big, sizeof(big));
	error = calc_history_open(&test_history, folder);
	check(error == EFBIG && test_history.locked == 1, "a file over 1 MiB locks");

	/* A folder where the file would be. */
	folder_new(folder);
	file_path(path, folder);
	made = mkdir(path, 0700);
	check(made == 0, "a folder in the file's place");
	error = calc_history_open(&test_history, folder);
	check(error != 0 && test_history.locked == 1, "a folder locks");

	/* A symbolic link, even to a history. */
	folder_new(folder);
	(void)snprintf(target, sizeof(target), "%s/elsewhere", folder);
	file_write(target, ours, strlen(ours));
	file_path(path, folder);
	made = symlink(target, path);
	check(made == 0, "a link in the file's place");
	error = calc_history_open(&test_history, folder);
	check(error == ELOOP && test_history.locked == 1 && test_history.count == 0, "a link locks");

	/* A file that becomes another's after the open is left as it is. */
	folder_new(folder);
	error = calc_history_open(&test_history, folder);
	check(error == 0, "a new folder");
	add(&test_history, 10L, NUMBER_DEGREES, "1+2", "3");
	history_file_write(folder, other, strlen(other));
	error = calc_history_save(&test_history);
	check(error != 0, "a file that changed form is not written");
	expect_file(folder, other, "and keeps its bytes");
}

/* The same calculation twice running is one. */
static void
test_repeat(
	void)
{
	static const char *const one[] = { "1+1" };
	static const char *const three[] = { "1+1", "2+2", "1+1" };
	char folder[TEST_PATH_ROOM];
	int error;

	/* A history of a new folder. */
	folder_new(folder);
	error = calc_history_open(&test_history, folder);
	check(error == 0, "opens");
	add(&test_history, 100L, NUMBER_DEGREES, "1+1", "2");
	add(&test_history, 200L, NUMBER_DEGREES, "1+1", "2");
	expect(&test_history, one, 1, "once");
	check(test_history.entries[0].when == 200, "at the new time");

	/* The same after a save: the file's line gives way to the new one. */
	error = calc_history_save(&test_history);
	check(error == 0, "saves");
	add(&test_history, 300L, NUMBER_DEGREES, "1+1", "3");
	expect(&test_history, one, 1, "once after a save");
	error = calc_history_save(&test_history);
	check(error == 0, "saves again");
	expect_file(folder, TEST_FIRST_LINE "300\td\t1+1\t3e0\n", "the file holds the new one only");

	/* Another unit, or another between them, is another calculation. */
	add(&test_history, 400L, NUMBER_RADIANS, "1+1", "2");
	check(test_history.count == 2, "another unit is another");
	calc_history_clear(&test_history);
	add(&test_history, 500L, NUMBER_DEGREES, "1+1", "2");
	add(&test_history, 600L, NUMBER_DEGREES, "2+2", "4");
	add(&test_history, 700L, NUMBER_DEGREES, "1+1", "2");
	expect(&test_history, three, 3, "not running");
}

/* The oldest drops at two hundred. */
static void
test_full(
	void)
{
	char folder[TEST_PATH_ROOM];
	char expression[64];
	const struct calc_history_entry *kept;
	const struct calc_history_entry *read;
	int error;
	int same;
	int order;
	int i;

	/* More calculations than are kept. */
	folder_new(folder);
	error = calc_history_open(&test_history, folder);
	check(error == 0, "opens");
	for (i = 0; i < CALC_HISTORY_MAX + 1; i++) {
		(void)snprintf(expression, sizeof(expression), "[%de0]+%d", i % 9 + 1, i);
		add(&test_history, 1000L + i, (i % 2) != 0 ? NUMBER_RADIANS : NUMBER_DEGREES,
		    expression, "~3.14159265358979323846264338327950e0");
	}

	/* The newest two hundred are kept. */
	check(test_history.count == CALC_HISTORY_MAX, "two hundred are kept");
	check(test_history.entries[CALC_HISTORY_MAX - 1].when == 1001, "the oldest dropped");
	error = calc_history_save(&test_history);
	check(error == 0, "saves two hundred");

	/* Every field comes back. */
	error = calc_history_open(&test_other, folder);
	check(error == 0 && test_other.count == CALC_HISTORY_MAX, "two hundred read");
	for (i = 0; i < test_other.count; i++) {
		kept = &test_history.entries[i];
		read = &test_other.entries[i];
		same = calc_expression_same(&kept->expression, &read->expression);
		check(same != 0, "the expression comes back");
		check(kept->when == read->when, "the time comes back");
		check(kept->unit == read->unit, "the unit comes back");
		order = number_compare(&read->answer, &kept->answer);
		check(order == 0 && read->answer.exact == kept->answer.exact, "the answer comes back");
	}

	/* One more into the file drops the file's oldest. */
	add(&test_other, 5000L, NUMBER_DEGREES, "9*9", "8.1e1");
	error = calc_history_save(&test_other);
	check(error == 0 && test_other.count == CALC_HISTORY_MAX, "still two hundred");
	check(test_other.entries[CALC_HISTORY_MAX - 1].when == 1002, "the oldest dropped from the file");
}

/* Removing and clearing reach the file. */
static void
test_remove(
	void)
{
	static const char *const after[] = { "3+3", "1+1" };
	static const char *const again[] = { "2+2", "3+3", "1+1" };
	char folder[TEST_PATH_ROOM];
	int error;

	/* A history to remove entries from. */
	folder_new(folder);
	error = calc_history_open(&test_history, folder);
	check(error == 0, "opens");
	add(&test_history, 1L, NUMBER_DEGREES, "1+1", "2");
	add(&test_history, 2L, NUMBER_DEGREES, "2+2", "4");
	add(&test_history, 3L, NUMBER_DEGREES, "3+3", "6");

	/* An entry not saved yet leaves no trace. */
	add(&test_history, 4L, NUMBER_DEGREES, "4+4", "8");
	calc_history_remove(&test_history, 0);
	check(test_history.removed_count == 0, "nothing to take from the file");
	error = calc_history_save(&test_history);
	check(error == 0, "saves");

	/* A saved one goes from the file. */
	calc_history_remove(&test_history, 1);
	expect(&test_history, after, 2, "removed from memory");
	error = calc_history_save(&test_history);
	check(error == 0, "saves the removal");
	error = calc_history_open(&test_other, folder);
	check(error == 0, "reads");
	expect(&test_other, after, 2, "removed from the file");

	/* The same calculation added again after its removal is there. */
	add(&test_history, 5L, NUMBER_DEGREES, "2+2", "4");
	error = calc_history_save(&test_history);
	check(error == 0, "saves it again");
	error = calc_history_open(&test_other, folder);
	expect(&test_other, again, 3, "added again");

	/* An index that is not there changes nothing. */
	calc_history_remove(&test_history, -1);
	calc_history_remove(&test_history, 3);
	expect(&test_history, again, 3, "no such entry");

	/* Clearing removes them all. */
	calc_history_clear(&test_history);
	check(test_history.count == 0, "cleared");
	error = calc_history_save(&test_history);
	check(error == 0, "saves the clear");
	expect_file(folder, TEST_FIRST_LINE, "only the first line");
}

/* Two windows sharing a file. */
static void
test_two_windows(
	void)
{
	static const char *const both[] = { "3+3", "2+2", "1+1" };
	static const char *const removed[] = { "4+4", "3+3", "2+2" };
	static const char *const cleared[] = { "5+5" };
	static const char *const ties[] = { "8+8", "7+7" };
	char folder[TEST_PATH_ROOM];
	int error;

	/* Calculations made at the same time. */
	folder_new(folder);
	error = calc_history_open(&test_history, folder);
	add(&test_history, 1L, NUMBER_DEGREES, "1+1", "2");
	error = calc_history_save(&test_history);
	check(error == 0, "the first is saved");

	/* Both open; each adds and saves. */
	error = calc_history_open(&test_history, folder);
	check(error == 0, "A opens");
	error = calc_history_open(&test_other, folder);
	check(error == 0, "B opens");
	add(&test_history, 2L, NUMBER_DEGREES, "2+2", "4");
	error = calc_history_save(&test_history);
	check(error == 0, "A saves");
	add(&test_other, 3L, NUMBER_DEGREES, "3+3", "6");
	error = calc_history_save(&test_other);
	check(error == 0, "B saves");
	expect(&test_other, both, 3, "B has both");
	error = calc_history_open(&test_third, folder);
	expect(&test_third, both, 3, "the file has both");

	/* A removes 1+1; B, which has it, saves and does not bring it back. */
	error = calc_history_open(&test_history, folder);
	calc_history_remove(&test_history, 2);
	error = calc_history_save(&test_history);
	check(error == 0, "A saves the removal");
	add(&test_other, 4L, NUMBER_DEGREES, "4+4", "8");
	error = calc_history_save(&test_other);
	check(error == 0, "B saves after");
	expect(&test_other, removed, 3, "the removed line stays away");

	/* A clears; B's next save brings only what it added. */
	error = calc_history_open(&test_history, folder);
	calc_history_clear(&test_history);
	error = calc_history_save(&test_history);
	check(error == 0, "A saves the clear");
	add(&test_other, 5L, NUMBER_DEGREES, "5+5", "10");
	error = calc_history_save(&test_other);
	check(error == 0, "B saves");
	expect(&test_other, cleared, 1, "cleared lines stay away");

	/* At the same time the one of the memory comes first. */
	folder_new(folder);
	error = calc_history_open(&test_history, folder);
	error = calc_history_open(&test_other, folder);
	add(&test_history, 9L, NUMBER_DEGREES, "7+7", "14");
	error = calc_history_save(&test_history);
	add(&test_other, 9L, NUMBER_DEGREES, "8+8", "16");
	error = calc_history_save(&test_other);
	check(error == 0, "saves a tie");
	expect(&test_other, ties, 2, "a tie");
}

/* Two processes adding and saving at the same time: the file has every calculation of both. */
static void
test_two_processes(
	void)
{
	char folder[TEST_PATH_ROOM];
	char expression[64];
	pid_t child[TEST_SAVERS];
	pid_t waited;
	int status;
	int order;
	int found;
	int error;
	int i;
	int j;

	/* Several processes save into one file at once. */
	folder_new(folder);
	(void)fflush(stdout);
	for (i = 0; i < TEST_SAVERS; i++) {
		child[i] = fork();
		if (child[i] == 0)
			_exit(save_many(folder, i));

		/* Only the parent comes here. */
		check(child[i] > 0, "a process starts");
	}

	/* Waits for each one. */
	for (i = 0; i < TEST_SAVERS; i++) {
		if (child[i] <= 0)
			continue;

		/* Its status says that every save of it did. */
		waited = waitpid(child[i], &status, 0);
		check(waited == child[i] && status == 0, "every save of a process succeeds");
	}

	/* Each calculation of each process is in the file. */
	error = calc_history_open(&test_third, folder);
	check(error == 0, "the file opens after both");
	found = 0;
	for (i = 0; i < TEST_SAVERS * TEST_SAVES; i++) {
		(void)snprintf(expression, sizeof(expression), "%d+%d", i / TEST_SAVES + 1, i % TEST_SAVES);
		for (j = 0; j < test_third.count; j++) {
			order = strcmp(entry_text(&test_third, j), expression);
			if (order == 0) {
				found++;
				break;
			}
		}
	}

	/* Every calculation of every process is there. */
	if (found != TEST_SAVERS * TEST_SAVES) {
		printf("FAIL: two processes: %d of %d calculations are left\n", found, TEST_SAVERS * TEST_SAVES);
		test_failures++;
	}
}

/* A process of test_two_processes: saves after each calculation.  Returns its exit status. */
static int
save_many(
	const char *folder,
	int saver)
{
	char expression[64];
	int error;
	int i;

	/* A process of its own opens, then saves again and again. */
	error = calc_history_open(&test_history, folder);
	if (error != 0)
		return 1;

	/* Each save adds one calculation. */
	for (i = 0; i < TEST_SAVES; i++) {
		(void)snprintf(expression, sizeof(expression), "%d+%d", saver + 1, i);
		add(&test_history, 1000L + i, NUMBER_DEGREES, expression, "1");
		error = calc_history_save(&test_history);
		if (error != 0)
			return 1;
	}

	/* Succeeded. */
	return 0;
}

/* A folder that cannot be written, and no folder. */
static void
test_unwritable(
	void)
{
	static const char *const one[] = { "2+2", "1+1" };
	static char long_folder[CALC_HISTORY_PATH + 16];
	char folder[TEST_PATH_ROOM];
	int changed;
	int error;

	/* A history with one calculation saved. */
	folder_new(folder);
	error = calc_history_open(&test_history, folder);
	add(&test_history, 1L, NUMBER_DEGREES, "1+1", "2");
	error = calc_history_save(&test_history);
	check(error == 0, "saves");

	/* Its folder can then not be written. */
	add(&test_history, 2L, NUMBER_DEGREES, "2+2", "4");
	changed = chmod(folder, 0500);
	check(changed == 0, "read only");
	error = calc_history_save(&test_history);
	check(error != 0, "the save fails");
	expect(&test_history, one, 2, "the memory is as it was");
	check(test_history.changed != 0 && test_history.entries[0].added != 0, "and waits to be written");
	expect_file(folder, TEST_FIRST_LINE "1\td\t1+1\t2e0\n", "the old file is left");
	changed = chmod(folder, 0700);
	check(changed == 0, "writable again");
	error = calc_history_save(&test_history);
	check(error == 0, "the next save succeeds");
	error = calc_history_open(&test_other, folder);
	expect(&test_other, one, 2, "with both");

	/* No folder: nothing is kept, and saving does nothing. */
	error = calc_history_open(&test_history, "");
	check(error == 0, "no folder opens");
	add(&test_history, 1L, NUMBER_DEGREES, "1+1", "2");
	error = calc_history_save(&test_history);
	check(error == 0, "no folder saves nothing");
	error = calc_history_forget_file(&test_history);
	check(error == 0 && test_history.count == 1, "and forgets nothing");

	/* A folder's path too long keeps none. */
	memset(long_folder, 'a', sizeof(long_folder) - 1U);
	long_folder[0] = '/';
	error = calc_history_open(&test_history, long_folder);
	check(error == ENAMETOOLONG && test_history.folder[0] == '\0', "too long a path");
}

/* Forgetting the file keeps the memory. */
static void
test_forget(
	void)
{
	static const char *const two[] = { "2+2", "1+1" };
	char folder[TEST_PATH_ROOM];
	int error;

	/* A saved history, changed, then forgotten. */
	folder_new(folder);
	error = calc_history_open(&test_history, folder);
	add(&test_history, 1L, NUMBER_DEGREES, "1+1", "2");
	error = calc_history_save(&test_history);
	add(&test_history, 2L, NUMBER_DEGREES, "2+2", "4");
	error = calc_history_forget_file(&test_history);
	check(error == 0, "forgets");
	expect_file(folder, TEST_FIRST_LINE, "only the first line");
	expect(&test_history, two, 2, "the memory stays");

	/* Nothing is written after it until something changes. */
	error = calc_history_save(&test_history);
	check(error == 0, "a save after it");
	expect_file(folder, TEST_FIRST_LINE, "brings nothing back");
}

/* A history kept nowhere for a while, and then in a folder again. */
static void
test_keep(
	void)
{
	static const char *const both[] = { "2+2", "1+1" };
	static char long_path[CALC_HISTORY_PATH + 1];
	char folder[TEST_PATH_ROOM];
	int error;

	/* A saved history, forgotten. */
	folder_new(folder);
	error = calc_history_open(&test_history, folder);
	add(&test_history, 1L, NUMBER_DEGREES, "1+1", "2");
	error = calc_history_save(&test_history);
	error = calc_history_forget_file(&test_history);

	/* Nowhere: a save writes nothing. */
	error = calc_history_keep(&test_history, "");
	check(error == 0 && test_history.changed == 0, "kept nowhere");
	add(&test_history, 2L, NUMBER_DEGREES, "2+2", "4");
	error = calc_history_save(&test_history);
	check(error == 0, "saving nowhere is no error");
	expect_file(folder, TEST_FIRST_LINE, "nothing written");

	/* A folder again: what the memory holds is written. */
	error = calc_history_keep(&test_history, folder);
	check(error == 0 && test_history.changed != 0, "to be written");
	error = calc_history_save(&test_history);
	check(error == 0, "saves the memory");
	error = calc_history_open(&test_other, folder);
	expect(&test_other, both, 2, "all written");

	/* A path too long is refused. */
	memset(long_path, 'a', sizeof(long_path) - 1U);
	long_path[sizeof(long_path) - 1U] = '\0';
	check(calc_history_keep(&test_history, long_path) == ENAMETOOLONG, "too long a path");
}

/* Ten thousand lines, half with one byte changed. */
static void
test_random(
	void)
{
	static char bytes[1000000];
	static const char good[] = "1798675200\td\t12.5*4+10-sin([2.5e0])\t~8.41470984807896506652502321630299e-1\n";
	static const char odd[] = "\0\t\n-+*/()[]e~x.9\377 ";
	char folder[TEST_PATH_ROOM];
	unsigned long seed;
	size_t length;
	size_t line;
	int error;
	int i;

	/* The same lines each run, from a fixed seed. */
	seed = 20260101UL;
	length = strlen(TEST_FIRST_LINE);
	memcpy(bytes, TEST_FIRST_LINE, length);
	line = sizeof(good) - 1U;
	for (i = 0; i < 10000; i++) {
		memcpy(bytes + length, good, line);
		if ((i % 2) != 0) {
			seed = seed * 1103515245UL + 12345UL;
			bytes[length + (seed >> 8) % line] = odd[(seed >> 20) % (sizeof(odd) - 1U)];
		}

		/* Appends the line. */
		length += line;
	}

	/* The file of the damaged lines is read. */
	folder_new(folder);
	history_file_write(folder, bytes, length);
	error = calc_history_open(&test_history, folder);
	check(error == 0, "random lines open");
	check(test_history.count == CALC_HISTORY_MAX, "and fill the history");
	add(&test_history, 1798675300L, NUMBER_DEGREES, "1+1", "2");
	error = calc_history_save(&test_history);
	check(error == 0, "and save");
}
