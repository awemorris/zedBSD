/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check that the file manager's operations and their undo and redo
 * (userland/desktop/files/actions.c, undo.c and task.c, unchanged) never
 * lose a file's contents and only record what was carried out.  The window
 * is not there: the calls that would draw it are stubbed.
 *
 * The argument is a directory below build/tmp; each case makes a new one in
 * it and nothing is removed by the check itself.
 */

#include "userland/desktop/files/files.h"

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PATH_SIZE 4096

/* The number of failed checks, and the directory the cases are made in. */
static int failures;
static char base_folder[PATH_SIZE];

/* The directory of the case that runs, the window it runs in, and the last message shown. */
static char root[PATH_SIZE];
static struct fm_app *app;
static struct fm_tab tab;
static char message[8192];

static void begin(const char *name);
static void put(const char *name, const char *content);
static const char *at(const char *name);
static void expect(int condition, const char *what);
static void survives(const char *content);
static int find_content(const char *folder, const char *content);
static int holds(const char *name, const char *content);
static void finish(void);
static void check_rename_undo(void);
static void check_redo(void);
static void check_cancel_record(void);
static void check_replace_undo(void);
static void check_stayed(void);
static void check_failures_told(void);
static void check_pair_answers(void);
static void check_release_replace(void);
static void check_replace_forever_dialog(void);
static void check_long_error_message(void);
static void check_mounts_told(void);
static const char *told(unsigned kind, unsigned errors, unsigned mounts, const char *path);

/* The window's and the log's calls, which do nothing here. */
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
	const char *pattern,
	const char *typed)
{
	(void)window;
	(void)kl_tr_format(message, sizeof(message), pattern, typed, (const char *)NULL);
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

/* Runs every case; the last line is PASS or FAIL. */
int
main(
	int argc,
	char **argv)
{
	char *resolved;
	char *below;

	/* The directory for the cases, which must be below build/tmp. */
	if (argc != 2)
		return 2;
	resolved = realpath(argv[1], NULL);
	if (resolved == NULL)
		return 2;
	below = strstr(resolved, "/build/tmp/");
	if (below == NULL) {
		printf("FAIL %s is not below build/tmp\n", resolved);
		return 2;
	}

	/* The cases are made there. */
	snprintf(base_folder, sizeof(base_folder), "%s", resolved);
	free(resolved);
	unsetenv("XDG_DATA_HOME");

	/* The cases. */
	check_rename_undo();
	check_redo();
	check_cancel_record();
	check_replace_undo();
	check_stayed();
	check_failures_told();
	check_pair_answers();
	check_release_replace();
	check_replace_forever_dialog();
	check_long_error_message();
	check_mounts_told();

	/* Tells how it went. */
	if (failures != 0) {
		printf("FAIL %d\n", failures);
		return 1;
	}

	/* Succeeded. */
	printf("PASS\n");
	return 0;
}

/* Undoing a rename after a new file took the old name keeps both files. */
static void
check_rename_undo(void)
{
	char *from[1];
	char *to[1];

	begin("rename-undo");
	put("report2", "the old report");
	put("report", "the new report");
	from[0] = strdup(at("report"));
	to[0] = strdup(at("report2"));
	fm_undo_push(&app->undo, FM_UNDO_RENAME, 1, from, to);
	free(from[0]);
	free(to[0]);
	fm_action_undo(app, 0);
	finish();
	survives("the old report");
	survives("the new report");
	expect(message[0] != '\0', "the undo says why it did nothing");
}

/* A redo does not replace a file made at its destination after the undo. */
static void
check_redo(void)
{
	char *from[1];
	char *to[1];

	begin("redo");
	put("report2", "the old report");
	from[0] = strdup(at("report"));
	to[0] = strdup(at("report2"));
	fm_undo_push(&app->undo, FM_UNDO_RENAME, 1, from, to);
	free(from[0]);
	free(to[0]);
	fm_action_undo(app, 0);
	finish();
	expect(holds("report", "the old report"), "the undo renames back");
	put("report2", "a newer file");
	fm_action_undo(app, 1);
	finish();
	survives("the old report");
	survives("a newer file");
}

/* A replacing move cancelled while it is planned records nothing. */
static void
check_cancel_record(void)
{
	char *sources[2];

	begin("cancel-record");
	put("a/x", "A");
	put("a/y", "B");
	put("dst/x", "old x");
	put("dst/y", "old y");
	sources[0] = strdup(at("a/x"));
	sources[1] = strdup(at("a/y"));
	fm_action_transfer(app, FM_TASK_MOVE, sources, 2U, at("dst"));
	fm_action_collision_all(app);
	fm_action_collision(app, FM_COLLISION_REPLACE);
	expect(app->task_count == 1, "the move waits in the queue");
	while (app->tasks[0]->source_index < 1U && app->tasks[0]->state == FM_TASK_PLANNING)
		fm_task_step(app->tasks[0], 0U);
	fm_task_cancel(app->tasks[0]);
	finish();
	expect(app->undo.undo_count == 0, "nothing is recorded");
	fm_action_undo(app, 0);
	finish();
	survives("A");
	survives("B");
	survives("old x");
	survives("old y");
	free(sources[0]);
	free(sources[1]);
}

/* A replacing move undone puts both items back. */
static void
check_replace_undo(void)
{
	char *sources[1];

	begin("replace-undo");
	put("a/x", "A");
	put("dst/x", "old x");
	sources[0] = strdup(at("a/x"));
	fm_action_transfer(app, FM_TASK_MOVE, sources, 1U, at("dst"));
	fm_action_collision(app, FM_COLLISION_REPLACE);
	finish();
	expect(holds("dst/x", "A"), "the source takes the name");
	fm_action_undo(app, 0);
	finish();
	expect(holds("a/x", "A") && holds("dst/x", "old x"), "both are back");
	fm_action_undo(app, 1);
	finish();
	expect(holds("dst/x", "A"), "the redo moves it again");
	survives("old x");
	free(sources[0]);
}

/* An item already in the destination is no part of the change undone. */
static void
check_stayed(void)
{
	char *sources[2];

	begin("stayed");
	put("dst/y", "Y");
	put("a/x", "A");
	sources[0] = strdup(at("dst/y"));
	sources[1] = strdup(at("a/x"));
	fm_action_transfer(app, FM_TASK_MOVE, sources, 2U, at("dst"));
	finish();
	message[0] = '\0';
	fm_action_undo(app, 0);
	finish();
	expect(holds("a/x", "A") && holds("dst/y", "Y"), "the moved one goes back, the other stays");
	expect(message[0] == '\0', "nothing is complained about");
	free(sources[0]);
	free(sources[1]);
}

/* A move that could not take two items says how many, and records nothing. */
static void
check_failures_told(void)
{
	char *sources[2];
	int differs;

	begin("failures-told");
	put("a/x", "A");
	put("a/y", "B");
	sources[0] = strdup(at("a/x"));
	sources[1] = strdup(at("a/y"));
	fm_action_transfer(app, FM_TASK_MOVE, sources, 2U, at("dst"));
	while (app->tasks[0]->source_index < 2U && app->tasks[0]->state == FM_TASK_PLANNING)
		fm_task_step(app->tasks[0], 0U);
	put("dst/x", "late x");
	put("dst/y", "late y");
	finish();
	differs = strncmp(message, "Couldn't finish: 2 problems, first", 34U);
	expect(differs == 0, "the count is told");
	expect(app->undo.undo_count == 0, "nothing is recorded");
	expect(holds("a/x", "A") && holds("a/y", "B"), "both stay");
	free(sources[0]);
	free(sources[1]);
}

/*
 * "Replace all" stops at a source that would replace what an earlier one
 * puts there, and that one keeps both.
 */
static void
check_pair_answers(void)
{
	char *sources[3];
	int index;

	begin("pair-answers");
	mkdir(at("b"), 0755);
	put("a/x", "A");
	put("a/y", "Y");
	put("b/x", "B");
	put("dst/x", "old x");
	put("dst/y", "old y");
	sources[0] = strdup(at("a/x"));
	sources[1] = strdup(at("a/y"));
	sources[2] = strdup(at("b/x"));
	fm_action_transfer(app, FM_TASK_MOVE, sources, 3U, at("dst"));
	expect(app->dialog == FM_DIALOG_COLLISION && app->collision_index == 0U, "the first is asked");
	fm_action_collision_all(app);
	fm_action_collision(app, FM_COLLISION_REPLACE);
	expect(app->dialog == FM_DIALOG_COLLISION && app->collision_index == 2U && app->collision_all == 0, "the pair is asked by itself");
	fm_action_collision(app, FM_COLLISION_REPLACE);
	expect(app->dialog == FM_DIALOG_NONE && app->task_count == 1U, "the move starts");
	finish();
	expect(holds("dst/x", "A") && holds("dst/y", "Y") && holds("dst/x 2", "B"), "each arrives");
	survives("old x");
	survives("old y");
	for (index = 0; index < 3; index++)
		free(sources[index]);
}

/* The window closed while a replacing copy is under way puts the item back. */
static void
check_release_replace(void)
{
	char *sources[1];
	char block[4096];
	FILE *file;
	int index;

	begin("release-replace");
	put("dst/big", "old");
	file = fopen(at("a/big"), "w");
	if (file == NULL) {
		printf("FAIL cannot write a large file\n");
		exit(1);
	}

	/* A few chunks of it. */
	memset(block, 'B', sizeof(block));
	for (index = 0; index < 256; index++)
		fwrite(block, 1U, sizeof(block), file);
	fclose(file);
	sources[0] = strdup(at("a/big"));
	fm_action_transfer(app, FM_TASK_COPY, sources, 1U, at("dst"));
	fm_action_collision(app, FM_COLLISION_REPLACE);
	expect(app->task_count == 1, "the copy waits in the queue");
	while (app->tasks[0]->copy_in < 0 && fm_task_step(app->tasks[0], 0U) != 0)
		continue;
	expect(app->tasks[0]->copy_in >= 0, "the copy is under way");
	fm_actions_release(app);
	expect(holds("dst/big", "old"), "the item is back");
	free(sources[0]);
	free(app);
	app = NULL;
}

/* Replacing without a trash prompts a permanent-delete dialog, keeps both on Enter, and deletes on confirmation. */
static void
check_replace_forever_dialog(void)
{
	char *sources[2];
	struct stat st;

	/* First confirm Enter defaults to Keep Both on the second dialog screen. */
	begin("replace-forever-enter");
	put("dst/x", "old enter");
	put("a/x", "new enter");
	chmod(at("home"), 0500);
	sources[0] = strdup(at("a/x"));
	fm_action_transfer(app, FM_TASK_COPY, sources, 1U, at("dst"));
	expect(app->dialog == FM_DIALOG_COLLISION && app->collision_forever == 0, "first screen shown");
	fm_action_collision(app, FM_COLLISION_REPLACE);
	expect(app->dialog == FM_DIALOG_COLLISION && app->collision_forever == 1 && app->task_count == 0, "second screen shown before starting");
	fm_action_confirm(app, 1);
	finish();
	chmod(at("home"), 0755);
	expect(holds("dst/x", "old enter") && holds("dst/x 2", "new enter"), "Enter keeps both on second screen");
	free(sources[0]);

	/* Confirm Delete and Replace on move, and undo moves new back without restoring deleted old. */
	begin("replace-forever-move-undo");
	put("dst/x", "old move");
	put("a/x", "new move");
	chmod(at("home"), 0500);
	sources[0] = strdup(at("a/x"));
	fm_action_transfer(app, FM_TASK_MOVE, sources, 1U, at("dst"));
	fm_action_collision(app, FM_COLLISION_REPLACE);
	expect(app->collision_forever == 1, "switched to permanent-delete screen");
	fm_action_collision(app, FM_COLLISION_REPLACE);
	finish();
	chmod(at("home"), 0755);
	expect(holds("dst/x", "new move"), "moved item replaced old");
	expect(app->undo.undo_count == 1 && app->undo.undo[0].replaced == NULL, "move recorded without replaced item");
	fm_action_undo(app, 0);
	finish();
	expect(holds("a/x", "new move") && lstat(at("dst/x"), &st) != 0, "undo moves item back and does not restore deleted");
	free(sources[0]);

	/* Copy onto a disk with no trash records no undo when no trash exists anywhere. */
	begin("replace-forever-copy-no-undo");
	put("dst/x", "old copy");
	put("dst/y", "old y");
	put("a/x", "new copy");
	put("a/y", "new y");
	chmod(at("home"), 0500);
	sources[0] = strdup(at("a/x"));
	sources[1] = strdup(at("a/y"));
	fm_action_transfer(app, FM_TASK_COPY, sources, 2U, at("dst"));
	fm_action_collision_all(app);
	fm_action_collision(app, FM_COLLISION_REPLACE);
	expect(app->collision_forever == 1 && app->collision_all == 1, "apply-to-all kept on second screen");
	fm_action_collision(app, FM_COLLISION_REPLACE);
	finish();
	chmod(at("home"), 0755);
	expect(holds("dst/x", "new copy") && holds("dst/y", "new y"), "apply-to-all replaced both items");
	expect(app->undo.undo_count == 0, "copy without trash records no undo");
	free(sources[0]);
	free(sources[1]);
}

/* Long paths in failure status messages are shortened in the middle so the failure reason stays visible. */
static void
check_long_error_message(void)
{
	char long_dir[512];
	char long_file[560];
	char *sources[1];
	const char *reason;

	begin("long-error-message");
	memset(long_dir, 'x', 200U);
	long_dir[200] = '\0';
	mkdir(at(long_dir), 0755);
	snprintf(long_file, sizeof(long_file), "%s/locked_target_file.txt", long_dir);
	put(long_file, "secret");
	chmod(at(long_file), 0000);
	sources[0] = strdup(at(long_file));
	fm_action_transfer(app, FM_TASK_COPY, sources, 1U, at("dst"));
	finish();
	chmod(at(long_file), 0644);
	reason = strerror(EACCES);
	expect(strlen(message) < 160U, "status message fits in 160 bytes");
	expect(strstr(message, "\xe2\x80\xa6") != NULL, "long path shortened with UTF-8 ellipsis");
	expect(strstr(message, reason) != NULL, "failure reason remains visible");
	free(sources[0]);
}

/* What stayed because it is on another disk is told by its name and the reason; any other refusal keeps its words. */
static void
check_mounts_told(void)
{
	char name[256];
	char path[300];
	const char *text;

	begin("mounts-told");
	expect(strcmp(told(FM_TASK_DELETE, 1U, 1U, "/a/inside"), "\"inside\" is on another disk and was not deleted.") == 0, "one not deleted");
	expect(strcmp(told(FM_TASK_DELETE, 3U, 3U, "/a/inside"), "\"inside\" and 2 more are on other disks and were not deleted.") == 0, "three not deleted");
	expect(strcmp(told(FM_TASK_MOVE, 1U, 1U, "/a/inside"), "\"inside\" is on another disk and is still in its old place.") == 0, "one not moved");
	expect(strcmp(told(FM_TASK_TRASH, 2U, 2U, "/a/inside"), "\"inside\" and 1 more are on other disks and are still in their old places.") == 0, "two not trashed");
	expect(strcmp(told(FM_TASK_DELETE, 2U, 1U, "/a/inside"), "Couldn't finish: 2 problems, first inside: it is on another disk") == 0, "a mount and another failure");

	/* The same error from anything else. */
	text = told(FM_TASK_DELETE, 1U, 0U, "/a/inside");
	expect(strstr(text, strerror(EBUSY)) != NULL && strstr(text, "disk") == NULL, "a busy item keeps its words");

	/* A long name gives way to the words. */
	memset(name, 'x', 255U);
	name[255] = '\0';
	snprintf(path, sizeof(path), "/a/%s", name);
	text = told(FM_TASK_DELETE, 2U, 2U, path);
	expect(strlen(text) < 160U && strstr(text, "\xe2\x80\xa6") != NULL, "a long name is shortened");
	expect(strstr(text, "and 1 more are on other disks and were not deleted.") != NULL, "its words stay whole");
}

/* The message of an operation that ends with failures of EBUSY, so many of them mounts. */
static const char *
told(
	unsigned kind,
	unsigned errors,
	unsigned mounts,
	const char *path)
{
	struct fm_task *task;
	char *sources[1];

	/* An operation about a file (a link takes a free name, so none is asked about), with the failures put in it before it ends. */
	put("a/one", "1");
	sources[0] = strdup(at("a/one"));
	message[0] = '\0';
	fm_action_transfer(app, FM_TASK_LINK, sources, 1U, at("dst"));
	task = app->tasks[0];
	while (task->state == FM_TASK_PLANNING)
		fm_task_step(task, 0U);
	task->kind = kind;
	task->error = EBUSY;
	task->error_count = errors;
	task->mount_count = mounts;
	task->error_mount = mounts != 0U;
	snprintf(task->error_path, sizeof(task->error_path), "%s", path);
	finish();
	free(sources[0]);
	return message;
}

/* Makes a new directory for a case, with HOME and the folders in it, and a new window. */
static void
begin(
	const char *name)
{
	char pattern[PATH_SIZE + 64];
	const char *made;

	/* The case's own directory. */
	snprintf(pattern, sizeof(pattern), "%s/%s-XXXXXX", base_folder, name);
	made = mkdtemp(pattern);
	if (made == NULL) {
		printf("FAIL cannot make %s\n", pattern);
		exit(1);
	}

	/* The folders every case may use, and HOME for the trash. */
	snprintf(root, sizeof(root), "%s", made);
	mkdir(at("home"), 0755);
	mkdir(at("a"), 0755);
	mkdir(at("dst"), 0755);
	setenv("HOME", at("home"), 1);

	/* The window of the case before goes, and a new one starts. */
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

/* Runs the queued operations to their end. */
static void
finish(void)
{
	while (app->task_count != 0)
		fm_actions_tick(app);
}

/* Writes a file of the case with the content given. */
static void
put(
	const char *name,
	const char *content)
{
	FILE *file;

	/* The file, written whole. */
	file = fopen(at(name), "w");
	if (file == NULL) {
		printf("FAIL cannot write %s\n", at(name));
		exit(1);
	}

	/* The content goes in it. */
	fputs(content, file);
	fclose(file);
}

/* The path of a name in the case's directory (a few stay valid at once). */
static const char *
at(
	const char *name)
{
	static char paths[8][PATH_SIZE + 256];
	static unsigned next;
	char *path;

	/* The next of the buffers. */
	path = paths[next];
	next = (next + 1U) % 8U;
	snprintf(path, sizeof(paths[0]), "%s/%s", root, name);
	return path;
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
	printf("not held in %s: %s\n", root, what);
	failures++;
}

/* A content must still be in some file of the case. */
static void
survives(
	const char *content)
{
	char what[64];

	snprintf(what, sizeof(what), "content %s survives", content);
	expect(find_content(root, content), what);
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
	char buffer[64];
	FILE *file;
	size_t length;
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
		if (S_ISDIR(status.st_mode)) {
			found = find_content(path, content);
			continue;
		}

		/* A file's bytes, compared whole. */
		file = fopen(path, "r");
		if (file == NULL)
			continue;
		length = fread(buffer, 1U, sizeof(buffer), file);
		fclose(file);
		if (length == strlen(content) && memcmp(buffer, content, length) == 0)
			found = 1;
	}

	/* Reports whether it was found. */
	closedir(directory);
	return found;
}

/* Tells whether the file of a name in the case holds exactly the content. */
static int
holds(
	const char *name,
	const char *content)
{
	char buffer[64];
	FILE *file;
	size_t length;

	/* The file's bytes, compared whole. */
	file = fopen(at(name), "r");
	if (file == NULL)
		return 0;
	length = fread(buffer, 1U, sizeof(buffer), file);
	fclose(file);
	if (length != strlen(content) || memcmp(buffer, content, length) != 0)
		return 0;

	/* It does. */
	return 1;
}
