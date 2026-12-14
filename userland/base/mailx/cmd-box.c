/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The commands of Receive Mode that read and change a mailbox.  Until Receive Mode is built, each is a command that says it is not available.
 */

#include "userland/base/mailx/mailx.h"

#ifndef UNUSED_PARAMETER
#define UNUSED_PARAMETER(parameter) ((void)(parameter))
#endif

/* Refuses the quit command, which is not available yet. */
int
mx_cmd_quit(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the exit command, which is not available yet. */
int
mx_cmd_exit(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the file command, which is not available yet. */
int
mx_cmd_file(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the folders command, which is not available yet. */
int
mx_cmd_folders(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the headers command, which is not available yet. */
int
mx_cmd_headers(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the from command, which is not available yet. */
int
mx_cmd_from(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the z command, which is not available yet. */
int
mx_cmd_scroll(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the = command, which is not available yet. */
int
mx_cmd_number(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the print command, which is not available yet. */
int
mx_cmd_print(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the delete command, which is not available yet. */
int
mx_cmd_delete(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the undelete command, which is not available yet. */
int
mx_cmd_undelete(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the hold command, which is not available yet. */
int
mx_cmd_hold(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the mbox command, which is not available yet. */
int
mx_cmd_mbox(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the touch command, which is not available yet. */
int
mx_cmd_touch(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the next command, which is not available yet. */
int
mx_cmd_next(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}
