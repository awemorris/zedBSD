/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ways to open a type of file, which Files offers and Settings' Default
 * Apps chooses among.
 *
 * The ways come, the first being the default, from the way the user chose
 * for the type (Always Open With), then from three lists, the first match of
 * the earliest list first: the user's own
 * $XDG_CONFIG_HOME/keiland/open-with, the system's /etc/keiland/open-with,
 * and the built-in table below.  A list's line is
 *
 *	PATTERNS<TAB>NAME<TAB>COMMAND
 *
 * where PATTERNS are MIME-type globs separated by commas (a star stands for
 * any characters, as in the shell), NAME is what the window shows, and
 * COMMAND is run by the shell with %f standing for the file's path, quoted
 * for the shell (the path is added at the end when there is no %f).  A
 * command that starts with "@terminal " runs the rest in a new terminal
 * window; "@quicklook" shows the file in Quick Look, and "@extract" has
 * Files extract an archive into a folder beside it.  Lines starting with
 * '#' are comments.
 *
 * The lists are read each time they are asked for, so an edit takes effect
 * at once, and nothing of them is kept.  They are only read: the lists are
 * the user's and the system's to write.
 *
 * The way chosen for a type is the desktop's setting
 * files.open-with.<type> (libkeiland's kl_settings_*: "<name><TAB>
 * <command>", kept by libkeiland in ~/.config/keiland/files.conf); no
 * settings file is opened here.  The lines an earlier Files wrote into the
 * user's list after a "# set by Files" comment are not read any more.
 */

#include "open-with.h"

#include <keiland/keiland.h>

#include "userland/desktop/paths.h"

#include <errno.h>
#include <fnmatch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The system's list, and the user's under the configuration folder. */
#define OW_SYSTEM_LIST		KEILAND_SYSCONFDIR "/keiland/open-with"
#define OW_USER_LIST		"keiland/open-with"

/* The longest line of a list, and the longest path of a list or a program. */
#define OW_LINE			1024
#define OW_PATH			1024

/* The comment an earlier Files put before a line it wrote into the user's list (such lines are passed over). */
#define OW_MARK			"# set by Files"

/* The application's name in the desktop's settings, and the prefix of the key of a type's chosen way. */
#define OW_SETTINGS_APP		"files"
#define OW_SETTINGS_PREFIX	"files.open-with."

/* The picture types Image Viewer reads (it tells them by their first bytes, and reads no others). */
#define OW_IMAGE_TYPES		"image/png,image/jpeg,image/gif"

/* The types that read as text for the viewers, beyond text/ itself. */
#define OW_TEXT_TYPES		"text/" "*,application/json,application/xml,application/x-shellscript,application/javascript"

/*
 * One built-in way to open files: the types it fits, its name, its command,
 * and the program it needs (NULL when it needs none), without which it is
 * not offered.
 */
struct ow_builtin {
	const char *patterns;
	const char *name;
	const char *command;
	const char *needs;
};

/*
 * The built-in ways, after the lists of the user and the system: the
 * system's defaults.  Each application opens the kinds it reads when it is
 * installed: a PDF in PDF Viewer, a PNG, JPEG or
 * GIF picture in Image Viewer (which reads no other kind; the others stay
 * with Quick Look), a video in Video Player, an m4a, MP3 or WAVE song in
 * Music, an archive is extracted by Files (only one by its name), an HTML
 * page in
 * the Browser, and text in Text Editor.
 * Anything the others do not fit is shown by less in a terminal.
 */
static const struct ow_builtin ow_builtins[] = {
	{ "application/zip", "Extract", "@extract", "unzip" },
	{ "application/x-tar,application/gzip", "Extract", "@extract", "tar" },
	{ "application/pdf", "PDF Viewer", KEILAND_BINDIR "/pdfviewer %f", "pdfviewer" },
	{ OW_IMAGE_TYPES, "Image Viewer", KEILAND_BINDIR "/imageview %f", "imageview" },
	{ "image/" "*", "Quick Look", "@quicklook", NULL },
	{ "video/" "*", "Video Player", KEILAND_BINDIR "/videoplayer %f", "videoplayer" },
	{ "audio/mp4", "Music", KEILAND_BINDIR "/music %f", "music" },
	{ "audio/mpeg", "Music", KEILAND_BINDIR "/music %f", "music" },
	{ "audio/flac", "Music", KEILAND_BINDIR "/music %f", "music" },
	{ "audio/wav", "Music", KEILAND_BINDIR "/music %f", "music" },
	{ "text/html", "Browser", KEILAND_BINDIR "/browser %f", "browser" },
	{ "application/x-mswinurl", "Browser", "@weblink", NULL },
	{ OW_TEXT_TYPES, "Text Editor", KEILAND_BINDIR "/textedit %f", "textedit" },
	{ OW_TEXT_TYPES, "Terminal (less)", "@terminal less %f", NULL },
	{ OW_TEXT_TYPES, "Emacs", "@terminal emacs %f", "emacs" },
	{ OW_TEXT_TYPES, "Terminal (ed)", "@terminal ed %f", "ed" },
	{ "*", "Terminal (less)", "@terminal less %f", NULL }
};

/* The folders a needed program is looked for in. */
static const char *const ow_program_folders[] = {KEILAND_BINDIR, "/bin", "/usr/bin", "/usr/local/bin"};

static int ow_user_list(char *list, size_t size);
static int ow_choice_key(const char *type, char *key, size_t size);
static int ow_choice_write(const char *key, const char *value);
static int ow_is_mark(const char *line);
static void ow_read_list(const char *path, const char *type, struct ow_way *ways, int capacity, int *count);
static int ow_parse_line(char *line, char **patterns, char **name, char **command);
static int ow_matches(const char *patterns, const char *type);
static int ow_program_exists(const char *program);

/*
 * Fills the ways the lists and the built-in table offer for a type, the
 * default of a user without a choice first, and returns how many there are.
 * The way the user chose is not among them unless a list or the table has
 * it.
 */
int
ow_offers(
	const char *type,
	struct ow_way *ways,
	int capacity)
{
	char list[OW_PATH];
	size_t index;
	int matched;
	int found;
	int count;
	int error;

	/* The user's list, when there is a place for it. */
	count = 0;
	error = ow_user_list(list, sizeof(list));
	if (error == 0)
		ow_read_list(list, type, ways, capacity, &count);

	/* The system's list. */
	ow_read_list(OW_SYSTEM_LIST, type, ways, capacity, &count);

	/* The built-in ways that fit, and whose program is there. */
	for (index = 0; index < sizeof(ow_builtins) / sizeof(ow_builtins[0]); index++) {
		matched = ow_matches(ow_builtins[index].patterns, type);
		if (matched == 0)
			continue;

		/* A way that needs a program the system does not have is left out. */
		if (ow_builtins[index].needs != NULL) {
			found = ow_program_exists(ow_builtins[index].needs);
			if (found == 0)
				continue;
		}

		/* It is offered. */
		ow_add(ways, capacity, &count, ow_builtins[index].name, ow_builtins[index].command);
	}

	/* Reports how many ways there are. */
	return count;
}

/*
 * Reads the way the user chose for a type from the desktop's settings;
 * returns 0, or an errno value when there is none (a value the setting
 * cannot mean is none).
 */
int
ow_choice(
	const char *type,
	struct ow_way *way)
{
	struct kl_settings *settings;
	char key[KL_SETTINGS_KEY_MAX];
	char value[KL_SETTINGS_VALUE_MAX];
	size_t name_length;
	size_t command_length;
	char *tab;
	int error;

	/* Makes the type's key. */
	error = ow_choice_key(type, key, sizeof(key));
	if (error != 0)
		return error;

	/* Opens the settings now (another window may have chosen meanwhile). */
	settings = kl_settings_open(NULL, OW_SETTINGS_APP);
	if (settings == NULL)
		return ENOMEM;

	/* Reads the setting; without a way chosen there is none. */
	error = kl_settings_get(settings, key, value, sizeof(value), NULL);
	if (error != 0) {
		kl_settings_close(settings);
		return error;
	}

	/* Closes the settings, which are not needed any more. */
	kl_settings_close(settings);

	/* Finds the tab between the name and the command. */
	tab = strchr(value, '\t');
	if (tab == NULL)
		return EINVAL;

	/* Ends the name at the tab; a name too long for a way is refused. */
	*tab = '\0';
	name_length = strlen(value);
	if (name_length >= sizeof(way->name))
		return EINVAL;

	/* Gives the caller the name and the command after the tab. */
	memcpy(way->name, value, name_length + 1U);
	command_length = strlen(tab + 1);
	memcpy(way->command, tab + 1, command_length + 1U);

	/* Succeeded: the chosen way. */
	return 0;
}

/*
 * Chooses a way for a type ("<name><TAB><command>" in the desktop's
 * setting), or with a NULL way gives the type back to the system's default.
 *
 * Returns 0, or an errno value (EINVAL for a type or a way the setting
 * cannot hold, ENOENT without a home) with the setting as it was.
 */
int
ow_choose(
	const char *type,
	const struct ow_way *way)
{
	char key[KL_SETTINGS_KEY_MAX];
	char value[KL_SETTINGS_VALUE_MAX];
	int written;
	int error;

	/* Makes the type's key. */
	error = ow_choice_key(type, key, sizeof(key));
	if (error != 0)
		return error;

	/* No way: the key goes back to its default. */
	if (way == NULL) {
		error = ow_choice_write(key, NULL);
		if (error != 0)
			return error;

		/* Succeeded: no way is chosen for the type. */
		return 0;
	}

	/* Writes the way as "<name><TAB><command>"; one the setting cannot hold is refused. */
	written = snprintf(value, sizeof(value), "%s\t%s", way->name, way->command);
	if (written < 0 || (size_t)written >= sizeof(value))
		return EINVAL;

	/* Sets the key to the way. */
	error = ow_choice_write(key, value);
	if (error != 0)
		return error;

	/* Succeeded: the way is the type's choice. */
	return 0;
}

/* Adds a way to open a file unless one of the same name is there already or the list is full. */
void
ow_add(
	struct ow_way *ways,
	int capacity,
	int *count,
	const char *name,
	const char *command)
{
	int index;
	int match;

	/* No room. */
	if (*count >= capacity)
		return;

	/* A name offered already (by an earlier list) is not offered twice. */
	for (index = 0; index < *count; index++) {
		match = strcmp(ways[index].name, name);
		if (match == 0)
			return;
	}

	/* The way, at the end. */
	snprintf(ways[*count].name, sizeof(ways[*count].name), "%s", name);
	snprintf(ways[*count].command, sizeof(ways[*count].command), "%s", command);
	(*count)++;
}

/* Makes a type's key in the desktop's settings (files.open-with.<type>); returns 0 or EINVAL for a type it cannot hold. */
static int
ow_choice_key(
	const char *type,
	char *key,
	size_t size)
{
	int written;

	/* Joins the prefix and the type; a key that does not fit is refused. */
	written = snprintf(key, size, "%s%s", OW_SETTINGS_PREFIX, type);
	if (written < 0 || (size_t)written >= size)
		return EINVAL;

	/* Succeeded: the key (libkeiland checks the type's characters). */
	return 0;
}

/* Sets a key of Files' own settings (value NULL: back at its default), which libkeiland keeps; returns 0 or an errno value. */
static int
ow_choice_write(
	const char *key,
	const char *value)
{
	struct kl_settings *settings;
	int error;

	/* Opens Files' own settings. */
	settings = kl_settings_open(NULL, OW_SETTINGS_APP);
	if (settings == NULL)
		return ENOMEM;

	/* Sets the key, or puts it back at its default. */
	if (value != NULL) {
		error = kl_settings_set(settings, key, value, NULL);
	} else {
		error = kl_settings_reset(settings, key, NULL);
	}

	/* A refusal leaves the setting as it was. */
	if (error != 0) {
		kl_settings_close(settings);
		return error;
	}

	/* Closes the settings, which are not needed any more. */
	kl_settings_close(settings);

	/* Succeeded: libkeiland keeps the key. */
	return 0;
}

/* Finds the user's list: under $XDG_CONFIG_HOME, or ~/.config; ENOENT when neither is set. */
static int
ow_user_list(
	char *list,
	size_t size)
{
	const char *config;
	const char *home;
	int written;

	/* $XDG_CONFIG_HOME, when it is set. */
	config = getenv("XDG_CONFIG_HOME");
	if (config != NULL && config[0] != '\0') {
		written = snprintf(list, size, "%s/%s", config, OW_USER_LIST);
		if (written < 0 || (size_t)written >= size)
			return ENAMETOOLONG;

		/* Succeeded: the list under the configuration folder. */
		return 0;
	}

	/* Otherwise ~/.config; without a home there is no user's list. */
	home = getenv("HOME");
	if (home == NULL || home[0] == '\0')
		return ENOENT;

	/* The list under the home's configuration folder. */
	written = snprintf(list, size, "%s/.config/%s", home, OW_USER_LIST);
	if (written < 0 || (size_t)written >= size)
		return ENAMETOOLONG;

	/* Succeeded: the list under ~/.config. */
	return 0;
}

/* Tells whether a line of a list (with its end) is the comment an earlier Files put before its own lines. */
static int
ow_is_mark(
	const char *line)
{
	size_t length;
	int differs;

	/* The comment, followed by the line's end or nothing. */
	length = strlen(OW_MARK);
	differs = strncmp(line, OW_MARK, length);
	if (differs != 0)
		return 0;

	/* Nothing else may follow on the line. */
	if (line[length] == '\0')
		return 1;
	if (line[length] == '\n')
		return 1;
	if (line[length] == '\r')
		return 1;

	/* A longer comment is the user's. */
	return 0;
}

/* Adds the ways of a list that fit a type; a list that cannot be read adds none. */
static void
ow_read_list(
	const char *path,
	const char *type,
	struct ow_way *ways,
	int capacity,
	int *count)
{
	char line[OW_LINE];
	char *patterns;
	char *name;
	char *command;
	char *read;
	FILE *file;
	int after_mark;
	int is_mark;
	int parsed;
	int matched;

	/* The list. */
	file = fopen(path, "r");
	if (file == NULL)
		return;

	/* Each line that names a way to open the type. */
	after_mark = 0;
	for (;;) {
		read = fgets(line, sizeof(line), file);
		if (read == NULL)
			break;

		/* A line an earlier Files wrote (after its comment) is passed over: the choice is a setting now. */
		is_mark = ow_is_mark(line);
		if (after_mark) {
			/* after_mark tells the next line whether this one is Files' comment. */
			after_mark = is_mark;
			continue;
		}

		/* Remembers for the next line whether this one is Files' comment. */
		after_mark = is_mark;

		/* A comment, a blank or a malformed line says nothing. */
		parsed = ow_parse_line(line, &patterns, &name, &command);
		if (parsed == 0)
			continue;

		/* A line for other types says nothing either. */
		matched = ow_matches(patterns, type);
		if (matched == 0)
			continue;

		/* The way is offered. */
		ow_add(ways, capacity, count, name, command);
	}

	/* The list is not needed any more. */
	fclose(file);
}

/* Splits a list's line at its tabs into its patterns, name and command; zero for a line that is not one. */
static int
ow_parse_line(
	char *line,
	char **patterns,
	char **name,
	char **command)
{
	char *tab;
	size_t length;

	/* The line without its end. */
	length = strlen(line);
	while (length > 0U && (line[length - 1U] == '\n' || line[length - 1U] == '\r')) {
		line[length - 1U] = '\0';
		length--;
	}

	/* A blank line and a comment are not ways. */
	if (line[0] == '\0' || line[0] == '#')
		return 0;

	/* The patterns end at the first tab. */
	*patterns = line;
	tab = strchr(line, '\t');
	if (tab == NULL)
		return 0;
	*tab = '\0';

	/* The name ends at the second. */
	*name = tab + 1;
	tab = strchr(*name, '\t');
	if (tab == NULL)
		return 0;
	*tab = '\0';

	/* The command is the rest, and none of the three may be empty. */
	*command = tab + 1;
	if ((*patterns)[0] == '\0' || (*name)[0] == '\0' || (*command)[0] == '\0')
		return 0;

	/* Succeeded: the line is a way to open files. */
	return 1;
}

/* Tells whether a type fits one of the comma-separated globs of a list. */
static int
ow_matches(
	const char *patterns,
	const char *type)
{
	char pattern[128];
	const char *start;
	const char *end;
	size_t length;
	int miss;

	/* Each glob between the commas, spaces around it left out. */
	start = patterns;
	while (*start != '\0') {
		while (*start == ' ' || *start == ',')
			start++;
		if (*start == '\0')
			break;
		end = strchr(start, ',');
		if (end == NULL)
			end = start + strlen(start);

		/* The glob alone, without the spaces after it. */
		length = (size_t)(end - start);
		while (length > 0U && start[length - 1U] == ' ')
			length--;
		if (length >= sizeof(pattern))
			length = sizeof(pattern) - 1U;
		memcpy(pattern, start, length);
		pattern[length] = '\0';

		/* The type fits this glob. */
		miss = fnmatch(pattern, type, 0);
		if (miss == 0)
			return 1;

		/* The next glob. */
		start = end;
	}

	/* No glob fits. */
	return 0;
}

/* Tells whether a program of a name is in one of the folders programs are looked for in. */
static int
ow_program_exists(
	const char *program)
{
	char path[OW_PATH];
	int written;
	size_t index;
	int error;

	/* Each folder, for a file that may run. */
	for (index = 0; index < sizeof(ow_program_folders) / sizeof(ow_program_folders[0]); index++) {
		written = snprintf(path, sizeof(path), "%s/%s", ow_program_folders[index], program);
		if (written < 0 || (size_t)written >= sizeof(path))
			continue;
		error = access(path, X_OK);
		if (error == 0)
			return 1;
	}

	/* No folder has it. */
	return 0;
}
