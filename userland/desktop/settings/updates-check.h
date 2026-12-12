/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * How the Updates page reads what sysinst prints.
 *
 * "sysinst list -u" prints a line a part of the base system and a line a
 * package, the fields separated by one tab:
 *
 *   NAME  VERSION  AVAILABLE  COMMENT
 *
 * AVAILABLE is "-" when the installed one is the newest, the newest version
 * when it is newer, "?" when sysinst cannot say, and "missing" for a default
 * package that is not installed.  "sysinst upgrade" prints the lines of its
 * progress (STEP, WARN, DONE).  Neither reading needs the window, so both
 * are kept apart from the page.
 */

#ifndef USERLAND_DESKTOP_SETTINGS_UPDATES_CHECK_H
#define USERLAND_DESKTOP_SETTINGS_UPDATES_CHECK_H

#include <stddef.h>

/* The longest tag or version the check keeps. */
#define SE_CHECK_TEXT		64U

/*
 * What the lines of one "sysinst list -u" told.
 *
 * One lives while the page reads the output of one check; it is emptied
 * before the check starts and read when the check has ended.
 */
struct se_check {
	/* The AVAILABLE field of the kernel's line; empty when there was none. */
	char kernel[SE_CHECK_TEXT];

	/* The AVAILABLE field of the root file system's line; empty when there was none. */
	char rootfs[SE_CHECK_TEXT];

	/* How many packages have a newer version or are missing. */
	unsigned packages;
};

/* What a check came to. */
#define SE_CHECK_UNKNOWN	0U
#define SE_CHECK_CURRENT	1U
#define SE_CHECK_AVAILABLE	2U

/* The kinds of a line of the progress of "sysinst upgrade". */
#define SE_LINE_IGNORED		0U
#define SE_LINE_UPDATE		1U
#define SE_LINE_DOWNLOAD	2U
#define SE_LINE_STAGING		3U
#define SE_LINE_APPLYING	4U
#define SE_LINE_KERNEL		5U
#define SE_LINE_PRUNING		6U
#define SE_LINE_DEFAULTS	7U
#define SE_LINE_PACKAGES	8U
#define SE_LINE_STEP_OTHER	9U
#define SE_LINE_WARN		10U
#define SE_LINE_DONE_CURRENT	11U
#define SE_LINE_DONE_UPGRADED	12U
#define SE_LINE_DONE_REBOOT	13U

void se_check_reset(struct se_check *check);
void se_check_line(struct se_check *check, const char *line);
unsigned se_check_result(const struct se_check *check, char *tag, size_t capacity, unsigned *packages);
unsigned se_upgrade_line(const char *line, const char **argument);

#endif
