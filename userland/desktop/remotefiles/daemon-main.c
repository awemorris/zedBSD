/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * remotefilesd: without an argument the parent (daemon.h), with --serve,
 * --try or --forget a child of it (child.h), which talks over descriptor 3.
 */

#include "userland/desktop/paths.h"
#include "userland/desktop/remotefiles/child.h"
#include "userland/desktop/remotefiles/daemon.h"

#include <string.h>

/* The exit status of arguments that mean nothing. */
#define DAEMON_MAIN_USAGE	78

/* The descriptor a child finds its parent on. */
#define DAEMON_MAIN_WIRE	3

/*
 * Runs the parent or a child.
 */
int
main(
	int argc,
	char **argv)
{
	const char *program;
	int serve;
	int test;
	int forget;

	/* The parent starts its children by the path it was started with. */
	if (argc <= 1) {
		program = KEILAND_LIBEXECDIR "/remotefilesd";
		if (argc == 1 && argv[0][0] == '/')
			program = argv[0];
		return rf_daemon_main(program);
	}

	/* A child's kind; START over the wire says the rest. */
	serve = strcmp(argv[1], "--serve");
	test = strcmp(argv[1], "--try");
	forget = strcmp(argv[1], "--forget");
	if (serve != 0 && test != 0 && forget != 0)
		return DAEMON_MAIN_USAGE;
	return rf_child_main(DAEMON_MAIN_WIRE);
}
