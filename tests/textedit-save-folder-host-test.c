/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests the folder Text Editor's file chooser opens at: the document's, and
 * to save the document of a folder that takes no new file, Documents or the
 * home folder.  The argument is an empty folder to work in.
 */

#include "textedit.h"

#include <keiland/keiland.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The editor under test and its fonts (nothing is drawn). */
static struct te_text font;
static struct te_app editor;

/* The folder the chooser was last opened at, and how many checks failed. */
static char chosen[4096];
static int failures;

static int choose(void *data, int saving, const char *folder, const char *name);
static void expect(const char *path, enum te_action action, const char *folder);

/* Text Editor's log is not read here. */
void
te_log(
	const char *format,
	...)
{
	(void)format;
}

/* A clock that stands still. */
uint64_t
te_clock(void)
{
	/* Any time. */
	return 1000U;
}

/* The language of the desktop. */
const char *
kl_tr_language(void)
{
	/* English. */
	return "en";
}

/* The desktop's look. */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	(void)appearance;

	/* The light one. */
	return KL_APPEARANCE_LIGHT;
}

/* Runs the checks. */
int
main(
	int argc,
	char **argv)
{
	int error;

	/* The fonts, by their paths from the top of the tree, then the empty folder. */
	if (argc != 2)
		return 2;
	error = te_text_open(&font, "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf", "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf");
	if (error == 0)
		error = chdir(argv[1]);
	if (error != 0)
		return 2;

	/* A home without Documents, a folder that can be written to, and one that cannot. */
	(void)mkdir("home", 0755);
	(void)mkdir("open", 0755);
	(void)mkdir("closed", 0555);
	(void)setenv("HOME", "home", 1);
	te_app_init(&editor, &font, &font, 900, 680);
	editor.host.choose = choose;

	/* The document's own folder, and home for a new document. */
	expect("open/a.txt", TE_ACTION_SAVE_AS, "open");
	expect("closed/a.txt", TE_ACTION_OPEN, "closed");
	expect("", TE_ACTION_SAVE_AS, "home");

	/* A folder that takes no new file: home, and Documents once there is one. */
	expect("closed/a.txt", TE_ACTION_SAVE_AS, "home");
	(void)mkdir("home/Documents", 0755);
	expect("closed/a.txt", TE_ACTION_SAVE_AS, "home/Documents");
	expect("", TE_ACTION_SAVE_AS, "home");
	te_app_release(&editor);

	/* The outcome. */
	if (failures != 0)
		return 1;

	/* Succeeded: every folder was the one expected. */
	return 0;
}

/* Keeps the folder the chooser would open at. */
static int
choose(
	void *data,
	int saving,
	const char *folder,
	const char *name)
{
	(void)data;
	(void)saving;
	(void)name;
	(void)snprintf(chosen, sizeof(chosen), "%s", folder);

	/* The chooser opened. */
	return 0;
}

/* Asks for the chooser with a document at a path and checks its folder. */
static void
expect(
	const char *path,
	enum te_action action,
	const char *folder)
{
	int same;

	/* The chooser, asked for once. */
	chosen[0] = '\0';
	editor.choosing = 0;
	(void)snprintf(editor.path, sizeof(editor.path), "%s", path);
	te_app_action(&editor, action);

	/* Its folder. */
	same = strcmp(chosen, folder);
	if (same != 0) {
		printf("path=%s action=%d: %s, not %s\n", path, (int)action, chosen, folder);
		failures++;
	}
}
