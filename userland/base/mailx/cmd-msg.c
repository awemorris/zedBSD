/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The commands of Receive Mode that work on messages.  Until Receive Mode is built, each is a command that says it is not available.
 */

#include "userland/base/mailx/mailx.h"

#ifndef UNUSED_PARAMETER
#define UNUSED_PARAMETER(parameter) ((void)(parameter))
#endif

/* Refuses the top command, which is not available yet. */
int
mx_cmd_top(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the dp command, which is not available yet. */
int
mx_cmd_dp(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the save command, which is not available yet. */
int
mx_cmd_save(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the copy command, which is not available yet. */
int
mx_cmd_copy(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the write command, which is not available yet. */
int
mx_cmd_write(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the pipe command, which is not available yet. */
int
mx_cmd_pipe(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the size command, which is not available yet. */
int
mx_cmd_size(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the edit command, which is not available yet. */
int
mx_cmd_edit(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the ! command, which is not available yet. */
int
mx_cmd_shell_command(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the shell command, which is not available yet. */
int
mx_cmd_shell(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the help command, which is not available yet. */
int
mx_cmd_help(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the list command, which is not available yet. */
int
mx_cmd_list(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}
