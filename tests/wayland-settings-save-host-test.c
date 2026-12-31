/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The settings' store written while the session goes on: a write given,
 * run and taken holds the changes of its time; a change made meanwhile is
 * the next write's; and with nothing changed nothing is given.  The home
 * is the argument, with an empty desktop.conf.
 */

#include "settings-store.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

static int failures;

/* Reports one check. */
static void
check(
	int ok,
	const char *what)
{
	/* One line a check. */
	printf("%s %s\n", ok ? "ok" : "FAIL", what);
	if (!ok)
		failures++;
}

/* Tells whether the file has a line. */
static int
file_has(
	const char *path,
	const char *line)
{
	char text[4096];
	size_t length;
	FILE *file;

	/* The whole file, which is short here. */
	file = fopen(path, "r");
	if (file == NULL)
		return 0;
	length = fread(text, 1U, sizeof(text) - 1U, file);
	text[length] = '\0';
	(void)fclose(file);

	/* Reports whether the line is there. */
	return strstr(text, line) != NULL;
}

int
main(
	int argc,
	char **argv)
{
	static struct kwl_settings_store store;
	int error;

	/* The home. */
	if (argc != 2)
		return 2;
	(void)kwl_settings_store_open(&store, argv[1]);
	(void)kwl_settings_store_load(&store);

	/* The first write, with a change made while it runs. */
	(void)kwl_settings_store_choose(&store, "mouse.speed", "80");
	error = kwl_settings_store_save_give(&store);
	check(error == 0 && store.writer.given, "the first write is given");
	(void)kwl_settings_store_choose(&store, "mouse.speed", "120");
	error = kwl_settings_store_save_give(&store);
	check(error == EBUSY, "one write at a time");
	kwl_settings_store_save_run(&store.writer);
	check(file_has(store.path, "mouse.speed=80\n"), "the first write is in the file");
	kwl_settings_store_save_taken(&store);

	/* The next holds the change made meanwhile. */
	error = kwl_settings_store_save_give(&store);
	check(error == 0 && store.writer.given, "the next write is given");
	kwl_settings_store_save_run(&store.writer);
	kwl_settings_store_save_taken(&store);
	check(file_has(store.path, "mouse.speed=120\n"), "the next write is in the file");

	/* Nothing changed: nothing to write. */
	error = kwl_settings_store_save_give(&store);
	check(error == 0 && !store.writer.given, "without a change nothing is given");

	/* A write given that never ran is written at the end. */
	(void)kwl_settings_store_choose(&store, "mouse.speed", "90");
	(void)kwl_settings_store_save_give(&store);
	error = kwl_settings_store_finish(&store);
	check(error == 0 && file_has(store.path, "mouse.speed=90\n"), "a write that never ran is written at the end");
	kwl_settings_store_close(&store);

	/* Reports. */
	printf("%s\n", failures == 0 ? "PASS" : "FAIL");
	return failures == 0 ? 0 : 1;
}
