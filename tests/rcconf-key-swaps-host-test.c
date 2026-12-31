/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the console's key swaps in the rc.conf the system ships: both are off
 * as shipped, and the example in its comments turns both on once it is
 * uncommented.
 *
 * The arguments are the shipped file and a path the test may write.
 */

#include "userland/base/service/rcconf.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct rcconf_model model;

static void check(int condition, const char *what);
static int swap_on(const char *setting);

int
main(
	int argc,
	char **argv)
{
	static const char *const example[] = {
		"    # settings:\n",
		"    #   swap_ctrl_caps: on\n",
		"    #   swap_alt_super: on\n",
	};
	char line[RCCONF_LINE_CAPACITY];
	FILE *source;
	FILE *copy;
	size_t index;
	size_t uncommented;

	check(argc == 3, "usage");
	check(rcconf_load(argv[1], &model) == 0, "the shipped file is read");
	check(swap_on("swap_ctrl_caps") == 0, "shipped with ctrl_caps off");
	check(swap_on("swap_alt_super") == 0, "shipped with alt_super off");

	/* Writes a copy with the example's lines uncommented. */
	source = fopen(argv[1], "r");
	copy = fopen(argv[2], "w");
	check(source != NULL && copy != NULL, "the files open");
	uncommented = 0;
	while (fgets(line, sizeof(line), source) != NULL) {
		for (index = 0; index < sizeof(example) / sizeof(example[0]); index++) {
			if (strcmp(line, example[index]) != 0)
				continue;

			/* Takes out the "# " that comments the line. */
			memmove(line + 4, line + 6, strlen(line + 6) + 1U);
			uncommented++;
			break;
		}
		(void)fputs(line, copy);
	}
	(void)fclose(source);
	(void)fclose(copy);

	check(uncommented == sizeof(example) / sizeof(example[0]), "the example is in the file");
	check(rcconf_load(argv[2], &model) == 0, "the uncommented example is read");
	check(swap_on("swap_ctrl_caps") == 1, "the example turns ctrl_caps on");
	check(swap_on("swap_alt_super") == 1, "the example turns alt_super on");

	printf("rcconf-key-swaps-host-test: ok\n");
	return 0;
}

/* Stops the test at a condition that does not hold. */
static void
check(
	int condition,
	const char *what)
{
	if (condition)
		return;

	printf("rcconf-key-swaps-host-test: FAIL (%s)\n", what);
	exit(1);
}

/* Reports whether one swap of getty_console is on, as getty asks. */
static int
swap_on(
	const char *setting)
{
	return rcconf_setting_on(&model, "getty_console", setting, 0);
}
