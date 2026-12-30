/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for Apple IMAP password verification, Apple sign-in, rejected
 * Apple password re-verification, SET_USES, and REMOVE in accountd.
 *
 * Driven by tests/accountd-apple-host-test.sh against local TLS stub servers
 * (accountd-stub-imap.py and accountd-stub-server.py) in separate scenarios:
 *
 *   unit IMAP_PORT CA MODE STATS
 *   imap IMAP_PORT CA MODE STATS WRONG_PORT EXPIRED_PORT UNKNOWN_PORT CLOSED_PORT
 *   silent IMAP_PORT CA MODE STATS
 *   daemon PROGRAM BASE IMAP_MODE IMAP_STATS OAUTH_MODE OAUTH_STATS
 */

#include "userland/desktop/accountd/apple.h"
#include "userland/desktop/accountd/https.h"
#include "userland/desktop/accountd/key.h"
#include "userland/desktop/accountd/oauth.h"
#include "userland/desktop/accountd/protocol.h"
#include "userland/desktop/accountd/provider.h"
#include "userland/desktop/accountd/records.h"
#include "userland/desktop/accountd/state.h"
#include "userland/desktop/accountd/vault.h"
#include "userland/desktop/accountd/worker.h"

#include <errno.h>
#include <fcntl.h>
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

/* Count of failed CHECK assertions in the current scenario process. */
static unsigned failures;

/* Shared receive buffer for protocol frames read from accountd. */
static unsigned char got_frame[ACP_FRAME_MAX];

/* Decoded protocol frame header and body slice. */
struct frame {
	struct acp_header header;
	const unsigned char *body;
	size_t length;
};

/* Running test daemon instance metadata. */
struct daemon {
	pid_t process;
	char directory[1024];
	char socket[1100];
	char providers[1100];
	char log[1100];
};

/* Decoded account entry from an ACP_OP_ACCOUNTS reply. */
struct listed {
	char id[33];
	long long service;
	long long uses;
	long long offered;
	long long state;
	long long used;
	char address[256];
	char name[129];
};

/* Records a failed assertion with source line and expression. */
#define CHECK(condition)	check((condition) != 0, __LINE__, #condition)

static void check(int condition, int line, const char *text);
static void sleep_ms(int count);
static void write_file_text(const char *path, const char *text);
static int read_int_field(const char *path, const char *field);
static int read_all_timeout(int descriptor, unsigned char *bytes, size_t size, int timeout_ms);
static int read_frame_timeout(int descriptor, struct frame *frame, int timeout_ms);
static int read_frame(int descriptor, struct frame *frame);
static int item_of(const unsigned char *body, size_t length, uint16_t tag, struct acp_item *item);
static long long number_of(const unsigned char *body, size_t length, uint16_t tag);
static int u64_of(const unsigned char *body, size_t length, uint16_t tag, uint64_t *value);
static int text_of(const unsigned char *body, size_t length, uint16_t tag, char *out, size_t size);
static int holds(const unsigned char *body, size_t length, uint16_t tag, const void *expected, size_t size);
static int send_bytes(int descriptor, const unsigned char *bytes, size_t length);
static int connect_daemon(const char *path);
static int start_daemon(struct daemon *daemon, const char *program, const char *base);
static void stop_daemon(struct daemon *daemon);
static int list_accounts(int descriptor, long uses, struct listed *accounts, unsigned room, long long *out_services, unsigned *changed);
static void token_call(int descriptor, const char *id, long use, uint64_t rejected, struct frame *frame, unsigned *changed);
static void set_uses_call(int descriptor, const char *id, uint32_t uses, struct frame *frame, unsigned *changed);
static void remove_call(int descriptor, const char *id, struct frame *frame, unsigned *changed);
static void sign_in_apple_call(int descriptor, const char *id, uint32_t uses, const char *address, const void *password, size_t password_len, struct frame *frame, unsigned *changed);
static int read_vault_file(const char *directory, struct ac_user *user);
static int seed_oauth_account(const char *directory, unsigned service, unsigned uses, const char *address, const char *scopes, const char *refresh, char out_id[33]);
static int wait_stat_at_least(const char *stats_path, const char *field, int target, int timeout_ms);
static void run_unit(unsigned imap_port, const char *ca_file, const char *mode_file, const char *stats_file);
static void run_imap(unsigned imap_port, const char *ca_file, const char *mode_file, const char *stats_file, unsigned wrong_port, unsigned expired_port, unsigned unknown_port, unsigned closed_port);
static void run_silent(unsigned imap_port, const char *ca_file, const char *mode_file, const char *stats_file);
static void run_daemon(const char *program, const char *base, const char *imap_mode, const char *imap_stats, const char *oauth_mode, const char *oauth_stats);

/* Counts and prints one failed assertion. */
static void
check(
	int condition,
	int line,
	const char *text)
{
	/* Reports failures immediately for easy diagnosis. */
	if (!condition) {
		printf("line %d: %s\n", line, text);
		failures++;
	}
}

/* Sleeps for count milliseconds. */
static void
sleep_ms(
	int count)
{
	struct timespec pause_for;

	/* Uses nanosleep so signals do not wake unrelated state. */
	pause_for.tv_sec = count / 1000;
	pause_for.tv_nsec = (long)(count % 1000) * 1000000L;
	(void)nanosleep(&pause_for, NULL);
}

/* Atomically replaces path with text so stub servers observe whole JSON files. */
static void
write_file_text(
	const char *path,
	const char *text)
{
	char tmp[1200];
	FILE *file;

	/* Writes to a sibling temporary file then renames. */
	(void)snprintf(tmp, sizeof(tmp), "%s.new", path);
	file = fopen(tmp, "w");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	(void)fputs(text, file);
	(void)fclose(file);
	CHECK(rename(tmp, path) == 0);
}

/* Reads one integer field from a flat JSON stats file; returns -1 if absent. */
static int
read_int_field(
	const char *path,
	const char *field)
{
	char buffer[4096];
	char key[128];
	FILE *file;
	size_t got;
	const char *found;
	const char *colon;

	/* Reads the entire small stats file. */
	file = fopen(path, "r");
	if (file == NULL)
		return -1;
	got = fread(buffer, 1U, sizeof(buffer) - 1U, file);
	(void)fclose(file);
	buffer[got] = '\0';

	/* Searches for "\"<field>\":" and parses its integer value. */
	(void)snprintf(key, sizeof(key), "\"%s\"", field);
	found = strstr(buffer, key);
	if (found == NULL)
		return -1;
	colon = strchr(found + strlen(key), ':');
	if (colon == NULL)
		return -1;
	colon++;
	while (*colon == ' ' || *colon == '\t')
		colon++;

	/* Succeeded: parsed integer field. */
	return atoi(colon);
}

/* Reads exactly size bytes within timeout_ms; 0 on success or -1. */
static int
read_all_timeout(
	int descriptor,
	unsigned char *bytes,
	size_t size,
	int timeout_ms)
{
	struct pollfd watched;
	int64_t deadline;
	int64_t now;
	int left;
	size_t done;
	ssize_t got;

	/* Loops with monotonic remaining timeout until size bytes arrive. */
	deadline = ac_clock_now_ms() + timeout_ms;
	done = 0U;
	while (done < size) {
		now = ac_clock_now_ms();
		if (now >= deadline)
			return -1;
		left = (int)(deadline - now);
		watched.fd = descriptor;
		watched.events = POLLIN;
		watched.revents = 0;
		if (poll(&watched, 1, left) <= 0)
			return -1;
		got = read(descriptor, bytes + done, size - done);
		if (got <= 0)
			return -1;
		done += (size_t)got;
	}

	/* Succeeded. */
	return 0;
}

/* Reads and validates one protocol frame within timeout_ms; 0 or -1. */
static int
read_frame_timeout(
	int descriptor,
	struct frame *frame,
	int timeout_ms)
{
	/* Reads header then declared body bytes. */
	if (read_all_timeout(descriptor, got_frame, ACP_HEADER_SIZE, timeout_ms) != 0)
		return -1;
	if (acp_header_read(got_frame, &frame->header) != 0)
		return -1;
	if (read_all_timeout(descriptor, got_frame + ACP_HEADER_SIZE, frame->header.length - ACP_HEADER_SIZE, timeout_ms) != 0)
		return -1;
	frame->body = got_frame + ACP_HEADER_SIZE;
	frame->length = frame->header.length - ACP_HEADER_SIZE;
	CHECK(acp_check(frame->header.op, frame->body, frame->length) == 0);

	/* Succeeded. */
	return 0;
}

/* Reads and validates one protocol frame with a 10-second timeout; 0 or -1. */
static int
read_frame(
	int descriptor,
	struct frame *frame)
{
	return read_frame_timeout(descriptor, frame, 10000);
}

/* Finds one TLV item in body by tag; 1 found, 0 absent. */
static int
item_of(
	const unsigned char *body,
	size_t length,
	uint16_t tag,
	struct acp_item *item)
{
	struct acp_reader reader;

	acp_read(&reader, body, length);
	while (acp_next(&reader, item) == 1) {
		if (item->tag == tag)
			return 1;
	}
	return 0;
}

/* Decodes a u32 or u64 TLV item, or returns -1 if absent. */
static long long
number_of(
	const unsigned char *body,
	size_t length,
	uint16_t tag)
{
	struct acp_item item;
	uint32_t small;
	uint64_t wide;

	if (!item_of(body, length, tag, &item))
		return -1;
	if (item.length == 4U && acp_u32(&item, &small) == 0)
		return (long long)small;
	if (item.length == 8U && acp_u64(&item, &wide) == 0)
		return (long long)wide;
	return -1;
}

/* Decodes a u64 TLV item without signed truncation; 1 decoded, 0 absent or invalid. */
static int
u64_of(
	const unsigned char *body,
	size_t length,
	uint16_t tag,
	uint64_t *value)
{
	struct acp_item item;

	if (!item_of(body, length, tag, &item))
		return 0;
	return acp_u64(&item, value) == 0 ? 1 : 0;
}

/* Copies a text TLV item into out; 1 copied, 0 absent or invalid. */
static int
text_of(
	const unsigned char *body,
	size_t length,
	uint16_t tag,
	char *out,
	size_t size)
{
	struct acp_item item;

	if (!item_of(body, length, tag, &item))
		return 0;
	return acp_text(&item, out, size) == 0 ? 1 : 0;
}

/* Reports whether tag holds exactly expected[0..size]. */
static int
holds(
	const unsigned char *body,
	size_t length,
	uint16_t tag,
	const void *expected,
	size_t size)
{
	struct acp_item item;

	if (!item_of(body, length, tag, &item))
		return 0;
	return item.length == size && memcmp(item.data, expected, size) == 0;
}

/* Sends all length bytes over a Unix socket; 0 or -1. */
static int
send_bytes(
	int descriptor,
	const unsigned char *bytes,
	size_t length)
{
	return send(descriptor, bytes, length, MSG_NOSIGNAL) == (ssize_t)length ? 0 : -1;
}

/* Connects to the test daemon's Unix domain socket; fd or -1. */
static int
connect_daemon(
	const char *path)
{
	struct sockaddr_un address;
	int descriptor;

	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	(void)snprintf(address.sun_path, sizeof(address.sun_path), "%s", path);
	descriptor = socket(AF_UNIX, SOCK_STREAM, 0);
	if (descriptor < 0)
		return -1;
	if (connect(descriptor, (struct sockaddr *)&address, sizeof(address)) != 0) {
		(void)close(descriptor);
		return -1;
	}
	return descriptor;
}

/* Starts accountd on base with a providers file containing test-ms-client; 0 or -1. */
static int
start_daemon(
	struct daemon *daemon,
	const char *program,
	const char *base)
{
	int descriptor;
	int output;
	int i;

	CHECK(mkdir(base, 0700) == 0 || errno == EEXIST);
	(void)snprintf(daemon->directory, sizeof(daemon->directory), "%s/db", base);
	(void)snprintf(daemon->socket, sizeof(daemon->socket), "%s/sock", base);
	(void)snprintf(daemon->providers, sizeof(daemon->providers), "%s/providers.conf", base);
	(void)snprintf(daemon->log, sizeof(daemon->log), "%s/daemon.log", base);
	write_file_text(daemon->providers, "microsoft.client_id=test-ms-client\ngoogle.client_id=test-google-client\n");

	(void)fflush(stdout);
	daemon->process = fork();
	if (daemon->process == 0) {
		output = open(daemon->log, O_WRONLY | O_CREAT | O_APPEND, 0600);
		if (output >= 0) {
			(void)dup2(output, 1);
			(void)dup2(output, 2);
			(void)close(output);
		}
		execl(program, program, "-d", "-s", daemon->socket, "-D", daemon->directory, "-P", daemon->providers, (char *)NULL);
		_exit(127);
	}
	for (i = 0; i < 1000; i++) {
		descriptor = connect_daemon(daemon->socket);
		if (descriptor >= 0) {
			(void)close(descriptor);
			return 0;
		}
		sleep_ms(10);
	}
	CHECK(0 && "daemon did not start");
	return -1;
}

/* Stops the test daemon cleanly with SIGTERM and verifies exit code 0. */
static void
stop_daemon(
	struct daemon *daemon)
{
	int status;

	CHECK(waitpid(daemon->process, &status, WNOHANG) == 0);
	(void)kill(daemon->process, SIGTERM);
	CHECK(waitpid(daemon->process, &status, 0) == daemon->process);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

/* Sends ACP_OP_LIST and parses all returned accounts and ACP_TAG_SERVICES. */
static int
list_accounts(
	int descriptor,
	long uses,
	struct listed *accounts,
	unsigned room,
	long long *out_services,
	unsigned *changed)
{
	static unsigned char bytes[64];
	static uint32_t request = 100U;
	struct acp_writer writer;
	struct acp_reader reader;
	struct acp_item item;
	struct frame frame;
	size_t length;
	unsigned count;

	request++;
	acp_begin(&writer, bytes, sizeof(bytes), ACP_OP_LIST, request);
	if (uses >= 0)
		acp_put_u32(&writer, ACP_TAG_USES, (uint32_t)uses);
	length = acp_end(&writer);
	if (send_bytes(descriptor, bytes, length) != 0)
		return -1;
	for (;;) {
		if (read_frame(descriptor, &frame) != 0)
			return -1;
		if (frame.header.op != ACP_OP_CHANGED)
			break;
		if (changed != NULL)
			(*changed)++;
	}
	CHECK(frame.header.op == ACP_OP_ACCOUNTS && frame.header.request == request);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == 0);
	if (out_services != NULL)
		*out_services = number_of(frame.body, frame.length, ACP_TAG_SERVICES);

	count = 0U;
	acp_read(&reader, frame.body, frame.length);
	while (acp_next(&reader, &item) == 1) {
		if (item.tag != ACP_TAG_ACCOUNT)
			continue;
		if (count >= room)
			return -1;
		memset(&accounts[count], 0, sizeof(accounts[count]));
		(void)text_of(item.data, item.length, ACP_TAG_ID, accounts[count].id, sizeof(accounts[count].id));
		(void)text_of(item.data, item.length, ACP_TAG_ADDRESS, accounts[count].address, sizeof(accounts[count].address));
		(void)text_of(item.data, item.length, ACP_TAG_NAME, accounts[count].name, sizeof(accounts[count].name));
		accounts[count].service = number_of(item.data, item.length, ACP_TAG_SERVICE);
		accounts[count].uses = number_of(item.data, item.length, ACP_TAG_USES);
		accounts[count].offered = number_of(item.data, item.length, ACP_TAG_OFFERED);
		accounts[count].state = number_of(item.data, item.length, ACP_TAG_STATE);
		accounts[count].used = number_of(item.data, item.length, ACP_TAG_USED);
		count++;
	}
	return (int)count;
}

/* Sends ACP_OP_TOKEN and reads its reply, counting any intervening CHANGED frames. */
static void
token_call(
	int descriptor,
	const char *id,
	long use,
	uint64_t rejected,
	struct frame *frame,
	unsigned *changed)
{
	static unsigned char bytes[256];
	static uint32_t request = 1000U;
	struct acp_writer writer;
	size_t length;

	request++;
	acp_begin(&writer, bytes, sizeof(bytes), ACP_OP_TOKEN, request);
	acp_put_text(&writer, ACP_TAG_ID, id);
	acp_put_u32(&writer, ACP_TAG_USES, (uint32_t)use);
	if (rejected != 0U)
		acp_put_u64(&writer, ACP_TAG_SERIAL, rejected);
	length = acp_end(&writer);
	CHECK(send_bytes(descriptor, bytes, length) == 0);
	memset(frame, 0, sizeof(*frame));
	for (;;) {
		CHECK(read_frame(descriptor, frame) == 0);
		if (frame->header.op != ACP_OP_CHANGED)
			break;
		if (changed != NULL)
			(*changed)++;
	}
	CHECK(frame->header.request == request);
}

/* Sends ACP_OP_SET_USES and reads its END reply. */
static void
set_uses_call(
	int descriptor,
	const char *id,
	uint32_t uses,
	struct frame *frame,
	unsigned *changed)
{
	static unsigned char bytes[256];
	static uint32_t request = 2000U;
	struct acp_writer writer;
	size_t length;

	request++;
	acp_begin(&writer, bytes, sizeof(bytes), ACP_OP_SET_USES, request);
	acp_put_text(&writer, ACP_TAG_ID, id);
	acp_put_u32(&writer, ACP_TAG_USES, uses);
	length = acp_end(&writer);
	CHECK(send_bytes(descriptor, bytes, length) == 0);
	memset(frame, 0, sizeof(*frame));
	for (;;) {
		CHECK(read_frame(descriptor, frame) == 0);
		if (frame->header.op != ACP_OP_CHANGED)
			break;
		if (changed != NULL)
			(*changed)++;
	}
	CHECK(frame->header.op == ACP_OP_END && frame->header.request == request);
}

/* Sends ACP_OP_REMOVE and reads its END reply. */
static void
remove_call(
	int descriptor,
	const char *id,
	struct frame *frame,
	unsigned *changed)
{
	static unsigned char bytes[256];
	static uint32_t request = 3000U;
	struct acp_writer writer;
	size_t length;

	request++;
	acp_begin(&writer, bytes, sizeof(bytes), ACP_OP_REMOVE, request);
	acp_put_text(&writer, ACP_TAG_ID, id);
	length = acp_end(&writer);
	CHECK(send_bytes(descriptor, bytes, length) == 0);
	memset(frame, 0, sizeof(*frame));
	for (;;) {
		CHECK(read_frame(descriptor, frame) == 0);
		if (frame->header.op != ACP_OP_CHANGED)
			break;
		if (changed != NULL)
			(*changed)++;
	}
	CHECK(frame->header.op == ACP_OP_END && frame->header.request == request);
}

/* Sends an Apple ACP_OP_SIGN_IN request and reads its END reply. */
static void
sign_in_apple_call(
	int descriptor,
	const char *id,
	uint32_t uses,
	const char *address,
	const void *password,
	size_t password_len,
	struct frame *frame,
	unsigned *changed)
{
	static unsigned char bytes[ACP_FRAME_MAX];
	static uint32_t request = 4000U;
	struct acp_writer writer;
	size_t length;

	request++;
	acp_begin(&writer, bytes, sizeof(bytes), ACP_OP_SIGN_IN, request);
	acp_put_u32(&writer, ACP_TAG_SERVICE, KL_ONLINE_SERVICE_APPLE);
	acp_put_u32(&writer, ACP_TAG_USES, uses);
	if (id != NULL)
		acp_put_text(&writer, ACP_TAG_ID, id);
	if (address != NULL)
		acp_put_text(&writer, ACP_TAG_ADDRESS, address);
	if (password != NULL)
		acp_put_bytes(&writer, ACP_TAG_SECRET, password, password_len);
	length = acp_end(&writer);
	CHECK(length != 0U);
	CHECK(send_bytes(descriptor, bytes, length) == 0);
	memset(frame, 0, sizeof(*frame));
	for (;;) {
		CHECK(read_frame(descriptor, frame) == 0);
		if (frame->header.op != ACP_OP_CHANGED)
			break;
		if (changed != NULL)
			(*changed)++;
	}
	CHECK(frame->header.op == ACP_OP_END && frame->header.request == request);
}

/* Decrypts the current user's vault file under directory into user; 0 or errno. */
static int
read_vault_file(
	const char *directory,
	struct ac_user *user)
{
	unsigned char key[AC_KEY_SIZE];
	struct passwd *pw;
	int base;
	int users;
	int error;

	pw = getpwuid(getuid());
	if (pw == NULL)
		return ENOENT;
	base = open(directory, O_RDONLY | O_DIRECTORY);
	if (base < 0)
		return errno;
	users = openat(base, "users", O_RDONLY | O_DIRECTORY);
	if (users < 0) {
		error = errno;
		(void)close(base);
		return error;
	}
	error = ac_key_open(base, key);
	if (error == 0)
		error = ac_vault_read(users, key, getuid(), pw->pw_name, user);
	(void)close(users);
	(void)close(base);
	return error;
}

/* Adds one OAuth account directly into the daemon's encrypted user vault file. */
static int
seed_oauth_account(
	const char *directory,
	unsigned service,
	unsigned uses,
	const char *address,
	const char *scopes,
	const char *refresh,
	char out_id[33])
{
	unsigned char key[AC_KEY_SIZE];
	struct ac_user user;
	struct ac_account *account;
	struct passwd *pw;
	int base;
	int users;
	int error;

	pw = getpwuid(getuid());
	if (pw == NULL)
		return ENOENT;
	base = open(directory, O_RDONLY | O_DIRECTORY);
	if (base < 0)
		return errno;
	users = openat(base, "users", O_RDONLY | O_DIRECTORY);
	if (users < 0) {
		error = errno;
		(void)close(base);
		return error;
	}
	memset(&user, 0, sizeof(user));
	error = ac_key_open(base, key);
	if (error == 0)
		error = ac_vault_read(users, key, getuid(), pw->pw_name, &user);
	if (error == 0)
		error = ac_account_add(&user, &account);
	if (error == 0) {
		account->service = service;
		account->uses = uses;
		account->state = KL_ONLINE_OK;
		account->created = 1000;
		account->used = 1000;
		(void)snprintf(account->subject, sizeof(account->subject), "sub-%s", address);
		(void)snprintf(account->address, sizeof(account->address), "%s", address);
		(void)snprintf(account->name, sizeof(account->name), "%s", address);
		(void)snprintf(account->scopes, sizeof(account->scopes), "%s", scopes);
		(void)snprintf(account->secret, sizeof(account->secret), "%s", refresh);
		memcpy(out_id, account->id, 33U);
		error = ac_vault_write(users, key, &user, 1);
	}
	ac_user_free(&user);
	(void)close(users);
	(void)close(base);
	return error;
}

/* Polls stats_path until field reaches at least target, or timeout_ms elapses. */
static int
wait_stat_at_least(
	const char *stats_path,
	const char *field,
	int target,
	int timeout_ms)
{
	int64_t deadline;
	int value;

	deadline = ac_clock_now_ms() + timeout_ms;
	for (;;) {
		value = read_int_field(stats_path, field);
		if (value >= target)
			return 1;
		if (ac_clock_now_ms() >= deadline)
			return 0;
		sleep_ms(10);
	}
}

/* Unit checks: ac_uses_of_scopes, 5-minute check cooldown, and local rejection without network I/O. */
static void
run_unit(
	unsigned imap_port,
	const char *ca_file,
	const char *mode_file,
	const char *stats_file)
{
	const struct ac_provider *ms_work;
	const struct ac_provider *google;
	struct ac_endpoint imap;
	struct ac_failure failure;
	struct ac_token token;
	struct timespec now;
	struct acp_writer writer;
	struct frame frame;
	unsigned char req[256];
	char user[256];
	size_t length;
	int before_conns;
	int pair[2];
	pid_t child;
	int status;

	/* Verifies ac_uses_of_scopes across Microsoft Graph prefixes, case folding and multi-scope uses. */
	ms_work = ac_provider_find(KL_ONLINE_SERVICE_MICROSOFT_WORK);
	google = ac_provider_find(KL_ONLINE_SERVICE_GOOGLE);
	CHECK(ms_work != NULL && google != NULL);
	CHECK(ac_uses_of_scopes(ms_work, "") == 0U);
	CHECK(ac_uses_of_scopes(ms_work, "Mail.ReadWrite") == 0U);
	CHECK(ac_uses_of_scopes(ms_work, "Mail.ReadWrite Mail.Send") == KL_ONLINE_USE_MAIL);
	CHECK(ac_uses_of_scopes(ms_work, "https://graph.microsoft.com/Mail.ReadWrite HTTPS://GRAPH.MICROSOFT.COM/mail.send") == KL_ONLINE_USE_MAIL);
	CHECK(ac_uses_of_scopes(ms_work, "Calendars.ReadWrite Files.ReadWrite") == (KL_ONLINE_USE_CALENDAR | KL_ONLINE_USE_STORAGE));
	CHECK(ac_uses_of_scopes(ms_work, "openid Mail.ReadWrite Mail.Send Calendars.ReadWrite Files.ReadWrite") ==
	      (KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR | KL_ONLINE_USE_STORAGE));
	CHECK(ac_uses_of_scopes(google, "https://www.googleapis.com/auth/gmail.modify") == KL_ONLINE_USE_MAIL);
	CHECK(ac_uses_of_scopes(google, "https://www.googleapis.com/auth/calendar.events") == 0U);
	CHECK(ac_uses_of_scopes(google, "https://www.googleapis.com/auth/calendar.events https://www.googleapis.com/auth/calendar.calendarlist.readonly") == KL_ONLINE_USE_CALENDAR);
	CHECK(ac_uses_of_scopes(google, "https://www.googleapis.com/auth/drive") == KL_ONLINE_USE_STORAGE);
	CHECK(ac_uses_of_scopes(NULL, "Mail.ReadWrite Mail.Send") == 0U);

	/* Verifies Apple 5-minute re-verification cooldown boundary (299s vs 300s). */
	memset(&token, 0, sizeof(token));
	now.tv_sec = 1000;
	now.tv_nsec = 500000000L;
	CHECK(ac_token_checked_recently_at(&token, &now) == 0);
	token.checked = now;
	token.has_checked = 1;
	CHECK(ac_token_checked_recently_at(&token, &now) == 1);
	now.tv_sec = 1299;
	now.tv_nsec = 500000000L;
	CHECK(ac_token_checked_recently_at(&token, &now) == 1);
	now.tv_sec = 1300;
	now.tv_nsec = 499999999L;
	CHECK(ac_token_checked_recently_at(&token, &now) == 1);
	now.tv_sec = 1300;
	now.tv_nsec = 500000000L;
	CHECK(ac_token_checked_recently_at(&token, &now) == 0);

	/* Verifies control characters and UTF-8 in passwords are rejected locally without connecting. */
	write_file_text(mode_file, "{\"mode\":\"reject_all\"}");
	before_conns = read_int_field(stats_file, "connections");
	imap.host = "127.0.0.1";
	imap.port = imap_port;
	imap.path = NULL;
	imap.ca_file = ca_file;

	CHECK(ac_apple_check(&imap, "alice@icloud.com", "ab\rcd", user, sizeof(user), &failure) != 0);
	CHECK(failure.result == KL_ONLINE_BAD_PASSWORD);
	CHECK(ac_apple_check(&imap, "alice@icloud.com", "ab\ncd", user, sizeof(user), &failure) != 0);
	CHECK(failure.result == KL_ONLINE_BAD_PASSWORD);
	CHECK(ac_apple_check(&imap, "alice@icloud.com", "ab\tcd", user, sizeof(user), &failure) != 0);
	CHECK(failure.result == KL_ONLINE_BAD_PASSWORD);
	CHECK(ac_apple_check(&imap, "alice@icloud.com", "ab\x7f" "cd", user, sizeof(user), &failure) != 0);
	CHECK(failure.result == KL_ONLINE_BAD_PASSWORD);
	CHECK(ac_apple_check(&imap, "alice@icloud.com", "p\xc3\xa4" "ss", user, sizeof(user), &failure) != 0);
	CHECK(failure.result == KL_ONLINE_BAD_PASSWORD);
	CHECK(ac_apple_check(&imap, "alice@icloud.com", "", user, sizeof(user), &failure) != 0);
	CHECK(failure.result == KL_ONLINE_BAD_PASSWORD);
	CHECK(ac_apple_check(&imap, "no-at-sign", "abcd-efgh", user, sizeof(user), &failure) != 0);
	CHECK(failure.result == KL_ONLINE_BAD_PASSWORD);
	CHECK(ac_apple_check(&imap, "@icloud.com", "abcd-efgh", user, sizeof(user), &failure) != 0);
	CHECK(failure.result == KL_ONLINE_BAD_PASSWORD);
	CHECK(ac_apple_check(&imap, "alice@", "abcd-efgh", user, sizeof(user), &failure) != 0);
	CHECK(failure.result == KL_ONLINE_BAD_PASSWORD);
	CHECK(read_int_field(stats_file, "connections") == before_conns);

	/* Verifies worker.c rejects an embedded NUL inside JOB_PASSWORD SECRET as BAD_PASSWORD without connecting. */
	CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
	(void)fflush(stdout);
	child = fork();
	if (child == 0) {
		(void)close(pair[0]);
		_exit(ac_worker_run(pair[1]));
	}
	(void)close(pair[1]);
	acp_begin(&writer, req, sizeof(req), ACP_OP_JOB_PASSWORD, 77U);
	acp_put_text(&writer, ACP_TAG_ADDRESS, "alice@icloud.com");
	acp_put_bytes(&writer, ACP_TAG_SECRET, "ab\0cd", 5U);
	length = acp_end(&writer);
	CHECK(length != 0U && send_bytes(pair[0], req, length) == 0);
	CHECK(read_frame(pair[0], &frame) == 0);
	CHECK(frame.header.op == ACP_OP_JOB_RESULT && frame.header.request == 77U);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_BAD_PASSWORD);
	(void)close(pair[0]);
	CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
	CHECK(read_int_field(stats_file, "connections") == before_conns);
}

/* Direct IMAP TLS checks against accountd-stub-imap.py and bad-cert/closed endpoints. */
static void
run_imap(
	unsigned imap_port,
	const char *ca_file,
	const char *mode_file,
	const char *stats_file,
	unsigned wrong_port,
	unsigned expired_port,
	unsigned unknown_port,
	unsigned closed_port)
{
	struct ac_endpoint imap;
	struct ac_endpoint bad_ep;
	struct ac_failure failure;
	char user[256];
	char accepted_pass[256];
	int c0;
	int l0;

	imap.host = "127.0.0.1";
	imap.port = imap_port;
	imap.path = NULL;
	imap.ca_file = ca_file;

	/* 1. Passes on local-part before '@' with original password (attempt 1). */
	c0 = read_int_field(stats_file, "connections");
	l0 = read_int_field(stats_file, "saw_logout");
	write_file_text(mode_file, "{\"mode\":\"accept\",\"expected_user\":\"alice\",\"expected_password\":\"pw-local-1\"}");
	CHECK(ac_apple_check_ex(&imap, "alice@icloud.com", "pw-local-1", user, sizeof(user), accepted_pass, sizeof(accepted_pass), &failure) == 0);
	CHECK(strcmp(user, "alice") == 0);
	CHECK(strcmp(accepted_pass, "pw-local-1") == 0);
	CHECK(read_int_field(stats_file, "connections") == c0 + 1);
	CHECK(read_int_field(stats_file, "saw_logout") == l0 + 1);

	/* 2. Passes on full address with original password (attempt 2). */
	c0 = read_int_field(stats_file, "connections");
	write_file_text(mode_file, "{\"mode\":\"accept\",\"expected_user\":\"alice@icloud.com\",\"expected_password\":\"pw-full-2\"}");
	CHECK(ac_apple_check_ex(&imap, "alice@icloud.com", "pw-full-2", user, sizeof(user), accepted_pass, sizeof(accepted_pass), &failure) == 0);
	CHECK(strcmp(user, "alice@icloud.com") == 0);
	CHECK(strcmp(accepted_pass, "pw-full-2") == 0);
	CHECK(read_int_field(stats_file, "connections") == c0 + 2);

	/* 3. Passes on local-part with spaces stripped (attempt 3). */
	c0 = read_int_field(stats_file, "connections");
	write_file_text(mode_file, "{\"mode\":\"accept\",\"expected_user\":\"alice\",\"expected_password\":\"pwstrip3\"}");
	CHECK(ac_apple_check_ex(&imap, "alice@icloud.com", "pw st rip 3", user, sizeof(user), accepted_pass, sizeof(accepted_pass), &failure) == 0);
	CHECK(strcmp(user, "alice") == 0);
	CHECK(strcmp(accepted_pass, "pwstrip3") == 0);
	CHECK(read_int_field(stats_file, "connections") == c0 + 3);

	/* 4. Passes on full address with spaces stripped (attempt 4). */
	c0 = read_int_field(stats_file, "connections");
	write_file_text(mode_file, "{\"mode\":\"accept\",\"expected_user\":\"alice@icloud.com\",\"expected_password\":\"pwstrip4\"}");
	CHECK(ac_apple_check_ex(&imap, "alice@icloud.com", "pw st rip 4", user, sizeof(user), accepted_pass, sizeof(accepted_pass), &failure) == 0);
	CHECK(strcmp(user, "alice@icloud.com") == 0);
	CHECK(strcmp(accepted_pass, "pwstrip4") == 0);
	CHECK(read_int_field(stats_file, "connections") == c0 + 4);

	/* 5. Refuses all (with spaces -> stops at exactly 4 connections). */
	c0 = read_int_field(stats_file, "connections");
	write_file_text(mode_file, "{\"mode\":\"reject_all\"}");
	CHECK(ac_apple_check(&imap, "alice@icloud.com", "wrong pass word", user, sizeof(user), &failure) != 0);
	CHECK(failure.result == KL_ONLINE_BAD_PASSWORD);
	CHECK(read_int_field(stats_file, "connections") == c0 + 4);

	/* 6. Refuses all via a1 BAD (without spaces -> stops at exactly 2 connections). */
	c0 = read_int_field(stats_file, "connections");
	write_file_text(mode_file, "{\"mode\":\"bad_all\"}");
	CHECK(ac_apple_check(&imap, "alice@icloud.com", "wrong-no-space", user, sizeof(user), &failure) != 0);
	CHECK(failure.result == KL_ONLINE_BAD_PASSWORD);
	CHECK(read_int_field(stats_file, "connections") == c0 + 2);

	/* 7. Spaces-only password does not retry an empty stripped password (stops at 2). */
	c0 = read_int_field(stats_file, "connections");
	write_file_text(mode_file, "{\"mode\":\"reject_all\"}");
	CHECK(ac_apple_check(&imap, "alice@icloud.com", "   ", user, sizeof(user), &failure) != 0);
	CHECK(failure.result == KL_ONLINE_BAD_PASSWORD);
	CHECK(read_int_field(stats_file, "connections") == c0 + 2);

	/* 8. Password containing '"' and '\' is properly escaped for IMAP quoted-string. */
	c0 = read_int_field(stats_file, "connections");
	write_file_text(mode_file, "{\"mode\":\"accept\",\"expected_user\":\"alice\",\"expected_password\":\"q\\\"b\\\\c\\\"d\\\\\"}");
	CHECK(ac_apple_check_ex(&imap, "alice@icloud.com", "q\"b\\c\"d\\", user, sizeof(user), accepted_pass, sizeof(accepted_pass), &failure) == 0);
	CHECK(strcmp(user, "alice") == 0);
	CHECK(strcmp(accepted_pass, "q\"b\\c\"d\\") == 0);
	CHECK(read_int_field(stats_file, "bad_syntax") == 0);
	CHECK(read_int_field(stats_file, "connections") == c0 + 1);

	/* 9. Exact 8 KiB greeting line passes; 8 KiB + 1 byte fails with SERVER on 1st attempt. */
	c0 = read_int_field(stats_file, "connections");
	write_file_text(mode_file, "{\"mode\":\"long_line_ok\",\"expected_user\":\"alice\",\"expected_password\":\"pw-8k\"}");
	CHECK(ac_apple_check(&imap, "alice@icloud.com", "pw-8k", user, sizeof(user), &failure) == 0);
	CHECK(read_int_field(stats_file, "connections") == c0 + 1);

	c0 = read_int_field(stats_file, "connections");
	write_file_text(mode_file, "{\"mode\":\"long_line_over\"}");
	CHECK(ac_apple_check(&imap, "alice@icloud.com", "pw-8k-over", user, sizeof(user), &failure) != 0);
	CHECK(failure.result == KL_ONLINE_SERVER);
	CHECK(read_int_field(stats_file, "connections") == c0 + 1);

	/* 10. Exact 100 lines pass; 101 lines fail with SERVER on 1st attempt. */
	c0 = read_int_field(stats_file, "connections");
	write_file_text(mode_file, "{\"mode\":\"many_lines_ok\"}");
	CHECK(ac_apple_check(&imap, "alice@icloud.com", "pw-100", user, sizeof(user), &failure) == 0);
	CHECK(read_int_field(stats_file, "connections") == c0 + 1);

	c0 = read_int_field(stats_file, "connections");
	write_file_text(mode_file, "{\"mode\":\"many_lines_over\"}");
	CHECK(ac_apple_check(&imap, "alice@icloud.com", "pw-101", user, sizeof(user), &failure) != 0);
	CHECK(failure.result == KL_ONLINE_SERVER);
	CHECK(read_int_field(stats_file, "connections") == c0 + 1);

	/* 11. * BYE greeting, non-OK greeting, mid-stream disconnects and unexpected '+' -> SERVER. */
	write_file_text(mode_file, "{\"mode\":\"bye_greeting\"}");
	CHECK(ac_apple_check(&imap, "alice@icloud.com", "pw-bye", user, sizeof(user), &failure) != 0);
	CHECK(failure.result == KL_ONLINE_SERVER);

	write_file_text(mode_file, "{\"mode\":\"bad_greeting\"}");
	CHECK(ac_apple_check(&imap, "alice@icloud.com", "pw-badg", user, sizeof(user), &failure) != 0);
	CHECK(failure.result == KL_ONLINE_SERVER);

	write_file_text(mode_file, "{\"mode\":\"drop_greeting\"}");
	CHECK(ac_apple_check(&imap, "alice@icloud.com", "pw-drop1", user, sizeof(user), &failure) != 0);
	CHECK(failure.result == KL_ONLINE_SERVER);

	write_file_text(mode_file, "{\"mode\":\"drop_after_greeting\"}");
	CHECK(ac_apple_check(&imap, "alice@icloud.com", "pw-drop2", user, sizeof(user), &failure) != 0);
	CHECK(failure.result == KL_ONLINE_SERVER);

	write_file_text(mode_file, "{\"mode\":\"unexpected_cont\"}");
	CHECK(ac_apple_check(&imap, "alice@icloud.com", "pw-cont", user, sizeof(user), &failure) != 0);
	CHECK(failure.result == KL_ONLINE_SERVER);

	/* 12. Connection refused and TLS verification failures -> OFFLINE. */
	bad_ep = imap;
	bad_ep.port = closed_port;
	CHECK(ac_apple_check(&bad_ep, "alice@icloud.com", "pw-closed", user, sizeof(user), &failure) != 0);
	CHECK(failure.result == KL_ONLINE_OFFLINE);

	bad_ep.port = wrong_port;
	CHECK(ac_apple_check(&bad_ep, "alice@icloud.com", "pw-wrong", user, sizeof(user), &failure) != 0);
	CHECK(failure.result == KL_ONLINE_OFFLINE);

	bad_ep.port = expired_port;
	CHECK(ac_apple_check(&bad_ep, "alice@icloud.com", "pw-exp", user, sizeof(user), &failure) != 0);
	CHECK(failure.result == KL_ONLINE_OFFLINE);

	bad_ep.port = unknown_port;
	CHECK(ac_apple_check(&bad_ep, "alice@icloud.com", "pw-unk", user, sizeof(user), &failure) != 0);
	CHECK(failure.result == KL_ONLINE_OFFLINE);
}

/* Verifies a silent IMAP server after TLS hits the 30-second deadline and returns SERVER. */
static void
run_silent(
	unsigned imap_port,
	const char *ca_file,
	const char *mode_file,
	const char *stats_file)
{
	struct ac_endpoint imap;
	struct ac_failure failure;
	char user[256];
	int64_t start;
	int64_t elapsed;
	int c0;

	imap.host = "127.0.0.1";
	imap.port = imap_port;
	imap.path = NULL;
	imap.ca_file = ca_file;

	c0 = read_int_field(stats_file, "connections");
	write_file_text(mode_file, "{\"mode\":\"silent_login\"}");
	start = ac_clock_now_ms();
	CHECK(ac_apple_check(&imap, "alice@icloud.com", "pw-silent", user, sizeof(user), &failure) != 0);
	elapsed = ac_clock_now_ms() - start;
	CHECK(failure.result == KL_ONLINE_SERVER);
	CHECK(elapsed >= 25000 && elapsed <= 40000);
	CHECK(read_int_field(stats_file, "connections") == c0 + 1);
}

/* End-to-end daemon tests: SERVICES, Apple SIGN_IN, Apple rejected, SET_USES, and REMOVE. */
static void
run_daemon(
	const char *program,
	const char *base,
	const char *imap_mode,
	const char *imap_stats,
	const char *oauth_mode,
	const char *oauth_stats)
{
	static struct listed list[17];
	static unsigned char raw[ACP_FRAME_MAX];
	struct daemon daemon;
	struct frame frame;
	struct frame other_frame;
	struct ac_user vault_user;
	const struct ac_account *bob;
	struct acp_writer writer;
	char apple_id[33];
	char apple2_id[33];
	char ms_id[33];
	char users_dir[1200];
	char addr_buf[64];
	char mode_json[512];
	long long services;
	uint64_t serial1;
	uint64_t serial2;
	uint64_t ms_serial;
	unsigned changed;
	int64_t before_remove;
	int64_t remove_elapsed;
	int c0;
	int o0;
	int watcher;
	int client;
	int aux;
	size_t length;
	unsigned i;

	if (start_daemon(&daemon, program, base) != 0)
		return;
	(void)snprintf(users_dir, sizeof(users_dir), "%s/users", daemon.directory);

	watcher = connect_daemon(daemon.socket);
	client = connect_daemon(daemon.socket);
	CHECK(watcher >= 0 && client >= 0);

	/* 1. LIST advertises Apple and the services that have a client identifier. */
	services = -1;
	CHECK(list_accounts(watcher, -1, list, 17U, &services, NULL) == 0);
	CHECK(services == ((1LL << KL_ONLINE_SERVICE_MICROSOFT_WORK) | (1LL << KL_ONLINE_SERVICE_MICROSOFT_PERSONAL) |
			   (1LL << KL_ONLINE_SERVICE_GOOGLE) | (1LL << KL_ONLINE_SERVICE_APPLE)));

	/* 2. Apple SIGN_IN rejects storage bit and control/UTF-8 passwords without contacting IMAP. */
	c0 = read_int_field(imap_stats, "connections");
	sign_in_apple_call(client, NULL, KL_ONLINE_USE_MAIL | KL_ONLINE_USE_STORAGE, "Alice@iCloud.com", "pw-good-1", 9U, &frame, NULL);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_FAILED);
	sign_in_apple_call(client, NULL, KL_ONLINE_USE_MAIL, "Alice@iCloud.com", "bad\rpw", 6U, &frame, NULL);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_BAD_PASSWORD);
	sign_in_apple_call(client, NULL, KL_ONLINE_USE_MAIL, "Alice@iCloud.com", "bad\0pw", 6U, &frame, NULL);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_BAD_PASSWORD);
	sign_in_apple_call(client, NULL, KL_ONLINE_USE_MAIL, "Alice@iCloud.com", "p\xc3\xa4" "ss", 5U, &frame, NULL);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_BAD_PASSWORD);
	CHECK(read_int_field(imap_stats, "connections") == c0);

	/* 3. Apple SIGN_IN adds an account using accepted user + accepted space-stripped password. */
	write_file_text(imap_mode, "{\"mode\":\"accept\",\"expected_user\":\"Alice@iCloud.com\",\"expected_password\":\"applepw1\"}");
	sign_in_apple_call(client, NULL, KL_ONLINE_USE_MAIL, "Alice@iCloud.com", "apple pw 1", 10U, &frame, NULL);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_OK);
	CHECK(text_of(frame.body, frame.length, ACP_TAG_ID, apple_id, sizeof(apple_id)) == 1);

	/* Watcher gets CHANGED, and LIST shows Apple account with name == address and offered == MAIL|CALENDAR. */
	CHECK(read_frame(watcher, &frame) == 0 && frame.header.op == ACP_OP_CHANGED);
	CHECK(list_accounts(watcher, -1, list, 17U, &services, NULL) == 1);
	CHECK(strcmp(list[0].id, apple_id) == 0);
	CHECK(list[0].service == KL_ONLINE_SERVICE_APPLE);
	CHECK(list[0].uses == KL_ONLINE_USE_MAIL);
	CHECK(list[0].offered == (KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR));
	CHECK(list[0].state == KL_ONLINE_OK);
	CHECK(strcmp(list[0].address, "Alice@iCloud.com") == 0);
	CHECK(strcmp(list[0].name, "Alice@iCloud.com") == 0);

	/* Decrypts vault file to prove subject is lowercased address and stored password is the accepted variant. */
	memset(&vault_user, 0, sizeof(vault_user));
	CHECK(read_vault_file(daemon.directory, &vault_user) == 0);
	CHECK(vault_user.account_count == 1U);
	if (vault_user.account_count == 1U) {
		CHECK(strcmp(vault_user.accounts[0].subject, "alice@icloud.com") == 0);
		CHECK(strcmp(vault_user.accounts[0].user, "Alice@iCloud.com") == 0);
		CHECK(strcmp(vault_user.accounts[0].secret, "applepw1") == 0);
	}
	ac_user_free(&vault_user);

	/* TOKEN returns accepted password and accepted user name. */
	token_call(client, apple_id, KL_ONLINE_USE_MAIL, 0U, &frame, NULL);
	CHECK(frame.header.op == ACP_OP_SECRET);
	CHECK(holds(frame.body, frame.length, ACP_TAG_SECRET, "applepw1", 8U));
	CHECK(holds(frame.body, frame.length, ACP_TAG_USER, "Alice@iCloud.com", 16U));
	CHECK(number_of(frame.body, frame.length, ACP_TAG_PASSWORD) == 1);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_VALID) == 0);
	serial1 = 0U;
	CHECK(u64_of(frame.body, frame.length, ACP_TAG_SERIAL, &serial1) == 1 && serial1 != 0U);

	/* 4. Upsert by lowercased address updates existing account instead of adding a duplicate. */
	write_file_text(imap_mode, "{\"mode\":\"accept\",\"expected_user\":\"alice\",\"expected_password\":\"apple\\\"pw\\\\2\"}");
	sign_in_apple_call(client, NULL, KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR, "alice@icloud.com", "apple\"pw\\2", 10U, &frame, NULL);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_OK);
	CHECK(holds(frame.body, frame.length, ACP_TAG_ID, apple_id, 32U));
	CHECK(read_frame(watcher, &frame) == 0 && frame.header.op == ACP_OP_CHANGED);
	CHECK(list_accounts(watcher, -1, list, 17U, NULL, NULL) == 1);
	CHECK(list[0].uses == (KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR));

	/* Re-sign-in with wrong address returns OTHER_ACCOUNT without contacting IMAP. */
	c0 = read_int_field(imap_stats, "connections");
	sign_in_apple_call(client, apple_id, KL_ONLINE_USE_MAIL, "bob@icloud.com", "other-pw", 8U, &frame, NULL);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_OTHER_ACCOUNT);
	CHECK(read_int_field(imap_stats, "connections") == c0);

	/* 5. Apple rejected: when IMAP accepts -> SERVER (300s) and 2nd reject within 5 min skips IMAP. */
	token_call(client, apple_id, KL_ONLINE_USE_MAIL, 0U, &frame, NULL);
	CHECK(frame.header.op == ACP_OP_SECRET);
	serial1 = 0U;
	CHECK(u64_of(frame.body, frame.length, ACP_TAG_SERIAL, &serial1) == 1 && serial1 != 0U);

	c0 = read_int_field(imap_stats, "connections");
	token_call(client, apple_id, KL_ONLINE_USE_MAIL, serial1, &frame, NULL);
	CHECK(frame.header.op == ACP_OP_END);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_SERVER);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RETRY_AFTER) == 300);
	CHECK(read_int_field(imap_stats, "connections") == c0 + 1);

	/* Immediate second rejection of the same serial hits the 5-minute cooldown without calling IMAP. */
	token_call(client, apple_id, KL_ONLINE_USE_MAIL, serial1, &frame, NULL);
	CHECK(frame.header.op == ACP_OP_END);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_SERVER);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RETRY_AFTER) == 300);
	CHECK(read_int_field(imap_stats, "connections") == c0 + 1);

	/* Normal TOKEN (rejected == 0) still hands out the valid password. */
	token_call(client, apple_id, KL_ONLINE_USE_MAIL, 0U, &frame, NULL);
	CHECK(frame.header.op == ACP_OP_SECRET);
	CHECK(holds(frame.body, frame.length, ACP_TAG_SECRET, "apple\"pw\\2", 10U));

	/* 6. Apple rejected: when IMAP refuses -> SIGN_IN, password wiped on disk and CHANGED sent. */
	write_file_text(imap_mode, "{\"mode\":\"accept\",\"expected_user\":\"bob\",\"expected_password\":\"bobpw-init\"}");
	sign_in_apple_call(client, NULL, KL_ONLINE_USE_MAIL, "bob@icloud.com", "bobpw-init", 10U, &frame, NULL);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_OK);
	CHECK(text_of(frame.body, frame.length, ACP_TAG_ID, apple2_id, sizeof(apple2_id)) == 1);
	CHECK(read_frame(watcher, &frame) == 0 && frame.header.op == ACP_OP_CHANGED);
	CHECK(list_accounts(watcher, -1, list, 17U, NULL, NULL) == 2);

	token_call(client, apple2_id, KL_ONLINE_USE_MAIL, 0U, &frame, NULL);
	CHECK(frame.header.op == ACP_OP_SECRET);
	serial2 = 0U;
	CHECK(u64_of(frame.body, frame.length, ACP_TAG_SERIAL, &serial2) == 1 && serial2 != 0U);

	write_file_text(imap_mode, "{\"mode\":\"reject_all\"}");
	token_call(client, apple2_id, KL_ONLINE_USE_MAIL, serial2, &frame, NULL);
	CHECK(frame.header.op == ACP_OP_END);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_SIGN_IN);
	CHECK(read_frame(watcher, &frame) == 0 && frame.header.op == ACP_OP_CHANGED);
	CHECK(list_accounts(watcher, -1, list, 17U, NULL, NULL) == 2);
	CHECK(list[1].state == KL_ONLINE_SIGN_IN);

	/* Decrypts vault file to verify bob's password was wiped and state is SIGN_IN. */
	memset(&vault_user, 0, sizeof(vault_user));
	CHECK(read_vault_file(daemon.directory, &vault_user) == 0);
	CHECK(vault_user.account_count == 2U);
	if (vault_user.account_count == 2U) {
		bob = ac_account_find(&vault_user, apple2_id);
		CHECK(bob != NULL && bob->state == KL_ONLINE_SIGN_IN && bob->secret[0] == '\0');
	}
	ac_user_free(&vault_user);

	/* Re-sign-in by id restores bob to OK. */
	write_file_text(imap_mode, "{\"mode\":\"accept\",\"expected_user\":\"bob\",\"expected_password\":\"bobpw-new\"}");
	sign_in_apple_call(client, apple2_id, KL_ONLINE_USE_MAIL, NULL, "bobpw-new", 9U, &frame, NULL);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_OK);
	CHECK(holds(frame.body, frame.length, ACP_TAG_ID, apple2_id, 32U));
	CHECK(read_frame(watcher, &frame) == 0 && frame.header.op == ACP_OP_CHANGED);
	CHECK(list_accounts(watcher, -1, list, 17U, NULL, NULL) == 2);

	/* 7. Sign-in cancellation via ACP_OP_CANCEL and 2nd sign-in superseding 1st. */
	write_file_text(imap_mode, "{\"mode\":\"accept\",\"expected_user\":\"carol\",\"expected_password\":\"carolpw\",\"delay_ms\":2000}");
	acp_begin(&writer, raw, sizeof(raw), ACP_OP_SIGN_IN, 5100U);
	acp_put_u32(&writer, ACP_TAG_SERVICE, KL_ONLINE_SERVICE_APPLE);
	acp_put_u32(&writer, ACP_TAG_USES, KL_ONLINE_USE_MAIL);
	acp_put_text(&writer, ACP_TAG_ADDRESS, "carol@icloud.com");
	acp_put_bytes(&writer, ACP_TAG_SECRET, "carolpw", 7U);
	length = acp_end(&writer);
	CHECK(send_bytes(client, raw, length) == 0);
	sleep_ms(100);
	acp_begin(&writer, raw, sizeof(raw), ACP_OP_CANCEL, 5100U);
	length = acp_end(&writer);
	CHECK(send_bytes(client, raw, length) == 0);
	CHECK(read_frame_timeout(client, &frame, 1000) == 0);
	CHECK(frame.header.op == ACP_OP_END && frame.header.request == 5100U);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_CANCELLED);

	/* Second sign-in cancels first sign-in with CANCELLED and succeeds. */
	aux = connect_daemon(daemon.socket);
	CHECK(aux >= 0);
	acp_begin(&writer, raw, sizeof(raw), ACP_OP_SIGN_IN, 5101U);
	acp_put_u32(&writer, ACP_TAG_SERVICE, KL_ONLINE_SERVICE_APPLE);
	acp_put_u32(&writer, ACP_TAG_USES, KL_ONLINE_USE_MAIL);
	acp_put_text(&writer, ACP_TAG_ADDRESS, "carol@icloud.com");
	acp_put_bytes(&writer, ACP_TAG_SECRET, "carolpw", 7U);
	length = acp_end(&writer);
	CHECK(send_bytes(client, raw, length) == 0);
	sleep_ms(100);
	write_file_text(imap_mode, "{\"mode\":\"accept\",\"expected_user\":\"dave\",\"expected_password\":\"davepw\"}");
	sign_in_apple_call(aux, NULL, KL_ONLINE_USE_MAIL, "dave@icloud.com", "davepw", 6U, &other_frame, NULL);
	CHECK(number_of(other_frame.body, other_frame.length, ACP_TAG_RESULT) == KL_ONLINE_OK);
	CHECK(read_frame_timeout(client, &frame, 1000) == 0);
	CHECK(frame.header.op == ACP_OP_END && frame.header.request == 5101U);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_CANCELLED);
	(void)close(aux);
	CHECK(read_frame(watcher, &frame) == 0 && frame.header.op == ACP_OP_CHANGED);
	CHECK(list_accounts(watcher, -1, list, 17U, NULL, NULL) == 3);

	/* Remove dave cleanly so we proceed with a clean set. */
	remove_call(client, list[2].id, &frame, NULL);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_OK);
	CHECK(read_frame(watcher, &frame) == 0 && frame.header.op == ACP_OP_CHANGED);
	CHECK(list_accounts(watcher, -1, list, 17U, NULL, NULL) == 2);

	/* 8. SET_USES: decrease, increase covered, increase uncovered (SIGN_IN), 0, unsupported bit, rollback. */
	CHECK(seed_oauth_account(daemon.directory,
				 KL_ONLINE_SERVICE_MICROSOFT_WORK,
				 KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR,
				 "ms@example.com",
				 "openid profile offline_access User.Read Mail.ReadWrite Mail.Send Calendars.ReadWrite",
				 "rt-ms-apple-test",
				 ms_id) == 0);
	/* Reload state via LIST so daemon picks up seeded OAuth account. */
	changed = 0U;
	CHECK(list_accounts(watcher, -1, list, 17U, NULL, &changed) == 3);

	/* Prime the cached OAuth access token first so we verify SET_USES keeps the cached token. */
	write_file_text(oauth_mode, "{\"mode\":\"ok\"}");
	o0 = read_int_field(oauth_stats, "count");
	token_call(client, ms_id, KL_ONLINE_USE_MAIL, 0U, &frame, NULL);
	CHECK(frame.header.op == ACP_OP_SECRET);
	ms_serial = 0U;
	CHECK(u64_of(frame.body, frame.length, ACP_TAG_SERIAL, &ms_serial) == 1 && ms_serial != 0U);
	CHECK(read_int_field(oauth_stats, "count") == o0 + 1);

	/* Offered bit check: Apple refuses STORAGE -> FAILED. */
	set_uses_call(client, apple_id, KL_ONLINE_USE_MAIL | KL_ONLINE_USE_STORAGE, &frame, NULL);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_FAILED);

	/* Decrease: MAIL|CALENDAR -> MAIL succeeds, broadcasts CHANGED, keeps cached token. */
	set_uses_call(client, ms_id, KL_ONLINE_USE_MAIL, &frame, NULL);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_OK);
	CHECK(read_frame(watcher, &frame) == 0 && frame.header.op == ACP_OP_CHANGED);
	CHECK(list_accounts(watcher, -1, list, 17U, NULL, NULL) == 3);
	token_call(client, ms_id, KL_ONLINE_USE_CALENDAR, 0U, &frame, NULL);
	CHECK(frame.header.op == ACP_OP_END && number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_USE_OFF);
	token_call(client, ms_id, KL_ONLINE_USE_MAIL, 0U, &frame, NULL);
	CHECK(frame.header.op == ACP_OP_SECRET && u64_of(frame.body, frame.length, ACP_TAG_SERIAL, &serial1) == 1 && serial1 == ms_serial);
	CHECK(read_int_field(oauth_stats, "count") == o0 + 1);

	/* Increase (covered by scopes): MAIL -> MAIL|CALENDAR succeeds and reuses same cached token! */
	set_uses_call(client, ms_id, KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR, &frame, NULL);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_OK);
	CHECK(read_frame(watcher, &frame) == 0 && frame.header.op == ACP_OP_CHANGED);
	CHECK(list_accounts(watcher, -1, list, 17U, NULL, NULL) == 3);
	token_call(client, ms_id, KL_ONLINE_USE_CALENDAR, 0U, &frame, NULL);
	CHECK(frame.header.op == ACP_OP_SECRET && u64_of(frame.body, frame.length, ACP_TAG_SERIAL, &serial1) == 1 && serial1 == ms_serial);
	CHECK(read_int_field(oauth_stats, "count") == o0 + 1);

	/* Increase (NOT covered by scopes): adding STORAGE returns SIGN_IN without modifying account. */
	set_uses_call(client, ms_id, KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR | KL_ONLINE_USE_STORAGE, &frame, NULL);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_SIGN_IN);
	CHECK(list_accounts(watcher, -1, list, 17U, NULL, NULL) == 3);
	for (i = 0U; i < 3U; i++) {
		if (strcmp(list[i].id, ms_id) == 0)
			CHECK(list[i].uses == (KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR));
	}

	/* 0 (all uses off) is allowed and preserves cached token when re-enabled. */
	set_uses_call(client, ms_id, 0U, &frame, NULL);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_OK);
	CHECK(read_frame(watcher, &frame) == 0 && frame.header.op == ACP_OP_CHANGED);
	CHECK(list_accounts(watcher, -1, list, 17U, NULL, NULL) == 3);
	token_call(client, ms_id, KL_ONLINE_USE_MAIL, 0U, &frame, NULL);
	CHECK(frame.header.op == ACP_OP_END && number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_USE_OFF);
	set_uses_call(client, ms_id, KL_ONLINE_USE_MAIL, &frame, NULL);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_OK);
	CHECK(read_frame(watcher, &frame) == 0 && frame.header.op == ACP_OP_CHANGED);
	CHECK(list_accounts(watcher, -1, list, 17U, NULL, NULL) == 3);
	token_call(client, ms_id, KL_ONLINE_USE_MAIL, 0U, &frame, NULL);
	CHECK(frame.header.op == ACP_OP_SECRET && u64_of(frame.body, frame.length, ACP_TAG_SERIAL, &serial1) == 1 && serial1 == ms_serial);

	/* 9. Save failure rollback on SET_USES and REMOVE leaves memory intact (skip if root). */
	if (geteuid() != 0) {
		CHECK(chmod(users_dir, 0500) == 0);
		set_uses_call(client, ms_id, 0U, &frame, NULL);
		CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_FAILED);
		remove_call(client, ms_id, &frame, NULL);
		CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_FAILED);
		CHECK(chmod(users_dir, 0700) == 0);

		/* Account and its cached token must still be intact in memory. */
		CHECK(list_accounts(watcher, -1, list, 17U, NULL, NULL) == 3);
		token_call(client, ms_id, KL_ONLINE_USE_MAIL, 0U, &frame, NULL);
		CHECK(frame.header.op == ACP_OP_SECRET && u64_of(frame.body, frame.length, ACP_TAG_SERIAL, &serial1) == 1 && serial1 == ms_serial);
	}

	/* 10. REMOVE during an in-flight slow refresh cancels the job immediately, answers GONE, and leaves nothing in file or memory. */
	write_file_text(oauth_mode, "{\"mode\":\"ok\",\"delay_ms\":4000}");
	o0 = read_int_field(oauth_stats, "count");
	aux = connect_daemon(daemon.socket);
	CHECK(aux >= 0);

	/* Reject current ms_serial so a slow OAuth refresh job launches on the stub. */
	acp_begin(&writer, raw, sizeof(raw), ACP_OP_TOKEN, 6100U);
	acp_put_text(&writer, ACP_TAG_ID, ms_id);
	acp_put_u32(&writer, ACP_TAG_USES, KL_ONLINE_USE_MAIL);
	acp_put_u64(&writer, ACP_TAG_SERIAL, ms_serial);
	length = acp_end(&writer);
	CHECK(send_bytes(aux, raw, length) == 0);
	CHECK(wait_stat_at_least(oauth_stats, "count", o0 + 1, 5000));

	/* Now remove ms_id while the 4-second refresh is in flight; aux MUST get GONE promptly (< 1000ms)! */
	before_remove = ac_clock_now_ms();
	remove_call(client, ms_id, &frame, NULL);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_OK);
	CHECK(read_frame_timeout(aux, &other_frame, 1000) == 0);
	remove_elapsed = ac_clock_now_ms() - before_remove;
	CHECK(other_frame.header.op == ACP_OP_END && other_frame.header.request == 6100U);
	CHECK(number_of(other_frame.body, other_frame.length, ACP_TAG_RESULT) == KL_ONLINE_GONE);
	CHECK(remove_elapsed < 1500);
	(void)close(aux);

	/* Watcher gets CHANGED and LIST drops ms_id while keeping both Apple accounts intact. */
	CHECK(read_frame(watcher, &frame) == 0 && frame.header.op == ACP_OP_CHANGED);
	CHECK(list_accounts(watcher, -1, list, 17U, NULL, NULL) == 2);

	/* Wait past the 4-second stub response to prove any late worker output is discarded and never saved. */
	sleep_ms(4300);
	CHECK(list_accounts(watcher, -1, list, 17U, NULL, NULL) == 2);
	token_call(client, ms_id, KL_ONLINE_USE_MAIL, 0U, &frame, NULL);
	CHECK(frame.header.op == ACP_OP_END && number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_GONE);

	/* Decrypt the user's vault file directly to prove ms_id and its secrets are completely absent. */
	memset(&vault_user, 0, sizeof(vault_user));
	CHECK(read_vault_file(daemon.directory, &vault_user) == 0);
	CHECK(vault_user.account_count == 2U);
	CHECK(ac_account_find(&vault_user, ms_id) == NULL);
	ac_user_free(&vault_user);

	/* Remove the first Apple account (index 0) and confirm index 1 shifts cleanly with its password intact. */
	remove_call(client, apple_id, &frame, NULL);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_OK);
	CHECK(read_frame(watcher, &frame) == 0 && frame.header.op == ACP_OP_CHANGED);
	CHECK(list_accounts(watcher, -1, list, 17U, NULL, NULL) == 1);
	CHECK(strcmp(list[0].id, apple2_id) == 0);
	token_call(client, apple2_id, KL_ONLINE_USE_MAIL, 0U, &frame, NULL);
	CHECK(frame.header.op == ACP_OP_SECRET && holds(frame.body, frame.length, ACP_TAG_SECRET, "bobpw-new", 9U));

	/* 11. FULL: fill up to 16 accounts, then confirm the 17th Apple SIGN_IN returns FULL without calling IMAP. */
	for (i = 1U; i < AC_ACCOUNTS_MAX; i++) {
		(void)snprintf(addr_buf, sizeof(addr_buf), "fill%u@icloud.com", i);
		(void)snprintf(mode_json, sizeof(mode_json),
			       "{\"mode\":\"accept\",\"expected_user\":\"fill%u\",\"expected_password\":\"fillpw-%u\"}",
			       i, i);
		write_file_text(imap_mode, mode_json);
		(void)snprintf(mode_json, sizeof(mode_json), "fillpw-%u", i);
		sign_in_apple_call(client, NULL, KL_ONLINE_USE_MAIL, addr_buf, mode_json, strlen(mode_json), &frame, NULL);
		CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_OK);
	}
	c0 = read_int_field(imap_stats, "connections");
	sign_in_apple_call(client, NULL, KL_ONLINE_USE_MAIL, "over17@icloud.com", "over17pw", 8U, &frame, NULL);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == KL_ONLINE_FULL);
	CHECK(read_int_field(imap_stats, "connections") == c0);

	(void)close(client);
	(void)close(watcher);
	stop_daemon(&daemon);
}

/* Dispatches one host test scenario. */
int
main(
	int argc,
	char **argv)
{
	(void)signal(SIGPIPE, SIG_IGN);
	if (argc == 6 && strcmp(argv[1], "unit") == 0) {
		run_unit((unsigned)strtoul(argv[2], NULL, 10), argv[3], argv[4], argv[5]);
	} else if (argc == 10 && strcmp(argv[1], "imap") == 0) {
		run_imap((unsigned)strtoul(argv[2], NULL, 10),
			 argv[3],
			 argv[4],
			 argv[5],
			 (unsigned)strtoul(argv[6], NULL, 10),
			 (unsigned)strtoul(argv[7], NULL, 10),
			 (unsigned)strtoul(argv[8], NULL, 10),
			 (unsigned)strtoul(argv[9], NULL, 10));
	} else if (argc == 6 && strcmp(argv[1], "silent") == 0) {
		run_silent((unsigned)strtoul(argv[2], NULL, 10), argv[3], argv[4], argv[5]);
	} else if (argc == 8 && strcmp(argv[1], "daemon") == 0) {
		run_daemon(argv[2], argv[3], argv[4], argv[5], argv[6], argv[7]);
	} else {
		return 2;
	}
	printf("%s: %u failures\n", argv[1], failures);
	return failures == 0U ? 0 : 1;
}
