/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the lookups of passwd, group and shadow (src/libc/account.c).
 *
 * The files are this test's.  With each kind of line that is no entry at the
 * end of a file (broken, or longer than the lookup's line), a name that is
 * there is found and one that is not is answered with 0 and no entry.  A
 * buffer that is too small, a file that cannot be opened and one that cannot
 * be read are still reported as errors.
 *
 * Build and run with tests/account-lookup-host-test.sh.
 */

#include <errno.h>
#include <grp.h>
#include <pwd.h>
#include <shadow.h>
#include <stdio.h>
#include <string.h>

/* The lookups under test, renamed by the script. */
int zed_getpwnam_r(const char *name, struct passwd *entry, char *buffer, size_t size, struct passwd **result);
int zed_getpwuid_r(uid_t uid, struct passwd *entry, char *buffer, size_t size, struct passwd **result);
int zed_getgrnam_r(const char *name, struct group *entry, char *buffer, size_t size, struct group **result);
int zed_getgrgid_r(gid_t gid, struct group *entry, char *buffer, size_t size, struct group **result);
int zed_getspnam_r(const char *name, struct spwd *entry, char *buffer, size_t size, struct spwd **result);

/* What the next open does: gives the text, fails, or gives a stream whose read fails (a directory). */
#define TEST_TEXT	0
#define TEST_ABSENT	1
#define TEST_UNREADABLE	2
static int test_mode;

/* The end every file of the test gets, the size of the callers' buffers, and the results. */
static const char *test_end;
static size_t test_size;
static int test_checks;
static int test_failures;

/* Stands in for the open of an account file: its first lines, then the end under test. */
FILE *
test_fopen(const char *path, const char *mode)
{
	FILE *stream;

	/* The two failures. */
	if (test_mode == TEST_ABSENT) {
		errno = EACCES;
		return NULL;
	}
	if (test_mode == TEST_UNREADABLE)
		return fopen("/", mode);

	/* The file of the name. */
	stream = tmpfile();
	if (stream == NULL)
		return NULL;
	if (strcmp(path, "/etc/passwd") == 0)
		fputs("# users\n\nroot:x:0:0:root:/root:/bin/sh\nbroken\nalice:x:1000:1001::/home/alice:/bin/sh\n", stream);
	else if (strcmp(path, "/etc/group") == 0)
		fputs("wheel:x:0:root,alice\nbroken\nalice:x:1001:\n", stream);
	else
		fputs("root:*:1:0:99999:7:::\nbroken\nalice:$6$x:1:0:99999:7:::\n", stream);
	fputs(test_end, stream);
	rewind(stream);
	return stream;
}

/* Records one lookup: its error, and whether it found an entry. */
static void
check(const char *what, int error, int found, int expected_error, int expected_found)
{
	test_checks++;
	if (error == expected_error && found == expected_found)
		return;
	test_failures++;
	printf("FAIL: %s: error %d, found %d; not %d, %d (the end: %.20s)\n", what, error, found, expected_error, expected_found, test_end);
}

/* Makes the five lookups of alice (or of nobody) and checks what each answers. */
static void
check_all(int there, int expected_error, int expected_found)
{
	struct passwd user;
	struct passwd *user_found;
	struct group group;
	struct group *group_found;
	struct spwd shadow;
	struct spwd *shadow_found;
	const char *name;
	char buffer[8192];
	int error;

	name = there ? "alice" : "nobody";
	error = zed_getpwnam_r(name, &user, buffer, test_size, &user_found);
	check("getpwnam_r", error, user_found != NULL, expected_error, expected_found);
	error = zed_getpwuid_r(there ? 1000 : 77, &user, buffer, test_size, &user_found);
	check("getpwuid_r", error, user_found != NULL, expected_error, expected_found);
	error = zed_getgrnam_r(name, &group, buffer, test_size, &group_found);
	check("getgrnam_r", error, group_found != NULL, expected_error, expected_found);
	error = zed_getgrgid_r(there ? 1001 : 77, &group, buffer, test_size, &group_found);
	check("getgrgid_r", error, group_found != NULL, expected_error, expected_found);
	error = zed_getspnam_r(name, &shadow, buffer, test_size, &shadow_found);
	check("getspnam_r", error, shadow_found != NULL, expected_error, expected_found);
}

int
main(void)
{
	static char lines[4][3000];
	const char *ends[9];
	size_t i;

	/* Long last lines: one over the limit by a byte with its newline, one far over, one without a newline. */
	memset(lines[0], 'x', 1023);
	lines[0][1023] = '\n';
	memset(lines[1], 'x', 2500);
	lines[1][2500] = '\n';
	memset(lines[2], 'x', 2500);

	/* A group whose member list goes past the lookup's line. */
	strcpy(lines[3], "big:x:500:member");
	while (strlen(lines[3]) < 2500)
		strcat(lines[3], ",member");
	strcat(lines[3], "\n");

	/* The ends: none, broken lines, and the long ones. */
	ends[0] = "";
	ends[1] = "broken\n";
	ends[2] = "broken";
	ends[3] = "a:b:c\n";
	ends[4] = "a:b:c:d:e:f:g:h:i:j:k\n";
	ends[5] = lines[0];
	ends[6] = lines[1];
	ends[7] = lines[2];
	ends[8] = lines[3];
	test_size = 8192;
	for (i = 0; i < sizeof(ends) / sizeof(ends[0]); i++) {
		test_end = ends[i];
		check_all(1, 0, 1);
		check_all(0, 0, 0);
	}

	/* The errors that stay errors; a non-matching lookup does not copy into the buffer. */
	test_end = "broken\n";
	test_size = 4;
	check_all(1, ERANGE, 0);
	check_all(0, 0, 0);
	test_size = 8192;
	test_mode = TEST_ABSENT;
	check_all(1, EACCES, 0);
	test_mode = TEST_UNREADABLE;
	check_all(1, EIO, 0);

	/* The result. */
	if (test_failures != 0) {
		printf("account-lookup-host-test: FAIL (%d of %d)\n", test_failures, test_checks);
		return 1;
	}
	printf("account-lookup-host-test: PASS (%d checks)\n", test_checks);
	return 0;
}
