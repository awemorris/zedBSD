/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Remote Desktop program's command line and the password read from
 * standard input.  A password is never taken on the command line, where
 * every process could read it.
 */

#ifndef RDP_ARGS_H
#define RDP_ARGS_H

#include "apps/terminal/common/rdp-hosts.h"

#include <stddef.h>

/* What the command line asks for. */
struct rdp_options {
	struct rdp_host_entry target;
	int have_target;			/* A target was given. */
	int password_stdin;			/* The password is the first line of standard input. */
};

/* Reads the command line; prints why and returns EINVAL when it is not understood. */
int rdp_parse_args(int argc, char **argv, struct rdp_options *out);

/* Reads one line as the password; EINVAL when it does not fit or holds a NUL, else 0 or the read's errno value. */
int rdp_read_password(int fd, char *out, size_t size);

#endif
