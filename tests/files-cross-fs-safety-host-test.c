/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the file manager's moves across file systems
 * (userland/desktop/files/task.c, unchanged): a source is removed only for
 * what was copied whole and has not changed since, only once the folders
 * copied into are written to the disk, and what stays is told.
 * After each case every content written is still in some file.
 *
 * The arguments are a directory below build/tmp (HOME and one side of each
 * case) and a directory on another file system (the other side).  Each run
 * works in a new directory of its own in each, which it removes only when
 * every check passed; otherwise it is kept and told.  fsync and fdatasync
 * are wrapped (--wrap=fsync, --wrap=fdatasync) to see when the disk is
 * written and to make that fail, and unlink (--wrap=unlink) to stop a task
 * while it deletes.  stat, lstat and fstat are wrapped (--wrap) to give a
 * folder of a case the device number of a file system mounted on it.
 */

#include "userland/desktop/files/ops.h"
#include "userland/desktop/files/work.h"
#include "tests/files-run-folder.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sanitizer/lsan_interface.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PATH_SIZE 4096

/*
 * The number of failed checks, the two directories of this run (the near
 * one first), and their paths, where the cases are made.
 */
static int failures;
static struct run_folder run_folders[2];
static const char *near_folder;
static const char *far_folder;

/* The two directories of the case that runs. */
static char near_root[PATH_SIZE];
static char far_root[PATH_SIZE];

/*
 * The error the next syncs of a folder report (0 for none), the source
 * watched for, and how many folders were written while it was still there.
 */
static int folder_sync_error;
static const char *watched;
static int synced_first;

/* How many syncs of a folder succeed before the error is reported, and how many of a file were made. */
static int folder_sync_passes;
static int file_syncs;

/*
 * A stop held at the first removal of an old item aside: whether it is armed,
 * whether the removal reached it, and whether it may go on.
 */
static pthread_mutex_t hold_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t hold_change = PTHREAD_COND_INITIALIZER;
static int hold_armed;
static int hold_reached;
static int hold_released;

/* The real unlink, which the wrapper calls (the linker's names). */
int __real_unlink(const char *path);
int __wrap_unlink(const char *path);

/* The real fsync, which the wrapper calls (the linker's names). */
int __real_fsync(int descriptor);
int __wrap_fsync(int descriptor);
int __real_fdatasync(int descriptor);
int __wrap_fdatasync(int descriptor);

/* The folder something is mounted on in the case that runs ("" for none), and the real calls that look at files. */
static char mounted[PATH_SIZE];
int __real_stat(const char *path, struct stat *status);
int __wrap_stat(const char *path, struct stat *status);
int __real_lstat(const char *path, struct stat *status);
int __wrap_lstat(const char *path, struct stat *status);
int __real_fstat(int descriptor, struct stat *status);
int __wrap_fstat(int descriptor, struct stat *status);

/* How many times a file's data was synced while it grew, and the error that reports. */
static int data_syncs;
static int data_sync_error;

static void begin(const char *name);
static const char *near_at(const char *name);
static const char *far_at(const char *name);
static void put(const char *path, const char *content);
static void append(const char *path, const char *content);
static void expect(int condition, const char *what);
static void survives(const char *content);
static int find_content(const char *folder, const char *content);
static int holds(const char *path, const char *content);
static int exists(const char *path);
static struct fm_task *make_task(unsigned kind, const char *first, const char *second, const char *destination);
static void plan(struct fm_task *task);
static void run_until_copied(struct fm_task *task);
static void run(struct fm_task *task);
static void check_move(void);
static void check_fifo(void);
static void check_appended(void);
static void check_appeared(void);
static void check_target_taken(void);
static void check_locked(void);
static void check_restore(void);
static void check_restore_fails(void);
static void check_trash_with_pipe(void);
static void check_two_of_a_name(unsigned kind);
static void check_folder_synced(void);
static void check_folder_unsynced(int error);
static void check_large(int error);
static void check_empty_record(void);
static void check_folder_attrs(void);
static void check_drop(void);
static void mount_on(const char *path);
static int in_mount(const char *path);
static void check_mount_deleted(void);
static void check_mount_moved(unsigned kind);
static void check_mount_replaced(int in_source);
static void check_mount_merged(void);
static void check_replace_steps(unsigned kind);
static void check_replace_cancelled(void);
static void check_replace_cancelled_folder(void);
static void check_replace_stopped(int job);
static void put_folders(void);
static void check_replace_unread(int locked);
static void check_replace_foreign(void);
static void check_replace_unsynced(int passes);
static void check_replace_changed(void);
static void check_replace_whole(int folder_source, int folder_target);
static void begin_replace(const char *name);
static struct fm_task *replace_task(unsigned kind, const char *name);
static void expect_replaced(void);
static int count_in(const char *folder);
static int count_aside(const char *folder, const char *content);

/* Sees each sync of a folder, and fails it when the case asks. */
int
__wrap_fsync(
	int descriptor)
{
	struct stat status;
	int result;
	int folder;

	/* A folder's sync, not a file's. */
	result = fstat(descriptor, &status);
	folder = result == 0 && S_ISDIR(status.st_mode);
	if (folder != 0) {
		if (watched != NULL && exists(watched))
			synced_first++;
		if (folder_sync_error != 0 && folder_sync_passes == 0) {
			errno = folder_sync_error;
			return -1;
		}
		if (folder_sync_passes > 0)
			folder_sync_passes--;
	} else {
		file_syncs++;
	}

	/* The sync itself. */
	return __real_fsync(descriptor);
}

/* Holds the first removal of a hidden name while a case asks, then takes longer than a job's slice. */
int
__wrap_unlink(
	const char *path)
{
	int held;

	pthread_mutex_lock(&hold_lock);
	held = hold_armed != 0 && strstr(path, "/.n.") != NULL;
	if (held != 0) {
		hold_armed = 0;
		hold_reached = 1;
		pthread_cond_broadcast(&hold_change);
		while (hold_released == 0)
			pthread_cond_wait(&hold_change, &hold_lock);
	}
	pthread_mutex_unlock(&hold_lock);
	if (held != 0)
		usleep(120000U);

	/* The removal itself. */
	return __real_unlink(path);
}

/* Gives what is in the mount the device number of another file system. */
int
__wrap_stat(
	const char *path,
	struct stat *status)
{
	int result;

	result = __real_stat(path, status);
	if (result == 0 && in_mount(path))
		status->st_dev ^= (dev_t)0x10000U;
	return result;
}

/* The same without following a link. */
int
__wrap_lstat(
	const char *path,
	struct stat *status)
{
	int result;

	result = __real_lstat(path, status);
	if (result == 0 && in_mount(path))
		status->st_dev ^= (dev_t)0x10000U;
	return result;
}

/* The same for an open file, by the path it was opened with. */
int
__wrap_fstat(
	int descriptor,
	struct stat *status)
{
	char link[64];
	char path[PATH_SIZE];
	ssize_t length;
	int result;

	result = __real_fstat(descriptor, status);
	if (result != 0 || mounted[0] == '\0')
		return result;
	snprintf(link, sizeof(link), "/proc/self/fd/%d", descriptor);
	length = readlink(link, path, sizeof(path) - 1U);
	if (length > 0) {
		path[length] = '\0';
		if (in_mount(path))
			status->st_dev ^= (dev_t)0x10000U;
	}

	return result;
}

/* Counts each sync of a growing copy, and fails it when the case asks. */
int
__wrap_fdatasync(
	int descriptor)
{
	data_syncs++;
	if (data_sync_error != 0) {
		errno = data_sync_error;
		return -1;
	}

	/* The sync itself. */
	return __real_fdatasync(descriptor);
}

/* The log is not read here. */
void
fm_log(
	const char *format,
	...)
{
	(void)format;
}

/* Runs every case; the last line is PASS or FAIL. */
int
main(
	int argc,
	char **argv)
{
	char *resolved;
	char *below;
	int error;
	int leaked;

	/* The directories for the cases; the first must be below build/tmp. */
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

	/* This run's own directory on the other file system, then on this one. */
	error = run_folder_make(&run_folders[1], argv[2], "files-cross-fs");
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

	free(resolved);

	/* The cases are made there; the paths are told in case the run is cut off. */
	run_folders_tell(run_folders, 2);
	near_folder = run_folders[0].path;
	far_folder = run_folders[1].path;
	unsetenv("XDG_DATA_HOME");

	/* The cases. */
	check_move();
	check_fifo();
	check_appended();
	check_appeared();
	check_target_taken();
	check_locked();
	check_restore();
	check_restore_fails();
	check_trash_with_pipe();
	check_two_of_a_name(FM_TASK_MOVE);
	check_two_of_a_name(FM_TASK_TRASH);
	check_folder_synced();
	check_folder_unsynced(EIO);
	check_folder_unsynced(EINVAL);
	check_large(0);
	check_large(EIO);
	check_empty_record();
	check_folder_attrs();
	check_drop();
	check_mount_deleted();
	check_mount_moved(FM_TASK_MOVE);
	check_mount_moved(FM_TASK_TRASH);
	check_mount_replaced(0);
	check_mount_replaced(1);
	check_mount_merged();
	check_replace_steps(FM_TASK_MOVE);
	check_replace_steps(FM_TASK_COPY);
	check_replace_cancelled();
	check_replace_cancelled_folder();
	check_replace_stopped(1);
	check_replace_stopped(0);
	check_replace_unread(0);
	check_replace_unread(1);
	check_replace_foreign();
	check_replace_unsynced(0);
	check_replace_unsynced(1);
	check_replace_changed();
	check_replace_whole(0, 0);
	check_replace_whole(1, 0);
	check_replace_whole(0, 1);

	/* A leak is a failure too, told before anything is removed. */
	leaked = __lsan_do_recoverable_leak_check();
	if (leaked != 0)
		failures++;

	/* The directories are removed only when everything held. */
	if (failures == 0) {
		error = run_folders_remove(run_folders, 2);
		if (error != 0)
			failures++;
	}

	/* Tells how it went. */
	if (failures != 0) {
		run_folders_tell(run_folders, 2);
		printf("FAIL %d\n", failures);
		return 1;
	}

	/* Succeeded. */
	printf("PASS\n");
	return 0;
}

/* A folder moved whole: everything arrives and the source goes. */
static void
check_move(void)
{
	struct fm_task *task;
	char link[64];
	ssize_t length;

	begin("move");
	mkdir(near_at("a/d"), 0755);
	mkdir(near_at("a/d/sub"), 0755);
	put(near_at("a/d/f"), "F");
	put(near_at("a/d/sub/g"), "G");
	expect(symlink("f", near_at("a/d/l")) == 0, "a link");
	task = make_task(FM_TASK_MOVE, near_at("a/d"), NULL, far_at("dst"));
	run(task);
	expect(task->error_count == 0U, "no failure");
	expect(!exists(near_at("a/d")), "the source goes");
	expect(holds(far_at("dst/d/f"), "F") && holds(far_at("dst/d/sub/g"), "G"), "the files arrive");
	length = readlink(far_at("dst/d/l"), link, sizeof(link));
	expect(length == 1 && link[0] == 'f', "the link arrives");
	fm_task_free(task);
}

/*
 * A drop nobody chose moves within a file system and copies to another one,
 * also through a link and a folder merged; one source of another file system,
 * in any place, makes it all a copy.
 */
static void
check_drop(void)
{
	struct fm_task *task;
	size_t added;

	/* Within one: a move. */
	begin("drop-near");
	put(near_at("a/f"), "F");
	mkdir(near_at("in"), 0755);
	task = make_task(FM_TASK_DROP, near_at("a/f"), NULL, near_at("in"));
	expect(task->kind == FM_TASK_MOVE, "a move until it is planned");
	run(task);
	expect(task->kind == FM_TASK_MOVE && task->error_count == 0U, "it moved");
	expect(!exists(near_at("a/f")) && holds(near_at("in/f"), "F"), "the file moved");
	fm_task_free(task);

	/* To another, and by a link that leads there: a copy. */
	begin("drop-far");
	put(near_at("a/f"), "F");
	put(near_at("a/g"), "G");
	expect(symlink(far_at("dst"), near_at("link")) == 0, "a link to the other file system");
	task = make_task(FM_TASK_DROP, near_at("a/f"), NULL, far_at("dst"));
	run(task);
	expect(task->kind == FM_TASK_COPY && task->error_count == 0U, "it copied");
	expect(holds(near_at("a/f"), "F") && holds(far_at("dst/f"), "F"), "the file is in both");
	fm_task_free(task);
	task = make_task(FM_TASK_DROP, near_at("a/g"), NULL, near_at("link"));
	run(task);
	expect(task->kind == FM_TASK_COPY && task->error_count == 0U, "it copied through the link");
	expect(holds(near_at("a/g"), "G") && holds(far_at("dst/g"), "G"), "the other file is in both");
	fm_task_free(task);

	/* An empty folder merged into one of its name on another: the source stays too. */
	begin("drop-merge");
	mkdir(near_at("a/d"), 0755);
	mkdir(far_at("dst/d"), 0755);
	task = make_task(FM_TASK_DROP, near_at("a/d"), NULL, far_at("dst"));
	expect(fm_task_merge(task, 0U, &added) == 0 && added == 0U, "merged");
	run(task);
	expect(task->kind == FM_TASK_COPY && exists(near_at("a/d")), "the merged folder stays");
	fm_task_free(task);

	/* One source on another file system than the folder, after one on it and before it: both are copied. */
	begin("drop-mixed-near-first");
	mkdir(near_at("in"), 0755);
	mkdir(far_at("other"), 0755);
	put(near_at("a/f"), "F");
	put(far_at("other/g"), "G");
	task = make_task(FM_TASK_DROP, near_at("a/f"), far_at("other/g"), near_at("in"));
	run(task);
	expect(task->kind == FM_TASK_COPY && task->error_count == 0U, "near first: it copied");
	expect(holds(near_at("a/f"), "F") && holds(far_at("other/g"), "G"), "both sources stay");
	expect(holds(near_at("in/f"), "F") && holds(near_at("in/g"), "G"), "both arrive");
	fm_task_free(task);

	begin("drop-mixed-far-first");
	mkdir(near_at("in"), 0755);
	mkdir(far_at("other"), 0755);
	put(near_at("a/f"), "F");
	put(far_at("other/g"), "G");
	task = make_task(FM_TASK_DROP, far_at("other/g"), near_at("a/f"), near_at("in"));
	run(task);
	expect(task->kind == FM_TASK_COPY && task->error_count == 0U, "far first: it copied");
	expect(holds(near_at("a/f"), "F") && holds(far_at("other/g"), "G"), "both sources stay");
	fm_task_free(task);

	/* A source that is gone (or under what is no folder) is left out of the decision, and fails as before. */
	begin("drop-gone");
	mkdir(near_at("in"), 0755);
	put(near_at("a/f"), "F");
	task = make_task(FM_TASK_DROP, near_at("a/gone"), near_at("a/f"), near_at("in"));
	run(task);
	expect(task->kind == FM_TASK_MOVE && task->error_count == 1U, "a gone source: a move, one failure");
	expect(!exists(near_at("a/f")) && holds(near_at("in/f"), "F"), "the other moved");
	fm_task_free(task);

	begin("drop-gone-far");
	mkdir(near_at("in"), 0755);
	mkdir(far_at("other"), 0755);
	put(near_at("a/file"), "F");
	put(far_at("other/g"), "G");
	task = make_task(FM_TASK_DROP, near_at("a/file/under"), far_at("other/g"), near_at("in"));
	run(task);
	expect(task->kind == FM_TASK_COPY && holds(far_at("other/g"), "G"), "a gone source first: the far one is copied");
	fm_task_free(task);

	/* A source that cannot be looked at for another reason: nothing is moved. */
	begin("drop-shut");
	mkdir(near_at("in"), 0755);
	mkdir(near_at("a/shut"), 0755);
	put(near_at("a/shut/x"), "X");
	put(near_at("a/f"), "F");
	chmod(near_at("a/shut"), 0);
	task = make_task(FM_TASK_DROP, near_at("a/shut/x"), near_at("a/f"), near_at("in"));
	run(task);
	chmod(near_at("a/shut"), 0755);
	expect(task->kind == FM_TASK_COPY, "an unknown source: a copy");
	expect(holds(near_at("a/f"), "F") && holds(near_at("a/shut/x"), "X"), "the sources stay");
	fm_task_free(task);

	/* A folder dropped on that cannot be looked at: a move still, which the plan fails. */
	begin("drop-nowhere");
	put(near_at("a/f"), "F");
	task = make_task(FM_TASK_DROP, near_at("a/f"), NULL, near_at("nowhere"));
	run(task);
	expect(task->kind == FM_TASK_MOVE && task->error_count != 0U, "no folder: a move that fails");
	expect(holds(near_at("a/f"), "F"), "the source stays");
	fm_task_free(task);
}

/* Has a folder of the case be a mount until the next case. */
static void
mount_on(
	const char *path)
{
	mkdir(path, 0755);
	snprintf(mounted, sizeof(mounted), "%s", path);
}

/* Tells whether a path is the mount or in it. */
static int
in_mount(
	const char *path)
{
	size_t length;

	length = strlen(mounted);
	return length != 0U && strncmp(path, mounted, length) == 0 && (path[length] == '\0' || path[length] == '/');
}

/*
 * A deletion never goes into what is mounted in a folder, nor empties a
 * mount asked for itself, whose folder stays with those above it.  What is
 * in a mount can still be deleted, and a link to one goes alone.
 */
static void
check_mount_deleted(void)
{
	struct fm_task *task;

	/* A mount two folders down. */
	begin("mount-deleted");
	mkdir(near_at("a/d"), 0755);
	mkdir(near_at("a/d/sub"), 0755);
	put(near_at("a/d/f"), "F");
	mount_on(near_at("a/d/sub/m"));
	put(near_at("a/d/sub/m/x"), "X");
	mkdir(near_at("a/d/sub/m/in"), 0755);
	put(near_at("a/d/sub/m/in/y"), "Y");
	task = make_task(FM_TASK_DELETE, near_at("a/d"), NULL, "");
	run(task);
	expect(holds(near_at("a/d/sub/m/x"), "X") && holds(near_at("a/d/sub/m/in/y"), "Y"), "delete: what is in the mount stays");
	expect(task->error_count == 1U && task->error == EBUSY, "delete: the mount is told once");
	expect(strcmp(task->error_path, near_at("a/d/sub/m")) == 0, "delete: by its path");
	expect(task->mount_count == 1U && task->error_mount != 0, "delete: as a mount");
	expect(!exists(near_at("a/d/f")), "delete: the rest goes");
	fm_task_free(task);

	/* The mount itself, with a file beside it. */
	put(near_at("a/other"), "O");
	task = make_task(FM_TASK_DELETE, near_at("a/d/sub/m"), near_at("a/other"), "");
	run(task);
	expect(holds(near_at("a/d/sub/m/x"), "X") && holds(near_at("a/d/sub/m/in/y"), "Y"), "delete: a mount asked for stays whole");
	expect(task->error_count == 1U && task->error == EBUSY, "delete: it is told");
	expect(task->mount_count == 1U && task->error_mount != 0, "delete: it is told as a mount");
	expect(!exists(near_at("a/other")), "delete: the other item goes");
	fm_task_free(task);

	/* A folder and a file in the mount, and a link to the mount. */
	expect(symlink(near_at("a/d/sub/m"), near_at("a/l")) == 0, "a link to the mount");
	task = make_task(FM_TASK_DELETE, near_at("a/d/sub/m/in"), near_at("a/l"), "");
	run(task);
	expect(task->error_count == 0U, "delete: no failure in a mount");
	expect(!exists(near_at("a/d/sub/m/in")) && !exists(near_at("a/l")), "delete: the folder and the link go");
	expect(holds(near_at("a/d/sub/m/x"), "X"), "delete: the rest of the mount stays");
	fm_task_free(task);
}

/* What a move or the trash copied out of a mount in a folder, or a mount itself, stays there too. */
static void
check_mount_moved(
	unsigned kind)
{
	struct fm_task *task;
	const char *into;

	begin("mount-moved");
	mkdir(far_at("dst/d"), 0755);
	put(far_at("dst/d/f"), "F");
	mount_on(far_at("dst/d/m"));
	put(far_at("dst/d/m/x"), "X");
	mkdir(far_at("dst/d/m/in"), 0755);
	put(far_at("dst/d/m/in/y"), "Y");
	into = kind == FM_TASK_TRASH ? near_at("home/.local/share/Trash") : near_at("a");
	task = make_task(kind, far_at("dst/d"), NULL, into);
	run(task);
	expect(holds(far_at("dst/d/m/x"), "X") && holds(far_at("dst/d/m/in/y"), "Y"), "move: what is in the mount stays");
	expect(task->error_count == 1U && task->error == EBUSY, "move: the mount is told");
	expect(strcmp(task->error_path, far_at("dst/d/m")) == 0, "move: by its path");
	expect(task->mount_count == 1U && task->error_mount != 0, "move: as a mount");
	expect(!exists(far_at("dst/d/f")), "move: the rest goes");
	survives("F");
	fm_task_free(task);

	/* The mount itself, then a folder in it, which moves whole. */
	into = kind == FM_TASK_TRASH ? near_at("home/.local/share/Trash") : near_at("a");
	task = make_task(kind, far_at("dst/d/m"), NULL, into);
	run(task);
	expect(holds(far_at("dst/d/m/x"), "X") && holds(far_at("dst/d/m/in/y"), "Y"), "move: a mount moved stays whole");
	expect(task->error_count == 1U && task->error == EBUSY, "move: it is told");
	fm_task_free(task);
	task = make_task(kind, far_at("dst/d/m/in"), NULL, into);
	run(task);
	expect(task->error_count == 0U && !exists(far_at("dst/d/m/in")), "move: a folder in a mount moves");
	survives("Y");
	fm_task_free(task);
}

/* A permanent replacement with a mount in the folder moved, or in the one replaced: the mount stays whole. */
static void
check_mount_replaced(
	int in_source)
{
	struct fm_task *task;

	begin_replace("mount-replaced");
	put_folders();
	if (in_source != 0) {
		mount_on(near_at("a/n/m"));
		put(near_at("a/n/m/s"), "S");
	} else {
		mount_on(far_at("dst/n/m"));
		put(far_at("dst/n/m/s"), "S");
	}

	task = replace_task(FM_TASK_MOVE, "a/n");
	run(task);
	expect(task->error_count >= 1U && task->error == EBUSY, "replace: the mount is told");
	expect(task->mount_count == 1U && task->error_mount != 0, "replace: as a mount");
	if (in_source != 0) {
		expect(holds(near_at("a/n/m/s"), "S") && holds(near_at("a/n/x"), "NEW"), "replace: the source stays whole");
		expect(holds(far_at("dst/n/p"), "OLD") && count_in(far_at("dst")) == 1, "replace: the old folder stays, no copy is left");
	} else {
		survives("S");
	}
	fm_task_free(task);
}

/* A move does not merge a mount away item by item; a drop, which copies it, still merges it. */
static void
check_mount_merged(void)
{
	struct fm_task *task;

	begin("mount-merged");
	mount_on(near_at("a/m"));
	put(near_at("a/m/x"), "X");
	mkdir(far_at("dst/m"), 0755);
	task = make_task(FM_TASK_MOVE, near_at("a/m"), NULL, far_at("dst"));
	expect(fm_task_can_merge(task, 0U) == 0, "merge: not a mount moved");
	fm_task_free(task);
	task = make_task(FM_TASK_DROP, near_at("a/m"), NULL, far_at("dst"));
	expect(fm_task_can_merge(task, 0U) != 0, "merge: a mount dropped");
	fm_task_free(task);
}

/*
 * A permanent replacement (no trash: HOME is empty) keeps, after every step,
 * the new content at the source or at the name, and the old one somewhere
 * until the new one has the name.  A copy has its file on the disk before the
 * old item is deleted.
 */
static void
check_replace_steps(
	unsigned kind)
{
	struct fm_task *task;
	int more;

	begin_replace("replace-steps");
	put(near_at("a/f"), "NEW");
	put(far_at("dst/f"), "OLD");
	task = replace_task(kind, "a/f");
	plan(task);
	file_syncs = 0;
	more = 1;
	while (more != 0) {
		/* The only removal of a copy is the old item's. */
		if (kind == FM_TASK_COPY && task->step_index < task->step_count &&
		    task->steps[task->step_index].kind == FM_STEP_UNLINK)
			expect(file_syncs > 0, "the copy is on the disk before the old item goes");
		more = fm_task_step(task, 0U);
		expect(holds(near_at("a/f"), "NEW") || holds(far_at("dst/f"), "NEW"), "the new content is at the source or the name");
		if (!holds(far_at("dst/f"), "NEW"))
			survives("OLD");
	}

	/* The whole of it. */
	expect(task->error_count == 0U && holds(far_at("dst/f"), "NEW"), "the new item has the name");
	expect(exists(near_at("a/f")) == (kind == FM_TASK_COPY), "a moved source goes, a copied one stays");
	expect(count_in(far_at("dst")) == 1, "nothing hidden is left");
	fm_task_free(task);
}

/*
 * A permanent replacement cancelled after each of its steps in turn: the
 * source stays as far as it was, and once the new item has the name the old
 * one is still deleted.
 */
static void
check_replace_cancelled(void)
{
	struct fm_task *task;
	unsigned at;
	unsigned step;
	int source;
	int more;

	/* Until the task ends before it is cancelled. */
	more = 1;
	for (at = 0U; more != 0 && at < 64U; at++) {
		begin_replace("replace-cancel");
		put(near_at("a/f"), "NEW");
		put(far_at("dst/f"), "OLD");
		put(far_at("dst/.f.12345678"), "PRE");
		task = replace_task(FM_TASK_MOVE, "a/f");
		plan(task);
		for (step = 0U; step < at && more != 0; step++)
			more = fm_task_step(task, 0U);
		source = exists(near_at("a/f"));
		fm_task_cancel(task);
		while (fm_task_step(task, 0U) != 0)
			continue;
		expect(more == 0 || task->state == FM_TASK_CANCELLED, "it ends cancelled");
		expect(exists(near_at("a/f")) == source, "a cancel removes no source");
		expect_replaced();
		fm_task_free(task);
	}

	expect(more == 0, "the task ends");
}

/* A folder over a folder, cancelled after each step: one whole folder is at the name and nothing is aside. */
static void
check_replace_cancelled_folder(void)
{
	struct fm_task *task;
	unsigned at;
	unsigned step;
	int source;
	int more;

	more = 1;
	for (at = 0U; more != 0 && at < 64U; at++) {
		begin_replace("replace-cancel-folder");
		put_folders();
		task = replace_task(FM_TASK_MOVE, "a/n");
		plan(task);
		for (step = 0U; step < at && more != 0; step++)
			more = fm_task_step(task, 0U);
		source = exists(near_at("a/n/x")) + 2 * exists(near_at("a/n/y"));
		fm_task_cancel(task);
		while (fm_task_step(task, 0U) != 0)
			continue;
		expect(exists(near_at("a/n/x")) + 2 * exists(near_at("a/n/y")) == source, "a cancel removes no source");
		expect(count_in(far_at("dst")) == 1, "no hidden name is left");
		if (holds(far_at("dst/n/x"), "NEW")) {
			expect(holds(far_at("dst/n/y"), "NEW") && count_in(far_at("dst/n")) == 2, "the new folder is whole");
		} else {
			expect(holds(far_at("dst/n/p"), "OLD") && holds(far_at("dst/n/sub/r"), "OLD") && count_in(far_at("dst/n")) == 3, "the old folder is whole");
			expect(source == 3, "with the source");
		}
		fm_task_free(task);
	}

	expect(more == 0, "the task ends");
}

/*
 * A stop asked while the old folder is being deleted, of a task carried out by
 * a job or by the caller: it returns at once, the deletion still ends, and the
 * source stays.
 */
static void
check_replace_stopped(
	int job)
{
	struct fm_work_pool *pool;
	struct fm_task *task;
	int error;

	begin_replace("replace-stop");
	put_folders();
	task = replace_task(FM_TASK_MOVE, "a/n");
	pool = NULL;
	hold_reached = 0;
	hold_released = 0;
	hold_armed = job;
	if (job != 0) {
		pool = fm_work_open();
		error = pool != NULL ? fm_task_begin(task, pool) : ENOMEM;
		expect(error == 0, "a job");
		pthread_mutex_lock(&hold_lock);
		while (hold_reached == 0)
			pthread_cond_wait(&hold_change, &hold_lock);
		pthread_mutex_unlock(&hold_lock);
		fm_task_stop(task);
		pthread_mutex_lock(&hold_lock);
		hold_released = 1;
		pthread_cond_broadcast(&hold_change);
		pthread_mutex_unlock(&hold_lock);
	} else {
		/* Until one of the old folder's two files is gone. */
		plan(task);
		while (fm_task_step(task, 0U) != 0 && !exists(far_at("dst/n/x")))
			continue;
		while (task->files_done < 3U && fm_task_step(task, 0U) != 0)
			continue;
		fm_task_stop(task);
		expect(task->state != FM_TASK_CANCELLED, "the stop does not wait for the deletion");
	}

	fm_task_wait(task);
	expect(task->state == FM_TASK_CANCELLED, "it ends cancelled");
	expect(count_in(far_at("dst")) == 1, "the old folder is deleted");
	expect(holds(far_at("dst/n/x"), "NEW") && holds(far_at("dst/n/y"), "NEW"), "the new folder has the name");
	expect(holds(near_at("a/n/x"), "NEW") && holds(near_at("a/n/y"), "NEW"), "the source stays");
	if (pool != NULL)
		fm_work_close(pool);
	fm_task_free(task);
}

/* A source folder a/n of two files and an old folder dst/n of two files and a folder. */
static void
put_folders(void)
{
	mkdir(near_at("a/n"), 0755);
	put(near_at("a/n/x"), "NEW");
	put(near_at("a/n/y"), "NEW");
	mkdir(far_at("dst/n"), 0755);
	put(far_at("dst/n/p"), "OLD");
	put(far_at("dst/n/q"), "OLD");
	mkdir(far_at("dst/n/sub"), 0755);
	put(far_at("dst/n/sub/r"), "OLD");
}

/*
 * A folder with something that cannot be copied (a pipe, found by the plan,
 * or a file that cannot be read, found by its copy) replaces nothing: the old
 * folder and the source stay whole and no part of the copy is left, also one
 * made read-only.
 */
static void
check_replace_unread(
	int locked)
{
	struct fm_task *task;

	begin_replace("replace-unread");
	mkdir(near_at("a/d"), 0755);
	put(near_at("a/d/x"), "NEW");
	mkdir(near_at("a/d/ro"), 0755);
	put(near_at("a/d/ro/g"), "INNER");
	chmod(near_at("a/d/ro"), 0555);
	expect(symlink("x", near_at("a/d/l")) == 0, "a link");
	if (locked != 0) {
		put(near_at("a/d/shut"), "SHUT");
		chmod(near_at("a/d/shut"), 0);
	} else {
		expect(mkfifo(near_at("a/d/pipe"), 0644) == 0, "a pipe");
	}

	mkdir(far_at("dst/d"), 0755);
	put(far_at("dst/d/x"), "OLD");
	put(far_at("dst/.d.12345678"), "PRE");
	task = replace_task(FM_TASK_MOVE, "a/d");
	run(task);
	expect(task->error_count >= 1U, "the failure is told");
	expect(holds(near_at("a/d/x"), "NEW") && holds(near_at("a/d/ro/g"), "INNER"), "the source stays whole");
	expect(exists(near_at("a/d/l")), "with its link");
	expect(holds(far_at("dst/d/x"), "OLD"), "the old folder stays");
	expect(holds(far_at("dst/.d.12345678"), "PRE"), "an older hidden file stays");
	expect(count_in(far_at("dst")) == 2, "nothing of the copy is left");
	chmod(near_at("a/d/ro"), 0755);
	if (locked != 0)
		chmod(near_at("a/d/shut"), 0644);
	fm_task_free(task);
}

/* What another put into the temporary folder stays when the copy is cleared away. */
static void
check_replace_foreign(void)
{
	struct fm_task *task;
	char staging[PATH_SIZE + 256];
	char foreign[PATH_SIZE + 512];

	begin_replace("replace-foreign");
	mkdir(near_at("a/d"), 0755);
	put(near_at("a/d/x"), "NEW");
	mkdir(far_at("dst/d"), 0755);
	put(far_at("dst/d/x"), "OLD");
	task = replace_task(FM_TASK_MOVE, "a/d");
	run_until_copied(task);
	expect(task->step_count != 0U && task->steps[0].kind == FM_STEP_MKDIR, "the copy makes a folder first");
	snprintf(staging, sizeof(staging), "%s", task->steps[0].target);
	snprintf(foreign, sizeof(foreign), "%s/other", staging);
	put(foreign, "FOREIGN");
	fm_task_cancel(task);
	expect(holds(far_at("dst/d/x"), "OLD") && holds(near_at("a/d/x"), "NEW"), "both folders stay");
	expect(holds(foreign, "FOREIGN") && count_in(staging) == 1, "only what another put there stays");
	expect(count_in(far_at("dst")) == 2, "in its folder");
	fm_task_free(task);
}

/*
 * A folder that cannot be written keeps the old item and the source: before
 * the swap (no sync succeeds) nothing changes, after it (one succeeds) the old
 * item stays aside.
 */
static void
check_replace_unsynced(
	int passes)
{
	struct fm_task *task;

	begin_replace("replace-unsynced");
	put(near_at("a/f"), "NEW");
	put(far_at("dst/f"), "OLD");
	task = replace_task(FM_TASK_MOVE, "a/f");
	folder_sync_error = EIO;
	folder_sync_passes = passes;
	run(task);
	folder_sync_error = 0;
	folder_sync_passes = 0;
	expect(task->error_count == 1U && task->error == EIO, "the failure is told");
	expect(holds(near_at("a/f"), "NEW"), "the source stays");
	if (passes == 0) {
		expect(holds(far_at("dst/f"), "OLD") && count_in(far_at("dst")) == 1, "the old item stays and no copy");
	} else {
		expect(holds(far_at("dst/f"), "NEW") && count_in(far_at("dst")) == 2, "the new item arrived");
		expect(count_aside(far_at("dst"), "OLD") == 1, "the old one is kept aside");
	}
	fm_task_free(task);
}

/* A source written after its copy stays; the copy has replaced the old item. */
static void
check_replace_changed(void)
{
	struct fm_task *task;

	begin_replace("replace-changed");
	put(near_at("a/f"), "NEW");
	put(far_at("dst/f"), "OLD");
	task = replace_task(FM_TASK_MOVE, "a/f");
	run_until_copied(task);
	append(near_at("a/f"), "MORE");
	run(task);
	expect(task->error_count == 1U && task->error_changed != 0, "the change is told");
	expect(task->mount_count == 0U && task->error_mount == 0, "not as a mount");
	expect(holds(near_at("a/f"), "NEWMORE"), "the source stays");
	expect(holds(far_at("dst/f"), "NEW") && count_in(far_at("dst")) == 1, "the copy replaced the old item");
	fm_task_free(task);
}

/* Each shape of source replaces each shape of item whole, and the source goes. */
static void
check_replace_whole(
	int folder_source,
	int folder_target)
{
	struct fm_task *task;

	begin_replace("replace-whole");
	if (folder_source != 0) {
		mkdir(near_at("a/n"), 0755);
		put(near_at("a/n/x"), "NEW");
	} else {
		put(near_at("a/n"), "NEW");
	}
	if (folder_target != 0) {
		mkdir(far_at("dst/n"), 0755);
		put(far_at("dst/n/y"), "OLD");
	} else {
		put(far_at("dst/n"), "OLD");
	}

	task = replace_task(FM_TASK_MOVE, "a/n");
	run(task);
	expect(task->error_count == 0U, "no failure");
	expect(!exists(near_at("a/n")), "the source goes");
	if (folder_source != 0)
		expect(holds(far_at("dst/n/x"), "NEW"), "the folder arrived");
	else
		expect(holds(far_at("dst/n"), "NEW"), "the file arrived");
	expect(count_in(far_at("dst")) == 1, "nothing hidden is left");
	fm_task_free(task);
}

/* Makes a case's directories and takes the trash away (HOME leads nowhere until the next case). */
static void
begin_replace(
	const char *name)
{
	begin(name);
	setenv("HOME", "", 1);
}

/* A move or copy into the far destination that replaces the item of its name for good. */
static struct fm_task *
replace_task(
	unsigned kind,
	const char *name)
{
	struct fm_task *task;

	task = make_task(kind, near_at(name), NULL, far_at("dst"));
	task->collisions[0] = FM_COLLISION_REPLACE_FOREVER;
	return task;
}

/*
 * What holds of a cancelled replacement of dst/f by a/f: the name has the old
 * item (the source whole) or the new one, nothing of the task is left under a
 * hidden name, and a hidden file from before stays.
 */
static void
expect_replaced(void)
{
	int placed;
	int kept;

	placed = holds(far_at("dst/f"), "NEW");
	kept = holds(far_at("dst/f"), "OLD");
	expect(placed || kept, "the name has the old item or the new one");
	expect(holds(far_at("dst/.f.12345678"), "PRE"), "an older hidden file stays");
	expect(count_in(far_at("dst")) == 2, "nothing of this task is left hidden");
	if (placed == 0)
		expect(holds(near_at("a/f"), "NEW"), "the source stays");
}

/* How many entries a folder holds, hidden ones too. */
static int
count_in(
	const char *folder)
{
	DIR *directory;
	struct dirent *entry;
	int count;

	directory = opendir(folder);
	if (directory == NULL)
		return -1;
	count = 0;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0)
			count++;
	}

	closedir(directory);
	return count;
}

/* How many hidden files of a folder hold the content (the old item a swap moved aside). */
static int
count_aside(
	const char *folder,
	const char *content)
{
	DIR *directory;
	struct dirent *entry;
	char path[PATH_SIZE + 512];
	int count;

	directory = opendir(folder);
	if (directory == NULL)
		return 0;
	count = 0;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		if (entry->d_name[0] != '.' || strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
			continue;
		snprintf(path, sizeof(path), "%s/%s", folder, entry->d_name);
		if (holds(path, content))
			count++;
	}

	closedir(directory);
	return count;
}

/* What cannot be copied stays, with the folders above it; the rest moves. */
static void
check_fifo(void)
{
	struct fm_task *task;

	begin("fifo");
	mkdir(near_at("a/d"), 0755);
	mkdir(near_at("a/d/sub"), 0755);
	put(near_at("a/d/f"), "F");
	put(near_at("a/d/sub/g"), "G");
	expect(mkfifo(near_at("a/d/pipe"), 0644) == 0, "a pipe");
	task = make_task(FM_TASK_MOVE, near_at("a/d"), NULL, far_at("dst"));
	run(task);
	expect(task->error_count == 1U && task->error == ENOTSUP, "the pipe is told");
	expect(exists(near_at("a/d/pipe")) && exists(near_at("a/d")), "the pipe and its folder stay");
	expect(!exists(near_at("a/d/f")) && !exists(near_at("a/d/sub")), "what was copied goes");
	survives("F");
	survives("G");
	fm_task_free(task);
}

/* A file written after its copy stays. */
static void
check_appended(void)
{
	struct fm_task *task;

	begin("appended");
	mkdir(near_at("a/d"), 0755);
	put(near_at("a/d/f"), "abc");
	task = make_task(FM_TASK_MOVE, near_at("a/d"), NULL, far_at("dst"));
	run_until_copied(task);
	append(near_at("a/d/f"), "def");
	run(task);
	expect(task->error_count == 1U && task->error_changed != 0, "the change is told");
	expect(task->mount_count == 0U && task->error_mount == 0, "not as a mount");
	expect(holds(near_at("a/d/f"), "abcdef"), "the file stays with what was written");
	expect(holds(far_at("dst/d/f"), "abc"), "the copy is there");
	fm_task_free(task);
}

/* A file that appears in a folder after its copy stays. */
static void
check_appeared(void)
{
	struct fm_task *task;

	begin("appeared");
	mkdir(near_at("a/d"), 0755);
	put(near_at("a/d/f"), "F");
	task = make_task(FM_TASK_MOVE, near_at("a/d"), NULL, far_at("dst"));
	run_until_copied(task);
	put(near_at("a/d/new"), "N");
	run(task);
	expect(task->error_count == 1U && task->error == ENOTEMPTY, "the folder left is told");
	expect(holds(near_at("a/d/new"), "N"), "the new file stays");
	survives("F");
	fm_task_free(task);
}

/* A copy that fails leaves its source. */
static void
check_target_taken(void)
{
	struct fm_task *task;

	begin("target-taken");
	put(near_at("a/f"), "F");
	task = make_task(FM_TASK_MOVE, near_at("a/f"), NULL, far_at("dst"));
	plan(task);
	put(far_at("dst/f"), "late");
	run(task);
	expect(task->error_count == 1U, "the copy fails");
	expect(holds(near_at("a/f"), "F") && holds(far_at("dst/f"), "late"), "both stay");
	fm_task_free(task);
}

/* A folder that cannot be listed stays. */
static void
check_locked(void)
{
	struct fm_task *task;

	begin("locked");
	mkdir(near_at("a/d"), 0755);
	mkdir(near_at("a/d/shut"), 0755);
	put(near_at("a/d/shut/s"), "S");
	put(near_at("a/d/f"), "F");
	chmod(near_at("a/d/shut"), 0);
	task = make_task(FM_TASK_MOVE, near_at("a/d"), NULL, far_at("dst"));
	run(task);
	chmod(near_at("a/d/shut"), 0755);
	expect(task->error_count >= 1U, "the folder is told");
	expect(holds(near_at("a/d/shut/s"), "S"), "it stays");
	survives("F");
	fm_task_free(task);
}

/* A put back across file systems removes its record last. */
static void
check_restore(void)
{
	struct fm_task *task;

	begin("restore");
	mkdir(far_at("dst/d"), 0755);
	put(far_at("dst/d/f"), "F");
	task = make_task(FM_TASK_TRASH, far_at("dst/d"), NULL, near_at("home/.local/share/Trash"));
	run(task);
	expect(task->error_count == 0U && !exists(far_at("dst/d")), "it goes to the trash");
	fm_task_free(task);
	task = make_task(FM_TASK_RESTORE, near_at("home/.local/share/Trash/files/d"), NULL, near_at("home/.local/share/Trash"));
	plan(task);
	expect(task->step_count != 0U && task->steps[task->step_count - 1U].kind == FM_STEP_UNTRASHINFO, "the record goes last");
	run(task);
	expect(task->error_count == 0U && holds(far_at("dst/d/f"), "F"), "it is back");
	expect(!exists(near_at("home/.local/share/Trash/info/d.trashinfo")), "the record goes");
	fm_task_free(task);
}

/* A put back that fails keeps the item and its record in the trash. */
static void
check_restore_fails(void)
{
	struct fm_task *task;

	begin("restore-fails");
	mkdir(far_at("dst/d"), 0755);
	put(far_at("dst/d/f"), "F");
	task = make_task(FM_TASK_TRASH, far_at("dst/d"), NULL, near_at("home/.local/share/Trash"));
	run(task);
	fm_task_free(task);
	task = make_task(FM_TASK_RESTORE, near_at("home/.local/share/Trash/files/d"), NULL, near_at("home/.local/share/Trash"));
	plan(task);
	chmod(far_at("dst"), 0500);
	run(task);
	chmod(far_at("dst"), 0755);
	expect(task->error_count >= 1U, "it fails");
	expect(exists(near_at("home/.local/share/Trash/info/d.trashinfo")), "the record stays");
	expect(holds(near_at("home/.local/share/Trash/files/d/f"), "F"), "the item stays");
	fm_task_free(task);
}

/* A folder trashed across file systems with something that cannot be copied keeps a record of what went. */
static void
check_trash_with_pipe(void)
{
	struct fm_task *task;

	begin("trash-with-pipe");
	mkdir(far_at("dst/d"), 0755);
	put(far_at("dst/d/f"), "F");
	expect(mkfifo(far_at("dst/d/pipe"), 0644) == 0, "a pipe");
	task = make_task(FM_TASK_TRASH, far_at("dst/d"), NULL, near_at("home/.local/share/Trash"));
	run(task);
	expect(task->error_count == 1U && exists(far_at("dst/d/pipe")), "the pipe stays");
	expect(holds(near_at("home/.local/share/Trash/files/d/f"), "F"), "the file is in the trash");
	expect(exists(near_at("home/.local/share/Trash/info/d.trashinfo")), "with a record");
	fm_task_free(task);
}

/* Two folders of one name moved or trashed across file systems at once keep both. */
static void
check_two_of_a_name(
	unsigned kind)
{
	struct fm_task *task;
	const char *destination;

	begin("two-of-a-name");
	mkdir(far_at("dst/x"), 0755);
	mkdir(far_at("other"), 0755);
	mkdir(far_at("other/x"), 0755);
	put(far_at("dst/x/f"), "first");
	put(far_at("other/x/f"), "second");
	destination = near_at("a");
	if (kind == FM_TASK_TRASH)
		destination = near_at("home/.local/share/Trash");
	task = make_task(kind, far_at("dst/x"), far_at("other/x"), destination);
	run(task);
	survives("first");
	survives("second");
	fm_task_free(task);
}

/* The folders copied into are written while the source is still there. */
static void
check_folder_synced(void)
{
	struct fm_task *task;

	begin("synced");
	mkdir(near_at("a/d"), 0755);
	mkdir(near_at("a/d/sub"), 0755);
	put(near_at("a/d/sub/g"), "G");
	watched = near_at("a/d/sub/g");
	synced_first = 0;
	task = make_task(FM_TASK_MOVE, near_at("a/d"), NULL, far_at("dst"));
	run(task);
	watched = NULL;

	/* The destination, the folder and the folder within it. */
	expect(task->error_count == 0U && synced_first == 3, "the folders are written first");
	expect(!exists(near_at("a/d")), "the source goes");
	fm_task_free(task);
}

/*
 * A folder that cannot be written keeps the source whole; a file system
 * with no sync of folders does not.
 */
static void
check_folder_unsynced(
	int error)
{
	struct fm_task *task;
	int fails;

	begin("unsynced");
	mkdir(near_at("a/d"), 0755);
	put(near_at("a/d/f"), "F");
	put(near_at("a/d/h"), "H");
	folder_sync_error = error;
	task = make_task(FM_TASK_MOVE, near_at("a/d"), NULL, far_at("dst"));
	run(task);
	folder_sync_error = 0;

	/* EINVAL says there is nothing to write. */
	fails = error != EINVAL;
	if (fails != 0) {
		expect(task->error_count == 1U && task->error == error, "the failure is told");
		expect(holds(near_at("a/d/f"), "F") && holds(near_at("a/d/h"), "H"), "the source stays whole");
		expect(fm_task_done(task, 0U) == 0, "the source is not done");
	} else {
		expect(task->error_count == 0U, "no failure");
		expect(!exists(near_at("a/d")), "the source goes");
	}

	/* The copy is there either way. */
	expect(holds(far_at("dst/d/f"), "F") && holds(far_at("dst/d/h"), "H"), "the copy is there");
	fm_task_free(task);
}

/* What cannot reach the trash leaves no record of itself there. */
static void
check_empty_record(void)
{
	struct fm_task *task;

	begin("empty-record");
	put(far_at("dst/f"), "F");
	task = make_task(FM_TASK_TRASH, far_at("dst/f"), NULL, near_at("home/.local/share/Trash"));
	plan(task);
	expect(rename(far_at("dst/f"), far_at("dst/g")) == 0, "the file goes before its copy");
	run(task);
	expect(task->error_count == 1U, "it is told");
	expect(holds(far_at("dst/g"), "F"), "the file is where it went");
	expect(task->step_count != 0U && task->steps[0].kind == FM_STEP_TRASHINFO && task->steps[0].done != 0, "a record was written");
	expect(!exists(task->steps[0].target), "the record goes");
	fm_task_free(task);
}

/* Cross-FS copy and move preserve folder modes (0555, 0700, 0750) and mtime/atime, without altering merged destination folders. */
static void
check_folder_attrs(void)
{
	struct fm_task *task;
	struct timespec times[2];
	struct stat status;
	size_t added;
	int result;

	/* Cross-FS copy preserves 0555 (even with a child file), 0700, and 0750 modes and timestamps. */
	begin("folder-attrs-copy");
	mkdir(near_at("a/tree"), 0755);
	mkdir(near_at("a/tree/priv"), 0755);
	mkdir(near_at("a/tree/ro"), 0755);
	put(near_at("a/tree/ro/f"), "inside-ro");
	put(near_at("a/tree/priv/g"), "inside-priv");

	times[0].tv_sec = 1680000200;
	times[0].tv_nsec = 0;
	times[1].tv_sec = 1680000100;
	times[1].tv_nsec = 0;
	utimensat(AT_FDCWD, near_at("a/tree/ro"), times, 0);
	chmod(near_at("a/tree/ro"), 0555);

	times[0].tv_sec = 1690000200;
	times[0].tv_nsec = 0;
	times[1].tv_sec = 1690000100;
	times[1].tv_nsec = 0;
	utimensat(AT_FDCWD, near_at("a/tree/priv"), times, 0);
	chmod(near_at("a/tree/priv"), 0700);

	times[0].tv_sec = 1700000200;
	times[0].tv_nsec = 0;
	times[1].tv_sec = 1700000100;
	times[1].tv_nsec = 0;
	utimensat(AT_FDCWD, near_at("a/tree"), times, 0);
	chmod(near_at("a/tree"), 0750);

	task = make_task(FM_TASK_COPY, near_at("a/tree"), NULL, far_at("dst"));
	run(task);
	expect(task->error_count == 0U, "folder tree copy succeeded");
	result = lstat(far_at("dst/tree"), &status);
	expect(result == 0 && (status.st_mode & 07777) == 0750 && status.st_mtime == 1700000100 && status.st_atime == 1700000200, "copy tree mode 0750 and times preserved");
	result = lstat(far_at("dst/tree/priv"), &status);
	expect(result == 0 && (status.st_mode & 07777) == 0700 && status.st_mtime == 1690000100 && status.st_atime == 1690000200, "copy priv mode 0700 and times preserved");
	result = lstat(far_at("dst/tree/ro"), &status);
	expect(result == 0 && (status.st_mode & 07777) == 0555 && status.st_mtime == 1680000100 && status.st_atime == 1680000200, "copy ro mode 0555 and times preserved");
	expect(holds(far_at("dst/tree/ro/f"), "inside-ro") && holds(far_at("dst/tree/priv/g"), "inside-priv"), "copy files inside arrived");
	chmod(near_at("a/tree/ro"), 0755);
	chmod(far_at("dst/tree/ro"), 0755);
	fm_task_free(task);

	/* Cross-FS move preserves 0555, 0700, and 0750 modes and timestamps before removing source. */
	begin("folder-attrs-move");
	mkdir(near_at("a/tree"), 0755);
	mkdir(near_at("a/tree/priv"), 0755);
	mkdir(near_at("a/tree/ro"), 0755);
	put(near_at("a/tree/priv/g"), "inside-priv");

	times[0].tv_sec = 1680000200;
	times[0].tv_nsec = 0;
	times[1].tv_sec = 1680000100;
	times[1].tv_nsec = 0;
	utimensat(AT_FDCWD, near_at("a/tree/ro"), times, 0);
	chmod(near_at("a/tree/ro"), 0555);

	times[0].tv_sec = 1690000200;
	times[0].tv_nsec = 0;
	times[1].tv_sec = 1690000100;
	times[1].tv_nsec = 0;
	utimensat(AT_FDCWD, near_at("a/tree/priv"), times, 0);
	chmod(near_at("a/tree/priv"), 0700);

	times[0].tv_sec = 1700000200;
	times[0].tv_nsec = 0;
	times[1].tv_sec = 1700000100;
	times[1].tv_nsec = 0;
	utimensat(AT_FDCWD, near_at("a/tree"), times, 0);
	chmod(near_at("a/tree"), 0750);

	task = make_task(FM_TASK_MOVE, near_at("a/tree"), NULL, far_at("dst"));
	run(task);
	expect(task->error_count == 0U, "folder tree move succeeded");
	expect(!exists(near_at("a/tree")), "source folder tree removed");
	result = lstat(far_at("dst/tree"), &status);
	expect(result == 0 && (status.st_mode & 07777) == 0750 && status.st_mtime == 1700000100 && status.st_atime == 1700000200, "move tree mode 0750 and times preserved");
	result = lstat(far_at("dst/tree/priv"), &status);
	expect(result == 0 && (status.st_mode & 07777) == 0700 && status.st_mtime == 1690000100 && status.st_atime == 1690000200, "move priv mode 0700 and times preserved");
	result = lstat(far_at("dst/tree/ro"), &status);
	expect(result == 0 && (status.st_mode & 07777) == 0555 && status.st_mtime == 1680000100 && status.st_atime == 1680000200, "move ro mode 0555 and times preserved");
	expect(holds(far_at("dst/tree/priv/g"), "inside-priv"), "move files inside arrived");
	chmod(far_at("dst/tree/ro"), 0755);
	fm_task_free(task);

	/* Merging into an existing folder does not overwrite that existing folder's mode or mtime. */
	begin("folder-attrs-merge");
	mkdir(near_at("a/mbox"), 0755);
	put(near_at("a/mbox/same.txt"), "new");
	times[0].tv_sec = 1650000200;
	times[0].tv_nsec = 0;
	times[1].tv_sec = 1650000100;
	times[1].tv_nsec = 0;
	utimensat(AT_FDCWD, near_at("a/mbox"), times, 0);
	chmod(near_at("a/mbox"), 0700);

	mkdir(far_at("dst/mbox"), 0755);
	put(far_at("dst/mbox/same.txt"), "old");
	times[0].tv_sec = 1710000200;
	times[0].tv_nsec = 0;
	times[1].tv_sec = 1710000100;
	times[1].tv_nsec = 0;
	utimensat(AT_FDCWD, far_at("dst/mbox"), times, 0);
	chmod(far_at("dst/mbox"), 0755);

	task = make_task(FM_TASK_MOVE, near_at("a/mbox"), NULL, far_at("dst"));
	expect(fm_task_merge(task, 0U, &added) == 0, "merged into existing folder");
	task->collisions[0] = FM_COLLISION_SKIP;
	run(task);
	expect(task->error_count == 0U, "merge move succeeded");
	result = lstat(far_at("dst/mbox"), &status);
	expect(result == 0 && (status.st_mode & 07777) == 0755 && status.st_mtime == 1710000100, "merged destination folder kept its mode and mtime");
	fm_task_free(task);
}

/* A large file is put on the disk as it is copied; a failure of that keeps the source. */
static void
check_large(
	int error)
{
	struct fm_task *task;
	struct stat status;
	FILE *file;
	char block[4096];
	int index;
	int result;

	/* A file of a little more than twice the sync's step. */
	begin("large");
	memset(block, 'L', sizeof(block));
	file = fopen(near_at("a/big"), "w");
	if (file == NULL) {
		printf("FAIL cannot write a large file\n");
		exit(1);
	}

	/* 40 MB of it. */
	for (index = 0; index < 10240; index++)
		fwrite(block, 1U, sizeof(block), file);
	fclose(file);

	/* The move. */
	data_syncs = 0;
	data_sync_error = error;
	task = make_task(FM_TASK_MOVE, near_at("a/big"), NULL, far_at("dst"));
	run(task);
	data_sync_error = 0;

	/* Synced twice on the way, or stopped at the first. */
	if (error == 0) {
		expect(task->error_count == 0U && data_syncs == 2, "it is synced on the way");
		expect(!exists(near_at("a/big")), "the source goes");
		result = stat(far_at("dst/big"), &status);
		expect(result == 0 && status.st_size == 40 * 1024 * 1024, "the copy is whole");
	} else {
		expect(task->error_count == 1U && task->error == EIO && data_syncs == 1, "the failure is told");
		expect(exists(near_at("a/big")) && !exists(far_at("dst/big")), "the source stays, the part goes");
	}
	fm_task_free(task);
}

/* Makes a new directory for a case on each side, with HOME on the near one. */
static void
begin(
	const char *name)
{
	char pattern[PATH_SIZE + 64];
	const char *made;

	/* The near directory. */
	snprintf(pattern, sizeof(pattern), "%s/%s-XXXXXX", near_folder, name);
	made = mkdtemp(pattern);
	if (made == NULL) {
		printf("FAIL cannot make %s\n", pattern);
		exit(1);
	}

	snprintf(near_root, sizeof(near_root), "%s", made);

	/* The far directory. */
	snprintf(pattern, sizeof(pattern), "%s/%s-XXXXXX", far_folder, name);
	made = mkdtemp(pattern);
	if (made == NULL) {
		printf("FAIL cannot make %s\n", pattern);
		exit(1);
	}

	snprintf(far_root, sizeof(far_root), "%s", made);

	/* The folders every case may use, and HOME for the trash. */
	mkdir(near_at("home"), 0755);
	mkdir(near_at("a"), 0755);
	mkdir(far_at("dst"), 0755);
	setenv("HOME", near_at("home"), 1);
	mounted[0] = '\0';
}

/* The path of a name on the near side (a few stay valid at once). */
static const char *
near_at(
	const char *name)
{
	static char paths[8][PATH_SIZE + 256];
	static unsigned next;
	char *path;

	path = paths[next];
	next = (next + 1U) % 8U;
	snprintf(path, sizeof(paths[0]), "%s/%s", near_root, name);
	return path;
}

/* The path of a name on the far side (a few stay valid at once). */
static const char *
far_at(
	const char *name)
{
	static char paths[8][PATH_SIZE + 256];
	static unsigned next;
	char *path;

	path = paths[next];
	next = (next + 1U) % 8U;
	snprintf(path, sizeof(paths[0]), "%s/%s", far_root, name);
	return path;
}

/* Writes a file with the content given. */
static void
put(
	const char *path,
	const char *content)
{
	FILE *file;

	/* The file, written whole. */
	file = fopen(path, "w");
	if (file == NULL) {
		printf("FAIL cannot write %s\n", path);
		exit(1);
	}

	/* The content goes in it. */
	fputs(content, file);
	fclose(file);
}

/* Adds to the end of a file. */
static void
append(
	const char *path,
	const char *content)
{
	FILE *file;

	/* The file, written at its end. */
	file = fopen(path, "a");
	if (file == NULL) {
		printf("FAIL cannot append %s\n", path);
		exit(1);
	}

	/* The content goes after what is there. */
	fputs(content, file);
	fclose(file);
}

/* Counts a check that did not hold. */
static void
expect(
	int condition,
	const char *what)
{
	/* A check that held says nothing. */
	if (condition != 0)
		return;

	/* Told with the case's directory. */
	printf("not held in %s: %s\n", near_root, what);
	failures++;
}

/* A content must still be in some file of the case, on either side. */
static void
survives(
	const char *content)
{
	char what[64];
	int found;

	found = find_content(near_root, content);
	if (found == 0)
		found = find_content(far_root, content);
	snprintf(what, sizeof(what), "content %s survives", content);
	expect(found, what);
}

/* Tells whether some file below a folder holds exactly the content. */
static int
find_content(
	const char *folder,
	const char *content)
{
	DIR *directory;
	struct dirent *entry;
	struct stat status;
	char path[PATH_SIZE + 512];
	int found;

	/* The folder's entries, files read and folders walked. */
	directory = opendir(folder);
	if (directory == NULL)
		return 0;
	found = 0;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL || found != 0)
			break;
		if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
			continue;
		snprintf(path, sizeof(path), "%s/%s", folder, entry->d_name);
		if (lstat(path, &status) != 0)
			continue;
		if (S_ISDIR(status.st_mode))
			found = find_content(path, content);
		else if (S_ISREG(status.st_mode))
			found = holds(path, content);
	}

	/* Reports whether it was found. */
	closedir(directory);
	return found;
}

/* Tells whether a file holds exactly the content. */
static int
holds(
	const char *path,
	const char *content)
{
	char buffer[64];
	FILE *file;
	size_t length;

	/* The file's bytes, compared whole. */
	file = fopen(path, "r");
	if (file == NULL)
		return 0;
	length = fread(buffer, 1U, sizeof(buffer), file);
	fclose(file);
	if (length != strlen(content) || memcmp(buffer, content, length) != 0)
		return 0;

	/* It does. */
	return 1;
}

/* Tells whether anything is at a path. */
static int
exists(
	const char *path)
{
	struct stat status;

	/* A link counts too. */
	if (lstat(path, &status) != 0)
		return 0;

	/* Something is there. */
	return 1;
}

/* Makes a task over one or two sources into a destination. */
static struct fm_task *
make_task(
	unsigned kind,
	const char *first,
	const char *second,
	const char *destination)
{
	struct fm_task *task;
	char *sources[2];
	size_t count;

	/* The sources' paths. */
	sources[0] = (char *)first;
	count = 1U;
	if (second != NULL) {
		sources[1] = (char *)second;
		count = 2U;
	}

	/* The task. */
	task = fm_task_new(kind, sources, count, destination);
	if (task == NULL) {
		printf("FAIL no task\n");
		exit(1);
	}

	/* Succeeded. */
	return task;
}

/* Plans a task and stops before its first step is carried out. */
static void
plan(
	struct fm_task *task)
{
	/* One planning move at a time, until everything is planned. */
	while (task->state == FM_TASK_PLANNING) {
		if (task->source_index >= task->source_count && task->walk_count == 0U && task->record == NULL)
			break;
		fm_task_step(task, 0U);
	}
}

/* Carries steps out until a file has been copied, before any removal. */
static void
run_until_copied(
	struct fm_task *task)
{
	size_t index;

	/* The plan first, then one slice at a time. */
	plan(task);
	for (;;) {
		for (index = 0; index < task->step_count; index++) {
			if (task->steps[index].kind == FM_STEP_COPY && task->steps[index].done != 0)
				return;
		}

		/* The next slice. */
		if (fm_task_step(task, 0U) == 0)
			break;
	}
}

/* Carries a task out to its end. */
static void
run(
	struct fm_task *task)
{
	while (fm_task_step(task, 1000U) != 0)
		continue;
}
