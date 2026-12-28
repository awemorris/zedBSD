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
	uint32_t width;
	uint32_t height;
	int password_stdin;
	int options;
	int valid;
	int error;
	int i;

	memset(out, 0, sizeof(*out));

	/* A password on the command line is refused first, whatever else is wrong. */
	for (i = 1; i < argc; i++) {
		if (strncmp(argv[i], "--password=", 11U) == 0) {
			fprintf(stderr, "rdp: a password is not taken on the command line; use --password-stdin\n");
			return EINVAL;
		}
	}

	domain = NULL;
	spec = NULL;
	width = ARGS_WIDTH;
	height = ARGS_HEIGHT;
	password_stdin = 0;
	options = 0;
	for (i = 1; i < argc; i++) {
		arg = argv[i];
		if (strncmp(arg, "--width=", 8U) == 0) {
			args_size(arg + 8, 320UL, 7680UL, &width);
			options = 1;
		} else if (strncmp(arg, "--height=", 9U) == 0) {
			args_size(arg + 9, 200UL, 4320UL, &height);
			options = 1;
		} else if (strncmp(arg, "--domain=", 9U) == 0) {
			domain = arg + 9;
			options = 1;
		} else if (strcmp(arg, "--password-stdin") == 0) {
			password_stdin = 1;
			options = 1;
		} else if (arg[0] == '-' || spec != NULL) {
			return args_usage();
		} else {
			spec = arg;
		}
	}

	/* Without a target only an empty command line is understood. */
	if (spec == NULL) {
		if (options != 0)
			return args_usage();
		return 0;
	}

	error = rdp_hosts_parse_target(spec, ARGS_PORT, &out->target);
	if (error != 0)
		return args_usage();

	/* The target's own domain comes before --domain's. */
	if (domain != NULL && out->target.domain[0] == '\0') {
		valid = rdp_hosts_text_valid(domain);
		if (valid == 0 || strlen(domain) >= sizeof(out->target.domain))
			return args_usage();
		memcpy(out->target.domain, domain, strlen(domain) + 1U);
	}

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

	if (size == 0U)
		return EINVAL;
	length = 0U;
	returned = 0;
	error = 0;
	c = '\0';
	for (;;) {
		got = read(fd, &c, 1U);
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0)
			error = errno;
		if (got <= 0 || c == '\n')
			break;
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
			out[length++] = '\r';
			returned = 0;
		}
		if (c == '\r') {
			returned = 1;
			continue;
		}
		if (length + 1U >= size) {
			error = EINVAL;
			break;
		}
		out[length++] = c;
	}

	/* A CR that ended the input without a LF belongs to the line. */
	if (error == 0 && returned && got == 0) {
		if (length + 1U >= size)
			error = EINVAL;
		else
			out[length++] = '\r';
	}

	out[length] = '\0';
	OPENSSL_cleanse(&c, sizeof(c));
	if (error != 0)
		OPENSSL_cleanse(out, size);

	return error;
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

	value = strtoul(text, NULL, 10);
	if (value >= low && value <= high)
		*size = (uint32_t)value;
}
