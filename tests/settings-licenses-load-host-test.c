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
 * limits, the texts, the making safe of what comes from the disk, a
 * directory read only in part, the bytes a list compares, the failure of
 * one root and names that cannot be seen.  readdir, strdup and realloc are
 * wrapped (the script links with --wrap) to make failures on purpose.
 *
 *   settings-licenses-load-host-test WORKDIR
 *
 * It makes its own directories in a new directory under WORKDIR.  The last
 * line is `settings-licenses-load-host-test: PASS` or FAIL.
 * tests/settings-licenses-load-host-test.sh builds and runs it.
 */

#include <dirent.h>
#include <errno.h>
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

/* The checks made and those that failed, over the whole run. */
static int checks;
static int failures;

/* Whether the user can open every file, so that nothing is unreadable to it. */
static int root_user;

#define CHECK(condition) check((condition) != 0, __LINE__, #condition)

/*
 * The failures made on purpose, set before a reading starts: the names
 * readdir lets through before it fails once (-1: never), the size from
 * which realloc fails (0: never) and a string strdup refuses (NULL: none).
 */
static int readdir_left = -1;
static size_t realloc_fail_size;
static const char *strdup_fail;

/* The C library's own functions and their stand-ins, under the names ld --wrap gives them. */
struct dirent *__real_readdir(DIR *directory);
void *__real_realloc(void *memory, size_t size);
char *__real_strdup(const char *string);
struct dirent *__wrap_readdir(DIR *directory);
void *__wrap_realloc(void *memory, size_t size);
char *__wrap_strdup(const char *string);

static void check(int passed, int line, const char *text);
static void die(const char *what);
static const char *join(const char *directory, const char *name);
static const char *make_directory(const char *parent, const char *name);
static void put_bytes(const char *directory, const char *name, const char *bytes, size_t length);
static void put(const char *directory, const char *name, const char *content);
static void put_item(const char *root, const char *directory, const char *name, const char *version, const char *text, const char *extra);
static void wait_job(struct se_license_job *job);
static void read_list(const char *system_root, const char *added_root, struct se_license_list *list);
static void read_text(const char *root, const char *directory, const char *name, struct se_license_text_read *text);
static const struct se_license_row *row_named(const struct se_license_group *group, const char *name);
static const struct se_license_file *file_named(const struct se_license_row *row, const char *name);
static void test_list(const char *base);
static void test_limits(const char *base);
static void test_texts(const char *base);
static void test_clean(void);
static void put_big(const char *root, const char *directory, size_t length, char tail);
static void test_partial(const char *base);
static void test_merge_bytes(const char *base);
static void test_roots(const char *base);
static void test_names_and_others(const char *base);

/*
 * Makes the fixtures and runs every part of the test.
 */
int
main(
	int argc,
	char **argv)
{
	char base[PATH_ROOM];
	const char *made_base;
	uid_t user;

	/* A new directory of this run's own. */
	if (argc != 2) {
		fprintf(stderr, "usage: %s WORKDIR\n", argv[0]);
		return 2;
	}

	/* Makes the directory of this run under the one given. */
	(void)snprintf(base, sizeof(base), "%s/run-XXXXXX", argv[1]);
	made_base = mkdtemp(base);
	if (made_base == NULL)
		die(base);

	/* Whether this user can open every file. */
	root_user = 0;
	user = geteuid();
	if (user == 0)
		root_user = 1;

	/* Runs every part. */
	test_list(base);
	test_limits(base);
	test_texts(base);
	test_clean();
	test_partial(base);
	test_merge_bytes(base);
	test_roots(base);
	test_names_and_others(base);

	/* Frees the paths of the directories made. */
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

	/* Succeeded: every check holds. */
	printf("settings-licenses-load-host-test: PASS\n");
	return 0;
}

/*
 * Stands for readdir (ld --wrap): fails once with EIO after the names let
 * through ("." and ".." are not counted).
 */
struct dirent *
__wrap_readdir(
	DIR *directory)
{
	struct dirent *entry;
	int itself;
	int above;

	/* Fails when the names let through have run out. */
	if (readdir_left == 0) {
		readdir_left = -1;
		errno = EIO;
		return NULL;
	}

	/* Reads the next name. */
	entry = __real_readdir(directory);

	/* Counts a name against those let through while a failure is to come. */
	if (entry != NULL && readdir_left > 0) {
		itself = strcmp(entry->d_name, ".");
		above = strcmp(entry->d_name, "..");
		if (itself != 0 && above != 0)
			readdir_left--;
	}

	/* Reports what the C library gave. */
	return entry;
}

/*
 * Stands for realloc (ld --wrap): fails from the size set on purpose.
 */
void *
__wrap_realloc(
	void *memory,
	size_t size)
{
	void *grown;

	/* Gives NULL, keeping the old memory, when the size is to fail. */
	if (realloc_fail_size != 0 && size >= realloc_fail_size)
		return NULL;

	/* Grows the memory. */
	grown = __real_realloc(memory, size);

	/* Reports what the C library gave. */
	return grown;
}

/*
 * Stands for strdup (ld --wrap): refuses the string set on purpose.
 */
char *
__wrap_strdup(
	const char *string)
{
	char *copy;
	int compared;

	/* Gives NULL for the string to refuse. */
	if (strdup_fail != NULL) {
		compared = strcmp(string, strdup_fail);
		if (compared == 0)
			return NULL;
	}

	/* Copies the string. */
	copy = __real_strdup(string);

	/* Reports what the C library gave. */
	return copy;
}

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

	/* Succeeded: the path lives until its turn comes again. */
	return paths[turn];
}

/* Makes a directory and returns its path, which lives until the test ends. */
static const char *
make_directory(
	const char *parent,
	const char *name)
{
	const char *joined;
	char *path;
	int failed;

	/* Keeps a copy of the path. */
	joined = join(parent, name);
	path = strdup(joined);
	if (path == NULL)
		die(name);

	/* Makes the directory. */
	failed = mkdir(path, 0755);
	if (failed != 0)
		die(name);

	/* Remembers the path, to free it at the end. */
	if (made_count == sizeof(made) / sizeof(made[0]))
		die(name);

	/* Remembers the path. */
	made[made_count] = path;
	made_count++;

	/* Succeeded: the directory is made. */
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

	/* Opens the file. */
	path = join(directory, name);
	file = fopen(path, "wb");
	if (file == NULL)
		die(name);

	/* Writes the bytes. */
	written = fwrite(bytes, 1, length, file);
	if (written != length)
		die(name);

	/* Closes the file. */
	(void)fclose(file);
}

/* Writes a file of a string. */
static void
put(
	const char *directory,
	const char *name,
	const char *content)
{
	size_t length;

	/* Writes the bytes of the string. */
	length = strlen(content);
	put_bytes(directory, name, content, length);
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

	/* Makes the directory, its index and its text. */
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

		/* Waits a millisecond before the next look. */
		(void)nanosleep(&pause, NULL);
	}

	/* A job that never ends stops the test. */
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

	/* Starts the reading. */
	error = se_license_list_start(system_root, added_root, &job);
	CHECK(error == 0);
	if (error != 0)
		exit(1);

	/* Waits for it and takes the list. */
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

	/* Starts the reading. */
	error = se_license_text_start(root, directory, name, &job);
	CHECK(error == 0);
	if (error != 0)
		exit(1);

	/* Waits for it and takes the text. */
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

	/* Looks at each row. */
	for (index = 0; index < group->row_count; index++) {
		compared = strcmp(group->rows[index].name, name);
		if (compared == 0)
			return &group->rows[index];
	}

	/* No row of the name. */
	return NULL;
}

/* The file of a row with a name, NULL when there is none. */
static const struct se_license_file *
file_named(
	const struct se_license_row *row,
	const char *name)
{
	const struct se_license_file *file;
	size_t count;
	size_t index;
	int compared;

	/* A row that is not there has no file. */
	count = 0;
	if (row != NULL)
		count = se_license_row_file_count(row);

	/* Looks at each file. */
	for (index = 0; index < count; index++) {
		file = se_license_row_file(row, index);
		compared = strcmp(file->name, name);
		if (compared == 0)
			return file;
	}

	/* No file of the name. */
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

	/* The two roots, with the system's own entry and two others. */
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

	/* Puts a directory among the files. */
	(void)make_directory(path, "sub");
	error = symlink("/etc/passwd", join(path, "link"));
	if (error != 0)
		die("link");

	/* Makes a fifo, which is no text. */
	error = mkfifo(join(path, "pipe"), 0644);
	if (error != 0)
		die("pipe");

	/* A directory that cannot be read, a link to a directory and a file in the root. */
	path = make_directory(system_root, "locked");
	put(path, "COPYING", "x\n");
	error = chmod(path, 0000);
	if (error != 0)
		die("locked");

	/* Puts a file in the root itself. */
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

	/* Reads both roots. */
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

		/* Each row stands where the order says. */
		CHECK(error == 0);
	}

	/* The wrong item is dropped, and the right one beside it says so. */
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
		path = make_directory(many, name);
		put(path, "LICENSE", "text");
	}

	/* Lists more directories than one root shows. */
	read_list(many, NULL, &list);
	CHECK(list.groups[0].row_count == 1024);
	CHECK(list.groups[0].more == 6);
	se_license_list_free(&list);

	/* A directory that holds nothing has no row. */
	many = make_directory(base, "hollow");
	(void)make_directory(many, "empty");
	path = make_directory(many, "full");
	put(path, "LICENSE", "text");
	read_list(many, NULL, &list);
	CHECK(list.groups[0].row_count == 1);
	CHECK(list.groups[0].row_count == 1 && strcmp(list.groups[0].rows[0].name, "full") == 0);
	se_license_list_free(&list);

	/* Nine directories of 256 items: 2048 rows, 256 counted. */
	items = make_directory(base, "items");
	for (directory = 0; directory < 9; directory++) {
		(void)snprintf(name, sizeof(name), "d%d", directory);
		path = make_directory(items, name);
		used = 0;
		for (item = 0; item < 256; item++)
			used += (size_t)snprintf(&index[used], sizeof(index) - used, "name=i%d-%03d\nlicense=MIT\nfiles=\n\n", directory, item);

		/* Writes the directory of 256 items. */
		put(path, "+LICENSE", index);
	}

	/* Lists more items than one root shows. */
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
	static const char *const names[] = { "link", "pipe", "sub", "missing" };

	/* The directory the texts stand in. */
	root = make_directory(base, "texts");
	path = make_directory(root, "d");

	/* Over a mebibyte: cut there, a character that was cut left out. */
	length = SE_LICENSE_FILE_BYTES + 10U;
	big = malloc(length);
	if (big == NULL)
		die("big");

	/* Fills the text with one letter. */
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

	/* Makes a fifo, which is not read. */
	error = mkfifo(join(path, "pipe"), 0644);
	if (error != 0)
		die("pipe");

	/* Makes a directory, which is not read. */
	(void)make_directory(path, "sub");
	for (index = 0; index < 4; index++) {
		read_text(root, "d", names[index], &text);
		CHECK(text.error != 0 && text.text == NULL);
		se_license_text_free(&text);
	}

	/* A link in place of the directory is not followed. */
	error = symlink("d", join(root, "e"));
	if (error != 0)
		die("e");

	/* Reads through the link. */
	read_text(root, "e", "latin", &text);
	CHECK(text.error != 0 && text.text == NULL);
	se_license_text_free(&text);
}

/* Checks the making safe of a line that came from the disk. */
static void
test_clean(void)
{
	char *cleaned;

	/* Controls become spaces. */
	cleaned = se_license_clean_line("a\nb\tc\x7f" "d", 100);
	CHECK(cleaned != NULL && strcmp(cleaned, "a b c d") == 0);
	free(cleaned);

	/* So do the controls of direction and the C1 controls. */
	cleaned = se_license_clean_line("x\xe2\x80\xaey\xe2\x81\xa6z\xc2\x85w", 100);
	CHECK(cleaned != NULL && strcmp(cleaned, "x y z w") == 0);
	free(cleaned);

	/* Bytes that are not UTF-8 are read as ISO-8859-1. */
	cleaned = se_license_clean_line("bad \xff\x80 end", 100);
	CHECK(cleaned != NULL && strcmp(cleaned, "bad \xc3\xbf  end") == 0);
	free(cleaned);

	/* A string past the limit is cut with an ellipsis. */
	cleaned = se_license_clean_line("abcdef", 4);
	CHECK(cleaned != NULL && strcmp(cleaned, "abcd\xe2\x80\xa6") == 0);
	free(cleaned);

	/* A string at the limit stays whole. */
	cleaned = se_license_clean_line("abcd", 4);
	CHECK(cleaned != NULL && strcmp(cleaned, "abcd") == 0);
	free(cleaned);
}

/* Writes a directory with an index of one item "Same" and a text of length bytes, the last ones the tail. */
static void
put_big(
	const char *root,
	const char *directory,
	size_t length,
	char tail)
{
	const char *path;
	char *bytes;


	/* Writes the directory with its index. */
	path = make_directory(root, directory);
	put(path, "+LICENSE", "name=Same\nlicense=MIT\nfiles=L\n");
	bytes = malloc(length);
	if (bytes == NULL)
		die("bytes");

	/* Fills the text and puts the tail at its end. */
	memset(bytes, 'x', length);
	bytes[length - 1] = tail;
	put_bytes(path, "L", bytes, length);
	free(bytes);
}

/* Checks a directory read only in part: what was read stays, and it is said. */
static void
test_partial(
	const char *base)
{
	struct se_license_list list;
	const struct se_license_group *group;
	const char *root;
	const char *path;
	char name[16];
	int directory;

	/* The root's names fail after five: five rows, said partial, not unreadable. */
	root = make_directory(base, "partial-root");
	for (directory = 0; directory < 10; directory++) {
		(void)snprintf(name, sizeof(name), "d%d", directory);
		path = make_directory(root, name);
		put(path, "COPYING", "x\n");
	}

	/* Fails the names of the root after five. */
	readdir_left = 5;
	read_list(root, NULL, &list);
	readdir_left = -1;
	group = &list.groups[SE_LICENSE_ROOT_SYSTEM];
	CHECK(group->row_count == 5);
	CHECK(group->partial == 1 && group->unreadable == 0);
	CHECK(group->row_count != 0 && group->rows[0].partial == 0);
	se_license_list_free(&list);

	/* A directory's names fail after two: its files read stay, the row says partial. */
	root = make_directory(base, "partial-directory");
	path = make_directory(root, "only");
	put(path, "A", "a\n");
	put(path, "B", "b\n");
	put(path, "C", "c\n");
	put(path, "D", "d\n");
	readdir_left = 3;
	read_list(root, NULL, &list);
	readdir_left = -1;
	group = &list.groups[SE_LICENSE_ROOT_SYSTEM];
	CHECK(group->row_count == 1 && group->partial == 1 && group->unreadable == 0);
	CHECK(group->row_count == 1 && group->rows[0].partial == 1 && group->rows[0].unreadable == 0);
	CHECK(group->row_count == 1 && se_license_row_file_count(&group->rows[0]) == 2);
	se_license_list_free(&list);

	/* A directory with an index that failed at its end is not merged away. */
	root = make_directory(base, "partial-index");
	put_item(root, "d1", "Same", "1", "same text\n", "");
	put_item(root, "d2", "Same", "1", "same text\n", "");
	readdir_left = 6;
	read_list(root, NULL, &list);
	readdir_left = -1;
	group = &list.groups[SE_LICENSE_ROOT_SYSTEM];
	CHECK(group->row_count == 2);
	CHECK(group->row_count == 2 && group->rows[0].partial == 0 && group->rows[1].partial == 1);
	se_license_list_free(&list);
}

/* Checks the bytes of text a list compares, and what stops the comparing. */
static void
test_merge_bytes(
	const char *base)
{
	struct se_license_list list;
	const char *root;
	char name[16];
	int directory;

	/* Twenty alike texts of 1 MiB: the first sixteen are compared, the other four stay apart. */
	root = make_directory(base, "merge-many");
	for (directory = 0; directory < 20; directory++) {
		(void)snprintf(name, sizeof(name), "d%02d", directory);
		put_big(root, name, SE_LICENSE_FILE_BYTES, 'x');
	}

	/* Lists the root. */
	read_list(root, NULL, &list);
	CHECK(list.groups[0].row_count == 20 - 15);
	CHECK(list.groups[0].row_count == 5 && strcmp(list.groups[0].rows[1].directory, "d16") == 0);
	se_license_list_free(&list);

	/* Texts of other sizes are not read, so that two alike ones after them are still found. */
	root = make_directory(base, "merge-sizes");
	for (directory = 0; directory < 17; directory++) {
		(void)snprintf(name, sizeof(name), "a%02d", directory);
		put_big(root, name, SE_LICENSE_FILE_BYTES - 1U - (size_t)directory, 'x');
	}

	/* Adds two alike texts after them. */
	put_big(root, "z1", SE_LICENSE_FILE_BYTES, 'x');
	put_big(root, "z2", SE_LICENSE_FILE_BYTES, 'x');
	read_list(root, NULL, &list);
	CHECK(list.groups[0].row_count == 18);
	se_license_list_free(&list);

	/* Without memory for the texts the rows stay apart, and nothing else is lost. */
	root = make_directory(base, "merge-memory");
	put_big(root, "d1", SE_LICENSE_FILE_BYTES, 'x');
	put_big(root, "d2", SE_LICENSE_FILE_BYTES, 'x');
	put_big(root, "d3", SE_LICENSE_FILE_BYTES, 'x');
	realloc_fail_size = SE_LICENSE_FILE_BYTES;
	read_list(root, NULL, &list);
	realloc_fail_size = 0;
	CHECK(list.groups[0].row_count == 3 && list.groups[0].unreadable == 0);
	se_license_list_free(&list);
	read_list(root, NULL, &list);
	CHECK(list.groups[0].row_count == 1);
	se_license_list_free(&list);
}

/* Checks that one root's failure is its own, and that an empty root is read. */
static void
test_roots(
	const char *base)
{
	struct se_license_list list;
	const char *system_root;
	const char *added_root;
	const char *path;
	const char *empty;


	/* Makes a system root of two items and an added root whose name strdup refuses. */
	system_root = make_directory(base, "lost-system");
	put_item(system_root, "one", "One", "1", "1\n", "");
	put_item(system_root, "two", "Two", "1", "2\n", "");
	added_root = make_directory(base, "lost-added");
	path = make_directory(added_root, "boom-dir");
	put(path, "COPYING", "x\n");
	strdup_fail = "boom-dir";
	read_list(system_root, added_root, &list);
	strdup_fail = NULL;
	CHECK(list.groups[SE_LICENSE_ROOT_SYSTEM].row_count == 2 && list.groups[SE_LICENSE_ROOT_SYSTEM].unreadable == 0);
	CHECK(list.groups[SE_LICENSE_ROOT_ADDED].present == 1 && list.groups[SE_LICENSE_ROOT_ADDED].unreadable == 1);
	CHECK(list.groups[SE_LICENSE_ROOT_ADDED].row_count == 0);
	se_license_list_free(&list);

	/* Empty roots are read as no rows. */
	empty = make_directory(base, "empty-root");
	read_list(empty, empty, &list);
	CHECK(list.groups[0].row_count == 0 && list.groups[0].unreadable == 0);
	CHECK(list.groups[1].row_count == 0 && list.groups[1].unreadable == 0);
	se_license_list_free(&list);
}

/* Checks names with nothing to see, and the files no item names, kept once for a directory's rows. */
static void
test_names_and_others(
	const char *base)
{
	struct se_license_list list;
	const struct se_license_group *group;
	const struct se_license_row *row;
	const struct se_license_row *first;
	const struct se_license_file *file;
	const char *root;
	const char *path;
	size_t index;
	char name[16];


	/* Makes directories and a file whose names cannot be seen. */
	root = make_directory(base, "invisible");
	path = make_directory(root, "   ");
	put(path, "COPYING", "x\n");
	path = make_directory(root, "\xe2\x80\x8b\xe2\x80\x8b");
	put(path, "COPYING", "x\n");
	path = make_directory(root, "vis");
	put(path, "+LICENSE", "name=\xe2\x80\x8b\nlicense=MIT\nfiles=L\n");
	put(path, "L", "x\n");
	path = make_directory(root, "files");
	put(path, "\xe2\x80\x8b", "x\n");
	read_list(root, NULL, &list);
	group = &list.groups[SE_LICENSE_ROOT_SYSTEM];
	CHECK(row_named(group, "\\x20\\x20\\x20") != NULL);
	CHECK(row_named(group, "\\xe2\\x80\\x8b\\xe2\\x80\\x8b") != NULL);
	CHECK(row_named(group, "vis") != NULL);
	row = row_named(group, "files");
	file = file_named(row, "\xe2\x80\x8b");
	CHECK(file != NULL && strcmp(file->shown, "\\xe2\\x80\\x8b") == 0);
	se_license_list_free(&list);

	/* Three items and five files no item names: the rows point to one table of them. */
	root = make_directory(base, "shared");
	path = make_directory(root, "d");
	put(path, "+LICENSE", "name=a\nlicense=MIT\nfiles=L\n\nname=b\nlicense=MIT\nfiles=L\n\nname=c\nlicense=MIT\nfiles=L\n");
	put(path, "L", "x\n");
	for (index = 0; index < 5; index++) {
		(void)snprintf(name, sizeof(name), "o%lu", (unsigned long)index);
		put(path, name, "x\n");
	}

	/* Lists them. */
	read_list(root, NULL, &list);
	group = &list.groups[SE_LICENSE_ROOT_SYSTEM];
	CHECK(group->row_count == 3);
	first = &group->rows[0];
	for (index = 0; index < group->row_count; index++) {
		row = &group->rows[index];
		CHECK(row->file_count == 1 && row->others != NULL && row->others == first->others);
		CHECK(se_license_row_file_count(row) == 6);
		CHECK(strcmp(se_license_row_file(row, 0)->name, "L") == 0 && se_license_row_file(row, 0)->other == 0);
		CHECK(se_license_row_file(row, 5)->other == 1 && strcmp(se_license_row_file(row, 5)->name, "o4") == 0);
	}

	/* Lists the root. */
	se_license_list_free(&list);
}
