/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks Files' info_unread(), cut out of ui-info.c: a file that is not
 * text and has only the pager is one no application opens; text, code, a
 * file with an application, and a type whose pager the user chose are not.
 */

#include <stdio.h>
#include <string.h>

/* What the function under test is given of Files. */
#define FM_CATEGORY_FILE	0
#define FM_CATEGORY_TEXT	1
#define FM_CATEGORY_CODE	2
struct fm_opener {
	char name[64];
	char command[256];
};
struct fm_mime {
	const char *type;
	int category;
};

static int fm_apps_has_default(const char *type);
static void check(const char *what, int is, int wanted);

/* The type the user chose a way for. */
static const char *test_chosen = "";
static int test_failed;

#include "info-unread.inc"

/* Runs the checks. */
int
main(void)
{
	struct fm_opener pager = { "Terminal (less)", "@terminal less %f" };
	struct fm_opener music = { "Music", "/usr/bin/music %f" };
	struct fm_mime song = { "audio/mpeg", FM_CATEGORY_FILE };
	struct fm_mime text = { "text/plain", FM_CATEGORY_TEXT };
	struct fm_mime code = { "application/json", FM_CATEGORY_CODE };
	int unread;

	/* Only the pager for a song. */
	unread = info_unread(&pager, &song);
	check("a song with the pager alone", unread, 1);
	unread = info_unread(&music, &song);
	check("a song with an application", unread, 0);

	/* The pager for what it is for. */
	unread = info_unread(&pager, &text);
	check("text", unread, 0);
	unread = info_unread(&pager, &code);
	check("code", unread, 0);

	/* The user's own choice. */
	test_chosen = "audio/mpeg";
	unread = info_unread(&pager, &song);
	check("the user's pager", unread, 0);

	/* The verdict. */
	if (test_failed) {
		printf("files-no-app-host-test: FAIL\n");
		return 1;
	}

	/* Succeeded. */
	printf("files-no-app-host-test: PASS\n");
	return 0;
}

/* Tells whether the user chose a way for a type. */
static int
fm_apps_has_default(
	const char *type)
{
	int differs;

	/* The one the test names. */
	differs = strcmp(type, test_chosen);
	if (differs != 0)
		return 0;
	return 1;
}

/* Notes an answer that is not the one wanted. */
static void
check(
	const char *what,
	int is,
	int wanted)
{
	/* A failure is named. */
	if (is == wanted)
		return;
	printf("not so: %s: %d\n", what, is);
	test_failed = 1;
}
