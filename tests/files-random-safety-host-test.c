/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the file manager's operations (userland/desktop/files/
 * actions.c, undo.c and task.c, unchanged) under random use: copies, moves,
 * trashes, put backs, duplicates, links, deletes, undos and redos between
 * two file systems, with answers about taken names, cancels, failures of the
 * system's calls (also a rename without RENAME_NOREPLACE) and another
 * program changing files between the slices.  Each file holds lines of its
 * own, some followed by much padding; after every operation each line ever
 * written must still be in some file with all of its padding, except those in
 * what the user deleted, and everything in the trash must have its record.
 *
 * The arguments are a directory below build/tmp and a directory on another
 * file system; the last line is PASS or FAIL.  Each run works in a new
 * directory of its own in each, which it removes only when it passed;
 * otherwise it is kept and told.  Each round is made from the seed and its
 * number alone: FILES_RANDOM_SEED, FILES_RANDOM_ROUNDS and
 * FILES_RANDOM_FIRST choose them; FILES_RANDOM_LOG shows each operation.
 */

#include "userland/desktop/files/actions.c"
#include "tests/files-run-folder.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sanitizer/lsan_interface.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PATH_SIZE	4096
#define NAME_SIZE	1024

/* The most files and folders a round's tree holds, and the most lines a run writes. */
#define MOST_PATHS	2000
#define MOST_LINES	400000

/* The padding after a large file's line, in bytes. */
#define LARGE_PADDING	300000U

/* The operations of one round. */
#define ROUND_OPERATIONS	30

/* The window's tab, and the window of the round. */
static struct fm_tab tab;
static struct fm_app *app;

/* Whether the system's calls may fail now, and whether this round's renames lack RENAME_NOREPLACE. */
static int injecting;
static int no_noreplace;

/* The round's two sides, and HOME's trash. */
static char near_root[PATH_SIZE];
static char far_root[PATH_SIZE];
static char trash_files[PATH_SIZE + 64];

/* The files and folders found before an operation, and which files they were. */
static char paths[MOST_PATHS][NAME_SIZE];
static dev_t path_device[MOST_PATHS];
static ino_t path_inode[MOST_PATHS];
static size_t path_count;
static char folders[MOST_PATHS][NAME_SIZE];
static size_t folder_count;
static char trashed[MOST_PATHS][NAME_SIZE];
static size_t trashed_count;

/* The lines written so far (the round's from round_first on), which of them may be gone, and which are found. */
static unsigned line_count;
static unsigned round_first;
static unsigned char deleted[MOST_LINES];
static unsigned char found[MOST_LINES];
static unsigned padded[MOST_LINES];
static unsigned run_id;

/* The counts told at the end. */
static unsigned long operations;
static unsigned long failed_tasks;
static unsigned long cancelled;
static int lost;

/* Whether each operation is shown. */
static int told_log;

static int draw(int bound);
static void start_round(const char *near_folder, const char *far_folder, unsigned seed, unsigned round);
static void scan(void);
static void keep_folder(const char *path);
static void scan_folder(const char *folder);
static void scan_trash(void);
static void write_line(const char *path, size_t padding);
static void populate(int count);
static void change(void);
static void show_files(void);
static void operate(void);
static size_t choose(char **sources, char (*spelled)[NAME_SIZE]);
static void answer(void);
static void run_queue(int may_change);
static void forget(const char *path);
static void read_lines(const char *path, unsigned char *table);
static void check(unsigned round, int operation);
static void check_records(unsigned round, int operation);
static void walk(const char *folder);

/* The real calls, which the wrappers make (the linker's names). */
int __real_open(const char *path, int flags, ...);
int __wrap_open(const char *path, int flags, ...);
ssize_t __real_read(int descriptor, void *buffer, size_t size);
ssize_t __wrap_read(int descriptor, void *buffer, size_t size);
ssize_t __real_write(int descriptor, const void *buffer, size_t size);
ssize_t __wrap_write(int descriptor, const void *buffer, size_t size);
int __real_fsync(int descriptor);
int __wrap_fsync(int descriptor);
int __real_fdatasync(int descriptor);
int __wrap_fdatasync(int descriptor);
int __real_close(int descriptor);
int __wrap_close(int descriptor);
struct dirent *__real_readdir(DIR *directory);
struct dirent *__wrap_readdir(DIR *directory);
int __real_rename(const char *source, const char *target);
int __wrap_rename(const char *source, const char *target);
int __real_renameat2(int from, const char *source, int to, const char *target, unsigned flags);
int __wrap_renameat2(int from, const char *source, int to, const char *target, unsigned flags);
int __real_unlink(const char *path);
int __wrap_unlink(const char *path);
int __real_mkdir(const char *path, mode_t mode);
int __wrap_mkdir(const char *path, mode_t mode);
int __real_rmdir(const char *path);
int __wrap_rmdir(const char *path);

/* A number from 0 up to but not the bound. */
static int
draw(
	int bound)
{
	return rand() % bound;
}

/* Fails one call in the given number while the file manager runs. */
static int
fails(
	int one_in,
	int error)
{
	int number;

	/* The check's own calls never fail. */
	if (injecting == 0)
		return 0;
	number = draw(one_in);
	if (number != 0)
		return 0;

	/* This one does. */
	errno = error;
	return 1;
}

/* Fails now and then; the mode is passed on when a file is made. */
int
__wrap_open(
	const char *path,
	int flags,
	...)
{
	va_list list;
	mode_t mode;
	int failing;

	mode = 0;
	if ((flags & O_CREAT) != 0) {
		va_start(list, flags);
		mode = (mode_t)va_arg(list, int);
		va_end(list);
	}

	failing = fails(80, EIO);
	if (failing != 0)
		return -1;
	return __real_open(path, flags, mode);
}

/* Fails now and then. */
ssize_t
__wrap_read(
	int descriptor,
	void *buffer,
	size_t size)
{
	int failing;

	failing = fails(80, EIO);
	if (failing != 0)
		return -1;
	return __real_read(descriptor, buffer, size);
}

/* Fails now and then, as when the disk is full. */
ssize_t
__wrap_write(
	int descriptor,
	const void *buffer,
	size_t size)
{
	int failing;

	failing = fails(60, ENOSPC);
	if (failing != 0)
		return -1;
	return __real_write(descriptor, buffer, size);
}

/* Fails now and then. */
int
__wrap_fsync(
	int descriptor)
{
	int failing;

	failing = fails(20, EIO);
	if (failing != 0)
		return -1;
	return __real_fsync(descriptor);
}

/* Fails now and then. */
int
__wrap_fdatasync(
	int descriptor)
{
	int failing;

	failing = fails(20, EIO);
	if (failing != 0)
		return -1;
	return __real_fdatasync(descriptor);
}

/* A failed close still closes. */
int
__wrap_close(
	int descriptor)
{
	int status;
	int failing;

	status = __real_close(descriptor);
	failing = fails(80, EIO);
	if (failing != 0)
		return -1;
	return status;
}

/* Fails now and then. */
struct dirent *
__wrap_readdir(
	DIR *directory)
{
	int failing;

	failing = fails(80, EIO);
	if (failing != 0)
		return NULL;
	return __real_readdir(directory);
}

/* Fails now and then. */
int
__wrap_rename(
	const char *source,
	const char *target)
{
	int failing;

	failing = fails(50, EIO);
	if (failing != 0)
		return -1;
	return __real_rename(source, target);
}

/* In a round without RENAME_NOREPLACE the call says so, and the other way is taken. */
int
__wrap_renameat2(
	int from,
	const char *source,
	int to,
	const char *target,
	unsigned flags)
{
	int failing;

	if (no_noreplace != 0) {
		errno = ENOSYS;
		return -1;
	}

	failing = fails(50, EIO);
	if (failing != 0)
		return -1;
	return __real_renameat2(from, source, to, target, flags);
}

/* Fails now and then. */
int
__wrap_unlink(
	const char *path)
{
	int failing;

	failing = fails(50, EIO);
	if (failing != 0)
		return -1;
	return __real_unlink(path);
}

/* Fails now and then, as when the disk is full. */
int
__wrap_mkdir(
	const char *path,
	mode_t mode)
{
	int failing;

	failing = fails(80, ENOSPC);
	if (failing != 0)
		return -1;
	return __real_mkdir(path, mode);
}

/* Fails now and then. */
int
__wrap_rmdir(
	const char *path)
{
	int failing;

	failing = fails(50, EIO);
	if (failing != 0)
		return -1;
	return __real_rmdir(path);
}

/* The window's and the log's calls, which do nothing here. */
void
fm_log(
	const char *format,
	...)
{
	va_list list;

	/* Shown only when a run is being looked into. */
	if (told_log == 0)
		return;
	va_start(list, format);
	vprintf(format, list);
	va_end(list);
	printf("\n");
}

void
fm_ui_message(
	struct fm_app *window,
	const char *text)
{
	(void)window;
	(void)text;
}

void
fm_ui_message_typed(
	struct fm_app *window,
	const char *before,
	const char *typed,
	const char *after)
{
	(void)window;
	(void)before;
	(void)typed;
	(void)after;
}

void
fm_ui_reload(
	struct fm_app *window,
	struct fm_tab *shown)
{
	(void)window;
	(void)shown;
}

struct fm_tab *
fm_ui_tab(
	struct fm_app *window)
{
	(void)window;
	return &tab;
}

void
fm_devices_mount_answer(
	struct fm_app *window,
	int confirmed)
{
	(void)window;
	(void)confirmed;
}

void
fm_dir_free(
	struct fm_listing *listing)
{
	(void)listing;
}

void
fm_dir_items_text(
	long count,
	char *text,
	size_t length)
{
	(void)count;
	snprintf(text, length, "items");
}

int
fm_dir_read_trash(
	struct fm_listing *listing)
{
	(void)listing;
	return ENOTSUP;
}

int
fm_places_add_favorite(
	struct fm_places *places,
	const char *path)
{
	(void)places;
	(void)path;
	return ENOTSUP;
}

int
fm_places_remove_favorite(
	struct fm_places *places,
	int removed)
{
	(void)places;
	(void)removed;
	return ENOTSUP;
}

void
fm_places_init(
	struct fm_places *places,
	const char *home)
{
	(void)places;
	(void)home;
}

int
fm_rename_start(
	struct fm_app *window,
	const char *name,
	size_t stem)
{
	(void)window;
	(void)name;
	(void)stem;
	return 0;
}

size_t
fm_select_count(
	struct fm_tab *shown,
	uint64_t *bytes)
{
	(void)shown;
	(void)bytes;
	return 0U;
}

int
fm_select_first(
	struct fm_tab *shown)
{
	(void)shown;
	return -1;
}

void
fm_select_only(
	struct fm_tab *shown,
	int index)
{
	(void)shown;
	(void)index;
}

int
kl_recent_clear(void)
{
	return 0;
}

/* Runs the rounds; the last line is PASS or FAIL. */
int
main(
	int argc,
	char **argv)
{
	const char *text;
	char *resolved;
	char *below;
	unsigned seed;
	unsigned rounds;
	unsigned first;
	unsigned round;
	int operation;
	struct run_folder run_folders[2];
	int error;
	int leaked;

	/* The directories for the rounds; the first must be below build/tmp. */
	if (argc != 3)
		return 2;
	resolved = realpath(argv[1], NULL);
	if (resolved == NULL)
		return 2;
	below = strstr(resolved, "/build/tmp/");
	if (below == NULL) {
		printf("FAIL %s is not below build/tmp\n", resolved);
		return 2;
	}

	/* The seed and the rounds. */
	seed = 1U;
	text = getenv("FILES_RANDOM_SEED");
	if (text != NULL)
		seed = (unsigned)strtoul(text, NULL, 10);
	rounds = 40U;
	text = getenv("FILES_RANDOM_ROUNDS");
	if (text != NULL)
		rounds = (unsigned)strtoul(text, NULL, 10);
	first = 0U;
	text = getenv("FILES_RANDOM_FIRST");
	if (text != NULL)
		first = (unsigned)strtoul(text, NULL, 10);
	printf("seed %u, rounds %u from %u\n", seed, rounds, first);
	text = getenv("FILES_RANDOM_LOG");
	if (text != NULL)
		told_log = 1;
	fflush(stdout);
	run_id = (unsigned)getpid();
	unsetenv("XDG_DATA_HOME");

	/* This run's own directory on the other file system, then on this one. */
	error = run_folder_make(&run_folders[1], argv[2], "files-random");
	if (error != 0) {
		printf("SKIPPED (no directory on %s)\n", argv[2]);
		free(resolved);
		return 0;
	}

	error = run_folder_make(&run_folders[0], resolved, "run");
	if (error != 0) {
		printf("FAIL cannot make a directory in %s\n", resolved);
		run_folders_tell(run_folders, 2);
		free(resolved);
		return 1;
	}

	/* The paths are told in case the run is cut off. */
	run_folders_tell(run_folders, 2);

	/* Each round on new directories, checked after each operation. */
	for (round = first; round < first + rounds && lost == 0; round++) {
		start_round(run_folders[0].path, run_folders[1].path, seed, round);
		for (operation = 0; operation < ROUND_OPERATIONS && lost == 0; operation++) {
			scan();
			if (path_count < 60U)
				populate(8);
			scan();
			operate();
			check(round, operation);
		}
	}

	/* Tells how it went. */
	free(resolved);
	if (app != NULL) {
		fm_actions_release(app);
		free(app);
	}

	printf("%lu operations, %u lines, %lu tasks with failures, %lu cancelled\n", operations, line_count, failed_tasks, cancelled);

	/* A leak is a failure too, told before anything is removed. */
	leaked = __lsan_do_recoverable_leak_check();
	if (leaked != 0)
		lost = 1;

	/* The directories are removed only when nothing was lost. */
	if (lost == 0) {
		error = run_folders_remove(run_folders, 2);
		if (error != 0)
			lost = 1;
	}

	if (lost != 0) {
		run_folders_tell(run_folders, 2);
		printf("FAIL seed %u\n", seed);
		return 1;
	}

	/* Succeeded. */
	printf("PASS\n");
	return 0;
}

/* Makes a round's two sides, HOME on the near one, and a new window. */
static void
start_round(
	const char *near_folder,
	const char *far_folder,
	unsigned seed,
	unsigned round)
{
	char pattern[PATH_SIZE + 64];
	const char *made;
	char path[PATH_SIZE + 64];
	int index;

	/* The round's own numbers. */
	srand(seed * 1000003U + round);
	no_noreplace = 0;
	index = draw(3);
	if (index == 0)
		no_noreplace = 1;

	/* The near side, with HOME and a working folder. */
	snprintf(pattern, sizeof(pattern), "%s/near-XXXXXX", near_folder);
	made = mkdtemp(pattern);
	if (made == NULL) {
		printf("FAIL cannot make %s\n", pattern);
		exit(1);
	}

	snprintf(near_root, sizeof(near_root), "%s/w", made);
	__real_mkdir(near_root, 0755);
	snprintf(path, sizeof(path), "%s/home", made);
	__real_mkdir(path, 0755);
	setenv("HOME", path, 1);
	snprintf(trash_files, sizeof(trash_files), "%s/home/.local/share/Trash/files", made);

	/* The far side. */
	snprintf(pattern, sizeof(pattern), "%s/far-XXXXXX", far_folder);
	made = mkdtemp(pattern);
	if (made == NULL) {
		printf("FAIL cannot make %s\n", pattern);
		exit(1);
	}

	snprintf(far_root, sizeof(far_root), "%s", made);

	/* The window of the round before goes. */
	if (app != NULL) {
		fm_actions_release(app);
		free(app);
	}

	app = calloc(1U, sizeof(*app));
	if (app == NULL) {
		printf("FAIL no memory\n");
		exit(1);
	}

	/* Only this round's lines are looked for in it. */
	round_first = line_count;

	/* Some files and folders to start with. */
	path_count = 0U;
	folder_count = 0U;
	scan();
	populate(14);
}

/* Lists the files and folders of the two sides, and what is in the trash. */
static void
scan(void)
{
	path_count = 0U;
	folder_count = 0U;
	keep_folder(near_root);
	keep_folder(far_root);
	scan_folder(near_root);
	scan_folder(far_root);
	scan_trash();
}

/* Adds a folder to those found, when its path fits. */
static void
keep_folder(
	const char *path)
{
	size_t length;

	length = strlen(path);
	if (folder_count >= MOST_PATHS || length >= NAME_SIZE)
		return;
	memcpy(folders[folder_count], path, length + 1U);
	folder_count++;
}

/* Lists a folder's entries and, below it, theirs. */
static void
scan_folder(
	const char *folder)
{
	DIR *directory;
	struct dirent *entry;
	struct stat status;
	char path[NAME_SIZE];
	int written;
	int error;

	directory = opendir(folder);
	if (directory == NULL)
		return;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
			continue;
		written = snprintf(path, sizeof(path), "%s/%s", folder, entry->d_name);
		if (written < 0 || (size_t)written >= sizeof(path))
			continue;
		error = lstat(path, &status);
		if (error != 0 || path_count >= MOST_PATHS)
			continue;
		memcpy(paths[path_count], path, sizeof(path));
		path_device[path_count] = status.st_dev;
		path_inode[path_count] = status.st_ino;
		path_count++;
		if (S_ISDIR(status.st_mode) && folder_count < MOST_PATHS) {
			keep_folder(path);
			scan_folder(path);
		}
	}

	closedir(directory);
}

/* Lists the items in HOME's trash. */
static void
scan_trash(void)
{
	DIR *directory;
	struct dirent *entry;
	int written;

	trashed_count = 0U;
	directory = opendir(trash_files);
	if (directory == NULL)
		return;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL || trashed_count >= MOST_PATHS)
			break;
		if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
			continue;
		written = snprintf(trashed[trashed_count], NAME_SIZE, "%s/%s", trash_files, entry->d_name);
		if (written > 0 && (size_t)written < NAME_SIZE)
			trashed_count++;
	}

	closedir(directory);
}

/* Appends a new line to a file (made when missing), and some padding. */
static void
write_line(
	const char *path,
	size_t padding)
{
	static char block[4096];
	char line[64];
	size_t length;
	size_t chunk;
	size_t wanted;
	unsigned number;
	ssize_t written;
	int descriptor;

	if (line_count >= MOST_LINES)
		return;
	descriptor = __real_open(path, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_NONBLOCK, 0644);
	if (descriptor < 0)
		return;
	number = line_count;
	length = (size_t)snprintf(line, sizeof(line), "T%u.%u\n", run_id, number);
	written = __real_write(descriptor, line, length);
	if (written == (ssize_t)length)
		line_count++;
	wanted = padding;

	/* Padding that is no line of its own. */
	memset(block, 'x', sizeof(block));
	block[sizeof(block) - 1U] = '\n';
	while (padding > 0U) {
		chunk = padding;
		if (chunk > sizeof(block))
			chunk = sizeof(block);
		/* The end of the block, which ends with a newline. */
		written = __real_write(descriptor, block + sizeof(block) - chunk, chunk);
		if (written != (ssize_t)chunk)
			break;
		padding -= chunk;
	}

	/* A line counted whose padding was all written is whole only with it. */
	if (padding == 0U && line_count != number)
		padded[number] = (unsigned)wanted;

	__real_close(descriptor);
}

/* Adds files, folders, links and pipes to the folders there are. */
static void
populate(
	int count)
{
	static const char *const names[] = { "a", "b", "c", "d.x", "e", "f f" };
	char path[NAME_SIZE + 64];
	struct stat status;
	size_t folder;
	int index;
	int choice;
	int error;

	for (index = 0; index < count; index++) {
		folder = (size_t)draw((int)folder_count);
		snprintf(path, sizeof(path), "%s/%s", folders[folder], names[draw(6)]);
		error = lstat(path, &status);
		if (error == 0 || strlen(path) >= NAME_SIZE)
			continue;
		choice = draw(20);
		if (choice < 6) {
			error = __real_mkdir(path, 0755);
			if (error == 0 && folder_count < MOST_PATHS)
				keep_folder(path);
		} else if (choice == 6) {
			(void)symlink(folders[draw((int)folder_count)], path);
		} else if (choice == 7) {
			(void)mkfifo(path, 0600);
		} else if (choice == 8) {
			write_line(path, LARGE_PADDING);
		} else {
			write_line(path, 0U);
		}
	}
}

/*
 * Another program at work between two slices: it appends to a file there
 * before, makes a new one, or renames one aside.
 */
static void
change(void)
{
	static const char *const names[] = { "a", "b", "c", "d.x", "e", "f f" };
	char path[NAME_SIZE + 64];
	char aside[NAME_SIZE + 80];
	struct stat status;
	size_t at;
	int error;
	int choice;
	int name;

	choice = draw(3);
	if (choice == 0 && path_count != 0U) {
		/* Only a file that is still the one found: never a copy under way. */
		at = (size_t)draw((int)path_count);
		error = lstat(paths[at], &status);
		if (error == 0 && S_ISREG(status.st_mode) && status.st_dev == path_device[at] && status.st_ino == path_inode[at])
		{
			if (told_log != 0)
				printf("  change: append %u to %s\n", line_count, paths[at]);
			write_line(paths[at], 0U);
		}
		return;
	}

	/* One draw at a time: a compiler may evaluate arguments in either order. */
	at = (size_t)draw((int)folder_count);
	name = draw(6);
	snprintf(path, sizeof(path), "%s/%s", folders[at], names[name]);
	error = lstat(path, &status);
	if (told_log != 0)
		printf("  change: choice %d missing %d line %u at %s\n", choice, error != 0, line_count, path);
	if (error != 0) {
		if (choice == 1)
			write_line(path, 0U);
		else
			(void)__real_mkdir(path, 0755);
		return;
	}

	snprintf(aside, sizeof(aside), "%s~", path);
	error = lstat(aside, &status);
	if (error != 0)
		(void)__real_rename(path, aside);
}

/* Shows each file found and the lines it holds. */
static void
show_files(void)
{
	struct stat status;
	char line[64];
	size_t index;
	FILE *file;
	int error;

	for (index = 0; index < path_count; index++) {
		/* Only a plain file (opening a pipe would wait). */
		error = lstat(paths[index], &status);
		if (error != 0 || !S_ISREG(status.st_mode))
			continue;
		file = fopen(paths[index], "r");
		if (file == NULL)
			continue;

		/* Its lines of its own. */
		printf("  has %s:", paths[index]);
		while (fgets(line, sizeof(line), file) != NULL) {
			if (line[0] == 'T')
				printf(" %s", strtok(line, "\n"));
		}

		fclose(file);
		printf("\n");
	}
}

/* One operation of the user, run to its end. */
static void
operate(void)
{
	static char spelled[4][NAME_SIZE];
	char parent[PATH_SIZE];
	char trash[PATH_SIZE];
	char *sources[4];
	char *chosen[4];
	size_t count;
	size_t index;
	size_t trash_count;
	const char *destination;
	int may_change;
	int choice;
	int number;
	int error;

	operations++;
	if (path_count == 0U)
		return;
	count = choose(sources, spelled);
	destination = folders[draw((int)folder_count)];
	error = fm_trash_path(trash, sizeof(trash));
	if (error != 0)
		return;
	may_change = 1;
	choice = draw(18);
	/* What is there and what is asked, when a run is looked into. */
	if (told_log != 0) {
		show_files();
		printf("OP %lu choice %d noreplace %d destination %s\n", operations, choice, no_noreplace, destination);
		for (index = 0; index < count; index++)
			printf("  source %s\n", sources[index]);
	}

	injecting = 1;
	if (choice < 6) {
		number = FM_TASK_MOVE;
		if (choice >= 4)
			number = FM_TASK_COPY;
		fm_action_transfer(app, (unsigned)number, sources, count, destination);
		answer();
	} else if (choice < 8) {
		(void)actions_start(app, FM_TASK_TRASH, sources, count, trash, 0);
	} else if (choice == 8) {
		/* Items of the trash put back. */
		trash_count = 0U;
		for (index = 0; index < count && trashed_count != 0U; index++)
			chosen[trash_count++] = trashed[draw((int)trashed_count)];
		if (trash_count != 0U)
			(void)actions_start(app, FM_TASK_RESTORE, chosen, trash_count, trash, 0);
	} else if (choice == 9) {
		actions_parent(sources[0], parent, sizeof(parent));
		(void)actions_start(app, FM_TASK_DUPLICATE, sources, count, parent, 0);
	} else if (choice == 10) {
		(void)actions_start(app, FM_TASK_LINK, sources, count, destination, 0);
	} else if (choice == 11) {
		/* What the user deletes may go; nothing else changes it meanwhile. */
		number = draw(3);
		if (number == 0) {
			injecting = 0;
			for (index = 0; index < count; index++)
				forget(sources[index]);
			injecting = 1;
			may_change = 0;
			(void)actions_start(app, FM_TASK_DELETE, sources, count, NULL, 0);
		}
	} else if (choice < 16) {
		fm_action_undo(app, 0);
	} else {
		fm_action_undo(app, 1);
	}

	injecting = 0;
	run_queue(may_change);
}

/* Chooses one to four sources, now and then spelled another way. */
static size_t
choose(
	char **sources,
	char (*spelled)[NAME_SIZE])
{
	const char *base;
	const char *between;
	char again[NAME_SIZE + 8];
	size_t length;
	size_t count;
	size_t index;
	int number;
	int written;

	count = 1U + (size_t)draw(4);
	for (index = 0; index < count; index++) {
		snprintf(spelled[index], NAME_SIZE, "%s", paths[draw((int)path_count)]);
		number = draw(8);
		if (number == 0) {
			base = strrchr(spelled[index], '/');
			between = "/";
			number = draw(2);
			if (number == 0)
				between = "./";
			written = (int)(base - spelled[index]);
			snprintf(again, sizeof(again), "%.*s/%s%s", written, spelled[index], between, base + 1);
			length = strlen(again);
			if (length < NAME_SIZE)
				memcpy(spelled[index], again, length + 1U);
		}

		sources[index] = spelled[index];
	}

	return count;
}

/* Answers the questions about taken names. */
static void
answer(void)
{
	int number;

	while (app->collision_task != NULL && app->dialog == FM_DIALOG_COLLISION) {
		number = draw(30);
		if (number == 0) {
			fm_action_collision_cancel(app);
		} else if (number < 6) {
			fm_action_collision_all(app);
		} else {
			fm_action_collision(app, (unsigned)draw(4));
		}
	}
}

/* Runs the queued tasks, one step at a time, with the other program between them. */
static void
run_queue(
	int may_change)
{
	struct fm_task *task;
	long slices;
	long stop;
	int number;
	int more;
	int index;

	while (app->task_count != 0) {
		task = app->tasks[0];
		stop = -1;
		number = draw(6);
		if (number == 0)
			stop = draw(40);
		for (slices = 0;; slices++) {
			injecting = 1;
			more = fm_task_step(task, 0U);
			injecting = 0;
			if (more == 0)
				break;
			number = draw(8);
			if (number == 0 && may_change != 0)
				change();
			if (slices == stop) {
				injecting = 1;
				fm_task_cancel(task);
				injecting = 0;
				cancelled++;
				break;
			}

			/* A task that never ends. */
			if (slices > 100000) {
				printf("a task does not end\n");
				lost = 1;
				fm_task_cancel(task);
				break;
			}
		}

		if (task->error_count != 0U)
			failed_tasks++;
		injecting = 1;
		actions_finish(app, task);
		injecting = 0;
		fm_task_free(task);
		for (index = 1; index < app->task_count; index++)
			app->tasks[index - 1] = app->tasks[index];
		app->task_count--;
	}
}

/* Marks every line in what the user deletes as free to go. */
static void
forget(
	const char *path)
{
	DIR *directory;
	struct dirent *entry;
	struct stat status;
	char below[NAME_SIZE + 512];
	int error;

	error = lstat(path, &status);
	if (error != 0)
		return;
	if (S_ISREG(status.st_mode)) {
		read_lines(path, deleted);
		return;
	}

	if (!S_ISDIR(status.st_mode))
		return;
	directory = opendir(path);
	if (directory == NULL)
		return;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
			continue;
		snprintf(below, sizeof(below), "%s/%s", path, entry->d_name);
		forget(below);
	}

	closedir(directory);
}

/* Marks the lines of this run a file holds whole, padding and all. */
static void
read_lines(
	const char *path,
	unsigned char *table)
{
	char line[8192];
	unsigned id;
	unsigned number;
	unsigned waiting;
	size_t left;
	size_t length;
	char end;
	FILE *file;
	int fields;

	file = fopen(path, "r");
	if (file == NULL)
		return;

	/* The line whose padding is being counted, and how much of it is still due. */
	waiting = MOST_LINES;
	left = 0U;
	while (fgets(line, sizeof(line), file) != NULL) {
		if (line[0] == 'x' && waiting != MOST_LINES) {
			length = strlen(line);
			if (length >= left) {
				table[waiting] = 1;
				waiting = MOST_LINES;
			} else {
				left -= length;
			}

			continue;
		}

		/* Anything else ends the padding, short or not. */
		waiting = MOST_LINES;
		fields = sscanf(line, "T%u.%u%c", &id, &number, &end);
		if (fields != 3 || end != '\n' || id != run_id || number >= MOST_LINES)
			continue;

		/* A padded line counts once all of its padding is read. */
		if (padded[number] == 0U) {
			table[number] = 1;
		} else {
			waiting = number;
			left = padded[number];
		}
	}

	fclose(file);
}

/* Finds every line still in a file below a folder. */
static void
walk(
	const char *folder)
{
	DIR *directory;
	struct dirent *entry;
	struct stat status;
	char path[PATH_SIZE + 512];
	int error;

	directory = opendir(folder);
	if (directory == NULL)
		return;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
			continue;
		snprintf(path, sizeof(path), "%s/%s", folder, entry->d_name);
		error = lstat(path, &status);
		if (error != 0)
			continue;
		if (S_ISDIR(status.st_mode))
			walk(path);
		else if (S_ISREG(status.st_mode))
			read_lines(path, found);
	}

	closedir(directory);
}

/* Every line written must be in some file, unless the user deleted it. */
static void
check(
	unsigned round,
	int operation)
{
	char near_side[PATH_SIZE];
	char *slash;
	unsigned number;
	int told;

	/* The near side with HOME (the trash), and the far side. */
	memset(found, 0, line_count);
	snprintf(near_side, sizeof(near_side), "%s", near_root);
	slash = strrchr(near_side, '/');
	*slash = '\0';
	walk(near_side);
	walk(far_root);

	told = 0;
	for (number = round_first; number < line_count; number++) {
		if (found[number] != 0 || deleted[number] != 0)
			continue;
		if (told < 4)
			printf("LOST line %u: round %u, operation %d\n", number, round, operation);
		told++;
		lost = 1;
	}

	/* Every item in the trash has a record of where it came from. */
	check_records(round, operation);
}

/* Tells each item in the round's trash that has no record there. */
static void
check_records(
	unsigned round,
	int operation)
{
	char record[PATH_SIZE + NAME_SIZE];
	struct stat status;
	const char *name;
	size_t index;
	size_t length;
	int error;

	/* The trash's directory is the files' without its last part. */
	length = strlen(trash_files) - strlen("/files");
	scan_trash();
	for (index = 0; index < trashed_count; index++) {
		name = strrchr(trashed[index], '/') + 1;
		snprintf(record, sizeof(record), "%.*s/info/%s.trashinfo", (int)length, trash_files, name);
		error = lstat(record, &status);
		if (error == 0)
			continue;
		printf("NO RECORD for %s: round %u, operation %d\n", trashed[index], round, operation);
		lost = 1;
	}
}
