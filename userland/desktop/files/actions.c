/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The file operations of files as the user asks for them: cut,
 * copy and paste, duplicate, move to the trash, delete, put back, empty the
 * trash, new folder, rename, undo and redo.
 *
 * The keyboard, the menus and the buttons all call these.  The ones that
 * take time start a task (task.c), which runs on the thread of the
 * operations (task-run.c), or without one a slice at a time in the main
 * loop (fm_actions_tick); when it finishes, its outcome is recorded for
 * undo, the folder is read again and what the task made is selected.
 *
 * A copy or a move first has its names looked at: whether the destination
 * already has one, and, after each answer about such a name, what to ask
 * next.  A look runs on the thread of the operations too, so that a folder
 * that does not answer holds no window; without the thread it runs where it
 * is asked for.
 */

#include "files.h"
#include "mounts.h"
#include "work.h"

#include "userland/desktop/typed-log.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* How long the tasks may run in one round of the main loop, in milliseconds. */
#define ACTIONS_BUDGET_MS	12U

/* How often a running task's progress is drawn, in milliseconds. */
#define ACTIONS_PROGRESS_MS	150U

/* How long one wait for a look's end lasts before the next, when the window closes, in milliseconds. */
#define ACTIONS_RELEASE_WAIT_MS	1000U

/* How long a task or a look just started is waited for, so that a quick one shows its outcome in the same frame, in milliseconds. */
#define ACTIONS_START_WAIT_MS	20U

/* The name a new folder gets. */
#define ACTIONS_NEW_FOLDER	"untitled folder"

/* How many bytes the status pill's line of a failure takes in English. */
#define ACTIONS_ENGLISH_MESSAGE	160U

/* The answer of a look when no question was answered yet: the first look at a task's names. */
#define ACTIONS_LOOK_NONE	0xffffffffU

/*
 * One look at the names a held task would take: the answer given first
 * (ACTIONS_LOOK_NONE at the start), then what to ask next.  The job's own
 * until it is done.
 */
struct actions_look {
	struct fm_task *task;
	unsigned answer;
	size_t index;
	int all;
	int forever;		/* in: on the second card; out: the second card is wanted */
	size_t next;		/* out: the source to ask about, or the count for none */
	int merge;
	int doubled;
	size_t left;
	int error;		/* out: the first merge that failed, and its folder */
	char error_path[FM_PATH_MAX];
};

static int actions_start(struct fm_app *app, unsigned kind, char *const *sources, size_t count, const char *destination, int undoing);
static void actions_queue(struct fm_app *app, struct fm_task *task);
static int actions_cut_pending(const struct fm_app *app);
static int actions_collision_target(const struct fm_task *task, size_t index, char *target, size_t size);
static size_t actions_collision_next(const struct fm_task *task, size_t from);
static void actions_collision_ask(struct fm_app *app);
static unsigned actions_collision_default(const struct fm_app *app);
static int actions_make(struct fm_app *app, unsigned kind, char *const *sources, size_t count, const char *destination, int undoing, struct fm_task **made);
static void actions_send(struct fm_app *app, struct fm_task *task);
static void actions_look_next(struct fm_app *app);
static void actions_look_start(struct fm_app *app, const struct actions_look *asked);
static void actions_look_job(struct fm_work *work, void *record);
static void actions_look_take(struct fm_app *app);
static void actions_look_apply(struct fm_app *app, const struct actions_look *look);
static void actions_look_run(struct actions_look *look);
static void actions_look_answer(struct actions_look *look);
static void actions_look_merge(struct actions_look *look);
static struct fm_task *actions_redo_pairs(struct fm_app *app, unsigned kind, char *const *from, char *const *to, size_t count);
static void actions_failed_words(unsigned kind, char *text, size_t size);
static size_t actions_message_limit(const struct fm_app *app);
static void actions_finish(struct fm_app *app, struct fm_task *task);
static void actions_record(struct fm_app *app, struct fm_task *task);
static void actions_record_folders(struct fm_app *app, const struct fm_task *task, size_t owner, int all_failed);
static void actions_drop_empty_folder(const char *path);
static void actions_select_after(struct fm_app *app, char *const *paths, size_t count);
static void actions_ask(struct fm_app *app, unsigned dialog, char **paths, size_t count);
static void actions_ask_server(struct fm_app *app, char *const *paths, size_t count);
static int actions_server_refusal(char *const *paths, size_t count, size_t *refused);
static void actions_clear_recents_now(struct fm_app *app);
static void actions_undo_item(struct fm_app *app, struct fm_undo_item *item, int redo);
static void actions_undo_replaced(struct fm_app *app, const struct fm_undo_item *item, int redo, const char *trash);
static int actions_undo_possible(const struct fm_undo_item *item, int redo);
static void actions_parent(const char *path, char *parent, size_t size);
static void actions_mount_message(const struct fm_task *task, const char *name, char *out, size_t size);
static void actions_format_path_message(char *out, size_t out_size, const char *prefix, const char *path, const char *suffix);
static void actions_error(struct fm_app *app, const char *what, int error, const char *path);

/*
 * Puts the selected items on the clipboard, to be copied (or, with cut,
 * moved) at the paste.
 */
void
fm_action_copy(
	struct fm_app *app,
	int cut)
{
	const char *pattern;
	char message[512];
	char items[32];
	char **paths;
	unsigned mode;
	size_t count;
	int error;

	/* The selection's paths. */
	error = fm_selected_paths(app, &paths, &count);
	if (error != 0 || count == 0) {
		fm_paths_free(paths, count);
		return;
	}

	/* On the clipboard, to be copied or moved. */
	mode = FM_CLIP_COPY;
	pattern = kl_tr("Copied {1}");
	if (cut != 0) {
		mode = FM_CLIP_CUT;
		pattern = kl_tr("Cut {1}");
	}

	/* The paths go on the clipboard. */
	error = fm_clip_set(mode, paths, count);
	if (error != 0) {
		actions_error(app, "Couldn't use the clipboard", error, "");
		fm_paths_free(paths, count);
		return;
	}

	/* Cut items are drawn faded until the paste. */
	fm_ui_reload(app, fm_ui_tab(app));

	/* Said in the status pill and the log. */
	fm_dir_items_text((long)count, items, sizeof(items));
	(void)kl_tr_format(message, sizeof(message), pattern, items, (const char *)NULL);
	fm_ui_message(app, message);
	fm_log("CLIPBOARD mode=%u items=%lu", mode, (unsigned long)count);
	fm_paths_free(paths, count);
}

/*
 * Pastes the clipboard into the folder shown: a copy, or a move for a cut
 * (the clipboard is then emptied).
 */
void
fm_action_paste(
	struct fm_app *app)
{
	const char *folder;
	struct fm_task *task;
	char **paths;
	unsigned mode;
	size_t count;
	int pending;
	int error;

	/* Only into a folder. */
	folder = fm_current_folder(app);
	if (folder == NULL)
		return;

	/* The clipboard. */
	error = fm_clip_get(&mode, &paths, &count);
	if (error != 0 || mode == FM_CLIP_NONE) {
		fm_paths_free(paths, count);
		fm_ui_message(app, "Nothing to paste");
		return;
	}

	/*
	 * A cut moves (once): the clipboard is emptied when the move is
	 * queued, which waits for the answers when names are taken (Esc on
	 * that question keeps the clipboard).  Until then the same cut is not
	 * pasted again: it would move the same items twice.  A copy copies.
	 */
	if (mode == FM_CLIP_CUT) {
		pending = actions_cut_pending(app);
		if (pending != 0) {
			fm_paths_free(paths, count);
			fm_ui_message(app, "These items are already being moved");
			return;
		}

		/* The task keeps the clipboard's paths, to know its cut by. */
		error = actions_make(app, FM_TASK_MOVE, paths, count, folder, 0, &task);
		if (error == 0) {
			task->cut_paths = paths;
			task->cut_count = count;
			actions_send(app, task);
			return;
		}
	} else {
		(void)actions_start(app, FM_TASK_COPY, paths, count, folder, 0);
	}

	/* The clipboard's paths are not needed any more. */
	fm_paths_free(paths, count);
}

/*
 * Duplicates the selected items beside themselves ("name copy").
 */
void
fm_action_duplicate(
	struct fm_app *app)
{
	const char *folder;
	char **paths;
	size_t count;
	int error;

	/* The selection, in the folder shown. */
	folder = fm_current_folder(app);
	error = fm_selected_paths(app, &paths, &count);
	if (folder == NULL || error != 0 || count == 0) {
		fm_paths_free(paths, count);
		return;
	}

	/* A duplicate task into the same folder. */
	(void)actions_start(app, FM_TASK_DUPLICATE, paths, count, folder, 0);
	fm_paths_free(paths, count);
}

/*
 * Moves the selected items to the trash (in the trash itself, Delete asks
 * to delete them for good instead).
 */
void
fm_action_trash(
	struct fm_app *app)
{
	struct fm_tab *tab;
	char **paths;
	size_t count;
	int error;

	/* In the trash, removing is for good and is asked about. */
	tab = fm_ui_tab(app);
	if (tab->history[tab->history_index].location.kind == FM_LOCATION_TRASH) {
		fm_action_delete(app);
		return;
	}

	/* The selection. */
	error = fm_selected_paths(app, &paths, &count);
	if (error != 0 || count == 0) {
		fm_paths_free(paths, count);
		return;
	}

	/* Each item its own way. */
	fm_action_trash_paths(app, paths, count);
	fm_paths_free(paths, count);
}

/*
 * Throws items away, each by where it is: a cloud item to its service's
 * trash, an item of a mounted server of Remote Files (which has no trash)
 * only after the question whether to delete it for good, and the others to a
 * trash of this computer.  The caller keeps the paths.
 */
void
fm_action_trash_paths(
	struct fm_app *app,
	char *const *paths,
	size_t count)
{
	char trash[FM_PATH_MAX];
	char **local_paths;
	char **cloud_paths;
	char **server_paths;
	size_t local_count;
	size_t cloud_count;
	size_t server_count;
	size_t index;
	int cloud;
	int side;
	int error;

	/* Nothing to throw away. */
	if (paths == NULL || count == 0U)
		return;

	/* One table for each way. */
	local_paths = calloc(count, sizeof(local_paths[0]));
	cloud_paths = calloc(count, sizeof(cloud_paths[0]));
	server_paths = calloc(count, sizeof(server_paths[0]));
	if (local_paths == NULL || cloud_paths == NULL || server_paths == NULL) {
		free(local_paths);
		free(cloud_paths);
		free(server_paths);
		fm_ui_message(app, "Out of memory");
		return;
	}

	/* The cloud's own answer first, then the servers'; anything else is this computer's. */
	local_count = 0U;
	cloud_count = 0U;
	server_count = 0U;
	for (index = 0U; index < count; index++) {
		cloud = 0;
		if (app->cloud_inside != NULL && app->cloud_trash != NULL)
			cloud = app->cloud_inside(app, paths[index]);
		if (cloud != 0) {
			cloud_paths[cloud_count] = paths[index];
			cloud_count++;
			continue;
		}
		side = fm_mounts_server(paths[index]);
		if (side != FM_SIDE_ELSEWHERE) {
			server_paths[server_count] = paths[index];
			server_count++;
			continue;
		}
		local_paths[local_count] = paths[index];
		local_count++;
	}

	/* This computer's trash. */
	if (local_count > 0U) {
		error = fm_trash_path(trash, sizeof(trash));
		if (error != 0)
			actions_error(app, "There is no trash", error, "");
		else
			(void)actions_start(app, FM_TASK_TRASH, local_paths, local_count, trash, 0);
	}

	/* The service's trash. */
	if (cloud_count > 0U)
		(void)app->cloud_trash(app, cloud_paths, cloud_count);

	/* The question about the servers' items. */
	if (server_count > 0U)
		actions_ask_server(app, server_paths, server_count);

	free(local_paths);
	free(cloud_paths);
	free(server_paths);
}

/*
 * Falls back to moving cloud items into the user's home trash by copying,
 * syncing, and unlinking when the sync daemon cannot trash them directly.
 */
int
fm_action_trash_fallback(
	struct fm_app *app,
	char *const *paths,
	size_t count)
{
	char trash[FM_PATH_MAX];
	int error;

	/* Ignores empty fallback lists. */
	if (app == NULL || paths == NULL || count == 0U)
		return 0;

	/* Resolves the home trash directory before queueing the fallback task. */
	error = fm_trash_path(trash, sizeof(trash));
	if (error != 0) {
		actions_error(app, "There is no trash", error, "");
		return error;
	}

	/* Runs the normal copy-then-unlink trash task. */
	return actions_start(app, FM_TASK_TRASH, paths, count, trash, 0);
}

/*
 * Asks whether to delete the selected items for good (Shift+Delete).  A
 * server's read-only item and a server's mount itself are refused without the
 * question.
 */
void
fm_action_delete(
	struct fm_app *app)
{
	char **paths;
	size_t count;
	size_t index;
	int side;
	int error;

	/* The selection, handed to the question. */
	error = fm_selected_paths(app, &paths, &count);
	if (error != 0 || count == 0) {
		fm_paths_free(paths, count);
		return;
	}

	/* A server's item that cannot go is told of, and nothing is asked. */
	for (index = 0U; index < count; index++) {
		side = fm_mounts_server(paths[index]);
		if (side != FM_SIDE_READ_ONLY && side != FM_SIDE_MOUNT)
			continue;
		error = EBUSY;
		if (side == FM_SIDE_READ_ONLY)
			error = EROFS;
		actions_error(app, "Couldn't delete", error, paths[index]);
		fm_paths_free(paths, count);
		return;
	}

	/* The question, which takes the paths over. */
	actions_ask(app, FM_DIALOG_DELETE, paths, count);
}

/*
 * Asks whether to empty the trash.
 */
void
fm_action_empty_trash(
	struct fm_app *app)
{
	struct fm_listing listing;
	char **paths;
	size_t index;

	/* The items of every trash (the home trash's and the volumes'). */
	memset(&listing, 0, sizeof(listing));
	(void)fm_dir_read_trash(&listing);
	if (listing.count == 0) {
		fm_dir_free(&listing);
		fm_ui_message(app, "The trash is empty");
		return;
	}

	/* Their paths, handed to the question. */
	paths = calloc(listing.count, sizeof(char *));
	if (paths == NULL) {
		fm_dir_free(&listing);
		return;
	}

	/* The paths are taken from the listing. */
	for (index = 0; index < listing.count; index++) {
		paths[index] = listing.entries[index].path;
		listing.entries[index].path = NULL;
	}

	/* The question, which takes them over. */
	actions_ask(app, FM_DIALOG_EMPTY_TRASH, paths, listing.count);
	fm_dir_free(&listing);
}

/*
 * Asks whether to empty the desktop's recent list (Clear Recents, so a
 * press by mistake is caught by the question): the answer
 * comes to fm_action_confirm.
 */
void
fm_action_clear_recents(
	struct fm_app *app)
{
	struct fm_tab *tab;

	/* The question, about as many items as Recents shows (no paths). */
	tab = fm_ui_tab(app);
	actions_ask(app, FM_DIALOG_CLEAR_RECENTS, NULL, tab->listing.count);
}

/*
 * Answers the question asked: a confirmed delete or empty trash starts its
 * task; otherwise nothing happens.
 */
void
fm_action_confirm(
	struct fm_app *app,
	int confirmed)
{
	unsigned dialog;
	size_t refused;
	int error;

	/* A question about a taken name: Enter merges two folders or keeps both, Esc stops the operation. */
	if (app->dialog == FM_DIALOG_COLLISION) {
		if (confirmed != 0)
			fm_action_collision(app, actions_collision_default(app));
		else
			fm_action_collision_cancel(app);
		return;
	}

	/* A question whether to mount a device: Enter mounts, Esc does not. */
	if (app->dialog == FM_DIALOG_MOUNT) {
		fm_devices_mount_answer(app, confirmed);
		return;
	}

	/* A question whether to clear Recents: the list emptied only when it is answered yes. */
	if (app->dialog == FM_DIALOG_CLEAR_RECENTS) {
		app->dialog = FM_DIALOG_NONE;
		app->dialog_count = 0;
		app->dirty = 1;
		fm_log("DIALOG answer=%d", confirmed);
		if (confirmed != 0)
			actions_clear_recents_now(app);
		return;
	}

	/* The question is over. */
	dialog = app->dialog;
	app->dialog = FM_DIALOG_NONE;
	app->dirty = 1;
	fm_log("DIALOG answer=%d", confirmed);

	/* The servers are asked again: one gone or read-only since the question loses nothing. */
	if (confirmed != 0 && dialog == FM_DIALOG_DELETE_SERVER) {
		error = actions_server_refusal(app->dialog_paths, app->dialog_count, &refused);
		if (error != 0) {
			actions_error(app, "Couldn't delete", error, app->dialog_paths[refused]);
			confirmed = 0;
		}
	}

	/* Confirmed: a delete task over the paths (each trashed item's record goes once its contents are gone). */
	if (confirmed != 0 && dialog != FM_DIALOG_NONE)
		(void)actions_start(app, FM_TASK_DELETE, app->dialog_paths, app->dialog_count, NULL, 0);

	/* The paths asked about are let go. */
	fm_paths_free(app->dialog_paths, app->dialog_count);
	app->dialog_paths = NULL;
	app->dialog_count = 0;
}

/*
 * Puts the selected items of the trash back where they were.
 */
void
fm_action_put_back(
	struct fm_app *app)
{
	struct fm_tab *tab;
	char trash[FM_PATH_MAX];
	char **paths;
	size_t count;
	int error;

	/* Only in the trash. */
	tab = fm_ui_tab(app);
	if (tab->history[tab->history_index].location.kind != FM_LOCATION_TRASH)
		return;

	/* The selection and the trash. */
	error = fm_selected_paths(app, &paths, &count);
	if (error != 0 || count == 0) {
		fm_paths_free(paths, count);
		return;
	}

	/* The trash they are in. */
	error = fm_trash_path(trash, sizeof(trash));
	if (error != 0) {
		fm_paths_free(paths, count);
		return;
	}

	/* A put-back task. */
	(void)actions_start(app, FM_TASK_RESTORE, paths, count, trash, 0);
	fm_paths_free(paths, count);
}

/*
 * Makes a new folder in the folder shown ("untitled folder", numbered
 * when taken), selects it and starts changing its name.
 */
void
fm_action_new_folder(
	struct fm_app *app)
{
	const char *folder;
	char path[FM_PATH_MAX];
	char *paths[1];
	int error;
	int status;

	/* Only in a folder. */
	folder = fm_current_folder(app);
	if (folder == NULL)
		return;

	/* A free name, and the folder. */
	error = fm_unique_name(folder, ACTIONS_NEW_FOLDER, NULL, path, sizeof(path));
	if (error != 0) {
		actions_error(app, "Couldn't make a folder", error, folder);
		return;
	}

	/* The folder itself. */
	status = mkdir(path, 0755);
	if (status != 0) {
		actions_error(app, "Couldn't make a folder", errno, path);
		return;
	}

	/* Recorded for undo; the folder read again with the new one selected, and its name being changed. */
	paths[0] = path;
	fm_undo_push(&app->undo, FM_UNDO_NEW_FOLDER, 1, paths, paths);
	fm_log("NEWFOLDER path=%s", path);
	actions_select_after(app, paths, 1);
	fm_ui_reload(app, fm_ui_tab(app));

	/* The name is changed at once only where the new folder is listed already: a slow folder's old items are not it. */
	if (fm_ui_tab(app)->reading == NULL)
		fm_action_rename_begin(app);
}

/*
 * Keeps the folder an archive was extracted into for undo (to the trash),
 * reads the folder shown again, and selects the new folder when it is
 * shown there.
 */
void
fm_action_extracted(
	struct fm_app *app,
	const char *folder)
{
	const char *current;
	char parent[FM_PATH_MAX];
	char path[FM_PATH_MAX];
	char *paths[1];
	int error;
	int differs;

	/* The path, kept in a buffer of its own for the tables. */
	error = fm_path_copy(path, sizeof(path), folder);
	if (error != 0)
		return;
	paths[0] = path;
	fm_undo_push(&app->undo, FM_UNDO_EXTRACT, 1, paths, paths);
	fm_log("EXTRACT folder=%s", path);

	/* Selected where it is shown; a user who went elsewhere stays there. */
	current = fm_current_folder(app);
	error = fm_path_parent(path, parent, sizeof(parent));
	if (current != NULL && error == 0) {
		differs = strcmp(current, parent);
		if (differs == 0)
			actions_select_after(app, paths, 1);
	}
	fm_ui_reload(app, fm_ui_tab(app));
}

/*
 * Starts changing the name of the item with the cursor (F2): the name is
 * edited in place, its stem selected (not the extension).
 */
void
fm_action_rename_begin(
	struct fm_app *app)
{
	struct fm_tab *tab;
	struct fm_entry *entry;
	const char *dot;
	size_t stem;
	int index;
	int error;

	/* The item: the cursor's, or else the first selected. */
	tab = fm_ui_tab(app);
	index = tab->cursor;
	if (index < 0 || (size_t)index >= tab->listing.count || tab->listing.entries[index].selected == 0)
		index = fm_select_first(tab);
	if (index < 0)
		return;
	entry = &tab->listing.entries[index];

	/* The field over its name, the stem selected (the whole name of a folder or one without an extension). */
	stem = strlen(entry->name);
	dot = strrchr(entry->name, '.');
	if (dot != NULL && dot != entry->name && entry->folder == 0)
		stem = (size_t)(dot - entry->name);
	/* Checks that the path fits before opening the rename field. */
	if (fm_path_copy(app->rename_path, sizeof(app->rename_path), entry->path) != 0) {
		fm_ui_message(app, "Path is too long");
		return;
	}
	error = fm_rename_start(app, entry->name, stem);
	if (error != 0) {
		fm_ui_message(app, "Out of memory");
		return;
	}
	fm_select_only(tab, index);
	app->focus = FM_FOCUS_RENAME;
	app->dirty = 1;
}

/*
 * Ends changing a name: with commit, the item is renamed to what was typed
 * (a name that is empty, has a slash or is taken is refused and said so).
 */
void
fm_action_rename_end(
	struct fm_app *app,
	int commit)
{
	struct stat status;
	char parent[FM_PATH_MAX];
	char target[2 * FM_PATH_MAX + 2];
	char *from[1];
	char *to[1];
	const char *old_name;
	const char *slash;
	int error;
	int taken;
	int same;
	int dot;
	int dots;
	char room[TYPED_LOG_ROOM];
	const char *said;

	/* The editing is over either way. */
	app->focus = FM_FOCUS_CONTENT;
	app->dirty = 1;
	if (commit == 0)
		return;

	/* The same name changes nothing. */
	old_name = strrchr(app->rename_path, '/');
	if (old_name == NULL)
		return;
	old_name++;
	same = strcmp(old_name, app->rename.text);
	if (same == 0)
		return;

	/* A name must be something, without a slash, and not . or .. */
	slash = strchr(app->rename.text, '/');
	dot = strcmp(app->rename.text, ".");
	dots = strcmp(app->rename.text, "..");
	if (app->rename.text[0] == '\0' ||
	    slash != NULL ||
	    dot == 0 ||
	    dots == 0) {
		fm_ui_message(app, "That name can't be used");
		return;
	}

	/* Refuses a name longer than 255 bytes or a target path that does not fit. */
	if (strlen(app->rename.text) >= FM_NAME_MAX) {
		fm_ui_message(app, "Name is too long");
		return;
	}
	if (fm_path_parent(app->rename_path, parent, sizeof(parent)) != 0 ||
	    fm_path_join(target, FM_PATH_MAX, parent, app->rename.text) != 0) {
		fm_ui_message(app, "Path is too long");
		return;
	}
	taken = lstat(target, &status);
	if (taken == 0) {
		fm_ui_message_typed(app, kl_tr("An item named \"{1}\" already exists"), app->rename.text);
		return;
	}

	/* The rename. */
	error = rename(app->rename_path, target);
	if (error != 0) {
		actions_error(app, "Couldn't rename", errno, app->rename_path);
		return;
	}

	/* Recorded for undo, and the folder read again with the item selected under its new name. */
	from[0] = app->rename_path;
	to[0] = target;
	fm_undo_push(&app->undo, FM_UNDO_RENAME, 1, from, to);
	said = typed_log_text(room, target);
	fm_log("RENAME from=%s to=%s", app->rename_path, said);
	actions_select_after(app, to, 1);
	fm_ui_reload(app, fm_ui_tab(app));
}

/*
 * Undoes the newest change (or, with redo, does again the newest undone
 * one); a change the files no longer match is dropped and said so.
 */
void
fm_action_undo(
	struct fm_app *app,
	int redo)
{
	struct fm_undo_item item;
	int taken;
	int possible;

	/* The newest change of the history. */
	taken = fm_undo_take(&app->undo, redo, &item);
	if (taken == 0) {
		fm_ui_message(app, "Nothing to undo or redo");
		return;
	}

	/* The files must still be where the change left them. */
	possible = actions_undo_possible(&item, redo);
	if (possible == 0) {
		fm_ui_message(app, "Can't do that: the items were moved or deleted, or their places are taken");
		fm_undo_item_free(&item);
		return;
	}

	/* Carried out, and kept on the other history; an extraction cannot be done again and is not kept. */
	actions_undo_item(app, &item, redo);
	if (item.kind == FM_UNDO_EXTRACT)
		fm_undo_item_free(&item);
	else if (redo != 0)
		fm_undo_push_item(&app->undo, &item);
	else
		fm_undo_push_redo(&app->undo, &item);
	fm_ui_reload(app, fm_ui_tab(app));
}

/*
 * Stops a running task (the tasks' list's cancel button).
 */
void
fm_action_cancel_task(
	struct fm_app *app,
	int index)
{
	/* Only a task that is there. */
	if (index < 0 || index >= app->task_count)
		return;

	/* It stops, once the call it is in returns; a tick then finishes it. */
	fm_task_stop(app->tasks[index]);

	/* One still waiting for its names to be looked at is stopped, and is not looked at any more. */
	app->tasks[index]->unlooked = 0;
	fm_log("TASK cancel id=%u", app->tasks[index]->id);
	app->dirty = 1;
}

/*
 * Moves the running tasks on for a slice of time and finishes those that
 * are done; returns nonzero while tasks remain.
 */
int
fm_actions_tick(
	struct fm_app *app)
{
	struct fm_task *task;
	int done;
	int more;
	int index;
	int error;

	/* A look at names that ended is taken, unless another question is open. */
	if (app->collision_look != NULL && app->dialog == FM_DIALOG_NONE) {
		done = fm_work_wait(app->collision_look, 0U);
		if (done != 0)
			actions_look_take(app);
	}

	/* The oldest task whose names wait to be looked at has its turn once no task is held. */
	if (app->collision_task == NULL)
		actions_look_next(app);

	/* The oldest task looked at runs (tasks run one after another, as a queue); those still waiting are passed. */
	for (index = 0; index < app->task_count; index++) {
		if (app->tasks[index]->unlooked == 0)
			break;
	}

	/* No task that can run, nothing more to do. */
	if (index == app->task_count)
		return app->task_count;

	/* It moves to the front, where the window shows how far it is. */
	task = app->tasks[index];
	for (; index > 0; index--)
		app->tasks[index] = app->tasks[index - 1];
	app->tasks[0] = task;

	/* A task not started yet goes to the thread of the operations; without the thread it runs here. */
	if (app->operations != NULL && task->work == NULL && task->state == FM_TASK_PLANNING) {
		error = fm_task_begin(task, app->operations);
		if (error == 0)
			(void)fm_work_wait(task->work, ACTIONS_START_WAIT_MS);
	}

	/* Its job's end is taken, or without a job a slice of it is done. */
	more = fm_task_go_on(task, ACTIONS_BUDGET_MS);

	/* A finished one is finished off and leaves the queue. */
	if (more == 0) {
		actions_finish(app, task);
		fm_task_free(task);
		for (index = 1; index < app->task_count; index++)
			app->tasks[index - 1] = app->tasks[index];
		app->task_count--;
		app->dirty = 1;
	}

	/* The progress is drawn now and then. */
	if (app->now >= app->task_drawn_at + ACTIONS_PROGRESS_MS) {
		app->task_drawn_at = app->now;
		app->dirty = 1;
	}

	/* Reports whether tasks remain. */
	return app->task_count;
}

/*
 * Frees what the actions hold: the tasks (stopped), the histories, the
 * question's paths.
 */
void
fm_actions_release(
	struct fm_app *app)
{
	int done;
	int index;

	/*
	 * Every task is told to stop first, so that what they were replacing
	 * goes back; then each is waited for and let go, and the one held for a
	 * question.
	 */
	for (index = 0; index < app->task_count; index++)
		fm_task_stop(app->tasks[index]);
	for (index = 0; index < app->task_count; index++) {
		fm_task_wait(app->tasks[index]);
		fm_task_free(app->tasks[index]);
	}

	/* The queue is empty. */
	app->task_count = 0;

	/* A look at names is waited for, as it reads the held task; then that task goes. */
	if (app->collision_look != NULL) {
		do {
			done = fm_work_wait(app->collision_look, ACTIONS_RELEASE_WAIT_MS);
		} while (done == 0);
		fm_work_drop(app->collision_look);
		app->collision_look = NULL;
	}
	fm_task_free(app->collision_task);
	app->collision_task = NULL;

	/* The histories and the paths kept. */
	fm_undo_free(&app->undo);
	fm_paths_free(app->dialog_paths, app->dialog_count);
	app->dialog_paths = NULL;
	app->dialog_count = 0;
	fm_paths_free(app->select_paths, app->select_count);
	app->select_paths = NULL;
	app->select_count = 0;
}

/*
 * Returns the folder the tab shows, or NULL for a place that is not one
 * folder.
 */
const char *
fm_current_folder(
	struct fm_app *app)
{
	struct fm_tab *tab;
	const struct fm_location *location;

	/* A folder (the home dashboard is not one: its items are cards). */
	tab = fm_ui_tab(app);
	location = &tab->history[tab->history_index].location;
	if (location->kind == FM_LOCATION_FOLDER)
		return location->path;

	/* Another kind of place. */
	return NULL;
}

/*
 * Makes a table of the selected items' paths (allocated; free with
 * fm_paths_free).  Returns 0, or ENOMEM.
 */
int
fm_selected_paths(
	struct fm_app *app,
	char ***paths,
	size_t *count)
{
	struct fm_tab *tab;
	uint64_t bytes;
	size_t index;
	size_t selected;

	/* A table as large as the selection. */
	tab = fm_ui_tab(app);
	*count = 0;
	selected = fm_select_count(tab, &bytes);
	*paths = calloc(selected + 1U, sizeof(char *));
	if (*paths == NULL)
		return ENOMEM;

	/* Each selected entry's path. */
	for (index = 0; index < tab->listing.count; index++) {
		if (tab->listing.entries[index].selected == 0)
			continue;
		(*paths)[*count] = strdup(tab->listing.entries[index].path);
		if ((*paths)[*count] == NULL)
			return ENOMEM;
		(*count)++;
	}

	/* Succeeded: the table is complete. */
	return 0;
}

/* Starts a task over sources into a destination; nonzero when it cannot start. */
static int
actions_start(
	struct fm_app *app,
	unsigned kind,
	char *const *sources,
	size_t count,
	const char *destination,
	int undoing)
{
	struct fm_task *task;
	int error;

	/* The task, when one may be taken now. */
	error = actions_make(app, kind, sources, count, destination, undoing, &task);
	if (error != 0)
		return error;

	/* Its names are looked at, or it is queued at once. */
	actions_send(app, task);

	/* Succeeded: the task runs in the main loop, or waits for its names. */
	return 0;
}

/* Makes the task of an operation, when one may be taken now; nonzero, said in the status pill, when not. */
static int
actions_make(
	struct fm_app *app,
	unsigned kind,
	char *const *sources,
	size_t count,
	const char *destination,
	int undoing,
	struct fm_task **made)
{
	struct fm_task *task;
	int held;

	/* The queue has room for a few tasks, the one held for its names among them. */
	held = 0;
	if (app->collision_task != NULL)
		held = 1;
	if (app->task_count + held >= FM_TASKS) {
		fm_ui_message(app, "Too many operations at once; wait for one to finish");
		return EBUSY;
	}

	/* One question about taken names at a time; while the names are only looked at, another operation is taken. */
	if (app->collision_task != NULL && app->collision_look == NULL) {
		fm_ui_message(app, "Answer the question first");
		return EBUSY;
	}

	/* The task. */
	errno = 0;
	task = fm_task_new(kind, sources, count, destination);
	if (task == NULL) {
		if (errno == ENAMETOOLONG) {
			fm_ui_message(app, "Path is too long");
			return ENAMETOOLONG;
		}
		fm_ui_message(app, "Out of memory");
		return ENOMEM;
	}

	/* How it is recorded when it ends. */
	task->undoing = undoing;

	/* Succeeded: the caller sends it on. */
	*made = task;
	return 0;
}

/*
 * Sends a task on its way: a copy or a move the user asked for has its names
 * looked at first, and waits for the user's answers about the ones its
 * destination already has (an undo or a redo does not ask: it keeps both);
 * any other task is queued.
 */
static void
actions_send(
	struct fm_app *app,
	struct fm_task *task)
{
	struct actions_look asked;
	int waiting;
	int index;

	/* Nothing to ask about. */
	if (task->undoing != 0 || (task->kind != FM_TASK_COPY && task->kind != FM_TASK_MOVE)) {
		actions_queue(app, task);
		return;
	}

	/* A task held for its names, or one made earlier still waiting, goes first. */
	waiting = 0;
	if (app->collision_task != NULL)
		waiting = 1;
	for (index = 0; index < app->task_count; index++) {
		if (app->tasks[index]->unlooked != 0)
			waiting = 1;
	}

	/* This one waits in the queue for its turn to be looked at. */
	if (waiting != 0) {
		task->unlooked = 1;
		app->tasks[app->task_count] = task;
		app->task_count++;
		app->dirty = 1;
		return;
	}

	/* It is held, and its names are looked at. */
	app->collision_task = task;
	app->collision_all = 0;
	memset(&asked, 0, sizeof(asked));
	asked.task = task;
	asked.answer = ACTIONS_LOOK_NONE;
	actions_look_start(app, &asked);
}

/* Puts a task behind the others, to run in the main loop. */
static void
actions_queue(
	struct fm_app *app,
	struct fm_task *task)
{
	const char *destination;
	int same;

	/* Behind the others. */
	app->tasks[app->task_count] = task;
	app->task_count++;
	app->dirty = 1;

	/* The log line the tests wait for. */
	destination = task->destination;
	if (destination[0] == '\0')
		destination = "-";
	fm_log("TASK start id=%u kind=%s items=%lu destination=%s", task->id, fm_task_verb(task->kind), (unsigned long)task->source_count, destination);

	/* A cut's paste is under way now, so the clipboard is emptied, unless something else was put on it meanwhile. */
	if (task->cut_paths != NULL) {
		same = fm_clip_is_cut(task->cut_paths, task->cut_count);
		if (same != 0)
			fm_clip_clear();
	}
}

/*
 * Tells whether a move of the cut now on the clipboard is still on its way
 * to the queue: held for its names (a look or a card) or waiting its turn
 * to be looked at.
 */
static int
actions_cut_pending(
	const struct fm_app *app)
{
	const struct fm_task *task;
	int same;
	int index;

	/* The one held for its names. */
	task = app->collision_task;
	if (task != NULL && task->cut_paths != NULL) {
		same = fm_clip_is_cut(task->cut_paths, task->cut_count);
		if (same != 0)
			return 1;
	}

	/* One waiting for its turn to be looked at. */
	for (index = 0; index < app->task_count; index++) {
		task = app->tasks[index];
		if (task->unlooked == 0 || task->cut_paths == NULL)
			continue;
		same = fm_clip_is_cut(task->cut_paths, task->cut_count);
		if (same != 0)
			return 1;
	}

	/* No move of this cut is on its way. */
	return 0;
}

/* Finds the next source, from an index on, whose name the destination has; the source count when none. */
static size_t
actions_collision_next(
	const struct fm_task *task,
	size_t from)
{
	size_t index;
	int collides;

	/* Each source from there on. */
	for (index = from; index < task->source_count; index++) {
		collides = fm_task_collides(task, index);
		if (collides != 0)
			return index;
	}

	/* None is left. */
	return task->source_count;
}

/* Logs the question shown about the held task's source at collision_index. */
static void
actions_collision_ask(
	struct fm_app *app)
{
	const char *name;
	size_t left;
	int merge;

	/* The log line the tests wait for: which name, and how many conflicts are left with it. */
	name = strrchr(app->collision_task->sources[app->collision_index], '/');
	if (name == NULL)
		name = app->collision_task->sources[app->collision_index];
	else
		name++;
	left = fm_action_collision_left(app);
	merge = app->collision_merge;
	fm_log("DIALOG collision index=%lu name=%s left=%lu merge=%d", (unsigned long)app->collision_index, name, (unsigned long)left, merge);
}

/* Writes what a task of a kind could not do, in the display language, up to the name that follows it. */
static void
actions_failed_words(
	unsigned kind,
	char *text,
	size_t size)
{
	char english[32];

	/* The English of the kind's verb is the key of the words. */
	snprintf(english, sizeof(english), "Couldn't %s", fm_task_verb(kind));
	snprintf(text, size, "%s ", kl_tr(english));
}

/* Finishes a task: its outcome recorded for undo, said when it failed, and the folder read again with what it made selected. */
static void
actions_finish(
	struct fm_app *app,
	struct fm_task *task)
{
	const char *state;
	const char *reason;
	const char *name;
	const char *stays;
	char prefix[512];
	char suffix[512];
	char message[512];
	char stranded_prefix[512];
	char count[16];
	char told[1024];
	size_t message_limit;

	/* The log line the tests wait for. */
	state = "done";
	if (task->state == FM_TASK_CANCELLED)
		state = "cancelled";
	fm_log("TASK done id=%u kind=%s state=%s files=%llu bytes=%llu errors=%u", task->id, fm_task_verb(task->kind), state, (unsigned long long)task->files_done, (unsigned long long)task->bytes_done, task->error_count);

	/* Prepares any stranded-trash prefix first so the failure reason still fits in the status pill. */
	stranded_prefix[0] = '\0';
	if (task->stranded != 0U) {
		if (task->stranded == 1U) {
			snprintf(stranded_prefix, sizeof(stranded_prefix), "%s", kl_tr("The replaced item is in the Trash."));
		} else {
			snprintf(count, sizeof(count), "%u", task->stranded);
			(void)kl_tr_format(stranded_prefix, sizeof(stranded_prefix), kl_tr("{1} replaced items are in the Trash."), count, (const char *)NULL);
		}
	}

	/*
	 * A failure is told: what failed first and why, and how many failures
	 * there were; after a move, that what it did not move is where it was.
	 * Long paths are shortened in the middle so the reason stays visible.
	 */
	message[0] = '\0';
	if (task->error != 0) {
		if (task->error_cloud_link != 0 && task->error == EPERM) {
			snprintf(message, sizeof(message), "%s", kl_tr("Cloud documents cannot be moved. Open them from the cloud website."));
		} else {
			reason = kl_tr(strerror(task->error));
			if (task->error_changed != 0)
				reason = kl_tr("it changed while being copied");
			else if (task->error_mount != 0)
				reason = kl_tr("it is on another disk");
			name = strrchr(task->error_path, '/');
			if (name == NULL)
				name = task->error_path;
			else
				name++;

			/* Only a move leaves something behind. */
			stays = "";
			if (task->kind == FM_TASK_MOVE || task->kind == FM_TASK_TRASH)
				stays = kl_tr(". What was not moved is still in its old place");

			/* Leaves room for any stranded prefix inside the status pill's line. */
			message_limit = actions_message_limit(app);
			if (stranded_prefix[0] != '\0' && strlen(stranded_prefix) + 8U < message_limit)
				message_limit -= strlen(stranded_prefix);

			/* The words for what is on another disk alone, for one failure or for several. */
			snprintf(suffix, sizeof(suffix), ": %s%s", reason, stays);
			if (task->mount_count == task->error_count) {
				actions_mount_message(task, name, message, message_limit);
			} else if (task->error_count > 1U) {
				snprintf(count, sizeof(count), "%u", task->error_count);
				(void)kl_tr_format(prefix, sizeof(prefix), kl_tr("Couldn't finish: {1} problems, first {2}"), count, "", (const char *)NULL);
				actions_format_path_message(message, message_limit, prefix, name, suffix);
			} else if (task->error_changed != 0) {
				actions_failed_words(task->kind, prefix, sizeof(prefix));
				actions_format_path_message(message, message_limit, prefix, name, suffix);
			} else {
				actions_failed_words(task->kind, prefix, sizeof(prefix));
				actions_format_path_message(message, message_limit, prefix, task->error_path, suffix);
			}
		}
	}

	/* A replaced item left in the trash is told first; then the failure. */
	if (stranded_prefix[0] != '\0') {
		snprintf(told, sizeof(told), "%s %s", stranded_prefix, message);
		fm_ui_message(app, told);
	} else if (message[0] != '\0') {
		fm_ui_message(app, message);
	} else if (task->kind == FM_TASK_TRASH && task->state != FM_TASK_CANCELLED && task->step_count == 0U) {
		fm_ui_message(app, "Already in the Trash");
	}

	/* The outcome for undo, unless this was an undo itself. */
	actions_record(app, task);

	/* What the task made or moved is selected once the folder is read again. */
	if (task->kind == FM_TASK_COPY || task->kind == FM_TASK_MOVE || task->kind == FM_TASK_DUPLICATE || task->kind == FM_TASK_LINK || task->kind == FM_TASK_RESTORE)
		actions_select_after(app, task->results, task->source_count);
	fm_ui_reload(app, fm_ui_tab(app));
}

/* Records a finished task's outcome in the undo history (only what succeeded). */
static void
actions_record(
	struct fm_app *app,
	struct fm_task *task)
{
	char **from;
	char **to;
	char **replaced;
	char **part_from;
	char **part_to;
	size_t capacity;
	size_t count;
	size_t part_count;
	size_t part_at;
	size_t index;
	unsigned kind;
	int replacing;
	int done;
	int stayed;
	int error;

	/* An undo is not recorded again, nor a delete (it cannot be undone). */
	if (task->undoing == 1 || task->kind == FM_TASK_DELETE)
		return;

	/* The kind of change. */
	kind = FM_UNDO_COPY;
	if (task->kind == FM_TASK_MOVE)
		kind = FM_UNDO_MOVE;
	else if (task->kind == FM_TASK_TRASH)
		kind = FM_UNDO_TRASH;
	else if (task->kind == FM_TASK_RESTORE)
		kind = FM_UNDO_RESTORE;

	/* Room for every source plus any individually-moved items of a partial failure. */
	capacity = task->source_count + task->step_count + 1U;
	from = calloc(capacity, sizeof(char *));
	to = calloc(capacity, sizeof(char *));
	replaced = calloc(capacity, sizeof(char *));
	count = 0;
	replacing = 0;
	for (index = 0; from != NULL && to != NULL && replaced != NULL && index < task->source_count; index++) {
		done = fm_task_done(task, index);
		if (done == 0) {
			/* Records the items of a partially-failed cross-device move or trash that actually moved. */
			error = fm_task_moved(task, index, &part_from, &part_to, &part_count);
			if (error != 0 || part_count == 0U)
				continue;
			if (task->kind == FM_TASK_TRASH) {
				fm_undo_push(&app->undo, FM_UNDO_MOVE, part_count, part_from, part_to);
				actions_record_folders(app, task, index, 0);
			} else {
				for (part_at = 0U; part_at < part_count && count < capacity; part_at++) {
					from[count] = part_from[part_at];
					to[count] = part_to[part_at];
					replaced[count] = NULL;
					count++;
				}
			}

			free(part_from);
			free(part_to);
			continue;
		}

		if (task->results[index] == NULL)
			continue;

		/* A copy onto a disk with no usable trash (or not known to have one) cannot be undone by moving the copy to the Trash. */
		if ((task->kind == FM_TASK_COPY || task->kind == FM_TASK_DUPLICATE) &&
		    (task->trashless == NULL || task->trashless[index] != 0U))
			continue;

		/* An item already where it was asked to go changed nothing. */
		stayed = strcmp(task->sources[index], task->results[index]);
		if (stayed == 0)
			continue;
		from[count] = task->sources[index];
		to[count] = task->results[index];
		replaced[count] = task->replaced[index];
		if (replaced[count] != NULL)
			replacing = 1;
		count++;
	}

	/* A change with something in it is recorded, with the replaced items and partial-move folders when any. */
	if (count != 0) {
		fm_undo_push(&app->undo, kind, count, from, to);
		if (replacing != 0)
			fm_undo_set_replaced(&app->undo, replaced, count);
		if (task->kind == FM_TASK_MOVE)
			actions_record_folders(app, task, 0U, 1);
	}

	/* The tables; the paths in them are the task's. */
	free(from);
	free(to);
	free(replaced);
}

/* Collects destination folders created by a partially-failed move or trash and attaches them to the newest undo item. */
static void
actions_record_folders(
	struct fm_app *app,
	const struct fm_task *task,
	size_t owner,
	int all_failed)
{
	char **folders;
	size_t folder_count;
	size_t capacity;
	size_t index;

	/* Allocates pointer storage bounded by the per-item limit. */
	capacity = task->step_count;
	if (capacity > FM_UNDO_FOLDERS_MAX)
		capacity = FM_UNDO_FOLDERS_MAX;
	if (capacity == 0U)
		return;
	folders = calloc(capacity, sizeof(char *));
	if (folders == NULL)
		return;

	/* Records created destination folders in creation order up to FM_UNDO_FOLDERS_MAX. */
	folder_count = 0U;
	for (index = 0U; index < task->step_count && folder_count < FM_UNDO_FOLDERS_MAX; index++) {
		if (task->steps[index].kind != FM_STEP_MKDIR || task->steps[index].done == 0)
			continue;

		/* A folder made under a temporary name went to another name in a swap. */
		if (task->steps[index].staged != 0)
			continue;
		if (task->steps[index].target == NULL)
			continue;
		if (all_failed == 0) {
			if (task->steps[index].owner != owner)
				continue;
		} else {
			if (fm_task_done(task, task->steps[index].owner) != 0)
				continue;
		}

		/* Keeps the step's target pointer until fm_undo_set_folders copies it. */
		folders[folder_count] = task->steps[index].target;
		folder_count++;
	}

	if (folder_count != 0U)
		fm_undo_set_folders(&app->undo, folders, folder_count);
	free(folders);
}

/* Keeps paths to select once the folder is read again (NULL entries are left out). */
static void
actions_select_after(
	struct fm_app *app,
	char *const *paths,
	size_t count)
{
	size_t index;

	/* The paths kept before are dropped. */
	fm_paths_free(app->select_paths, app->select_count);
	app->select_paths = NULL;
	app->select_count = 0;

	/* A table for the new ones. */
	app->select_paths = calloc(count + 1U, sizeof(char *));
	if (app->select_paths == NULL)
		return;

	/* Each path that is there, copied. */
	for (index = 0; index < count; index++) {
		if (paths[index] == NULL)
			continue;
		app->select_paths[app->select_count] = strdup(paths[index]);
		if (app->select_paths[app->select_count] == NULL)
			break;
		app->select_count++;
	}
}

/* Asks a question about paths (the table is taken over). */
static void
actions_ask(
	struct fm_app *app,
	unsigned dialog,
	char **paths,
	size_t count)
{
	/* A question asked before is dropped. */
	fm_paths_free(app->dialog_paths, app->dialog_count);

	/* The question and its paths, shown over the window. */
	app->dialog = dialog;
	app->dialog_paths = paths;
	app->dialog_count = count;
	app->dirty = 1;
	fm_log("DIALOG ask=%u items=%lu", dialog, (unsigned long)count);
}

/*
 * Asks whether to delete servers' items for good, when each of them can be;
 * the question takes copies of the paths.
 */
static void
actions_ask_server(
	struct fm_app *app,
	char *const *paths,
	size_t count)
{
	char **copies;
	size_t index;
	size_t refused;
	int error;

	/* Nothing is asked about what cannot be deleted. */
	error = actions_server_refusal(paths, count, &refused);
	if (error != 0) {
		actions_error(app, "Couldn't delete", error, paths[refused]);
		return;
	}

	/* The paths the question keeps. */
	copies = calloc(count, sizeof(copies[0]));
	if (copies == NULL) {
		fm_ui_message(app, "Out of memory");
		return;
	}
	for (index = 0U; index < count; index++) {
		copies[index] = strdup(paths[index]);
		if (copies[index] == NULL) {
			fm_paths_free(copies, count);
			fm_ui_message(app, "Out of memory");
			return;
		}
	}

	/* The question, which takes the copies over. */
	actions_ask(app, FM_DIALOG_DELETE_SERVER, copies, count);
}

/*
 * Tells why servers' items cannot be deleted: 0 when every path is in a
 * server's mount that takes changes, else the reason of the first that is
 * not, whose index is given.
 */
static int
actions_server_refusal(
	char *const *paths,
	size_t count,
	size_t *refused)
{
	size_t index;
	int side;
	int error;

	/* Each path as the servers are now. */
	for (index = 0U; index < count; index++) {
		side = fm_mounts_server(paths[index]);
		error = 0;
		if (side == FM_SIDE_ELSEWHERE)
			error = EIO;
		else if (side == FM_SIDE_MOUNT)
			error = EBUSY;
		else if (side == FM_SIDE_READ_ONLY)
			error = EROFS;
		if (error != 0) {
			*refused = index;
			return error;
		}
	}

	/* Succeeded: every item can be deleted. */
	return 0;
}

/* Carries out the undoing (or redoing) of a change. */
static void
actions_undo_item(
	struct fm_app *app,
	struct fm_undo_item *item,
	int redo)
{
	struct fm_task *task;
	char trash[FM_PATH_MAX];
	char parent[FM_PATH_MAX];
	char **exdev_from;
	char **exdev_to;
	size_t exdev_count;
	size_t index;
	size_t order;
	int status;
	int error;
	int same;

	/* The trash, which several kinds need. */
	error = fm_trash_path(trash, sizeof(trash));
	if (error != 0)
		trash[0] = '\0';
	fm_log("UNDO redo=%d kind=%u items=%lu", redo, item->kind, (unsigned long)item->count);

	/* Each kind of change, backward or forward. */
	switch (item->kind) {
	case FM_UNDO_MOVE:
	case FM_UNDO_RENAME:
		/*
		 * A move that replaced items is redone as a task, after the
		 * items it replaced (put back by the undo) go to the trash again.
		 */
		if (redo != 0 && item->replaced != NULL) {
			actions_undo_replaced(app, item, redo, trash);
			actions_redo_pairs(app, FM_TASK_MOVE, item->from, item->to, item->count);
			break;
		}

		/* Each item back (or forward) by a rename, the newest first going back; EXDEV items batch into one move task. */
		exdev_from = calloc(item->count + 1U, sizeof(char *));
		exdev_to = calloc(item->count + 1U, sizeof(char *));
		exdev_count = 0U;
		for (order = 0; order < item->count; order++) {
			index = order;
			if (redo == 0)
				index = item->count - 1U - order;

			/* An item that was already where it went stays. */
			same = strcmp(item->from[index], item->to[index]);
			if (same == 0)
				continue;

			/* An item goes back into its folder, made again when a merge removed it. */
			if (redo == 0) {
				actions_parent(item->from[index], parent, sizeof(parent));
				(void)fm_ops_mkdir_parents(parent);
			}

			/* The rename, to a path nothing is at. */
			if (redo != 0)
				error = fm_ops_rename_new(item->from[index], item->to[index]);
			else
				error = fm_ops_rename_new(item->to[index], item->from[index]);
			if (error == 0)
				continue;

			/* Any other failure is told; the item stays where it is. */
			if (error != EXDEV) {
				if (redo != 0)
					actions_error(app, "Couldn't redo", error, item->from[index]);
				else
					actions_error(app, "Couldn't undo", error, item->to[index]);
				continue;
			}

			/* Across file systems a rename cannot do it: collected for one batched move task. */
			if (exdev_from == NULL || exdev_to == NULL) {
				fm_ui_message(app, "Out of memory");
				continue;
			}
			if (redo != 0) {
				exdev_from[exdev_count] = item->from[index];
				exdev_to[exdev_count] = item->to[index];
			} else {
				exdev_from[exdev_count] = item->to[index];
				exdev_to[exdev_count] = item->from[index];
			}
			exdev_count++;
		}

		/* Starts one move task for every cross-device item, regardless of FM_TASKS. */
		if (exdev_count != 0U) {
			task = actions_redo_pairs(app, FM_TASK_MOVE, exdev_from, exdev_to, exdev_count);
			if (task != NULL && redo == 0) {
				for (index = 0U; index < item->folder_count; index++)
					(void)fm_task_add_empty_folder(task, item->folders[index]);
			}
		} else if (redo == 0 && item->folder_count != 0U) {
			/* Removes empty created folders deepest-first when all items moved back synchronously. */
			for (index = item->folder_count; index > 0U; index--)
				actions_drop_empty_folder(item->folders[index - 1U]);
		}
		free(exdev_from);
		free(exdev_to);

		/* The items the move replaced come back from the trash to their names. */
		if (redo == 0 && item->replaced != NULL)
			actions_undo_replaced(app, item, redo, trash);

		/* Every item was moved back (or forward). */
		break;
	case FM_UNDO_COPY:
		if (redo != 0) {
			/* The items the copy replaced go to the trash again first. */
			if (item->replaced != NULL)
				actions_undo_replaced(app, item, redo, trash);
			actions_redo_pairs(app, FM_TASK_COPY, item->from, item->to, item->count);
		} else {
			/* The copies go to the trash, then the items they replaced come back (tasks run in order). */
			(void)actions_start(app, FM_TASK_TRASH, item->to, item->count, trash, 1);
			if (item->replaced != NULL)
				actions_undo_replaced(app, item, redo, trash);
		}

		/* The copies are made again, or go to the trash. */
		break;
	case FM_UNDO_TRASH:
		if (redo != 0)
			(void)actions_start(app, FM_TASK_TRASH, item->from, item->count, trash, 1);
		else
			(void)actions_start(app, FM_TASK_RESTORE, item->to, item->count, trash, 1);
		break;
	case FM_UNDO_RESTORE:
		if (redo != 0)
			(void)actions_start(app, FM_TASK_RESTORE, item->from, item->count, trash, 1);
		else
			(void)actions_start(app, FM_TASK_TRASH, item->to, item->count, trash, 1);
		break;
	case FM_UNDO_NEW_FOLDER:
		if (redo != 0) {
			(void)mkdir(item->to[0], 0755);
			break;
		}

		/* An empty new folder is removed; one with something in it goes to the trash. */
		status = rmdir(item->to[0]);
		if (status != 0)
			(void)actions_start(app, FM_TASK_TRASH, item->to, 1, trash, 1);
		break;
	case FM_UNDO_EXTRACT:
		/* What was extracted goes to the trash; the archive is left as it was. */
		(void)actions_start(app, FM_TASK_TRASH, item->to, 1, trash, 1);
		break;
	default:
		break;
	}
}

/*
 * Puts back from the trash the items a copy or a move replaced (undo), or
 * sends them to the trash again from their names (redo), as one task that
 * runs after those already queued.
 */
static void
actions_undo_replaced(
	struct fm_app *app,
	const struct fm_undo_item *item,
	int redo,
	const char *trash)
{
	char **paths;
	size_t count;
	size_t index;

	/* A table of the replaced items' paths. */
	paths = calloc(item->count + 1U, sizeof(char *));
	if (paths == NULL)
		return;

	/* The replaced items: their places in the trash to put back, or their names to trash again. */
	count = 0;
	for (index = 0; index < item->count; index++) {
		if (item->replaced[index] == NULL)
			continue;
		if (redo != 0)
			paths[count] = item->to[index];
		else
			paths[count] = item->replaced[index];
		count++;
	}

	/* The task, not recorded again. */
	fm_log("UNDO replaced redo=%d items=%lu", redo, (unsigned long)count);
	if (count != 0 && redo != 0)
		(void)actions_start(app, FM_TASK_TRASH, paths, count, trash, 1);
	else if (count != 0)
		(void)actions_start(app, FM_TASK_RESTORE, paths, count, trash, 1);
	free(paths);
}

/* Tells whether the files are still where a change left them (or, to redo, where the undo left them). */
static int
actions_undo_possible(
	const struct fm_undo_item *item,
	int redo)
{
	struct stat status;
	size_t index;
	int missing;
	int same;

	/* A new folder is redone where nothing is. */
	if (item->kind == FM_UNDO_NEW_FOLDER && redo != 0) {
		missing = lstat(item->to[0], &status);
		if (missing == 0)
			return 0;
		return 1;
	}

	/*
	 * A move or a rename goes back only to paths nothing is at; a redo of a
	 * move that replaced items moves them away first.
	 */
	if ((item->kind == FM_UNDO_MOVE || item->kind == FM_UNDO_RENAME) &&
	    (redo == 0 || item->replaced == NULL)) {
		for (index = 0; index < item->count; index++) {
			same = strcmp(item->from[index], item->to[index]);
			if (same == 0)
				continue;
			if (redo != 0)
				missing = lstat(item->to[index], &status);
			else
				missing = lstat(item->from[index], &status);
			if (missing == 0)
				return 0;
		}
	}

	/* Every path the change starts from must be there. */
	for (index = 0; index < item->count; index++) {
		if (redo != 0)
			missing = lstat(item->from[index], &status);
		else
			missing = lstat(item->to[index], &status);
		if (missing != 0)
			return 0;
	}

	/* Succeeded: the change can be carried out. */
	return 1;
}

/* Writes the folder a path is in ("/" for the root's items). */
static void
actions_parent(
	const char *path,
	char *parent,
	size_t size)
{
	/* Delegates to the shared parent helper. */
	(void)fm_path_parent(path, parent, size);
}

/*
 * Gives how many bytes the status pill's line of a failure may take: the
 * English line's 160, or the whole line under a translation, whose words
 * take more bytes for the same length on the screen.
 */
static size_t
actions_message_limit(
	const struct fm_app *app)
{
	const char *cancel;
	int translated;

	/* A catalog in force gives its own word for Cancel. */
	cancel = kl_tr("Cancel");
	translated = strcmp(cancel, "Cancel");
	if (translated != 0)
		return sizeof(app->message);

	/* Succeeded: the English line. */
	return ACTIONS_ENGLISH_MESSAGE;
}

/*
 * Writes which items an operation left because they are on another disk
 * than the folder they are in: the first by its name (shortened in the
 * middle when the line is full), and how many more there are.
 */
static void
actions_mount_message(
	const struct fm_task *task,
	const char *name,
	char *out,
	size_t size)
{
	const char *pattern;
	char shown[512];
	char count[16];
	size_t used;
	int moved;

	/* What was to be moved or trashed is where it was; anything else was to be deleted. */
	moved = 0;
	if (task->kind == FM_TASK_MOVE || task->kind == FM_TASK_TRASH)
		moved = 1;

	/* The words for one item or several. */
	if (task->mount_count == 1U && moved != 0)
		pattern = kl_tr("\"{1}\" is on another disk and is still in its old place.");
	else if (task->mount_count == 1U)
		pattern = kl_tr("\"{1}\" is on another disk and was not deleted.");
	else if (moved != 0)
		pattern = kl_tr("\"{1}\" and {2} more are on other disks and are still in their old places.");
	else
		pattern = kl_tr("\"{1}\" and {2} more are on other disks and were not deleted.");

	/* The name takes the room the words leave. */
	snprintf(count, sizeof(count), "%u", task->mount_count - 1U);
	(void)kl_tr_format(out, size, pattern, "", count, (const char *)NULL);
	used = strlen(out);
	actions_format_path_message(shown, size - used, "", name, "");
	(void)kl_tr_format(out, size, pattern, shown, count, (const char *)NULL);
}

/* Formats prefix + path + suffix into out, middle-truncating path with a UTF-8 ellipsis when needed. */
static void
actions_format_path_message(
	char *out,
	size_t out_size,
	const char *prefix,
	const char *path,
	const char *suffix)
{
	size_t prefix_len;
	size_t path_len;
	size_t suffix_len;
	size_t budget;
	size_t avail;
	size_t head;
	size_t tail;
	size_t tail_start;

	/* Uses the full path directly whenever the whole message fits in out. */
	prefix_len = strlen(prefix);
	path_len = strlen(path);
	suffix_len = strlen(suffix);
	if (out_size == 0U)
		return;
	if (prefix_len + path_len + suffix_len < out_size) {
		snprintf(out, out_size, "%s%s%s", prefix, path, suffix);
		return;
	}

	/* Computes how many bytes remain for the middle-shortened path. */
	budget = 0U;
	if (out_size > 1U + prefix_len + suffix_len)
		budget = out_size - 1U - prefix_len - suffix_len;

	/* Without enough room for an ellipsis, keeps the prefix and reason without splitting UTF-8. */
	if (budget < 3U) {
		snprintf(out, out_size, "%s%s", prefix, suffix);
		return;
	}

	/* Splits available path bytes into head and tail on UTF-8 character boundaries around "…". */
	avail = budget - 3U;
	head = avail / 3U;
	tail = avail - head;
	while (head > 0U && ((unsigned char)path[head] & 0xc0U) == 0x80U)
		head--;
	tail_start = path_len - tail;
	while (tail_start < path_len && ((unsigned char)path[tail_start] & 0xc0U) == 0x80U)
		tail_start++;

	/* Assembles the shortened message with the full reason suffix preserved. */
	snprintf(out, out_size, "%s%.*s\xe2\x80\xa6%s%s", prefix, (int)head, path, path + tail_start, suffix);
}

/* Tells a failure in the status pill: what failed, where, and why. */
static void
actions_error(
	struct fm_app *app,
	const char *what,
	int error,
	const char *path)
{
	char prefix[512];
	char suffix[512];
	char message[512];

	/* One line: what, the path when there is one, and the reason. */
	if (path[0] != '\0') {
		snprintf(prefix, sizeof(prefix), "%s: ", kl_tr(what));
		snprintf(suffix, sizeof(suffix), ": %s", kl_tr(strerror(error)));
		actions_format_path_message(message, actions_message_limit(app), prefix, path, suffix);
	} else {
		snprintf(message, sizeof(message), "%s: %s", kl_tr(what), kl_tr(strerror(error)));
	}
	fm_ui_message(app, message);
}

/*
 * Copies, moves or links paths into a folder (a drop of items, ui-drag.c).
 * Returns 0, or why the task could not start.
 */
int
fm_action_transfer(
	struct fm_app *app,
	unsigned kind,
	char *const *paths,
	size_t count,
	const char *destination)
{
	int error;

	/* A task like the paste's, recorded for undo when it ends. */
	error = actions_start(app, kind, paths, count, destination, 0);

	/* Reports a task that could not start. */
	if (error != 0)
		return error;

	/* Succeeded: the task runs in the main loop. */
	return 0;
}

/*
 * Answers the question about a taken name (FM_COLLISION_*): for the source
 * asked about, or with "apply to all" for it and every later source whose
 * name is taken.  A merge puts the folder's contents in its place, asked
 * about in turn.  The card closes at once; the next such source is asked
 * about once it is found, and when none is left the operation starts.
 */
void
fm_action_collision(
	struct fm_app *app,
	unsigned answer)
{
	struct actions_look asked;

	/* No question about names. */
	if (app->collision_task == NULL || app->dialog != FM_DIALOG_COLLISION)
		return;

	/* The answer, and what the card showed, for the look. */
	memset(&asked, 0, sizeof(asked));
	asked.task = app->collision_task;
	asked.answer = answer;
	asked.index = app->collision_index;
	asked.all = app->collision_all;
	asked.forever = app->collision_forever;
	actions_look_start(app, &asked);
}

/* Takes the oldest task waiting for its names out of the queue, holds it and looks at them. */
static void
actions_look_next(
	struct fm_app *app)
{
	struct actions_look asked;
	struct fm_task *task;
	int index;

	/* The oldest one waiting. */
	for (index = 0; index < app->task_count; index++) {
		if (app->tasks[index]->unlooked != 0)
			break;
	}

	/* None is waiting. */
	if (index == app->task_count)
		return;

	/* It leaves the queue, the ones behind it moving up. */
	task = app->tasks[index];
	for (; index + 1 < app->task_count; index++)
		app->tasks[index] = app->tasks[index + 1];
	app->task_count--;

	/* It is held, and its names are looked at. */
	task->unlooked = 0;
	app->collision_task = task;
	app->collision_all = 0;
	memset(&asked, 0, sizeof(asked));
	asked.task = task;
	asked.answer = ACTIONS_LOOK_NONE;
	actions_look_start(app, &asked);
}

/*
 * Starts a look at the held task's names: on the thread of the operations,
 * taken at once when it ends soon; without that thread (or without memory
 * for the job) here, before this returns.  The card, if it is up, closes.
 */
static void
actions_look_start(
	struct fm_app *app,
	const struct actions_look *asked)
{
	struct actions_look here;
	struct actions_look *record;
	struct fm_work *work;
	int done;

	/* The card of the answer closes while the names are looked at. */
	if (app->dialog == FM_DIALOG_COLLISION)
		app->dialog = FM_DIALOG_NONE;
	app->dirty = 1;

	/* A copy of what is asked, the job's own. */
	record = NULL;
	if (app->operations != NULL)
		record = malloc(sizeof(*record));

	/* The job; one that cannot start has already let its record go. */
	if (record != NULL) {
		*record = *asked;
		work = fm_work_start(app->operations, "", 0, actions_look_job, free, record);
		if (work != NULL) {
			app->collision_look = work;

			/* A quick one is taken now, unless another question is open. */
			done = fm_work_wait(work, ACTIONS_START_WAIT_MS);
			if (done != 0 && app->dialog == FM_DIALOG_NONE)
				actions_look_take(app);
			return;
		}
	}

	/* Looked at here. */
	here = *asked;
	actions_look_run(&here);
	actions_look_apply(app, &here);
}

/* The job of a look: its record is the look. */
static void
actions_look_job(
	struct fm_work *work,
	void *record)
{
	/* Nothing is told until the end, so the job is not needed. */
	(void)work;

	actions_look_run(record);
}

/* Takes the look that ended, and lets its job go. */
static void
actions_look_take(
	struct fm_app *app)
{
	struct actions_look look;
	const struct actions_look *record;

	/* The job's record, the window's now that the job ended; copied, as dropping the job lets it go. */
	record = fm_work_record(app->collision_look);
	look = *record;
	fm_work_drop(app->collision_look);
	app->collision_look = NULL;

	/* What it found. */
	actions_look_apply(app, &look);
}

/*
 * Takes what a look found: asks about the next taken name, or, when none is
 * left, ends the question and starts the operation.  A merge that failed is
 * told.
 */
static void
actions_look_apply(
	struct fm_app *app,
	const struct actions_look *look)
{
	struct fm_task *task;

	/* A folder that could not be merged was skipped. */
	task = look->task;
	if (look->error != 0)
		actions_error(app, "Couldn't merge", look->error, look->error_path);

	/* Another source to ask about, or the same one on its second card. */
	app->dirty = 1;
	if (look->next < task->source_count) {
		app->collision_index = look->next;
		app->collision_forever = look->forever;
		app->collision_merge = look->merge;
		app->collision_doubled = look->doubled;
		app->collision_left = look->left;
		app->dialog = FM_DIALOG_COLLISION;

		/* The second card keeps "apply to all", and its look logged it; a new question starts without. */
		if (look->forever == 0) {
			app->collision_all = 0;
			actions_collision_ask(app);
		}
		return;
	}

	/* Every answer is in: the question is over and the operation starts. */
	app->collision_task = NULL;
	app->collision_forever = 0;
	actions_queue(app, task);
}

/*
 * Looks at the held task's names, for the answer given first: finds what to
 * ask next, and what the card about it shows.  It may ask a file system that
 * does not answer; it does not touch the window.
 */
static void
actions_look_run(
	struct actions_look *look)
{
	struct fm_task *task;
	size_t index;
	int collides;

	/* The first look only finds the first taken name; a later one acts on the answer first. */
	task = look->task;
	look->error = 0;
	if (look->answer == ACTIONS_LOOK_NONE) {
		look->forever = 0;
		look->next = actions_collision_next(task, 0U);
	} else {
		actions_look_answer(look);
	}

	/* Nothing left to ask. */
	if (look->next >= task->source_count)
		return;

	/* What the card shows about it: whether it may merge, whether an earlier item takes its place, and how many are left. */
	look->merge = fm_task_can_merge(task, look->next);
	look->doubled = fm_task_doubled(task, look->next);
	look->left = 0U;
	for (index = look->next; index < task->source_count; index++) {
		collides = fm_task_collides(task, index);
		if (collides != 0)
			look->left++;
	}
}

/* Acts on an answer about the source asked about, and finds the next one to ask about. */
static void
actions_look_answer(
	struct actions_look *look)
{
	struct fm_task *task;
	struct stat first_status;
	struct stat item_status;
	char target[FM_PATH_MAX];
	char trash[FM_PATH_MAX];
	const char *word;
	unsigned answer;
	size_t index;
	size_t next;
	int second;
	int collides;
	int can_merge;
	int doubled;
	int has_first_dev;
	int same_dev;
	int error;

	/* Whether the answer came from the permanent-delete card; the next card is not that one unless found so below. */
	task = look->task;
	answer = look->answer;
	second = look->forever;
	look->forever = 0;

	/* On the permanent-delete confirmation screen, Replace means Delete and Replace, and Merge is absent. */
	if (second != 0) {
		if (answer == FM_COLLISION_REPLACE)
			answer = FM_COLLISION_REPLACE_FOREVER;
		else if (answer == FM_COLLISION_MERGE)
			answer = FM_COLLISION_KEEP_BOTH;
	} else {
		/* A merge of what is not two folders keeps both instead (only a folder's question offers it). */
		if (answer == FM_COLLISION_MERGE) {
			can_merge = fm_task_can_merge(task, look->index);
			if (can_merge == 0)
				answer = FM_COLLISION_KEEP_BOTH;
		}

		/* Treat a direct permanent-replace request as an ordinary replace so it goes through the trash check. */
		if (answer == FM_COLLISION_REPLACE_FOREVER)
			answer = FM_COLLISION_REPLACE;

		/* What an earlier item of the operation puts there cannot be replaced (only keep both or skip are offered). */
		if (answer == FM_COLLISION_REPLACE) {
			doubled = fm_task_doubled(task, look->index);
			if (doubled != 0)
				answer = FM_COLLISION_KEEP_BOTH;
		}

		/* Checks whether the replaced item has a Trash; without one, switches to the permanent-delete confirmation. */
		if (answer == FM_COLLISION_REPLACE) {
			error = actions_collision_target(task, look->index, target, sizeof(target));
			if (error == 0)
				error = fm_trash_for(target, trash, sizeof(trash));
			if (error != 0) {
				look->forever = 1;
				look->next = look->index;
				fm_log("DIALOG collision forever index=%lu", (unsigned long)look->index);
				return;
			}
		}
	}

	/* The words of the answer for the log. */
	word = "keep";
	if (answer == FM_COLLISION_REPLACE)
		word = "replace";
	else if (answer == FM_COLLISION_REPLACE_FOREVER)
		word = "replace_forever";
	else if (answer == FM_COLLISION_SKIP)
		word = "skip";
	else if (answer == FM_COLLISION_MERGE)
		word = "merge";
	fm_log("COLLISION answer=%s index=%lu all=%d", word, (unsigned long)look->index, look->all);

	/* A merge has its own course: the folder's contents are asked about next. */
	if (answer == FM_COLLISION_MERGE) {
		actions_look_merge(look);
		return;
	}

	/*
	 * Samples the current conflict's device so "apply to all" with permanent
	 * replacement only applies without re-asking on the same disk without Trash.
	 */
	has_first_dev = 0;
	if (answer == FM_COLLISION_REPLACE_FOREVER) {
		error = actions_collision_target(task, look->index, target, sizeof(target));
		if (error == 0 && lstat(target, &first_status) == 0)
			has_first_dev = 1;
		else if (stat(fm_task_folder(task, look->index), &first_status) == 0)
			has_first_dev = 1;
	}

	/*
	 * The source asked about, and with "apply to all" every later one whose
	 * name is taken.  Replace stops at one that an earlier item takes the
	 * place of: that one is asked about by itself.
	 */
	task->collisions[look->index] = (unsigned char)answer;
	next = actions_collision_next(task, look->index + 1U);
	if (look->all != 0) {
		for (index = next; index < task->source_count; index++) {
			collides = fm_task_collides(task, index);
			if (collides == 0)
				continue;

			/* One that cannot replace is left to its own question. */
			doubled = 0;
			if (answer == FM_COLLISION_REPLACE || answer == FM_COLLISION_REPLACE_FOREVER)
				doubled = fm_task_doubled(task, index);
			if (doubled != 0)
				break;

			/* Checks trash availability per item so disks with a Trash never delete permanently. */
			if (answer == FM_COLLISION_REPLACE) {
				error = actions_collision_target(task, index, target, sizeof(target));
				if (error == 0)
					error = fm_trash_for(target, trash, sizeof(trash));
				if (error != 0)
					break;
				task->collisions[index] = FM_COLLISION_REPLACE;
				continue;
			}

			if (answer == FM_COLLISION_REPLACE_FOREVER) {
				error = actions_collision_target(task, index, target, sizeof(target));
				if (error == 0 && fm_trash_for(target, trash, sizeof(trash)) == 0) {
					task->collisions[index] = FM_COLLISION_REPLACE;
					continue;
				}

				/* Permanent replacement applies to later items only on the same disk without Trash. */
				same_dev = 0;
				if (has_first_dev != 0) {
					if (error == 0 && lstat(target, &item_status) == 0 &&
					    item_status.st_dev == first_status.st_dev)
						same_dev = 1;
					else if (stat(fm_task_folder(task, index), &item_status) == 0 &&
						 item_status.st_dev == first_status.st_dev)
						same_dev = 1;
				}
				if (same_dev == 0)
					break;
				task->collisions[index] = FM_COLLISION_REPLACE_FOREVER;
				continue;
			}

			/* The same answer for this one. */
			task->collisions[index] = (unsigned char)answer;
		}

		/* What is left to ask: the one that stopped it, or nothing. */
		next = index;
	}

	/* The next question, or the operation. */
	look->next = next;
}

/* Formats the destination path of a colliding source in its target folder. */
static int
actions_collision_target(
	const struct fm_task *task,
	size_t index,
	char *target,
	size_t size)
{
	const char *folder;
	const char *slash;
	const char *name;

	/* Resolves the folder and the source item's basename. */
	folder = fm_task_folder(task, index);
	slash = strrchr(task->sources[index], '/');
	name = slash != NULL ? slash + 1 : task->sources[index];
	if (fm_path_join(target, size, folder, name) != 0)
		return ENAMETOOLONG;

	/* Succeeded: destination path formatted. */
	return 0;
}

/*
 * Stops the operation held for the question about a taken name: nothing
 * is copied or moved.
 */
void
fm_action_collision_cancel(
	struct fm_app *app)
{
	const char *clipboard;

	/* No question about names (while they are looked at, no card asks). */
	if (app->collision_task == NULL || app->collision_look != NULL)
		return;

	/* The task goes, never started; a cut stays on the clipboard to be pasted again. */
	clipboard = "-";
	if (app->collision_task->cut_paths != NULL)
		clipboard = "kept";
	fm_log("COLLISION cancel index=%lu clipboard=%s", (unsigned long)app->collision_index, clipboard);
	fm_task_free(app->collision_task);
	app->collision_task = NULL;
	app->collision_forever = 0;
	app->dialog = FM_DIALOG_NONE;
	app->dirty = 1;
}

/*
 * Turns "apply to all" on or off for the question about a taken name.
 */
void
fm_action_collision_all(
	struct fm_app *app)
{
	/* No question about names. */
	if (app->collision_task == NULL || app->collision_look != NULL)
		return;

	/* The other way round. */
	app->collision_all = !app->collision_all;
	app->dirty = 1;
	fm_log("COLLISION all=%d", app->collision_all);
}

/*
 * Reports how many sources of the held operation, from the one asked about
 * on, had names the destination has when the question was found (the one
 * asked about included).
 */
size_t
fm_action_collision_left(
	const struct fm_app *app)
{
	/* No question about names. */
	if (app->collision_task == NULL)
		return 0U;

	/* Succeeded: what the look counted. */
	return app->collision_left;
}

/*
 * Adds the folder shown to the sidebar's Favorites (Ctrl+Alt+T).
 */
void
fm_action_add_favorite(
	struct fm_app *app)
{
	struct fm_tab *tab;
	const struct fm_location *location;
	int error;

	/* Only a folder. */
	tab = fm_ui_tab(app);
	location = &tab->history[tab->history_index].location;
	if (location->kind != FM_LOCATION_FOLDER)
		return;

	/* Added to the list, and the sidebar filled again. */
	error = fm_places_add_favorite(&app->places, location->path);
	if (error == EEXIST) {
		fm_ui_message(app, "It is already in the sidebar");
		return;
	}

	/* An error is told. */
	if (error != 0) {
		actions_error(app, "Couldn't change the sidebar", error, "");
		return;
	}

	/* The sidebar with it. */
	fm_places_init(&app->places, app->home);
	fm_log("FAVORITE add path=%s", location->path);
	app->dirty = 1;
}

/*
 * Takes a favorite folder off the sidebar (its row's small button).
 */
void
fm_action_remove_favorite(
	struct fm_app *app,
	int place)
{
	int error;

	/* Taken off the list, and the sidebar filled again. */
	error = fm_places_remove_favorite(&app->places, place);
	if (error != 0)
		return;
	fm_log("FAVORITE remove path=%s", app->places.items[place].location.path);
	fm_places_init(&app->places, app->home);
	app->dirty = 1;
}

/*
 * Merges the folder asked about into the folder with its name:
 * its contents take its place in the operation and are asked
 * about from there on.  With "apply to all", every later folder whose name
 * a folder has merges too, and then the first name that is not two
 * folders' is asked about.  A folder that cannot be merged is skipped, and
 * the first such is told.
 */
static void
actions_look_merge(
	struct actions_look *look)
{
	struct fm_task *task;
	size_t index;
	size_t added;
	size_t next;
	size_t first_other;
	int other;
	int can_merge;
	int error;

	/* The folder asked about. */
	task = look->task;
	index = look->index;
	error = fm_task_merge(task, index, &added);
	fm_log("COLLISION merge index=%lu items=%lu error=%d", (unsigned long)index, (unsigned long)added, error);
	if (error != 0) {
		look->error = error;
		snprintf(look->error_path, sizeof(look->error_path), "%s", task->sources[index]);
		task->collisions[index] = FM_COLLISION_SKIP;
		index++;
	}

	/* The next taken name, among the folder's contents first. */
	next = actions_collision_next(task, index);

	/*
	 * With "apply to all", the later folders merge too, each a question
	 * fewer; the first other taken name is kept to ask about afterwards
	 * (a merge further on moves only the sources after it).
	 */
	other = 0;
	first_other = task->source_count;
	while (look->all != 0 && next < task->source_count) {
		/* A name that is not two folders' waits for its question. */
		can_merge = fm_task_can_merge(task, next);
		if (can_merge == 0) {
			if (other == 0) {
				other = 1;
				first_other = next;
			}

			/* The scan goes on past it. */
			next = actions_collision_next(task, next + 1U);
			continue;
		}

		/* The folder merges; one that cannot is skipped. */
		error = fm_task_merge(task, next, &added);
		fm_log("COLLISION merge index=%lu items=%lu error=%d all=1", (unsigned long)next, (unsigned long)added, error);
		if (error != 0) {
			if (look->error == 0) {
				look->error = error;
				snprintf(look->error_path, sizeof(look->error_path), "%s", task->sources[next]);
			}
			task->collisions[next] = FM_COLLISION_SKIP;
			next++;
		}

		/* The next taken name from there. */
		next = actions_collision_next(task, next);
	}

	/* The first name left that is not two folders' is asked about next. */
	if (other != 0)
		next = first_other;

	/* The next question, or the operation. */
	look->next = next;
}

/* Gives the answer Enter chooses for the name asked about: keep both on permanent delete, merge for two folders, else keep both. */
static unsigned
actions_collision_default(
	const struct fm_app *app)
{
	/* On the permanent-delete confirmation screen, Keep Both is the safe default. */
	if (app->collision_forever != 0)
		return FM_COLLISION_KEEP_BOTH;

	/* Two folders merge. */
	if (app->collision_merge != 0)
		return FM_COLLISION_MERGE;

	/* Anything else keeps both. */
	return FM_COLLISION_KEEP_BOTH;
}

/* Removes an empty folder left after synchronous undo and drops its trashinfo record if in a Trash. */
static void
actions_drop_empty_folder(
	const char *path)
{
	char trash[FM_PATH_MAX];
	char record[2 * FM_PATH_MAX];
	const char *slash;
	const char *base;

	/* Ignores non-empty or already-removed folders. */
	if (rmdir(path) != 0)
		return;

	/* Removes the corresponding .trashinfo when the folder was top-level in a Trash. */
	if (fm_trash_of(path, trash, sizeof(trash)) == 0) {
		slash = strrchr(path, '/');
		base = slash != NULL ? slash + 1 : path;
		if (snprintf(record, sizeof(record), "%s/info/%s.trashinfo", trash, base) < (int)sizeof(record))
			(void)unlink(record);
	}
}

/*
 * Redoes a copy or a move as one task that puts each item where it went
 * the first time: the items of a merge went into several folders.  The
 * task is not recorded again; returns the queued task or NULL on failure.
 */
static struct fm_task *
actions_redo_pairs(
	struct fm_app *app,
	unsigned kind,
	char *const *from,
	char *const *to,
	size_t count)
{
	char destination[FM_PATH_MAX];
	char parent[FM_PATH_MAX];
	struct fm_task *task;
	size_t index;
	int error;
	int same;

	/* The task, into the first item's folder. */
	actions_parent(to[0], destination, sizeof(destination));
	error = actions_start(app, kind, from, count, destination, 1);
	if (error != 0)
		return NULL;

	/* The task just queued (an undo or a redo never asks first); each other item into its own folder. */
	task = app->tasks[app->task_count - 1U];
	for (index = 1U; index < count; index++) {
		actions_parent(to[index], parent, sizeof(parent));
		same = strcmp(parent, destination);
		if (same != 0)
			(void)fm_task_set_folder(task, index, parent);
	}

	/* Succeeded: returns the queued task. */
	return task;
}

/*
 * Empties the desktop's recent list (the files stay where they are) and
 * shows Recents again, once the question was answered yes.
 */
static void
actions_clear_recents_now(
	struct fm_app *app)
{
	int error;

	/* The list emptied (the log the tests read). */
	error = kl_recent_clear();
	printf("ZFILES RECENTS clear error=%d\n", error);
	fflush(stdout);
	if (error != 0) {
		fm_ui_message(app, "The recent list could not be cleared");
		return;
	}

	/* Recents shown again, now empty. */
	fm_ui_reload(app, fm_ui_tab(app));
	fm_ui_message(app, "Recents cleared");
}
