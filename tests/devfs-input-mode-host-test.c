/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the mode devfs gives an input event node, held against what
 * sessiond reads of the same boot: the node is root's alone (0600) exactly
 * when sessiond starts the graphical login, and wheel may read it (0640)
 * otherwise.
 *
 * event_mode is cut out of src/kern/dev/devfs.c and main_boot_graphical out
 * of userland/desktop/sessiond/main.c.  src/kern/boot.c is linked as it is
 * built, so the parameter line is taken as the kernel takes it, and
 * sysctlbyname answers as kern.boot.login does: the value of login=, or the
 * empty string when the boot gave none.  The expected results are worked out
 * by hand from the rules of login=: graphical, console, none, an empty value
 * and another word.  The last two are refused by the parse, which leaves the
 * record empty.
 *
 * tests/devfs-input-mode-host-test.sh builds and runs this test.  The last
 * line is "devfs-input-mode-host-test: PASS" or "...: FAIL".
 */

#include <kern/boot.h>
#include <kern/kcrt.h>

#include <uapi/errno.h>

#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>

/* devfs keeps its functions in a section of their own, which a host does not need. */
#define DEVFS_HIGH

/* sessiond asks the test's kernel for the boot parameter. */
#define sysctlbyname test_sysctlbyname

static int test_sysctlbyname(const char *name, void *oldp, size_t *oldlenp, const void *newp, size_t newlen);

#include EVENT_MODE_SOURCE
#include LOGIN_SOURCE

/* How many checks failed. */
static int failures;

/* How many checks ran. */
static int checks;

static void expect(int condition, const char *line, const char *what);
static void check_line(const char *line, int parse_error, unsigned mode, int graphical);

int
main(void)
{
	/* The graphical login: the nodes are root's alone. */
	check_line("login=graphical", 0, 0600U, 1);

	/* The console's login, asked for and by default. */
	check_line("login=console", 0, 0640U, 0);
	check_line("", 0, 0640U, 0);
	check_line("kmsg=console", 0, 0640U, 0);

	/* A value the kernel refuses leaves no parameter at all. */
	check_line("login=", EINVAL, 0640U, 0);
	check_line("login=other", EINVAL, 0640U, 0);

	printf("%d checks, %d failed\n", checks, failures);
	printf("devfs-input-mode-host-test: %s\n", failures == 0 ? "PASS" : "FAIL");
	return failures == 0 ? 0 : 1;
}

/* Counts one check and reports it when it fails. */
static void
expect(
	int condition,
	const char *line,
	const char *what)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: \"%s\": %s\n", line, what);
	}
}

/*
 * Takes a parameter line as the kernel does, then asks devfs for the node's
 * mode and sessiond for the login it starts.
 */
static void
check_line(
	const char *line,
	int parse_error,
	unsigned mode,
	int graphical)
{
	unsigned answered_mode;
	int answered_graphical;
	int error;

	error = kern_boot_parameters_initialize(line, strlen(line) + 1U);
	expect(error == parse_error, line, "the parse");

	answered_mode = (unsigned)event_mode();
	expect(answered_mode == mode, line, "the node's mode");

	answered_graphical = main_boot_graphical();
	expect(answered_graphical == graphical, line, "the login sessiond starts");

	/* The node is root's alone exactly when the login is the graphical one. */
	expect((answered_mode == 0600U) == (answered_graphical == 1), line, "devfs and sessiond agree");
}

/* Answers kern.boot.login from the kernel's record, as its sysctl does. */
static int
test_sysctlbyname(
	const char *name,
	void *oldp,
	size_t *oldlenp,
	const void *newp,
	size_t newlen)
{
	const char *value;
	size_t size;

	/* Only the one name sessiond asks for, and only to read it. */
	if (strcmp(name, "kern.boot.login") != 0 || newp != NULL || newlen != 0U)
		return -1;

	value = kern_boot_parameters_value(kern_boot_parameters_current(), KERN_BOOT_PARAMETER_LOGIN);
	if (value == NULL)
		value = "";

	size = strlen(value) + 1U;
	if (size > *oldlenp)
		return -1;
	memcpy(oldp, value, size);
	*oldlenp = size;
	return 0;
}
