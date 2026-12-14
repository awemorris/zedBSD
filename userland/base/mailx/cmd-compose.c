/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The commands of Receive Mode that compose messages, and the hooks Receive
 * Mode gives to composing.  Until Receive Mode is built, each is a command
 * that says it is not available.
 */

#include "userland/base/mailx/mailx.h"

#ifndef UNUSED_PARAMETER
#define UNUSED_PARAMETER(parameter) ((void)(parameter))
#endif

static int stub_insert(struct mx_draft *draft, const char *msglist, int indent, int all_fields);
static int stub_command(const char *line);

/*
 * The hooks composing uses for the escapes that need a mailbox.
 *
 * Until Receive Mode is built both say that they are not available.
 */
const struct mx_receive_hooks mx_compose_hooks = {
	stub_insert,
	stub_command
};

/* Refuses the mail command, which is not available yet. */
int
mx_cmd_mail(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the reply command, which is not available yet. */
int
mx_cmd_reply(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses the followup command, which is not available yet. */
int
mx_cmd_followup(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);

	/* Says that the command cannot be run. */
	fprintf(stderr, "mailx: %s: not available\n", name);

	/* The command failed. */
	return 1;
}

/* Refuses to insert messages, which is not available yet. */
static int
stub_insert(
	struct mx_draft *draft,
	const char *msglist,
	int indent,
	int all_fields)
{
	UNUSED_PARAMETER(draft);
	UNUSED_PARAMETER(msglist);
	UNUSED_PARAMETER(indent);
	UNUSED_PARAMETER(all_fields);

	/* Says that the escape cannot be run. */
	fprintf(stderr, "mailx: insert: not available\n");

	/* The escape failed. */
	return -1;
}

/* Refuses to run a mail command from composing, which is not available yet. */
static int
stub_command(
	const char *line)
{
	UNUSED_PARAMETER(line);

	/* Says that the escape cannot be run. */
	fprintf(stderr, "mailx: command: not available\n");

	/* The escape failed. */
	return -1;
}
