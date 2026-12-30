/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for one sign-in job of accountd's network worker
 * (userland/desktop/accountd/signin.h).
 *
 * In the job and expiry programs the test is the store: it forks
 * ac_worker_run over a socket pair, writes ACP_OP_JOB_SIGN_IN, reads
 * ACP_OP_JOB_OPEN, lets tests/accountd-browser.py sign in on the stand-in
 * service and reads ACP_OP_JOB_RESULT.  In the daemon program it is a client
 * of an accountd built with the test table: it asks for a sign-in, opens the
 * page it is given and checks the answer, the list and the user's file.
 *
 *   accountd-signin-host-test job|expiry|daemon|work|personal|google MODE-FILE
 *       STATS-FILE CA PROVIDERS NO-PROVIDERS BROWSER WORKDIR [ACCOUNTD SEED]
 *
 * work, personal and google run one sign-in of that service with the mode file
 * as it is, for a test that brings a browser and pages of its own.
 */

#include "userland/desktop/accountd/key.h"
#include "userland/desktop/accountd/protocol.h"
#include "userland/desktop/accountd/provider.h"
#include "userland/desktop/accountd/records.h"
#include "userland/desktop/accountd/vault.h"
#include "userland/desktop/accountd/worker.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <keiland/keiland_online_account.h>

/* What one job is asked for. */
struct job {
	unsigned service;
	unsigned uses;
	const char *address;	/* NULL: a new account */
	const char *claims;	/* NULL: none */
	const char *providers;	/* NULL: the usual settings */
	const char *first;	/* NULL or "--first" kinds separated by spaces */
	const char *host;	/* NULL: the redirect's own name */
};

/* What came back from one job. */
struct outcome {
	int opened;
	int has_admin;
	int closed;		/* the socket ended without a result */
	long result;
	long uses;
	long valid;
	long retry_after;
	char detail[129];
	char subject[256];
	char address[256];
	char name[129];
	char scopes[2048];
	int has_refresh;
	int has_access;
	char page[4096];
	int browser;		/* the browser's exit status, or -1 when not run */
	int worker;		/* the worker's exit status */
	long long took_ms;
};

/* A running accountd of the test and its files. */
struct daemon {
	pid_t process;
	char socket[1100];
	char directory[1100];
	char log[1100];
};

/* One account as a list names it. */
struct row {
	char id[33];
	long service;
	long uses;
	long state;
	char address[256];
	char name[129];
};

/* How one sign-in asked of the daemon ended. */
struct answer {
	int opened;
	int has_admin_on_open;
	long result;
	long retry_after;
	int has_admin;
	char detail[129];
	char id[33];
};

/* The files the test works with. */
static const char *mode_path;
static const char *stats_path;
static const char *ca_path;
static const char *providers_path;
static const char *empty_providers_path;
static const char *browser_path;
static const char *work_path;

/* The last frame read. */
static unsigned char frame_bytes[ACP_FRAME_MAX];

/* Failure count reported in exit status. */
static unsigned failures;

#define CHECK(condition)	check((condition) != 0, __LINE__, #condition)

static void check(int condition, int line, const char *text);
static long long now_ms(void);
static void write_file(const char *path, const char *text);
static int file_holds(const char *path, const char *text);
static int read_all_timeout(int descriptor, unsigned char *bytes, size_t size, int timeout_ms);
static int read_frame(int descriptor, struct acp_header *header, size_t *length, int timeout_ms);
static int find(uint16_t tag, size_t length, struct acp_item *item);
static long number_of(uint16_t tag, size_t length);
static void text_of(uint16_t tag, size_t length, char *out, size_t size);
static pid_t start_worker(const char *providers, int *store);
static void send_job(int store, const struct job *job);
static int run_browser(const char *url, const struct job *job, const char *page_path);
static void run_job(const struct job *job, struct outcome *outcome);
static void test_services(void);
static void test_uses(void);
static void test_refusals(void);
static void test_exchange(void);
static void test_browsers(void);
static void test_endings(void);
static unsigned redirect_port(const char *url);
static void test_one(const char *name);
static void test_expiry(void);
static int has_v6(void);
static int connect_daemon(const char *path);
static void start_daemon(struct daemon *daemon, const char *program, const char *name, const char *providers);
static void stop_daemon(struct daemon *daemon);
static int frame_of(int descriptor, uint32_t request, struct acp_header *header, size_t *length);
static uint32_t send_request(int descriptor, unsigned op, unsigned service, long uses, const char *id, uint64_t serial);
static void send_apple(int descriptor, uint32_t request);
static int list_rows(int descriptor, struct row *rows, long *services);
static int changed_within(int descriptor, int timeout_ms);
static int read_end(int descriptor, uint32_t request, struct answer *answer);
static int open_page(int descriptor, uint32_t request, struct answer *answer, char *url, size_t size);
static void finish_in_browser(int descriptor, uint32_t request, const char *url, struct answer *answer);
static void sign_in(int descriptor, unsigned service, long uses, const char *id, struct answer *answer);
static int token_of(int descriptor, const char *id, uint64_t serial, uint64_t *new_serial, long *result);
static int vault_account(const char *directory, const char *id, struct ac_account *account);
static int read_count(const char *path, const char *field);
static int refused_within(unsigned port, int timeout_ms);
static void set_mode(const char *text);
static void test_daemon_services(const char *program);
static void test_daemon_accounts(const char *program);
static void test_daemon_cancels(const char *program);
static void test_daemon_again(const char *program);
static void test_daemon_race(const char *program);
static void test_daemon_full(const char *program, const char *seed);

/*
 * Runs the cases of one program and reports the number of failures.
 */
int
main(
	int argc,
	char **argv)
{
	int daemon;
	int expiry;
	int one;

	/* Takes the files of the run. */
	daemon = argc == 11 && strcmp(argv[1], "daemon") == 0;
	if (argc != 9 && daemon == 0) {
		fprintf(stderr, "usage: %s job|expiry|daemon|work|personal|google MODE STATS CA PROVIDERS NO-PROVIDERS BROWSER WORKDIR [ACCOUNTD SEED]\n", argv[0]);
		return 2;
	}
	expiry = strcmp(argv[1], "expiry") == 0;
	mode_path = argv[2];
	stats_path = argv[3];
	ca_path = argv[4];
	providers_path = argv[5];
	empty_providers_path = argv[6];
	browser_path = argv[7];
	work_path = argv[8];
	one = strcmp(argv[1], "job") != 0 && expiry == 0 && daemon == 0;
	if (one == 0)
		write_file(mode_path, "{\"mode\":\"ok\"}");

	/* Runs the cases of this program. */
	if (daemon != 0) {
		test_daemon_services(argv[9]);
		test_daemon_accounts(argv[9]);
		test_daemon_cancels(argv[9]);
		test_daemon_again(argv[9]);
		test_daemon_race(argv[9]);
		test_daemon_full(argv[9], argv[10]);
	} else if (one != 0) {
		test_one(argv[1]);
	} else if (expiry != 0) {
		test_expiry();
	} else {
		test_services();
		test_uses();
		test_refusals();
		test_exchange();
		test_browsers();
		test_endings();
	}

	/* Reports failed checks in the exit status. */
	if (failures != 0U) {
		printf("signin %s: %u failures\n", argv[1], failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("signin %s: 0 failures\n", argv[1]);
	return 0;
}

/* Records a failed condition. */
static void
check(
	int condition,
	int line,
	const char *text)
{
	/* Counts and prints a failed check. */
	if (condition == 0) {
		printf("line %d: %s\n", line, text);
		(void)fflush(stdout);
		failures++;
	}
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

/* Reports whether a small file holds text. */
static int
file_holds(
	const char *path,
	const char *text)
{
	static char buffer[65536];
	const char *found;
	FILE *file;
	size_t got;

	/* Reads the whole file. */
	file = fopen(path, "r");
	if (file == NULL)
		return 0;
	got = fread(buffer, 1U, sizeof(buffer) - 1U, file);
	(void)fclose(file);
	buffer[got] = '\0';

	/* Looks for the text. */
	found = strstr(buffer, text);
	if (found == NULL)
		return 0;

	/* Succeeded: the text is there. */
	return 1;
}

/* Reads exactly size bytes, waiting at most timeout_ms for each part. */
static int
read_all_timeout(
	int descriptor,
	unsigned char *bytes,
	size_t size,
	int timeout_ms)
{
	struct pollfd entry;
	size_t done;
	ssize_t got;
	int ready;

	/* Reads until the count is there. */
	done = 0U;
	while (done < size) {
		entry.fd = descriptor;
		entry.events = POLLIN;
		entry.revents = 0;
		ready = poll(&entry, 1U, timeout_ms);
		if (ready <= 0)
			return -1;
		got = read(descriptor, bytes + done, size - done);
		if (got <= 0)
			return -1;
		done += (size_t)got;
	}

	/* Succeeded: all read. */
	return 0;
}

/* Reads one frame from the worker; -1 when none comes. */
static int
read_frame(
	int descriptor,
	struct acp_header *header,
	size_t *length,
	int timeout_ms)
{
	int status;

	/* The header, then the items. */
	status = read_all_timeout(descriptor, frame_bytes, ACP_HEADER_SIZE, timeout_ms);
	if (status != 0)
		return -1;
	status = acp_header_read(frame_bytes, header);
	if (status != 0)
		return -1;
	*length = header->length - ACP_HEADER_SIZE;
	status = read_all_timeout(descriptor, frame_bytes + ACP_HEADER_SIZE, *length, timeout_ms);
	if (status != 0)
		return -1;
	status = acp_check(header->op, frame_bytes + ACP_HEADER_SIZE, *length);
	CHECK(status == 0);

	/* Succeeded: one frame read. */
	return 0;
}

/* Finds an item of the last frame: 1 found, 0 absent. */
static int
find(
	uint16_t tag,
	size_t length,
	struct acp_item *item)
{
	struct acp_reader reader;
	int found;

	/* Walks the items. */
	acp_read(&reader, frame_bytes + ACP_HEADER_SIZE, length);
	for (;;) {
		found = acp_next(&reader, item);
		if (found != 1)
			return 0;
		if (item->tag == tag)
			return 1;
	}
}

/* Returns a number item of the last frame, or -1 when absent. */
static long
number_of(
	uint16_t tag,
	size_t length)
{
	struct acp_item item;
	uint32_t value;
	int found;
	int error;

	/* Reads the item when it is there. */
	found = find(tag, length, &item);
	if (found == 0)
		return -1;
	error = acp_u32(&item, &value);
	if (error != 0)
		return -1;
	return (long)value;
}

/* Copies a text item of the last frame, or empties out. */
static void
text_of(
	uint16_t tag,
	size_t length,
	char *out,
	size_t size)
{
	struct acp_item item;
	int found;

	/* Reads the item when it is there. */
	out[0] = '\0';
	found = find(tag, length, &item);
	if (found != 0)
		(void)acp_text(&item, out, size);
}

/* Forks the worker the way the store's parent does. */
static pid_t
start_worker(
	const char *providers,
	int *store)
{
	int descriptors[2];
	pid_t child;
	int status;

	/* A socket pair between the test and the worker. */
	status = socketpair(AF_UNIX, SOCK_STREAM, 0, descriptors);
	CHECK(status == 0);
	(void)fflush(stdout);
	child = fork();
	CHECK(child >= 0);
	if (child == 0) {
		(void)close(descriptors[0]);
		ac_providers_set_path(providers);
		status = ac_worker_run(descriptors[1]);
		(void)fflush(stdout);
		_exit(status);
	}
	(void)close(descriptors[1]);
	*store = descriptors[0];

	/* Succeeded: the worker waits for its job. */
	return child;
}

/* Writes the job frame. */
static void
send_job(
	int store,
	const struct job *job)
{
	static unsigned char bytes[ACP_FRAME_MAX];
	struct acp_writer writer;
	size_t length;
	ssize_t sent;

	/* Encodes the job as the store does. */
	acp_begin(&writer, bytes, sizeof(bytes), ACP_OP_JOB_SIGN_IN, 7U);
	acp_put_u32(&writer, ACP_TAG_SERVICE, job->service);
	acp_put_u32(&writer, ACP_TAG_USES, job->uses);
	acp_put_text(&writer, ACP_TAG_PAGE, "Done.");
	if (job->address != NULL)
		acp_put_text(&writer, ACP_TAG_ADDRESS, job->address);
	if (job->claims != NULL)
		acp_put_text(&writer, ACP_TAG_CLAIMS, job->claims);
	length = acp_end(&writer);
	CHECK(length != 0U);
	sent = send(store, bytes, length, MSG_NOSIGNAL);
	CHECK(sent == (ssize_t)length);
}

/* Runs the stand-in browser on url and returns its exit status. */
static int
run_browser(
	const char *url,
	const struct job *job,
	const char *page_path)
{
	const char *arguments[32];
	char url_path[1024];
	static char kinds[256];
	char *kind;
	unsigned count;
	pid_t child;
	int status;

	/* The URL goes in a file, never on a command line. */
	(void)snprintf(url_path, sizeof(url_path), "%s/url", work_path);
	write_file(url_path, url);

	/* The browser's arguments. */
	count = 0U;
	arguments[count++] = "/usr/bin/python3";
	arguments[count++] = "-I";
	arguments[count++] = browser_path;
	arguments[count++] = "--ca";
	arguments[count++] = ca_path;
	arguments[count++] = "--url-file";
	arguments[count++] = url_path;
	arguments[count++] = "--page";
	arguments[count++] = page_path;
	if (job->host != NULL) {
		arguments[count++] = "--host";
		arguments[count++] = job->host;
	}
	kinds[0] = '\0';
	if (job->first != NULL)
		(void)snprintf(kinds, sizeof(kinds), "%s", job->first);
	for (kind = strtok(kinds, " "); kind != NULL; kind = strtok(NULL, " ")) {
		arguments[count++] = "--first";
		arguments[count++] = kind;
	}
	arguments[count] = NULL;

	/* Runs it and waits. */
	(void)fflush(stdout);
	child = fork();
	CHECK(child >= 0);
	if (child == 0) {
		(void)execv("/usr/bin/python3", (char *const *)arguments);
		_exit(127);
	}
	status = 0;
	(void)waitpid(child, &status, 0);
	CHECK(WIFEXITED(status));

	/* Reports how the browser ended. */
	return WEXITSTATUS(status);
}

/* Runs one sign-in job with the browser and collects what came back. */
static void
run_job(
	const struct job *job,
	struct outcome *outcome)
{
	static char url[ACP_URL_MAX + 1U];
	struct acp_header header;
	const char *providers;
	char page_path[1024];
	size_t length;
	FILE *file;
	size_t got;
	pid_t worker;
	long long began;
	int store;
	int status;

	/* Starts the worker and gives it the job. */
	memset(outcome, 0, sizeof(*outcome));
	outcome->result = -1;
	outcome->uses = -1;
	outcome->valid = -1;
	outcome->retry_after = -1;
	outcome->browser = -1;
	providers = job->providers;
	if (providers == NULL)
		providers = providers_path;
	began = now_ms();
	worker = start_worker(providers, &store);
	send_job(store, job);

	/* The page comes first, unless the job ends at once. */
	status = read_frame(store, &header, &length, 20000);
	CHECK(status == 0);
	(void)snprintf(page_path, sizeof(page_path), "%s/page", work_path);
	write_file(page_path, "");
	if (status == 0 && header.op == ACP_OP_JOB_OPEN) {
		outcome->opened = 1;
		text_of(ACP_TAG_URL, length, url, sizeof(url));
		CHECK(url[0] != '\0');
		outcome->has_admin = find(ACP_TAG_ADMIN_URL, length, &(struct acp_item){ 0 });
		outcome->browser = run_browser(url, job, page_path);
		status = read_frame(store, &header, &length, 20000);
		CHECK(status == 0);
	}

	/* The result. */
	if (status == 0) {
		CHECK(header.op == ACP_OP_JOB_RESULT);
		CHECK(header.request == 7U);
		outcome->result = number_of(ACP_TAG_RESULT, length);
		outcome->uses = number_of(ACP_TAG_USES, length);
		outcome->valid = number_of(ACP_TAG_VALID, length);
		outcome->retry_after = number_of(ACP_TAG_RETRY_AFTER, length);
		text_of(ACP_TAG_DETAIL, length, outcome->detail, sizeof(outcome->detail));
		text_of(ACP_TAG_SUBJECT, length, outcome->subject, sizeof(outcome->subject));
		text_of(ACP_TAG_ADDRESS, length, outcome->address, sizeof(outcome->address));
		text_of(ACP_TAG_NAME, length, outcome->name, sizeof(outcome->name));
		text_of(ACP_TAG_SCOPES, length, outcome->scopes, sizeof(outcome->scopes));
		outcome->has_refresh = find(ACP_TAG_REFRESH, length, &(struct acp_item){ 0 });
		outcome->has_access = find(ACP_TAG_SECRET, length, &(struct acp_item){ 0 });
		if (find(ACP_TAG_ADMIN_URL, length, &(struct acp_item){ 0 }) != 0)
			outcome->has_admin |= 2;
	}
	outcome->took_ms = now_ms() - began;
	(void)close(store);
	status = 0;
	(void)waitpid(worker, &status, 0);
	CHECK(WIFEXITED(status));
	outcome->worker = WEXITSTATUS(status);

	/* The page the browser was shown. */
	file = fopen(page_path, "r");
	if (file != NULL) {
		got = fread(outcome->page, 1U, sizeof(outcome->page) - 1U, file);
		outcome->page[got] = '\0';
		(void)fclose(file);
	}
}

/* Signs in to each of the three services. */
static void
test_services(void)
{
	static struct outcome outcome;
	struct job job;
	int held;

	/* A work account, which also has the administrator's page. */
	write_file(mode_path, "{\"mode\":\"ok\"}");
	memset(&job, 0, sizeof(job));
	job.service = KL_ONLINE_SERVICE_MICROSOFT_WORK;
	job.uses = KL_ONLINE_USE_MAIL;
	run_job(&job, &outcome);
	CHECK(outcome.opened == 1);
	CHECK(outcome.has_admin == 1);
	CHECK(outcome.browser == 0);
	CHECK(outcome.result == KL_ONLINE_OK);
	CHECK(outcome.has_access == 1);
	CHECK(outcome.has_refresh == 1);
	CHECK(outcome.valid == 3599);
	CHECK(outcome.uses == (long)KL_ONLINE_USE_MAIL);
	CHECK(strcmp(outcome.subject, "72f988bf-86f1-41af-91ab-2d7cd011db47.0a1b2c3d-0000-4000-8000-000000000001") == 0);
	CHECK(strcmp(outcome.address, "adele.vance@contoso.example") == 0);
	CHECK(strcmp(outcome.name, "Adele Vance") == 0);
	CHECK(strstr(outcome.scopes, "Mail.ReadWrite") != NULL);
	CHECK(strstr(outcome.page, "<p>Done.</p>") != NULL);
	CHECK(outcome.worker == 0);

	/* A personal account. */
	job.service = KL_ONLINE_SERVICE_MICROSOFT_PERSONAL;
	run_job(&job, &outcome);
	CHECK(outcome.has_admin == 0);
	CHECK(outcome.result == KL_ONLINE_OK);
	CHECK(strcmp(outcome.address, "taro@outlook.example") == 0);
	CHECK(outcome.worker == 0);

	/* A Google account. */
	job.service = KL_ONLINE_SERVICE_GOOGLE;
	run_job(&job, &outcome);
	CHECK(outcome.has_admin == 0);
	CHECK(outcome.result == KL_ONLINE_OK);
	CHECK(strcmp(outcome.subject, "110169484474386276334") == 0);
	CHECK(strcmp(outcome.address, "hanako@example.com") == 0);
	CHECK(outcome.worker == 0);

	/* An account signed in again names itself and sends claims back. */
	job.service = KL_ONLINE_SERVICE_MICROSOFT_WORK;
	job.address = "a@b.example";
	job.claims = "{\"a\":1}";
	run_job(&job, &outcome);
	CHECK(outcome.result == KL_ONLINE_OK);
	held = file_holds(stats_path, "\"login_hint\": \"a@b.example\"");
	CHECK(held);
	held = file_holds(stats_path, "\"prompt\"");
	CHECK(held == 0);
	held = file_holds(stats_path, "\"claims\"");
	CHECK(held);
}

/* Checks which uses are granted. */
static void
test_uses(void)
{
	static struct outcome outcome;
	struct job job;

	/* Three uses asked, the calendar not granted. */
	write_file(mode_path, "{\"mode\":\"ok\",\"granted_scope\":\"openid https://graph.microsoft.com/Mail.ReadWrite https://graph.microsoft.com/Mail.Send Files.ReadWrite\"}");
	memset(&job, 0, sizeof(job));
	job.service = KL_ONLINE_SERVICE_MICROSOFT_WORK;
	job.uses = KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR | KL_ONLINE_USE_STORAGE;
	run_job(&job, &outcome);
	CHECK(outcome.result == KL_ONLINE_OK);
	CHECK(outcome.uses == (long)(KL_ONLINE_USE_MAIL | KL_ONLINE_USE_STORAGE));

	/* None of the uses granted. */
	write_file(mode_path, "{\"mode\":\"ok\",\"granted_scope\":\"openid profile\"}");
	run_job(&job, &outcome);
	CHECK(outcome.result == KL_ONLINE_DECLINED);
	CHECK(outcome.has_access == 0);
	CHECK(outcome.has_refresh == 0);

	/* A reply without a scope grants what was asked. */
	write_file(mode_path, "{\"mode\":\"ok\",\"granted_scope\":null}");
	run_job(&job, &outcome);
	CHECK(outcome.result == KL_ONLINE_OK);
	CHECK(outcome.uses == 7);
	CHECK(strstr(outcome.scopes, "Files.ReadWrite") != NULL);

	/* A sign-in for no use at all. */
	write_file(mode_path, "{\"mode\":\"ok\"}");
	job.uses = 0U;
	run_job(&job, &outcome);
	CHECK(outcome.result == KL_ONLINE_OK);
	CHECK(outcome.uses == 0);
}

/* Checks the refusals said on the service's page. */
static void
test_refusals(void)
{
	static struct outcome outcome;
	struct job job;

	/* The user declines. */
	write_file(mode_path, "{\"mode\":\"ok\",\"authorize\":{\"error\":\"access_denied\"}}");
	memset(&job, 0, sizeof(job));
	job.service = KL_ONLINE_SERVICE_MICROSOFT_WORK;
	job.uses = KL_ONLINE_USE_MAIL;
	run_job(&job, &outcome);
	CHECK(outcome.result == KL_ONLINE_DECLINED);
	CHECK(strcmp(outcome.detail, "access_denied") == 0);
	CHECK(outcome.has_admin == 1);
	CHECK(outcome.worker == 0);

	/* An administrator has to approve: the work account gets the page. */
	write_file(mode_path, "{\"mode\":\"ok\",\"authorize\":{\"error\":\"access_denied\",\"description\":\"AADSTS65001: SENSITIVE_DESC_DO_NOT_LOG\\r\\nTrace ID: 0\"}}");
	run_job(&job, &outcome);
	CHECK(outcome.result == KL_ONLINE_ADMIN);
	CHECK(strcmp(outcome.detail, "AADSTS65001") == 0);
	CHECK(outcome.has_admin == 3);

	/* The personal account has no such page. */
	job.service = KL_ONLINE_SERVICE_MICROSOFT_PERSONAL;
	run_job(&job, &outcome);
	CHECK(outcome.result == KL_ONLINE_ADMIN);
	CHECK(outcome.has_admin == 0);

	/* The organization's policy, and the server's trouble. */
	job.service = KL_ONLINE_SERVICE_MICROSOFT_WORK;
	write_file(mode_path, "{\"mode\":\"ok\",\"authorize\":{\"error\":\"access_denied\",\"description\":\"AADSTS53003: SENSITIVE_DESC_DO_NOT_LOG\"}}");
	run_job(&job, &outcome);
	CHECK(outcome.result == KL_ONLINE_POLICY);
	write_file(mode_path, "{\"mode\":\"ok\",\"authorize\":{\"error\":\"server_error\"}}");
	run_job(&job, &outcome);
	CHECK(outcome.result == KL_ONLINE_SERVER);
	CHECK(outcome.retry_after == 60);
}

/* Checks what goes wrong after the page: the exchange and the identity. */
static void
test_exchange(void)
{
	static struct outcome outcome;
	struct job job;
	int known;

	memset(&job, 0, sizeof(job));
	job.service = KL_ONLINE_SERVICE_MICROSOFT_WORK;
	job.uses = KL_ONLINE_USE_MAIL;

	/* The token endpoint is busy or drops. */
	write_file(mode_path, "{\"mode\":\"503\"}");
	run_job(&job, &outcome);
	CHECK(outcome.result == KL_ONLINE_SERVER);
	write_file(mode_path, "{\"mode\":\"drop\"}");
	run_job(&job, &outcome);
	known = 0;
	if (outcome.result == KL_ONLINE_OFFLINE || outcome.result == KL_ONLINE_SERVER)
		known = 1;
	CHECK(known);

	/* A token of another audience or another sign-in, and no refresh token. */
	write_file(mode_path, "{\"mode\":\"ok\",\"id_claims\":{\"aud\":\"other\"}}");
	run_job(&job, &outcome);
	CHECK(outcome.result == KL_ONLINE_FAILED);
	CHECK(outcome.has_access == 0);
	write_file(mode_path, "{\"mode\":\"ok\",\"id_claims\":{\"nonce\":\"other\"}}");
	run_job(&job, &outcome);
	CHECK(outcome.result == KL_ONLINE_FAILED);
	write_file(mode_path, "{\"mode\":\"ok\",\"omit\":[\"refresh_token\"]}");
	run_job(&job, &outcome);
	CHECK(outcome.result == KL_ONLINE_FAILED);

	/* A failing /me does not fail the sign-in. */
	write_file(mode_path, "{\"mode\":\"ok\",\"me\":\"fail\"}");
	run_job(&job, &outcome);
	CHECK(outcome.result == KL_ONLINE_OK);
	CHECK(strcmp(outcome.address, "adele@contoso.example") == 0);
}

/* Reports whether this host has an IPv6 loopback address. */
static int
has_v6(void)
{
	struct sockaddr_in6 address;
	int probe;
	int bound;

	/* Tries to bind it. */
	probe = socket(AF_INET6, SOCK_STREAM, 0);
	if (probe < 0)
		return 0;
	memset(&address, 0, sizeof(address));
	address.sin6_family = AF_INET6;
	address.sin6_addr = in6addr_loopback;
	bound = bind(probe, (struct sockaddr *)&address, sizeof(address));
	(void)close(probe);
	if (bound != 0)
		return 0;

	/* Succeeded: it has one. */
	return 1;
}

/* Checks a browser that meets noise, and both loopback addresses. */
static void
test_browsers(void)
{
	static struct outcome outcome;
	struct job job;
	int present;

	/* Wrong and silent connections before the right one. */
	write_file(mode_path, "{\"mode\":\"ok\"}");
	memset(&job, 0, sizeof(job));
	job.service = KL_ONLINE_SERVICE_MICROSOFT_WORK;
	job.uses = KL_ONLINE_USE_MAIL;
	job.first = "wrong-state wrong-path post favicon silent8";
	run_job(&job, &outcome);
	CHECK(outcome.browser == 0);
	CHECK(outcome.result == KL_ONLINE_OK);

	/* Each name of the loopback address. */
	job.first = NULL;
	job.host = "127.0.0.1";
	run_job(&job, &outcome);
	CHECK(outcome.result == KL_ONLINE_OK);
	present = has_v6();
	if (present != 0) {
		job.host = "::1";
		run_job(&job, &outcome);
		CHECK(outcome.result == KL_ONLINE_OK);
	}
}

/* Returns the port named in the redirect address of a page's URL, or 0. */
static unsigned
redirect_port(
	const char *url)
{
	const char *found;
	unsigned port;

	/* The port follows "localhost%3A". */
	found = strstr(url, "redirect_uri=http%3A%2F%2Flocalhost%3A");
	if (found == NULL)
		return 0U;
	port = (unsigned)atoi(found + strlen("redirect_uri=http%3A%2F%2Flocalhost%3A"));

	/* Succeeded: the port. */
	return port;
}

/* Checks a cancelled job, a system with no client identifier and a service not in the table. */
static void
test_endings(void)
{
	static struct outcome outcome;
	static char url[ACP_URL_MAX + 1U];
	struct acp_header header;
	struct sockaddr_in address;
	struct job job;
	size_t length;
	pid_t worker;
	long long began;
	unsigned port;
	int descriptor;
	int connected;
	int status;
	int store;

	/* The store closes the job after the page is out. */
	write_file(mode_path, "{\"mode\":\"ok\"}");
	memset(&job, 0, sizeof(job));
	job.service = KL_ONLINE_SERVICE_MICROSOFT_WORK;
	job.uses = KL_ONLINE_USE_MAIL;
	worker = start_worker(providers_path, &store);
	send_job(store, &job);
	status = read_frame(store, &header, &length, 20000);
	CHECK(status == 0);
	CHECK(header.op == ACP_OP_JOB_OPEN);
	text_of(ACP_TAG_URL, length, url, sizeof(url));
	port = redirect_port(url);
	CHECK(port != 0U);
	began = now_ms();
	(void)close(store);
	status = 0;
	(void)waitpid(worker, &status, 0);
	CHECK(now_ms() - began < 2000);
	CHECK(WIFEXITED(status));
	descriptor = socket(AF_INET, SOCK_STREAM, 0);
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_port = htons((uint16_t)port);
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	connected = connect(descriptor, (struct sockaddr *)&address, sizeof(address));
	CHECK(connected != 0);
	(void)close(descriptor);

	/* No client identifier: no page. */
	job.providers = empty_providers_path;
	run_job(&job, &outcome);
	CHECK(outcome.opened == 0);
	CHECK(outcome.result == KL_ONLINE_NOT_SET_UP);
	CHECK(outcome.worker == 0);

	/* A service with no page. */
	job.providers = NULL;
	job.service = KL_ONLINE_SERVICE_APPLE;
	run_job(&job, &outcome);
	CHECK(outcome.opened == 0);
	CHECK(outcome.result == KL_ONLINE_FAILED);
}

/* Signs in once to the service of the name, with the pages the mode file asks for. */
static void
test_one(
	const char *name)
{
	static struct outcome outcome;
	struct job job;

	/* The service, for mail. */
	memset(&job, 0, sizeof(job));
	job.service = KL_ONLINE_SERVICE_MICROSOFT_WORK;
	if (strcmp(name, "personal") == 0)
		job.service = KL_ONLINE_SERVICE_MICROSOFT_PERSONAL;
	else if (strcmp(name, "google") == 0)
		job.service = KL_ONLINE_SERVICE_GOOGLE;
	job.uses = KL_ONLINE_USE_MAIL;
	run_job(&job, &outcome);

	/* The browser came back, and the account can be kept. */
	CHECK(outcome.opened == 1);
	CHECK(outcome.browser == 0);
	CHECK(outcome.result == KL_ONLINE_OK);
	CHECK(outcome.has_refresh != 0);
	CHECK(outcome.address[0] != '\0');
	CHECK(outcome.worker == 0);
}

/* Checks the wait nobody finishes, in the program built with a short one. */
static void
test_expiry(void)
{
	static struct outcome outcome;
	struct job job;

	/* The page shows and nobody comes back. */
	write_file(mode_path, "{\"mode\":\"ok\",\"authorize\":\"silent\"}");
	memset(&job, 0, sizeof(job));
	job.service = KL_ONLINE_SERVICE_MICROSOFT_WORK;
	job.uses = KL_ONLINE_USE_MAIL;
	run_job(&job, &outcome);
	CHECK(outcome.opened == 1);
	CHECK(outcome.browser == 3);
	CHECK(outcome.result == KL_ONLINE_EXPIRED);
	CHECK(outcome.took_ms >= 1000 && outcome.took_ms <= 5000);
	CHECK(outcome.worker == 0);
}

/* Writes what the stand-in service does next. */
static void
set_mode(
	const char *text)
{
	/* The whole file is replaced, so the service reads one setting. */
	write_file(mode_path, text);
}

/* Connects to a daemon's socket, or returns -1. */
static int
connect_daemon(
	const char *path)
{
	struct sockaddr_un address;
	int descriptor;
	int status;

	/* A Unix socket at the path. */
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	(void)snprintf(address.sun_path, sizeof(address.sun_path), "%s", path);
	descriptor = socket(AF_UNIX, SOCK_STREAM, 0);
	if (descriptor < 0)
		return -1;
	status = connect(descriptor, (struct sockaddr *)&address, sizeof(address));
	if (status != 0) {
		(void)close(descriptor);
		return -1;
	}

	/* Succeeded: connected. */
	return descriptor;
}

/* Starts an accountd on a directory of its own and waits for its socket. */
static void
start_daemon(
	struct daemon *daemon,
	const char *program,
	const char *name,
	const char *providers)
{
	char base[1024];
	int descriptor;
	int output;
	int tries;
	int status;

	/* The daemon's files. */
	(void)snprintf(base, sizeof(base), "%s/%s", work_path, name);
	status = mkdir(base, 0700);
	CHECK(status == 0 || errno == EEXIST);
	(void)snprintf(daemon->directory, sizeof(daemon->directory), "%s/db", base);
	(void)snprintf(daemon->socket, sizeof(daemon->socket), "%s/sock", base);
	(void)snprintf(daemon->log, sizeof(daemon->log), "%s/daemon.log", base);

	/* The daemon, with its errors in its log. */
	(void)fflush(stdout);
	daemon->process = fork();
	CHECK(daemon->process >= 0);
	if (daemon->process == 0) {
		output = open(daemon->log, O_WRONLY | O_CREAT | O_APPEND, 0600);
		if (output >= 0) {
			(void)dup2(output, 1);
			(void)dup2(output, 2);
			(void)close(output);
		}
		(void)execl(program, program, "-d", "-s", daemon->socket, "-D", daemon->directory, "-P", providers, (char *)NULL);
		_exit(127);
	}

	/* Waits for the socket. */
	for (tries = 0; tries < 1000; tries++) {
		descriptor = connect_daemon(daemon->socket);
		if (descriptor >= 0) {
			(void)close(descriptor);
			return;
		}
		(void)usleep(10000);
	}
	CHECK(tries < 1000);
}

/* Stops a daemon and checks that it ended well. */
static void
stop_daemon(
	struct daemon *daemon)
{
	int status;

	/* Asks it to end and waits. */
	(void)kill(daemon->process, SIGTERM);
	status = 0;
	(void)waitpid(daemon->process, &status, 0);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

/* Reads the next frame that answers request, passing over CHANGED. */
static int
frame_of(
	int descriptor,
	uint32_t request,
	struct acp_header *header,
	size_t *length)
{
	int status;

	/* Takes frames until one of the request. */
	for (;;) {
		status = read_frame(descriptor, header, length, 20000);
		if (status != 0)
			return -1;
		if (header->op == ACP_OP_CHANGED)
			continue;
		CHECK(header->request == request);

		/* Succeeded: the answer. */
		return 0;
	}
}

/* Sends one request and returns its number; a negative uses and a zero serial leave the item out. */
static uint32_t
send_request(
	int descriptor,
	unsigned op,
	unsigned service,
	long uses,
	const char *id,
	uint64_t serial)
{
	static unsigned char bytes[1024];
	static uint32_t request = 100U;
	struct acp_writer writer;
	size_t length;
	ssize_t sent;

	/* The request's items. */
	request++;
	acp_begin(&writer, bytes, sizeof(bytes), op, request);
	if (service != 0U)
		acp_put_u32(&writer, ACP_TAG_SERVICE, service);
	if (uses >= 0)
		acp_put_u32(&writer, ACP_TAG_USES, (uint32_t)uses);
	if (id != NULL)
		acp_put_text(&writer, ACP_TAG_ID, id);
	if (serial != 0U)
		acp_put_u64(&writer, ACP_TAG_SERIAL, serial);
	if (op == ACP_OP_SIGN_IN)
		acp_put_text(&writer, ACP_TAG_PAGE, "Done.");
	length = acp_end(&writer);
	CHECK(length != 0U);
	sent = send(descriptor, bytes, length, MSG_NOSIGNAL);
	CHECK(sent == (ssize_t)length);

	/* Succeeded: the number it was sent under. */
	return request;
}

/* Sends an Apple sign-in with made-up credentials under a number of its own. */
static void
send_apple(
	int descriptor,
	uint32_t request)
{
	unsigned char bytes[256];
	struct acp_writer writer;
	size_t length;
	ssize_t sent;

	/* The password sign-in's items. */
	acp_begin(&writer, bytes, sizeof(bytes), ACP_OP_SIGN_IN, request);
	acp_put_u32(&writer, ACP_TAG_SERVICE, KL_ONLINE_SERVICE_APPLE);
	acp_put_u32(&writer, ACP_TAG_USES, KL_ONLINE_USE_MAIL);
	acp_put_text(&writer, ACP_TAG_ADDRESS, "worker@example.com");
	acp_put_bytes(&writer, ACP_TAG_SECRET, "test-app-pass", 13U);
	length = acp_end(&writer);
	CHECK(length != 0U);
	sent = send(descriptor, bytes, length, MSG_NOSIGNAL);
	CHECK(sent == (ssize_t)length);
}

/* Lists the accounts: the number of them, and the services that can be added. */
static int
list_rows(
	int descriptor,
	struct row *rows,
	long *services)
{
	struct acp_header header;
	struct acp_reader reader;
	struct acp_reader inner;
	struct acp_item item;
	struct acp_item part;
	struct row *row;
	uint32_t request;
	uint32_t number;
	size_t length;
	int count;
	int status;

	/* The list and its services. */
	request = send_request(descriptor, ACP_OP_LIST, 0U, -1, NULL, 0U);
	status = frame_of(descriptor, request, &header, &length);
	CHECK(status == 0);
	CHECK(header.op == ACP_OP_ACCOUNTS);
	if (services != NULL)
		*services = number_of(ACP_TAG_SERVICES, length);

	/* Each account is a nest of its own items. */
	count = 0;
	acp_read(&reader, frame_bytes + ACP_HEADER_SIZE, length);
	for (;;) {
		status = acp_next(&reader, &item);
		if (status != 1)
			break;
		if (item.tag != ACP_TAG_ACCOUNT)
			continue;
		row = &rows[count];
		memset(row, 0, sizeof(*row));
		acp_read(&inner, item.data, item.length);
		for (;;) {
			status = acp_next(&inner, &part);
			if (status != 1)
				break;
			if (part.tag == ACP_TAG_ID)
				(void)acp_text(&part, row->id, sizeof(row->id));
			else if (part.tag == ACP_TAG_ADDRESS)
				(void)acp_text(&part, row->address, sizeof(row->address));
			else if (part.tag == ACP_TAG_NAME)
				(void)acp_text(&part, row->name, sizeof(row->name));
			else if (part.tag == ACP_TAG_SERVICE && acp_u32(&part, &number) == 0)
				row->service = number;
			else if (part.tag == ACP_TAG_USES && acp_u32(&part, &number) == 0)
				row->uses = number;
			else if (part.tag == ACP_TAG_STATE && acp_u32(&part, &number) == 0)
				row->state = number;
		}
		count++;
	}

	/* Succeeded: the accounts listed. */
	return count;
}

/* Tells whether a CHANGED comes within the time. */
static int
changed_within(
	int descriptor,
	int timeout_ms)
{
	struct acp_header header;
	size_t length;
	int status;

	/* Only a CHANGED may come to a client that asked for nothing. */
	status = read_frame(descriptor, &header, &length, timeout_ms);
	if (status != 0)
		return 0;
	CHECK(header.op == ACP_OP_CHANGED);

	/* Succeeded: one came. */
	return 1;
}

/* Reads the END of a sign-in. */
static int
read_end(
	int descriptor,
	uint32_t request,
	struct answer *answer)
{
	struct acp_header header;
	size_t length;
	int status;

	/* The END and what it carries. */
	status = frame_of(descriptor, request, &header, &length);
	CHECK(status == 0);
	if (status != 0)
		return -1;
	CHECK(header.op == ACP_OP_END);
	answer->result = number_of(ACP_TAG_RESULT, length);
	answer->retry_after = number_of(ACP_TAG_RETRY_AFTER, length);
	answer->has_admin = find(ACP_TAG_ADMIN_URL, length, &(struct acp_item){ 0 });
	text_of(ACP_TAG_DETAIL, length, answer->detail, sizeof(answer->detail));
	text_of(ACP_TAG_ID, length, answer->id, sizeof(answer->id));

	/* Succeeded: ended. */
	return 0;
}

/* Reads the OPEN of a sign-in into url; 0 when the sign-in ended at once instead. */
static int
open_page(
	int descriptor,
	uint32_t request,
	struct answer *answer,
	char *url,
	size_t size)
{
	struct acp_header header;
	size_t length;
	int status;

	/* The first answer is the page, or the END. */
	memset(answer, 0, sizeof(*answer));
	answer->result = -1;
	url[0] = '\0';
	status = frame_of(descriptor, request, &header, &length);
	CHECK(status == 0);
	if (status != 0)
		return 0;
	if (header.op == ACP_OP_END) {
		answer->result = number_of(ACP_TAG_RESULT, length);
		answer->retry_after = number_of(ACP_TAG_RETRY_AFTER, length);
		return 0;
	}
	CHECK(header.op == ACP_OP_OPEN);
	text_of(ACP_TAG_URL, length, url, size);
	CHECK(url[0] != '\0');
	answer->opened = 1;
	answer->has_admin_on_open = find(ACP_TAG_ADMIN_URL, length, &(struct acp_item){ 0 });

	/* Succeeded: there is a page. */
	return 1;
}

/* Signs in on the page with the browser and reads the END. */
static void
finish_in_browser(
	int descriptor,
	uint32_t request,
	const char *url,
	struct answer *answer)
{
	struct job none;
	char page_path[1024];

	/* The browser follows the service back to the daemon's worker. */
	memset(&none, 0, sizeof(none));
	(void)snprintf(page_path, sizeof(page_path), "%s/page", work_path);
	(void)run_browser(url, &none, page_path);
	(void)read_end(descriptor, request, answer);
}

/* Asks for a sign-in and carries it out to its end. */
static void
sign_in(
	int descriptor,
	unsigned service,
	long uses,
	const char *id,
	struct answer *answer)
{
	static char url[ACP_URL_MAX + 1U];
	uint32_t request;
	int opened;

	/* The request, then the page when there is one. */
	request = send_request(descriptor, ACP_OP_SIGN_IN, service, uses, id, 0U);
	opened = open_page(descriptor, request, answer, url, sizeof(url));
	if (opened != 0)
		finish_in_browser(descriptor, request, url, answer);
}

/* Asks for a token; 1 with its serial, 0 with the END's result. */
static int
token_of(
	int descriptor,
	const char *id,
	uint64_t serial,
	uint64_t *new_serial,
	long *result)
{
	struct acp_header header;
	struct acp_item item;
	uint64_t wide;
	uint32_t request;
	size_t length;
	int found;
	int status;

	/* A token for mail. */
	request = send_request(descriptor, ACP_OP_TOKEN, 0U, KL_ONLINE_USE_MAIL, id, serial);
	status = frame_of(descriptor, request, &header, &length);
	CHECK(status == 0);
	*result = number_of(ACP_TAG_RESULT, length);
	if (header.op != ACP_OP_SECRET)
		return 0;
	found = find(ACP_TAG_SERIAL, length, &item);
	CHECK(found == 1);
	if (found != 0 && acp_u64(&item, &wide) == 0)
		*new_serial = wide;

	/* Succeeded: a token. */
	return 1;
}

/* Reads an account out of a daemon's user file: 0 when it is there. */
static int
vault_account(
	const char *directory,
	const char *id,
	struct ac_account *account)
{
	static struct ac_user user;
	unsigned char key[AC_KEY_SIZE];
	struct ac_account *found;
	struct passwd *pw;
	int base;
	int users;
	int error;

	/* The daemon's key and file, read by the daemon's own functions. */
	pw = getpwuid(getuid());
	if (pw == NULL)
		return ENOENT;
	base = open(directory, O_RDONLY | O_DIRECTORY);
	if (base < 0)
		return errno;
	users = openat(base, "users", O_RDONLY | O_DIRECTORY);
	if (users < 0) {
		(void)close(base);
		return ENOENT;
	}
	memset(&user, 0, sizeof(user));
	error = ac_key_open(base, key);
	if (error == 0)
		error = ac_vault_read(users, key, getuid(), pw->pw_name, &user);
	(void)close(users);
	(void)close(base);
	if (error != 0) {
		ac_user_free(&user);
		return error;
	}
	found = ac_account_find(&user, id);
	if (found == NULL) {
		ac_user_free(&user);
		return ENOENT;
	}
	*account = *found;
	ac_user_free(&user);

	/* Succeeded: the account. */
	return 0;
}

/* Reads one number of the stand-in service's statistics, or -1. */
static int
read_count(
	const char *path,
	const char *field)
{
	static char buffer[8192];
	char key[64];
	const char *found;
	FILE *file;
	size_t got;

	/* Reads the small file and takes the number after the name. */
	file = fopen(path, "r");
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

/* Tells whether the loopback port stops taking connections within the time. */
static int
refused_within(
	unsigned port,
	int timeout_ms)
{
	struct sockaddr_in address;
	long long until;
	int descriptor;
	int connected;

	/* Tries until one is refused. */
	until = now_ms() + timeout_ms;
	while (now_ms() < until) {
		descriptor = socket(AF_INET, SOCK_STREAM, 0);
		memset(&address, 0, sizeof(address));
		address.sin_family = AF_INET;
		address.sin_port = htons((uint16_t)port);
		address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		connected = connect(descriptor, (struct sockaddr *)&address, sizeof(address));
		(void)close(descriptor);
		if (connected != 0)
			return 1;
		(void)usleep(20000);
	}

	/* The port is still there. */
	return 0;
}

/* The services offered follow the client identifiers there are. */
static void
test_daemon_services(
	const char *program)
{
	static struct row rows[17];
	struct daemon daemon;
	struct answer answer;
	char providers[1024];
	char absent[1024];
	long services;
	int watcher;
	int count;
	unsigned service;

	/* Only Microsoft has an identifier. */
	(void)snprintf(providers, sizeof(providers), "%s/providers.changing", work_path);
	write_file(providers, "microsoft.client_id=test-ms-client\n");
	start_daemon(&daemon, program, "services", providers);
	watcher = connect_daemon(daemon.socket);
	CHECK(watcher >= 0);
	services = -1;
	count = list_rows(watcher, rows, &services);
	CHECK(count == 0);
	CHECK(services == ((1L << 1) | (1L << 2) | (1L << KL_ONLINE_SERVICE_APPLE)));
	sign_in(watcher, KL_ONLINE_SERVICE_GOOGLE, KL_ONLINE_USE_MAIL, NULL, &answer);
	CHECK(answer.opened == 0);
	CHECK(answer.result == KL_ONLINE_NOT_SET_UP);

	/* Both have one. */
	write_file(providers, "microsoft.client_id=test-ms-client\ngoogle.client_id=test-google-client\ngoogle.client_secret=g-test-secret-val\n");
	(void)list_rows(watcher, rows, &services);
	CHECK(services == ((1L << 1) | (1L << 2) | (1L << 3) | (1L << KL_ONLINE_SERVICE_APPLE)));
	(void)close(watcher);
	stop_daemon(&daemon);

	/* No setting file at all. */
	(void)snprintf(absent, sizeof(absent), "%s/no-such-file", work_path);
	start_daemon(&daemon, program, "unset", absent);
	watcher = connect_daemon(daemon.socket);
	(void)list_rows(watcher, rows, &services);
	CHECK(services == (1L << KL_ONLINE_SERVICE_APPLE));
	for (service = 1U; service <= 3U; service++) {
		sign_in(watcher, service, KL_ONLINE_USE_MAIL, NULL, &answer);
		CHECK(answer.opened == 0);
		CHECK(answer.result == KL_ONLINE_NOT_SET_UP);
	}
	(void)close(watcher);
	stop_daemon(&daemon);
}

/* Three services are added, and a refusal changes nothing. */
static void
test_daemon_accounts(
	const char *program)
{
	static struct row rows[17];
	static struct ac_account saved;
	static struct ac_account after;
	struct daemon daemon;
	struct answer answer;
	char work_id[33];
	uint64_t serial;
	long result;
	int watcher;
	int client;
	int count;
	int error;
	int refreshes;
	unsigned service;
	int found;
	int i;

	set_mode("{\"mode\":\"ok\"}");
	start_daemon(&daemon, program, "accounts", providers_path);
	watcher = connect_daemon(daemon.socket);
	client = connect_daemon(daemon.socket);
	CHECK(watcher >= 0 && client >= 0);
	(void)list_rows(watcher, rows, NULL);

	/* Each service: a page, a CHANGED, and the new account. */
	work_id[0] = '\0';
	for (service = 1U; service <= 3U; service++) {
		sign_in(client, service, KL_ONLINE_USE_MAIL, NULL, &answer);
		CHECK(answer.opened == 1);
		CHECK(answer.has_admin_on_open == (service == 1U));
		CHECK(answer.result == KL_ONLINE_OK);
		CHECK(answer.id[0] != '\0');
		if (service == 1U)
			(void)snprintf(work_id, sizeof(work_id), "%s", answer.id);
		found = changed_within(watcher, 5000);
		CHECK(found == 1);
		count = list_rows(watcher, rows, NULL);
		CHECK(count == (int)service);
		for (i = 0; i < count; i++) {
			if (rows[i].service != (long)service)
				continue;
			CHECK(rows[i].uses == KL_ONLINE_USE_MAIL);
			CHECK(rows[i].state == KL_ONLINE_OK);
			CHECK(rows[i].address[0] != '\0');
			CHECK(rows[i].name[0] != '\0');
		}
	}

	/* The file holds the refresh token and the service's own name of the user. */
	error = vault_account(daemon.directory, work_id, &saved);
	CHECK(error == 0);
	CHECK(strncmp(saved.secret, "rt-signin-", 10U) == 0);
	CHECK(strcmp(saved.subject, "72f988bf-86f1-41af-91ab-2d7cd011db47.0a1b2c3d-0000-4000-8000-000000000001") == 0);
	CHECK(saved.claims[0] == '\0');

	/* The token just received is given without asking the service again. */
	refreshes = read_count(stats_path, "count") - read_count(stats_path, "exchange_count");
	serial = 0;
	found = token_of(client, work_id, 0U, &serial, &result);
	CHECK(found == 1);
	CHECK(serial != 0);
	CHECK(read_count(stats_path, "count") - read_count(stats_path, "exchange_count") == refreshes);

	/* The same person again keeps one account. */
	sign_in(client, KL_ONLINE_SERVICE_MICROSOFT_WORK, KL_ONLINE_USE_MAIL, NULL, &answer);
	CHECK(answer.result == KL_ONLINE_OK);
	CHECK(strcmp(answer.id, work_id) == 0);
	(void)changed_within(watcher, 5000);
	count = list_rows(watcher, rows, NULL);
	CHECK(count == 3);

	/* Only the uses that were granted are turned on. */
	set_mode("{\"mode\":\"ok\",\"granted_scope\":\"openid https://graph.microsoft.com/Mail.ReadWrite https://graph.microsoft.com/Mail.Send\"}");
	sign_in(client, KL_ONLINE_SERVICE_MICROSOFT_WORK, 7, NULL, &answer);
	CHECK(answer.result == KL_ONLINE_OK);
	(void)changed_within(watcher, 5000);
	count = list_rows(watcher, rows, NULL);
	for (i = 0; i < count; i++) {
		if (rows[i].service == KL_ONLINE_SERVICE_MICROSOFT_WORK)
			CHECK(rows[i].uses == KL_ONLINE_USE_MAIL);
	}

	/* Refusals change nothing and tell nobody. */
	error = vault_account(daemon.directory, work_id, &saved);
	CHECK(error == 0);
	set_mode("{\"mode\":\"ok\",\"authorize\":{\"error\":\"access_denied\"}}");
	sign_in(client, KL_ONLINE_SERVICE_MICROSOFT_WORK, KL_ONLINE_USE_MAIL, work_id, &answer);
	CHECK(answer.result == KL_ONLINE_DECLINED);
	CHECK(strcmp(answer.detail, "access_denied") == 0);
	set_mode("{\"mode\":\"ok\",\"authorize\":{\"error\":\"access_denied\",\"description\":\"AADSTS65001: SENSITIVE_DESC_DO_NOT_LOG\"}}");
	sign_in(client, KL_ONLINE_SERVICE_MICROSOFT_WORK, KL_ONLINE_USE_MAIL, work_id, &answer);
	CHECK(answer.result == KL_ONLINE_ADMIN);
	CHECK(answer.has_admin == 1);
	set_mode("{\"mode\":\"ok\",\"authorize\":{\"error\":\"access_denied\",\"description\":\"AADSTS53003: SENSITIVE_DESC_DO_NOT_LOG\"}}");
	sign_in(client, KL_ONLINE_SERVICE_MICROSOFT_WORK, KL_ONLINE_USE_MAIL, work_id, &answer);
	CHECK(answer.result == KL_ONLINE_POLICY);
	set_mode("{\"mode\":\"ok\",\"authorize\":{\"error\":\"server_error\"}}");
	sign_in(client, KL_ONLINE_SERVICE_MICROSOFT_WORK, KL_ONLINE_USE_MAIL, work_id, &answer);
	CHECK(answer.result == KL_ONLINE_SERVER);
	CHECK(answer.retry_after == 60);
	found = changed_within(watcher, 300);
	CHECK(found == 0);
	error = vault_account(daemon.directory, work_id, &after);
	CHECK(error == 0);
	CHECK(strcmp(saved.secret, after.secret) == 0);
	CHECK(saved.uses == after.uses);
	(void)close(client);
	(void)close(watcher);
	stop_daemon(&daemon);
}

/* A sign-in ends at once when it is cancelled, its client goes or a new one starts. */
static void
test_daemon_cancels(
	const char *program)
{
	static char url[ACP_URL_MAX + 1U];
	static char second_url[ACP_URL_MAX + 1U];
	static struct row rows[17];
	struct daemon daemon;
	struct answer answer;
	struct answer next;
	uint32_t request;
	uint32_t second;
	unsigned port;
	int client;
	int other;
	int status;
	int opened;
	int refused;
	int count;

	set_mode("{\"mode\":\"ok\"}");
	start_daemon(&daemon, program, "cancels", providers_path);
	client = connect_daemon(daemon.socket);

	/* CANCEL after the page is out. */
	request = send_request(client, ACP_OP_SIGN_IN, KL_ONLINE_SERVICE_MICROSOFT_WORK, KL_ONLINE_USE_MAIL, NULL, 0U);
	opened = open_page(client, request, &answer, url, sizeof(url));
	CHECK(opened == 1);
	port = redirect_port(url);
	{
		unsigned char bytes[64];
		struct acp_writer writer;
		size_t length;
		ssize_t sent;

		acp_begin(&writer, bytes, sizeof(bytes), ACP_OP_CANCEL, request);
		length = acp_end(&writer);
		sent = send(client, bytes, length, MSG_NOSIGNAL);
		CHECK(sent == (ssize_t)length);
	}
	status = read_end(client, request, &answer);
	CHECK(status == 0);
	CHECK(answer.result == KL_ONLINE_CANCELLED);
	refused = refused_within(port, 2000);
	CHECK(refused == 1);

	/* The client that asked goes away. */
	other = connect_daemon(daemon.socket);
	request = send_request(other, ACP_OP_SIGN_IN, KL_ONLINE_SERVICE_MICROSOFT_WORK, KL_ONLINE_USE_MAIL, NULL, 0U);
	opened = open_page(other, request, &answer, url, sizeof(url));
	CHECK(opened == 1);
	port = redirect_port(url);
	(void)close(other);
	refused = refused_within(port, 2000);
	CHECK(refused == 1);

	/* A second sign-in ends the first, and goes on. */
	request = send_request(client, ACP_OP_SIGN_IN, KL_ONLINE_SERVICE_MICROSOFT_WORK, KL_ONLINE_USE_MAIL, NULL, 0U);
	opened = open_page(client, request, &answer, url, sizeof(url));
	CHECK(opened == 1);
	second = send_request(client, ACP_OP_SIGN_IN, KL_ONLINE_SERVICE_GOOGLE, KL_ONLINE_USE_MAIL, NULL, 0U);
	status = read_end(client, request, &answer);
	CHECK(status == 0);
	CHECK(answer.result == KL_ONLINE_CANCELLED);
	opened = open_page(client, second, &next, second_url, sizeof(second_url));
	CHECK(opened == 1);
	finish_in_browser(client, second, second_url, &next);
	CHECK(next.result == KL_ONLINE_OK);

	/* A password sign-in ends it too. */
	request = send_request(client, ACP_OP_SIGN_IN, KL_ONLINE_SERVICE_MICROSOFT_WORK, KL_ONLINE_USE_MAIL, NULL, 0U);
	opened = open_page(client, request, &answer, url, sizeof(url));
	CHECK(opened == 1);
	send_apple(client, 9000U);
	status = read_end(client, request, &answer);
	CHECK(status == 0);
	CHECK(answer.result == KL_ONLINE_CANCELLED);
	status = read_end(client, 9000U, &answer);
	CHECK(status == 0);
	count = list_rows(client, rows, NULL);
	CHECK(count == 1);
	(void)close(client);
	stop_daemon(&daemon);
}

/* An account signed in again. */
static void
test_daemon_again(
	const char *program)
{
	static char url[ACP_URL_MAX + 1U];
	static struct row rows[17];
	static struct ac_account saved;
	static struct ac_account after;
	struct daemon daemon;
	struct answer answer;
	char work_id[33];
	char google_id[33];
	uint32_t request;
	uint64_t serial;
	long result;
	int client;
	int other;
	int count;
	int error;
	int found;
	int opened;
	int i;

	set_mode("{\"mode\":\"ok\"}");
	start_daemon(&daemon, program, "again", providers_path);
	client = connect_daemon(daemon.socket);
	sign_in(client, KL_ONLINE_SERVICE_MICROSOFT_WORK, KL_ONLINE_USE_MAIL, NULL, &answer);
	CHECK(answer.result == KL_ONLINE_OK);
	(void)snprintf(work_id, sizeof(work_id), "%s", answer.id);
	sign_in(client, KL_ONLINE_SERVICE_GOOGLE, KL_ONLINE_USE_MAIL, NULL, &answer);
	(void)snprintf(google_id, sizeof(google_id), "%s", answer.id);

	/* The service asks for the user again, and sends claims to be sent back. */
	serial = 0;
	found = token_of(client, work_id, 0U, &serial, &result);
	CHECK(found == 1);
	set_mode("{\"mode\":\"interaction_required\",\"claims\":\"{\\\"a\\\":1}\"}");
	found = token_of(client, work_id, serial, &serial, &result);
	CHECK(found == 0);
	CHECK(result == KL_ONLINE_SIGN_IN);
	error = vault_account(daemon.directory, work_id, &saved);
	CHECK(error == 0);
	CHECK(saved.state == KL_ONLINE_SIGN_IN);
	CHECK(saved.claims[0] != '\0');

	/* Another person does not take the account, and the file is as it was. */
	set_mode("{\"mode\":\"ok\",\"id_claims\":{\"oid\":\"ffffffff-0000-4000-8000-000000000001\"}}");
	sign_in(client, KL_ONLINE_SERVICE_MICROSOFT_WORK, KL_ONLINE_USE_MAIL, work_id, &answer);
	CHECK(answer.result == KL_ONLINE_OTHER_ACCOUNT);
	error = vault_account(daemon.directory, work_id, &after);
	CHECK(error == 0);
	CHECK(strcmp(saved.secret, after.secret) == 0);
	CHECK(after.state == KL_ONLINE_SIGN_IN);

	/* The same person signs in: the claims go back once and are forgotten. */
	set_mode("{\"mode\":\"ok\"}");
	sign_in(client, KL_ONLINE_SERVICE_MICROSOFT_WORK, KL_ONLINE_USE_MAIL, work_id, &answer);
	CHECK(answer.result == KL_ONLINE_OK);
	found = file_holds(stats_path, "\"login_hint\": \"adele.vance@contoso.example\"");
	CHECK(found);
	found = file_holds(stats_path, "\"claims\"");
	CHECK(found);
	error = vault_account(daemon.directory, work_id, &after);
	CHECK(error == 0);
	CHECK(after.state == KL_ONLINE_OK);
	CHECK(after.claims[0] == '\0');
	count = list_rows(client, rows, NULL);
	for (i = 0; i < count; i++)
		CHECK(rows[i].state == KL_ONLINE_OK);

	/* An account that is not there, and one of another service. */
	sign_in(client, KL_ONLINE_SERVICE_MICROSOFT_WORK, KL_ONLINE_USE_MAIL, "00000000000000000000000000000000", &answer);
	CHECK(answer.opened == 0);
	CHECK(answer.result == KL_ONLINE_GONE);
	sign_in(client, KL_ONLINE_SERVICE_MICROSOFT_WORK, KL_ONLINE_USE_MAIL, google_id, &answer);
	CHECK(answer.opened == 0);
	CHECK(answer.result == KL_ONLINE_FAILED);

	/* The account is removed while the sign-in waits. */
	other = connect_daemon(daemon.socket);
	request = send_request(client, ACP_OP_SIGN_IN, KL_ONLINE_SERVICE_MICROSOFT_WORK, KL_ONLINE_USE_MAIL, work_id, 0U);
	opened = open_page(client, request, &answer, url, sizeof(url));
	CHECK(opened == 1);
	{
		struct acp_header header;
		size_t length;
		uint32_t number;

		number = send_request(other, ACP_OP_REMOVE, 0U, -1, work_id, 0U);
		found = frame_of(other, number, &header, &length);
		CHECK(found == 0);
		CHECK(number_of(ACP_TAG_RESULT, length) == KL_ONLINE_OK);
	}
	found = read_end(client, request, &answer);
	CHECK(found == 0);
	CHECK(answer.result == KL_ONLINE_GONE);
	(void)close(other);
	(void)close(client);
	stop_daemon(&daemon);
}

/* A sign-in while a refresh of the same account is under way wins over it. */
static void
test_daemon_race(
	const char *program)
{
	static struct ac_account saved;
	static struct ac_account after;
	struct daemon daemon;
	struct acp_header header;
	struct answer answer;
	char work_id[33];
	static const char *const modes[] = { "{\"mode\":\"ok\",\"delay_ms\":3000}", "{\"mode\":\"invalid_grant\",\"delay_ms\":3000}" };
	size_t length;
	uint32_t request;
	uint64_t serial;
	long result;
	int client;
	int other;
	int error;
	int found;
	int count_before;
	int tries;
	unsigned i;

	set_mode("{\"mode\":\"ok\"}");
	start_daemon(&daemon, program, "race", providers_path);
	client = connect_daemon(daemon.socket);
	other = connect_daemon(daemon.socket);
	sign_in(client, KL_ONLINE_SERVICE_MICROSOFT_WORK, KL_ONLINE_USE_MAIL, NULL, &answer);
	CHECK(answer.result == KL_ONLINE_OK);
	(void)snprintf(work_id, sizeof(work_id), "%s", answer.id);

	/* A refresh that would succeed, and one that would take the account away. */
	for (i = 0U; i < 2U; i++) {
		set_mode("{\"mode\":\"ok\"}");
		serial = 0;
		found = token_of(client, work_id, 0U, &serial, &result);
		CHECK(found == 1);
		count_before = read_count(stats_path, "count");
		set_mode(modes[i]);
		request = send_request(client, ACP_OP_TOKEN, 0U, KL_ONLINE_USE_MAIL, work_id, serial);
		for (tries = 0; tries < 200 && read_count(stats_path, "count") <= count_before; tries++)
			(void)usleep(10000);
		CHECK(tries < 200);

		/* The sign-in finishes while the service still holds the refresh. */
		set_mode("{\"mode\":\"ok\"}");
		sign_in(other, KL_ONLINE_SERVICE_MICROSOFT_WORK, KL_ONLINE_USE_MAIL, work_id, &answer);
		CHECK(answer.result == KL_ONLINE_OK);
		error = vault_account(daemon.directory, work_id, &saved);
		CHECK(error == 0);
		CHECK(strncmp(saved.secret, "rt-signin-", 10U) == 0);

		/* The waiting request is answered with the new token, and the file keeps it. */
		found = frame_of(client, request, &header, &length);
		CHECK(found == 0);
		CHECK(header.op == ACP_OP_SECRET);
		error = vault_account(daemon.directory, work_id, &after);
		CHECK(error == 0);
		CHECK(strcmp(saved.secret, after.secret) == 0);
		CHECK(after.state == KL_ONLINE_OK);
	}
	(void)close(other);
	(void)close(client);
	stop_daemon(&daemon);
}

/* A full list takes no new account, and a file that cannot be written keeps nothing. */
static void
test_daemon_full(
	const char *program,
	const char *seed)
{
	static struct row rows[17];
	struct daemon daemon;
	struct answer answer;
	char users[1200];
	uid_t uid;
	pid_t child;
	int client;
	int count;
	int status;

	/* Sixteen accounts, then one more. */
	set_mode("{\"mode\":\"ok\"}");
	start_daemon(&daemon, program, "full", providers_path);
	client = connect_daemon(daemon.socket);
	(void)list_rows(client, rows, NULL);
	(void)fflush(stdout);
	child = fork();
	CHECK(child >= 0);
	if (child == 0) {
		(void)execl(seed, seed, daemon.directory, "many", (char *)NULL);
		_exit(127);
	}
	status = 0;
	(void)waitpid(child, &status, 0);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	count = list_rows(client, rows, NULL);
	CHECK(count == 16);
	sign_in(client, KL_ONLINE_SERVICE_MICROSOFT_WORK, KL_ONLINE_USE_MAIL, NULL, &answer);
	CHECK(answer.opened == 0);
	CHECK(answer.result == KL_ONLINE_FULL);
	(void)close(client);
	stop_daemon(&daemon);

	/* A directory that cannot be written cannot keep a sign-in. */
	uid = getuid();
	if (uid == 0) {
		printf("unwritable directory: skipped\n");
		return;
	}
	start_daemon(&daemon, program, "unwritable", providers_path);
	client = connect_daemon(daemon.socket);
	(void)list_rows(client, rows, NULL);
	(void)snprintf(users, sizeof(users), "%s/users", daemon.directory);
	status = chmod(users, 0500);
	CHECK(status == 0);
	sign_in(client, KL_ONLINE_SERVICE_MICROSOFT_WORK, KL_ONLINE_USE_MAIL, NULL, &answer);
	CHECK(answer.result == KL_ONLINE_FAILED);
	count = list_rows(client, rows, NULL);
	CHECK(count == 0);
	status = chmod(users, 0700);
	CHECK(status == 0);
	sign_in(client, KL_ONLINE_SERVICE_MICROSOFT_WORK, KL_ONLINE_USE_MAIL, NULL, &answer);
	CHECK(answer.result == KL_ONLINE_OK);
	count = list_rows(client, rows, NULL);
	CHECK(count == 1);
	(void)close(client);
	stop_daemon(&daemon);
}
