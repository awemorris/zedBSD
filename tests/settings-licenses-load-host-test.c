/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of Settings' reading of the installed licenses
 * (userland/desktop/settings/licenses-load.c, with licenses.c): the rows of
 * a list and their order, what is merged, what cannot be opened, the
 * limits, the texts and the making safe of what comes from the disk.
 *
 *   settings-licenses-load-host-test WORKDIR
 *
 * It makes its own directories in a new directory under WORKDIR.  The last
 * line is `settings-licenses-load-host-test: PASS` or FAIL.
 * tests/settings-licenses-load-host-test.sh builds and runs it.
 */

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "licenses-load.h"

#define PATH_ROOM 4096

/* The paths of the directories made, freed at the end. */
static char *made[4096];
static size_t made_count;

static int checks;
static int failures;
static int root_user;

#define CHECK(condition) check((condition) != 0, __LINE__, #condition)

/* Counts a check and names the one that failed. */
static void
check(
	int passed,
	int line,
	const char *text)
{
	/* Every check is counted. */
	checks++;
	if (passed)
		return;

	/* A failed one is named. */
	failures++;
	printf("FAIL line %d: %s\n", line, text);
}

/* Stops the test when the fixtures cannot be made. */
static void
die(
	const char *what)
{
	perror(what);
	exit(2);
}

/* Writes the path of a name in a directory. */
static const char *
join(
	const char *directory,
	const char *name)
{
	static char paths[8][PATH_ROOM];
	static unsigned turn;

	/* A few paths live at once. */
	turn = (turn + 1U) % 8U;
	(void)snprintf(paths[turn], PATH_ROOM, "%s/%s", directory, name);
	return paths[turn];
}

/* Makes a directory and returns its path, which lives until the test ends. */
static const char *
make_directory(
	const char *parent,
	const char *name)
{
	char *path;

	path = strdup(join(parent, name));
	if (path == NULL || mkdir(path, 0755) != 0 || made_count == sizeof(made) / sizeof(made[0]))
		die(name);
	made[made_count] = path;
	made_count++;
	return path;
}

/* Writes a file of bytes. */
static void
put_bytes(
	const char *directory,
	const char *name,
	const char *bytes,
	size_t length)
{
	FILE *file;
	const char *path;
	size_t written;

	path = join(directory, name);
	file = fopen(path, "wb");
	if (file == NULL)
		die(name);
	written = fwrite(bytes, 1, length, file);
	if (written != length)
		die(name);
	(void)fclose(file);
}

/* Writes a file of a string. */
static void
put(
	const char *directory,
	const char *name,
	const char *content)
{
	put_bytes(directory, name, content, strlen(content));
}

/* Writes a directory with a one-item index and its text. */
static void
put_item(
	const char *root,
	const char *directory,
	const char *name,
	const char *version,
	const char *text,
	const char *extra)
{
	const char *path;
	char index[1024];

	path = make_directory(root, directory);
	(void)snprintf(index, sizeof(index), "name=%s\nversion=%s\nlicense=MIT\nfiles=L\n%s", name, version, extra);
	put(path, "+LICENSE", index);
	put(path, "L", text);
}

/* Waits for a job, at most a while. */
static void
wait_job(
	struct se_license_job *job)
{
	struct timespec pause;
	int turn;
	int done;

	/* A millisecond at a time, ten seconds at most. */
	pause.tv_sec = 0;
	pause.tv_nsec = 1000000L;
	for (turn = 0; turn < 10000; turn++) {
		done = se_license_job_done(job);
		if (done)
			return;
		(void)nanosleep(&pause, NULL);
	}
	printf("FAIL a job never ended\n");
	exit(1);
}

/* Reads the list of two roots. */
static void
read_list(
	const char *system_root,
	const char *added_root,
	struct se_license_list *list)
{
	struct se_license_job *job;
	int error;

	error = se_license_list_start(system_root, added_root, &job);
	CHECK(error == 0);
	if (error != 0)
		exit(1);
	wait_job(job);
	error = se_license_list_take(job, list);
	CHECK(error == 0);
}

/* Reads one text. */
static void
read_text(
	const char *root,
	const char *directory,
	const char *name,
	struct se_license_text_read *text)
{
	struct se_license_job *job;
	int error;

	error = se_license_text_start(root, directory, name, &job);
	CHECK(error == 0);
	if (error != 0)
		exit(1);
	wait_job(job);
	se_license_text_take(job, text);
}

/* The row of a group with a name, NULL when there is none. */
static const struct se_license_row *
row_named(
	const struct se_license_group *group,
	const char *name)
{
	size_t index;
	int compared;

	for (index = 0; index < group->row_count; index++) {
		compared = strcmp(group->rows[index].name, name);
		if (compared == 0)
			return &group->rows[index];
	}
	return NULL;
}

/* The file of a row with a name, NULL when there is none. */
static const struct se_license_file *
file_named(
	const struct se_license_row *row,
	const char *name)
{
	size_t index;
	int compared;

	for (index = 0; row != NULL && index < row->file_count; index++) {
		compared = strcmp(row->files[index].name, name);
		if (compared == 0)
			return &row->files[index];
	}
	return NULL;
}

/* Checks the rows, their order, the merging and what cannot be opened. */
static void
test_list(
	const char *base)
{
	struct se_license_list list;
	const struct se_license_group *group;
	const struct se_license_row *row;
	const struct se_license_file *file;
	const char *system_root;
	const char *added_root;
	const char *path;
	static const char *const order[] = { "zedBSD", "alpha", "Beta", "Differs", "Differs", "Extra", "Extra", "gone", "locked", "plain", "ROOTFILE", "rootlink", "Same", "Unlisted", "Unlisted" };
	size_t index;
	int error;

	system_root = make_directory(base, "system");
	added_root = make_directory(base, "added");
	put_item(system_root, "zedbsd", "zedBSD", "", "Zlib\n", "");
	put_item(system_root, "b", "Beta", "1", "B\n", "");
	put_item(system_root, "a", "alpha", "1", "A\n", "note=N\n");

	/* The same in every value and byte: one row. */
	put_item(system_root, "same1", "Same", "1", "same text\n", "");
	put_item(system_root, "same2", "Same", "1", "same text\n", "");

	/* A byte of the text differs: two rows. */
	put_item(system_root, "diff1", "Differs", "1", "text one\n", "");
	put_item(system_root, "diff2", "Differs", "1", "text two\n", "");

	/* Extra files: two rows. */
	put_item(system_root, "extra1", "Extra", "1", "x\n", "extra=W\n");
	put(join(system_root, "extra1"), "W", "w\n");
	put_item(system_root, "extra2", "Extra", "1", "x\n", "extra=W\n");
	put(join(system_root, "extra2"), "W", "w\n");

	/* A file no item names: the row stays, with the file. */
	put_item(system_root, "u1", "Unlisted", "1", "u\n", "");
	put_item(system_root, "u2", "Unlisted", "1", "u\n", "");
	put(join(system_root, "u2"), "MORE", "more\n");

	/* A directory without an index, with what cannot be opened. */
	path = make_directory(system_root, "plain");
	put(path, "COPYING", "plain\n");
	put(path, "secret", "no\n");
	error = chmod(join(path, "secret"), 0000);
	if (error != 0)
		die("secret");
	(void)make_directory(path, "sub");
	error = symlink("/etc/passwd", join(path, "link"));
	if (error != 0)
		die("link");
	error = mkfifo(join(path, "pipe"), 0644);
	if (error != 0)
		die("pipe");

	/* A directory that cannot be read, a link to a directory and a file in the root. */
	path = make_directory(system_root, "locked");
	put(path, "COPYING", "x\n");
	error = chmod(path, 0000);
	if (error != 0)
		die("locked");
	put(system_root, "ROOTFILE", "root\n");
	error = symlink("plain", join(system_root, "rootlink"));
	if (error != 0)
		die("rootlink");

	/* An index with a wrong item. */
	path = make_directory(system_root, "bad");
	put(path, "+LICENSE", "name=gone\nlicense=MIT\nfiles=A\n\nname=Never\nlicense=MIT\nfiles=missing\n");
	put(path, "A", "a\n");

	/* The same name in the added root is not merged with the system's. */
	put_item(added_root, "same1", "Same", "1", "same text\n", "");

	read_list(system_root, added_root, &list);
	group = &list.groups[SE_LICENSE_ROOT_SYSTEM];
	CHECK(group->present == 1 && group->unreadable == 0 && group->errors == 1 && group->more == 0);
	CHECK(list.groups[SE_LICENSE_ROOT_ADDED].row_count == 1);

	/* The system's own first, then by name, ASCII case set aside. */
	CHECK(group->row_count == sizeof(order) / sizeof(order[0]) - (root_user ? 1U : 0U));
	for (index = 0; index < group->row_count && index < sizeof(order) / sizeof(order[0]); index++) {
		error = strcmp(group->rows[index].name, order[index]);
		if (error != 0)
			printf("row %lu is %s\n", (unsigned long)index, group->rows[index].name);
		CHECK(error == 0);
	}
	CHECK(row_named(group, "Never") == NULL);
	row = row_named(group, "gone");
	CHECK(row != NULL && row->errors == 1);
	row = row_named(group, "alpha");
	CHECK(row != NULL && strcmp(row->note, "N") == 0 && strcmp(row->version, "1") == 0 && strcmp(row->license, "MIT") == 0);
	row = row_named(group, "Same");
	CHECK(row != NULL && strcmp(row->directory, "same1") == 0);

	/* The directory without an index holds every file, what cannot be opened among them. */
	row = row_named(group, "plain");
	CHECK(row != NULL && row->license[0] == '\0' && row->file_count == 5);
	file = file_named(row, "COPYING");
	CHECK(file != NULL && file->kind == SE_LICENSE_FILE && file->other == 1);
	file = file_named(row, "link");
	CHECK(file != NULL && file->kind == SE_LICENSE_LINK);
	file = file_named(row, "pipe");
	CHECK(file != NULL && file->kind == SE_LICENSE_SPECIAL);
	file = file_named(row, "sub");
	CHECK(file != NULL && file->kind == SE_LICENSE_DIRECTORY);
	file = file_named(row, "secret");
	CHECK(file != NULL && (root_user || file->kind == SE_LICENSE_UNREADABLE));

	/* The unreadable directory (a user that can open everything reads it). */
	row = row_named(group, "locked");
	CHECK(root_user || (row != NULL && row->unreadable == 1 && row->file_count == 0));

	/* A file and a link in the root itself. */
	row = row_named(group, "ROOTFILE");
	CHECK(row != NULL && row->directory == NULL && row->file_count == 1 && row->files[0].kind == SE_LICENSE_FILE);
	row = row_named(group, "rootlink");
	CHECK(row != NULL && row->file_count == 1 && row->files[0].kind == SE_LICENSE_LINK);
	se_license_list_free(&list);

	/* An added root that is absent is nothing to show; a system root that is absent is said unreadable. */
	read_list(system_root, join(base, "no-such"), &list);
	CHECK(list.groups[SE_LICENSE_ROOT_ADDED].present == 0);
	se_license_list_free(&list);
	read_list(join(base, "no-such"), NULL, &list);
	CHECK(list.groups[SE_LICENSE_ROOT_SYSTEM].present == 1 && list.groups[SE_LICENSE_ROOT_SYSTEM].unreadable == 1);
	CHECK(list.groups[SE_LICENSE_ROOT_ADDED].present == 0);
	se_license_list_free(&list);

	/* Restored so that the directory can be cleaned. */
	(void)chmod(join(system_root, "locked"), 0755);
	(void)chmod(join(join(system_root, "plain"), "secret"), 0644);
}

/* Checks the limits of directories and of items. */
static void
test_limits(
	const char *base)
{
	struct se_license_list list;
	struct se_license_job *job;
	const char *many;
	const char *items;
	const char *path;
	char name[64];
	static char index[32768];
	size_t used;
	int directory;
	int item;
	int error;

	/* 1030 directories: 1024 listed, 6 counted. */
	many = make_directory(base, "many");
	for (directory = 0; directory < 1030; directory++) {
		(void)snprintf(name, sizeof(name), "d%04d", directory);
		(void)make_directory(many, name);
	}
	read_list(many, NULL, &list);
	CHECK(list.groups[0].row_count == 1024);
	CHECK(list.groups[0].more == 6);
	se_license_list_free(&list);

	/* Nine directories of 256 items: 2048 rows, 256 counted. */
	items = make_directory(base, "items");
	for (directory = 0; directory < 9; directory++) {
		(void)snprintf(name, sizeof(name), "d%d", directory);
		path = make_directory(items, name);
		used = 0;
		for (item = 0; item < 256; item++)
			used += (size_t)snprintf(&index[used], sizeof(index) - used, "name=i%d-%03d\nlicense=MIT\nfiles=\n\n", directory, item);
		put(path, "+LICENSE", index);
	}
	read_list(items, NULL, &list);
	CHECK(list.groups[0].row_count == 2048);
	CHECK(list.groups[0].more == 256);
	se_license_list_free(&list);

	/* A reading dropped at once is not waited for, and ends by itself. */
	error = se_license_list_start(items, many, &job);
	CHECK(error == 0);
	se_license_job_drop(job);
	se_license_job_drop(NULL);
}

/* Checks the texts: their length limit, their encoding and what is not read. */
static void
test_texts(
	const char *base)
{
	struct se_license_text_read text;
	const char *root;
	const char *path;
	char *big;
	size_t length;
	size_t index;
	int error;

	root = make_directory(base, "texts");
	path = make_directory(root, "d");

	/* Over a mebibyte: cut there, a character that was cut left out. */
	length = SE_LICENSE_FILE_BYTES + 10U;
	big = malloc(length);
	if (big == NULL)
		die("big");
	memset(big, 'x', length);
	big[SE_LICENSE_FILE_BYTES - 1] = (char)0xc3;
	big[SE_LICENSE_FILE_BYTES] = (char)0xa9;
	put_bytes(path, "big", big, length);
	read_text(root, "d", "big", &text);
	CHECK(text.error == 0 && text.truncated == 1 && text.length == SE_LICENSE_FILE_BYTES - 1);
	se_license_text_free(&text);

	/* Exactly a mebibyte is whole. */
	put_bytes(path, "exact", big, SE_LICENSE_FILE_BYTES - 1);
	read_text(root, "d", "exact", &text);
	CHECK(text.truncated == 0 && text.length == SE_LICENSE_FILE_BYTES - 1);
	se_license_text_free(&text);
	free(big);

	/* CR LF, tabs, controls, a mark of direction and a byte order mark. */
	put(path, "mixed", "\xef\xbb\xbf" "a\tb\r\nabcdefgh\tc\x07\x1b\nd\xe2\x80\xae" "e\r\n");
	read_text(root, "d", "mixed", &text);
	CHECK(text.error == 0 && strcmp(text.text, "a       b\nabcdefgh        c  \nd e\n") == 0);
	se_license_text_free(&text);

	/* Bytes that are not UTF-8 are ISO-8859-1. */
	put(path, "latin", "\xa9 Jos\xe9\n");
	read_text(root, "d", "latin", &text);
	CHECK(text.error == 0 && strcmp(text.text, "\xc2\xa9 Jos\xc3\xa9\n") == 0);
	se_license_text_free(&text);

	/* An empty file, and a file in the root. */
	put(path, "empty", "");
	read_text(root, "d", "empty", &text);
	CHECK(text.error == 0 && text.length == 0 && text.text != NULL);
	se_license_text_free(&text);
	put(root, "top", "top\n");
	read_text(root, NULL, "top", &text);
	CHECK(text.error == 0 && strcmp(text.text, "top\n") == 0);
	se_license_text_free(&text);

	/* A link, a fifo, a directory and nothing are not read. */
	error = symlink("latin", join(path, "link"));
	if (error != 0)
		die("link");
	error = mkfifo(join(path, "pipe"), 0644);
	if (error != 0)
		die("pipe");
	(void)make_directory(path, "sub");
	for (index = 0; index < 4; index++) {
		static const char *const names[] = { "link", "pipe", "sub", "missing" };

		read_text(root, "d", names[index], &text);
		CHECK(text.error != 0 && text.text == NULL);
		se_license_text_free(&text);
	}

	/* A link in place of the directory is not followed. */
	error = symlink("d", join(root, "e"));
	if (error != 0)
		die("e");
	read_text(root, "e", "latin", &text);
	CHECK(text.error != 0 && text.text == NULL);
	se_license_text_free(&text);
}

/* Checks the making safe of a line that came from the disk. */
static void
test_clean(void)
{
	char *cleaned;

	cleaned = se_license_clean_line("a\nb\tc\x7f" "d", 100);
	CHECK(cleaned != NULL && strcmp(cleaned, "a b c d") == 0);
	free(cleaned);
	cleaned = se_license_clean_line("x\xe2\x80\xaey\xe2\x81\xa6z\xc2\x85w", 100);
	CHECK(cleaned != NULL && strcmp(cleaned, "x y z w") == 0);
	free(cleaned);
	cleaned = se_license_clean_line("bad \xff\x80 end", 100);
	CHECK(cleaned != NULL && strcmp(cleaned, "bad \xc3\xbf  end") == 0);
	free(cleaned);
	cleaned = se_license_clean_line("abcdef", 4);
	CHECK(cleaned != NULL && strcmp(cleaned, "abcd\xe2\x80\xa6") == 0);
	free(cleaned);
	cleaned = se_license_clean_line("abcd", 4);
	CHECK(cleaned != NULL && strcmp(cleaned, "abcd") == 0);
	free(cleaned);
}

int
main(
	int argc,
	char **argv)
{
	char base[PATH_ROOM];
	const char *made_base;

	/* A new directory of this run's own. */
	if (argc != 2) {
		fprintf(stderr, "usage: %s WORKDIR\n", argv[0]);
		return 2;
	}
	(void)snprintf(base, sizeof(base), "%s/run-XXXXXX", argv[1]);
	made_base = mkdtemp(base);
	if (made_base == NULL)
		die(base);
	root_user = geteuid() == 0;

	test_list(base);
	test_limits(base);
	test_texts(base);
	test_clean();
	while (made_count != 0) {
		made_count--;
		free(made[made_count]);
	}

	/* The result. */
	printf("%d checks, %d failed\n", checks, failures);
	if (failures != 0) {
		printf("settings-licenses-load-host-test: FAIL\n");
		return 1;
	}
	printf("settings-licenses-load-host-test: PASS\n");
	return 0;
}
