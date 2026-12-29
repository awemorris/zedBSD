/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the compositor's notice that an online account has to
 * be signed in to again: the real accounts.c, with the notifications
 * recorded instead of shown and the real translations.
 *
 * Without ACCOUNTS_DAEMON_TEST the lists are given to accounts.c directly
 * (its backend faked): the notifications and their words for the first
 * list, for changes one at a time, for a list that repeats, an account that
 * leaves and comes back, a list read again, long and odd addresses, and the
 * login screen.
 *
 * With ACCOUNTS_DAEMON_TEST the real zedBSD backend talks to the stand-in
 * account daemon (tests/accountd-fake.c): the daemon not there yet, the
 * list, changes told by CHANGED, the daemon stopped and started again,
 * daemons that answer wrongly or not at all, and that closing returns at
 * once and leaves no thread and no descriptor behind.
 *
 *   test                        (without ACCOUNTS_DAEMON_TEST)
 *   test FAKE-DAEMON DIRECTORY  (with it)
 *
 * Built and run by wayland-accounts-notify-host-test.sh.
 */

#include "userland/desktop/wayland/accounts.c"

#include <keiland/keiland_online_account.h>

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* What a click on a notification of the accounts starts, and the body's words. */
#define TEST_COMMAND	KEILAND_BINDIR "/settings cloud"
#define TEST_BODY	"Synchronizing has stopped."

/* The notifications kept, and the longest of their texts. */
#define TEST_POSTS	64U
#define TEST_TEXT	1024U

/* One notification recorded. */
struct test_post {
	char title[TEST_TEXT];
	char body[TEST_TEXT];
	char command[TEST_TEXT];
	unsigned flags;
};

/* The notifications since the last test_reset_posts. */
static struct test_post test_posts[TEST_POSTS];
static size_t test_post_count;

/* The server under test. */
static struct kwl_server test_server;

/* Stub for the online daemon supervisor notified by accounts.c. */
void
kwl_online_daemons_accounts(
	struct kwl_server *server,
	const struct kl_backend_online_account *list,
	size_t count)
{
	(void)server;
	(void)list;
	(void)count;
}

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

static void test_check(int passed, const char *what);
static void test_reset_posts(void);
static void test_check_post(size_t index, const char *title, const char *what);

/* Records a notification, and checks that the compositor would take it. */
uint32_t
kwl_notify_system_post(
	struct kwl_server *server,
	const char *title,
	const char *body,
	unsigned flags,
	const char *command)
{
	struct test_post *post;
	size_t length;

	(void)server;

	/* A notification with a longer title or body is refused by the real model. */
	length = strlen(title);
	test_check(length <= KWL_NOTIFY_TITLE_MAX, "a title fits the notification");
	length = strlen(body);
	test_check(length <= KWL_NOTIFY_BODY_MAX, "a body fits the notification");

	/* Kept. */
	if (test_post_count >= TEST_POSTS)
		return 0U;
	post = &test_posts[test_post_count];
	(void)snprintf(post->title, sizeof(post->title), "%s", title);
	(void)snprintf(post->body, sizeof(post->body), "%s", body);
	post->command[0] = '\0';
	if (command != NULL)
		(void)snprintf(post->command, sizeof(post->command), "%s", command);
	post->flags = flags;
	test_post_count++;

	/* Succeeded: its number. */
	return (uint32_t)test_post_count;
}

/* Counts a check and says which failed. */
static void
test_check(
	int passed,
	const char *what)
{
	test_checks++;
	if (passed)
		return;
	test_failures++;
	printf("FAIL: %s\n", what);
}

/* Forgets the notifications recorded. */
static void
test_reset_posts(void)
{
	memset(test_posts, 0, sizeof(test_posts));
	test_post_count = 0U;
}

/* Checks one recorded notification: its title, and the body and click every one has. */
static void
test_check_post(
	size_t index,
	const char *title,
	const char *what)
{
	int differs;

	if (index >= test_post_count) {
		test_check(0, what);
		return;
	}

	differs = strcmp(test_posts[index].title, title);
	if (differs != 0)
		printf("  title \"%s\", expected \"%s\"\n", test_posts[index].title, title);
	test_check(differs == 0, what);
	differs = strcmp(test_posts[index].body, TEST_BODY);
	if (kl_tr_language() != NULL && strcmp(kl_tr_language(), "ja") == 0)
		differs = 0;
	test_check(differs == 0, "the body says that synchronizing stopped");
	differs = strcmp(test_posts[index].command, TEST_COMMAND);
	test_check(differs == 0, "a click opens the accounts page and names no address");
	test_check(test_posts[index].flags == 0U, "the notification is not urgent");
}

#ifndef ACCOUNTS_DAEMON_TEST

/* The list the faked backend gives, whether it is new, and its opens and closes. */
static struct kl_backend_online_account test_given[KL_BACKEND_ACCOUNTS_MAX];
static size_t test_given_count;
static unsigned test_given_changed;
static unsigned test_opens;
static unsigned test_closes;

/* The faked backend holds nothing of its own. */
struct kl_backend_online_accounts {
	int unused;
};

static struct kl_backend_online_accounts test_backend;

struct kl_backend_online_accounts *
kl_backend_online_accounts_open(void)
{
	test_opens++;
	return &test_backend;
}

void
kl_backend_online_accounts_close(struct kl_backend_online_accounts *accounts)
{
	(void)accounts;
	test_closes++;
}

int
kl_backend_online_accounts_update(struct kl_backend_online_accounts *accounts, unsigned *changed)
{
	(void)accounts;
	*changed = test_given_changed;
	test_given_changed = 0U;
	return 0;
}

size_t
kl_backend_online_accounts_get(const struct kl_backend_online_accounts *accounts, struct kl_backend_online_account *list, size_t capacity)
{
	size_t count;

	(void)accounts;
	count = test_given_count;
	if (count > capacity)
		count = capacity;
	memcpy(list, test_given, count * sizeof(list[0]));
	return count;
}

/* Starts a new compositor: nothing followed, nothing told. */
static void
test_restart(void)
{
	memset(&accounts_state, 0, sizeof(accounts_state));
	memset(&test_server, 0, sizeof(test_server));
	test_given_count = 0U;
	test_given_changed = 0U;
	test_opens = 0U;
	test_closes = 0U;
	test_reset_posts();
}

/* Adds an account to the next list: a letter names it, waiting says its state. */
static void
test_account(
	char letter,
	int waiting)
{
	struct kl_backend_online_account *account;

	account = &test_given[test_given_count++];
	memset(account, 0, sizeof(*account));
	memset(account->id, letter, 32U);
	(void)snprintf(account->address, sizeof(account->address), "%c@example.org", letter);
	account->sign_in = waiting;
}

/* Gives the list built as a new one and lets accounts.c take it; the posts before are forgotten. */
static void
test_list(void)
{
	test_reset_posts();
	test_given_changed = 1U;
	kwl_accounts_tick(&test_server);
}

/* The first list: none, one and several waiting. */
static void
test_first(void)
{
	test_restart();
	test_list();
	test_check(test_post_count == 0U, "an empty first list tells nothing");

	test_restart();
	test_account('a', 0);
	test_account('b', 0);
	test_list();
	test_check(test_post_count == 0U, "a first list with none waiting tells nothing");

	test_restart();
	test_account('a', 0);
	test_account('b', 1);
	test_account('c', 0);
	test_list();
	test_check(test_post_count == 1U, "one waiting in the first list: one notification");
	test_check_post(0U, "Sign in to b@example.org again", "its title names the address");

	test_restart();
	test_account('a', 1);
	test_account('b', 1);
	test_list();
	test_check(test_post_count == 1U, "two waiting in the first list: one notification");
	test_check_post(0U, "2 accounts need you to sign in again", "its title says how many");

	test_restart();
	test_account('a', 1);
	test_account('b', 1);
	test_account('c', 1);
	test_list();
	test_check(test_post_count == 1U, "three waiting in the first list: one notification");
	test_check_post(0U, "3 accounts need you to sign in again", "its title says three");

	test_restart();
	while (test_given_count < KL_BACKEND_ACCOUNTS_MAX)
		test_account((char)('a' + (int)test_given_count), 1);
	test_list();
	test_check(test_post_count == 1U, "sixteen waiting in the first list: one notification");
	test_check_post(0U, "16 accounts need you to sign in again", "its title says sixteen");
}

/* Changes after the first list, repeats, leaving and coming back. */
static void
test_changes(void)
{
	test_restart();
	test_account('a', 0);
	test_account('b', 0);
	test_list();

	test_given[0].sign_in = 1;
	test_list();
	test_check(test_post_count == 1U, "a change from fine to waiting is told");
	test_check_post(0U, "Sign in to a@example.org again", "with its address");

	test_list();
	test_check(test_post_count == 0U, "the same list again tells nothing");

	test_given[1].sign_in = 1;
	test_list();
	test_check(test_post_count == 1U, "a second change is told alone");
	test_check_post(0U, "Sign in to b@example.org again", "naming the second");

	test_given[0].sign_in = 0;
	test_list();
	test_check(test_post_count == 0U, "signing in again tells nothing");

	test_given[0].sign_in = 1;
	test_list();
	test_check(test_post_count == 1U, "waiting again after being fine is told again");
	test_check_post(0U, "Sign in to a@example.org again", "with its address again");

	test_given_count = 0U;
	test_list();
	test_check(test_post_count == 0U, "accounts that leave tell nothing");

	test_account('a', 1);
	test_list();
	test_check(test_post_count == 1U, "an account that comes back waiting is told");
	test_check_post(0U, "Sign in to a@example.org again", "with its address");

	test_account('c', 1);
	test_account('d', 1);
	test_list();
	test_check(test_post_count == 2U, "after the first list, two new waiting accounts are told one by one");
	test_check_post(0U, "Sign in to c@example.org again", "the first new one");
	test_check_post(1U, "Sign in to d@example.org again", "the second new one");

	/* A list read again after the service came back is the same list. */
	test_list();
	test_check(test_post_count == 0U, "a list read again is not taken as the first");

	/* No new list: nothing is read, whatever the backend holds. */
	test_account('e', 1);
	test_reset_posts();
	kwl_accounts_tick(&test_server);
	test_check(test_post_count == 0U, "no new list, no notification");
}

/* Builds an address of count copies of a character followed by a tail, and tells of it. */
static void
test_tell_address(
	const char *character,
	size_t count,
	const char *tail)
{
	struct kl_backend_online_account *account;
	size_t used;
	size_t length;
	size_t index;

	test_restart();
	test_list();
	test_account('a', 1);
	account = &test_given[0];
	length = strlen(character);
	used = 0U;
	for (index = 0U; index < count && used + length < sizeof(account->address); index++) {
		memcpy(account->address + used, character, length);
		used += length;
	}

	(void)snprintf(account->address + used, sizeof(account->address) - used, "%s", tail);
	test_list();
}

/* Writes the title expected of count copies of a character between two texts. */
static void
test_expected(
	char *title,
	size_t size,
	const char *before,
	const char *character,
	size_t count,
	const char *after)
{
	size_t used;
	size_t index;

	used = (size_t)snprintf(title, size, "%s", before);
	for (index = 0U; index < count; index++)
		used += (size_t)snprintf(title + used, size - used, "%s", character);
	(void)snprintf(title + used, size - used, "%s", after);
}

/* Long addresses, odd bytes, and the length a notification takes. */
static void
test_addresses(void)
{
	char title[TEST_TEXT];
	int error;

	/* 80 characters of an ASCII address: 17 bytes of words and 80 of address. */
	test_tell_address("a", 120U, "@example.org");
	test_expected(title, sizeof(title), "Sign in to ", "a", 80U, " again");
	test_check(test_post_count == 1U, "a long address is still told");
	test_check_post(0U, title, "an address is cut at 80 characters");

	/* The title holds 128 bytes: 111 are left to the address, 55 characters of two bytes. */
	test_tell_address("\xc3\xa9", 100U, "");
	test_expected(title, sizeof(title), "Sign in to ", "\xc3\xa9", 55U, " again");
	test_check_post(0U, title, "an address of two-byte characters is cut between characters");

	/* 37 characters of three bytes fill the 111 bytes. */
	test_tell_address("\xe3\x81\x82", 80U, "");
	test_expected(title, sizeof(title), "Sign in to ", "\xe3\x81\x82", 37U, " again");
	test_check_post(0U, title, "an address of three-byte characters is cut between characters");

	/* Control characters, DEL, a C1 control, a byte that is no UTF-8 and a cut sequence are left out. */
	test_tell_address("a", 0U, "a\001b\177c\302\205d\377e\n@x\343\201");
	test_check_post(0U, "Sign in to abcde@x again", "control characters and bad bytes are left out");

	/* A long translation: the Japanese pattern takes 49 bytes, 79 are left to the address. */
	error = kl_tr_open_directory("userland/desktop/locale", "wayland", "ja");
	test_check(error == 0, "the Japanese catalog is read");
	test_tell_address("a", 120U, "");
	test_expected(title, sizeof(title), "", "a", 79U, " \xe3\x81\xab\xe3\x82\x82\xe3\x81\x86\xe4\xb8\x80\xe5\xba\xa6\xe3\x82\xb5\xe3\x82\xa4\xe3\x83\xb3\xe3\x82\xa4\xe3\x83\xb3\xe3\x81\x97\xe3\x81\xa6\xe3\x81\x8f\xe3\x81\xa0\xe3\x81\x95\xe3\x81\x84");
	test_check_post(0U, title, "a translated title fits, the address cut to it");
	test_restart();
	test_account('a', 1);
	test_account('b', 1);
	test_list();
	test_check(test_post_count == 1U, "several waiting in Japanese: one notification");
	test_expected(title, sizeof(title), "2 ", "\xe4\xbb\xb6", 1U, "");
	test_check(strncmp(test_posts[0].title, title, strlen(title)) == 0, "its Japanese title begins with the number");
	kl_tr_close();
}

/* The login screen follows nothing; a session opens once and closes once. */
static void
test_screens(void)
{
	test_restart();
	test_server.greeter = 1U;
	test_account('a', 1);
	test_list();
	test_check(test_opens == 0U, "the login screen follows no account");
	test_check(test_post_count == 0U, "and tells nothing");
	kwl_accounts_close();
	test_check(test_closes == 0U, "nothing to close on the login screen");

	test_restart();
	test_list();
	test_list();
	test_check(test_opens == 1U, "a session opens the following once");
	kwl_accounts_close();
	kwl_accounts_close();
	test_check(test_closes == 1U, "and closes it once");
}

int
main(void)
{
	test_first();
	test_changes();
	test_addresses();
	test_screens();
	printf("accounts-notify lists: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;
	return 0;
}

#else

/* How long a step is waited for, and a quiet one watched, in milliseconds. */
#define TEST_WAIT_MS	20000U
#define TEST_QUIET_MS	1500U

/* The longest a close may take, in milliseconds. */
#define TEST_CLOSE_MS	1000U

/* The stand-in daemon's program, socket and file, and its process (0: none). */
static const char *test_daemon_program;
static char test_socket[256];
static char test_file[1024];
static pid_t test_daemon;

/* Reads the monotonic clock in milliseconds. */
static uint64_t
test_now(void)
{
	struct timespec time_now;

	(void)clock_gettime(CLOCK_MONOTONIC, &time_now);
	return (uint64_t)time_now.tv_sec * 1000U + (uint64_t)time_now.tv_nsec / 1000000U;
}

/* Runs the compositor's tick as its loop would, for a while. */
static void
test_run(
	unsigned milliseconds)
{
	uint64_t end;

	end = test_now() + milliseconds;
	for (;;) {
		kwl_accounts_tick(&test_server);
		if (test_now() >= end)
			break;
		(void)usleep(10000U);
	}
}

/* Ticks until the list holds count accounts, or the wait ends. */
static int
test_wait_count(
	size_t count)
{
	uint64_t end;

	end = test_now() + TEST_WAIT_MS;
	for (;;) {
		kwl_accounts_tick(&test_server);
		if (accounts_state.listed != 0U && accounts_state.count == count)
			return 1;
		if (test_now() >= end)
			return 0;
		(void)usleep(10000U);
	}
}

/* Ticks until count notifications have come, or the wait ends; then a little more, so that no extra one is missed. */
static int
test_wait_posts(
	size_t count)
{
	uint64_t end;

	end = test_now() + TEST_WAIT_MS;
	for (;;) {
		kwl_accounts_tick(&test_server);
		if (test_post_count >= count)
			break;
		if (test_now() >= end)
			return 0;
		(void)usleep(10000U);
	}

	test_run(300U);
	return test_post_count == count;
}

/* Writes the daemon's file: the accounts a, b, ... with the states of the string ('0' fine, '2' waiting). */
static void
test_write_file(
	const char *states,
	const char *extra)
{
	FILE *file;
	size_t index;
	size_t count;
	char id[33];

	file = fopen(test_file, "w");
	if (file == NULL) {
		test_check(0, "the daemon's file is written");
		return;
	}

	count = strlen(states);
	for (index = 0U; index < count; index++) {
		memset(id, 'a' + (int)index, 32U);
		id[32] = '\0';
		(void)fprintf(file, "%s\t3\t7\t%c\t%c@example.org\tUser\ttoken\t3600\n", id, states[index], 'a' + (int)index);
	}

	if (extra != NULL)
		(void)fprintf(file, "%s\n", extra);
	(void)fclose(file);
}

/* Starts the stand-in daemon. */
static void
test_start_daemon(void)
{
	pid_t child;

	child = fork();
	if (child == 0) {
		execl(test_daemon_program, test_daemon_program, "-s", test_socket, "-f", test_file, (char *)NULL);
		_exit(127);
	}

	test_daemon = child;
	test_check(child > 0, "the stand-in daemon starts");
}

/* Stops the stand-in daemon, if one runs. */
static void
test_stop_daemon(void)
{
	int status;

	if (test_daemon <= 0)
		return;
	(void)kill(test_daemon, SIGTERM);
	(void)waitpid(test_daemon, &status, 0);
	test_daemon = 0;
}

/* Tells the daemon to read its file again, which sends CHANGED. */
static void
test_change(
	const char *states)
{
	test_reset_posts();
	test_write_file(states, NULL);
	(void)kill(test_daemon, SIGHUP);
}

/* A thread that ends at once. */
static void *
test_nothing(
	void *argument)
{
	return argument;
}

/* Starts and joins one thread, so that a sanitizer's own threads are there before the count. */
static void
test_warm(void)
{
	pthread_t thread;

	if (pthread_create(&thread, NULL, test_nothing, NULL) == 0)
		(void)pthread_join(thread, NULL);
	(void)usleep(100000U);
}

/* Counts the entries of a directory of /proc/self: the threads or the descriptors. */
static unsigned
test_entries(
	const char *path)
{
	DIR *directory;
	struct dirent *entry;
	unsigned count;

	directory = opendir(path);
	if (directory == NULL)
		return 0U;
	count = 0U;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		if (entry->d_name[0] != '.')
			count++;
	}

	(void)closedir(directory);
	return count;
}

/* Closes the following and checks that it takes no time and leaves nothing. */
static void
test_close(
	unsigned threads,
	unsigned descriptors,
	const char *what)
{
	uint64_t begun;
	uint64_t taken;
	unsigned now_threads;
	unsigned now_descriptors;
	unsigned tries;

	begun = test_now();
	kwl_accounts_close();
	taken = test_now() - begun;
	printf("close (%s): %llu ms\n", what, (unsigned long long)taken);
	test_check(taken < TEST_CLOSE_MS, "closing returns at once");

	/* A joined thread may linger in /proc for a moment. */
	for (tries = 0U; tries < 100U; tries++) {
		now_threads = test_entries("/proc/self/task");
		if (now_threads == threads)
			break;
		(void)usleep(10000U);
	}

	now_threads = test_entries("/proc/self/task");
	now_descriptors = test_entries("/proc/self/fd");
	test_check(now_threads == threads, "no thread is left after the close");
	test_check(now_descriptors == descriptors, "no descriptor is left after the close");
}

/* Starts a new compositor: nothing followed, nothing told. */
static void
test_restart(void)
{
	memset(&accounts_state, 0, sizeof(accounts_state));
	memset(&test_server, 0, sizeof(test_server));
	test_reset_posts();
}

/* The daemon not there, started, changing, stopped and started again. */
static void
test_life(
	unsigned threads,
	unsigned descriptors)
{
	int done;

	/* Before the daemon runs there is no list and nothing is told. */
	test_restart();
	test_run(TEST_QUIET_MS);
	test_check(accounts_state.listed == 0U, "no daemon: no list");
	test_check(test_post_count == 0U, "no daemon: no notification");

	/* The daemon starts: the first list, with one account waiting. */
	test_write_file("02", NULL);
	test_start_daemon();
	done = test_wait_posts(1U);
	test_check(done, "the daemon started: one notification");
	test_check_post(0U, "Sign in to b@example.org again", "for the waiting account");
	test_check(accounts_state.count == 2U, "both accounts are listed");

	/* A change told by CHANGED. */
	test_change("22");
	done = test_wait_posts(1U);
	test_check(done, "a change: one notification");
	test_check_post(0U, "Sign in to a@example.org again", "for the account that changed");

	/* A third account that is fine. */
	test_change("220");
	done = test_wait_count(3U);
	test_check(done, "a new account is listed");
	test_check(test_post_count == 0U, "with no notification");

	/* The daemon stops: the list stays and nothing is told. */
	test_reset_posts();
	test_stop_daemon();
	test_run(TEST_QUIET_MS);
	test_check(accounts_state.count == 3U, "the last list stays while the daemon is away");
	test_check(test_post_count == 0U, "and nothing is told");

	/* It starts again with one more account: the list is not taken as the first. */
	test_write_file("2200", NULL);
	test_start_daemon();
	done = test_wait_count(4U);
	test_check(done, "the daemon back: its list is read");
	test_run(300U);
	test_check(test_post_count == 0U, "the accounts told before are not told again");

	/* A change after the reconnection. */
	test_change("2202");
	done = test_wait_posts(1U);
	test_check(done, "a change after the daemon came back");
	test_check_post(0U, "Sign in to d@example.org again", "for the account that changed");

	/* Signed in again, then waiting again. */
	test_change("2002");
	test_run(500U);
	test_check(test_post_count == 0U, "signing in again tells nothing");
	test_change("2202");
	done = test_wait_posts(1U);
	test_check(done, "waiting again is told again");
	test_check_post(0U, "Sign in to b@example.org again", "for that account");

	/* Closed while connected. */
	test_close(threads, descriptors, "connected");
	test_stop_daemon();
}

/* Daemons that answer nothing, half a frame or a frame the protocol refuses. */
static void
test_faults(
	unsigned threads,
	unsigned descriptors)
{
	static const char *const faults[] = { "fault silent", "fault cut", "fault broken" };
	size_t index;

	for (index = 0U; index < sizeof(faults) / sizeof(faults[0]); index++) {
		test_restart();
		test_write_file("2", faults[index]);
		test_start_daemon();
		test_run(TEST_QUIET_MS * 2U);
		test_check(accounts_state.listed == 0U, "a daemon that answers wrongly gives no list");
		test_check(test_post_count == 0U, "and nothing is told");
		test_close(threads, descriptors, faults[index]);
		test_stop_daemon();
	}

	/* Closed while there is no daemon and the next try is far off. */
	test_restart();
	test_run(TEST_QUIET_MS * 3U);
	test_close(threads, descriptors, "not connected");
}

int
main(
	int argc,
	char **argv)
{
	unsigned threads;
	unsigned descriptors;

	if (argc != 3) {
		printf("usage: %s FAKE-DAEMON DIRECTORY\n", argv[0]);
		return 2;
	}

	test_daemon_program = argv[1];
	(void)snprintf(test_socket, sizeof(test_socket), "%s", ACCOUNTS_SOCKET_PATH);
	(void)snprintf(test_file, sizeof(test_file), "%s/accounts.txt", argv[2]);
	(void)signal(SIGPIPE, SIG_IGN);
	(void)setvbuf(stdout, NULL, _IOLBF, 0);

	test_warm();
	threads = test_entries("/proc/self/task");
	descriptors = test_entries("/proc/self/fd");
	test_life(threads, descriptors);
	test_faults(threads, descriptors);
	test_stop_daemon();

	printf("accounts-notify daemon: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;
	return 0;
}

#endif
