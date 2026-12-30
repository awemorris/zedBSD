/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks Video Player's vp_title() and vp_opened(), cut out of main.c: the
 * title names the file without its folders, and the recent list gets the
 * absolute path.  It runs in a folder that has movies/film.mp4.
 */

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <keiland/keiland_tr.h>

/* What the function under test is given of the player. */
struct kl_window;
struct vp_player {
	struct kl_window *window;
};

static void kl_window_set_title(struct kl_window *window, const char *title);
static int kl_recent_add(const char *path, const char *application);
static void vp_log(const char *format, int error);
static void check(int holds, const char *what);

/* What the function told the window and the recent list. */
static char test_title[1024];
static char test_recent[PATH_MAX];
static char test_application[64];
static int test_failed;

#include "vp-opened.inc"

/* Runs the checks. */
int
main(void)
{
	struct vp_player player;
	char wanted[PATH_MAX];
	char *folder;
	int differs;
	size_t length;

	/* A relative path: the name alone in the title, the absolute path in the list. */
	memset(&player, 0, sizeof(player));
	vp_opened(&player, "movies/film.mp4");
	differs = strcmp(test_title, "film.mp4 \xe2\x80\x94 Video Player");
	check(differs == 0, "title of a path");
	folder = realpath(".", NULL);
	snprintf(wanted, sizeof(wanted), "%s/movies/film.mp4", folder);
	free(folder);
	differs = strcmp(test_recent, wanted);
	check(differs == 0, "recent path");
	differs = strcmp(test_application, "videoplayer");
	check(differs == 0, "recent application");

	/* A file that went away meanwhile is named but not listed. */
	test_recent[0] = '\0';
	vp_opened(&player, "gone.mp4");
	differs = strcmp(test_title, "gone.mp4 \xe2\x80\x94 Video Player");
	check(differs == 0, "title of a name");
	length = strlen(test_recent);
	check(length == 0U, "a file that is gone is not listed");

	/* The verdict. */
	if (test_failed) {
		printf("videoplayer-opened-host-test: FAIL\n");
		return 1;
	}

	/* Succeeded. */
	printf("videoplayer-opened-host-test: PASS\n");
	return 0;
}

/* Keeps the title the window was given. */
static void
kl_window_set_title(
	struct kl_window *window,
	const char *title)
{
	/* The window is not looked at. */
	(void)window;
	snprintf(test_title, sizeof(test_title), "%s", title);
}

/* Keeps what the recent list was given. */
static int
kl_recent_add(
	const char *path,
	const char *application)
{
	/* Succeeded: both kept. */
	snprintf(test_recent, sizeof(test_recent), "%s", path);
	snprintf(test_application, sizeof(test_application), "%s", application);
	return 0;
}

/* Prints a line of the player's log. */
static void
vp_log(
	const char *format,
	int error)
{
	/* The format is the player's. */
	(void)format;
	printf("log error=%d\n", error);
}

/* Notes a check that does not hold. */
static void
check(
	int holds,
	const char *what)
{
	/* A failure is named. */
	if (holds)
		return;
	printf("not so: %s\n", what);
	test_failed = 1;
}
