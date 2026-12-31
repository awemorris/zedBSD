/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for accountd's store (userland/desktop/accountd/store.c, state.c
 * and ops.c), run as an ordinary user.
 *
 * The first scenario calls the store's functions directly; the others start
 * the daemon and speak its protocol.  Each scenario is one run of this
 * program:
 *
 *   direct BASE                  two users apart, a file removed under a
 *                                state, states dropped after a while, the
 *                                cached tokens, waiting requests, CHANGED
 *   secrets DAEMON BASE          named secrets and their limits
 *   accounts DAEMON SEED BASE    lists, tokens, CHANGED, a file taken away
 *   connections DAEMON BASE      frames in pieces, the clients of one user, a
 *                                client that does not read
 *   frame_timeout DAEMON BASE    incomplete frame timeouts with a short limit
 *   fuzz DAEMON BASE             100000 frames of a fixed random run
 *
 * The expected values are worked out from the design and the protocol's table:
 * results 1 (use off), 2 (sign in), 3 (offline), 5 (gone), 6 (failed) and 20
 * (cancelled); protocol errors 0, 1 (no such secret) and 2 (no room).  A
 * user's file is taken away by renaming it, which the daemon sees as it sees a
 * removal.
 */

#include "userland/desktop/accountd/ops.h"
#include "userland/desktop/accountd/protocol.h"
#include "userland/desktop/accountd/state.h"
#include "userland/desktop/accountd/store.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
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

/* How many expectations failed; the exit status reports it. */
static unsigned failures;

/* The last frame read, header and body. */
static unsigned char got_frame[ACP_FRAME_MAX];

/* What a frame read holds: its header and the body. */
struct frame {
	struct acp_header header;
	const unsigned char *body;
	size_t length;
};

/* Counts a failed expectation with its line and text. */
#define CHECK(condition)	check((condition) != 0, __LINE__, #condition)

/* Counts and reports one expectation. */
static void
check(
	int condition,
	int line,
	const char *text)
{
	if (!condition) {
		printf("line %d: %s\n", line, text);
		failures++;
	}
}

/* Sleeps a while. */
static void
sleep_milliseconds(
	int count)
{
	struct timespec pause_for;

	pause_for.tv_sec = count / 1000;
	pause_for.tv_nsec = (long)(count % 1000) * 1000000L;
	(void)nanosleep(&pause_for, NULL);
}

/* ---- frames ---- */

/* Reads exactly size bytes; 0, or -1 at the end, a failure or after five seconds. */
static int
read_all(
	int descriptor,
	unsigned char *bytes,
	size_t size)
{
	struct pollfd watched;
	size_t done;
	ssize_t got;

	done = 0;
	while (done < size) {
		watched.fd = descriptor;
		watched.events = POLLIN;
		watched.revents = 0;
		if (poll(&watched, 1, 5000) <= 0)
			return -1;
		got = read(descriptor, bytes + done, size - done);
		if (got <= 0)
			return -1;
		done += (size_t)got;
	}
	return 0;
}

/* Reads one frame; 0, or -1.  Its body passes the protocol's check. */
static int
read_frame(
	int descriptor,
	struct frame *frame)
{
	if (read_all(descriptor, got_frame, ACP_HEADER_SIZE) != 0)
		return -1;
	if (acp_header_read(got_frame, &frame->header) != 0)
		return -1;
	if (read_all(descriptor, got_frame + ACP_HEADER_SIZE, frame->header.length - ACP_HEADER_SIZE) != 0)
		return -1;
	frame->body = got_frame + ACP_HEADER_SIZE;
	frame->length = frame->header.length - ACP_HEADER_SIZE;
	CHECK(acp_check(frame->header.op, frame->body, frame->length) == 0);
	return 0;
}

/* The item of a tag in a body; 1 or 0. */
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

/* The number of an item, or -1 when there is none. */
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
	if (item.length == 4 && acp_u32(&item, &small) == 0)
		return (long long)small;
	if (item.length == 8 && acp_u64(&item, &wide) == 0)
		return (long long)wide;
	return -1;
}

/* Whether an item holds exactly these bytes. */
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

/* Builds a request; a NULL text, a negative uses or a serial of 0 (nothing refused) leaves the item out. */
static size_t
make(
	unsigned char *bytes,
	uint16_t op,
	uint32_t request,
	const char *id,
	long uses,
	uint64_t serial,
	const char *label,
	const void *secret,
	size_t size)
{
	struct acp_writer writer;

	acp_begin(&writer, bytes, ACP_FRAME_MAX, op, request);
	if (id != NULL)
		acp_put_text(&writer, ACP_TAG_ID, id);
	if (uses >= 0)
		acp_put_u32(&writer, ACP_TAG_USES, (uint32_t)uses);
	if (serial != 0)
		acp_put_u64(&writer, ACP_TAG_SERIAL, serial);
	if (label != NULL)
		acp_put_text(&writer, ACP_TAG_LABEL, label);
	if (secret != NULL)
		acp_put_bytes(&writer, ACP_TAG_SECRET, secret, size);
	return acp_end(&writer);
}

/* Sends a built frame; 0 or -1. */
static int
send_bytes(
	int descriptor,
	const unsigned char *bytes,
	size_t length)
{
	return send(descriptor, bytes, length, MSG_NOSIGNAL) == (ssize_t)length ? 0 : -1;
}

/* ---- the direct tests ---- */

/* A store with no client, on a users directory. */
static struct ac_store *
make_store(
	int users,
	const unsigned char *key)
{
	static struct ac_store store;
	size_t i;

	memset(&store, 0, sizeof(store));
	store.users = users;
	store.key = key;
	store.listener = -1;
	store.channel = -1;
	for (i = 0; i < AC_CONNECTIONS_MAX; i++)
		store.connections[i].descriptor = -1;
	return &store;
}

/* Runs one built request through op_run for a connection. */
static void
run(
	struct ac_store *store,
	struct ac_connection *connection,
	const unsigned char *bytes,
	size_t length)
{
	struct acp_header header;

	CHECK(acp_header_read(bytes, &header) == 0 && header.length == length);
	CHECK(acp_check(header.op, bytes + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE) == 0);
	op_run(store, connection, &header, bytes + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE);
}

/* Whether nothing waits to be read. */
static int
quiet(
	int descriptor)
{
	struct pollfd watched;

	watched.fd = descriptor;
	watched.events = POLLIN;
	watched.revents = 0;
	return poll(&watched, 1, 100) == 0;
}

/* Two uids see only their own, and a file taken away is not written back. */
static void
direct_states(
	int users,
	const unsigned char *key)
{
	struct ac_store *store;
	const struct ac_secret *secret;
	struct ac_live *mine;
	struct ac_live *other;
	struct timespec now;
	struct stat state;
	char name[32];
	char gone[40];
	uid_t uid;
	uid_t second;
	int left;

	store = make_store(users, key);
	uid = getuid();
	second = uid == 0 ? (uid_t)65534 : (uid_t)0;

	/* One secret each under one label. */
	CHECK(ac_live_get(store, uid, &mine) == 0);
	CHECK(ac_secret_put(&mine->user, "label", "first", 5) == 0);
	CHECK(ac_live_save(store, mine, 1) == 0);
	CHECK(ac_live_get(store, second, &other) == 0);
	CHECK(other != mine);
	CHECK(ac_secret_find(&other->user, "label") == NULL);
	CHECK(ac_secret_put(&other->user, "label", "second", 6) == 0);
	CHECK(ac_live_save(store, other, 1) == 0);
	ac_live_drop(store, uid);
	ac_live_drop(store, second);
	CHECK(ac_live_get(store, uid, &mine) == 0);
	secret = ac_secret_find(&mine->user, "label");
	CHECK(secret != NULL && secret->size == 5 && memcmp(secret->data, "first", 5) == 0);
	CHECK(ac_live_get(store, second, &other) == 0);
	secret = ac_secret_find(&other->user, "label");
	CHECK(secret != NULL && secret->size == 6 && memcmp(secret->data, "second", 6) == 0);

	/* The file goes while the state is held: the write is refused and nothing is made again. */
	(void)snprintf(name, sizeof(name), "%lu", (unsigned long)uid);
	(void)snprintf(gone, sizeof(gone), "%s.gone", name);
	CHECK(ac_live_get(store, uid, &mine) == 0);
	CHECK(renameat(users, name, users, gone) == 0);
	CHECK(ac_secret_put(&mine->user, "label", "third", 5) == 0);
	CHECK(ac_live_save(store, mine, 1) == ESTALE);
	CHECK(fstatat(users, name, &state, 0) != 0 && errno == ENOENT);
	CHECK(ac_live_get(store, uid, &mine) == 0);
	CHECK(mine->user.secret_count == 0 && mine->user.on_disk == 0);

	/* States without a client go after 60 seconds, not before. */
	CHECK(clock_gettime(CLOCK_MONOTONIC, &now) == 0);
	left = ac_live_expire(store, &now);
	CHECK(left == 60000);
	now.tv_sec += 59;
	left = ac_live_expire(store, &now);
	CHECK(left == 1000 && store->lives != NULL);
	now.tv_sec += 1;
	CHECK(ac_live_expire(store, &now) == -1);
	CHECK(store->lives == NULL);

	/* A state whose user has a client stays. */
	CHECK(ac_live_get(store, uid, &mine) == 0);
	store->connections[3].descriptor = 0;
	store->connections[3].uid = uid;
	now.tv_sec += 1000;
	CHECK(ac_live_expire(store, &now) == -1);
	CHECK(store->lives == mine);
	store->connections[3].descriptor = -1;
	CHECK(ac_live_expire(store, &now) == 60000);
	ac_live_drop(store, uid);
	CHECK(store->lives == NULL);
}

/* The token held is given while long enough and not refused; else the service is out of reach. */
static void
direct_tokens(
	int users,
	const unsigned char *key)
{
	static unsigned char bytes[ACP_FRAME_MAX];
	struct ac_store *store;
	struct ac_connection *connection;
	struct ac_account *account;
	struct ac_token *token;
	struct ac_live *live;
	struct timespec now;
	struct frame frame;
	char id[33];
	long long valid;
	size_t length;
	uint32_t request;
	unsigned i;
	int pair[2];

	store = make_store(users, key);
	CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
	connection = &store->connections[0];
	connection->descriptor = pair[0];
	connection->uid = getuid();

	/* A Google account for mail, with a token as a refresh would leave it. */
	CHECK(ac_live_get(store, getuid(), &live) == 0);
	CHECK(ac_account_add(&live->user, &account) == 0);
	account->service = KL_ONLINE_SERVICE_GOOGLE;
	account->uses = KL_ONLINE_USE_MAIL;
	(void)snprintf(account->secret, sizeof(account->secret), "refresh-token-direct");
	memcpy(id, account->id, sizeof(id));
	CHECK(ac_live_save(store, live, 1) == 0);
	CHECK(clock_gettime(CLOCK_MONOTONIC, &now) == 0);
	token = &live->tokens[account - live->user.accounts];
	token->value = strdup("access-direct");
	token->length = strlen(token->value);
	token->serial = 100;
	token->good = now;
	token->good.tv_sec += 3600;
	token->good_real = time(NULL) + 3600;
	store->serial = 100;

	/* Nothing refused, or an older token refused: the one held. */
	for (i = 0; i < 2U; i++) {
		length = make(bytes, ACP_OP_TOKEN, 5U + i, id, KL_ONLINE_USE_MAIL, i == 0 ? 0 : 99, NULL, NULL, 0);
		run(store, connection, bytes, length);
		CHECK(read_frame(pair[1], &frame) == 0);
		CHECK(frame.header.op == ACP_OP_SECRET && frame.header.request == 5U + i);
		CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == 0);
		CHECK(holds(frame.body, frame.length, ACP_TAG_SECRET, "access-direct", 13));
		CHECK(number_of(frame.body, frame.length, ACP_TAG_PASSWORD) == 0);
		CHECK(number_of(frame.body, frame.length, ACP_TAG_SERIAL) == 100);
		valid = number_of(frame.body, frame.length, ACP_TAG_VALID);
		CHECK(valid >= 3590 && valid <= 3600);
	}

	/* The one held refused; then within five minutes of its end by either clock. */
	for (request = 10; request < 13; request++) {
		if (request == 11) {
			token->good = now;
			token->good.tv_sec += 200;
		}
		if (request == 12) {
			token->good.tv_sec += 3600;
			token->good_real = time(NULL) + 100;
		}
		length = make(bytes, ACP_OP_TOKEN, request, id, KL_ONLINE_USE_MAIL, request == 10 ? 100 : 0, NULL, NULL, 0);
		run(store, connection, bytes, length);
		CHECK(read_frame(pair[1], &frame) == 0);
		CHECK(frame.header.op == ACP_OP_END && frame.header.request == request);
		CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == 3);
		CHECK(connection->waiting_count == 0);
	}

	/* A use the user did not choose. */
	length = make(bytes, ACP_OP_TOKEN, 14U, id, KL_ONLINE_USE_STORAGE, 0, NULL, NULL, 0);
	run(store, connection, bytes, length);
	CHECK(read_frame(pair[1], &frame) == 0 && number_of(frame.body, frame.length, ACP_TAG_RESULT) == 1);

	/* Sixty-four requests may wait, not one more; a cancel ends a waiting one and only that. */
	for (i = 0; i < 64U; i++)
		CHECK(ac_connection_wait(connection, 1000U + i) == 0);
	CHECK(ac_connection_wait(connection, 2000U) == EBUSY);
	length = make(bytes, ACP_OP_CANCEL, 1000U, NULL, -1, 0, NULL, NULL, 0);
	run(store, connection, bytes, length);
	CHECK(read_frame(pair[1], &frame) == 0);
	CHECK(frame.header.op == ACP_OP_END && frame.header.request == 1000U);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_RESULT) == 20);
	CHECK(connection->waiting_count == 63U);
	run(store, connection, bytes, length);
	CHECK(quiet(pair[1]));
	CHECK(ac_connection_wait(connection, 2000U) == 0);

	/* One CHANGED for a client that listed, and no second one. */
	ac_changed(store, getuid());
	CHECK(quiet(pair[1]));
	connection->listed = 1;
	ac_changed(store, getuid());
	ac_changed(store, getuid());
	CHECK(read_frame(pair[1], &frame) == 0);
	CHECK(frame.header.op == ACP_OP_CHANGED && frame.header.request == 0 && frame.length == 0);
	CHECK(quiet(pair[1]));

	connection->descriptor = -1;
	(void)close(pair[0]);
	(void)close(pair[1]);
	ac_refresh_shutdown(store);
	ac_live_drop(store, getuid());
}

/* The direct tests, each on a users directory of its own. */
static void
direct(
	const char *base)
{
	unsigned char key[32];
	char path[1100];
	const char *names[2];
	unsigned i;
	int users;

	memset(key, 0x5a, sizeof(key));
	names[0] = "states";
	names[1] = "tokens";
	for (i = 0; i < 2U; i++) {
		(void)snprintf(path, sizeof(path), "%s/%s", base, names[i]);
		CHECK(mkdir(path, 0700) == 0);
		users = open(path, O_RDONLY | O_DIRECTORY);
		CHECK(users >= 0);
		if (i == 0)
			direct_states(users, key);
		else
			direct_tokens(users, key);
		(void)close(users);
	}
}

/* ---- the daemon ---- */

/* A daemon under test: its process, its files and its socket. */
struct daemon {
	pid_t process;
	char directory[1024];
	char socket[1100];
	char providers[1100];
	char log[1100];
};

static pid_t wait_store_of(const struct daemon *daemon, int timeout_ms);

/* Connects to the daemon's socket, or -1. */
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

/* Starts the daemon on base and waits until it answers. */
static int
start_daemon(
	struct daemon *daemon,
	const char *program,
	const char *base)
{
	int descriptor;
	int output;
	int i;

	(void)snprintf(daemon->directory, sizeof(daemon->directory), "%s/db", base);
	(void)snprintf(daemon->socket, sizeof(daemon->socket), "%s/sock", base);
	(void)snprintf(daemon->providers, sizeof(daemon->providers), "%s/providers.conf", base);
	(void)snprintf(daemon->log, sizeof(daemon->log), "%s/daemon.log", base);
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
		sleep_milliseconds(10);
	}
	CHECK(0 && "the daemon did not start");
	return -1;
}

/* Ends the daemon and checks that it ran until told to. */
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

/* One request for a named secret; the protocol's error number of the answer, or -1. */
static long long
secret_call(
	int descriptor,
	uint16_t op,
	const char *label,
	const void *secret,
	size_t size,
	struct frame *frame)
{
	static unsigned char bytes[ACP_FRAME_MAX];
	static uint32_t request;
	size_t length;

	request++;
	length = make(bytes, op, request, NULL, -1, 0, label, secret, size);
	if (length == 0 || send_bytes(descriptor, bytes, length) != 0 || read_frame(descriptor, frame) != 0)
		return -1;
	CHECK(frame->header.request == request);
	if (frame->header.op == ACP_OP_END) {
		CHECK(number_of(frame->body, frame->length, ACP_TAG_RESULT) ==
		      (number_of(frame->body, frame->length, ACP_TAG_ERRNO) == 0 ? 0 : 6));
	}
	return number_of(frame->body, frame->length, ACP_TAG_ERRNO);
}

/* Whether the daemon closes a connection after some bytes. */
static int
closed_after(
	const char *path,
	const unsigned char *bytes,
	size_t length)
{
	struct pollfd watched;
	unsigned char answer[64];
	ssize_t got;
	int descriptor;

	descriptor = connect_daemon(path);
	if (descriptor < 0)
		return 0;
	(void)send(descriptor, bytes, length, MSG_NOSIGNAL);
	watched.fd = descriptor;
	watched.events = POLLIN;
	watched.revents = 0;
	if (poll(&watched, 1, 5000) <= 0) {
		(void)close(descriptor);
		return 0;
	}
	got = read(descriptor, answer, sizeof(answer));
	(void)close(descriptor);
	return got == 0 || (got < 0 && errno == ECONNRESET);
}

/* Named secrets: saved, loaded, replaced, erased, limited, and kept over a restart. */
static void
secrets(
	const char *program,
	const char *base)
{
	static unsigned char big[ACP_NAMED_SECRET_MAX + 1U];
	static unsigned char bytes[ACP_FRAME_MAX];
	struct daemon daemon;
	struct frame frame;
	char label[ACP_LABEL_MAX + 2U];
	char name[64];
	size_t length;
	unsigned i;
	int descriptor;

	if (start_daemon(&daemon, program, base) != 0)
		return;
	descriptor = connect_daemon(daemon.socket);
	CHECK(descriptor >= 0);

	CHECK(secret_call(descriptor, ACP_OP_SECRET_LOAD, "mail a@example.com", NULL, 0, &frame) == 1);
	CHECK(secret_call(descriptor, ACP_OP_SECRET_ERASE, "mail a@example.com", NULL, 0, &frame) == 1);
	CHECK(secret_call(descriptor, ACP_OP_SECRET_SAVE, "mail a@example.com", "s3cret", 6, &frame) == 0);
	CHECK(secret_call(descriptor, ACP_OP_SECRET_LOAD, "mail a@example.com", NULL, 0, &frame) == 0);
	CHECK(frame.header.op == ACP_OP_SECRET && holds(frame.body, frame.length, ACP_TAG_SECRET, "s3cret", 6));
	CHECK(secret_call(descriptor, ACP_OP_SECRET_SAVE, "mail a@example.com", "changed", 7, &frame) == 0);
	CHECK(secret_call(descriptor, ACP_OP_SECRET_LOAD, "mail a@example.com", NULL, 0, &frame) == 0);
	CHECK(holds(frame.body, frame.length, ACP_TAG_SECRET, "changed", 7));
	CHECK(secret_call(descriptor, ACP_OP_SECRET_ERASE, "mail a@example.com", NULL, 0, &frame) == 0);
	CHECK(secret_call(descriptor, ACP_OP_SECRET_LOAD, "mail a@example.com", NULL, 0, &frame) == 1);

	/* The largest secret and the longest label. */
	for (i = 0; i < ACP_NAMED_SECRET_MAX; i++)
		big[i] = (unsigned char)(i * 7U);
	CHECK(secret_call(descriptor, ACP_OP_SECRET_SAVE, "largest", big, ACP_NAMED_SECRET_MAX, &frame) == 0);
	CHECK(secret_call(descriptor, ACP_OP_SECRET_LOAD, "largest", NULL, 0, &frame) == 0);
	CHECK(holds(frame.body, frame.length, ACP_TAG_SECRET, big, ACP_NAMED_SECRET_MAX));
	memset(label, 'l', sizeof(label));
	label[ACP_LABEL_MAX] = '\0';
	CHECK(secret_call(descriptor, ACP_OP_SECRET_SAVE, label, "x", 1, &frame) == 0);
	CHECK(secret_call(descriptor, ACP_OP_SECRET_LOAD, label, NULL, 0, &frame) == 0);

	/* 256 secrets fit; the 257th does not, a replacement still does. */
	for (i = 2; i < 256U; i++) {
		(void)snprintf(name, sizeof(name), "many %u", i);
		CHECK(secret_call(descriptor, ACP_OP_SECRET_SAVE, name, "y", 1, &frame) == 0);
	}
	CHECK(secret_call(descriptor, ACP_OP_SECRET_SAVE, "one more", "z", 1, &frame) == 2);
	CHECK(secret_call(descriptor, ACP_OP_SECRET_LOAD, "one more", NULL, 0, &frame) == 1);
	CHECK(secret_call(descriptor, ACP_OP_SECRET_SAVE, "many 2", "new", 3, &frame) == 0);

	/* A secret or a label past its limit breaks the protocol. */
	length = make(bytes, ACP_OP_SECRET_SAVE, 1U, NULL, -1, 0, "over", big, sizeof(big));
	CHECK(length != 0 && closed_after(daemon.socket, bytes, length));
	label[ACP_LABEL_MAX] = 'l';
	label[ACP_LABEL_MAX + 1U] = '\0';
	length = make(bytes, ACP_OP_SECRET_LOAD, 1U, NULL, -1, 0, label, NULL, 0);
	CHECK(length != 0 && closed_after(daemon.socket, bytes, length));

	(void)close(descriptor);
	stop_daemon(&daemon);

	/* Another run of the daemon reads them back. */
	if (start_daemon(&daemon, program, base) != 0)
		return;
	descriptor = connect_daemon(daemon.socket);
	CHECK(secret_call(descriptor, ACP_OP_SECRET_LOAD, "largest", NULL, 0, &frame) == 0);
	CHECK(holds(frame.body, frame.length, ACP_TAG_SECRET, big, ACP_NAMED_SECRET_MAX));
	CHECK(secret_call(descriptor, ACP_OP_SECRET_LOAD, "many 2", NULL, 0, &frame) == 0);
	CHECK(holds(frame.body, frame.length, ACP_TAG_SECRET, "new", 3));
	(void)close(descriptor);
	stop_daemon(&daemon);
}

/* Runs the seed program on the daemon's directory. */
static void
seed(
	const char *program,
	const struct daemon *daemon,
	const char *mode)
{
	pid_t child;
	int status;

	(void)fflush(stdout);
	child = fork();
	if (child == 0) {
		execl(program, program, daemon->directory, mode, (char *)NULL);
		_exit(127);
	}
	status = -1;
	CHECK(waitpid(child, &status, 0) == child);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

/* One account of a list. */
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

/* Asks for a list and takes the accounts; the count, or -1.  CHANGED frames before it are counted. */
static int
list_accounts(
	int descriptor,
	long uses,
	struct listed *accounts,
	unsigned room,
	unsigned *changed)
{
	static unsigned char bytes[64];
	static uint32_t request = 100;
	struct acp_reader reader;
	struct acp_item item;
	struct acp_item text;
	struct frame frame;
	size_t length;
	unsigned count;

	request++;
	length = make(bytes, ACP_OP_LIST, request, NULL, uses, 0, NULL, NULL, 0);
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
	CHECK(number_of(frame.body, frame.length, ACP_TAG_SERVICES) == (1U << KL_ONLINE_SERVICE_APPLE));
	count = 0;
	acp_read(&reader, frame.body, frame.length);
	while (acp_next(&reader, &item) == 1) {
		if (item.tag != ACP_TAG_ACCOUNT)
			continue;
		if (count >= room)
			return -1;
		memset(&accounts[count], 0, sizeof(accounts[count]));
		if (item_of(item.data, item.length, ACP_TAG_ID, &text))
			CHECK(acp_text(&text, accounts[count].id, sizeof(accounts[count].id)) == 0);
		if (item_of(item.data, item.length, ACP_TAG_ADDRESS, &text))
			CHECK(acp_text(&text, accounts[count].address, sizeof(accounts[count].address)) == 0);
		if (item_of(item.data, item.length, ACP_TAG_NAME, &text))
			CHECK(acp_text(&text, accounts[count].name, sizeof(accounts[count].name)) == 0);
		accounts[count].service = number_of(item.data, item.length, ACP_TAG_SERVICE);
		accounts[count].uses = number_of(item.data, item.length, ACP_TAG_USES);
		accounts[count].offered = number_of(item.data, item.length, ACP_TAG_OFFERED);
		accounts[count].state = number_of(item.data, item.length, ACP_TAG_STATE);
		accounts[count].used = number_of(item.data, item.length, ACP_TAG_USED);
		count++;
	}
	return (int)count;
}

/* One token request; the answer is read into frame.  CHANGED frames before it are counted. */
static void
token_call(
	int descriptor,
	const char *id,
	long use,
	uint64_t rejected,
	struct frame *frame,
	unsigned *changed)
{
	static unsigned char bytes[128];
	static uint32_t request = 500;
	size_t length;

	request++;
	length = make(bytes, ACP_OP_TOKEN, request, id, use, rejected, NULL, NULL, 0);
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

/* Whether the frame is an END with a result. */
static int
ended(
	const struct frame *frame,
	long long result)
{
	return frame->header.op == ACP_OP_END && number_of(frame->body, frame->length, ACP_TAG_RESULT) == result;
}

/* Whether nothing waits on a connection for a little while. */
static int
silent(
	int descriptor)
{
	struct pollfd watched;

	watched.fd = descriptor;
	watched.events = POLLIN;
	watched.revents = 0;
	return poll(&watched, 1, 300) == 0;
}

/* Lists, tokens, the refusals, CHANGED, and a user's file taken away. */
static void
accounts(
	const char *program,
	const char *seeder,
	const char *base)
{
	static struct listed list[17];
	static struct listed gee;
	static struct listed ay;
	static struct listed em;
	static unsigned char bytes[ACP_FRAME_MAX];
	struct daemon daemon;
	struct frame frame;
	struct stat state;
	char path[1200];
	char gone[1300];
	long long serial;
	unsigned changed;
	size_t length;
	uint16_t op;
	int watcher;
	int other;
	int count;

	if (start_daemon(&daemon, program, base) != 0)
		return;
	seed(seeder, &daemon, "accounts");
	watcher = connect_daemon(daemon.socket);
	other = connect_daemon(daemon.socket);
	CHECK(watcher >= 0 && other >= 0);

	/* The three accounts, and those of one use. */
	count = list_accounts(watcher, -1, list, 17U, NULL);
	CHECK(count == 3);
	if (count != 3) {
		stop_daemon(&daemon);
		return;
	}
	gee = list[0];
	ay = list[1];
	em = list[2];
	CHECK(strcmp(gee.address, "gee@example.com") == 0 && strcmp(gee.name, "Gee") == 0);
	CHECK(gee.service == 3 && gee.uses == 5 && gee.offered == 7 && gee.state == 0 && gee.used == 1234);
	CHECK(ay.service == 4 && ay.uses == 1 && ay.offered == 3 && ay.state == 0);
	CHECK(em.service == 2 && em.uses == 2 && em.offered == 7 && em.state == 2);
	CHECK(list_accounts(watcher, 0, list, 17U, NULL) == 3);
	CHECK(list_accounts(watcher, KL_ONLINE_USE_CALENDAR, list, 17U, NULL) == 1);
	CHECK(strcmp(list[0].id, em.id) == 0);
	CHECK(list_accounts(watcher, KL_ONLINE_USE_MAIL, list, 17U, NULL) == 2);
	CHECK(list_accounts(watcher, KL_ONLINE_USE_STORAGE, list, 17U, NULL) == 1);

	/* Tokens: no client identifier is configured here, so OAuth refresh ends with FAILED; the refresh token is never given. */
	token_call(watcher, gee.id, KL_ONLINE_USE_MAIL, 0, &frame, NULL);
	CHECK(ended(&frame, 6));
	token_call(watcher, gee.id, KL_ONLINE_USE_CALENDAR, 0, &frame, NULL);
	CHECK(ended(&frame, 1));
	token_call(watcher, "00000000000000000000000000000000", KL_ONLINE_USE_MAIL, 0, &frame, NULL);
	CHECK(ended(&frame, 5));
	token_call(watcher, em.id, KL_ONLINE_USE_CALENDAR, 0, &frame, NULL);
	CHECK(ended(&frame, 2));

	/* The password of a service with one, under one serial until it is refused. */
	token_call(watcher, ay.id, KL_ONLINE_USE_MAIL, 0, &frame, NULL);
	CHECK(frame.header.op == ACP_OP_SECRET);
	CHECK(holds(frame.body, frame.length, ACP_TAG_SECRET, "app-password", 12));
	CHECK(holds(frame.body, frame.length, ACP_TAG_USER, "ay", 2));
	CHECK(number_of(frame.body, frame.length, ACP_TAG_PASSWORD) == 1);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_VALID) == 0);
	serial = number_of(frame.body, frame.length, ACP_TAG_SERIAL);
	CHECK(serial != 0 && serial != -1);
	token_call(watcher, ay.id, KL_ONLINE_USE_MAIL, 0, &frame, NULL);
	CHECK(number_of(frame.body, frame.length, ACP_TAG_SERIAL) == serial);
	token_call(watcher, ay.id, KL_ONLINE_USE_MAIL, (uint64_t)serial + 1U, &frame, NULL);
	CHECK(frame.header.op == ACP_OP_SECRET);
	token_call(watcher, ay.id, KL_ONLINE_USE_MAIL, (uint64_t)serial, &frame, NULL);
	CHECK(ended(&frame, 3));
	token_call(watcher, ay.id, KL_ONLINE_USE_CALENDAR, 0, &frame, NULL);
	CHECK(ended(&frame, 1));

	/* No client identifier is set up for a sign-in; SET_USES and REMOVE on an absent account answer GONE. */
	for (op = ACP_OP_SIGN_IN; op <= ACP_OP_REMOVE; op++) {
		struct acp_writer writer;

		if (op == ACP_OP_CANCEL)
			continue;
		acp_begin(&writer, bytes, sizeof(bytes), op, 900U + op);
		if (op == ACP_OP_SIGN_IN)
			acp_put_u32(&writer, ACP_TAG_SERVICE, 3U);
		else
			acp_put_text(&writer, ACP_TAG_ID, "00000000000000000000000000000000");
		if (op != ACP_OP_REMOVE)
			acp_put_u32(&writer, ACP_TAG_USES, 1U);
		length = acp_end(&writer);
		CHECK(send_bytes(watcher, bytes, length) == 0);
		CHECK(read_frame(watcher, &frame) == 0 && ended(&frame, op == ACP_OP_SIGN_IN ? 26 : 5));
	}
	CHECK(list_accounts(watcher, -1, list, 17U, NULL) == 3);

	/* One CHANGED for the client that listed, told by another client's request. */
	seed(seeder, &daemon, "one");
	token_call(other, gee.id, KL_ONLINE_USE_MAIL, 0, &frame, NULL);
	CHECK(ended(&frame, 6));
	CHECK(read_frame(watcher, &frame) == 0 && frame.header.op == ACP_OP_CHANGED && frame.header.request == 0);
	seed(seeder, &daemon, "one");
	token_call(other, gee.id, KL_ONLINE_USE_MAIL, 0, &frame, NULL);
	CHECK(silent(watcher));

	/* After a new list it is told again; a list that finds the change itself is not told. */
	changed = 0;
	CHECK(list_accounts(watcher, -1, list, 17U, &changed) == 5 && changed == 0);
	seed(seeder, &daemon, "one");
	token_call(other, gee.id, KL_ONLINE_USE_MAIL, 0, &frame, NULL);
	CHECK(read_frame(watcher, &frame) == 0 && frame.header.op == ACP_OP_CHANGED);
	seed(seeder, &daemon, "one");
	CHECK(list_accounts(watcher, -1, list, 17U, &changed) == 7 && changed == 0);
	CHECK(silent(watcher) && silent(other));

	/* The user's file goes: the next request finds nothing, and nothing writes it back. */
	(void)snprintf(path, sizeof(path), "%s/users/%lu", daemon.directory, (unsigned long)getuid());
	(void)snprintf(gone, sizeof(gone), "%s.gone", path);
	CHECK(rename(path, gone) == 0);
	CHECK(secret_call(other, ACP_OP_SECRET_LOAD, "any", NULL, 0, &frame) == 1);
	CHECK(read_frame(watcher, &frame) == 0 && frame.header.op == ACP_OP_CHANGED);
	CHECK(list_accounts(watcher, -1, list, 17U, NULL) == 0);
	token_call(watcher, gee.id, KL_ONLINE_USE_MAIL, 0, &frame, NULL);
	CHECK(ended(&frame, 5));
	CHECK(stat(path, &state) != 0 && errno == ENOENT);

	/* A list of 16 accounts with the longest texts fits one frame. */
	seed(seeder, &daemon, "many");
	CHECK(list_accounts(watcher, -1, list, 17U, NULL) == 16);
	CHECK(strlen(list[15].address) == 255U && strlen(list[15].name) == 128U);

	(void)close(watcher);
	(void)close(other);
	stop_daemon(&daemon);
}

/* Frames in pieces, the clients of one user, and a client that does not read. */
static void
connections(
	const char *program,
	const char *base)
{
	static unsigned char big[ACP_NAMED_SECRET_MAX];
	static unsigned char bytes[ACP_FRAME_MAX];
	static unsigned char two[256];
	static unsigned char taken[65536];
	static struct listed list[17];
	struct daemon daemon;
	struct pollfd watched;
	struct frame frame;
	int held[17];
	size_t length;
	size_t total;
	size_t i;
	ssize_t got;
	int reader;
	int lazy;

	if (start_daemon(&daemon, program, base) != 0)
		return;
	reader = connect_daemon(daemon.socket);

	/* A frame a byte at a time, and two frames in one write. */
	length = make(bytes, ACP_OP_LIST, 7U, NULL, -1, 0, NULL, NULL, 0);
	for (i = 0; i < length; i++) {
		CHECK(send_bytes(reader, bytes + i, 1U) == 0);
		sleep_milliseconds(1);
	}
	CHECK(read_frame(reader, &frame) == 0 && frame.header.request == 7U);
	memcpy(two, bytes, length);
	memcpy(two + length, bytes, length);
	CHECK(send_bytes(reader, two, 2U * length) == 0);
	CHECK(read_frame(reader, &frame) == 0 && frame.header.op == ACP_OP_ACCOUNTS);
	CHECK(read_frame(reader, &frame) == 0 && frame.header.op == ACP_OP_ACCOUNTS);

	/* A client that goes in the middle of a frame. */
	lazy = connect_daemon(daemon.socket);
	CHECK(send_bytes(lazy, bytes, 5U) == 0);
	(void)close(lazy);
	CHECK(list_accounts(reader, -1, list, 17U, NULL) == 0);

	/* Sixteen clients of one user are served (the reader is one); the seventeenth is closed. */
	for (i = 0; i < 15U; i++) {
		held[i] = connect_daemon(daemon.socket);
		CHECK(held[i] >= 0);
		CHECK(list_accounts(held[i], -1, list, 17U, NULL) == 0);
	}
	CHECK(closed_after(daemon.socket, bytes, length));
	(void)close(held[0]);
	sleep_milliseconds(200);
	held[0] = connect_daemon(daemon.socket);
	CHECK(list_accounts(held[0], -1, list, 17U, NULL) == 0);
	for (i = 0; i < 15U; i++)
		(void)close(held[i]);
	sleep_milliseconds(200);

	/* A client that asks much and takes nothing is closed, while the others are served. */
	for (i = 0; i < sizeof(big); i++)
		big[i] = (unsigned char)i;
	CHECK(secret_call(reader, ACP_OP_SECRET_SAVE, "big", big, sizeof(big), &frame) == 0);
	lazy = connect_daemon(daemon.socket);
	length = make(bytes, ACP_OP_SECRET_LOAD, 1U, NULL, -1, 0, "big", NULL, 0);
	for (i = 0; i < 200U; i++) {
		if (send_bytes(lazy, bytes, length) != 0)
			break;
		if (i % 20U == 0)
			CHECK(secret_call(reader, ACP_OP_SECRET_LOAD, "big", NULL, 0, &frame) == 0);
	}
	sleep_milliseconds(500);
	CHECK(secret_call(reader, ACP_OP_SECRET_LOAD, "big", NULL, 0, &frame) == 0);
	total = 0;
	for (;;) {
		watched.fd = lazy;
		watched.events = POLLIN;
		watched.revents = 0;
		if (poll(&watched, 1, 5000) <= 0) {
			CHECK(0 && "the client that did not read is still open");
			break;
		}
		got = read(lazy, taken, sizeof(taken));
		if (got <= 0)
			break;
		total += (size_t)got;
	}
	CHECK(total < 200U * ACP_NAMED_SECRET_MAX / 2U);

	(void)close(lazy);
	(void)close(reader);
	stop_daemon(&daemon);
}

/* The next number of the fixed random run (xorshift64). */
static uint64_t
random_number(
	void)
{
	static uint64_t state = 0x1234567890abcdefULL;

	state ^= state << 13;
	state ^= state >> 7;
	state ^= state << 17;
	return state;
}

/* A frame of the run: a request with items at random, and often damaged. */
static size_t
random_frame(
	unsigned char *bytes)
{
	static const uint16_t ops[] = {
		ACP_OP_LIST, ACP_OP_TOKEN, ACP_OP_SIGN_IN, ACP_OP_CANCEL, ACP_OP_SET_USES, ACP_OP_REMOVE,
		ACP_OP_SECRET_LOAD, ACP_OP_SECRET_ERASE, ACP_OP_ACCOUNTS, ACP_OP_JOB_RESULT, 77U,
	};
	static unsigned char value[300];
	struct acp_writer writer;
	size_t length;
	size_t size;
	size_t i;
	uint64_t pick;
	uint16_t op;

	/* A save now and then, since each writes the disk. */
	pick = random_number();
	op = ops[pick % (sizeof(ops) / sizeof(ops[0]))];
	if (pick % 100U == 0)
		op = ACP_OP_SECRET_SAVE;
	acp_begin(&writer, bytes, 4096U, op, (uint32_t)random_number());
	for (i = 0; i < sizeof(value); i++)
		value[i] = (unsigned char)('a' + random_number() % 4U);
	value[random_number() % 32U] = '0';

	/* The items the operation takes, mostly. */
	switch (op) {
	case ACP_OP_TOKEN:
	case ACP_OP_SET_USES:
	case ACP_OP_REMOVE:
		acp_put_bytes(&writer, ACP_TAG_ID, "0123456789abcdef0123456789abcdef", 32U);
		if (op != ACP_OP_REMOVE)
			acp_put_u32(&writer, ACP_TAG_USES, (uint32_t)(1U << (random_number() % 3U)));
		break;
	case ACP_OP_SIGN_IN:
		acp_put_u32(&writer, ACP_TAG_SERVICE, (uint32_t)(1U + random_number() % 4U));
		acp_put_u32(&writer, ACP_TAG_USES, (uint32_t)(random_number() % 8U));
		break;
	case ACP_OP_SECRET_SAVE:
		size = 1U + random_number() % sizeof(value);
		acp_put_bytes(&writer, ACP_TAG_LABEL, value, 1U + random_number() % 3U);
		acp_put_bytes(&writer, ACP_TAG_SECRET, value, size);
		break;
	case ACP_OP_SECRET_LOAD:
	case ACP_OP_SECRET_ERASE:
		acp_put_bytes(&writer, ACP_TAG_LABEL, value, 1U + random_number() % 3U);
		break;
	default:
		break;
	}

	/* An item of any tag and length. */
	if (random_number() % 4U == 0) {
		size = random_number() % sizeof(value);
		acp_put_bytes(&writer, (uint16_t)(random_number() % 40U), value, size);
	}
	length = acp_end(&writer);
	if (length == 0)
		return 0;

	/* Damage: some bytes, or the length cut. */
	pick = random_number() % 8U;
	if (pick == 0) {
		for (i = 0; i < 1U + random_number() % 4U; i++)
			bytes[random_number() % length] ^= (unsigned char)(1U + random_number() % 255U);
	}
	if (pick == 1)
		length = 1U + random_number() % length;
	if (pick == 2) {
		length = 1U + random_number() % sizeof(value);
		for (i = 0; i < length; i++)
			bytes[i] = (unsigned char)random_number();
	}
	return length;
}

/* The resident memory of a process in kilobytes, or -1. */
static long
resident(
	pid_t process)
{
	char path[64];
	char line[256];
	FILE *file;
	long size;

	(void)snprintf(path, sizeof(path), "/proc/%ld/status", (long)process);
	file = fopen(path, "r");
	if (file == NULL)
		return -1;
	size = -1;
	while (fgets(line, sizeof(line), file) != NULL) {
		if (strncmp(line, "VmRSS:", 6U) == 0)
			size = strtol(line + 6, NULL, 10);
	}
	(void)fclose(file);
	return size;
}

/* The store among the daemon's children: the one holding the users' directory. */
static pid_t
store_of(
	const struct daemon *daemon)
{
	struct dirent *entry;
	struct dirent *held;
	DIR *directory;
	DIR *descriptors;
	char path[640];
	char text[512];
	char link[1100];
	char users[1100];
	const char *after;
	FILE *file;
	ssize_t length;
	size_t got;
	long number;
	int parent;
	char state;
	pid_t found;

	(void)snprintf(users, sizeof(users), "%s/users", daemon->directory);
	found = -1;
	directory = opendir("/proc");
	while (directory != NULL && found < 0 && (entry = readdir(directory)) != NULL) {
		number = strtol(entry->d_name, NULL, 10);
		if (number <= 0)
			continue;
		(void)snprintf(path, sizeof(path), "/proc/%ld/stat", number);
		file = fopen(path, "r");
		if (file == NULL)
			continue;
		got = fread(text, 1, sizeof(text) - 1U, file);
		(void)fclose(file);
		text[got] = '\0';
		after = strrchr(text, ')');
		if (after == NULL || sscanf(after + 1, " %c %d", &state, &parent) != 2 || parent != (int)daemon->process)
			continue;
		(void)snprintf(path, sizeof(path), "/proc/%ld/fd", number);
		descriptors = opendir(path);
		while (descriptors != NULL && (held = readdir(descriptors)) != NULL) {
			(void)snprintf(path, sizeof(path), "/proc/%ld/fd/%s", number, held->d_name);
			length = readlink(path, link, sizeof(link) - 1U);
			if (length < 0)
				continue;
			link[length] = '\0';
			if (strcmp(link, users) == 0)
				found = (pid_t)number;
		}
		if (descriptors != NULL)
			(void)closedir(descriptors);
	}
	if (directory != NULL)
		(void)closedir(directory);
	return found;
}

/* Waits up to timeout_ms milliseconds for the store child process to open the users directory. */
static pid_t
wait_store_of(
	const struct daemon *daemon,
	int timeout_ms)
{
	struct timespec now;
	int64_t deadline;
	int64_t current;
	pid_t found;
	int status;

	/* Reads the starting monotonic timestamp. */
	status = clock_gettime(CLOCK_MONOTONIC, &now);
	if (status != 0)
		return -1;

	/* Adds the wait limit in milliseconds to the starting timestamp. */
	deadline = (int64_t)now.tv_sec * 1000 + (int64_t)(now.tv_nsec / 1000000L) + timeout_ms;

	/* Polls /proc until the store child is visible or the deadline passes. */
	found = -1;
	for (;;) {
		/* Checks whether the store child has opened the users directory. */
		found = store_of(daemon);
		if (found > 0)
			break;

		/* Reads the current monotonic timestamp. */
		status = clock_gettime(CLOCK_MONOTONIC, &now);
		if (status != 0)
			break;

		/* Stops when the monotonic clock has reached the deadline. */
		current = (int64_t)now.tv_sec * 1000 + (int64_t)(now.tv_nsec / 1000000L);
		if (current >= deadline)
			break;

		/* Sleeps briefly before polling /proc again. */
		sleep_milliseconds(10);
	}

	/* Reports failure when the store child did not appear in time. */
	if (found <= 0)
		return -1;

	/* Succeeded: reports the store child's process id. */
	return found;
}

/* 100000 frames of a fixed random run: the daemon stays, answers and does not grow. */
static void
fuzz(
	const char *program,
	const char *base)
{
	static unsigned char bytes[4096];
	static unsigned char taken[65536];
	static struct listed list[17];
	struct daemon daemon;
	struct pollfd watched;
	long early;
	long late;
	size_t length;
	pid_t store;
	unsigned i;
	unsigned closed;
	int descriptor;
	int probe;

	if (start_daemon(&daemon, program, base) != 0)
		return;

	/* Waits up to five seconds for the store child to open the users directory. */
	store = wait_store_of(&daemon, 5000);
	CHECK(store > 0);
	descriptor = connect_daemon(daemon.socket);
	early = -1;
	closed = 0;
	for (i = 0; i < 100000U; i++) {
		if (i == 20000U)
			early = resident(store);
		length = random_frame(bytes);
		if (length == 0)
			continue;
		if (send(descriptor, bytes, length, MSG_NOSIGNAL) != (ssize_t)length) {
			(void)close(descriptor);
			descriptor = connect_daemon(daemon.socket);
			closed++;
			if (descriptor < 0)
				break;
			continue;
		}

		/* Takes what has come, without waiting for it. */
		for (;;) {
			watched.fd = descriptor;
			watched.events = POLLIN;
			watched.revents = 0;
			if (poll(&watched, 1, 0) <= 0)
				break;
			if (read(descriptor, taken, sizeof(taken)) <= 0) {
				(void)close(descriptor);
				descriptor = connect_daemon(daemon.socket);
				closed++;
				break;
			}
		}

		/* A frame left unfinished would swallow the rest: a new connection now and then. */
		if (i % 64U == 63U) {
			(void)close(descriptor);
			descriptor = connect_daemon(daemon.socket);
		}
		if (i % 5000U == 4999U) {
			probe = connect_daemon(daemon.socket);
			CHECK(probe >= 0 && list_accounts(probe, -1, list, 17U, NULL) == 0);
			(void)close(probe);
		}
	}
	CHECK(i == 100000U);
	CHECK(closed > 100U);
	late = resident(store);
	printf("fuzz: %u connections closed, store resident %ld kB then %ld kB\n", closed, early, late);
	CHECK(early > 0 && late > 0 && late - early < 16384);
	(void)close(descriptor);
	probe = connect_daemon(daemon.socket);
	CHECK(probe >= 0 && list_accounts(probe, -1, list, 17U, NULL) == 0);
	(void)close(probe);
	stop_daemon(&daemon);
}

/* Reports whether the peer closes descriptor within timeout_ms milliseconds. */
static int
closed_within(
	int descriptor,
	int timeout_ms)
{
	struct timespec now;
	struct pollfd watched;
	unsigned char buffer[64];
	int64_t deadline;
	int64_t current;
	int64_t left;
	ssize_t got;
	int ready;

	/* Computes the monotonic deadline for observing EOF or reset. */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	deadline = (int64_t)now.tv_sec * 1000 + (int64_t)(now.tv_nsec / 1000000L) + timeout_ms;
	for (;;) {
		(void)clock_gettime(CLOCK_MONOTONIC, &now);
		current = (int64_t)now.tv_sec * 1000 + (int64_t)(now.tv_nsec / 1000000L);
		left = deadline - current;
		if (left <= 0)
			return 0;

		watched.fd = descriptor;
		watched.events = POLLIN;
		watched.revents = 0;
		ready = poll(&watched, 1, (int)left);
		if (ready < 0) {
			if (errno == EINTR)
				continue;
			return 0;
		}
		if (ready == 0)
			return 0;

		got = read(descriptor, buffer, sizeof(buffer));
		if (got == 0)
			return 1;
		if (got < 0 && errno == ECONNRESET)
			return 1;
		if (got < 0 && errno == EINTR)
			continue;
		return 0;
	}
}

/* Incomplete frames close past AC_FRAME_MS, while idle connections stay open. */
static void
frame_timeout(
	const char *program,
	const char *base)
{
	static unsigned char list_bytes[128];
	static unsigned char save_bytes[256];
	static struct listed list[17];
	struct daemon daemon;
	int stalled[16];
	size_t list_len;
	size_t save_len;
	size_t i;
	ssize_t sent;
	int fd;
	int idle_fresh;
	int idle_used;
	int fresh;
	int closed;
	int status;

	/* Starts the daemon built with a 300 ms frame limit. */
	status = start_daemon(&daemon, program, base);
	if (status != 0)
		return;
	list_len = make(list_bytes, ACP_OP_LIST, 1U, NULL, -1, 0, NULL, NULL, 0);
	save_len = make(save_bytes, ACP_OP_SECRET_SAVE, 2U, NULL, -1, 0, "partial-body", "0123456789abcdef0123456789abcdef", 32U);
	CHECK(list_len == ACP_HEADER_SIZE);
	CHECK(save_len > ACP_HEADER_SIZE + 20U);

	/* Stopping in the middle of a header closes the connection after the limit. */
	fd = connect_daemon(daemon.socket);
	CHECK(fd >= 0);
	CHECK(send_bytes(fd, list_bytes, 5U) == 0);
	closed = closed_within(fd, 1500);
	CHECK(closed == 1);
	(void)close(fd);

	/* Stopping in the middle of a body closes the connection after the limit. */
	fd = connect_daemon(daemon.socket);
	CHECK(fd >= 0);
	CHECK(send_bytes(fd, save_bytes, ACP_HEADER_SIZE + 5U) == 0);
	closed = closed_within(fd, 1500);
	CHECK(closed == 1);
	(void)close(fd);

	/* Sending 1 byte every 100 ms exceeds the 300 ms total limit and closes before completion. */
	fd = connect_daemon(daemon.socket);
	CHECK(fd >= 0);
	closed = 0;
	for (i = 0U; i < list_len; i++) {
		sent = send(fd, list_bytes + i, 1U, MSG_NOSIGNAL);
		if (sent != 1) {
			closed = 1;
			break;
		}
		closed = closed_within(fd, 100);
		if (closed != 0)
			break;
	}
	CHECK(closed == 1);
	CHECK(i < list_len);
	(void)close(fd);

	/* Silent connections (both fresh and between frames) stay open past 2 seconds and answer. */
	idle_fresh = connect_daemon(daemon.socket);
	idle_used = connect_daemon(daemon.socket);
	CHECK(idle_fresh >= 0 && idle_used >= 0);
	CHECK(list_accounts(idle_used, -1, list, 17U, NULL) == 0);
	sleep_milliseconds(2000);
	CHECK(list_accounts(idle_fresh, -1, list, 17U, NULL) == 0);
	CHECK(list_accounts(idle_used, -1, list, 17U, NULL) == 0);
	(void)close(idle_fresh);
	(void)close(idle_used);

	/* Sixteen partial connections fill the user's share, then clear after the limit so a new client works. */
	for (i = 0U; i < 16U; i++) {
		stalled[i] = connect_daemon(daemon.socket);
		CHECK(stalled[i] >= 0);
		CHECK(send_bytes(stalled[i], list_bytes, 5U) == 0);
	}
	CHECK(closed_after(daemon.socket, list_bytes, list_len));
	for (i = 0U; i < 16U; i++) {
		closed = closed_within(stalled[i], 1500);
		CHECK(closed == 1);
		(void)close(stalled[i]);
	}
	fresh = connect_daemon(daemon.socket);
	CHECK(fresh >= 0);
	CHECK(list_accounts(fresh, -1, list, 17U, NULL) == 0);
	(void)close(fresh);

	/* Stops the daemon cleanly. */
	stop_daemon(&daemon);
}

/* Runs one scenario. */
int
main(
	int argc,
	char **argv)
{
	(void)signal(SIGPIPE, SIG_IGN);
	if (argc == 3 && strcmp(argv[1], "direct") == 0)
		direct(argv[2]);
	else if (argc == 4 && strcmp(argv[1], "secrets") == 0)
		secrets(argv[2], argv[3]);
	else if (argc == 5 && strcmp(argv[1], "accounts") == 0)
		accounts(argv[2], argv[3], argv[4]);
	else if (argc == 4 && strcmp(argv[1], "connections") == 0)
		connections(argv[2], argv[3]);
	else if (argc == 4 && strcmp(argv[1], "frame_timeout") == 0)
		frame_timeout(argv[2], argv[3]);
	else if (argc == 4 && strcmp(argv[1], "fuzz") == 0)
		fuzz(argv[2], argv[3]);
	else
		return 2;
	printf("%s: %u failures\n", argv[1], failures);
	return failures == 0 ? 0 : 1;
}
