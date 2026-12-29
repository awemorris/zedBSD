/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check for undoing partially-failed cross-device moves and trashes
 * (actions.c, undo.c, task.c, trash.c, mounts.c, clip.c unchanged).
 *
 * All files are created strictly inside a new directory under argv[1], which
 * must be an absolute path resolving below this tree's build/tmp.  HOME and
 * XDG_DATA_HOME are set inside each case's directory.  A linker wrap on stat,
 * rename and renameat2 simulates a second file system boundary between the
 * source tree and the destination / trash trees without leaving build/tmp.
 */

#include "userland/desktop/files/files.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PATH_SIZE 4096

/* The number of failed checks, and the validated directory for this run. */
static int failures;
static char base_folder[PATH_SIZE];

/* The current case's directory, window state, and last status message. */
static char root[PATH_SIZE];
static struct fm_app *app;
static struct fm_tab tab;
static char message[8192];

/* Prefixes treated as a second file system for cross-device move/undo checks. */
static char xfs_prefix_a[PATH_SIZE + 16];
static char xfs_prefix_b[PATH_SIZE + 16];

extern int __real_stat(const char *path, struct stat *status);
extern int __real_lstat(const char *path, struct stat *status);
extern int __real_fstat(int fd, struct stat *status);
extern int __real_rename(const char *old_path, const char *new_path);
#ifdef RENAME_NOREPLACE
extern int __real_renameat2(int olddirfd, const char *old_path, int newdirfd, const char *new_path, unsigned int flags);
#endif

static int on_second_fs(const char *path);
static int validate_base(const char *arg, char *out, size_t size);
static void begin(const char *name);
static void finish(void);
static const char *at(const char *name);
static void put(const char *name, const char *content);
static int exists(const char *path);
static int holds(const char *rel, const char *content);
static int holds_path(const char *path, const char *content);
static void expect(int condition, const char *what);
static void check_nested_one_fails(void);
static void check_symlink_moved(void);
static void check_edited_after_move(void);
static void check_collision_at_undo(void);
static void check_replace_partial_move(void);
static void check_trash_partial_fail(void);
static void check_over_eight_items(void);
static void check_undo_midway_fail(void);
static void check_sibling_folders_and_prefix_names(void);
static void check_undo_removes_empty_folders(void);
static void check_undo_keeps_nonempty_folder(void);

/* Reports whether path lies under one of the simulated second-FS prefixes. */
static int
on_second_fs(
	const char *path)
{
	size_t length;

	if (path == NULL)
		return 0;

	if (xfs_prefix_a[0] != '\0') {
		length = strlen(xfs_prefix_a);
		if (strncmp(path, xfs_prefix_a, length) == 0 &&
		    (path[length] == '\0' || path[length] == '/'))
			return 1;
	}

	if (xfs_prefix_b[0] != '\0') {
		length = strlen(xfs_prefix_b);
		if (strncmp(path, xfs_prefix_b, length) == 0 &&
		    (path[length] == '\0' || path[length] == '/'))
			return 1;
	}

	return 0;
}

/* Gives paths on the simulated second file system a distinct st_dev. */
int
__wrap_stat(
	const char *path,
	struct stat *status)
{
	int result;

	result = __real_stat(path, status);
	if (result == 0 && on_second_fs(path) != 0)
		status->st_dev ^= (dev_t)0x10000U;

	return result;
}

/* Gives lstat on the simulated second file system the same distinct st_dev. */
int
__wrap_lstat(
	const char *path,
	struct stat *status)
{
	int result;

	result = __real_lstat(path, status);
	if (result == 0 && on_second_fs(path) != 0)
		status->st_dev ^= (dev_t)0x10000U;

	return result;
}

/* Gives fstat on an open descriptor on the simulated second file system the same distinct st_dev. */
int
__wrap_fstat(
	int fd,
	struct stat *status)
{
	char link_path[64];
	char resolved[PATH_SIZE];
	ssize_t length;
	int result;

	result = __real_fstat(fd, status);
	if (result == 0) {
		snprintf(link_path, sizeof(link_path), "/proc/self/fd/%d", fd);
		length = readlink(link_path, resolved, sizeof(resolved) - 1U);
		if (length > 0) {
			resolved[length] = '\0';
			if (on_second_fs(resolved) != 0)
				status->st_dev ^= (dev_t)0x10000U;
		}
	}

	return result;
}

/* Reports EXDEV when renaming across the simulated file system boundary. */
int
__wrap_rename(
	const char *old_path,
	const char *new_path)
{
	if (on_second_fs(old_path) != on_second_fs(new_path)) {
		errno = EXDEV;
		return -1;
	}

	return __real_rename(old_path, new_path);
}

#ifdef RENAME_NOREPLACE
/* Reports EXDEV when renameat2 crosses the simulated file system boundary. */
int
__wrap_renameat2(
	int olddirfd,
	const char *old_path,
	int newdirfd,
	const char *new_path,
	unsigned int flags)
{
	if (on_second_fs(old_path) != on_second_fs(new_path)) {
		errno = EXDEV;
		return -1;
	}

	return __real_renameat2(olddirfd, old_path, newdirfd, new_path, flags);
}
#endif

/* Window and log stubs. */
void
fm_log(
	const char *format,
	...)
{
	(void)format;
}

void
fm_ui_message(
	struct fm_app *window,
	const char *text)
{
	(void)window;
	snprintf(message, sizeof(message), "%s", text);
}

void
fm_ui_message_typed(
	struct fm_app *window,
	const char *before,
	const char *typed,
	const char *after)
{
	(void)window;
	snprintf(message, sizeof(message), "%s%s%s", before, typed, after);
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

/*
 * Validates the run directory and executes every partial-move undo check.
 */
int
main(
	int argc,
	char **argv)
{
	int valid;

	if (argc != 2) {
		printf("FAIL (missing build dir)\n");
		return 2;
	}

	valid = validate_base(argv[1], base_folder, sizeof(base_folder));
	if (valid == 0)
		return 2;

	if (geteuid() == 0) {
		printf("SKIPPED (running as root: chmod 0000 does not block reads)\n");
		return 0;
	}

	check_nested_one_fails();
	check_symlink_moved();
	check_edited_after_move();
	check_collision_at_undo();
	check_replace_partial_move();
	check_trash_partial_fail();
	check_over_eight_items();
	check_undo_midway_fail();
	check_sibling_folders_and_prefix_names();
	check_undo_removes_empty_folders();
	check_undo_keeps_nonempty_folder();

	if (app != NULL) {
		fm_actions_release(app);
		free(app);
		app = NULL;
	}

	if (failures != 0) {
		printf("FAIL %d\n", failures);
		return 1;
	}

	printf("PASS\n");
	return 0;
}

/* Refuses empty, relative, or symlink-escaped run directories before anything is touched. */
static int
validate_base(
	const char *arg,
	char *out,
	size_t size)
{
	char *tree_tmp;
	char *resolved;
	size_t prefix_len;
	int differs;

	if (arg == NULL || arg[0] == '\0') {
		printf("FAIL (empty build dir)\n");
		return 0;
	}

	if (arg[0] != '/') {
		printf("FAIL (build dir is not absolute: %s)\n", arg);
		return 0;
	}

	tree_tmp = realpath("build/tmp", NULL);
	if (tree_tmp == NULL) {
		printf("FAIL (cannot resolve build/tmp)\n");
		return 0;
	}

	resolved = realpath(arg, NULL);
	if (resolved == NULL) {
		printf("FAIL (cannot resolve build dir: %s)\n", arg);
		free(tree_tmp);
		return 0;
	}

	prefix_len = strlen(tree_tmp);
	differs = strncmp(resolved, tree_tmp, prefix_len);
	if (differs != 0 || resolved[prefix_len] != '/' || resolved[prefix_len + 1U] == '\0') {
		printf("FAIL (%s is not below %s)\n", resolved, tree_tmp);
		free(resolved);
		free(tree_tmp);
		return 0;
	}

	snprintf(out, size, "%s", resolved);
	free(resolved);
	free(tree_tmp);
	return 1;
}

/* Starts a fresh isolated case directory with HOME and XDG_DATA_HOME inside it. */
static void
begin(
	const char *name)
{
	char pattern[PATH_SIZE + 64];
	const char *made;

	xfs_prefix_a[0] = '\0';
	xfs_prefix_b[0] = '\0';

	snprintf(pattern, sizeof(pattern), "%s/%s-XXXXXX", base_folder, name);
	made = mkdtemp(pattern);
	if (made == NULL) {
		printf("FAIL cannot make %s\n", pattern);
		exit(1);
	}

	snprintf(root, sizeof(root), "%s", made);
	mkdir(at("home"), 0755);
	mkdir(at("xdg"), 0755);
	mkdir(at("src"), 0755);
	mkdir(at("dst"), 0755);
	setenv("HOME", at("home"), 1);
	setenv("XDG_DATA_HOME", at("xdg"), 1);

	/* Simulates dst/ on a second file system; xdg/ stays on the primary FS. */
	snprintf(xfs_prefix_a, sizeof(xfs_prefix_a), "%s/dst", root);
	xfs_prefix_b[0] = '\0';

	if (app != NULL) {
		fm_actions_release(app);
		free(app);
	}

	app = calloc(1U, sizeof(*app));
	if (app == NULL) {
		printf("FAIL no memory\n");
		exit(1);
	}

	message[0] = '\0';
}

/* Runs all queued tasks to completion. */
static void
finish(void)
{
	while (app->task_count != 0)
		fm_actions_tick(app);
}

/* Builds a path relative to the current case directory. */
static const char *
at(
	const char *name)
{
	static char paths[8][PATH_SIZE + 256];
	static unsigned next;
	char *path;

	path = paths[next];
	next = (next + 1U) % 8U;
	snprintf(path, sizeof(paths[0]), "%s/%s", root, name);
	return path;
}

/* Writes a file inside the current case directory. */
static void
put(
	const char *name,
	const char *content)
{
	FILE *file;

	file = fopen(at(name), "w");
	if (file == NULL) {
		printf("FAIL cannot write %s\n", at(name));
		exit(1);
	}

	fputs(content, file);
	fclose(file);
}

/* Tells whether a path exists without following a final symlink. */
static int
exists(
	const char *path)
{
	struct stat status;
	int error;

	error = lstat(path, &status);
	if (error == 0)
		return 1;

	return 0;
}

/* Tells whether a relative path holds the exact expected content. */
static int
holds(
	const char *rel,
	const char *content)
{
	return holds_path(at(rel), content);
}

/* Tells whether an absolute path holds the exact expected content. */
static int
holds_path(
	const char *path,
	const char *content)
{
	FILE *file;
	char buffer[128];
	size_t length;
	int match;

	file = fopen(path, "r");
	if (file == NULL)
		return 0;

	length = fread(buffer, 1U, sizeof(buffer) - 1U, file);
	fclose(file);
	buffer[length] = '\0';
	match = strcmp(buffer, content);
	if (match == 0)
		return 1;

	return 0;
}

/* Records a failed assertion. */
static void
expect(
	int condition,
	const char *what)
{
	if (condition != 0)
		return;

	printf("not held in %s: %s\n", root, what);
	failures++;
}

/* Case 1: nested folder with one unreadable file; undo moves back only what moved. */
static void
check_nested_one_fails(void)
{
	char *sources[1];

	begin("nested-one-fails");
	mkdir(at("src/top"), 0755);
	mkdir(at("src/top/sub_ok"), 0755);
	mkdir(at("src/top/sub_bad"), 0755);
	put("src/top/sub_ok/f1.txt", "nested-ok-1");
	put("src/top/sub_bad/f2.txt", "nested-ok-2");
	put("src/top/sub_bad/locked.txt", "stayed-secret");
	chmod(at("src/top/sub_bad/locked.txt"), 0000);

	sources[0] = strdup(at("src/top"));
	fm_action_transfer(app, FM_TASK_MOVE, sources, 1U, at("dst"));
	finish();

	expect(!exists(at("src/top/sub_ok/f1.txt")) && holds("dst/top/sub_ok/f1.txt", "nested-ok-1"), "nested: f1 moved");
	expect(!exists(at("src/top/sub_bad/f2.txt")) && holds("dst/top/sub_bad/f2.txt", "nested-ok-2"), "nested: f2 moved");
	expect(exists(at("src/top/sub_bad/locked.txt")), "nested: locked stayed");
	expect(app->undo.undo_count == 1, "nested: partial move recorded in undo");

	fm_action_undo(app, 0);
	finish();

	chmod(at("src/top/sub_bad/locked.txt"), 0644);
	expect(holds("src/top/sub_ok/f1.txt", "nested-ok-1"), "nested: f1 restored by undo");
	expect(holds("src/top/sub_bad/f2.txt", "nested-ok-2"), "nested: f2 restored by undo");
	expect(holds("src/top/sub_bad/locked.txt", "stayed-secret"), "nested: locked file untouched");
	expect(!exists(at("dst/top/sub_ok/f1.txt")) && !exists(at("dst/top/sub_bad/f2.txt")), "nested: moved files removed from dst");

	free(sources[0]);
}

/* Case 2: folder with a symbolic link and an unreadable file; undo restores the symlink intact. */
static void
check_symlink_moved(void)
{
	char *sources[1];
	char link_buf[256];
	ssize_t length;

	begin("symlink-moved");
	mkdir(at("src/dir"), 0755);
	put("src/dir/ok.txt", "ok");
	put("src/dir/bad.txt", "bad");
	expect(symlink("target-somewhere", at("src/dir/sym")) == 0, "symlink created");
	chmod(at("src/dir/bad.txt"), 0000);

	sources[0] = strdup(at("src/dir"));
	fm_action_transfer(app, FM_TASK_MOVE, sources, 1U, at("dst"));
	finish();

	expect(!exists(at("src/dir/sym")) && exists(at("dst/dir/sym")), "symlink moved to dst");
	expect(app->undo.undo_count == 1, "symlink: partial move recorded in undo");

	fm_action_undo(app, 0);
	finish();

	chmod(at("src/dir/bad.txt"), 0644);
	length = readlink(at("src/dir/sym"), link_buf, sizeof(link_buf) - 1U);
	if (length > 0)
		link_buf[length] = '\0';
	else
		link_buf[0] = '\0';
	expect(length > 0 && strcmp(link_buf, "target-somewhere") == 0, "symlink restored with same target");
	expect(holds("src/dir/ok.txt", "ok") && holds("src/dir/bad.txt", "bad"), "symlink: files intact");

	free(sources[0]);
}

/* Case 3: user edits the moved file at dst before undo; undo preserves the edited content. */
static void
check_edited_after_move(void)
{
	char *sources[1];

	begin("edited-after-move");
	mkdir(at("src/dir"), 0755);
	put("src/dir/ok.txt", "original-v1");
	put("src/dir/bad.txt", "stayed");
	chmod(at("src/dir/bad.txt"), 0000);

	sources[0] = strdup(at("src/dir"));
	fm_action_transfer(app, FM_TASK_MOVE, sources, 1U, at("dst"));
	finish();

	expect(holds("dst/dir/ok.txt", "original-v1"), "edited: ok.txt moved");
	put("dst/dir/ok.txt", "user-edited-v2");

	fm_action_undo(app, 0);
	finish();

	chmod(at("src/dir/bad.txt"), 0644);
	expect(holds("src/dir/ok.txt", "user-edited-v2"), "edited: user edit preserved after undo");
	expect(holds("src/dir/bad.txt", "stayed"), "edited: stayed file untouched");

	free(sources[0]);
}

/* Case 4: a new file takes the old name at src before undo; undo refuses and keeps both. */
static void
check_collision_at_undo(void)
{
	char *sources[1];

	begin("collision-at-undo");
	mkdir(at("src/dir"), 0755);
	put("src/dir/ok.txt", "moved-data");
	put("src/dir/bad.txt", "stayed-data");
	chmod(at("src/dir/bad.txt"), 0000);

	sources[0] = strdup(at("src/dir"));
	fm_action_transfer(app, FM_TASK_MOVE, sources, 1U, at("dst"));
	finish();

	put("src/dir/ok.txt", "new-at-src");
	message[0] = '\0';
	fm_action_undo(app, 0);
	finish();

	chmod(at("src/dir/bad.txt"), 0644);
	expect(message[0] != '\0', "collision: undo explains why it did not overwrite");
	expect(holds("src/dir/ok.txt", "new-at-src"), "collision: new file at src kept");
	expect(holds("dst/dir/ok.txt", "moved-data"), "collision: moved file at dst kept");
	expect(holds("src/dir/bad.txt", "stayed-data"), "collision: stayed file kept");

	free(sources[0]);
}

/* Case 5: replacing move that partially fails; undo moves back what moved and keeps replaced item in trash. */
static void
check_replace_partial_move(void)
{
	char *sources[1];
	char trash[FM_OPS_PATH_MAX];
	char replaced_file[PATH_SIZE + 64];

	begin("replace-partial");
	mkdir(at("src/dir"), 0755);
	put("src/dir/ok.txt", "new-ok");
	put("src/dir/bad.txt", "new-bad");
	chmod(at("src/dir/bad.txt"), 0000);

	mkdir(at("dst/dir"), 0755);
	put("dst/dir/old.txt", "replaced-old");

	sources[0] = strdup(at("src/dir"));
	fm_action_transfer(app, FM_TASK_MOVE, sources, 1U, at("dst"));
	fm_action_collision(app, FM_COLLISION_REPLACE);
	finish();

	expect(holds("dst/dir/ok.txt", "new-ok"), "replace: ok.txt moved");
	expect(app->undo.undo_count == 1, "replace: partial move recorded in undo");
	expect(fm_trash_for(at("dst/dir"), trash, sizeof(trash)) == 0, "replace: trash path");

	fm_action_undo(app, 0);
	finish();

	chmod(at("src/dir/bad.txt"), 0644);
	expect(holds("src/dir/ok.txt", "new-ok"), "replace: ok.txt restored");
	expect(holds("src/dir/bad.txt", "new-bad"), "replace: bad.txt untouched");
	expect(!exists(at("dst/dir")), "replace: empty destination folder removed by undo");
	snprintf(replaced_file, sizeof(replaced_file), "%s/files/dir/old.txt", trash);
	expect(holds_path(replaced_file, "replaced-old"), "replace: replaced item stays safe in trash");

	free(sources[0]);
}

/* Case 6: cross-device trash task partially fails; undo moves back what reached trash. */
static void
check_trash_partial_fail(void)
{
	char *sources[1];
	char trash[FM_OPS_PATH_MAX];
	char trashed_ok[PATH_SIZE + 64];

	begin("trash-partial");
	mkdir(at("dst/box"), 0755);
	mkdir(at("dst/box/dir"), 0755);
	put("dst/box/dir/ok.txt", "trashed-ok");
	put("dst/box/dir/bad.txt", "stayed-bad");
	chmod(at("dst/box/dir/bad.txt"), 0000);
	/* Prevent volume trash creation at simulated mount root dst/ so item goes cross-FS to xdg/Trash. */
	chmod(at("dst"), 0555);

	expect(fm_trash_path(trash, sizeof(trash)) == 0, "trash-partial: trash path");
	sources[0] = strdup(at("dst/box/dir"));
	fm_action_transfer(app, FM_TASK_TRASH, sources, 1U, trash);
	finish();

	snprintf(trashed_ok, sizeof(trashed_ok), "%s/files/dir/ok.txt", trash);
	expect(!exists(at("dst/box/dir/ok.txt")) && holds_path(trashed_ok, "trashed-ok"), "trash-partial: ok.txt reached trash");
	expect(app->undo.undo_count == 1, "trash-partial: partial trash recorded in undo");

	fm_action_undo(app, 0);
	finish();

	chmod(at("dst"), 0755);
	chmod(at("dst/box/dir/bad.txt"), 0644);
	expect(holds("dst/box/dir/ok.txt", "trashed-ok"), "trash-partial: ok.txt restored by undo");
	expect(holds("dst/box/dir/bad.txt", "stayed-bad"), "trash-partial: bad.txt untouched");

	free(sources[0]);
}

/* Case 7: more than FM_TASKS (8) files move across FS before partial failure; undo restores all 12. */
static void
check_over_eight_items(void)
{
	char *sources[1];
	char rel[64];
	char body[32];
	int index;

	begin("over-eight");
	mkdir(at("src/many"), 0755);
	for (index = 0; index < 12; index++) {
		snprintf(rel, sizeof(rel), "src/many/f%02d.txt", index);
		snprintf(body, sizeof(body), "body-%02d", index);
		put(rel, body);
	}
	put("src/many/bad.txt", "stayed");
	chmod(at("src/many/bad.txt"), 0000);

	sources[0] = strdup(at("src/many"));
	fm_action_transfer(app, FM_TASK_MOVE, sources, 1U, at("dst"));
	finish();

	expect(app->undo.undo_count == 1, "over-eight: recorded in undo");
	message[0] = '\0';
	fm_action_undo(app, 0);
	finish();

	chmod(at("src/many/bad.txt"), 0644);
	expect(message[0] == '\0', "over-eight: no queue-full or undo error");
	for (index = 0; index < 12; index++) {
		snprintf(rel, sizeof(rel), "src/many/f%02d.txt", index);
		snprintf(body, sizeof(body), "body-%02d", index);
		expect(holds(rel, body), "over-eight: file restored by batched cross-fs undo");
	}
	expect(holds("src/many/bad.txt", "stayed"), "over-eight: stayed file untouched");

	free(sources[0]);
}

/* Case 8: undo itself fails midway across FS; neither side loses data. */
static void
check_undo_midway_fail(void)
{
	char *sources[1];

	begin("undo-midway-fail");
	mkdir(at("src/dir"), 0755);
	put("src/dir/ok1.txt", "data-1");
	put("src/dir/ok2.txt", "data-2");
	put("src/dir/bad.txt", "data-bad");
	chmod(at("src/dir/bad.txt"), 0000);

	sources[0] = strdup(at("src/dir"));
	fm_action_transfer(app, FM_TASK_MOVE, sources, 1U, at("dst"));
	finish();

	/* Makes ok2.txt unreadable at dst so undo fails on ok2.txt while succeeding on ok1.txt. */
	chmod(at("dst/dir/ok2.txt"), 0000);
	fm_action_undo(app, 0);
	finish();

	chmod(at("src/dir/bad.txt"), 0644);
	chmod(at("dst/dir/ok2.txt"), 0644);
	expect(holds("src/dir/ok1.txt", "data-1"), "undo-midway: ok1 restored to src");
	expect(holds("dst/dir/ok2.txt", "data-2"), "undo-midway: unmovable ok2 kept safely at dst");
	expect(holds("src/dir/bad.txt", "data-bad"), "undo-midway: stayed bad.txt untouched");

	free(sources[0]);
}

/* Case 9: nested removed folders followed by another removed folder and prefix-matching sibling names a / ab. */
static void
check_sibling_folders_and_prefix_names(void)
{
	char *sources[1];

	begin("sibling-folders-prefix");
	mkdir(at("src/tree"), 0755);
	mkdir(at("src/tree/a"), 0755);
	mkdir(at("src/tree/a/sub"), 0755);
	mkdir(at("src/tree/ab"), 0755);
	mkdir(at("src/tree/c"), 0755);
	put("src/tree/a/f1.txt", "in-a");
	put("src/tree/a/sub/f1s.txt", "in-a-sub");
	put("src/tree/ab/f2.txt", "in-ab");
	put("src/tree/c/f3.txt", "in-c");
	put("src/tree/z_bad.txt", "stayed-z");
	chmod(at("src/tree/z_bad.txt"), 0000);

	sources[0] = strdup(at("src/tree"));
	fm_action_transfer(app, FM_TASK_MOVE, sources, 1U, at("dst"));
	finish();

	expect(!exists(at("src/tree/a")) && holds("dst/tree/a/sub/f1s.txt", "in-a-sub"), "sibling-prefix: a moved");
	expect(!exists(at("src/tree/ab")) && holds("dst/tree/ab/f2.txt", "in-ab"), "sibling-prefix: ab moved");
	expect(!exists(at("src/tree/c")) && holds("dst/tree/c/f3.txt", "in-c"), "sibling-prefix: c moved");
	expect(exists(at("src/tree/z_bad.txt")), "sibling-prefix: z_bad stayed");
	expect(app->undo.undo_count == 1, "sibling-prefix: partial move recorded in undo");

	fm_action_undo(app, 0);
	finish();

	chmod(at("src/tree/z_bad.txt"), 0644);
	expect(holds("src/tree/a/f1.txt", "in-a"), "sibling-prefix: a/f1 restored");
	expect(holds("src/tree/a/sub/f1s.txt", "in-a-sub"), "sibling-prefix: a/sub/f1s restored");
	expect(holds("src/tree/ab/f2.txt", "in-ab"), "sibling-prefix: ab/f2 restored");
	expect(holds("src/tree/c/f3.txt", "in-c"), "sibling-prefix: c/f3 restored");
	expect(holds("src/tree/z_bad.txt", "stayed-z"), "sibling-prefix: z_bad untouched");

	free(sources[0]);
}

/* Case 10: after undoing a partial move or trash, no empty folders or trashinfo remain at the destination. */
static void
check_undo_removes_empty_folders(void)
{
	char *sources[1];
	char trash[FM_OPS_PATH_MAX];
	char trashed_dir[PATH_SIZE + 64];
	char trashinfo[PATH_SIZE + 64];

	/* Partial cross-FS move leaves nothing behind under dst/ after undo. */
	begin("undo-removes-empty-move");
	mkdir(at("src/top"), 0755);
	mkdir(at("src/top/a"), 0755);
	mkdir(at("src/top/a/deep"), 0755);
	mkdir(at("src/top/b"), 0755);
	put("src/top/a/deep/f1.txt", "one");
	put("src/top/b/f2.txt", "two");
	put("src/top/b/bad.txt", "locked");
	chmod(at("src/top/b/bad.txt"), 0000);

	sources[0] = strdup(at("src/top"));
	fm_action_transfer(app, FM_TASK_MOVE, sources, 1U, at("dst"));
	finish();
	fm_action_undo(app, 0);
	finish();
	chmod(at("src/top/b/bad.txt"), 0644);
	expect(holds("src/top/a/deep/f1.txt", "one") && holds("src/top/b/f2.txt", "two"), "empty-cleanup: files restored");
	expect(!exists(at("dst/top")), "empty-cleanup: no empty destination folders remain");
	free(sources[0]);

	/* Partial cross-FS trash leaves neither the folder nor its .trashinfo in the Trash after undo. */
	begin("undo-removes-empty-trash");
	mkdir(at("dst/box"), 0755);
	mkdir(at("dst/box/dir"), 0755);
	mkdir(at("dst/box/dir/inner"), 0755);
	put("dst/box/dir/inner/ok.txt", "ok-trash");
	put("dst/box/dir/bad.txt", "bad-trash");
	chmod(at("dst/box/dir/bad.txt"), 0000);
	chmod(at("dst"), 0555);

	expect(fm_trash_path(trash, sizeof(trash)) == 0, "empty-trash: trash path");
	sources[0] = strdup(at("dst/box/dir"));
	fm_action_transfer(app, FM_TASK_TRASH, sources, 1U, trash);
	finish();
	fm_action_undo(app, 0);
	finish();
	chmod(at("dst"), 0755);
	chmod(at("dst/box/dir/bad.txt"), 0644);
	snprintf(trashed_dir, sizeof(trashed_dir), "%s/files/dir", trash);
	snprintf(trashinfo, sizeof(trashinfo), "%s/info/dir.trashinfo", trash);
	expect(holds("dst/box/dir/inner/ok.txt", "ok-trash"), "empty-trash: file restored");
	expect(!exists(trashed_dir), "empty-trash: folder in trash removed");
	expect(!exists(trashinfo), "empty-trash: trashinfo record removed");
	free(sources[0]);
}

/* Case 11: a folder where the user placed a file before undo stays intact while empty siblings are removed. */
static void
check_undo_keeps_nonempty_folder(void)
{
	char *sources[1];

	begin("undo-keeps-nonempty");
	mkdir(at("src/top"), 0755);
	mkdir(at("src/top/sub_empty"), 0755);
	mkdir(at("src/top/sub_user"), 0755);
	put("src/top/sub_empty/a.txt", "a-data");
	put("src/top/sub_user/b.txt", "b-data");
	put("src/top/sub_user/bad_inner.txt", "locked-inner");
	put("src/top/bad.txt", "locked");
	chmod(at("src/top/sub_user/bad_inner.txt"), 0000);
	chmod(at("src/top/bad.txt"), 0000);

	sources[0] = strdup(at("src/top"));
	fm_action_transfer(app, FM_TASK_MOVE, sources, 1U, at("dst"));
	finish();

	/* User creates a new file inside dst/top/sub_user before undoing. */
	put("dst/top/sub_user/user_note.txt", "keep-me");
	message[0] = '\0';
	fm_action_undo(app, 0);
	finish();
	chmod(at("src/top/sub_user/bad_inner.txt"), 0644);
	chmod(at("src/top/bad.txt"), 0644);
	expect(message[0] == '\0', "nonempty: no error reported");
	expect(holds("src/top/sub_empty/a.txt", "a-data") && holds("src/top/sub_user/b.txt", "b-data"), "nonempty: moved files restored");
	expect(!exists(at("dst/top/sub_empty")), "nonempty: empty sibling folder removed");
	expect(holds("dst/top/sub_user/user_note.txt", "keep-me"), "nonempty: user file and its folder remain");
	free(sources[0]);
}
