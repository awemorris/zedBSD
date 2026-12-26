/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the expiry field of a shadow line, as each program reads it
 * and as the programs that rewrite the file leave it.
 *
 * Each written form of the field goes through the C library's lookup
 * (src/libc/account.c) and the rule of the programs that check a password
 * (login_expired), and through account-admin's count of administrators
 * (edit.c): the two agree on whether the account has expired.  Then every
 * change passwd and account-admin make to the text of the file is made to a
 * file with that field, on the line changed and on another, and the other
 * fields are the same bytes as before.
 *
 * Build and run with tests/account-expiry-field-host-test.sh.
 */

#include "userland/base/account-admin/edit.h"
#include "userland/base/common/account.h"
#include "userland/base/login/verify.h"

#include <limits.h>
#include <shadow.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* The lookup under test, renamed by the script. */
int zed_getspnam_r(const char *name, struct spwd *entry, char *buffer, size_t size, struct spwd **result);

/* The hash of the test's lines; it is never checked. */
#define TEST_HASH	"$6$salt$abc"

/* One written form of the field: the value the lookup gives, and whether the account has expired. */
struct test_form {
	const char *text;
	long value;
	int expired;
};

/* The file the lookup opens, and the results. */
static char test_text[4096];
static int test_checks;
static int test_failures;

/* Stands in for the open of the shadow file. */
FILE *
test_fopen(const char *path, const char *mode)
{
	FILE *stream;

	(void)path;
	(void)mode;
	stream = tmpfile();
	if (stream == NULL)
		return NULL;
	fputs(test_text, stream);
	rewind(stream);
	return stream;
}

/* Records one check. */
static void
check(int right, const char *what, const char *field)
{
	test_checks++;
	if (right)
		return;
	test_failures++;
	printf("FAIL: %s, with the field \"%s\"\n", what, field);
}

/* Records whether a change gave the text expected. */
static void
check_text(int error, const char *output, size_t written, const char *expected, const char *what, const char *field)
{
	int same;

	same = error == 0 && written == strlen(expected) && memcmp(output, expected, written) == 0;
	check(same, what, field);
}

/* The lookup and the two readings of one form. */
static void
check_reading(const struct test_form *form, long today)
{
	static const char passwd[] = "root:x:0:0::/root:/bin/sh\nkei:x:1000:1000::/home/kei:/bin/sh\n";
	static const char group[] = "wheel:x:0:root,kei\nkei:x:1000:\n";
	struct spwd entry;
	struct spwd *found;
	char buffer[1024];
	size_t administrators;
	int error;

	/* A later line of the same name must not answer for the first. */
	snprintf(test_text, sizeof(test_text), "root:*:1::::::\nkei:%s:20000:0:99999:7::%s:\nkei:%s:1::::::\n", TEST_HASH, form->text, TEST_HASH);
	error = zed_getspnam_r("kei", &entry, buffer, sizeof(buffer), &found);
	check(error == 0 && found != NULL, "the line is found", form->text);
	if (error != 0 || found == NULL)
		return;
	check(entry.sp_expire == form->value, "the value of sp_expire", form->text);
	check(entry.sp_lstchg == 20000 && entry.sp_min == 0 && entry.sp_max == 99999 && entry.sp_warn == 7, "the other numbers", form->text);
	check(entry.sp_inact == -1 && entry.sp_flag == ~0UL, "the other empty fields", form->text);
	check(login_expired(&entry) == form->expired, "login_expired", form->text);

	/* account-admin counts the administrator exactly when it can log in. */
	administrators = admin_administrators(passwd, strlen(passwd), group, strlen(group), test_text, strlen(test_text), today);
	check(administrators == (form->expired ? 0U : 1U), "the count of administrators", form->text);
}

/* The changes to the text of the file, on the line with the form and on the one after it. */
static void
check_rewrites(const char *field)
{
	char before[1024];
	char expected[1100];
	char output[2048];
	size_t length;
	size_t written;
	int error;

	/* The file: the form on kei's line, a line that is not of the form of the file, and another user's. */
	snprintf(before, sizeof(before), "# note\nkei:%s:20000:0:99999:7::%s:\nbroken\nhal:%s:20000:0:99999:7:::\n", TEST_HASH, field, TEST_HASH);
	length = strlen(before);

	/* A new password: the hash and the day of the change alone. */
	written = 0;
	error = account_shadow_replace(before, length, "kei", "$6$new$x", 20800, output, sizeof(output), &written);
	snprintf(expected, sizeof(expected), "# note\nkei:$6$new$x:20800:0:99999:7::%s:\nbroken\nhal:%s:20000:0:99999:7:::\n", field, TEST_HASH);
	check_text(error, output, written, expected, "a new password", field);

	/* The same for the other user. */
	written = 0;
	error = account_shadow_replace(before, length, "hal", "$6$new$x", 20800, output, sizeof(output), &written);
	snprintf(expected, sizeof(expected), "# note\nkei:%s:20000:0:99999:7::%s:\nbroken\nhal:$6$new$x:20800:0:99999:7:::\n", TEST_HASH, field);
	check_text(error, output, written, expected, "another user's new password", field);

	/* A lock. */
	written = 0;
	error = admin_lock_hash(before, length, "kei", ADMIN_LOCK_SET, output, sizeof(output), &written);
	snprintf(expected, sizeof(expected), "# note\nkei:!%s:20000:0:99999:7::%s:\nbroken\nhal:%s:20000:0:99999:7:::\n", TEST_HASH, field, TEST_HASH);
	check_text(error, output, written, expected, "a lock", field);

	/* The other user removed. */
	written = 0;
	error = admin_line_remove(before, length, "hal", output, sizeof(output), &written);
	snprintf(expected, sizeof(expected), "# note\nkei:%s:20000:0:99999:7::%s:\nbroken\n", TEST_HASH, field);
	check_text(error, output, written, expected, "another user's removal", field);

	/* A user added. */
	written = 0;
	error = admin_line_append(before, length, "tom:!:20800:0:99999:7:::", output, sizeof(output), &written);
	snprintf(expected, sizeof(expected), "%stom:!:20800:0:99999:7:::\n", before);
	check_text(error, output, written, expected, "an addition", field);
}

int
main(void)
{
	char days[4][32];
	struct test_form forms[32];
	struct spwd entry;
	struct spwd *found;
	char buffer[1024];
	size_t count;
	size_t i;
	long today;
	int error;

	/* The days around today; a run across midnight UTC may differ. */
	today = (long)(time(NULL) / 86400);
	snprintf(days[0], sizeof(days[0]), "%ld", today - 1);
	snprintf(days[1], sizeof(days[1]), "%ld", today);
	snprintf(days[2], sizeof(days[2]), "%ld", today + 1);
	snprintf(days[3], sizeof(days[3]), "0000000000%ld", today);

	/* The forms: no expiry, days, numbers past a long, and what is not a number. */
	count = 0;
	forms[count++] = (struct test_form){ "", -1, 0 };
	forms[count++] = (struct test_form){ "0", 0, 0 };
	forms[count++] = (struct test_form){ "00000000000", 0, 0 };
	forms[count++] = (struct test_form){ "-1", -1, 0 };
	forms[count++] = (struct test_form){ "-20000", -20000, 0 };
	forms[count++] = (struct test_form){ "1", 1, 1 };
	forms[count++] = (struct test_form){ days[0], today - 1, 1 };
	forms[count++] = (struct test_form){ days[1], today, 1 };
	forms[count++] = (struct test_form){ days[2], today + 1, 0 };
	forms[count++] = (struct test_form){ days[3], today, 1 };
	forms[count++] = (struct test_form){ "999999999", 999999999, 0 };
	forms[count++] = (struct test_form){ "1000000000", 1000000000, 0 };
	forms[count++] = (struct test_form){ "99999999999999999999999", LONG_MAX, 0 };
	forms[count++] = (struct test_form){ "-99999999999999999999999", LONG_MIN, 0 };
	forms[count++] = (struct test_form){ "2026-12-25", 1, 1 };
	forms[count++] = (struct test_form){ "2099-12-25", 1, 1 };
	forms[count++] = (struct test_form){ "20000 ", 1, 1 };
	forms[count++] = (struct test_form){ "99999 ", 1, 1 };
	forms[count++] = (struct test_form){ " 99999", 1, 1 };
	forms[count++] = (struct test_form){ "+99999", 1, 1 };
	forms[count++] = (struct test_form){ "99999\t", 1, 1 };
	forms[count++] = (struct test_form){ " ", 1, 1 };
	forms[count++] = (struct test_form){ "-", 1, 1 };
	forms[count++] = (struct test_form){ "--1", 1, 1 };
	forms[count++] = (struct test_form){ "-1 ", 1, 1 };
	forms[count++] = (struct test_form){ "never", 1, 1 };
	forms[count++] = (struct test_form){ "0x7fff", 1, 1 };
	forms[count++] = (struct test_form){ "99999999999999999999999x", 1, 1 };

	/* Each of them read, and kept by each change of the file. */
	for (i = 0; i < count; i++) {
		check_reading(&forms[i], today);
		check_rewrites(forms[i].text);
	}

	/* The other number fields: one that is not a number is still -1. */
	snprintf(test_text, sizeof(test_text), "kei:%s:x:1 :2026-12-25:-:+:0:y\n", TEST_HASH);
	error = zed_getspnam_r("kei", &entry, buffer, sizeof(buffer), &found);
	check(error == 0 && found != NULL, "a line of odd fields is found", "0");
	check(entry.sp_lstchg == -1 && entry.sp_min == -1 && entry.sp_max == -1 && entry.sp_warn == -1 && entry.sp_inact == -1, "the other fields that are not numbers", "0");
	check(entry.sp_flag == ~0UL && entry.sp_expire == 0, "the flag that is not a number", "0");

	/* The result. */
	if (test_failures != 0) {
		printf("account-expiry-field-host-test: FAIL (%d of %d)\n", test_failures, test_checks);
		return 1;
	}
	printf("account-expiry-field-host-test: PASS (%d checks)\n", test_checks);
	return 0;
}
