/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of initgroups in src/libc/account.c.
 *
 * tests/initgroups-host-test.sh builds account.c with the names it defines
 * changed to zed_<name>, its fopen of /etc/group changed to a function here
 * that opens the file the test wrote, and its setgroups changed to one that
 * records the groups it was given.  The test then checks which groups
 * initgroups gives for a user.  The expected lists come from the rule that a
 * line beginning with '#' and an empty line name no group and that a group
 * names a member by the login name in its last field.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

int zed_initgroups(const char *user, gid_t primary);
FILE *zed_test_fopen(const char *path, const char *mode);
int zed_test_setgroups(size_t count, const gid_t *groups);

static const char *group_path;
static gid_t recorded[32];
static size_t recorded_count;
static int checks;
static int failures;

/* Opens the file the test wrote in place of the path the library names. */
FILE *
zed_test_fopen(const char *path, const char *mode)
{
	if (strcmp(path, "/etc/group") == 0)
		path = group_path;
	return fopen(path, mode);
}

/* Records the groups the library sets. */
int
zed_test_setgroups(size_t count, const gid_t *groups)
{
	size_t index;

	recorded_count = count;
	for (index = 0; index < count && index < 32U; index++)
		recorded[index] = groups[index];
	return 0;
}

/* Counts a check and reports it when it fails. */
static void
check(int condition, const char *what)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s\n", what);
	}
}

/* Tells whether the recorded groups hold gid. */
static int
has_group(gid_t gid)
{
	size_t index;

	for (index = 0; index < recorded_count; index++)
		if (recorded[index] == gid)
			return 1;
	return 0;
}

int
main(int argc, char **argv)
{
	FILE *stream;
	int result;

	if (argc != 2) {
		fprintf(stderr, "usage: initgroups-host-test group-file\n");
		return 2;
	}
	group_path = argv[1];

	/*
	 * Group 1 is a comment whose text looks like a group that lists the
	 * user; 2 and 3 are real groups that list him, 4 does not, and an empty
	 * line comes between them.
	 */
	stream = fopen(group_path, "w");
	if (stream == NULL) {
		perror(group_path);
		return 2;
	}
	fputs("#a:b:1:user\n", stream);
	fputs("\n", stream);
	fputs("staff:x:2:other,user\n", stream);
	fputs("video:x:3:user\n", stream);
	fputs("wheel:x:4:other\n", stream);
	fclose(stream);

	result = zed_initgroups("user", 100);
	check(result == 0, "initgroups succeeded");

	/* The primary group first, then 2 and 3: three groups in all. */
	check(recorded_count == 3U, "three groups are set (primary, 2 and 3)");
	check(recorded_count > 0U && recorded[0] == 100, "the primary group comes first");
	check(has_group(2), "group 2 lists the user");
	check(has_group(3), "group 3 lists the user");
	check(!has_group(1), "the commented line is not a group (gid 1 is absent)");
	check(!has_group(4), "group 4 does not list the user");

	printf("initgroups-host-test: %d checks, %d failed\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
