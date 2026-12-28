/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of libkeiland's online accounts and named secrets against the
 * stand-in daemon tests/accountd-fake.c.  It is run by
 * tests/accountd-client-host-test.sh.
 *
 *   accountd-client-host-test FAKE DIRECTORY
 *
 * The values expected come from the headers' contracts and from the accounts
 * this file writes for the stand-in.
 */

#include <keiland/keiland.h>

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define ID_A	"11111111111111111111111111111111"
#define ID_B	"22222222222222222222222222222222"
#define ID_C	"33333333333333333333333333333333"
#define ID_D	"44444444444444444444444444444444"
#define ID_NONE	"99999999999999999999999999999999"

/* The stand-in, its directory, and the paths of its socket and FILE. */
static const char *fake_program;
static const char *directory;
static char socket_path[200];
static char file_path[200];
static pid_t fake_pid = -1;

/* How many checks failed, and the scenario now running. */
static int failures;
static const char *scenario = "";

/*
 * A lock of the test's own, which notify takes: a call into the library while
 * it is held, and a notify made with the library's lock held, would order the
 * two locks both ways round.
 */
static pthread_mutex_t test_lock = PTHREAD_MUTEX_INITIALIZER;
static int notified;
static int closed_flag;
static int late_notify;

static void check(int condition, const char *what);
static void begin(const char *name);
static int64_t now_ms(void);
static void pause_ms(int milliseconds);
static void write_file(const char *extra);
static void start_fake(void);
static void stop_fake(void);
static void reload(const char *extra);
static void notify(void *context);
static struct kl_online_accounts *open_handle(void);
static struct kl_online_answer *next(struct kl_online_accounts *accounts, int milliseconds);
static struct kl_online_answer *expect(struct kl_online_accounts *accounts, unsigned kind, uint32_t request, unsigned result, int milliseconds, const char *what);
static void quiet(struct kl_online_accounts *accounts, int milliseconds, const char *what);
static void test_missing(void);
static void test_arguments(void);
static void test_waiting(void);
static void test_list(void);
static void test_token(void);
static void test_changed(void);
static void test_manage(void);
static void test_lost(void);
static void test_bad_answers(void);
static void test_pending(void);
static void test_close(void);
static void test_secrets(void);
static void test_threads(void);
static void *thread_work(void *argument);

/*
 * Runs every scenario.
 */
int
main(
	int argc,
	char **argv)
{
	if (argc != 3) {
		fprintf(stderr, "usage: %s FAKE DIRECTORY\n", argv[0]);
		return 2;
	}

	fake_program = argv[1];
	directory = argv[2];
	(void)snprintf(socket_path, sizeof(socket_path), "%s/fake.sock", directory);
	(void)snprintf(file_path, sizeof(file_path), "%s/accounts.txt", directory);
	(void)signal(SIGPIPE, SIG_IGN);
	(void)setvbuf(stdout, NULL, _IOLBF, 0);

	test_missing();
	test_arguments();
	test_waiting();
	test_list();
	test_token();
	test_changed();
	test_manage();
	test_lost();
	test_bad_answers();
	test_pending();
	test_close();
	test_secrets();
	test_threads();
	stop_fake();

	if (failures != 0) {
		printf("accountd-client: FAIL (%d)\n", failures);
		return 1;
	}

	printf("accountd-client: PASS\n");
	return 0;
}

/* Notes a check that failed. */
static void
check(
	int condition,
	const char *what)
{
	if (condition)
		return;
	failures++;
	printf("FAIL %s: %s\n", scenario, what);
}

/* Starts a scenario, with a minute for it. */
static void
begin(
	const char *name)
{
	scenario = name;
	printf("scenario %s\n", name);
	(void)alarm(60);
}

/* The monotonic time in milliseconds. */
static int64_t
now_ms(void)
{
	struct timespec time_now;

	(void)clock_gettime(CLOCK_MONOTONIC, &time_now);
	return (int64_t)time_now.tv_sec * 1000 + time_now.tv_nsec / 1000000;
}

/* Sleeps. */
static void
pause_ms(
	int milliseconds)
{
	struct timespec wait;

	wait.tv_sec = milliseconds / 1000;
	wait.tv_nsec = (long)(milliseconds % 1000) * 1000000L;
	(void)nanosleep(&wait, NULL);
}

/* Writes the accounts, with extra lines after them. */
static void
write_file(
	const char *extra)
{
	static char big[16385];
	FILE *file;

	memset(big, 'x', 16384);
	big[16384] = '\0';
	file = fopen(file_path, "w");
	if (file == NULL) {
		perror("accounts");
		exit(2);
	}

	fprintf(file, "# accounts of the test\n");
	fprintf(file, "%s\t1\t7\t0\ta@example.com\tAlice A\ttok-a\t3600\n", ID_A);
	fprintf(file, "%s\t4\t3\t0\tb@icloud.com\tBob\tpw-b\t0\n", ID_B);
	fprintf(file, "%s\t3\t1\t2\tc@gmail.com\tCarol\ttok-c\t100\n", ID_C);
	fprintf(file, "%s\t2\t4\t0\td@outlook.com\t\t%s\t3000\n", ID_D, big);
	fprintf(file, "%s", extra);
	(void)fclose(file);
}

/* Starts the stand-in and waits until it takes connections. */
static void
start_fake(void)
{
	struct sockaddr_un address;
	int descriptor;
	int i;
	int status;

	stop_fake();
	write_file("");
	fake_pid = fork();
	if (fake_pid == 0) {
		(void)execl(fake_program, fake_program, "-s", socket_path, "-f", file_path, (char *)NULL);
		_exit(127);
	}

	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	(void)strncpy(address.sun_path, socket_path, sizeof(address.sun_path) - 1U);
	for (i = 0; i < 500; i++) {
		descriptor = socket(AF_UNIX, SOCK_STREAM, 0);
		status = connect(descriptor, (struct sockaddr *)&address, sizeof(address));
		(void)close(descriptor);
		if (status == 0)
			return;
		pause_ms(10);
	}

	printf("FAIL: the stand-in does not start\n");
	exit(2);
}

/* Kills the stand-in, if it runs. */
static void
stop_fake(void)
{
	if (fake_pid <= 0)
		return;
	(void)kill(fake_pid, SIGKILL);
	(void)waitpid(fake_pid, NULL, 0);
	fake_pid = -1;
}

/* Changes FILE and has the stand-in read it. */
static void
reload(
	const char *extra)
{
	write_file(extra);
	(void)kill(fake_pid, SIGHUP);
	pause_ms(100);
}

/* Counts a wake, and one that came after close. */
static void
notify(
	void *context)
{
	(void)context;
	(void)pthread_mutex_lock(&test_lock);
	notified++;
	if (closed_flag)
		late_notify++;
	(void)pthread_mutex_unlock(&test_lock);
}

/* Opens a handle that wakes through notify. */
static struct kl_online_accounts *
open_handle(void)
{
	struct kl_online_accounts_options options;
	struct kl_online_accounts *accounts;
	int error;

	memset(&options, 0, sizeof(options));
	options.size = sizeof(options);
	options.notify = notify;
	accounts = NULL;
	error = kl_online_accounts_open(&options, &accounts);
	if (error != 0 || accounts == NULL) {
		printf("FAIL %s: open: %s\n", scenario, strerror(error));
		exit(2);
	}

	return accounts;
}

/* The next answer within a time, or NULL. */
static struct kl_online_answer *
next(
	struct kl_online_accounts *accounts,
	int milliseconds)
{
	struct kl_online_answer *answer;
	int error;
	int taken;

	error = kl_online_accounts_wait(accounts, (uint32_t)milliseconds);
	if (error != 0)
		return NULL;
	answer = NULL;
	taken = kl_online_accounts_take(accounts, &answer);
	if (taken != 1)
		return NULL;
	return answer;
}

/* The next answer, checked for its kind, request and result. */
static struct kl_online_answer *
expect(
	struct kl_online_accounts *accounts,
	unsigned kind,
	uint32_t request,
	unsigned result,
	int milliseconds,
	const char *what)
{
	struct kl_online_answer *answer;

	answer = next(accounts, milliseconds);
	if (answer == NULL) {
		failures++;
		printf("FAIL %s: %s: no answer\n", scenario, what);
		return NULL;
	}

	if (answer->kind != kind || answer->request != request || answer->result != result) {
		failures++;
		printf("FAIL %s: %s: kind %u request %u result %u, wanted %u %u %u\n", scenario, what,
		       answer->kind, (unsigned)answer->request, answer->result, kind, (unsigned)request, result);
	}

	return answer;
}

/* Checks that no answer comes for a while. */
static void
quiet(
	struct kl_online_accounts *accounts,
	int milliseconds,
	const char *what)
{
	struct kl_online_answer *answer;

	answer = next(accounts, milliseconds);
	if (answer == NULL)
		return;
	failures++;
	printf("FAIL %s: %s: an answer of kind %u request %u result %u\n", scenario, what, answer->kind,
	       (unsigned)answer->request, answer->result);
	kl_online_answer_free(answer);
}

/* A system without a daemon: ENOTSUP, and a path the variable may not name. */
static void
test_missing(void)
{
	struct kl_online_accounts_options options;
	struct kl_online_accounts *accounts;
	char longer[200];
	char value[16];
	size_t size;
	int error;

	begin("missing");
	(void)unsetenv("KL_ACCOUNTD_SOCKET");
	if (access("/usr/sbin/accountd", F_OK) == 0 || access("/run/accountd.sock", F_OK) == 0) {
		printf("skipped: this host has an account daemon\n");
		return;
	}

	memset(&options, 0, sizeof(options));
	options.size = sizeof(options);
	accounts = (struct kl_online_accounts *)&options;
	error = kl_online_accounts_open(&options, &accounts);
	check(error == ENOTSUP && accounts == NULL, "open without a daemon is ENOTSUP");
	size = sizeof(value);
	check(kl_secret_save("t a", "x", 1) == ENOTSUP, "save without a daemon is ENOTSUP");
	check(kl_secret_load("t a", value, &size) == ENOTSUP, "load without a daemon is ENOTSUP");
	check(kl_secret_erase("t a") == ENOTSUP, "erase without a daemon is ENOTSUP");

	/* A relative path and a path over 100 bytes are not taken. */
	(void)setenv("KL_ACCOUNTD_SOCKET", "relative.sock", 1);
	check(kl_secret_erase("t a") == ENOTSUP, "a relative path is ignored");
	memset(longer, 'a', 150);
	longer[0] = '/';
	longer[101] = '\0';
	(void)setenv("KL_ACCOUNTD_SOCKET", longer, 1);
	check(kl_secret_erase("t a") == ENOTSUP, "a path of 101 bytes is ignored");
}

/* Arguments refused before anything is sent. */
static void
test_arguments(void)
{
	static char page[202];
	static char label[700];
	static char secret[8194];
	struct kl_online_accounts_options options;
	struct kl_online_accounts *accounts;
	struct kl_online_sign_in sign_in;
	struct {
		struct kl_online_sign_in known;
		unsigned char more[8];
	} newer;
	uint32_t request;
	size_t size;
	int error;

	begin("arguments");
	start_fake();
	(void)setenv("KL_ACCOUNTD_SOCKET", socket_path, 1);

	check(kl_online_accounts_open(NULL, &accounts) == EINVAL, "no options");
	memset(&options, 0, sizeof(options));
	options.size = 2;
	check(kl_online_accounts_open(&options, &accounts) == EINVAL, "options too small to hold a size");
	options.size = sizeof(options);
	check(kl_online_accounts_open(&options, NULL) == EINVAL, "no place for the handle");

	accounts = open_handle();
	check(kl_online_accounts_list(NULL, 0, &request) == EINVAL, "list without a handle");
	check(kl_online_accounts_list(accounts, 8, &request) == EINVAL, "list with an unknown use");
	check(kl_online_accounts_list(accounts, 0, NULL) == EINVAL, "list without a number");
	check(kl_online_accounts_token(accounts, NULL, 1, 0, &request) == EINVAL, "token without an id");
	check(kl_online_accounts_token(accounts, "1234", 1, 0, &request) == EINVAL, "short id");
	check(kl_online_accounts_token(accounts, "1111111111111111111111111111111A", 1, 0, &request) == EINVAL, "upper case id");
	check(kl_online_accounts_token(accounts, ID_A, 0, 0, &request) == EINVAL, "token for no use");
	check(kl_online_accounts_token(accounts, ID_A, 3, 0, &request) == EINVAL, "token for two uses");
	check(kl_online_accounts_token(accounts, ID_A, 8, 0, &request) == EINVAL, "token for an unknown use");
	check(kl_online_accounts_set_uses(accounts, ID_A, 8, &request) == EINVAL, "set an unknown use");
	check(kl_online_accounts_remove(accounts, "x", &request) == EINVAL, "remove a bad id");
	check(kl_online_accounts_cancel(accounts, 0) == EINVAL, "cancel no request");
	check(kl_online_accounts_cancel(accounts, 4242) == 0, "cancel an ended request");

	memset(&sign_in, 0, sizeof(sign_in));
	sign_in.size = sizeof(sign_in);
	sign_in.service = 1;
	sign_in.uses = 1;
	check(kl_online_accounts_sign_in(accounts, NULL, &request) == EINVAL, "sign in without parameters");
	sign_in.service = 0;
	check(kl_online_accounts_sign_in(accounts, &sign_in, &request) == EINVAL, "no such service");
	sign_in.service = 5;
	check(kl_online_accounts_sign_in(accounts, &sign_in, &request) == EINVAL, "service 5");
	sign_in.service = 4;
	sign_in.password = "";
	check(kl_online_accounts_sign_in(accounts, &sign_in, &request) == EINVAL, "empty password");
	sign_in.password = "a\nb";
	check(kl_online_accounts_sign_in(accounts, &sign_in, &request) == EINVAL, "password with a newline");
	memset(secret, 'p', 8193);
	secret[8193] = '\0';
	sign_in.password = secret;
	check(kl_online_accounts_sign_in(accounts, &sign_in, &request) == EINVAL, "password of 8193 bytes");
	sign_in.password = NULL;
	memset(page, 'q', 201);
	sign_in.page = page;
	check(kl_online_accounts_sign_in(accounts, &sign_in, &request) == EINVAL, "page of 201 bytes");
	sign_in.page = "\xc0\xaf";
	check(kl_online_accounts_sign_in(accounts, &sign_in, &request) == EINVAL, "page that is not UTF-8");
	sign_in.page = NULL;
	sign_in.id = "short";
	check(kl_online_accounts_sign_in(accounts, &sign_in, &request) == EINVAL, "bad id to sign in again");
	sign_in.id = NULL;

	memset(&newer, 0, sizeof(newer));
	newer.known.size = sizeof(newer);
	newer.known.service = 1;
	newer.known.uses = 1;
	newer.more[7] = 1;
	check(kl_online_accounts_sign_in(accounts, &newer.known, &request) == EINVAL, "unknown members that are not 0");
	newer.more[7] = 0;
	error = kl_online_accounts_sign_in(accounts, &newer.known, &request);
	check(error == 0, "unknown members that are 0");
	memset(&sign_in, 0, sizeof(sign_in));
	sign_in.size = offsetof(struct kl_online_sign_in, uses);
	sign_in.service = 1;
	error = kl_online_accounts_sign_in(accounts, &sign_in, &request);
	check(error == 0, "a smaller structure");
	kl_online_accounts_close(accounts);

	/* The named secrets. */
	memset(label, 'l', 640);
	label[640] = '\0';
	size = 10;
	check(kl_secret_save(NULL, "x", 1) == EINVAL, "save without a label");
	check(kl_secret_save("", "x", 1) == EINVAL, "save an empty label");
	check(kl_secret_save(label, "x", 1) == EINVAL, "label of 640 bytes");
	check(kl_secret_save("a\tb", "x", 1) == EINVAL, "label with a tab");
	check(kl_secret_save("\xff", "x", 1) == EINVAL, "label that is not UTF-8");
	check(kl_secret_save("a b", NULL, 1) == EINVAL, "save nothing");
	check(kl_secret_save("a b", "x", 0) == EINVAL, "save 0 bytes");
	check(kl_secret_save("a b", secret, 8193) == EINVAL, "save 8193 bytes");
	check(kl_secret_load("a b", NULL, &size) == EINVAL, "load into nothing");
	check(kl_secret_load("a b", secret, NULL) == EINVAL, "load without a room");
	check(kl_secret_load("", secret, &size) == EINVAL, "load an empty label");
	check(kl_secret_erase(NULL) == EINVAL, "erase without a label");
	check(kl_secret_erase(label) == EINVAL, "erase a long label");
}

/* No daemon yet: the requests wait 5 seconds and fail; later ones are served. */
static void
test_waiting(void)
{
	struct kl_online_accounts *accounts;
	struct kl_online_answer *answer;
	struct kl_online_sign_in sign_in;
	uint32_t list;
	uint32_t token;
	uint32_t signing;
	uint32_t cancelled;
	uint32_t again;
	char value[8];
	size_t size;
	int64_t start;
	int64_t took;
	int i;

	begin("waiting");
	stop_fake();
	(void)setenv("KL_ACCOUNTD_SOCKET", socket_path, 1);
	accounts = open_handle();

	/* A request cancelled before it is sent ends at once. */
	check(kl_online_accounts_list(accounts, 0, &cancelled) == 0, "list");
	check(kl_online_accounts_cancel(accounts, cancelled) == 0, "cancel");
	answer = expect(accounts, KL_ONLINE_ANSWER_ACCOUNTS, cancelled, KL_ONLINE_CANCELLED, 2000, "cancelled before sent");
	kl_online_answer_free(answer);

	start = now_ms();
	check(kl_online_accounts_list(accounts, 0, &list) == 0, "list");
	check(kl_online_accounts_token(accounts, ID_A, 1, 0, &token) == 0, "token");
	memset(&sign_in, 0, sizeof(sign_in));
	sign_in.size = sizeof(sign_in);
	sign_in.service = 1;
	sign_in.uses = 1;
	check(kl_online_accounts_sign_in(accounts, &sign_in, &signing) == 0, "sign in");
	check(list != token && token != signing && list != 0, "numbers differ");
	for (i = 0; i < 3; i++) {
		answer = next(accounts, 8000);
		if (answer == NULL) {
			check(0, "an answer to each request");
			break;
		}

		took = now_ms() - start;
		check(took >= 4800 && took < 7000, "after 5 seconds");
		check(answer->result == KL_ONLINE_FAILED, "failed");
		if (answer->request == list)
			check(answer->kind == KL_ONLINE_ANSWER_ACCOUNTS && answer->account_count == 0, "a failed list is ACCOUNTS");
		if (answer->request == token)
			check(answer->kind == KL_ONLINE_ANSWER_TOKEN && answer->secret == NULL, "a failed token is TOKEN");
		if (answer->request == signing)
			check(answer->kind == KL_ONLINE_ANSWER_END, "a failed sign-in is END");
		kl_online_answer_free(answer);
	}

	/* The named secret waits 5 seconds too, then ETIMEDOUT. */
	start = now_ms();
	size = sizeof(value);
	check(kl_secret_load("a b", value, &size) == ETIMEDOUT, "load times out");
	took = now_ms() - start;
	check(took >= 4900 && took < 6500, "after 5 seconds");

	/* The list failed, so the first connection tells to list again, once. */
	start_fake();
	answer = expect(accounts, KL_ONLINE_ANSWER_CHANGED, 0, KL_ONLINE_OK, 10000, "CHANGED after a list that failed");
	kl_online_answer_free(answer);
	check(kl_online_accounts_list(accounts, 0, &again) == 0, "list again");
	answer = expect(accounts, KL_ONLINE_ANSWER_ACCOUNTS, again, KL_ONLINE_OK, 8000, "served once the daemon is there");
	kl_online_answer_free(answer);
	quiet(accounts, 300, "one CHANGED");
	kl_online_accounts_close(accounts);

	/* Without a list that failed, a first connection tells nothing. */
	stop_fake();
	accounts = open_handle();
	check(kl_online_accounts_list(accounts, 0, &cancelled) == 0, "list");
	check(kl_online_accounts_cancel(accounts, cancelled) == 0, "cancel");
	answer = expect(accounts, KL_ONLINE_ANSWER_ACCOUNTS, cancelled, KL_ONLINE_CANCELLED, 2000, "a cancelled list");
	kl_online_answer_free(answer);
	check(kl_online_accounts_token(accounts, ID_A, 1, 0, &token) == 0, "token");
	answer = expect(accounts, KL_ONLINE_ANSWER_TOKEN, token, KL_ONLINE_FAILED, 8000, "a token that failed");
	kl_online_answer_free(answer);
	start_fake();
	quiet(accounts, 9000, "no CHANGED without a list that failed");
	check(kl_online_accounts_list(accounts, 0, &again) == 0, "list");
	answer = expect(accounts, KL_ONLINE_ANSWER_ACCOUNTS, again, KL_ONLINE_OK, 8000, "served");
	kl_online_answer_free(answer);
	kl_online_accounts_close(accounts);
}

/* The accounts of a list and their filter. */
static void
test_list(void)
{
	struct kl_online_accounts *accounts;
	struct kl_online_answer *answer;
	const struct kl_online_account *account;
	uint32_t request;

	begin("list");
	start_fake();
	accounts = open_handle();
	check(kl_online_accounts_wait(accounts, 0) == ETIMEDOUT, "nothing to take");
	check(kl_online_accounts_wait(accounts, 100) == ETIMEDOUT, "nothing in 100 ms");
	notified = 0;
	check(kl_online_accounts_list(accounts, 0, &request) == 0, "list");
	answer = expect(accounts, KL_ONLINE_ANSWER_ACCOUNTS, request, KL_ONLINE_OK, 3000, "list");
	(void)pthread_mutex_lock(&test_lock);
	check(notified == 1, "notify once");
	(void)pthread_mutex_unlock(&test_lock);
	if (answer != NULL && answer->account_count == 4 && answer->accounts != NULL) {
		check(answer->services == 0x1e, "services");
		account = answer->accounts[0];
		check(strcmp(account->id, ID_A) == 0, "id");
		check(account->service == KL_ONLINE_SERVICE_MICROSOFT_WORK, "service");
		check(account->uses == 7 && account->offered == 7, "uses");
		check(account->state == KL_ONLINE_OK, "state");
		check(strcmp(account->address, "a@example.com") == 0, "address");
		check(strcmp(account->name, "Alice A") == 0, "name");
		check(account->used == 0, "used");
		account = answer->accounts[1];
		check(account->service == KL_ONLINE_SERVICE_APPLE && account->offered == 3, "a service with a password has no storage");
		check(answer->accounts[2]->state == KL_ONLINE_SIGN_IN, "sign in state");
		check(strcmp(answer->accounts[3]->name, "") == 0, "an empty name");
	} else {
		check(0, "four accounts");
	}

	kl_online_answer_free(answer);

	/* Only the accounts used for storage; a call while holding the test's lock. */
	(void)pthread_mutex_lock(&test_lock);
	check(kl_online_accounts_list(accounts, KL_ONLINE_USE_STORAGE, &request) == 0, "list storage");
	(void)pthread_mutex_unlock(&test_lock);
	answer = expect(accounts, KL_ONLINE_ANSWER_ACCOUNTS, request, KL_ONLINE_OK, 3000, "storage list");
	if (answer != NULL)
		check(answer->account_count == 2 && strcmp(answer->accounts[1]->id, ID_D) == 0, "two accounts used for storage");
	kl_online_answer_free(answer);
	kl_online_accounts_close(accounts);
}

/* Tokens, their serials and the answers that refuse one. */
static void
test_token(void)
{
	struct kl_online_accounts *accounts;
	struct kl_online_answer *answer;
	uint32_t request;
	uint64_t serial;
	uint64_t renewed;
	size_t i;

	begin("token");
	start_fake();
	accounts = open_handle();
	serial = 0;
	renewed = 0;

	check(kl_online_accounts_token(accounts, ID_A, KL_ONLINE_USE_MAIL, 0, &request) == 0, "token");
	answer = expect(accounts, KL_ONLINE_ANSWER_TOKEN, request, KL_ONLINE_OK, 3000, "token");
	if (answer != NULL) {
		check(answer->secret != NULL && strcmp(answer->secret, "tok-a") == 0 && answer->secret_length == 5, "value");
		check(answer->password == 0 && answer->user == NULL, "a token is not a password");
		check(answer->valid > 3590 && answer->valid <= 3600, "valid");
		check(answer->serial != 0, "serial");
		serial = answer->serial;
	}

	kl_online_answer_free(answer);

	/* A rejected serial that is not the current one: the current token. */
	check(kl_online_accounts_token(accounts, ID_A, KL_ONLINE_USE_MAIL, serial + 100, &request) == 0, "old serial");
	answer = expect(accounts, KL_ONLINE_ANSWER_TOKEN, request, KL_ONLINE_OK, 3000, "old serial");
	if (answer != NULL)
		check(answer->serial == serial && strcmp(answer->secret, "tok-a") == 0, "the same token");
	kl_online_answer_free(answer);

	/* The current one rejected: a new one, and the time counted from when it arrived. */
	check(kl_online_accounts_token(accounts, ID_A, KL_ONLINE_USE_CALENDAR, serial, &request) == 0, "rejected");
	check(kl_online_accounts_wait(accounts, 3000) == 0, "answer");
	pause_ms(1500);
	answer = expect(accounts, KL_ONLINE_ANSWER_TOKEN, request, KL_ONLINE_OK, 3000, "rejected");
	if (answer != NULL) {
		check(strcmp(answer->secret, "tok-a1") == 0, "a new token");
		check(answer->serial != serial, "a new serial");
		check(answer->valid <= 3599 && answer->valid > 3590, "the time waited is taken off");
		renewed = answer->serial;
	}

	kl_online_answer_free(answer);
	check(renewed != 0, "renewed");

	/* A password, with its user name. */
	check(kl_online_accounts_token(accounts, ID_B, KL_ONLINE_USE_MAIL, 0, &request) == 0, "password");
	answer = expect(accounts, KL_ONLINE_ANSWER_TOKEN, request, KL_ONLINE_OK, 3000, "password");
	if (answer != NULL) {
		check(answer->password == 1 && strcmp(answer->secret, "pw-b") == 0, "the password");
		check(answer->user != NULL && strcmp(answer->user, "b@icloud.com") == 0, "the user");
		check(answer->valid == 0, "a password has no time");
	}

	kl_online_answer_free(answer);

	/* The refusals. */
	check(kl_online_accounts_token(accounts, ID_B, KL_ONLINE_USE_STORAGE, 0, &request) == 0, "use off");
	answer = expect(accounts, KL_ONLINE_ANSWER_TOKEN, request, KL_ONLINE_USE_OFF, 3000, "use off");
	if (answer != NULL)
		check(answer->secret == NULL && answer->secret_length == 0, "no secret");
	kl_online_answer_free(answer);
	check(kl_online_accounts_token(accounts, ID_C, KL_ONLINE_USE_MAIL, 0, &request) == 0, "sign in");
	answer = expect(accounts, KL_ONLINE_ANSWER_TOKEN, request, KL_ONLINE_SIGN_IN, 3000, "sign in");
	kl_online_answer_free(answer);
	check(kl_online_accounts_token(accounts, ID_NONE, KL_ONLINE_USE_MAIL, 0, &request) == 0, "gone");
	answer = expect(accounts, KL_ONLINE_ANSWER_TOKEN, request, KL_ONLINE_GONE, 3000, "gone");
	kl_online_answer_free(answer);

	/* The longest token. */
	check(kl_online_accounts_token(accounts, ID_D, KL_ONLINE_USE_STORAGE, 0, &request) == 0, "long token");
	answer = expect(accounts, KL_ONLINE_ANSWER_TOKEN, request, KL_ONLINE_OK, 3000, "long token");
	if (answer != NULL) {
		check(answer->secret_length == 16384 && answer->secret[16384] == '\0', "16384 bytes");
		for (i = 0; i < answer->secret_length; i++) {
			if (answer->secret[i] != 'x') {
				check(0, "every byte");
				break;
			}
		}
	}

	kl_online_answer_free(answer);
	kl_online_accounts_close(accounts);
}

/* CHANGED comes once until taken, then again. */
static void
test_changed(void)
{
	struct kl_online_accounts *accounts;
	struct kl_online_answer *answer;
	uint32_t request;

	begin("changed");
	start_fake();
	accounts = open_handle();
	check(kl_online_accounts_list(accounts, 0, &request) == 0, "list");
	answer = expect(accounts, KL_ONLINE_ANSWER_ACCOUNTS, request, KL_ONLINE_OK, 3000, "list");
	kl_online_answer_free(answer);

	reload("");
	reload("");
	answer = expect(accounts, KL_ONLINE_ANSWER_CHANGED, 0, KL_ONLINE_OK, 3000, "changed");
	kl_online_answer_free(answer);
	quiet(accounts, 300, "one CHANGED for two changes not taken");
	reload("");
	answer = expect(accounts, KL_ONLINE_ANSWER_CHANGED, 0, KL_ONLINE_OK, 3000, "changed again");
	kl_online_answer_free(answer);
	kl_online_accounts_close(accounts);
}

/* Signing in, cancelling, the uses and removing. */
static void
test_manage(void)
{
	struct kl_online_accounts *accounts;
	struct kl_online_answer *answer;
	struct kl_online_sign_in sign_in;
	uint32_t request;
	uint32_t other;

	begin("manage");
	start_fake();
	accounts = open_handle();
	memset(&sign_in, 0, sizeof(sign_in));
	sign_in.size = sizeof(sign_in);
	sign_in.service = KL_ONLINE_SERVICE_GOOGLE;
	sign_in.uses = 7;
	sign_in.page = "You can close this page.";

	check(kl_online_accounts_sign_in(accounts, &sign_in, &request) == 0, "sign in");
	answer = expect(accounts, KL_ONLINE_ANSWER_OPEN, request, KL_ONLINE_OK, 3000, "open");
	if (answer != NULL) {
		check(answer->url != NULL && strcmp(answer->url, "https://localhost:1/") == 0, "url");
		check(answer->admin_url == NULL, "no admin url");
	}

	kl_online_answer_free(answer);
	answer = expect(accounts, KL_ONLINE_ANSWER_END, request, KL_ONLINE_OK, 3000, "end");
	if (answer != NULL)
		check(answer->id != NULL && strcmp(answer->id, "fedcba9876543210fedcba9876543210") == 0 && answer->detail == NULL, "id");
	kl_online_answer_free(answer);

	reload("signin 23 AADSTS123\n");
	sign_in.id = ID_A;
	check(kl_online_accounts_sign_in(accounts, &sign_in, &request) == 0, "sign in again");
	answer = expect(accounts, KL_ONLINE_ANSWER_OPEN, request, KL_ONLINE_OK, 3000, "open");
	kl_online_answer_free(answer);
	answer = expect(accounts, KL_ONLINE_ANSWER_END, request, KL_ONLINE_POLICY, 3000, "policy");
	if (answer != NULL)
		check(answer->detail != NULL && strcmp(answer->detail, "AADSTS123") == 0 && answer->id == NULL, "detail");
	kl_online_answer_free(answer);

	/* A sign-in the daemon does not finish is cancelled. */
	reload("fault silent\n");
	check(kl_online_accounts_sign_in(accounts, &sign_in, &request) == 0, "sign in");
	pause_ms(200);
	check(kl_online_accounts_cancel(accounts, request) == 0, "cancel");
	check(kl_online_accounts_cancel(accounts, request) == 0, "cancel twice");
	answer = expect(accounts, KL_ONLINE_ANSWER_END, request, KL_ONLINE_CANCELLED, 3000, "cancelled");
	kl_online_answer_free(answer);
	quiet(accounts, 300, "one end");
	reload("");

	/* The uses and removing, each with a CHANGED once listed. */
	check(kl_online_accounts_list(accounts, 0, &request) == 0, "list");
	answer = expect(accounts, KL_ONLINE_ANSWER_ACCOUNTS, request, KL_ONLINE_OK, 3000, "list");
	kl_online_answer_free(answer);
	check(kl_online_accounts_set_uses(accounts, ID_A, KL_ONLINE_USE_MAIL, &request) == 0, "set uses");
	answer = expect(accounts, KL_ONLINE_ANSWER_END, request, KL_ONLINE_OK, 3000, "set uses");
	kl_online_answer_free(answer);
	answer = expect(accounts, KL_ONLINE_ANSWER_CHANGED, 0, KL_ONLINE_OK, 3000, "changed");
	kl_online_answer_free(answer);
	check(kl_online_accounts_remove(accounts, ID_B, &other) == 0, "remove");
	answer = expect(accounts, KL_ONLINE_ANSWER_END, other, KL_ONLINE_OK, 3000, "remove");
	kl_online_answer_free(answer);
	answer = expect(accounts, KL_ONLINE_ANSWER_CHANGED, 0, KL_ONLINE_OK, 3000, "changed");
	kl_online_answer_free(answer);
	check(kl_online_accounts_remove(accounts, ID_B, &other) == 0, "remove again");
	answer = expect(accounts, KL_ONLINE_ANSWER_END, other, KL_ONLINE_GONE, 3000, "gone");
	kl_online_answer_free(answer);
	kl_online_accounts_close(accounts);
}

/* A lost connection is told once and made again. */
static void
test_lost(void)
{
	struct kl_online_accounts *accounts;
	struct kl_online_accounts *unlisted;
	struct kl_online_answer *answer;
	struct kl_online_sign_in sign_in;
	uint32_t request;
	uint32_t pending;

	begin("lost");
	start_fake();
	accounts = open_handle();
	unlisted = open_handle();
	check(kl_online_accounts_list(accounts, 0, &request) == 0, "list");
	answer = expect(accounts, KL_ONLINE_ANSWER_ACCOUNTS, request, KL_ONLINE_OK, 3000, "list");
	kl_online_answer_free(answer);
	check(kl_online_accounts_token(unlisted, ID_A, 1, 0, &request) == 0, "token");
	answer = expect(unlisted, KL_ONLINE_ANSWER_TOKEN, request, KL_ONLINE_OK, 3000, "token");
	kl_online_answer_free(answer);

	/* A request waits when the daemon goes: it is dropped. */
	reload("fault silent\n");
	answer = expect(accounts, KL_ONLINE_ANSWER_CHANGED, 0, KL_ONLINE_OK, 3000, "changed by the reload");
	kl_online_answer_free(answer);
	check(kl_online_accounts_token(accounts, ID_A, 1, 0, &pending) == 0, "pending");
	pause_ms(200);
	stop_fake();
	answer = expect(accounts, KL_ONLINE_ANSWER_LOST, 0, KL_ONLINE_OK, 3000, "lost");
	kl_online_answer_free(answer);
	answer = expect(unlisted, KL_ONLINE_ANSWER_LOST, 0, KL_ONLINE_OK, 3000, "lost, never listed");
	kl_online_answer_free(answer);
	quiet(accounts, 500, "the dropped request has no answer");

	start_fake();
	answer = expect(accounts, KL_ONLINE_ANSWER_CHANGED, 0, KL_ONLINE_OK, 10000, "connected again");
	kl_online_answer_free(answer);
	quiet(unlisted, 3000, "no CHANGED without a list");
	check(kl_online_accounts_list(accounts, 0, &request) == 0, "list again");
	answer = expect(accounts, KL_ONLINE_ANSWER_ACCOUNTS, request, KL_ONLINE_OK, 3000, "list again");
	kl_online_answer_free(answer);

	memset(&sign_in, 0, sizeof(sign_in));
	sign_in.size = sizeof(sign_in);
	sign_in.service = 1;
	sign_in.uses = 1;
	check(kl_online_accounts_sign_in(unlisted, &sign_in, &request) == 0, "served again");
	answer = expect(unlisted, KL_ONLINE_ANSWER_OPEN, request, KL_ONLINE_OK, 10000, "open");
	kl_online_answer_free(answer);
	kl_online_accounts_close(accounts);
	kl_online_accounts_close(unlisted);
}

/* A cut answer and a broken one lose the connection. */
static void
test_bad_answers(void)
{
	static const char *faults[2] = { "fault cut\n", "fault broken\n" };
	struct kl_online_accounts *accounts;
	struct kl_online_answer *answer;
	uint32_t request;
	char value[8];
	size_t size;
	int i;

	begin("bad answers");
	for (i = 0; i < 2; i++) {
		start_fake();
		accounts = open_handle();
		check(kl_online_accounts_list(accounts, 0, &request) == 0, "list");
		answer = expect(accounts, KL_ONLINE_ANSWER_ACCOUNTS, request, KL_ONLINE_OK, 3000, "list");
		kl_online_answer_free(answer);
		reload(faults[i]);
		answer = expect(accounts, KL_ONLINE_ANSWER_CHANGED, 0, KL_ONLINE_OK, 3000, "changed");
		kl_online_answer_free(answer);
		check(kl_online_accounts_token(accounts, ID_A, 1, 0, &request) == 0, "token");
		answer = expect(accounts, KL_ONLINE_ANSWER_LOST, 0, KL_ONLINE_OK, 5000, "lost");
		kl_online_answer_free(answer);
		reload("");
		answer = expect(accounts, KL_ONLINE_ANSWER_CHANGED, 0, KL_ONLINE_OK, 10000, "connected again");
		kl_online_answer_free(answer);
		check(kl_online_accounts_list(accounts, 0, &request) == 0, "list");
		answer = expect(accounts, KL_ONLINE_ANSWER_ACCOUNTS, request, KL_ONLINE_OK, 10000, "served");
		kl_online_answer_free(answer);
		kl_online_accounts_close(accounts);

		reload(faults[i]);
		size = sizeof(value);
		check(kl_secret_load("a b", value, &size) == EIO, "a bad answer to a secret is EIO");
	}
}

/* 64 requests wait at most. */
static void
test_pending(void)
{
	struct kl_online_accounts *accounts;
	struct kl_online_answer *answer;
	uint32_t requests[64];
	uint32_t request;
	int seen[64];
	int i;
	int k;

	begin("pending");
	start_fake();
	accounts = open_handle();
	check(kl_online_accounts_list(accounts, 0, &request) == 0, "list");
	answer = expect(accounts, KL_ONLINE_ANSWER_ACCOUNTS, request, KL_ONLINE_OK, 3000, "connected");
	kl_online_answer_free(answer);

	(void)kill(fake_pid, SIGSTOP);
	for (i = 0; i < 64; i++) {
		check(kl_online_accounts_token(accounts, ID_A, 1, 0, &requests[i]) == 0, "64 requests");
		seen[i] = 0;
	}

	check(kl_online_accounts_token(accounts, ID_A, 1, 0, &request) == EBUSY, "the 65th is EBUSY");
	check(kl_online_accounts_list(accounts, 0, &request) == EBUSY, "a list too");
	(void)kill(fake_pid, SIGCONT);
	for (i = 0; i < 64; i++) {
		answer = next(accounts, 5000);
		if (answer == NULL) {
			check(0, "64 answers");
			break;
		}

		for (k = 0; k < 64; k++) {
			if (requests[k] == answer->request) {
				check(!seen[k], "one answer each");
				seen[k] = 1;
			}
		}

		check(answer->kind == KL_ONLINE_ANSWER_TOKEN && answer->result == KL_ONLINE_OK, "a token");
		kl_online_answer_free(answer);
	}

	for (i = 0; i < 64; i++)
		check(seen[i], "every request answered");
	check(kl_online_accounts_list(accounts, 0, &request) == 0, "room again");
	answer = expect(accounts, KL_ONLINE_ANSWER_ACCOUNTS, request, KL_ONLINE_OK, 3000, "list");
	kl_online_answer_free(answer);
	kl_online_accounts_close(accounts);
}

/* Closing while answers arrive; nothing calls notify after it. */
static void
test_close(void)
{
	struct kl_online_accounts *accounts;
	uint32_t request;
	int i;
	int k;

	begin("close");
	start_fake();
	for (i = 0; i < 100; i++) {
		(void)pthread_mutex_lock(&test_lock);
		closed_flag = 0;
		(void)pthread_mutex_unlock(&test_lock);
		accounts = open_handle();
		for (k = 0; k < 20; k++)
			check(kl_online_accounts_token(accounts, (k & 1) != 0 ? ID_D : ID_A, (k & 1) != 0 ? 4 : 1, 0, &request) == 0, "token");
		if ((i % 3) == 1)
			pause_ms(1);
		if ((i % 3) == 2)
			(void)kl_online_accounts_wait(accounts, 100);
		kl_online_accounts_close(accounts);
		(void)pthread_mutex_lock(&test_lock);
		closed_flag = 1;
		(void)pthread_mutex_unlock(&test_lock);
		if ((i % 10) == 0)
			pause_ms(5);
	}

	(void)pthread_mutex_lock(&test_lock);
	check(late_notify == 0, "no notify after close");
	closed_flag = 0;
	(void)pthread_mutex_unlock(&test_lock);
	kl_online_accounts_close(NULL);
	kl_online_answer_free(NULL);
}

/* The named secrets and their errors. */
static void
test_secrets(void)
{
	static unsigned char big[8192];
	static unsigned char back[8192];
	static char label[640];
	char value[64];
	char name[32];
	size_t size;
	int64_t start;
	int64_t took;
	int error;
	int i;

	begin("secrets");
	start_fake();
	(void)setenv("KL_ACCOUNTD_SOCKET", socket_path, 1);

	size = sizeof(value);
	check(kl_secret_load("mail a@example.com", value, &size) == ENOENT, "nothing yet");
	check(kl_secret_erase("mail a@example.com") == ENOENT, "nothing to erase");
	check(kl_secret_save("mail a@example.com", "hunter2", 7) == 0, "save");
	size = sizeof(value);
	check(kl_secret_load("mail a@example.com", value, &size) == 0, "load");
	check(size == 7 && memcmp(value, "hunter2", 7) == 0, "the bytes");
	check(kl_secret_save("mail a@example.com", "abc", 3) == 0, "save over");
	size = 2;
	check(kl_secret_load("mail a@example.com", value, &size) == ERANGE && size == 3, "too small tells the size");
	size = 0;
	check(kl_secret_load("mail a@example.com", value, &size) == ERANGE && size == 3, "no room tells the size");
	size = 3;
	check(kl_secret_load("mail a@example.com", value, &size) == 0 && memcmp(value, "abc", 3) == 0, "exact room");
	check(kl_secret_erase("mail a@example.com") == 0, "erase");
	size = sizeof(value);
	check(kl_secret_load("mail a@example.com", value, &size) == ENOENT, "gone");

	/* The longest label and secret, with a zero byte inside. */
	for (i = 0; i < 8192; i++)
		big[i] = (unsigned char)(i * 7);
	memset(label, 'n', 639);
	label[639] = '\0';
	check(kl_secret_save(label, big, sizeof(big)) == 0, "8192 bytes");
	size = sizeof(back);
	check(kl_secret_load(label, back, &size) == 0 && size == sizeof(big) && memcmp(big, back, sizeof(big)) == 0, "the same bytes");
	check(kl_secret_erase(label) == 0, "erase");

	/* 256 secrets fill the stand-in: one more is ENOSPC. */
	error = 0;
	for (i = 0; i < 256; i++) {
		(void)snprintf(name, sizeof(name), "fill %d", i);
		error |= kl_secret_save(name, "x", 1);
	}

	check(error == 0, "256 saved");
	check(kl_secret_save("fill one more", "x", 1) == ENOSPC, "full");

	reload("secret-errno 3\n");
	check(kl_secret_save("a b", "x", 1) == EINVAL, "EINVAL from the daemon");
	reload("secret-errno 4\n");
	size = sizeof(value);
	check(kl_secret_load("a b", value, &size) == EIO, "EIO from the daemon");
	check(kl_secret_erase("a b") == EIO, "EIO from the daemon");
	reload("secret-errno 2\n");
	check(kl_secret_save("a b", "x", 1) == ENOSPC, "ENOSPC from the daemon");
	reload("secret-errno 9\n");
	check(kl_secret_save("a b", "x", 1) == EIO, "an unknown number is EIO");
	reload("");

	(void)kill(fake_pid, SIGSTOP);
	start = now_ms();
	check(kl_secret_save("a b", "x", 1) == ETIMEDOUT, "a daemon that does not answer");
	took = now_ms() - start;
	check(took >= 4900 && took < 6500, "after 5 seconds");
	(void)kill(fake_pid, SIGCONT);
}

/* What one of the four threads does: lists, tokens and secrets. */
static void *
thread_work(
	void *argument)
{
	static const char *const names[4] = { "thread 0", "thread 1", "thread 2", "thread 3" };
	struct kl_online_accounts *accounts;
	uint32_t request;
	char value[16];
	size_t size;
	int error;
	int index;
	int i;

	accounts = ((void **)argument)[0];
	index = (int)(intptr_t)((void **)argument)[1];
	for (i = 0; i < 25; i++) {
		for (;;) {
			error = kl_online_accounts_list(accounts, 0, &request);
			if (error != EBUSY)
				break;
			pause_ms(1);
		}

		if (error != 0)
			return (void *)1;
		for (;;) {
			error = kl_online_accounts_token(accounts, ID_A, 1, 0, &request);
			if (error != EBUSY)
				break;
			pause_ms(1);
		}

		if (error != 0)
			return (void *)1;
		if (kl_secret_save(names[index], &i, sizeof(i)) != 0)
			return (void *)1;
		size = sizeof(value);
		if (kl_secret_load(names[index], value, &size) != 0 || size != sizeof(i) || memcmp(value, &i, sizeof(i)) != 0)
			return (void *)1;
	}

	return NULL;
}

/* Four threads call at once while another takes the answers. */
static void
test_threads(void)
{
	struct kl_online_accounts *accounts;
	struct kl_online_answer *answer;
	pthread_t threads[4];
	void *arguments[4][2];
	void *result;
	int lists;
	int tokens;
	int i;

	begin("threads");
	start_fake();
	accounts = open_handle();
	for (i = 0; i < 4; i++) {
		arguments[i][0] = accounts;
		arguments[i][1] = (void *)(intptr_t)i;
		(void)pthread_create(&threads[i], NULL, thread_work, arguments[i]);
	}

	lists = 0;
	tokens = 0;
	while (lists + tokens < 200) {
		answer = next(accounts, 10000);
		if (answer == NULL) {
			check(0, "every request answered");
			break;
		}

		check(answer->result == KL_ONLINE_OK, "ok");
		if (answer->kind == KL_ONLINE_ANSWER_ACCOUNTS)
			lists++;
		if (answer->kind == KL_ONLINE_ANSWER_TOKEN)
			tokens++;
		kl_online_answer_free(answer);
	}

	for (i = 0; i < 4; i++) {
		result = NULL;
		(void)pthread_join(threads[i], &result);
		check(result == NULL, "the thread's calls went well");
	}

	check(lists == 100 && tokens == 100, "100 of each");
	kl_online_accounts_close(accounts);
}
