/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the account checks of the programs that log an account in
 * (userland/base/login/verify.c) and of sshd (userland/base/ssh/sshd-login.c).
 *
 * The real checks run with this file's passwd and shadow, clock, crypt and
 * log.  Each expiry (none, 0, a negative number, yesterday, today, tomorrow)
 * is tried with an open and a locked account, a right and a wrong password,
 * and sshd's two methods.  An account is refused from its expiry day on, for
 * root too; crypt runs as often for an expired account as for another; an
 * account that has not expired is answered as before; and sshd without root,
 * which reads no shadow, does not look at the expiry.
 *
 * Build and run with tests/login-expiry-host-test.sh.
 */

#include "userland/base/login/verify.h"

#include <crypt.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#include "ssh-auth.h"
#include "ssh-hostfile.h"
#include "sshd-monitor.h"

/* The day the test's clock shows, and a second in the middle of it. */
#define TEST_TODAY	20000L
#define TEST_NOW	(TEST_TODAY * 86400L + 43200L)

/* The account the stand-ins answer: its user ID, stored hash and expiry, and whether shadow has it. */
static uid_t test_uid;
static const char *test_hash;
static long test_expire;
static int test_has_shadow;

/* The user the test runs as, the clock, the calls of crypt, and the last line of the log. */
static uid_t test_self;
static time_t test_clock;
static int test_crypts;
static char test_line[256];

/* How many checks were made, and how many failed. */
static int test_checks;
static int test_failures;

/* Stands in for the user the program runs as. */
uid_t
geteuid(void)
{
	return test_self;
}

/* Stands in for the clock. */
time_t
time(time_t *out)
{
	if (out != NULL)
		*out = test_clock;
	return test_clock;
}

/* Stands in for passwd, which has one account, "alice". */
int
getpwnam_r(const char *name, struct passwd *account, char *buffer, size_t size, struct passwd **result)
{
	*result = NULL;
	if (strcmp(name, "alice") != 0 || size < 64)
		return 0;
	memset(account, 0, sizeof(*account));
	strcpy(buffer, name);
	account->pw_name = buffer;
	account->pw_dir = "/nonexistent";
	account->pw_shell = "/bin/sh";
	account->pw_uid = test_uid;
	*result = account;
	return 0;
}

/* Stands in for shadow, which only root can read. */
int
getspnam_r(const char *name, struct spwd *entry, char *buffer, size_t size, struct spwd **result)
{
	*result = NULL;
	if (test_self != 0)
		return EACCES;
	if (!test_has_shadow || strcmp(name, "alice") != 0 || size < 64)
		return 0;
	memset(entry, 0, sizeof(*entry));
	strcpy(buffer, test_hash);
	entry->sp_pwdp = buffer;
	entry->sp_expire = test_expire;
	*result = entry;
	return 0;
}

/* Stands in for crypt: the hash of a password is "H" and the password. */
char *
crypt(const char *password, const char *salt)
{
	static char hash[128];

	(void)salt;
	test_crypts++;
	sprintf(hash, "H%.100s", password);
	return hash;
}

/* Stands in for the log. */
void
syslog(int priority, const char *format, ...)
{
	va_list arguments;

	(void)priority;
	va_start(arguments, format);
	vsnprintf(test_line, sizeof(test_line), format, arguments);
	va_end(arguments);
}

/* Stands in for the wipe of the ssh library. */
void
ssh_wipe(void *memory, size_t size)
{
	memset(memory, 0, size);
}

/* Stands in for the search of an authorized_keys file, which this test does not reach. */
int
ssh_authorized_keys_find(const char *text, size_t size, const uint8_t *public_key, int *found, unsigned *skipped)
{
	(void)text;
	(void)size;
	(void)public_key;
	(void)skipped;
	*found = 0;
	return EINVAL;
}

/* Records one check of what was answered against what was expected. */
static void
check(int answered, int expected, const char *what)
{
	test_checks++;
	if (answered == expected)
		return;
	test_failures++;
	printf("FAIL: %s: %d, not %d (uid %ld, hash %s, expire %ld, self %ld)\n", what, answered, expected,
	    (long)test_uid, test_hash, test_expire, (long)test_self);
}

/* Checks a password as login, su and sudo do: 1 when it is taken. */
static int
password_taken(const char *password)
{
	struct passwd account;
	char buffer[LOGIN_VERIFY_BUFFER];
	char copy[64];
	int error;

	/* The password is erased whatever the answer is (one checked against an empty stored password is left to the caller). */
	strcpy(copy, password);
	test_line[0] = '\0';
	error = login_verify("alice", copy, &account, buffer, sizeof(buffer));
	if (test_hash[0] != '\0')
		check(copy[0], '\0', "the password is erased");
	return error == 0;
}

/* Asks sshd's account check about a method: 1 when the account may log in with it. */
static int
sshd_allows(const struct sshd_config *config, int method)
{
	struct passwd account;
	char buffer[LOGIN_VERIFY_BUFFER];
	int error;

	test_line[0] = '\0';
	error = sshd_account_allowed(config, "alice", method, &account, buffer, sizeof(buffer));
	return error == 0;
}

/* Asks sshd's password check: 1 when the password is taken. */
static int
sshd_password_taken(const struct sshd_config *config, const char *password)
{
	char copy[64];
	int error;

	strcpy(copy, password);
	error = sshd_password_ok(config, "alice", copy);
	return error == 0;
}

int
main(void)
{
	static const struct {
		long expire;
		int expired;
	} dates[] = {
		{ -1L, 0 },
		{ 0L, 0 },
		{ -5L, 0 },
		{ 1L, 1 },
		{ TEST_TODAY - 1L, 1 },
		{ TEST_TODAY, 1 },
		{ TEST_TODAY + 1L, 0 }
	};
	static const char *const hashes[] = { "Hright", "!Hright", "*" };
	static const uid_t users[] = { 0, 1000 };
	struct sshd_config config;
	size_t date;
	size_t hash;
	size_t user;
	int open;
	int named;

	/* sshd takes both methods, root's too. */
	memset(&config, 0, sizeof(config));
	config.password = 1;
	config.pubkey = 1;
	config.permit_empty = 1;
	config.permit_root = SSHD_PERMIT_ROOT_YES;

	/* Every date, with an open and a locked account, for root and for a person. */
	test_clock = TEST_NOW;
	test_has_shadow = 1;
	for (user = 0; user < sizeof(users) / sizeof(users[0]); user++) {
		for (hash = 0; hash < sizeof(hashes) / sizeof(hashes[0]); hash++) {
			for (date = 0; date < sizeof(dates) / sizeof(dates[0]); date++) {
				test_uid = users[user];
				test_hash = hashes[hash];
				test_expire = dates[date].expire;
				open = hash == 0 && !dates[date].expired;

				/* The password, right and wrong; only the log says that the account has expired. */
				check(password_taken("right"), open, "the right password");
				named = strstr(test_line, "expired") != NULL;
				check(named, dates[date].expired, "the log names the expiry");
				check(password_taken("wrong"), 0, "a wrong password");

				/* crypt runs for an expired account as for another (never for a locked one, as before). */
				test_crypts = 0;
				password_taken("right");
				check(test_crypts, hash == 0, "the calls of crypt");

				/* sshd: the account with a key and with a password, then the password, with one crypt always. */
				check(sshd_allows(&config, SSH_AUTH_PUBLICKEY), open, "sshd with a key");
				named = strstr(test_line, "expired") != NULL;
				check(named, hash == 0 && dates[date].expired, "sshd's log names the expiry");
				check(sshd_allows(&config, SSH_AUTH_PASSWORD), open, "sshd with a password");
				test_crypts = 0;
				check(sshd_password_taken(&config, "right"), open, "sshd's password check");
				check(test_crypts, 1, "the calls of crypt under sshd");
				check(sshd_password_taken(&config, "wrong"), 0, "sshd's check of a wrong password");
			}
		}
	}

	/* The first and the last second of the days around the expiry. */
	test_uid = 1000;
	test_hash = "Hright";
	test_expire = TEST_TODAY;
	test_clock = TEST_TODAY * 86400L - 1L;
	check(password_taken("right"), 1, "the last second before the expiry day");
	check(sshd_allows(&config, SSH_AUTH_PUBLICKEY), 1, "sshd in the last second before the expiry day");
	test_clock = TEST_TODAY * 86400L;
	check(password_taken("right"), 0, "the first second of the expiry day");
	check(sshd_allows(&config, SSH_AUTH_PUBLICKEY), 0, "sshd in the first second of the expiry day");
	test_clock = TEST_NOW;

	/* An empty stored password takes the empty one until the account expires. */
	test_hash = "";
	test_expire = -1L;
	check(password_taken(""), 1, "an empty password");
	check(password_taken("x"), 0, "a password for an empty one");
	test_expire = TEST_TODAY;
	check(password_taken(""), 0, "an empty password of an expired account");

	/* An account without a shadow line is refused, as before. */
	test_hash = "Hright";
	test_has_shadow = 0;
	check(password_taken("right"), 0, "no shadow line");
	check(sshd_allows(&config, SSH_AUTH_PUBLICKEY), 0, "sshd without a shadow line");
	test_has_shadow = 1;

	/* sshd without root serves its own account by key and reads no shadow, whatever the expiry. */
	test_self = 1000;
	check(sshd_allows(&config, SSH_AUTH_PUBLICKEY), 1, "sshd without root, its own account");
	check(sshd_password_taken(&config, "right"), 0, "sshd without root takes no password");
	test_uid = 1001;
	check(sshd_allows(&config, SSH_AUTH_PUBLICKEY), 0, "sshd without root, another account");

	/* The result. */
	if (test_failures != 0) {
		printf("login-expiry-host-test: FAIL (%d of %d)\n", test_failures, test_checks);
		return 1;
	}
	printf("login-expiry-host-test: PASS (%d checks)\n", test_checks);
	return 0;
}
