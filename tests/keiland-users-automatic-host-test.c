/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for the mark of the account the computer signs in by itself
 * when it starts (userland/desktop/wayland/backend/zedbsd/account-zedbsd.c
 * compiled unchanged): which rows of the people's accounts carry
 * KL_BACKEND_USER_AUTOMATIC for each text of the automatic login's file.
 *
 * Build and run, from the top of the tree:
 *   sh tests/keiland-users-automatic-host-test.sh
 *
 *   keiland-users-automatic-host-test FILE
 *
 * FILE is the automatic login's file, which the build names too; it is not
 * there when the run starts.
 *
 * The expected rows are worked out by hand from sessiond's reading of the
 * file: the first line of at most 63 bytes, cut at a space, a tab or a line
 * end.  The last line is "PASS" or "FAIL".
 */

#include "../userland/desktop/wayland/backend/zedbsd/account-zedbsd.c"

#include <pwd.h>
#include <stdlib.h>

/* A name of 63 bytes, the longest that is read. */
#define TEST_NAME_63	"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"

/* The rows of the list made by hand, and the row expected when none is marked. */
#define TEST_ROWS	4U
#define TEST_NONE	TEST_ROWS

/* The number of checks that failed, and of those that ran. */
static int failures;
static int checks;

/* The automatic login's file, given to main. */
static const char *test_file;

static void check(int condition, const char *what);
static void write_file(const char *text);
static void expect_row(size_t marked, const char *what);
static unsigned self_flags(const struct kl_backend_user *list, size_t count, unsigned *others);
static void test_list(void);
static void test_read(void);

/*
 * Runs the checks on the list made by hand and on the host's own accounts.
 */
int
main(
	int argc,
	char **argv)
{
	/* The file is named on the command line. */
	if (argc != 2) {
		printf("FAIL (usage)\n");
		return 2;
	}
	test_file = argv[1];

	/* The list made by hand first, as its first case wants no file yet. */
	test_list();

	/* The reading of the host's accounts. */
	test_read();

	/* The result of the run. */
	printf("keiland-users-automatic-host-test: %d checks, %d failed\n", checks, failures);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}

	/* Every check held. */
	printf("PASS\n");
	return 0;
}

/* Counts a check and prints the one that failed. */
static void
check(
	int condition,
	const char *what)
{
	/* One more check. */
	checks++;
	if (condition)
		return;

	/* A failed one is said. */
	failures++;
	printf("failed: %s\n", what);
}

/* Makes the automatic login's file anew with the text. */
static void
write_file(
	const char *text)
{
	FILE *file;

	/* The file, emptied. */
	file = fopen(test_file, "w");
	if (file == NULL) {
		printf("FAIL (cannot write %s)\n", test_file);
		exit(1);
	}

	/* Its text. */
	(void)fputs(text, file);
	(void)fclose(file);
}

/* Marks a fresh list of four accounts and checks that only the expected row gained the mark. */
static void
expect_row(
	size_t marked,
	const char *what)
{
	static struct kl_backend_user list[TEST_ROWS];
	static const char *const names[TEST_ROWS] = { "awe", "kei", "ke", TEST_NAME_63 };
	static const unsigned before[TEST_ROWS] = {
		KL_BACKEND_USER_PERSON | KL_BACKEND_USER_ADMIN,
		KL_BACKEND_USER_PERSON | KL_BACKEND_USER_NETWORK,
		KL_BACKEND_USER_PERSON,
		KL_BACKEND_USER_PERSON,
	};
	unsigned wanted;
	size_t index;

	/* The four accounts with the marks they had. */
	memset(list, 0, sizeof(list));
	for (index = 0; index < TEST_ROWS; index++) {
		(void)snprintf(list[index].name, sizeof(list[index].name), "%s", names[index]);
		list[index].flags = before[index];
	}

	/* The mark of the file's account. */
	account_mark_automatic(list, TEST_ROWS);

	/* Every row keeps its marks; the expected one alone gains the new one. */
	for (index = 0; index < TEST_ROWS; index++) {
		wanted = before[index];
		if (index == marked)
			wanted |= KL_BACKEND_USER_AUTOMATIC;
		check(list[index].flags == wanted, what);
	}
}

/* Returns the own row's flags and counts the other rows that carry the mark. */
static unsigned
self_flags(
	const struct kl_backend_user *list,
	size_t count,
	unsigned *others)
{
	unsigned flags;
	size_t index;

	/* The own row, and the marks on the rest. */
	flags = 0;
	*others = 0;
	for (index = 0; index < count; index++) {
		if ((list[index].flags & KL_BACKEND_USER_SELF) != 0U)
			flags = list[index].flags;
		else if ((list[index].flags & KL_BACKEND_USER_AUTOMATIC) != 0U)
			(*others)++;
	}

	/* The own row's flags, 0 when there is none. */
	return flags;
}

/* Checks each text of the file against the row that it names. */
static void
test_list(
	void)
{
	/* No file yet. */
	expect_row(TEST_NONE, "no file");

	/* The name, however its line ends. */
	write_file("kei\n");
	expect_row(1U, "kei with a line end");
	write_file("kei");
	expect_row(1U, "kei without a line end");
	write_file("kei \n");
	expect_row(1U, "kei and a space");
	write_file("kei\t\n");
	expect_row(1U, "kei and a tab");
	write_file("kei\nawe\n");
	expect_row(1U, "the first line only");

	/* Nothing named. */
	write_file("");
	expect_row(TEST_NONE, "an empty file");
	write_file("\n");
	expect_row(TEST_NONE, "an empty line");

	/* Names that are only close. */
	write_file("keix\n");
	expect_row(TEST_NONE, "a longer name");
	write_file("ke\n");
	expect_row(2U, "a shorter name");
	write_file("zed\n");
	expect_row(TEST_NONE, "a name not listed");

	/* A line of 70 bytes is read as its first 63. */
	write_file(TEST_NAME_63 "aaaaaaa\n");
	expect_row(3U, "a line longer than the name read");
}

/* Checks the mark through the reading of the host's accounts, on the own row. */
static void
test_read(
	void)
{
	static struct kl_backend_user list[KL_BACKEND_USERS_MAX];
	static char name[KL_BACKEND_USER_NAME + 1U];
	struct passwd *account;
	unsigned skipped;
	unsigned unmarked;
	unsigned marked;
	unsigned again;
	unsigned others;
	size_t count;
	uid_t user_id;

	/* The host's own name, as a line of the file. */
	user_id = getuid();
	account = getpwuid(user_id);
	if (account == NULL) {
		check(0, "the host's own account");
		return;
	}
	(void)snprintf(name, sizeof(name), "%s\n", account->pw_name);

	/* An empty file: the own row as it is. */
	write_file("");
	count = kl_backend_users_read(list, KL_BACKEND_USERS_MAX, &skipped);
	unmarked = self_flags(list, count, &others);
	check((unmarked & KL_BACKEND_USER_SELF) != 0U, "the own row is read");
	check((unmarked & KL_BACKEND_USER_AUTOMATIC) == 0U && others == 0U, "no mark with an empty file");

	/* The own name: the own row gains the mark and keeps the rest. */
	write_file(name);
	count = kl_backend_users_read(list, KL_BACKEND_USERS_MAX, &skipped);
	marked = self_flags(list, count, &others);
	check(marked == (unmarked | KL_BACKEND_USER_AUTOMATIC), "the own row is marked");
	check(others == 0U, "no other row is marked");

	/* Emptied again: the next reading has no mark. */
	write_file("");
	count = kl_backend_users_read(list, KL_BACKEND_USERS_MAX, &skipped);
	again = self_flags(list, count, &others);
	check(again == unmarked && others == 0U, "the mark goes with the file's name");
}
