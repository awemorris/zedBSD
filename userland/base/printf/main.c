/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Formats and writes its arguments (POSIX XCU printf): the shell's printf builtin as a command of its own.
 * The builtin and the command are the same source
 * (userland/base/sh/printf.c), so they behave alike.
 */

#include "userland/base/common/command.h"
#include "userland/base/sh/shell.h"

/*
 * Runs the command.
 */
int
main(
	int argc,
	char **argv)
{
	int status;

	/* The builtin, then its output written out. */
	status = sh_builtin_printf(argc, argv);
	status = command_finish_output(status);

	/* The builtin's status, or a failure when the output was lost. */
	return status;
}
