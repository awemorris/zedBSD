/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check for permanent deletion of trashed items and their .trashinfo
 * records, and for items of the trash thrown away once more (actions.c, task.c, trash.c, undo.c, mounts.c, clip.c unchanged).
 *
 * Every file is created inside a new directory under argv[1], which must be
 * an absolute path resolving below this tree's build/tmp.  HOME and
 * XDG_DATA_HOME are pointed inside each case's own directory.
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

static int validate_base(const char *arg, char *out, size_t size);
static void begin(const char *name);
static void finish(void);
static const char *at(const char *name);
static void put(const char *name, const char *content);
static int exists(const char *path);
static int holds_path(const char *path, const char *content);
static void expect(int condition, const char *what);
static void trash_one(const char *rel, char *trashed, size_t size, char *info, size_t info_size);
static void confirm_delete(char *const *paths, size_t count);
static void restore_one(const char *trashed_path);
static void check_single_file(void);
static void check_folder(void);
static void check_multi_one_fails(void);
static void check_folder_partial_fail(void);
static void check_cancel_before_start(void);
static void check_cancel_midway(void);
static void check_cancel_after_first_item(void);
static void check_outside_trash(void);
static void check_symlinks_external(void);
static void check_trashinfo_unlink_fail(void);
static void check_trashed_again(void);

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
 * Validates the run directory and executes every permanent-delete check.
 */
int
main(
	int argc,
	char **argv)
{
	int valid;

	/* Refuses any run directory outside this tree's build/tmp without touching disk. */
	if (argc != 2) {
		printf("FAIL (missing build dir)\n");
		return 2;
	}

	valid = validate_base(argv[1], base_folder, sizeof(base_folder));
	if (valid == 0)
		return 2;

	/* Runs every check in its own isolated subdirectory. */
	check_single_file();
	check_folder();
	check_multi_one_fails();
	check_folder_partial_fail();
	check_cancel_before_start();
	check_cancel_midway();
	check_cancel_after_first_item();
	check_outside_trash();
	check_symlinks_external();
	check_trashinfo_unlink_fail();
	check_trashed_again();

	/* Releases the last case's window. */
	if (app != NULL) {
		fm_actions_release(app);
		free(app);
		app = NULL;
	}

	/* Reports the outcome. */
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

	/* Rejects an empty or relative path immediately. */
	if (arg == NULL || arg[0] == '\0') {
		printf("FAIL (empty build dir)\n");
		return 0;
	}

	if (arg[0] != '/') {
		printf("FAIL (build dir is not absolute: %s)\n", arg);
		return 0;
	}

	/* Resolves this tree's build/tmp and the requested directory. */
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

	/* Requires resolved to lie strictly below this tree's build/tmp. */
	prefix_len = strlen(tree_tmp);
	differs = strncmp(resolved, tree_tmp, prefix_len);
	if (differs != 0 || resolved[prefix_len] != '/' || resolved[prefix_len + 1U] == '\0') {
		printf("FAIL (%s is not below %s)\n", resolved, tree_tmp);
		free(resolved);
		free(tree_tmp);
		return 0;
	}

	/* Keeps the canonical directory path. */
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

	/* Makes a unique subdirectory under the validated base folder. */
	snprintf(pattern, sizeof(pattern), "%s/%s-XXXXXX", base_folder, name);
	made = mkdtemp(pattern);
	if (made == NULL) {
		printf("FAIL cannot make %s\n", pattern);
		exit(1);
	}

	/* Points HOME and XDG_DATA_HOME inside the case directory. */
	snprintf(root, sizeof(root), "%s", made);
	mkdir(at("home"), 0755);
	mkdir(at("xdg"), 0755);
	mkdir(at("work"), 0755);
	setenv("HOME", at("home"), 1);
	setenv("XDG_DATA_HOME", at("xdg"), 1);

	/* Replaces the previous window state. */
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

/* Tells whether a file at an absolute path contains the exact expected text. */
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

/* Moves one relative item to the isolated trash and returns its files and .trashinfo paths. */
static void
trash_one(
	const char *rel,
	char *trashed,
	size_t size,
	char *info,
	size_t info_size)
{
	char trash[FM_OPS_PATH_MAX];
	char *sources[1];
	struct fm_task *task;
	const char *base;
	int error;

	/* Resolves the isolated trash folder. */
	error = fm_trash_path(trash, sizeof(trash));
	expect(error == 0, "trash path created");

	/* Runs a trash task to completion. */
	sources[0] = strdup(at(rel));
	task = fm_task_new(FM_TASK_TRASH, sources, 1U, trash);
	expect(task != NULL, "trash task created");
	while (fm_task_step(task, 50U) != 0)
		continue;

	expect(task->error_count == 0U && task->results[0] != NULL, "item trashed cleanly");
	snprintf(trashed, size, "%s", task->results[0]);
	base = strrchr(trashed, '/') + 1;
	snprintf(info, info_size, "%s/info/%s.trashinfo", trash, base);

	fm_task_free(task);
	free(sources[0]);
}

/* Enqueues permanent deletion through fm_action_confirm. */
static void
confirm_delete(
	char *const *paths,
	size_t count)
{
	size_t index;

	/* Populates the confirmation dialog just as fm_action_delete does. */
	app->dialog = FM_DIALOG_DELETE;
	app->dialog_count = count;
	app->dialog_paths = calloc(count + 1U, sizeof(char *));
	for (index = 0U; index < count; index++)
		app->dialog_paths[index] = strdup(paths[index]);

	/* Confirms deletion. */
	fm_action_confirm(app, 1);
}

/* Restores one item from the isolated trash back to its original path. */
static void
restore_one(
	const char *trashed_path)
{
	char trash[FM_OPS_PATH_MAX];
	char *sources[1];
	struct fm_task *task;
	int error;

	error = fm_trash_path(trash, sizeof(trash));
	expect(error == 0, "trash path for restore");

	sources[0] = strdup(trashed_path);
	task = fm_task_new(FM_TASK_RESTORE, sources, 1U, trash);
	expect(task != NULL, "restore task created");
	while (fm_task_step(task, 50U) != 0)
		continue;

	expect(task->error_count == 0U, "restore succeeded");
	fm_task_free(task);
	free(sources[0]);
}

/* Case 1: deleting a single trashed file removes both the file and its .trashinfo. */
static void
check_single_file(void)
{
	char trashed[PATH_SIZE];
	char info[PATH_SIZE];
	char *paths[1];

	begin("single-file");
	put("work/one.txt", "single");
	trash_one("work/one.txt", trashed, sizeof(trashed), info, sizeof(info));

	paths[0] = trashed;
	confirm_delete(paths, 1U);
	expect(exists(info), "single-file: .trashinfo stays until delete runs");

	finish();
	expect(!exists(trashed), "single-file: file deleted");
	expect(!exists(info), "single-file: .trashinfo deleted after file");
}

/* Case 2: deleting a trashed folder removes the folder tree and its .trashinfo. */
static void
check_folder(void)
{
	char trashed[PATH_SIZE];
	char info[PATH_SIZE];
	char *paths[1];

	begin("folder");
	mkdir(at("work/dir"), 0755);
	mkdir(at("work/dir/sub"), 0755);
	put("work/dir/a.txt", "A");
	put("work/dir/sub/b.txt", "B");
	trash_one("work/dir", trashed, sizeof(trashed), info, sizeof(info));

	paths[0] = trashed;
	confirm_delete(paths, 1U);
	expect(exists(info), "folder: .trashinfo stays until delete runs");

	finish();
	expect(!exists(trashed), "folder: folder deleted");
	expect(!exists(info), "folder: .trashinfo deleted after folder");
}

/* Case 3: deleting multiple trashed items where one fails removes only the succeeded one's .trashinfo. */
static void
check_multi_one_fails(void)
{
	char trashed_ok[PATH_SIZE];
	char info_ok[PATH_SIZE];
	char trashed_bad[PATH_SIZE];
	char info_bad[PATH_SIZE];
	char sub_path[PATH_SIZE + 32];
	char orig_file[PATH_SIZE + 32];
	char *paths[2];

	if (geteuid() == 0) {
		printf("SKIPPED check_multi_one_fails (running as root)\n");
		return;
	}

	begin("multi-one-fails");
	put("work/ok.txt", "ok-data");
	mkdir(at("work/bad"), 0755);
	mkdir(at("work/bad/locked"), 0755);
	put("work/bad/locked/keep.txt", "keep-data");
	trash_one("work/ok.txt", trashed_ok, sizeof(trashed_ok), info_ok, sizeof(info_ok));
	trash_one("work/bad", trashed_bad, sizeof(trashed_bad), info_bad, sizeof(info_bad));

	snprintf(sub_path, sizeof(sub_path), "%s/locked", trashed_bad);
	chmod(sub_path, 0500);

	paths[0] = trashed_ok;
	paths[1] = trashed_bad;
	confirm_delete(paths, 2U);
	finish();

	expect(!exists(trashed_ok), "multi: ok item deleted");
	expect(!exists(info_ok), "multi: ok item .trashinfo deleted");
	expect(exists(trashed_bad), "multi: failed item stays in trash");
	expect(exists(info_bad), "multi: failed item .trashinfo stays");

	/* Restores permissions and verifies the failed item can still be put back. */
	chmod(sub_path, 0755);
	restore_one(trashed_bad);
	snprintf(orig_file, sizeof(orig_file), "%s/work/bad/locked/keep.txt", root);
	expect(holds_path(orig_file, "keep-data"), "multi: failed item restored to original path");
	expect(!exists(info_bad), "multi: .trashinfo removed after restore");
}

/* Case 4: deleting a trashed folder that fails midway keeps .trashinfo so remaining items can be restored. */
static void
check_folder_partial_fail(void)
{
	char trashed[PATH_SIZE];
	char info[PATH_SIZE];
	char locked_dir[PATH_SIZE + 32];
	char restored_file[PATH_SIZE + 64];
	char *paths[1];

	if (geteuid() == 0) {
		printf("SKIPPED check_folder_partial_fail (running as root)\n");
		return;
	}

	begin("folder-partial");
	mkdir(at("work/tree"), 0755);
	put("work/tree/gone.txt", "gone");
	mkdir(at("work/tree/locked"), 0755);
	put("work/tree/locked/stay.txt", "stay-data");
	trash_one("work/tree", trashed, sizeof(trashed), info, sizeof(info));

	snprintf(locked_dir, sizeof(locked_dir), "%s/locked", trashed);
	chmod(locked_dir, 0500);

	paths[0] = trashed;
	confirm_delete(paths, 1U);
	finish();

	expect(exists(trashed), "partial: folder remains in trash");
	expect(exists(info), "partial: .trashinfo remains after partial delete");

	chmod(locked_dir, 0755);
	restore_one(trashed);
	snprintf(restored_file, sizeof(restored_file), "%s/work/tree/locked/stay.txt", root);
	expect(holds_path(restored_file, "stay-data"), "partial: remaining file restored");
}

/* Case 5: cancelling before any delete step runs preserves both item and .trashinfo, and Put Back works. */
static void
check_cancel_before_start(void)
{
	char trashed[PATH_SIZE];
	char info[PATH_SIZE];
	char orig[PATH_SIZE + 32];
	char *paths[1];

	begin("cancel-before");
	put("work/keep.txt", "before-start");
	trash_one("work/keep.txt", trashed, sizeof(trashed), info, sizeof(info));

	paths[0] = trashed;
	confirm_delete(paths, 1U);
	fm_action_cancel_task(app, 0);
	finish();

	expect(exists(trashed), "cancel-before: file stays in trash");
	expect(exists(info), "cancel-before: .trashinfo stays in trash");

	restore_one(trashed);
	snprintf(orig, sizeof(orig), "%s/work/keep.txt", root);
	expect(holds_path(orig, "before-start"), "cancel-before: file restored cleanly");
}

/* Case 6a: cancelling midway through deleting a trashed folder preserves remaining contents and .trashinfo. */
static void
check_cancel_midway(void)
{
	char trashed[PATH_SIZE];
	char info[PATH_SIZE];
	char *paths[1];
	struct fm_task *task;

	begin("cancel-midway");
	mkdir(at("work/big"), 0755);
	put("work/big/f1.txt", "1");
	put("work/big/f2.txt", "2");
	put("work/big/f3.txt", "3");
	trash_one("work/big", trashed, sizeof(trashed), info, sizeof(info));

	paths[0] = trashed;
	confirm_delete(paths, 1U);
	task = app->tasks[0];

	/* Plans fully, then runs a single step and cancels before the folder is gone. */
	while (task->state == FM_TASK_PLANNING)
		fm_task_step(task, 0U);
	fm_task_step(task, 0U);
	fm_action_cancel_task(app, 0);
	finish();

	expect(exists(trashed), "cancel-midway: folder stays in trash");
	expect(exists(info), "cancel-midway: .trashinfo stays in trash");

	restore_one(trashed);
	expect(exists(at("work/big")), "cancel-midway: remaining folder restored");
}

/* Case 6b: cancelling right after item 0 finishes deleting must not leave item 0's .trashinfo behind. */
static void
check_cancel_after_first_item(void)
{
	char trashed1[PATH_SIZE];
	char info1[PATH_SIZE];
	char trashed2[PATH_SIZE];
	char info2[PATH_SIZE];
	char orig2[PATH_SIZE + 32];
	char *paths[2];
	struct fm_task *task;

	begin("cancel-after-first");
	put("work/first.txt", "first");
	put("work/second.txt", "second");
	trash_one("work/first.txt", trashed1, sizeof(trashed1), info1, sizeof(info1));
	trash_one("work/second.txt", trashed2, sizeof(trashed2), info2, sizeof(info2));

	paths[0] = trashed1;
	paths[1] = trashed2;
	confirm_delete(paths, 2U);
	task = app->tasks[0];

	/* Plans both items; the slice that finishes planning also runs first.txt's deletion and record removal. */
	while (task->state == FM_TASK_PLANNING)
		fm_task_step(task, 0U);
	fm_action_cancel_task(app, 0);
	finish();

	expect(!exists(trashed1), "cancel-after-first: first file deleted");
	expect(!exists(info1), "cancel-after-first: first .trashinfo removed immediately (no orphan)");
	expect(exists(trashed2), "cancel-after-first: second file stays");
	expect(exists(info2), "cancel-after-first: second .trashinfo stays");

	restore_one(trashed2);
	snprintf(orig2, sizeof(orig2), "%s/work/second.txt", root);
	expect(holds_path(orig2, "second"), "cancel-after-first: second file restored");
}

/* Case 7: deleting a regular file outside the trash never touches a same-named trash record. */
static void
check_outside_trash(void)
{
	char trashed[PATH_SIZE];
	char info[PATH_SIZE];
	char outside[PATH_SIZE];
	char *paths[1];

	begin("outside-trash");
	put("work/same.txt", "trashed-copy");
	trash_one("work/same.txt", trashed, sizeof(trashed), info, sizeof(info));

	put("work/same.txt", "outside-copy");
	snprintf(outside, sizeof(outside), "%s", at("work/same.txt"));
	paths[0] = outside;
	confirm_delete(paths, 1U);
	finish();

	expect(!exists(outside), "outside: regular file deleted");
	expect(exists(trashed), "outside: trashed item untouched");
	expect(exists(info), "outside: trashed .trashinfo untouched");
}

/* Case 8: deleting a trashed folder containing symlinks to an external file and folder removes only the links. */
static void
check_symlinks_external(void)
{
	char trashed[PATH_SIZE];
	char info[PATH_SIZE];
	char ext_file[PATH_SIZE];
	char ext_dir[PATH_SIZE];
	char ext_inside[PATH_SIZE];
	char link_file[PATH_SIZE];
	char link_dir[PATH_SIZE];
	char *paths[1];

	begin("symlinks-external");
	put("ext_file.txt", "external-file-intact");
	mkdir(at("ext_dir"), 0755);
	put("ext_dir/inside.txt", "external-dir-intact");
	snprintf(ext_file, sizeof(ext_file), "%s", at("ext_file.txt"));
	snprintf(ext_dir, sizeof(ext_dir), "%s", at("ext_dir"));
	snprintf(ext_inside, sizeof(ext_inside), "%s", at("ext_dir/inside.txt"));

	mkdir(at("work/symdir"), 0755);
	snprintf(link_file, sizeof(link_file), "%s", at("work/symdir/link_file"));
	snprintf(link_dir, sizeof(link_dir), "%s", at("work/symdir/link_dir"));
	expect(symlink(ext_file, link_file) == 0, "symlink to external file created");
	expect(symlink(ext_dir, link_dir) == 0, "symlink to external dir created");

	trash_one("work/symdir", trashed, sizeof(trashed), info, sizeof(info));

	paths[0] = trashed;
	confirm_delete(paths, 1U);
	finish();

	expect(!exists(trashed), "symlinks: trashed folder deleted");
	expect(!exists(info), "symlinks: .trashinfo deleted");
	expect(holds_path(ext_file, "external-file-intact"), "symlinks: external file survived");
	expect(exists(ext_dir), "symlinks: external folder survived");
	expect(holds_path(ext_inside, "external-dir-intact"), "symlinks: external folder contents survived");
}

/* Case 9: failing only to unlink .trashinfo reports the error, and a second delete cleans up the leftover record. */
static void
check_trashinfo_unlink_fail(void)
{
	char trash[FM_OPS_PATH_MAX];
	char info_dir[PATH_SIZE + 16];
	char trashed[PATH_SIZE];
	char info[PATH_SIZE];
	char *paths[1];

	if (geteuid() == 0) {
		printf("SKIPPED check_trashinfo_unlink_fail (running as root)\n");
		return;
	}

	begin("trashinfo-fail");
	put("work/info_only.txt", "data");
	trash_one("work/info_only.txt", trashed, sizeof(trashed), info, sizeof(info));
	expect(fm_trash_path(trash, sizeof(trash)) == 0, "trashinfo-fail: trash path");
	snprintf(info_dir, sizeof(info_dir), "%s/info", trash);
	chmod(info_dir, 0500);

	paths[0] = trashed;
	confirm_delete(paths, 1U);
	finish();

	expect(!exists(trashed), "trashinfo-fail: file body deleted");
	expect(exists(info), "trashinfo-fail: .trashinfo remained after EACCES");
	expect(strstr(message, ".trashinfo") != NULL, "trashinfo-fail: error message names .trashinfo");

	/* Restores permission on info/ and retries deletion: leftover .trashinfo must be cleaned up. */
	chmod(info_dir, 0700);
	message[0] = '\0';
	confirm_delete(paths, 1U);
	finish();

	expect(!exists(info), "trashinfo-fail: second delete cleaned up leftover .trashinfo");
	expect(message[0] == '\0', "trashinfo-fail: second delete succeeded without error");
}

/* An item of the trash thrown away once more stays, with the record of where it was; one beside it still goes. */
static void
check_trashed_again(void)
{
	char trashed[PATH_SIZE];
	char info[PATH_SIZE];
	char inner[PATH_SIZE + 32];
	char again[PATH_SIZE + 32];
	char beside[PATH_SIZE];
	char *paths[3];
	int error;

	/* A folder in the trash, and a file that is not. */
	begin("trashed-again");
	mkdir(at("work/folder"), 0755);
	put("work/folder/f", "inside");
	put("work/other", "other");
	trash_one("work/folder", trashed, sizeof(trashed), info, sizeof(info));
	snprintf(inner, sizeof(inner), "%s/f", trashed);
	snprintf(again, sizeof(again), "%s.2", trashed);

	/* The trashed folder alone, as a drop from another window gives it. */
	paths[0] = trashed;
	error = fm_action_trash_fallback(app, paths, 1U);
	expect(error == 0, "again: the task starts");
	finish();
	expect(exists(trashed) && exists(info) && !exists(again), "again: the item and its record stay");
	expect(strcmp(message, "Already in the Trash") == 0, "again: it is told");
	expect(app->undo.undo_count == 0, "again: there is nothing to undo");

	/* With an item inside it, and with the file that goes. */
	snprintf(beside, sizeof(beside), "%s", at("work/other"));
	paths[1] = inner;
	paths[2] = beside;
	error = fm_action_trash_fallback(app, paths, 3U);
	expect(error == 0, "again: the mixed task starts");
	finish();
	expect(exists(trashed) && exists(info) && exists(inner), "again: what was in the trash stays");
	expect(!exists(beside), "again: the other file goes");
	expect(app->undo.undo_count == 1, "again: only that is to undo");

	/* The folder still goes back where it was. */
	restore_one(trashed);
	expect(holds_path(at("work/folder/f"), "inside"), "again: put back in its first place");
}
