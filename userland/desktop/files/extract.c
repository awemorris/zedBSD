/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Extracting archives: a zip by unzip, a tar (with or without gzip) by
 * tar, into a new folder beside the archive.  One archive is extracted at a
 * time, by a child process whose output names each item; the others wait
 * their turn in order.
 *
 * The archive is never changed, and nothing that was there before is
 * written over: the folder is new, the programs get the whole paths (no
 * shell reads them), and they refuse the names that would leave the folder.
 * The only things removed are empty folders made here.
 */

#include "files.h"
#include "userland/desktop/typed-log.h"

#include <keiland/keiland.h>

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* The lines of the child's output read at one tick, and how often the progress is drawn again for them (ms). */
#define EXTRACT_LINES		200
#define EXTRACT_DRAW_MS		100U

/* The room of one line of the child's output, and of a message. */
#define EXTRACT_LINE		1024
#define EXTRACT_MESSAGE		(2 * FM_NAME_MAX + 128)

/* The folder's name for an archive whose name is nothing but its ending. */
#define EXTRACT_NO_NAME		"Archive"

/* The exit code of a program the system could not run. */
#define EXTRACT_NOT_RUN		127

static void extract_next(struct fm_app *app);
static void extract_start(struct fm_app *app, const char *path);
static void extract_finish(struct fm_app *app, unsigned how, int code);
static int extract_read(struct fm_app *app);
static int extract_collapse(struct fm_app *app);
static int extract_empty(const char *folder);
static int extract_only_folder(const char *folder, const char *name);
static const char *extract_base(const char *path);
static void extract_say(struct fm_app *app, const char *pattern, const char *value, const char *reason);
static void extract_say_missing(struct fm_app *app, const char *program);
static void extract_forget(struct fm_extract *extract);

/*
 * Writes the name of the folder an archive is extracted into: its name
 * without the archive's ending, or "Archive" when nothing else is left.
 *
 * Returns 0, EINVAL when the name has no archive's ending, or
 * ENAMETOOLONG.
 */
int
fm_extract_name(
	const char *path,
	char *name,
	size_t size)
{
	const char *base;
	const char *stem;
	size_t suffix;
	size_t length;
	size_t whole;

	/* The name, and the archive's ending of it. */
	base = extract_base(path);
	suffix = fm_extract_suffix(base);
	if (suffix == 0U)
		return EINVAL;
	whole = strlen(base);
	length = whole - suffix;

	/* Nothing left, or only dots that mean a folder that is there. */
	stem = base;
	if (length == 0U ||
	    (length == 1U && base[0] == '.') ||
	    (length == 2U && base[0] == '.' && base[1] == '.')) {
		stem = EXTRACT_NO_NAME;
		length = strlen(EXTRACT_NO_NAME);
	}

	/* The name, ended. */
	if (length >= size)
		return ENAMETOOLONG;
	memcpy(name, stem, length);
	name[length] = '\0';

	/* Succeeded: the folder's name. */
	return 0;
}

/*
 * Writes the command that extracts an archive into a folder: unzip for a
 * zip, tar for the others (tar tells gzip's data by itself).  The archive
 * and the folder are whole paths.
 *
 * Returns 0, or EINVAL for a name that has no archive's ending.
 */
int
fm_extract_command(
	const char *path,
	const char *folder,
	const char *argv[8])
{
	size_t suffix;
	size_t length;
	int differs;

	/* Only an archive has a command. */
	suffix = fm_extract_suffix(path);
	if (suffix == 0U)
		return EINVAL;
	length = strlen(path);
	differs = strcasecmp(path + length - suffix, ".zip");

	/* A zip: into the new folder, over nothing that was there before. */
	if (differs == 0) {
		argv[0] = "unzip";
		argv[1] = "-o";
		argv[2] = "-d";
		argv[3] = folder;
		argv[4] = path;
		argv[5] = NULL;
		return 0;
	}

	/* A tar, each member named as it is extracted. */
	argv[0] = "tar";
	argv[1] = "-x";
	argv[2] = "-v";
	argv[3] = "-f";
	argv[4] = path;
	argv[5] = "-C";
	argv[6] = folder;
	argv[7] = NULL;

	/* Succeeded: the command. */
	return 0;
}

/*
 * Puts an archive at the end of those to extract, and starts it when
 * nothing is being extracted.
 */
void
fm_extract_add(
	struct fm_app *app,
	const char *path)
{
	struct fm_extract *extract;
	struct fm_tab *tab;
	unsigned kind;
	char *copy;

	/* An item in the trash is put back before it is extracted. */
	extract = &app->extract;
	tab = fm_ui_tab(app);
	kind = tab->history[tab->history_index].location.kind;
	if (kind == FM_LOCATION_TRASH) {
		fm_ui_message(app, kl_tr("Put it back first to extract it."));
		return;
	}

	/* A full list takes no more. */
	if (extract->waiting_count == FM_EXTRACT_QUEUE) {
		fm_ui_message(app, kl_tr("Too many archives are waiting to be extracted."));
		return;
	}

	/* The archive's path, kept until its turn. */
	copy = strdup(path);
	if (copy == NULL) {
		fm_ui_message(app, kl_tr("Out of memory"));
		return;
	}
	extract->waiting[extract->waiting_count] = copy;
	extract->waiting_count++;
	app->dirty = 1;

	/* It waits its turn behind the one at work. */
	if (extract->process != NULL)
		return;

	/* Started now, with its progress shown. */
	extract_next(app);
	if (extract->process != NULL)
		app->show_tasks = 1;

	/* Succeeded: the archive is at work, or what went wrong was said. */
	return;
}

/*
 * Moves the extraction on: reads what the child said, and finishes it when
 * it ended.  Returns nonzero while an archive is being extracted.
 */
int
fm_extract_tick(
	struct fm_app *app)
{
	struct fm_extract *extract;
	uint64_t since;
	unsigned how;
	int code;
	int read;

	/* Nothing at work. */
	extract = &app->extract;
	if (extract->process == NULL)
		return 0;

	/* The items named so far, shown now and then. */
	read = extract_read(app);
	since = app->now - extract->drawn_at;
	if (read > 0 && since >= EXTRACT_DRAW_MS) {
		extract->drawn_at = app->now;
		app->dirty = 1;
	}

	/* Still at work. */
	how = kl_process_exit(extract->process, &code);
	if (how == KL_PROCESS_RUNNING)
		return 1;

	/* It ended: what is left of its output, then the outcome. */
	do {
		read = extract_read(app);
	} while (read > 0);
	extract_finish(app, how, code);

	/* The next archive's turn. */
	extract_next(app);
	app->dirty = 1;
	if (extract->process != NULL)
		return 1;

	/* Succeeded: nothing is left to extract. */
	return 0;
}

/*
 * Stops the archive being extracted and forgets those waiting; what was
 * extracted stays.
 */
void
fm_extract_cancel(
	struct fm_app *app)
{
	struct fm_extract *extract;

	/* Those waiting do not start. */
	extract = &app->extract;
	extract_forget(extract);
	app->dirty = 1;

	/* The child is asked to end; the next tick finishes it. */
	if (extract->process == NULL)
		return;
	extract->stopping = 1;
	(void)kl_process_kill(extract->process, KL_PROCESS_TERMINATE);
	fm_log("EXTRACT cancel folder=%s", extract->folder);
}

/*
 * Stops the extraction as the window closes; what was extracted stays.
 */
void
fm_extract_close(
	struct fm_app *app)
{
	struct fm_extract *extract;

	/* Those waiting are forgotten. */
	extract = &app->extract;
	extract_forget(extract);

	/* The child is asked to end and let go. */
	if (extract->process == NULL)
		return;
	(void)kl_process_kill(extract->process, KL_PROCESS_TERMINATE);
	kl_process_close(extract->process);
	extract->process = NULL;
}

/*
 * Writes what is being extracted ("Extracting "photos.zip"..."); returns 0
 * when nothing is.
 */
int
fm_extract_text(
	const struct fm_app *app,
	char *text,
	size_t size)
{
	const char *base;

	/* Nothing at work. */
	if (app->extract.process == NULL)
		return 0;

	/* The archive's name. */
	base = extract_base(app->extract.archive);
	(void)kl_tr_format(text, size, kl_tr("Extracting \"{1}\"..."), base, (const char *)NULL);

	/* Succeeded: an archive is being extracted. */
	return 1;
}

/* Starts the archives waiting, in order, until one is at work or none is left. */
static void
extract_next(
	struct fm_app *app)
{
	struct fm_extract *extract;
	char *path;

	/* The oldest first; one that cannot start is said and passed over. */
	extract = &app->extract;
	while (extract->process == NULL && extract->waiting_count > 0) {
		path = extract->waiting[0];
		extract->waiting_count--;
		memmove(&extract->waiting[0], &extract->waiting[1], (size_t)extract->waiting_count * sizeof(extract->waiting[0]));
		extract_start(app, path);
		free(path);
	}
}

/* Makes the archive's new folder and starts the program that extracts into it. */
static void
extract_start(
	struct fm_app *app,
	const char *path)
{
	struct fm_extract *extract;
	struct kl_process_options options;
	struct kl_app *application;
	const char *argv[8];
	const char *base;
	const char *source;
	char parent[FM_PATH_MAX];
	char name[FM_NAME_MAX];
	char *whole;
	int status;
	int error;

	/* The archive's whole path, so that no name reads as an option. */
	extract = &app->extract;
	whole = NULL;
	source = path;
	if (path[0] != '/') {
		whole = realpath(path, NULL);
		if (whole == NULL) {
			error = errno;
			extract_say(app, kl_tr("Couldn't extract \"{1}\": {2}"), path, kl_tr(strerror(error)));
			return;
		}
		source = whole;
	}
	error = fm_path_copy(extract->archive, sizeof(extract->archive), source);
	free(whole);
	if (error != 0) {
		extract_say(app, kl_tr("Couldn't extract \"{1}\": {2}"), path, kl_tr(strerror(error)));
		return;
	}
	base = extract_base(extract->archive);

	/* A new folder beside the archive, of its name or the next free one. */
	error = fm_path_parent(extract->archive, parent, sizeof(parent));
	if (error == 0)
		error = fm_extract_name(extract->archive, name, sizeof(name));
	if (error == 0)
		error = fm_unique_name(parent, name, NULL, extract->folder, sizeof(extract->folder));
	if (error != 0) {
		extract_say(app, kl_tr("Couldn't extract \"{1}\": {2}"), base, kl_tr(strerror(error)));
		return;
	}
	status = mkdir(extract->folder, 0755);
	if (status != 0) {
		error = errno;
		extract_say(app, kl_tr("Couldn't extract \"{1}\": {2}"), base, kl_tr(strerror(error)));
		return;
	}

	/* The program, its output and its errors read. */
	error = fm_extract_command(extract->archive, extract->folder, argv);
	if (error != 0) {
		(void)rmdir(extract->folder);
		extract_say(app, kl_tr("Couldn't extract \"{1}\": {2}"), base, kl_tr(strerror(error)));
		return;
	}
	memset(&options, 0, sizeof(options));
	options.argv = argv;
	options.streams = KL_PROCESS_OUTPUT | KL_PROCESS_ERROR;
	application = fm_apps_application();
	error = kl_process_start(application, &options, &extract->process);
	if (error != 0) {
		extract->process = NULL;
		(void)rmdir(extract->folder);
		if (error == ENOENT)
			extract_say_missing(app, argv[0]);
		else
			extract_say(app, kl_tr("Couldn't extract \"{1}\": {2}"), base, kl_tr(strerror(error)));
		return;
	}
	extract->lines = 0U;
	extract->errors = 0U;
	extract->drawn_at = 0U;
	extract->stopping = 0;
	fm_log("EXTRACT start archive=%s folder=%s", extract->archive, extract->folder);
}

/* Takes the outcome of the child that ended: what stays, what is said, and the undo. */
static void
extract_finish(
	struct fm_app *app,
	unsigned how,
	int code)
{
	struct fm_extract *extract;
	const char *base;
	const char *folder;
	int empty;
	int failed;
	int kept_aside;

	/* The child is let go. */
	extract = &app->extract;
	kl_process_close(extract->process);
	extract->process = NULL;
	base = extract_base(extract->archive);
	folder = extract_base(extract->folder);
	empty = extract_empty(extract->folder);
	fm_log("EXTRACT done how=%u code=%d empty=%d stopping=%d lines=%lu", how, code, empty, extract->stopping, extract->lines);

	/* Given up by the user: what was extracted stays, an empty folder goes. */
	if (extract->stopping != 0) {
		extract->stopping = 0;
		if (empty != 0) {
			(void)rmdir(extract->folder);
			fm_ui_reload(app, fm_ui_tab(app));
			fm_ui_message(app, kl_tr("Stopped."));
			return;
		}
		fm_ui_reload(app, fm_ui_tab(app));
		extract_say(app, kl_tr("Stopped. What was extracted is in \"{1}\"."), folder, NULL);
		return;
	}

	/* Nothing came out of a failure: the empty folder goes. */
	failed = 0;
	if (how != KL_PROCESS_EXITED || code != 0)
		failed = 1;
	if (failed != 0 && empty != 0) {
		(void)rmdir(extract->folder);
		fm_ui_reload(app, fm_ui_tab(app));
		if (how == KL_PROCESS_EXITED && code == EXTRACT_NOT_RUN) {
			extract_say_missing(app, "");
			return;
		}
		extract_say(app, kl_tr("Couldn't extract \"{1}\"."), base, NULL);
		return;
	}

	/* A folder of the same name alone in it is moved up, then the folder is selected and can be undone. */
	kept_aside = extract_collapse(app);
	folder = extract_base(extract->folder);
	fm_action_extracted(app, extract->folder);

	/* What is said of it. */
	if (failed != 0) {
		extract_say(app, kl_tr("Some items in \"{1}\" couldn't be extracted."), base, NULL);
		return;
	}
	if (kept_aside != 0) {
		extract_say(app, kl_tr("What was extracted is in \"{1}\"."), folder, NULL);
		return;
	}
	extract_say(app, kl_tr("Extracted \"{1}\""), base, NULL);
}

/*
 * Reads what the child said: its output's lines name the items, its first
 * error line goes to the log.  Returns how many lines were read.
 */
static int
extract_read(
	struct fm_app *app)
{
	struct fm_extract *extract;
	char line[EXTRACT_LINE];
	char room[TYPED_LOG_ROOM];
	const char *said;
	int outputs;
	int errors;
	int kind;

	/* The items named, a long line counted once, at its end. */
	extract = &app->extract;
	for (outputs = 0; outputs < EXTRACT_LINES; outputs++) {
		kind = kl_process_read_line(extract->process, KL_PROCESS_OUTPUT, line, sizeof(line));
		if (kind == 0)
			break;
		if (kind == KL_PROCESS_LINE)
			extract->lines++;
	}

	/* The errors, read so that the child is not held up; the first is logged. */
	for (errors = 0; errors < EXTRACT_LINES; errors++) {
		kind = kl_process_read_line(extract->process, KL_PROCESS_ERROR, line, sizeof(line));
		if (kind == 0)
			break;
		if (extract->errors == 0U) {
			said = typed_log_text(room, line);
			fm_log("EXTRACT error=%s", said);
		}
		extract->errors++;
	}

	/* Succeeded: the lines read. */
	return outputs + errors;
}

/*
 * When the folder holds nothing but a folder of its own name, moves that
 * folder's place up, so the items are not one level further in.  Nothing
 * with something in it is removed.  Returns 1 when the items ended up
 * under another name (extract->folder tells it), else 0.
 */
static int
extract_collapse(
	struct fm_app *app)
{
	struct fm_extract *extract;
	char inner[FM_PATH_MAX];
	char parent[FM_PATH_MAX];
	char spare[FM_PATH_MAX];
	const char *name;
	int only;
	int status;
	int error;

	/* Only a folder of the same name, alone. */
	extract = &app->extract;
	name = extract_base(extract->folder);
	only = extract_only_folder(extract->folder, name);
	if (only == 0)
		return 0;

	/* The inner folder out under a free name beside the outer one. */
	error = fm_path_join(inner, sizeof(inner), extract->folder, name);
	if (error == 0)
		error = fm_path_parent(extract->folder, parent, sizeof(parent));
	if (error == 0)
		error = fm_unique_name(parent, name, NULL, spare, sizeof(spare));
	if (error == 0)
		error = fm_ops_rename_new(inner, spare);
	if (error != 0)
		return 0;

	/* The outer folder, empty now, goes; else the inner one goes back in. */
	status = rmdir(extract->folder);
	if (status != 0) {
		error = fm_ops_rename_new(spare, inner);
		if (error == 0)
			return 0;
		(void)fm_path_copy(extract->folder, sizeof(extract->folder), spare);
		return 1;
	}

	/* The inner folder takes its name; if that name was taken meanwhile it stays under the free one. */
	error = fm_ops_rename_new(spare, extract->folder);
	if (error != 0) {
		(void)fm_path_copy(extract->folder, sizeof(extract->folder), spare);
		return 1;
	}

	/* Succeeded: one level. */
	return 0;
}

/* Tells whether a folder has nothing in it (one that cannot be read is taken to have something). */
static int
extract_empty(
	const char *folder)
{
	DIR *directory;
	struct dirent *found;
	int dot;
	int dots;
	int empty;

	/* The folder's entries. */
	directory = opendir(folder);
	if (directory == NULL)
		return 0;

	/* Any entry but itself and its parent. */
	empty = 1;
	while (empty != 0) {
		found = readdir(directory);
		if (found == NULL)
			break;
		dot = strcmp(found->d_name, ".");
		dots = strcmp(found->d_name, "..");
		if (dot != 0 && dots != 0)
			empty = 0;
	}
	(void)closedir(directory);

	/* Reports whether it is empty. */
	return empty;
}

/* Tells whether a folder holds exactly one entry, a folder (not a link to one) of a given name. */
static int
extract_only_folder(
	const char *folder,
	const char *name)
{
	DIR *directory;
	struct dirent *found;
	struct stat status;
	char inner[FM_PATH_MAX];
	int entries;
	int named;
	int dot;
	int dots;
	int error;

	/* The folder's entries, the first two enough to tell. */
	directory = opendir(folder);
	if (directory == NULL)
		return 0;
	entries = 0;
	named = 0;
	while (entries < 2) {
		found = readdir(directory);
		if (found == NULL)
			break;
		dot = strcmp(found->d_name, ".");
		dots = strcmp(found->d_name, "..");
		if (dot == 0 || dots == 0)
			continue;
		entries++;
		error = strcmp(found->d_name, name);
		if (error == 0)
			named = 1;
	}
	(void)closedir(directory);
	if (entries != 1 || named == 0)
		return 0;

	/* It is a folder itself, not a link. */
	error = fm_path_join(inner, sizeof(inner), folder, name);
	if (error != 0)
		return 0;
	error = lstat(inner, &status);
	if (error != 0 || !S_ISDIR(status.st_mode))
		return 0;

	/* Succeeded: one folder of that name alone. */
	return 1;
}

/* Gives the last component of a path. */
static const char *
extract_base(
	const char *path)
{
	const char *slash;

	/* What follows the last slash. */
	slash = strrchr(path, '/');
	if (slash == NULL)
		return path;

	/* Succeeded: the name. */
	return slash + 1;
}

/* Shows a translated message with a name (and a reason, NULL for none). */
static void
extract_say(
	struct fm_app *app,
	const char *pattern,
	const char *value,
	const char *reason)
{
	char message[EXTRACT_MESSAGE];

	/* The message, the reason ending the list when there is none. */
	(void)kl_tr_format(message, sizeof(message), pattern, value, reason, (const char *)NULL);
	fm_ui_message(app, message);
}

/* Says that the system has no program for the archive's kind (program NULL or empty: by the archive's name). */
static void
extract_say_missing(
	struct fm_app *app,
	const char *program)
{
	const char *argv[8];
	int error;
	int differs;

	/* The program of the archive's kind, when not told. */
	if (program[0] == '\0') {
		error = fm_extract_command(app->extract.archive, app->extract.folder, argv);
		if (error != 0)
			return;
		program = argv[0];
	}

	/* A zip, or a tar. */
	differs = strcmp(program, "unzip");
	if (differs == 0) {
		fm_ui_message(app, kl_tr("This system can't open ZIP archives."));
		return;
	}
	fm_ui_message(app, kl_tr("This system can't open tar archives."));
}

/* Forgets the archives waiting. */
static void
extract_forget(
	struct fm_extract *extract)
{
	int index;

	/* Each path kept for its turn. */
	for (index = 0; index < extract->waiting_count; index++) {
		free(extract->waiting[index]);
		extract->waiting[index] = NULL;
	}
	extract->waiting_count = 0;
}
