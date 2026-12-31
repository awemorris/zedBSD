/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of account_password_kind() (userland/base/common/account.c): what
 * the password field of a shadow line stands for.
 *
 * Each field is given as a copy of exactly its length on the heap, with no
 * NUL after it, so that a read past the end is caught by the sanitizer.
 * Some fields are also given as the first bytes of a longer text, as
 * account-admin reads them from a line of the file.
 *
 * Build and run with tests/account-password-kind-host-test.sh.
 */

#include "userland/base/common/account.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* One field and the kind it is. */
struct test_field {
	const char *text;
	enum account_kind kind;
};

/* The checks run and failed. */
static int test_checks;
static int test_failures;

/* Records one check of the first length bytes of a text. */
static void
check(
	const char *text,
	size_t length,
	enum account_kind expected)
{
	enum account_kind kind;
	char *copy;

	/* A copy of exactly the bytes, with nothing behind them (the host's malloc gives a block for no bytes too). */
	copy = malloc(length);
	if (copy == NULL) {
		printf("FAIL: no memory\n");
		exit(2);
	}
	memcpy(copy, text, length);
	kind = account_password_kind(copy, length);
	free(copy);

	/* The kind asked for. */
	test_checks++;
	if (kind != expected) {
		test_failures++;
		printf("FAIL: \"%.*s\" is kind %d, expected %d\n", (int)length, text, (int)kind, (int)expected);
	}
}

int
main(void)
{
	static const struct test_field fields[] = {
		{ "", ACCOUNT_KIND_EMPTY },
		{ "*passkey", ACCOUNT_KIND_PASSKEY },
		{ "!", ACCOUNT_KIND_LOCKED },
		{ "*", ACCOUNT_KIND_LOCKED },
		{ "!!", ACCOUNT_KIND_LOCKED },
		{ "!$6$salt$hash", ACCOUNT_KIND_LOCKED },
		{ "!*passkey", ACCOUNT_KIND_LOCKED },
		{ "*passkeyx", ACCOUNT_KIND_LOCKED },
		{ "*passke", ACCOUNT_KIND_LOCKED },
		{ "*Passkey", ACCOUNT_KIND_LOCKED },
		{ "$6$salt$hash", ACCOUNT_KIND_HASH },
		{ "passkey", ACCOUNT_KIND_HASH },
		{ "x", ACCOUNT_KIND_HASH }
	};
	size_t index;

	/* Each field, by its own length. */
	for (index = 0; index < sizeof(fields) / sizeof(fields[0]); index++)
		check(fields[index].text, strlen(fields[index].text), fields[index].kind);

	/* A field that is part of a line is read by its length alone. */
	check("*passkey:20000:0:99999:7:::", 8U, ACCOUNT_KIND_PASSKEY);
	check("*passkey", 7U, ACCOUNT_KIND_LOCKED);
	check("*passkeyx", 8U, ACCOUNT_KIND_PASSKEY);
	check("$6$salt$hash:20000", 12U, ACCOUNT_KIND_HASH);
	check("*passkey:20000", 0U, ACCOUNT_KIND_EMPTY);

	/* The result. */
	if (test_failures != 0) {
		printf("account-password-kind-host-test: FAIL (%d of %d checks)\n", test_failures, test_checks);
		return 1;
	}
	printf("account-password-kind-host-test: PASS (%d checks)\n", test_checks);
	return 0;
}
