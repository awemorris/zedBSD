/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The command line: --width=, --height=, --domain=, --password-stdin and one
 * target, [rdp://][domain\][user@]host[:port].  What is not understood is
 * refused without printing it, as it may be a password.
 */

#include "args.h"

#include <crypto/crypto.h>

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The server's port when the target names none, and the desktop's size when the command line names none. */
#define ARGS_PORT		3389U
#define ARGS_WIDTH		1280U
#define ARGS_HEIGHT		720U

static int args_usage(void);
static void args_size(const char *text, unsigned long low, unsigned long high, uint32_t *size);

/*
 * Reads the command line into out.  Without arguments there is no target; an
 * option without a target, a second target or an unknown option is refused.
 */
int
rdp_parse_args(
	int argc,
	char **argv,
	struct rdp_options *out)
{
	const char *domain;
	const char *spec;
	const char *arg;
	size_t length;
	uint32_t width;
	uint32_t height;
	int password_stdin;
	int options;
	int valid;
	int error;
	int password;
	int width_option;
	int height_option;
	int domain_option;
	int stdin_option;
	int i;

	/* Starts from no target and no password. */
	memset(out, 0, sizeof(*out));

	/* A password on the command line is refused first, whatever else is wrong. */
	for (i = 1; i < argc; i++) {
		password = strncmp(argv[i], "--password=", 11U);
		if (password == 0) {
			fprintf(stderr, "rdp: a password is not taken on the command line; use --password-stdin\n");
			return EINVAL;
		}
	}

	/* Takes the options and the one target, with the default size. */
	domain = NULL;
	spec = NULL;
	width = ARGS_WIDTH;
	height = ARGS_HEIGHT;
	password_stdin = 0;
	options = 0;
	for (i = 1; i < argc; i++) {
		arg = argv[i];
		width_option = strncmp(arg, "--width=", 8U);
		height_option = strncmp(arg, "--height=", 9U);
		domain_option = strncmp(arg, "--domain=", 9U);
		stdin_option = strcmp(arg, "--password-stdin");

		/* An option sets its value; anything else is the target. */
		if (width_option == 0) {
			args_size(arg + 8, 320UL, 7680UL, &width);
			options = 1;
		} else if (height_option == 0) {
			args_size(arg + 9, 200UL, 4320UL, &height);
			options = 1;
		} else if (domain_option == 0) {
			domain = arg + 9;
			options = 1;
		} else if (stdin_option == 0) {
			password_stdin = 1;
			options = 1;
		} else if (arg[0] == '-' || spec != NULL) {
			error = args_usage();
			return error;
		} else {
			spec = arg;
		}
	}

	/* Without a target only an empty command line is understood. */
	if (spec == NULL) {
		if (options != 0) {
			error = args_usage();
			return error;
		}

		/* Succeeded: there is no target to connect to. */
		return 0;
	}

	/* Takes apart the target. */
	error = rdp_hosts_parse_target(spec, ARGS_PORT, &out->target);
	if (error != 0) {
		error = args_usage();
		return error;
	}

	/* The target's own domain comes before --domain's. */
	if (domain != NULL && out->target.domain[0] == '\0') {
		valid = rdp_hosts_text_valid(domain);
		length = strlen(domain);
		if (valid == 0 || length >= sizeof(out->target.domain)) {
			error = args_usage();
			return error;
		}

		/* Takes --domain's, which fits. */
		memcpy(out->target.domain, domain, length + 1U);
	}

	/* Hands the target and its size to the caller. */
	out->target.width = width;
	out->target.height = height;
	out->have_target = 1;
	out->password_stdin = password_stdin;

	/* Succeeded. */
	return 0;
}

/*
 * Reads one line from fd a byte at a time, so nothing after it is taken and no
 * copy is left in a buffer; the line's end (LF or CR LF) is left out.  On an
 * error out is erased.
 */
int
rdp_read_password(
	int fd,
	char *out,
	size_t size)
{
	ssize_t got;
	size_t length;
	char c;
	int returned;
	int error;

	/* There must be room for the ending NUL. */
	if (size == 0U)
		return EINVAL;

	/* Reads until the line's end or the input's. */
	length = 0U;
	returned = 0;
	error = 0;
	c = '\0';
	for (;;) {
		/* One byte; an interrupted read is tried again. */
		got = read(fd, &c, 1U);
		if (got < 0 && errno == EINTR)
			continue;

		/* Any other failure ends the line with its reason. */
		if (got < 0)
			error = errno;

		/* The line's end or the input's ends the line. */
		if (got <= 0 || c == '\n')
			break;

		/* A NUL cannot be part of a password. */
		if (c == '\0') {
			error = EINVAL;
			break;
		}

		/* A CR is held until it is seen whether a LF follows. */
		if (returned) {
			if (length + 1U >= size) {
				error = EINVAL;
				break;
			}

			/* The CR was part of the line after all. */
			out[length++] = '\r';
			returned = 0;
		}

		/* A CR is kept back. */
		if (c == '\r') {
			returned = 1;
			continue;
		}

		/* A line that does not fit is refused. */
		if (length + 1U >= size) {
			error = EINVAL;
			break;
		}

		/* Takes the character. */
		out[length++] = c;
	}

	/* A CR that ended the input without a LF belongs to the line. */
	if (error == 0 && returned && got == 0) {
		if (length + 1U >= size)
			error = EINVAL;
		else
			out[length++] = '\r';
	}

	/* Ends the string and erases the last byte read. */
	out[length] = '\0';
	OPENSSL_cleanse(&c, sizeof(c));

	/* A line that failed leaves no part of the password. */
	if (error != 0) {
		OPENSSL_cleanse(out, size);
		return error;
	}

	/* Succeeded: out holds the line. */
	return 0;
}

/* Prints how the program is run; returns EINVAL. */
static int
args_usage(void)
{
	fprintf(stderr, "usage: rdp [--width=N] [--height=N] [--domain=D] [--password-stdin] [domain\\][user@]host[:port]\n");
	return EINVAL;
}

/* Takes a size from its option when it is in range; keeps the default otherwise. */
static void
args_size(
	const char *text,
	unsigned long low,
	unsigned long high,
	uint32_t *size)
{
	unsigned long value;

	/* A value out of range is not taken. */
	value = strtoul(text, NULL, 10);
	if (value >= low && value <= high)
		*size = (uint32_t)value;
}
