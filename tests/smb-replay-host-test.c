/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the SMB client against recorded bytes.  One login and one
 * tree with a 3.1.1 server, tests/smb-server-fake.py with a fixed seed, are
 * recorded; then, with no server, the bytes are given to a client with the
 * same random bytes and time: unchanged, with each bit flipped in turn, cut
 * at every length and replaced by random strings.  No changed bit may give a
 * session or a tree.
 *
 *   smb-replay-host-test SERVER.py DIRECTORY
 */

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "userland/base/libsmbclient/smb-client.h"

/* The password of the account. */
#define PASSWORD		"Xq7-amber-kettle"

/* How long one wait may take, in seconds. */
#define WAIT_SECONDS		10

/* The most bytes of a path and of what the server sends. */
#define PATH_ROOM		512U
#define STREAM_ROOM		8192U

/* The number of random strings, and the most bytes of one. */
#define RANDOM_STRINGS		20000U
#define RANDOM_ROOM		2048U

/* What a replay reached. */
struct outcome {
	int ready;
	int tree;
	int error;		/* what the connection ended with, or EAGAIN */
	size_t ready_at;	/* the bytes taken when READY was given */
};

/* How many checks ran and how many failed. */
static unsigned long checks;
static unsigned long failures;

/* The bytes the server sent. */
static uint8_t stream[STREAM_ROOM];
static size_t stream_size;

static void check(int condition, const char *what);
static int random_fixed(void *context, uint8_t *bytes, size_t size);
static int client_open(struct smb_client **client, uint64_t *counter);
static void client_answers(struct smb_client *client, struct outcome *outcome, size_t at);
static void client_drain(struct smb_client *client);
static void replay(const uint8_t *bytes, size_t size, struct outcome *outcome);
static int server_start(const char *script, const char *directory, pid_t *pid, int *input);
static void server_stop(pid_t pid, int input, const char *log);
static void record(const char *script, const char *directory);
static void test_flips(size_t ready_at);
static void test_cuts(void);
static void test_random(void);

/*
 * Records the bytes of a server, then replays them changed.
 */
int
main(
	int argc,
	char **argv)
{
	struct outcome outcome;

	/* The server's script and the directory of the run. */
	if (argc != 3) {
		fprintf(stderr, "usage: smb-replay-host-test SERVER.py DIRECTORY\n");
		return 2;
	}

	/* A server that closed must not end the test with a signal. */
	(void)signal(SIGPIPE, SIG_IGN);
	setvbuf(stdout, NULL, _IONBF, 0);
	srand(1);

	/* The record, which unchanged gives the session and the tree again. */
	record(argv[1], argv[2]);
	replay(stream, stream_size, &outcome);
	check(outcome.ready && outcome.tree && outcome.error == EAGAIN, "the record replayed");

	/* Changed, cut and random. */
	test_flips(outcome.ready_at);
	test_cuts();
	test_random();

	/* Tells how it went. */
	printf("smb-replay: %lu checks, %lu failures, %zu bytes recorded, %zu to READY\n", checks, failures,
	    stream_size, outcome.ready_at);
	if (failures != 0U)
		return 1;

	/* Succeeded. */
	return 0;
}

/* Counts one check, and shows it when it failed. */
static void
check(
	int condition,
	const char *what)
{
	/* Only failures are printed. */
	checks++;
	if (condition)
		return;
	failures++;
	printf("FAIL %s\n", what);
}

/* The same bytes at every run. */
static int
random_fixed(
	void *context,
	uint8_t *bytes,
	size_t size)
{
	uint64_t *counter;
	size_t index;

	/* Counts on from the last call. */
	counter = context;
	for (index = 0U; index < size; index++) {
		(*counter)++;
		bytes[index] = (uint8_t)(*counter * 37U + 11U);
	}

	/* Succeeded. */
	return 0;
}

/* A client whose requests are the same at every run. */
static int
client_open(
	struct smb_client **client,
	uint64_t *counter)
{
	struct smb_client_options options;
	int error;

	/* Fixed random bytes and time. */
	memset(&options, 0, sizeof(options));
	options.host = "nas.example";
	options.user = "kei";
	options.password = PASSWORD;
	options.dialect_min = SMB_DIALECT_210;
	options.dialect_max = SMB_DIALECT_311;
	options.wall_time.tv_sec = 1700000000;
	*counter = 0U;
	options.random = random_fixed;
	options.random_context = counter;
	error = smb_client_open(&options, client);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Takes every answer there is; a ready session asks for its tree. */
static void
client_answers(
	struct smb_client *client,
	struct outcome *outcome,
	size_t at)
{
	struct smb_client_reply reply;
	uint32_t id;
	int error;

	/* Until there is nothing more, or the end. */
	for (;;) {
		error = smb_client_next(client, &reply);
		if (error != 0)
			break;
		if (reply.type == SMB_REPLY_READY) {
			outcome->ready = 1;
			outcome->ready_at = at;
			error = smb_client_tree(client, "data", &id);
			if (error != 0)
				break;
		} else if (reply.type == SMB_REPLY_TREE && reply.status == 0U && reply.error == 0 && reply.tree != 0U) {
			outcome->tree = 1;
		}
	}

	/* What the connection is in. */
	outcome->error = error;
}

/* Takes what the client has queued as sent. */
static void
client_drain(
	struct smb_client *client)
{
	size_t size;

	/* All of it. */
	(void)smb_client_output(client, &size);
	smb_client_written(client, size);
}

/* Gives the bytes to a fresh client and says what it reached. */
static void
replay(
	const uint8_t *bytes,
	size_t size,
	struct outcome *outcome)
{
	struct smb_client *client;
	uint64_t counter;
	size_t at;
	size_t taken;
	int stalled;
	int error;

	/* A client like the recorded one. */
	memset(outcome, 0, sizeof(*outcome));
	error = client_open(&client, &counter);
	check(error == 0, "open");
	if (error != 0)
		return;

	/* Feeds it until the bytes are used up or the connection ends. */
	at = 0U;
	stalled = 0;
	outcome->error = EAGAIN;
	while (at < size && stalled < 2) {
		client_drain(client);
		taken = 0U;
		error = smb_client_input(client, bytes + at, size - at, &taken);
		at += taken;
		stalled++;
		if (taken != 0U)
			stalled = 0;
		client_answers(client, outcome, at);
		if (outcome->error != EAGAIN)
			break;
	}

	/* Done with it. */
	smb_client_close(client);
}

/* Starts the server with a fixed seed and returns its port. */
static int
server_start(
	const char *script,
	const char *directory,
	pid_t *pid,
	int *input)
{
	char share[PATH_ROOM];
	char log[PATH_ROOM];
	const char *argv[16];
	int to_server[2];
	int from_server[2];
	struct pollfd ready;
	char line[64];
	size_t count;
	ssize_t got;
	int number;
	int port;

	/* The share and the log. */
	(void)snprintf(share, sizeof(share), "data=%s/share", directory);
	(void)mkdir(share + 5, 0700);
	(void)snprintf(log, sizeof(log), "%s/log-replay", directory);
	(void)unlink(log);
	argv[0] = "/usr/bin/python3";
	argv[1] = script;
	argv[2] = "--share";
	argv[3] = share;
	argv[4] = "--user";
	argv[5] = "kei:" PASSWORD;
	argv[6] = "--log";
	argv[7] = log;
	argv[8] = "--seed";
	argv[9] = "1";
	argv[10] = NULL;

	/* The server runs as a child. */
	if (pipe(to_server) != 0 || pipe(from_server) != 0) {
		perror("pipe");
		exit(2);
	}

	*pid = fork();
	if (*pid < 0) {
		perror("fork");
		exit(2);
	}

	/* The child takes the pipes as its input and output. */
	if (*pid == 0) {
		(void)dup2(to_server[0], 0);
		(void)dup2(from_server[1], 1);
		(void)close(to_server[0]);
		(void)close(to_server[1]);
		(void)close(from_server[0]);
		(void)close(from_server[1]);
		(void)execv(argv[0], (char *const *)argv);
		_exit(127);
	}

	/* The parent keeps the writing end of the input. */
	(void)close(to_server[0]);
	(void)close(from_server[1]);
	*input = to_server[1];

	/* It says "port N" when it listens. */
	count = 0U;
	ready.fd = from_server[0];
	ready.events = POLLIN;
	while (count + 1U < sizeof(line)) {
		number = poll(&ready, 1, WAIT_SECONDS * 1000);
		if (number <= 0)
			break;
		got = read(from_server[0], line + count, 1U);
		if (got != 1 || line[count] == '\n')
			break;
		count++;
	}

	/* The port it chose. */
	line[count] = '\0';
	(void)close(from_server[0]);
	port = 0;
	if (sscanf(line, "port %d", &port) != 1) {
		fprintf(stderr, "the server did not start: %s\n", line);
		exit(2);
	}

	/* Succeeded. */
	return port;
}

/* Ends the server and checks that it saw no client break the protocol. */
static void
server_stop(
	pid_t pid,
	int input,
	const char *log)
{
	char line[512];
	FILE *file;
	int broken;
	int status;

	/* Its input ends, so it stops. */
	(void)close(input);
	(void)waitpid(pid, &status, 0);

	/* No violation in its log. */
	broken = 0;
	file = fopen(log, "r");
	check(file != NULL, "the log");
	if (file == NULL)
		return;
	while (fgets(line, sizeof(line), file) != NULL) {
		if (strncmp(line, "violation ", 10U) == 0)
			broken = 1;
	}

	/* Done with the log. */
	(void)fclose(file);
	check(!broken, "no violation in the log");
}

/* Logs in and connects a tree with the server, keeping every byte it sends. */
static void
record(
	const char *script,
	const char *directory)
{
	struct sockaddr_in address;
	struct smb_client *client;
	struct outcome outcome;
	struct pollfd ready;
	char log[PATH_ROOM];
	const uint8_t *bytes;
	uint64_t counter;
	size_t size;
	size_t at;
	size_t taken;
	ssize_t got;
	pid_t pid;
	int input;
	int port;
	int fd;
	int number;
	int error;

	/* The server and the socket. */
	port = server_start(script, directory, &pid, &input);
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_port = htons((uint16_t)port);
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0 || connect(fd, (const struct sockaddr *)&address, sizeof(address)) != 0) {
		perror("connect");
		exit(2);
	}

	/* Exchanges until the tree is there. */
	error = client_open(&client, &counter);
	check(error == 0, "open");
	memset(&outcome, 0, sizeof(outcome));
	outcome.error = EAGAIN;
	stream_size = 0U;
	at = 0U;
	while (error == 0 && !outcome.tree && outcome.error == EAGAIN) {
		bytes = smb_client_output(client, &size);
		while (bytes != NULL) {
			got = write(fd, bytes, size);
			if (got <= 0)
				break;
			smb_client_written(client, (size_t)got);
			bytes = smb_client_output(client, &size);
		}

		/* Reads more when the client has taken all there is. */
		if (at == stream_size) {
			ready.fd = fd;
			ready.events = POLLIN;
			number = poll(&ready, 1, WAIT_SECONDS * 1000);
			if (number <= 0)
				break;
			got = read(fd, stream + stream_size, sizeof(stream) - stream_size);
			if (got <= 0)
				break;
			stream_size += (size_t)got;
		}

		/* The client takes a frame of it. */
		taken = 0U;
		error = smb_client_input(client, stream + at, stream_size - at, &taken);
		at += taken;
		client_answers(client, &outcome, at);
	}

	/* The session and the tree were made. */
	check(error == 0 && outcome.ready && outcome.tree, "recorded");
	smb_client_close(client);
	(void)close(fd);
	(void)snprintf(log, sizeof(log), "%s/log-replay", directory);
	server_stop(pid, input, log);
}

/* Every bit flipped in turn: before READY none gives a session, after it none gives a tree. */
static void
test_flips(
	size_t ready_at)
{
	static uint8_t changed[STREAM_ROOM];
	struct outcome outcome;
	char what[80];
	size_t offset;
	unsigned bit;

	/* One bit of the record at a time. */
	memcpy(changed, stream, stream_size);
	for (offset = 0U; offset < stream_size; offset++) {
		for (bit = 0U; bit < 8U; bit++) {
			changed[offset] ^= (uint8_t)(1U << bit);
			replay(changed, stream_size, &outcome);
			(void)snprintf(what, sizeof(what), "bit %u of byte %zu", bit, offset);
			if (offset < ready_at) {
				check(!outcome.ready && !outcome.tree, what);
			} else {
				check(!outcome.tree, what);
			}

			changed[offset] ^= (uint8_t)(1U << bit);
		}
	}
}

/* Cut at every length, the connection only waits for more. */
static void
test_cuts(void)
{
	struct outcome outcome;
	char what[80];
	size_t length;

	/* Every shorter length. */
	for (length = 0U; length < stream_size; length++) {
		replay(stream, length, &outcome);
		(void)snprintf(what, sizeof(what), "cut at %zu", length);
		check(outcome.error == EAGAIN && !outcome.tree, what);
	}
}

/* Strings of random bytes, some behind a length or a part of the record, for the sanitizers. */
static void
test_random(void)
{
	static uint8_t bytes[RANDOM_ROOM];
	struct outcome outcome;
	size_t length;
	size_t index;
	size_t kept;
	unsigned string;
	unsigned kind;

	/* A third each: all random, random behind a frame length and a header's start, the record with bytes spoiled. */
	for (string = 0U; string < RANDOM_STRINGS; string++) {
		kind = string % 3U;
		length = 1U + (size_t)rand() % RANDOM_ROOM;
		for (index = 0U; index < length; index++)
			bytes[index] = (uint8_t)rand();

		/* Behind a length that fits and the record's first bytes, or the record with some bytes spoiled. */
		if (kind == 1U && length >= 8U) {
			bytes[0] = 0U;
			bytes[1] = 0U;
			bytes[2] = (uint8_t)((length - 4U) >> 8);
			bytes[3] = (uint8_t)(length - 4U);
			memcpy(bytes + 4, stream + 4, length >= 8U + 64U ? 64U : 4U);
		} else if (kind == 2U) {
			kept = stream_size;
			if (kept > length)
				kept = length;
			memcpy(bytes, stream, kept);

			/* Four of its bytes are random. */
			for (index = 0U; index < 4U; index++)
				bytes[(size_t)rand() % length] = (uint8_t)rand();
		}

		replay(bytes, length, &outcome);
		check(outcome.error != 0, "a random string");
	}
}
