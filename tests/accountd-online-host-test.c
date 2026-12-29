/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the online accounts as an application uses them: through
 * libkeiland's functions (<keiland/keiland_online_account.h>), against an
 * accountd in a process of its own, a stand-in service and a stand-in browser.
 * It adds, uses, changes, signs in again and removes Microsoft and Google
 * accounts, and reads the user's file to see what was kept.
 *
 *   accountd-online-host-test ACCOUNTD WORKDIR MODE-FILE STATS-FILE CA
 *       PROVIDERS BROWSER
 */

#include "userland/desktop/accountd/key.h"
#include "userland/desktop/accountd/records.h"
#include "userland/desktop/accountd/vault.h"

#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <keiland/keiland_online_account.h>

/* How a sign-in asked of the library ended. */
struct signed_up {
	int opened;
	int admin_on_open;
	unsigned result;
	int has_admin;
	char detail[129];
	char id[33];
};

/* One account as a list names it. */
struct seen {
	unsigned service;
	unsigned uses;
};

/* The files the test works with. */
static const char *mode_path;
static const char *stats_path;
static const char *ca_path;
static const char *browser_path;
static const char *work_path;
static char database_path[1100];

/* Failure count reported in exit status. */
static unsigned failures;

#define CHECK(condition)	check((condition) != 0, __LINE__, #condition)

static void check(int condition, int line, const char *text);
static void write_file(const char *path, const char *text);
static void set_mode(const char *text);
static int read_count(const char *field);
static long long now_ms(void);
static int run_browser(const char *url);
static struct kl_online_accounts *open_handle(void);
static struct kl_online_answer *answer_of(struct kl_online_accounts *accounts, uint32_t request, int timeout_ms);
static int changed_within(struct kl_online_accounts *accounts, int timeout_ms);
static void list_of(struct kl_online_accounts *accounts, unsigned *services, struct seen *accounts_seen, unsigned *count);
static unsigned uses_of(struct kl_online_accounts *accounts, unsigned service);
static void sign_in(struct kl_online_accounts *accounts, unsigned service, const char *id, unsigned uses, struct signed_up *outcome);
static uint32_t begin_sign_in(struct kl_online_accounts *accounts, unsigned service, const char *id, unsigned uses);
static unsigned set_uses(struct kl_online_accounts *accounts, const char *id, unsigned uses);
static unsigned remove_account(struct kl_online_accounts *accounts, const char *id);
static unsigned token_of(struct kl_online_accounts *accounts, const char *id, unsigned use, uint64_t rejected, uint64_t *serial);
static int account_count(void);
static void test_each_service(struct kl_online_accounts *accounts, unsigned service);
static void test_uses(struct kl_online_accounts *accounts);
static void test_removal(struct kl_online_accounts *accounts);
static void test_administrator(struct kl_online_accounts *accounts);

/*
 * Starts the daemon, runs the cases against it and reports the number of
 * failures.
 */
int
main(
	int argc,
	char **argv)
{
	struct kl_online_accounts *accounts;
	struct seen listed[17];
	unsigned services;
	unsigned count;
	char socket_path[1100];
	char log_path[1100];
	pid_t daemon;
	int descriptor;
	int output;
	int tries;
	int status;

	/* Takes the files of the run. */
	if (argc != 8) {
		fprintf(stderr, "usage: %s ACCOUNTD WORKDIR MODE STATS CA PROVIDERS BROWSER\n", argv[0]);
		return 2;
	}
	work_path = argv[2];
	mode_path = argv[3];
	stats_path = argv[4];
	ca_path = argv[5];
	browser_path = argv[7];
	set_mode("{\"mode\":\"ok\"}");

	/* Starts the daemon and names its socket to the library. */
	(void)snprintf(database_path, sizeof(database_path), "%s/db", work_path);
	(void)snprintf(socket_path, sizeof(socket_path), "%s/sock", work_path);
	(void)snprintf(log_path, sizeof(log_path), "%s/daemon.log", work_path);
	status = setenv("KL_ACCOUNTD_SOCKET", socket_path, 1);
	CHECK(status == 0);
	(void)fflush(stdout);
	daemon = fork();
	CHECK(daemon >= 0);
	if (daemon == 0) {
		output = open(log_path, O_WRONLY | O_CREAT | O_APPEND, 0600);
		if (output >= 0) {
			(void)dup2(output, 1);
			(void)dup2(output, 2);
			(void)close(output);
		}
		(void)execl(argv[1], argv[1], "-d", "-s", socket_path, "-D", database_path, "-P", argv[6], (char *)NULL);
		_exit(127);
	}
	for (tries = 0; tries < 1000; tries++) {
		descriptor = access(socket_path, F_OK);
		if (descriptor == 0)
			break;
		(void)usleep(10000);
	}
	CHECK(tries < 1000);

	/* The services offered, then the cases. */
	accounts = open_handle();
	list_of(accounts, &services, listed, &count);
	CHECK(services == ((1U << KL_ONLINE_SERVICE_MICROSOFT_WORK) | (1U << KL_ONLINE_SERVICE_MICROSOFT_PERSONAL) |
			   (1U << KL_ONLINE_SERVICE_GOOGLE) | (1U << KL_ONLINE_SERVICE_APPLE)));
	CHECK(count == 0U);
	test_each_service(accounts, KL_ONLINE_SERVICE_MICROSOFT_WORK);
	test_each_service(accounts, KL_ONLINE_SERVICE_MICROSOFT_PERSONAL);
	test_each_service(accounts, KL_ONLINE_SERVICE_GOOGLE);
	test_uses(accounts);
	test_removal(accounts);
	test_administrator(accounts);
	kl_online_accounts_close(accounts);

	/* Stops the daemon and checks that it ended well. */
	(void)kill(daemon, SIGTERM);
	status = 0;
	(void)waitpid(daemon, &status, 0);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

	/* Reports failed checks in the exit status. */
	if (failures != 0U) {
		printf("online: %u failures\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("online: 0 failures\n");
	return 0;
}

/* Records a failed condition. */
static void
check(
	int condition,
	int line,
	const char *text)
{
	/* Counts and prints a failed check; a condition names no secret. */
	if (condition == 0) {
		printf("line %d: %s\n", line, text);
		(void)fflush(stdout);
		failures++;
	}
}

/* Replaces a file as a whole. */
static void
write_file(
	const char *path,
	const char *text)
{
	char temporary[1200];
	FILE *file;
	int status;

	/* Writes beside the file and renames over it. */
	(void)snprintf(temporary, sizeof(temporary), "%s.new", path);
	file = fopen(temporary, "w");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	(void)fputs(text, file);
	(void)fclose(file);
	status = rename(temporary, path);
	CHECK(status == 0);
}

/* Sets what the stand-in service does next. */
static void
set_mode(
	const char *text)
{
	/* The service reads the whole setting at each request. */
	write_file(mode_path, text);
}

/* Reads one number of the stand-in service's statistics, or -1. */
static int
read_count(
	const char *field)
{
	static char buffer[8192];
	char key[64];
	const char *found;
	FILE *file;
	size_t got;

	/* Reads the small file and takes the number after the name. */
	file = fopen(stats_path, "r");
	if (file == NULL)
		return -1;
	got = fread(buffer, 1U, sizeof(buffer) - 1U, file);
	(void)fclose(file);
	buffer[got] = '\0';
	(void)snprintf(key, sizeof(key), "\"%s\": ", field);
	found = strstr(buffer, key);
	if (found == NULL)
		return -1;

	/* Succeeded: the number. */
	return atoi(found + strlen(key));
}

/* Returns the monotonic clock in milliseconds. */
static long long
now_ms(void)
{
	struct timespec now;

	/* Reads the clock that only goes forward. */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (long long)now.tv_sec * 1000LL + (long long)now.tv_nsec / 1000000LL;
}

/* Signs in on the page with the stand-in browser and returns its exit status. */
static int
run_browser(
	const char *url)
{
	char url_path[1200];
	pid_t child;
	int status;

	/* The URL goes in a file, never on a command line. */
	(void)snprintf(url_path, sizeof(url_path), "%s/url", work_path);
	write_file(url_path, url);

	/* Runs the browser and waits. */
	(void)fflush(stdout);
	child = fork();
	CHECK(child >= 0);
	if (child == 0) {
		(void)execl("/usr/bin/python3", "/usr/bin/python3", "-I", browser_path, "--ca", ca_path, "--url-file", url_path, (char *)NULL);
		_exit(127);
	}
	status = 0;
	(void)waitpid(child, &status, 0);
	CHECK(WIFEXITED(status));

	/* Reports how the browser ended. */
	return WEXITSTATUS(status);
}

/* Opens a handle without a window: answers are waited for. */
static struct kl_online_accounts *
open_handle(void)
{
	struct kl_online_accounts_options options;
	struct kl_online_accounts *accounts;
	int error;

	/* No notify: the test waits. */
	memset(&options, 0, sizeof(options));
	options.size = sizeof(options);
	accounts = NULL;
	error = kl_online_accounts_open(&options, &accounts);
	CHECK(error == 0);
	if (accounts == NULL)
		exit(2);

	/* Succeeded: the handle. */
	return accounts;
}

/* The next answer of a request, passing over CHANGED; NULL when none comes. */
static struct kl_online_answer *
answer_of(
	struct kl_online_accounts *accounts,
	uint32_t request,
	int timeout_ms)
{
	struct kl_online_answer *answer;
	long long until;
	long long left;
	int error;
	int taken;

	/* Takes answers until the request's or the time is up. */
	until = now_ms() + timeout_ms;
	for (;;) {
		left = until - now_ms();
		if (left <= 0)
			break;
		error = kl_online_accounts_wait(accounts, (uint32_t)left);
		if (error != 0)
			break;
		answer = NULL;
		taken = kl_online_accounts_take(accounts, &answer);
		if (taken != 1)
			continue;
		if (answer->request == request)
			return answer;
		CHECK(answer->kind == KL_ONLINE_ANSWER_CHANGED);
		kl_online_answer_free(answer);
	}

	/* Nothing came. */
	CHECK(0);
	return NULL;
}

/* Tells whether a CHANGED comes to a handle within the time. */
static int
changed_within(
	struct kl_online_accounts *accounts,
	int timeout_ms)
{
	struct kl_online_answer *answer;
	int error;
	int taken;

	/* Only a CHANGED may come to a handle that asked nothing. */
	error = kl_online_accounts_wait(accounts, (uint32_t)timeout_ms);
	if (error != 0)
		return 0;
	answer = NULL;
	taken = kl_online_accounts_take(accounts, &answer);
	if (taken != 1)
		return 0;
	CHECK(answer->kind == KL_ONLINE_ANSWER_CHANGED);
	kl_online_answer_free(answer);

	/* Succeeded: one came. */
	return 1;
}

/* Lists the accounts: the services that can be added, and each account's service and uses. */
static void
list_of(
	struct kl_online_accounts *accounts,
	unsigned *services,
	struct seen *accounts_seen,
	unsigned *count)
{
	struct kl_online_answer *answer;
	uint32_t request;
	size_t i;
	int error;

	/* The list. */
	*services = 0U;
	*count = 0U;
	error = kl_online_accounts_list(accounts, 0U, &request);
	CHECK(error == 0);
	answer = answer_of(accounts, request, 10000);
	if (answer == NULL)
		return;
	CHECK(answer->kind == KL_ONLINE_ANSWER_ACCOUNTS);
	CHECK(answer->result == KL_ONLINE_OK);
	*services = answer->services;
	for (i = 0U; i < answer->account_count && i < 16U; i++) {
		accounts_seen[i].service = answer->accounts[i]->service;
		accounts_seen[i].uses = answer->accounts[i]->uses;
		(*count)++;
	}
	kl_online_answer_free(answer);
}

/* The uses of the account of a service, or 100 when there is none. */
static unsigned
uses_of(
	struct kl_online_accounts *accounts,
	unsigned service)
{
	struct seen listed[17];
	unsigned services;
	unsigned count;
	unsigned i;

	/* Lists and looks for the service. */
	list_of(accounts, &services, listed, &count);
	for (i = 0U; i < count; i++) {
		if (listed[i].service == service)
			return listed[i].uses;
	}

	/* There is no such account. */
	return 100U;
}

/* Asks for a sign-in without waiting for anything. */
static uint32_t
begin_sign_in(
	struct kl_online_accounts *accounts,
	unsigned service,
	const char *id,
	unsigned uses)
{
	struct kl_online_sign_in request_of;
	uint32_t request;
	int error;

	/* A new account, or the one named by id. */
	memset(&request_of, 0, sizeof(request_of));
	request_of.size = sizeof(request_of);
	request_of.service = service;
	request_of.id = id;
	request_of.uses = uses;
	request_of.page = "Done.";
	request = 0U;
	error = kl_online_accounts_sign_in(accounts, &request_of, &request);
	CHECK(error == 0);

	/* Succeeded: the number to wait on. */
	return request;
}

/* Asks for a sign-in, signs in on the page when one is given and reads the end. */
static void
sign_in(
	struct kl_online_accounts *accounts,
	unsigned service,
	const char *id,
	unsigned uses,
	struct signed_up *outcome)
{
	static char url[16385];
	struct kl_online_answer *answer;
	uint32_t request;

	/* The page, or the end at once. */
	memset(outcome, 0, sizeof(*outcome));
	request = begin_sign_in(accounts, service, id, uses);
	answer = answer_of(accounts, request, 20000);
	if (answer == NULL)
		return;
	if (answer->kind == KL_ONLINE_ANSWER_OPEN) {
		outcome->opened = 1;
		outcome->admin_on_open = answer->admin_url != NULL;
		(void)snprintf(url, sizeof(url), "%s", answer->url);
		kl_online_answer_free(answer);
		(void)run_browser(url);
		answer = answer_of(accounts, request, 20000);
		if (answer == NULL)
			return;
	}

	/* The end. */
	CHECK(answer->kind == KL_ONLINE_ANSWER_END);
	outcome->result = answer->result;
	outcome->has_admin = answer->admin_url != NULL;
	if (answer->detail != NULL)
		(void)snprintf(outcome->detail, sizeof(outcome->detail), "%s", answer->detail);
	if (answer->id != NULL)
		(void)snprintf(outcome->id, sizeof(outcome->id), "%s", answer->id);
	kl_online_answer_free(answer);
}

/* Changes the uses of an account and returns how it ended. */
static unsigned
set_uses(
	struct kl_online_accounts *accounts,
	const char *id,
	unsigned uses)
{
	struct kl_online_answer *answer;
	uint32_t request;
	unsigned result;
	int error;

	/* The request and its end; no page is opened for it. */
	error = kl_online_accounts_set_uses(accounts, id, uses, &request);
	CHECK(error == 0);
	answer = answer_of(accounts, request, 10000);
	if (answer == NULL)
		return 999U;
	CHECK(answer->kind == KL_ONLINE_ANSWER_END);
	result = answer->result;
	kl_online_answer_free(answer);

	/* Succeeded: the result. */
	return result;
}

/* Removes an account and returns how it ended. */
static unsigned
remove_account(
	struct kl_online_accounts *accounts,
	const char *id)
{
	struct kl_online_answer *answer;
	uint32_t request;
	unsigned result;
	int error;

	/* The request and its end. */
	error = kl_online_accounts_remove(accounts, id, &request);
	CHECK(error == 0);
	answer = answer_of(accounts, request, 10000);
	if (answer == NULL)
		return 999U;
	CHECK(answer->kind == KL_ONLINE_ANSWER_END);
	result = answer->result;
	kl_online_answer_free(answer);

	/* Succeeded: the result. */
	return result;
}

/* Asks for a token; the serial names it, and the token itself is not looked at. */
static unsigned
token_of(
	struct kl_online_accounts *accounts,
	const char *id,
	unsigned use,
	uint64_t rejected,
	uint64_t *serial)
{
	struct kl_online_answer *answer;
	uint32_t request;
	unsigned result;
	int error;

	/* The request and its answer. */
	error = kl_online_accounts_token(accounts, id, use, rejected, &request);
	CHECK(error == 0);
	answer = answer_of(accounts, request, 10000);
	if (answer == NULL)
		return 999U;
	CHECK(answer->kind == KL_ONLINE_ANSWER_TOKEN);
	result = answer->result;
	if (result == KL_ONLINE_OK) {
		CHECK(answer->secret_length != 0U);
		*serial = answer->serial;
	}
	kl_online_answer_free(answer);

	/* Succeeded: the result. */
	return result;
}

/* The number of accounts in the user's file. */
static int
account_count(void)
{
	static struct ac_user user;
	unsigned char key[AC_KEY_SIZE];
	struct passwd *pw;
	int base;
	int users;
	int count;
	int error;

	/* The daemon's key and file, read by the daemon's own functions. */
	pw = getpwuid(getuid());
	if (pw == NULL)
		return -1;
	base = open(database_path, O_RDONLY | O_DIRECTORY);
	if (base < 0)
		return -1;
	users = openat(base, "users", O_RDONLY | O_DIRECTORY);
	if (users < 0) {
		(void)close(base);
		return -1;
	}
	memset(&user, 0, sizeof(user));
	error = ac_key_open(base, key);
	if (error == 0)
		error = ac_vault_read(users, key, getuid(), pw->pw_name, &user);
	(void)close(users);
	(void)close(base);
	count = (int)user.account_count;
	ac_user_free(&user);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return -1;

	/* Succeeded: the accounts saved. */
	return count;
}

/* Adds, widens, narrows and removes one service's account. */
static void
test_each_service(
	struct kl_online_accounts *accounts,
	unsigned service)
{
	struct signed_up outcome;
	char id[33];
	uint64_t serial;
	uint64_t after;
	unsigned result;
	unsigned uses;
	unsigned count;

	/* Added for mail alone. */
	set_mode("{\"mode\":\"ok\"}");
	sign_in(accounts, service, NULL, KL_ONLINE_USE_MAIL, &outcome);
	CHECK(outcome.opened == 1);
	CHECK(outcome.result == KL_ONLINE_OK);
	CHECK(outcome.admin_on_open == (service == KL_ONLINE_SERVICE_MICROSOFT_WORK));
	CHECK(outcome.id[0] != '\0');
	(void)snprintf(id, sizeof(id), "%s", outcome.id);
	uses = uses_of(accounts, service);
	CHECK(uses == KL_ONLINE_USE_MAIL);

	/* A use the service never granted needs a sign-in; nothing changes. */
	result = set_uses(accounts, id, KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR);
	CHECK(result == KL_ONLINE_SIGN_IN);
	uses = uses_of(accounts, service);
	CHECK(uses == KL_ONLINE_USE_MAIL);

	/* Signing in again with the whole set of uses turns them on. */
	sign_in(accounts, service, id, KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR, &outcome);
	CHECK(outcome.opened == 1);
	CHECK(outcome.result == KL_ONLINE_OK);
	CHECK(strcmp(outcome.id, id) == 0);
	uses = uses_of(accounts, service);
	CHECK(uses == (KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR));

	/* A use turned off gives no token; the others keep the one there is. */
	result = set_uses(accounts, id, KL_ONLINE_USE_CALENDAR);
	CHECK(result == KL_ONLINE_OK);
	serial = 0U;
	result = token_of(accounts, id, KL_ONLINE_USE_MAIL, 0U, &serial);
	CHECK(result == KL_ONLINE_USE_OFF);
	result = token_of(accounts, id, KL_ONLINE_USE_CALENDAR, 0U, &serial);
	CHECK(result == KL_ONLINE_OK);
	CHECK(serial != 0U);

	/* What was granted before comes back without a page, with the same token. */
	result = set_uses(accounts, id, KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR);
	CHECK(result == KL_ONLINE_OK);
	after = 0U;
	result = token_of(accounts, id, KL_ONLINE_USE_MAIL, 0U, &after);
	CHECK(result == KL_ONLINE_OK);
	CHECK(after == serial);

	/* Removed: no token, and nothing of it left in the file. */
	result = remove_account(accounts, id);
	CHECK(result == KL_ONLINE_OK);
	result = token_of(accounts, id, KL_ONLINE_USE_MAIL, 0U, &after);
	CHECK(result == KL_ONLINE_GONE);
	count = (unsigned)account_count();
	CHECK(count == 0U);
}

/* Uses changed, a second handle told, and sign-ins that change nothing. */
static void
test_uses(
	struct kl_online_accounts *accounts)
{
	struct kl_online_accounts *watcher;
	struct kl_online_answer *answer;
	struct signed_up outcome;
	struct seen listed[17];
	char id[33];
	uint32_t request;
	uint64_t serial;
	uint64_t after;
	unsigned services;
	unsigned count;
	unsigned result;
	unsigned uses;
	int told;
	int error;

	/* An account for mail, and a second handle that has listed. */
	set_mode("{\"mode\":\"ok\"}");
	sign_in(accounts, KL_ONLINE_SERVICE_MICROSOFT_WORK, NULL, KL_ONLINE_USE_MAIL, &outcome);
	CHECK(outcome.result == KL_ONLINE_OK);
	(void)snprintf(id, sizeof(id), "%s", outcome.id);
	watcher = open_handle();
	list_of(watcher, &services, listed, &count);
	CHECK(count == 1U);

	/* Every use off: the row stays, no token, and the other handle is told. */
	result = set_uses(accounts, id, 0U);
	CHECK(result == KL_ONLINE_OK);
	serial = 0U;
	result = token_of(accounts, id, KL_ONLINE_USE_MAIL, 0U, &serial);
	CHECK(result == KL_ONLINE_USE_OFF);
	told = changed_within(watcher, 5000);
	CHECK(told == 1);
	list_of(watcher, &services, listed, &count);
	CHECK(count == 1U);
	uses = uses_of(accounts, KL_ONLINE_SERVICE_MICROSOFT_WORK);
	CHECK(uses == 0U);
	result = set_uses(accounts, id, KL_ONLINE_USE_MAIL);
	CHECK(result == KL_ONLINE_OK);
	told = changed_within(watcher, 5000);
	CHECK(told == 1);
	list_of(watcher, &services, listed, &count);

	/* Only the new use refused: the account goes on with what was granted. */
	set_mode("{\"mode\":\"ok\",\"granted_scope\":\"openid https://graph.microsoft.com/Mail.ReadWrite https://graph.microsoft.com/Mail.Send\"}");
	sign_in(accounts, KL_ONLINE_SERVICE_MICROSOFT_WORK, id, KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR, &outcome);
	CHECK(outcome.result == KL_ONLINE_OK);
	uses = uses_of(accounts, KL_ONLINE_SERVICE_MICROSOFT_WORK);
	CHECK(uses == KL_ONLINE_USE_MAIL);
	told = changed_within(watcher, 5000);
	CHECK(told == 1);
	list_of(watcher, &services, listed, &count);

	/* Refused on the page: the uses and the token are as they were. */
	set_mode("{\"mode\":\"ok\"}");
	serial = 0U;
	result = token_of(accounts, id, KL_ONLINE_USE_MAIL, 0U, &serial);
	CHECK(result == KL_ONLINE_OK);
	set_mode("{\"mode\":\"ok\",\"authorize\":{\"error\":\"access_denied\"}}");
	sign_in(accounts, KL_ONLINE_SERVICE_MICROSOFT_WORK, id, KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR, &outcome);
	CHECK(outcome.result == KL_ONLINE_DECLINED);
	after = 0U;
	result = token_of(accounts, id, KL_ONLINE_USE_MAIL, 0U, &after);
	CHECK(result == KL_ONLINE_OK);
	CHECK(after == serial);

	/* Given up in the middle: cancelled, and as it was. */
	set_mode("{\"mode\":\"ok\"}");
	request = begin_sign_in(accounts, KL_ONLINE_SERVICE_MICROSOFT_WORK, id, KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR);
	answer = answer_of(accounts, request, 20000);
	if (answer != NULL) {
		CHECK(answer->kind == KL_ONLINE_ANSWER_OPEN);
		kl_online_answer_free(answer);
		error = kl_online_accounts_cancel(accounts, request);
		CHECK(error == 0);
		answer = answer_of(accounts, request, 10000);
		if (answer != NULL) {
			CHECK(answer->result == KL_ONLINE_CANCELLED);
			kl_online_answer_free(answer);
		}
	}
	uses = uses_of(accounts, KL_ONLINE_SERVICE_MICROSOFT_WORK);
	CHECK(uses == KL_ONLINE_USE_MAIL);
	after = 0U;
	result = token_of(accounts, id, KL_ONLINE_USE_MAIL, 0U, &after);
	CHECK(result == KL_ONLINE_OK);
	CHECK(after == serial);

	/* Removed: the other handle is told. */
	result = remove_account(accounts, id);
	CHECK(result == KL_ONLINE_OK);
	told = changed_within(watcher, 5000);
	CHECK(told == 1);
	kl_online_accounts_close(watcher);
}

/* An account removed while a refresh or a sign-in of it is under way. */
static void
test_removal(
	struct kl_online_accounts *accounts)
{
	struct kl_online_accounts *other;
	struct kl_online_answer *answer;
	struct signed_up outcome;
	char first_id[33];
	uint32_t token_request;
	uint32_t request;
	uint64_t serial;
	long long began;
	unsigned result;
	int count_before;
	int count;
	int tries;
	int error;

	/* A token that is nearly over, so that using it refreshes. */
	set_mode("{\"mode\":\"ok\",\"expires_in\":60}");
	sign_in(accounts, KL_ONLINE_SERVICE_MICROSOFT_WORK, NULL, KL_ONLINE_USE_MAIL, &outcome);
	CHECK(outcome.result == KL_ONLINE_OK);
	(void)snprintf(first_id, sizeof(first_id), "%s", outcome.id);
	other = open_handle();

	/* The service holds the refresh while the account is removed. */
	count_before = read_count("count");
	set_mode("{\"mode\":\"ok\",\"delay_ms\":3000}");
	error = kl_online_accounts_token(accounts, first_id, KL_ONLINE_USE_MAIL, 0U, &token_request);
	CHECK(error == 0);
	for (tries = 0; tries < 200; tries++) {
		count = read_count("count");
		if (count > count_before)
			break;
		(void)usleep(10000);
	}
	CHECK(tries < 200);
	began = now_ms();
	result = remove_account(other, first_id);
	CHECK(result == KL_ONLINE_OK);
	answer = answer_of(accounts, token_request, 2000);
	if (answer != NULL) {
		CHECK(answer->result == KL_ONLINE_GONE);
		kl_online_answer_free(answer);
	}
	CHECK(now_ms() - began < 2000);

	/* What the service sends later is kept nowhere. */
	(void)usleep(3500000);
	count = account_count();
	CHECK(count == 0);
	serial = 0U;
	result = token_of(accounts, first_id, KL_ONLINE_USE_MAIL, 0U, &serial);
	CHECK(result == KL_ONLINE_GONE);

	/* Removed while the page is waited for. */
	set_mode("{\"mode\":\"ok\"}");
	sign_in(accounts, KL_ONLINE_SERVICE_MICROSOFT_WORK, NULL, KL_ONLINE_USE_MAIL, &outcome);
	CHECK(outcome.result == KL_ONLINE_OK);
	CHECK(strcmp(outcome.id, first_id) != 0);
	(void)snprintf(first_id, sizeof(first_id), "%s", outcome.id);
	request = begin_sign_in(accounts, KL_ONLINE_SERVICE_MICROSOFT_WORK, first_id, KL_ONLINE_USE_MAIL);
	answer = answer_of(accounts, request, 20000);
	if (answer != NULL) {
		CHECK(answer->kind == KL_ONLINE_ANSWER_OPEN);
		kl_online_answer_free(answer);
		result = remove_account(other, first_id);
		CHECK(result == KL_ONLINE_OK);
		answer = answer_of(accounts, request, 10000);
		if (answer != NULL) {
			CHECK(answer->result == KL_ONLINE_GONE);
			kl_online_answer_free(answer);
		}
	}

	/* The same person added again is a new row. */
	sign_in(accounts, KL_ONLINE_SERVICE_MICROSOFT_WORK, NULL, KL_ONLINE_USE_MAIL, &outcome);
	CHECK(outcome.result == KL_ONLINE_OK);
	CHECK(strcmp(outcome.id, first_id) != 0);
	result = remove_account(accounts, outcome.id);
	CHECK(result == KL_ONLINE_OK);
	kl_online_accounts_close(other);
}

/* Only a work account has an administrator's page, and it comes with the refusal. */
static void
test_administrator(
	struct kl_online_accounts *accounts)
{
	struct signed_up outcome;

	set_mode("{\"mode\":\"ok\",\"authorize\":{\"error\":\"access_denied\",\"description\":\"AADSTS65001: SENSITIVE_DESC_DO_NOT_LOG\"}}");
	sign_in(accounts, KL_ONLINE_SERVICE_MICROSOFT_WORK, NULL, KL_ONLINE_USE_MAIL, &outcome);
	CHECK(outcome.opened == 1);
	CHECK(outcome.admin_on_open == 1);
	CHECK(outcome.result == KL_ONLINE_ADMIN);
	CHECK(outcome.has_admin == 1);
	CHECK(strcmp(outcome.detail, "AADSTS65001") == 0);
	sign_in(accounts, KL_ONLINE_SERVICE_MICROSOFT_PERSONAL, NULL, KL_ONLINE_USE_MAIL, &outcome);
	CHECK(outcome.admin_on_open == 0);
	CHECK(outcome.has_admin == 0);
	sign_in(accounts, KL_ONLINE_SERVICE_GOOGLE, NULL, KL_ONLINE_USE_MAIL, &outcome);
	CHECK(outcome.admin_on_open == 0);
}
