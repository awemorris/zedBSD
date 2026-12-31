/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test program of the transfer parts of scp and sftp (xfer-*.c).
 *
 *   test-xfer unit
 *       the tables of the argument, path, name and printing functions;
 *   test-xfer open -S ssh PLACE
 *       opens a connection for PLACE and closes it, printing the result;
 *   test-xfer get|put|relay [-rpNaq] [-l bytes] [-R n] [-B n]
 *             [-D server | -S ssh [-o option] [-F file]] FROM... TO
 *       copies as xfer_get, xfer_put or xfer_relay; a remote side is
 *       written "host:path".
 *
 * Exit: 0, 1 (something failed), 2 (usage), 130 (stopped by a signal),
 * 255 (no connection, or it ended).
 */

#include <errno.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xfer-copy.h"

/* The most ssh arguments the test passes on. */
#define TEST_ARGUMENTS		64U

static int test_failures;

static void test_check(const char *what, int ok);
static void test_place(const char *text, int error, int remote, const char *user, const char *host, unsigned port, const char *path);
static void test_path(const char *text, int error, const char *relative);
static void test_last(const char *text, const char *name);
static void test_entry(const char *name, size_t size, int expected);
static void test_print(const char *bytes, size_t size, const char *expected);
static void test_width(const char *what, const char *bytes, size_t size, size_t expected);
static int test_unit(void);
static int test_exit(int result);

/*
 * Runs one command of the test program.
 */
int
main(
	int argc,
	char **argv)
{
	const char *ssh_arguments[TEST_ARGUMENTS];
	char joined[TEST_ARGUMENTS][512];
	struct xfer_link_options link_options;
	struct xfer_copy_options options;
	struct xfer_place from;
	struct xfer_place to;
	struct xfer_link *source;
	struct xfer_link *target;
	const char *command;
	unsigned count;
	unsigned copies;
	int index;
	int error;
	int result;
	int last_result;
	int closed;

	(void)setlocale(LC_CTYPE, "C.UTF-8");
	if (argc < 2)
		return 2;
	command = argv[1];
	if (strcmp(command, "unit") == 0)
		return test_unit();

	memset(&link_options, 0, sizeof(link_options));
	memset(&options, 0, sizeof(options));
	options.follow_links = 1;
	options.program = "test-xfer";
	link_options.ssh = "ssh";
	link_options.subsystem = "sftp";
	link_options.ssh_arguments = ssh_arguments;
	count = 0;
	copies = 0;

	for (index = 2; index < argc && argv[index][0] == '-' && argv[index][1] != '\0'; index++) {
		switch (argv[index][1]) {
		case 'r':
			options.recurse = 1;
			break;
		case 'p':
			options.preserve = 1;
			break;
		case 'N':
			options.follow_links = 0;
			break;
		case 'a':
			options.append = 1;
			break;
		case 'q':
			options.quiet = 1;
			break;
		case 'l':
			options.limit_bytes = (uint64_t)strtoul(argv[++index], NULL, 10);
			break;
		case 'R':
			options.requests = (unsigned)strtoul(argv[++index], NULL, 10);
			break;
		case 'B':
			options.chunk = (unsigned)strtoul(argv[++index], NULL, 10);
			break;
		case 'D':
			link_options.server = argv[++index];
			break;
		case 'S':
			link_options.ssh = argv[++index];
			break;
		case 'o':
			(void)snprintf(joined[count], sizeof(joined[count]), "-o%s", argv[++index]);
			ssh_arguments[count] = joined[count];
			count++;
			break;
		case 'F':
			ssh_arguments[count] = "-F";
			count++;
			ssh_arguments[count] = argv[++index];
			count++;
			break;
		default:
			return 2;
		}
	}

	link_options.ssh_argument_count = count;

	if (strcmp(command, "open") == 0) {
		memset(&from, 0, sizeof(from));
		error = xfer_place_parse(argv[index], "scp", &from);
		if (error == 0)
			error = xfer_link_open(&link_options, &from, &source);
		printf("open: %s\n", error == 0 ? "ok" : strerror(error));
		if (error == 0)
			(void)xfer_link_close(source);
		xfer_place_free(&from);
		return error == 0 ? 0 : 1;
	}

	if (argc - index < 2)
		return 2;
	error = xfer_place_parse(argv[argc - 1], "scp", &to);
	if (error != 0)
		return 2;
	error = xfer_place_parse(argv[index], "scp", &from);
	if (error != 0)
		return 2;

	source = NULL;
	target = NULL;
	error = 0;
	if (strcmp(command, "get") == 0 || strcmp(command, "relay") == 0)
		error = xfer_link_open(&link_options, &from, &source);
	if (error == 0 && (strcmp(command, "put") == 0 || strcmp(command, "relay") == 0))
		error = xfer_link_open(&link_options, &to, &target);
	if (error != 0) {
		fprintf(stderr, "test-xfer: open: %s\n", strerror(error));
		if (source != NULL)
			(void)xfer_link_close(source);
		xfer_place_free(&from);
		xfer_place_free(&to);
		return error == EINTR ? 130 : 255;
	}

	/* Every source but the last argument, one after another. */
	result = 0;
	for (; index < argc - 1; index++) {
		xfer_place_free(&from);
		error = xfer_place_parse(argv[index], "scp", &from);
		if (error != 0)
			return 2;
		if (strcmp(command, "get") == 0)
			last_result = xfer_get(source, from.path, to.path, &options);
		else if (strcmp(command, "put") == 0)
			last_result = xfer_put(target, from.path, to.path, &options);
		else
			last_result = xfer_relay(source, from.path, target, to.path, &options);
		copies++;
		if (last_result != 0)
			result = last_result;
		if (last_result == EPIPE || last_result == EINTR)
			break;
	}

	closed = 0;
	if (source != NULL)
		closed |= xfer_link_close(source);
	if (target != NULL)
		closed |= xfer_link_close(target);
	if (result == 0 && closed != 0)
		fprintf(stderr, "test-xfer: child exit %d\n", closed);
	xfer_place_free(&from);
	xfer_place_free(&to);
	(void)copies;
	return test_exit(result);
}

/* Turns a copy's result into the exit status. */
static int
test_exit(
	int result)
{
	if (result == 0)
		return 0;
	if (result == EINTR)
		return 130;
	if (result == EPIPE)
		return 255;
	return 1;
}

/* Counts a failed check. */
static void
test_check(
	const char *what,
	int ok)
{
	if (!ok) {
		printf("unit FAIL: %s\n", what);
		test_failures++;
	}
}

/* Checks one argument against the place it stands for. */
static void
test_place(
	const char *text,
	int error,
	int remote,
	const char *user,
	const char *host,
	unsigned port,
	const char *path)
{
	struct xfer_place place;
	int got;
	int ok;

	got = xfer_place_parse(text, "scp", &place);
	ok = got == error;
	if (ok && got == 0) {
		ok = place.remote == remote && place.port == port && strcmp(place.path, path) == 0;
		if (ok && remote)
			ok = strcmp(place.host, host) == 0;
		if (ok && user == NULL)
			ok = place.user == NULL;
		if (ok && user != NULL)
			ok = place.user != NULL && strcmp(place.user, user) == 0;
	}

	test_check(text, ok);
	xfer_place_free(&place);
}

/* Checks the path from the starting directory. */
static void
test_path(
	const char *text,
	int error,
	const char *relative)
{
	const char *got_path;
	int got;

	got = xfer_path_from_home(text, &got_path);
	test_check(text, got == error && (got != 0 || strcmp(got_path, relative) == 0));
}

/* Checks the last name of a path. */
static void
test_last(
	const char *text,
	const char *name)
{
	const char *got;
	size_t size;

	xfer_last_name(text, &got, &size);
	test_check(text, size == strlen(name) && strncmp(got, name, size) == 0);
}

/* Checks how one listed name is judged. */
static void
test_entry(
	const char *name,
	size_t size,
	int expected)
{
	test_check(name, xfer_entry_name_check((const uint8_t *)name, size) == expected);
}

/* Checks the printed form of some bytes. */
static void
test_print(
	const char *bytes,
	size_t size,
	const char *expected)
{
	FILE *stream;
	char *got;
	size_t got_size;

	got = NULL;
	stream = open_memstream(&got, &got_size);
	if (stream == NULL) {
		test_check("open_memstream", 0);
		return;
	}

	xfer_print_name(stream, (const uint8_t *)bytes, size);
	fclose(stream);
	test_check(expected, strcmp(got, expected) == 0);
	free(got);
}

/* Checks the columns a terminal fills with some bytes. */
static void
test_width(
	const char *what,
	const char *bytes,
	size_t size,
	size_t expected)
{
	size_t columns;

	/* Compares the columns counted with the ones the terminal fills. */
	columns = xfer_name_width((const uint8_t *)bytes, size);
	test_check(what, columns == expected);
}

/* The expected values come from the forms of scp(1) and the rules of the design. */
static int
test_unit(void)
{
	char joined[16];
	struct xfer_list list;
	struct ssh_sftp_attrs attrs;

	test_place("file", 0, 0, NULL, NULL, 0, "file");
	test_place("./a:b", 0, 0, NULL, NULL, 0, "./a:b");
	test_place(":x", 0, 0, NULL, NULL, 0, ":x");
	test_place("a/b:c", 0, 0, NULL, NULL, 0, "a/b:c");
	test_place("", 0, 0, NULL, NULL, 0, "");
	test_place("host:p", 0, 1, NULL, "host", 0, "p");
	test_place("u@host:", 0, 1, "u", "host", 0, "");
	test_place("a@b@host:x", 0, 1, "a@b", "host", 0, "x");
	test_place("@host:x", 0, 1, NULL, "host", 0, "x");
	test_place("host:dir/a:b", 0, 1, NULL, "host", 0, "dir/a:b");
	test_place("host:~/x", 0, 1, NULL, "host", 0, "~/x");
	test_place("[::1]:x", 0, 1, NULL, "::1", 0, "x");
	test_place("u@[fe80::1]:/x", 0, 1, "u", "fe80::1", 0, "/x");
	test_place("scp://u@host:2222/p%20q", 0, 1, "u", "host", 2222, "p q");
	test_place("scp://host//abs", 0, 1, NULL, "host", 0, "/abs");
	test_place("scp://host/rel", 0, 1, NULL, "host", 0, "rel");
	test_place("scp://host", 0, 1, NULL, "host", 0, "");
	test_place("scp://[::1]:22/x", 0, 1, NULL, "::1", 22, "x");
	test_place("sftp://h/x", 0, 1, NULL, "sftp", 0, "//h/x");
	test_place("scp://host/%00", EINVAL, 0, NULL, NULL, 0, "");
	test_place("scp://host/%zz", EINVAL, 0, NULL, NULL, 0, "");
	test_place("scp://-x/y", EINVAL, 0, NULL, NULL, 0, "");
	test_place("scp://:22/x", EINVAL, 0, NULL, NULL, 0, "");
	test_place("scp://host:0/x", EINVAL, 0, NULL, NULL, 0, "");
	test_place("scp://host:99999/x", EINVAL, 0, NULL, NULL, 0, "");
	test_place("scp://host:/x", EINVAL, 0, NULL, NULL, 0, "");
	test_place("scp://a%40b/x", EINVAL, 0, NULL, NULL, 0, "");
	test_place("-oProxyCommand=x:y", EINVAL, 0, NULL, NULL, 0, "");
	test_place("u@-host:y", EINVAL, 0, NULL, NULL, 0, "");
	test_place("u@:y", EINVAL, 0, NULL, NULL, 0, "");

	test_path("", 0, ".");
	test_path("~", 0, ".");
	test_path("~/", 0, ".");
	test_path("~/a", 0, "a");
	test_path("~//a/b", 0, "a/b");
	test_path("a~", 0, "a~");
	test_path("/a", 0, "/a");
	test_path("~user", EINVAL, "");
	test_path("~user/x", EINVAL, "");

	test_last("a/b", "b");
	test_last("a/b//", "b");
	test_last("b", "b");
	test_last("/", "");
	test_last("", "");
	test_last(".", "");
	test_last("a/.", "");
	test_last("a/..", "");
	test_last("..a", "..a");
	test_last("~", "~");

	test_entry("ok", 2U, 0);
	test_entry("...", 3U, 0);
	test_entry("a b\n", 4U, 0);
	test_entry("", 0U, EPROTO);
	test_entry(".", 1U, EAGAIN);
	test_entry("..", 2U, EAGAIN);
	test_entry("../x", 4U, EPROTO);
	test_entry("a/b", 3U, EPROTO);
	test_entry("/abs", 4U, EPROTO);
	test_entry("a\0b", 3U, EPROTO);

	test_print("plain.txt", 9U, "plain.txt");
	test_print("a\033[31m", 6U, "a\\033[31m");
	test_print("x\ny\t\177", 5U, "x\\012y\\011\\177");
	test_print("\302\233z", 3U, "\\302\\233z");
	test_print("\346\227\245\346\234\254", 6U, "\346\227\245\346\234\254");
	test_print("\377\346\227", 3U, "\\377\\346\\227");

	/* The columns a printed name takes, as the terminal counts them. */
	test_width("width ascii", "abc", 3U, 3U);
	test_width("width two wide", "\346\227\245\346\234\254", 6U, 4U);
	test_width("width fullwidth letter", "\357\274\241", 3U, 2U);
	test_width("width halfwidth kana", "\357\275\261", 3U, 1U);
	test_width("width combining mark", "e\314\201", 3U, 1U);
	test_width("width combining alone", "\314\201", 2U, 0U);
	test_width("width emoji", "\360\237\230\200", 4U, 2U);
	test_width("width mixed", "a\346\227\245b", 5U, 4U);
	test_width("width escaped control", "\033", 1U, 4U);
	test_width("width escaped bytes", "\377\346", 2U, 8U);

	test_check("join", xfer_path_join("a", "b", 1U, joined, sizeof(joined)) == 0 && strcmp(joined, "a/b") == 0);
	test_check("join slash", xfer_path_join("/", "b", 1U, joined, sizeof(joined)) == 0 && strcmp(joined, "/b") == 0);
	test_check("join empty", xfer_path_join("", "b", 1U, joined, sizeof(joined)) == 0 && strcmp(joined, "b") == 0);
	test_check("join long", xfer_path_join("abcdefgh", "ijklmnop", 8U, joined, sizeof(joined)) == ENAMETOOLONG);
	test_check("join exact", xfer_path_join("abcdefg", "ijklmno", 7U, joined, sizeof(joined)) == 0 && strlen(joined) == 15U);

	memset(&list, 0, sizeof(list));
	memset(&attrs, 0, sizeof(attrs));
	test_check("list add", xfer_list_add(&list, (const uint8_t *)"n", 1U, NULL, 0U, &attrs) == 0 && list.count == 1U);
	list.name_bytes = XFER_LIST_BYTES_MAX;
	test_check("list bytes limit", xfer_list_add(&list, (const uint8_t *)"n", 1U, NULL, 0U, &attrs) == E2BIG);
	list.name_bytes = 1U;
	list.count = XFER_LIST_ENTRIES_MAX;
	test_check("list entry limit", xfer_list_add(&list, (const uint8_t *)"n", 1U, NULL, 0U, &attrs) == E2BIG);
	list.count = 1U;
	xfer_list_free(&list);

	printf("unit: %s\n", test_failures == 0 ? "PASS" : "FAIL");
	return test_failures == 0 ? 0 : 1;
}
