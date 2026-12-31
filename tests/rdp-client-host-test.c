/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit tests for userland/desktop/rdp: the command line, the password
 * read from standard input, and the keyboard mapping.
 */

#include "userland/desktop/rdp/args.h"
#include "userland/desktop/rdp/rdp-client.h"
#include "userland/desktop/librdp/rdp.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int read_from(const void *bytes, size_t length, char *out, size_t size);
static void test_args(void);
static void test_password(void);
static void test_keys(void);

/*
 * Runs all zedBSD rdp client host unit tests.
 */
int
main(
	void)
{
	/* The command line, the password's line and the keys; a failed assert ends the run. */
	test_args();
	test_password();
	test_keys();

	/* Succeeded: every assert held. */
	printf("rdp-client-host-test: all tests passed\n");
	return 0;
}

/* Reads bytes as a password through a pipe; returns the reader's result. */
static int
read_from(
	const void *bytes,
	size_t length,
	char *out,
	size_t size)
{
	int ends[2];
	ssize_t written;
	int error;

	/* The bytes into the pipe, then the write end closed so the reader sees the end. */
	assert(pipe(ends) == 0);
	written = write(ends[1], bytes, length);
	assert(written == (ssize_t)length);
	assert(close(ends[1]) == 0);

	/* Reads them as the program reads standard input. */
	error = rdp_read_password(ends[0], out, size);
	assert(close(ends[0]) == 0);
	return error;
}

/* The command line. */
static void
test_args(
	void)
{
	static struct rdp_options options;
	char *argv1[] = {
		"rdp", "--width=1920", "--height=1080", "--domain=ZED", "awe@192.0.2.2:3390"
	};
	char *argv2[] = {
		"rdp", "rdp://CORP\\bob@workstation"
	};
	char *argv_option_only[] = {
		"rdp", "--width=800"
	};
	char *argv_password[] = {
		"rdp", "awe@host", "--password=Pa55-Secret"
	};
	char *argv_stdin[] = {
		"rdp", "--password-stdin", "--width=10", "host"
	};
	char *argv_none[] = {
		"rdp"
	};
	char *argv_two[] = {
		"rdp", "host", "Pa55-Secret"
	};
	char *argv_unknown[] = {
		"rdp", "--pasword=Pa55-Secret", "host"
	};
	char *argv_bad_port[] = {
		"rdp", "host:70000"
	};

	/* The options and user@host:port. */
	assert(rdp_parse_args(5, argv1, &options) == 0);
	assert(options.have_target == 1 && options.password_stdin == 0);
	assert(options.target.width == 1920U);
	assert(options.target.height == 1080U);
	assert(strcmp(options.target.domain, "ZED") == 0);
	assert(strcmp(options.target.password, "") == 0);
	assert(strcmp(options.target.user, "awe") == 0);
	assert(strcmp(options.target.host_name, "192.0.2.2") == 0);
	assert(options.target.port == 3390U);

	/* rdp:// with domain\user and the default port. */
	assert(rdp_parse_args(2, argv2, &options) == 0);
	assert(strcmp(options.target.domain, "CORP") == 0);
	assert(strcmp(options.target.user, "bob") == 0);
	assert(strcmp(options.target.host_name, "workstation") == 0);
	assert(options.target.port == RDP_DEFAULT_PORT);
	assert(options.target.width == 1280U && options.target.height == 720U);

	/* A password on the command line is refused, and so is an option without a target. */
	assert(rdp_parse_args(3, argv_password, &options) == EINVAL);
	assert(rdp_parse_args(2, argv_option_only, &options) == EINVAL);

	/* --password-stdin; a size out of range is ignored. */
	assert(rdp_parse_args(4, argv_stdin, &options) == 0);
	assert(options.password_stdin == 1 && options.target.width == 1280U);

	/* Nothing asked for. */
	assert(rdp_parse_args(1, argv_none, &options) == 0);
	assert(options.have_target == 0);

	/* A second target, an unknown option and a port out of range. */
	assert(rdp_parse_args(3, argv_two, &options) == EINVAL);
	assert(rdp_parse_args(3, argv_unknown, &options) == EINVAL);
	assert(rdp_parse_args(2, argv_bad_port, &options) == EINVAL);
}

/* The password's line. */
static void
test_password(
	void)
{
	char out[128];
	char line[200];
	size_t i;

	/* The first line, without its end; a lone return stays. */
	assert(read_from("secret\nmore\n", 12U, out, sizeof(out)) == 0);
	assert(strcmp(out, "secret") == 0);
	assert(read_from("secret\r\n", 8U, out, sizeof(out)) == 0);
	assert(strcmp(out, "secret") == 0);
	assert(read_from("secret", 6U, out, sizeof(out)) == 0);
	assert(strcmp(out, "secret") == 0);
	assert(read_from("a\rb\n", 4U, out, sizeof(out)) == 0);
	assert(strcmp(out, "a\rb") == 0);
	assert(read_from("\n", 1U, out, sizeof(out)) == 0);
	assert(strcmp(out, "") == 0);

	/* 127 bytes fit, with their line's end; 128 do not. */
	memset(line, 'x', sizeof(line));
	line[127] = '\r';
	line[128] = '\n';
	assert(read_from(line, 129U, out, sizeof(out)) == 0);
	assert(strlen(out) == 127U);
	memset(line, 'x', sizeof(line));
	line[128] = '\n';
	assert(read_from(line, 129U, out, sizeof(out)) == EINVAL);
	for (i = 0U; i < sizeof(out); i++)
		assert(out[i] == '\0');

	/* A NUL is refused. */
	assert(read_from("ab\0c\n", 5U, out, sizeof(out)) == EINVAL);
	assert(out[0] == '\0');
}

/* The evdev-to-PS/2 Set 1 scancode mapping. */
static void
test_keys(
	void)
{
	uint16_t scan;
	uint16_t flags;

	/* A plain key, an extended one and one with no scancode. */
	assert(rdp_evdev_to_scancode(30U, &scan, &flags) == 1);
	assert(scan == 30U && flags == 0U);
	assert(rdp_evdev_to_scancode(103U, &scan, &flags) == 1);
	assert(scan == 0x48U && flags == RDP_KBD_FLAG_EXTENDED);
	assert(rdp_evdev_to_scancode(999U, &scan, &flags) == 0);
}
