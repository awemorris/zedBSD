/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the SMB client's connection: NEGOTIATE to a ready
 * session, ECHO, trees, the check of the negotiation and LOGOFF, against
 * tests/smb-server-fake.py over a socket of 127.0.0.1, with every dialect,
 * way to sign, cipher and way to log in, and with a server that misbehaves.
 * Every way the connection ends must leave no password hash, key or random
 * byte of the login in the client.
 *
 *   smb-client-host-test SERVER.py DIRECTORY
 *
 * The harness at the head (a server process, a socket loop around the
 * client, the server's log) serves the tests of the later requests too.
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
#include <time.h>
#include <unistd.h>

#include "userland/base/libntlm/ntlm.h"
#include "userland/base/libsmbclient/smb-client-private.h"
#include "userland/base/libsmbclient/smb-wire.h"

/* The password of the accounts, and of the ones with other alphabets (UTF-8). */
#define PASSWORD		"Xq7-amber-kettle"
#define PASSWORD_JAPANESE	"\xe3\x81\xb1\xe3\x81\x99\xe3\x82\x8f\xe3\x83\xbc\xe3\x81\xa9"
#define PASSWORD_CYRILLIC	"\xd0\xbf\xd0\xb0\xd1\x80\xd0\xbe\xd0\xbb\xd1\x8c"

/* How long one request, and the end of the server, may take. */
#define WAIT_SECONDS		10

/* The status of a share that is not there (MS-ERREF). */
#define STATUS_BAD_NETWORK_NAME	0xc00000ccU

/* Any reply, for link_run; a ready session has id 0. */
#define ANY_ID			0xffffffffU

/* The largest read and write of the server, with requests of several credits and without. */
#define LARGE_IO		1048576U
#define SMALL_IO		65536U

/* The most server arguments of one start. */
#define ARGUMENTS_MAX		32

/* The most bytes of a path, of the server's log and of one frame kept for a replay. */
#define PATH_ROOM		512U
#define LOG_ROOM		(4U * 1024U * 1024U)
#define RECORD_ROOM		4096U

/* A server that runs: its process, the pipe that ends it, its port and its log. */
struct server {
	pid_t pid;
	int input;
	int port;
	char log[PATH_ROOM];
};

/* A client and its socket, with the bytes received and not yet taken.  chunk is 0 for random pieces. */
struct link {
	struct smb_client *client;
	int fd;
	uint8_t buffer[8192];
	size_t have;
	size_t chunk;
};

/* One frame the server sent, without the four bytes of its length. */
struct record {
	uint8_t bytes[RECORD_ROOM];
	size_t size;
};

/* What a replayed frame is changed to: width bytes of value at offset. */
struct mutation {
	const char *name;
	unsigned frame;
	size_t offset;
	size_t width;
	uint64_t value;
};

/* How many checks ran and how many failed. */
static unsigned long checks;
static unsigned long failures;

/* The fake server, the directory of the run and the share it serves. */
static const char *server_script;
static const char *directory;
static char share_option[PATH_ROOM];

/* The number of the next server's log. */
static unsigned servers;

/* The name of the test that runs, for a failure. */
static char context[512];

static void check(int condition, const char *what);
static void server_start(struct server *server, const char *const *arguments);
static void server_stop(struct server *server);
static char *log_read(const struct server *server);
static int log_has(const struct server *server, const char *text);
static int log_last(const struct server *server, const char *word, char *line, size_t size);
static int link_open(struct link *link, const struct server *server, const struct smb_client_options *options);
static void link_close(struct link *link);
static void link_flush(struct link *link);
static int link_read(struct link *link);
static void link_feed(struct link *link);
static int link_run(struct link *link, uint32_t id, struct smb_client_reply *reply);
static void options_default(struct smb_client_options *options);
static int all_zero(const void *bytes, size_t size);
static void secrets_gone(const struct smb_client *client);
static void login_secrets_gone(const struct smb_client *client);
static void after_end(struct link *link, int error);
static size_t run_echoes(struct link *link, size_t total);
static void expect_ready(const char *name, const char *const *server_options, const struct smb_client_options *options,
    size_t echoes);
static void expect_end(const char *name, const char *const *server_options, const struct smb_client_options *options,
    int error, enum smb_failure_reason reason, uint32_t status);
static void expect_echo_end(const char *name, const char *const *server_options, const struct smb_client_options *options,
    int error, enum smb_failure_reason reason, uint32_t status);
static void expect_facts(const char *name, const char *const *server_options, const struct smb_client_options *options,
    uint16_t dialect, uint16_t cipher, uint16_t signing, int encrypted, uint32_t io_max);
static void check_login_line(const struct server *server, const struct smb_client_facts *facts);
static void test_arguments(void);
static void test_matrix_old(void);
static void test_matrix_311(void);
static void test_options_of_server(void);
static void test_logins(void);
static void test_refusals(void);
static void test_bad_server(void);
static void test_flow(void);
static void test_replay(void);
static int tree_ask(struct link *link, const char *share, struct smb_client_reply *reply);
static int tree_end_ask(struct link *link, uint32_t tree, struct smb_client_reply *reply);
static unsigned log_count(const struct server *server, const char *word);
static void test_tree_life(const char *name, const char *const *server_options, const struct smb_client_options *options);
static void test_trees(void);
static void test_tree_limits(void);
static void test_tree_encryption(void);
static void expect_validate(const char *name, const char *const *server_options, const struct smb_client_options *options,
    unsigned checked);
static void expect_tree_end(const char *name, const char *const *server_options, const struct smb_client_options *options,
    int error, enum smb_failure_reason reason, uint32_t status);
static void test_validate(void);
static void test_bad_trees(void);
static int random_fixed(void *context_bytes, uint8_t *bytes, size_t size);
static int random_fails(void *context_bytes, uint8_t *bytes, size_t size);
static void replay_record(struct record *records, size_t count);
static int replay_step(struct smb_client *client, const struct record *record);
static void replay_one(const struct record *records, const struct mutation *mutation);
static void replay_options(struct smb_client_options *options, uint64_t *counter);

/*
 * Runs every group of checks and reports how they went.
 */
int
main(
	int argc,
	char **argv)
{
	int written;

	/* Takes the server's script and the directory of the run. */
	if (argc != 3) {
		fprintf(stderr, "usage: smb-client-host-test SERVER.py DIRECTORY\n");
		return 2;
	}

	/* Takes where to run. */
	server_script = argv[1];
	directory = argv[2];

	/* The directory the server shares. */
	written = snprintf(share_option, sizeof(share_option), "data=%s/share", directory);
	if (written < 0 || (size_t)written >= sizeof(share_option))
		return 2;
	(void)mkdir(share_option + 5, 0700);

	/* A server that closed must not end the test with a signal. */
	(void)signal(SIGPIPE, SIG_IGN);
	setvbuf(stdout, NULL, _IONBF, 0);
	srand(1);

	/* The groups. */
	test_arguments();
	test_matrix_old();
	test_matrix_311();
	test_options_of_server();
	test_logins();
	test_refusals();
	test_bad_server();
	test_flow();
	test_replay();
	test_trees();
	test_tree_limits();
	test_tree_encryption();
	test_validate();
	test_bad_trees();

	/* Tells how it went. */
	printf("smb-client: %lu checks, %lu failures, %u servers\n", checks, failures, servers);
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
	/* A failure names its test. */
	checks++;
	if (condition)
		return;
	failures++;
	printf("FAIL [%s] %s\n", context, what);
}

/* Starts the server with the share, the accounts, a log and the given arguments, and reads its port. */
static void
server_start(
	struct server *server,
	const char *const *arguments)
{
	const char *argv[ARGUMENTS_MAX];
	int to_server[2];
	int from_server[2];
	struct pollfd ready;
	char line[64];
	size_t count;
	size_t at;
	size_t index;
	ssize_t got;
	int number;

	/* The log of this server. */
	servers++;
	(void)snprintf(server->log, sizeof(server->log), "%s/log-%u", directory, servers);
	(void)unlink(server->log);

	/* The command line. */
	at = 0U;
	argv[at++] = "/usr/bin/python3";
	argv[at++] = server_script;
	argv[at++] = "--share";
	argv[at++] = share_option;
	argv[at++] = "--user";
	argv[at++] = "kei:" PASSWORD;
	argv[at++] = "--user";
	argv[at++] = "kei@example.test:" PASSWORD;
	argv[at++] = "--user";
	argv[at++] = "jp:" PASSWORD_JAPANESE;
	argv[at++] = "--user";
	argv[at++] = "ru:" PASSWORD_CYRILLIC;
	argv[at++] = "--log";
	argv[at++] = server->log;
	for (index = 0U; arguments != NULL && arguments[index] != NULL && at + 1U < ARGUMENTS_MAX; index++)
		argv[at++] = arguments[index];
	argv[at] = NULL;

	/* The pipes of its input and output. */
	if (pipe(to_server) != 0 || pipe(from_server) != 0) {
		perror("pipe");
		exit(2);
	}

	/* The server runs as a child. */
	server->pid = fork();
	if (server->pid < 0) {
		perror("fork");
		exit(2);
	}

	/* The child takes the pipes as its input and output. */
	if (server->pid == 0) {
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
	server->input = to_server[1];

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

	/* Ends the line. */
	line[count] = '\0';
	(void)close(from_server[0]);

	/* The port it chose. */
	server->port = 0;
	if (sscanf(line, "port %d", &server->port) != 1) {
		fprintf(stderr, "the server did not start: %s\n", line);
		exit(2);
	}
}

/* Ends the server and checks that it saw no client break the protocol. */
static void
server_stop(
	struct server *server)
{
	struct timespec pause;
	char *text;
	pid_t ended;
	int status;
	int tries;

	/* Its input ends, so it stops. */
	(void)close(server->input);

	/* Waits for it, and kills only it if it does not stop. */
	pause.tv_sec = 0;
	pause.tv_nsec = 10000000;
	ended = 0;
	for (tries = 0; tries < WAIT_SECONDS * 100 && ended == 0; tries++) {
		ended = waitpid(server->pid, &status, WNOHANG);
		if (ended == 0)
			(void)nanosleep(&pause, NULL);
	}

	/* One that does not stop is killed, and only it. */
	if (ended == 0) {
		(void)kill(server->pid, SIGKILL);
		(void)waitpid(server->pid, &status, 0);
		check(0, "the server stopped");
	}

	/* The client broke no rule. */
	text = log_read(server);
	check(strstr(text, "\nviolation ") == NULL && strncmp(text, "violation ", 10) != 0, "no violation in the log");
	check(strstr(text, PASSWORD) == NULL, "no password in the log");
	free(text);
}

/* The whole log of a server as a string. */
static char *
log_read(
	const struct server *server)
{
	FILE *file;
	char *text;
	size_t size;

	/* Reads it at once. */
	text = malloc(LOG_ROOM);
	if (text == NULL)
		exit(2);
	size = 0U;
	file = fopen(server->log, "rb");
	if (file != NULL) {
		size = fread(text, 1U, LOG_ROOM - 1U, file);
		(void)fclose(file);
	}

	/* Ends the string. */
	text[size] = '\0';

	/* Succeeded. */
	return text;
}

/* Whether the log has the text. */
static int
log_has(
	const struct server *server,
	const char *text)
{
	char *log;
	int found;

	/* Looks in the whole log. */
	log = log_read(server);
	found = strstr(log, text) != NULL;
	free(log);

	/* Succeeded. */
	return found;
}

/* The last line of the log that starts with the word; 0 when there is none. */
static int
log_last(
	const struct server *server,
	const char *word,
	char *line,
	size_t size)
{
	char *log;
	char *at;
	char *next;
	size_t length;
	size_t word_length;
	int found;

	/* Goes through the lines. */
	log = log_read(server);
	word_length = strlen(word);
	found = 0;
	for (at = log; *at != '\0'; at = next) {
		next = strchr(at, '\n');
		if (next == NULL)
			next = at + strlen(at);
		length = (size_t)(next - at);
		if (length > word_length && strncmp(at, word, word_length) == 0 && length < size) {
			memcpy(line, at, length);
			line[length] = '\0';
			found = 1;
		}

		/* Past the newline. */
		if (*next == '\n')
			next++;
	}

	/* The log is done with. */
	free(log);

	/* Succeeded. */
	return found;
}

/* Opens a client and connects it to the server.  Returns what smb_client_open returned. */
static int
link_open(
	struct link *link,
	const struct server *server,
	const struct smb_client_options *options)
{
	struct sockaddr_in address;
	int error;

	/* The client comes first: it may refuse its options. */
	memset(link, 0, sizeof(*link));
	link->fd = -1;
	error = smb_client_open(options, &link->client);
	if (error != 0)
		return error;

	/* The socket to the server. */
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_port = htons((uint16_t)server->port);
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	link->fd = socket(AF_INET, SOCK_STREAM, 0);
	if (link->fd < 0 || connect(link->fd, (const struct sockaddr *)&address, sizeof(address)) != 0) {
		perror("connect");
		exit(2);
	}

	/* Succeeded. */
	return 0;
}

/* Closes the socket and frees the client. */
static void
link_close(
	struct link *link)
{
	/* Both may be missing. */
	if (link->fd >= 0)
		(void)close(link->fd);
	smb_client_close(link->client);
	link->client = NULL;
	link->fd = -1;
}

/* Sends everything the client has queued. */
static void
link_flush(
	struct link *link)
{
	const uint8_t *bytes;
	size_t size;
	ssize_t written;

	/* Writes until the output is empty or the server is gone. */
	for (;;) {
		bytes = smb_client_output(link->client, &size);
		if (bytes == NULL)
			return;
		written = write(link->fd, bytes, size);
		if (written <= 0)
			return;
		smb_client_written(link->client, (size_t)written);
	}
}

/* Reads more from the server into the buffer.  Returns 0, EPIPE (closed) or ETIMEDOUT. */
static int
link_read(
	struct link *link)
{
	struct pollfd ready;
	ssize_t got;
	int number;

	/* Waits for bytes. */
	ready.fd = link->fd;
	ready.events = POLLIN;
	number = poll(&ready, 1, WAIT_SECONDS * 1000);
	if (number <= 0)
		return ETIMEDOUT;

	/* Takes what there is. */
	got = read(link->fd, link->buffer + link->have, sizeof(link->buffer) - link->have);
	if (got <= 0)
		return EPIPE;
	link->have += (size_t)got;

	/* Succeeded. */
	return 0;
}

/* Gives the client a piece of what was received. */
static void
link_feed(
	struct link *link)
{
	size_t piece;
	size_t taken;

	/* A piece of the configured size, or of a random one. */
	piece = link->chunk;
	if (piece == 0U)
		piece = 1U + (size_t)rand() % 4096U;
	if (piece > link->have)
		piece = link->have;

	/* What it did not take stays. */
	(void)smb_client_input(link->client, link->buffer, piece, &taken);
	memmove(link->buffer, link->buffer + taken, link->have - taken);
	link->have -= taken;
}

/* Runs the socket until the answer of id (or any) arrives, or the connection ends.  Returns 0 or the errno. */
static int
link_run(
	struct link *link,
	uint32_t id,
	struct smb_client_reply *reply)
{
	time_t deadline;
	time_t now;
	int error;

	/* Takes answers, then sends and receives, until the deadline. */
	deadline = time(NULL) + WAIT_SECONDS;
	for (;;) {
		error = smb_client_next(link->client, reply);
		if (error == 0) {
			if (id == ANY_ID || reply->id == id)
				return 0;
			check(0, "an answer nothing waits for");
			continue;
		}

		/* Anything but "nothing yet" ends the run. */
		if (error != EAGAIN)
			return error;

		/* The connection needs bytes. */
		link_flush(link);
		now = time(NULL);
		if (now > deadline)
			return ETIMEDOUT;
		if (link->have == 0U) {
			error = link_read(link);
			if (error != 0)
				return error;
		}

		/* The client takes a piece of it. */
		link_feed(link);
	}
}

/* The options of an account that logs in with its password. */
static void
options_default(
	struct smb_client_options *options)
{
	/* Every dialect, no flags. */
	memset(options, 0, sizeof(*options));
	options->host = "nas.example";
	options->user = "kei";
	options->password = PASSWORD;
	options->dialect_min = SMB_DIALECT_210;
	options->dialect_max = SMB_DIALECT_311;
	options->wall_time.tv_sec = time(NULL);
}

/* Whether every byte is 0. */
static int
all_zero(
	const void *bytes,
	size_t size)
{
	const uint8_t *at;
	size_t index;

	/* Looks at each one. */
	at = bytes;
	for (index = 0U; index < size; index++) {
		if (at[index] != 0U)
			return 0;
	}

	/* Succeeded. */
	return 1;
}

/* Checks that a client that ended keeps no hash, random byte or key. */
static void
secrets_gone(
	const struct smb_client *client)
{
	static const struct smb_signer no_signer;
	static const struct smb_sealer no_sealer;

	/* The login's secrets. */
	login_secrets_gone(client);

	/* The keys of the session. */
	check(client->keyed == 0, "no longer keyed");
	check(memcmp(&client->signer, &no_signer, sizeof(no_signer)) == 0, "the signer is wiped");
	check(memcmp(&client->sending, &no_sealer, sizeof(no_sealer)) == 0, "the sending key is wiped");
	check(memcmp(&client->receiving, &no_sealer, sizeof(no_sealer)) == 0, "the receiving key is wiped");
}

/* Checks that what only the login needed is gone. */
static void
login_secrets_gone(
	const struct smb_client *client)
{
	/* The hash of the password, the random bytes and the session key. */
	check(all_zero(client->nt_hash, sizeof(client->nt_hash)), "the password's hash is wiped");
	check(all_zero(client->client_challenge, sizeof(client->client_challenge)), "the client challenge is wiped");
	check(all_zero(client->random_key, sizeof(client->random_key)), "the random key is wiped");
	check(all_zero(client->session_key, sizeof(client->session_key)), "the session key is wiped");
}

/* Checks how a connection that ended answers afterwards. */
static void
after_end(
	struct link *link,
	int error)
{
	struct smb_client_reply reply;
	uint8_t byte;
	uint32_t id;
	size_t taken;
	int result;

	/* Every later call gives the errno the connection ended with, and takes nothing. */
	result = smb_client_next(link->client, &reply);
	check(result == error, "next gives the errno again");
	result = smb_client_echo(link->client, &id);
	check(result == error, "a request gives the errno");
	byte = 0U;
	taken = 1U;
	result = smb_client_input(link->client, &byte, 1U, &taken);
	check(result == error && taken == 0U, "input gives the errno and takes nothing");
	check(smb_client_room(link->client) == 0U, "no room after the end");
}

/* Sends total ECHOs with as many on their way as the client takes.  Returns the most that were. */
static size_t
run_echoes(
	struct link *link,
	size_t total)
{
	struct smb_client_reply reply;
	uint32_t id;
	size_t sent;
	size_t received;
	size_t peak;
	int error;

	/* Sends while it can, then takes one answer. */
	sent = 0U;
	received = 0U;
	peak = 0U;
	while (received < total) {
		while (sent < total) {
			error = smb_client_echo(link->client, &id);
			if (error == EAGAIN)
				break;
			check(error == 0 && id != 0U, "an ECHO is queued");
			if (error != 0)
				return peak;
			sent++;
		}

		/* The most on their way so far. */
		if (sent - received > peak)
			peak = sent - received;

		/* The next answer is an ECHO that succeeded. */
		error = link_run(link, ANY_ID, &reply);
		check(error == 0, "an ECHO is answered");
		if (error != 0)
			return peak;
		check(reply.type == SMB_REPLY_ECHO && reply.status == 0U && reply.error == 0, "the answer of an ECHO");
		received++;
	}

	/* Succeeded. */
	return peak;
}

/* Logs in, checks the facts against the server's log and sends ECHOs. */
static void
expect_ready(
	const char *name,
	const char *const *server_options,
	const struct smb_client_options *options,
	size_t echoes)
{
	struct server server;
	struct link link;
	struct smb_client_reply reply;
	struct smb_client_facts facts;
	int error;

	/* Logs in. */
	(void)snprintf(context, sizeof(context), "%s", name);
	server_start(&server, server_options);
	error = link_open(&link, &server, options);
	check(error == 0, "open");
	if (error == 0) {
		error = link_run(&link, 0U, &reply);
		check(error == 0 && reply.type == SMB_REPLY_READY, "ready");
		if (error == 0) {
			smb_client_facts(link.client, &facts);
			check_login_line(&server, &facts);
			login_secrets_gone(link.client);
			(void)run_echoes(&link, echoes);
		}
	}

	/* Done with this server. */
	link_close(&link);
	server_stop(&server);
}

/* The connection must end with the given errno, reason and status (0 for any) before it is ready. */
static void
expect_end(
	const char *name,
	const char *const *server_options,
	const struct smb_client_options *options,
	int error,
	enum smb_failure_reason reason,
	uint32_t status)
{
	struct server server;
	struct link link;
	struct smb_client_reply reply;
	struct smb_client_failure failure;
	int result;

	/* Logs in until it ends. */
	(void)snprintf(context, sizeof(context), "%s", name);
	server_start(&server, server_options);
	result = link_open(&link, &server, options);
	check(result == 0, "open");
	if (result == 0) {
		result = link_run(&link, 0U, &reply);
		check(result == error, "the errno of the end");
		smb_client_failure(link.client, &failure);
		check(failure.reason == reason, "the reason of the end");
		if (status != 0U)
			check(failure.status == status, "the status of the end");
		secrets_gone(link.client);
		after_end(&link, error);
	}

	/* Done with this server. */
	link_close(&link);
	server_stop(&server);
}

/* The login succeeds, then an ECHO ends the connection as given. */
static void
expect_echo_end(
	const char *name,
	const char *const *server_options,
	const struct smb_client_options *options,
	int error,
	enum smb_failure_reason reason,
	uint32_t status)
{
	struct server server;
	struct link link;
	struct smb_client_reply reply;
	struct smb_client_failure failure;
	uint32_t id;
	int result;

	/* Logs in, then asks. */
	(void)snprintf(context, sizeof(context), "%s", name);
	server_start(&server, server_options);
	result = link_open(&link, &server, options);
	check(result == 0, "open");
	if (result == 0) {
		result = link_run(&link, 0U, &reply);
		check(result == 0 && reply.type == SMB_REPLY_READY, "ready");
		if (result == 0) {
			result = smb_client_echo(link.client, &id);
			check(result == 0, "echo");
			result = link_run(&link, id, &reply);
			check(result == error, "the errno of the end");
			smb_client_failure(link.client, &failure);
			check(failure.reason == reason, "the reason of the end");
			if (status != 0U)
				check(failure.status == status, "the status of the end");
			secrets_gone(link.client);
			after_end(&link, error);
		}
	}

	/* Done with this server. */
	link_close(&link);
	server_stop(&server);
}

/* Logs in, checks the agreed values, that they are the server's, and whether ECHOs go encrypted. */
static void
expect_facts(
	const char *name,
	const char *const *server_options,
	const struct smb_client_options *options,
	uint16_t dialect,
	uint16_t cipher,
	uint16_t signing,
	int encrypted,
	uint32_t io_max)
{
	struct server server;
	struct link link;
	struct smb_client_reply reply;
	struct smb_client_facts facts;
	char line[256];
	int error;
	int found;

	/* Logs in. */
	(void)snprintf(context, sizeof(context), "%s", name);
	server_start(&server, server_options);
	error = link_open(&link, &server, options);
	check(error == 0, "open");
	if (error == 0) {
		error = link_run(&link, 0U, &reply);
		check(error == 0 && reply.type == SMB_REPLY_READY, "ready");
	}

	/* The session is checked only when there is one. */
	if (error == 0) {
		smb_client_facts(link.client, &facts);
		check(facts.dialect == dialect, "the dialect");
		check(facts.cipher == cipher, "the cipher");
		check(facts.signing == signing, "the way to sign");
		check(facts.encrypted == encrypted, "whether all is encrypted");
		check(facts.session != 0U && facts.anonymous == 0 && facts.guest == 0, "a session of an account");
		check(facts.read_max == io_max && facts.write_max == io_max, "the sizes");
		check(link.client->keyed == 1, "the session has keys");
		login_secrets_gone(link.client);
		check_login_line(&server, &facts);

		/* The ECHOs are signed, or encrypted with all the rest. */
		(void)run_echoes(&link, 200U);
		found = log_last(&server, "request 1 ECHO ", line, sizeof(line));
		check(found, "ECHOs in the log");
		if (found) {
			check(strstr(line, encrypted ? "sealed=1" : "sealed=0") != NULL, "encrypted or not");
			check(strstr(line, encrypted ? "signed=0" : "signed=1") != NULL, "signed or not");
		}
	}

	/* Done with this server. */
	link_close(&link);
	server_stop(&server);
}

/* Checks that what was agreed is what the server logged. */
static void
check_login_line(
	const struct server *server,
	const struct smb_client_facts *facts)
{
	char line[256];
	const char *at;
	unsigned dialect;
	int cipher;
	int signing;
	int found;

	/* The line of the login. */
	found = log_last(server, "login 1 ", line, sizeof(line));
	check(found, "a login line");
	if (!found)
		return;

	/* Its values. */
	at = strstr(line, "dialect=");
	check(at != NULL && sscanf(at, "dialect=%x cipher=%d signing=%d", &dialect, &cipher, &signing) == 3, "values");
	if (at == NULL)
		return;
	check(dialect == facts->dialect, "the log's dialect");
	check(cipher == (int)facts->cipher, "the log's cipher");
	check(signing == (int)facts->signing, "the log's way to sign");
}

/* The options open refuses, and what it copies. */
static void
test_arguments(void)
{
	static uint8_t hash[16];
	struct smb_client_options options;
	struct smb_client *client;
	char long_name[257];
	int error;
	int step;
	uint64_t calls;

	/* Each wrong option is refused and gives no client. */
	(void)snprintf(context, sizeof(context), "arguments");
	memset(long_name, 'a', 256);
	long_name[256] = '\0';
	for (step = 0; step < 16; step++) {
		options_default(&options);
		error = EINVAL;
		switch (step) {
		case 0:
			options.host = NULL;
			break;
		case 1:
			options.host = "";
			break;
		case 2:
			options.dialect_min = 0x0202U;
			break;
		case 3:
			options.dialect_max = 0x0312U;
			break;
		case 4:
			options.dialect_min = SMB_DIALECT_311;
			options.dialect_max = SMB_DIALECT_300;
			break;
		case 5:
			options.password = NULL;
			break;
		case 6:
			options.nt_hash = hash;
			break;
		case 7:
			options.flags = SMB_CLIENT_ANONYMOUS | SMB_CLIENT_ENCRYPT;
			break;
		case 8:
			options.flags = 0x80U;
			break;
		case 9:
			options.user = NULL;
			break;
		case 10:
			options.host = "bad\xff";
			break;
		case 11:
			options.user = "bad\xc0\x80";
			break;
		case 12:
			options.password = "bad\xfe";
			break;
		case 13:
			options.host = long_name;
			error = ENAMETOOLONG;
			break;
		case 14:
			options.user = long_name;
			error = ENAMETOOLONG;
			break;
		default:
			options.domain = long_name;
			error = ENAMETOOLONG;
			break;
		}

		/* The options are refused and no client is given. */
		client = (struct smb_client *)&options;
		(void)snprintf(context, sizeof(context), "arguments %d", step);
		check(smb_client_open(&options, &client) == error, "the errno of a wrong option");
		check(client == NULL, "no client");
	}

	/* 255 bytes are allowed. */
	(void)snprintf(context, sizeof(context), "arguments long");
	long_name[255] = '\0';
	options_default(&options);
	options.host = long_name;
	options.user = long_name;
	options.domain = long_name;
	error = smb_client_open(&options, &client);
	check(error == 0, "names of 255 bytes");
	smb_client_close(client);

	/* DOMAIN\user names the domain only when none is given; user@realm stays whole. */
	(void)snprintf(context, sizeof(context), "arguments names");
	options_default(&options);
	options.user = "DOM\\kei";
	error = smb_client_open(&options, &client);
	check(error == 0 && strcmp(client->domain, "DOM") == 0 && strcmp(client->user, "kei") == 0, "DOMAIN\\user");
	smb_client_close(client);
	options.domain = "";
	error = smb_client_open(&options, &client);
	check(error == 0 && strcmp(client->domain, "DOM") == 0, "DOMAIN\\user with an empty domain");
	smb_client_close(client);
	options.domain = "OTHER";
	error = smb_client_open(&options, &client);
	check(error == 0 && strcmp(client->domain, "OTHER") == 0 && strcmp(client->user, "DOM\\kei") == 0, "a given domain");
	smb_client_close(client);
	options.domain = NULL;
	options.user = "kei@example.test";
	error = smb_client_open(&options, &client);
	check(error == 0 && client->domain[0] == '\0' && strcmp(client->user, "kei@example.test") == 0, "user@realm");
	smb_client_close(client);

	/* A failing source of random bytes is reported, whichever draw fails. */
	(void)snprintf(context, sizeof(context), "arguments random");
	for (calls = 1U; calls <= 4U; calls++) {
		uint64_t left;

		options_default(&options);
		left = calls;
		options.random = random_fails;
		options.random_context = &left;
		client = (struct smb_client *)&options;
		check(smb_client_open(&options, &client) == EIO && client == NULL, "the error of random");
	}

	/* Before the session, nothing is queued and nothing is known. */
	(void)snprintf(context, sizeof(context), "before ready");
	options_default(&options);
	error = smb_client_open(&options, &client);
	check(error == 0, "open");
	if (error == 0) {
		struct smb_client_facts facts;
		struct smb_client_failure failure;
		struct smb_client_reply reply;
		uint32_t id;

		check(smb_client_echo(client, &id) == EAGAIN, "a request before ready");
		check(smb_client_echo(client, NULL) == EINVAL, "no id");
		check(smb_client_room(client) == 0U, "no room before ready");
		check(smb_client_next(client, &reply) == EAGAIN, "nothing to answer");
		memset(&facts, 0xff, sizeof(facts));
		smb_client_facts(client, &facts);
		check(facts.dialect == 0U && facts.session == 0U && facts.read_max == 0U, "no facts");
		smb_client_failure(client, &failure);
		check(failure.reason == SMB_FAILURE_NONE, "no failure");
		smb_client_close(client);
	}

	/* Closing nothing is allowed. */
	smb_client_close(NULL);
}

/* 2.1, 3.0 and 3.0.2 with and without a cipher and encryption. */
static void
test_matrix_old(void)
{
	static const char *const only210[] = { "--dialect", "210", NULL };
	static const char *const only210_small[] = { "--dialect", "210", "--no-large-mtu", NULL };
	static const char *const dialects[2] = { "300", "302" };
	static const uint16_t values[2] = { SMB_DIALECT_300, SMB_DIALECT_302 };
	struct smb_client_options options;
	const char *server_options[8];
	char name[128];
	unsigned dialect;
	unsigned cipher;
	unsigned encrypt;
	size_t at;

	/* 2.1: HMAC-SHA256 and no cipher, with requests of one or several credits. */
	options_default(&options);
	expect_facts("2.1", only210, &options, SMB_DIALECT_210, 0U, SMB_SIGNING_HMAC_SHA256, 0, LARGE_IO);
	expect_facts("2.1 without large MTU", only210_small, &options, SMB_DIALECT_210, 0U, SMB_SIGNING_HMAC_SHA256, 0,
	    SMALL_IO);
	options.dialect_max = SMB_DIALECT_210;
	expect_facts("2.1 only offered", NULL, &options, SMB_DIALECT_210, 0U, SMB_SIGNING_HMAC_SHA256, 0, LARGE_IO);

	/* 3.0 and 3.0.2: AES-CMAC, and AES-128-CCM when the server has the capability. */
	for (dialect = 0U; dialect < 2U; dialect++) {
		for (cipher = 0U; cipher < 2U; cipher++) {
			/* Plain, encrypted as the server asks, and as the client asks. */
			for (encrypt = 0U; encrypt < 3U; encrypt++) {
				options_default(&options);
				if (encrypt == 2U)
					options.flags = SMB_CLIENT_ENCRYPT;
				at = 0U;
				server_options[at++] = "--dialect";
				server_options[at++] = dialects[dialect];
				server_options[at++] = "--cipher";
				server_options[at++] = cipher != 0U ? "128-ccm" : "none";
				if (encrypt == 1U)
					server_options[at++] = "--encrypt-session";
				server_options[at] = NULL;
				(void)snprintf(name, sizeof(name), "%s cipher %u encrypt %u", dialects[dialect], cipher, encrypt);

				/* A session that must be encrypted needs a cipher. */
				if (encrypt != 0U && cipher == 0U) {
					expect_end(name, server_options, &options, EPROTONOSUPPORT, SMB_FAILURE_ENCRYPTION, 0U);
					continue;
				}

				/* The session is what the server offers. */
				expect_facts(name, server_options, &options, values[dialect],
				    cipher != 0U ? SMB_CIPHER_AES128_CCM : 0U, SMB_SIGNING_AES_CMAC, encrypt != 0U, LARGE_IO);
			}
		}
	}
}

/* 3.1.1: every way to sign against every cipher, plain, encrypted by the server and by the client. */
static void
test_matrix_311(void)
{
	static const char *const signings[4] = { "gmac", "cmac", "hmac", "none" };
	static const uint16_t signing_values[4] = {
		SMB_SIGNING_AES_GMAC, SMB_SIGNING_AES_CMAC, SMB_SIGNING_HMAC_SHA256, SMB_SIGNING_AES_CMAC
	};
	static const char *const ciphers[5] = { "128-gcm", "256-gcm", "128-ccm", "256-ccm", "none" };
	static const uint16_t cipher_values[5] = {
		SMB_CIPHER_AES128_GCM, SMB_CIPHER_AES256_GCM, SMB_CIPHER_AES128_CCM, SMB_CIPHER_AES256_CCM, 0U
	};
	struct smb_client_options options;
	const char *server_options[8];
	const char *server_encrypts[8];
	char name[128];
	unsigned signing;
	unsigned cipher;
	size_t at;

	/* One server that leaves encryption to the client, one that asks for it. */
	for (signing = 0U; signing < 4U; signing++) {
		for (cipher = 0U; cipher < 5U; cipher++) {
			at = 0U;
			server_options[at++] = "--signing";
			server_options[at++] = signings[signing];
			server_options[at++] = "--cipher";
			server_options[at++] = ciphers[cipher];
			server_options[at] = NULL;
			memcpy(server_encrypts, server_options, sizeof(server_options));
			server_encrypts[at] = "--encrypt-session";
			server_encrypts[at + 1U] = NULL;

			options_default(&options);
			(void)snprintf(name, sizeof(name), "311 %s %s", signings[signing], ciphers[cipher]);
			expect_facts(name, server_options, &options, SMB_DIALECT_311, cipher_values[cipher],
			    signing_values[signing], 0, LARGE_IO);

			/* The client asks for encryption. */
			(void)snprintf(name, sizeof(name), "311 %s %s client encrypts", signings[signing], ciphers[cipher]);
			options.flags = SMB_CLIENT_ENCRYPT;
			if (cipher_values[cipher] == 0U)
				expect_end(name, server_options, &options, EPROTONOSUPPORT, SMB_FAILURE_ENCRYPTION, 0U);
			else
				expect_facts(name, server_options, &options, SMB_DIALECT_311, cipher_values[cipher],
				    signing_values[signing], 1, LARGE_IO);

			/* The server asks for it. */
			(void)snprintf(name, sizeof(name), "311 %s %s server encrypts", signings[signing], ciphers[cipher]);
			options.flags = 0U;
			if (cipher_values[cipher] == 0U)
				expect_end(name, server_encrypts, &options, EPROTONOSUPPORT, SMB_FAILURE_ENCRYPTION, 0U);
			else
				expect_facts(name, server_encrypts, &options, SMB_DIALECT_311, cipher_values[cipher],
				    signing_values[signing], 1, LARGE_IO);
		}
	}
}

/* Servers that leave something out, and ones that grant few credits. */
static void
test_options_of_server(void)
{
	static const char *const names[7] = {
		"no timestamp", "no key exchange", "empty blob", "junk blob", "one credit", "two credits", "three credits"
	};
	static const char *const variants[7][3] = {
		{ "--no-timestamp", NULL },
		{ "--no-key-exchange", NULL },
		{ "--blob", "empty", NULL },
		{ "--blob", "junk", NULL },
		{ "--credits", "1", NULL },
		{ "--credits", "2", NULL },
		{ "--credits", "3", NULL }
	};
	struct smb_client_options options;
	unsigned index;

	/* Each must still give a session and answer ECHOs. */
	options_default(&options);
	for (index = 0U; index < 7U; index++)
		expect_ready(names[index], variants[index], &options, 200U);

	/* The signing of 2.1 and 3.0 without a timestamp. */
	options.dialect_max = SMB_DIALECT_300;
	expect_ready("3.0 without timestamp", variants[0], &options, 20U);
	options.dialect_max = SMB_DIALECT_210;
	expect_ready("2.1 with one credit", variants[4], &options, 20U);
}

/* The ways to log in that succeed. */
static void
test_logins(void)
{
	static const char *const guest[] = { "--guest", NULL };
	static const char *const anonymous[] = { "--anonymous", NULL };
	struct server server;
	struct link link;
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct smb_client_facts facts;
	uint8_t hash[16];
	int error;

	/* With the NT hash instead of the password. */
	options_default(&options);
	error = ntlm_password_hash(PASSWORD, hash);
	(void)snprintf(context, sizeof(context), "nt hash");
	check(error == 0, "the hash");
	options.password = NULL;
	options.nt_hash = hash;
	expect_ready("nt hash", NULL, &options, 3U);

	/* A domain in the name, a realm, and other alphabets. */
	options_default(&options);
	options.user = "DOM\\kei";
	expect_ready("DOMAIN\\user", NULL, &options, 3U);
	options.user = "kei@example.test";
	expect_ready("user@realm", NULL, &options, 3U);
	options.user = "jp";
	options.password = PASSWORD_JAPANESE;
	expect_ready("a Japanese password", NULL, &options, 3U);
	options.user = "ru";
	options.password = PASSWORD_CYRILLIC;
	expect_ready("a Cyrillic password", NULL, &options, 3U);

	/* A guest is let in only when asked for; it has no keys and signs nothing. */
	options_default(&options);
	options.user = "somebody";
	expect_end("guest refused", guest, &options, EPERM, SMB_FAILURE_GUEST, 0U);
	options.flags = SMB_CLIENT_GUEST;
	(void)snprintf(context, sizeof(context), "guest");
	server_start(&server, guest);
	error = link_open(&link, &server, &options);
	check(error == 0, "open");
	if (error == 0) {
		error = link_run(&link, 0U, &reply);
		check(error == 0 && reply.type == SMB_REPLY_READY, "ready");
	}

	/* What a guest is. */
	if (error == 0) {
		smb_client_facts(link.client, &facts);
		check(facts.guest == 1 && facts.anonymous == 0 && facts.encrypted == 0, "a guest");
		check(link.client->keyed == 0, "a guest has no keys");
		login_secrets_gone(link.client);
		(void)run_echoes(&link, 10U);
		check(log_has(&server, "login 1 somebody guest "), "the server let a guest in");
		check(log_has(&server, "signed=0 sealed=0 related=0 tree=0"), "ECHOs are not signed");
	}

	/* Done with this server. */
	link_close(&link);
	server_stop(&server);

	/* A guest cannot encrypt. */
	options.flags = SMB_CLIENT_GUEST | SMB_CLIENT_ENCRYPT;
	expect_end("guest with encryption", guest, &options, EPROTONOSUPPORT, SMB_FAILURE_ENCRYPTION, 0U);

	/* Anonymous: no account, no password, no keys. */
	options_default(&options);
	options.user = NULL;
	options.password = NULL;
	options.flags = SMB_CLIENT_ANONYMOUS;
	(void)snprintf(context, sizeof(context), "anonymous");
	server_start(&server, anonymous);
	error = link_open(&link, &server, &options);
	check(error == 0, "open");
	if (error == 0) {
		error = link_run(&link, 0U, &reply);
		check(error == 0 && reply.type == SMB_REPLY_READY, "ready");
	}

	/* What an anonymous session is. */
	if (error == 0) {
		smb_client_facts(link.client, &facts);
		check(facts.anonymous == 1 && facts.guest == 0, "anonymous");
		check(link.client->keyed == 0, "no keys");
		login_secrets_gone(link.client);
		(void)run_echoes(&link, 10U);
		check(log_has(&server, "anonymous dialect=0311"), "the server let it in");
	}

	/* Done with this server. */
	link_close(&link);
	server_stop(&server);

	/* A server that takes no anonymous login. */
	expect_end("anonymous refused", NULL, &options, EPERM, SMB_FAILURE_LOGIN, SMB_STATUS_ACCESS_DENIED);
}

/* The logins the server or the client refuses. */
static void
test_refusals(void)
{
	static const char *const ended[] = { "--login-status", "c00000d0", NULL };
	static const char *const no_ntlm[] = { "--blob", "no-ntlm", NULL };
	static const char *const old_server[] = { "--dialect", "210", NULL };
	static const char *const new_server[] = { "--dialect-min", "311", NULL };
	static const char *const negotiate_dialect[] = { "--negotiate-status", "c00000bb", NULL };
	static const char *const negotiate_ended[] = { "--negotiate-status", "c0000008", NULL };
	static const char *const negotiate_odd[] = { "--negotiate-status", "c0000022", NULL };
	struct smb_client_options options;

	/* A wrong password and an unknown user. */
	options_default(&options);
	options.password = "not the password";
	expect_end("wrong password", NULL, &options, EPERM, SMB_FAILURE_LOGIN, 0xc000006dU);
	options_default(&options);
	options.user = "nobody";
	expect_end("unknown user", NULL, &options, EPERM, SMB_FAILURE_LOGIN, 0xc000006dU);

	/* The server ends the login for another reason. */
	options_default(&options);
	expect_end("the server ends the login", ended, &options, ENOTCONN, SMB_FAILURE_ENDED, 0xc00000d0U);
	expect_end("no NTLM", no_ntlm, &options, EPROTONOSUPPORT, SMB_FAILURE_MECHANISM, 0U);

	/* No dialect both speak. */
	options.dialect_min = SMB_DIALECT_300;
	expect_end("an old server", old_server, &options, EPROTONOSUPPORT, SMB_FAILURE_DIALECT, SMB_STATUS_NOT_SUPPORTED);
	options.dialect_min = SMB_DIALECT_210;
	options.dialect_max = SMB_DIALECT_302;
	expect_end("a new server", new_server, &options, EPROTONOSUPPORT, SMB_FAILURE_DIALECT, SMB_STATUS_NOT_SUPPORTED);

	/* What the status of a NEGOTIATE means. */
	options_default(&options);
	expect_end("negotiate not supported", negotiate_dialect, &options, EPROTONOSUPPORT, SMB_FAILURE_DIALECT,
	    SMB_STATUS_NOT_SUPPORTED);
	expect_end("negotiate ends", negotiate_ended, &options, ENOTCONN, SMB_FAILURE_ENDED, 0xc0000008U);
	expect_end("negotiate refused", negotiate_odd, &options, EPROTO, SMB_FAILURE_PROTOCOL, SMB_STATUS_ACCESS_DENIED);
}

/* Asks for a tree and waits for its answer.  Returns 0 or the errno. */
static int
tree_ask(
	struct link *link,
	const char *share,
	struct smb_client_reply *reply)
{
	uint32_t id;
	int error;

	/* Queues it. */
	error = smb_client_tree(link->client, share, &id);
	if (error != 0)
		return error;

	/* Its answer. */
	error = link_run(link, id, reply);
	if (error == 0)
		check(reply->type == SMB_REPLY_TREE, "a TREE reply");

	/* Succeeded. */
	return error;
}

/* Leaves a tree and waits for the answer.  Returns 0 or the errno. */
static int
tree_end_ask(
	struct link *link,
	uint32_t tree,
	struct smb_client_reply *reply)
{
	uint32_t id;
	int error;

	/* Queues it. */
	error = smb_client_tree_end(link->client, tree, &id);
	if (error != 0)
		return error;

	/* Its answer. */
	error = link_run(link, id, reply);
	if (error == 0)
		check(reply->type == SMB_REPLY_TREE_END, "a TREE_END reply");

	/* Succeeded. */
	return error;
}

/* How many lines of the log start with the word. */
static unsigned
log_count(
	const struct server *server,
	const char *word)
{
	char *log;
	const char *at;
	unsigned count;
	size_t length;

	/* The starts of the lines. */
	log = log_read(server);
	length = strlen(word);
	count = 0U;
	at = log;
	while (at != NULL && *at != '\0') {
		if (strncmp(at, word, length) == 0)
			count++;
		at = strchr(at, '\n');
		if (at != NULL)
			at++;
	}

	/* The log is done with. */
	free(log);

	/* Succeeded. */
	return count;
}

/* The trees of one session from its first to LOGOFF. */
static void
test_tree_life(
	const char *name,
	const char *const *server_options,
	const struct smb_client_options *options)
{
	struct server server;
	struct link link;
	struct smb_client_reply reply;
	struct smb_client_failure failure;
	uint32_t first;
	uint32_t second;
	uint32_t id;
	uint32_t other;
	int error;

	/* Logs in. */
	(void)snprintf(context, sizeof(context), "trees %s", name);
	server_start(&server, server_options);
	error = link_open(&link, &server, options);
	check(error == 0, "open");
	if (error == 0) {
		error = link_run(&link, 0U, &reply);
		check(error == 0 && reply.type == SMB_REPLY_READY, "ready");
	}

	/* Nothing to do without a session. */
	if (error != 0) {
		link_close(&link);
		server_stop(&server);
		return;
	}

	/* A disk share. */
	error = tree_ask(&link, "data", &reply);
	check(error == 0 && reply.status == 0U && reply.error == 0, "the first tree");
	first = reply.tree;
	check(first != 0U && (reply.tree_flags & SMB_TREE_DISK) != 0U && (reply.tree_flags & SMB_TREE_PIPE) == 0U,
	    "a disk");
	check(reply.maximal_access == 0x001f01ffU, "the access");

	/* The same share again is another tree; IPC$ is a pipe; a share that is not there is refused. */
	error = tree_ask(&link, "data", &reply);
	check(error == 0 && reply.status == 0U, "the second tree");
	second = reply.tree;
	check(second != 0U && second != first, "another id");
	error = tree_ask(&link, "IPC$", &reply);
	check(error == 0 && reply.status == 0U && (reply.tree_flags & SMB_TREE_PIPE) != 0U &&
	    (reply.tree_flags & SMB_TREE_DISK) == 0U, "the pipe");
	error = tree_ask(&link, "nothing", &reply);
	check(error == 0 && reply.status == STATUS_BAD_NETWORK_NAME && reply.error == 0 && reply.tree == 0U,
	    "no such share");

	/* Leaves the first one; it takes nothing after that. */
	error = tree_end_ask(&link, first, &reply);
	check(error == 0 && reply.status == 0U, "the first tree is left");
	check(smb_client_tree_end(link.client, first, &id) == EINVAL, "left only once");
	check(smb_client_tree_end(link.client, 12345U, &id) == EINVAL, "an unknown tree");
	(void)run_echoes(&link, 5U);

	/* While a tree is being left, it cannot be left again. */
	check(smb_client_tree_end(link.client, second, &id) == 0, "leaving the second");
	check(smb_client_tree_end(link.client, second, &other) == EINVAL, "already being left");
	error = link_run(&link, id, &reply);
	check(error == 0 && reply.type == SMB_REPLY_TREE_END && reply.status == 0U, "left");

	/* LOGOFF: after it nothing is taken, its answer is given, then the session ends. */
	error = smb_client_logoff(link.client, &id);
	check(error == 0, "logoff");
	check(smb_client_echo(link.client, &other) == EAGAIN, "no ECHO after it");
	check(smb_client_tree(link.client, "data", &other) == EAGAIN, "no tree after it");
	check(smb_client_logoff(link.client, &other) == EAGAIN, "no second logoff");
	error = link_run(&link, id, &reply);
	check(error == 0 && reply.type == SMB_REPLY_LOGOFF && reply.status == 0U, "the answer of LOGOFF");
	error = smb_client_next(link.client, &reply);
	check(error == ENOTCONN, "then the end");
	smb_client_failure(link.client, &failure);
	check(failure.reason == SMB_FAILURE_ENDED && failure.status == 0U, "ended by LOGOFF");
	secrets_gone(link.client);
	after_end(&link, ENOTCONN);

	/* Done with this server. */
	link_close(&link);
	server_stop(&server);
}

/* Trees with every family of dialect, way to sign and way to encrypt. */
static void
test_trees(void)
{
	static const struct {
		const char *name;
		const char *server_options[6];
		uint16_t dialect_min;
		uint16_t dialect_max;
		unsigned flags;
	} cases[8] = {
		{ "2.1", { NULL }, SMB_DIALECT_210, SMB_DIALECT_210, 0U },
		{ "3.0", { NULL }, SMB_DIALECT_300, SMB_DIALECT_300, 0U },
		{ "3.0.2 sealed", { "--encrypt-session", NULL }, SMB_DIALECT_302, SMB_DIALECT_302, 0U },
		{ "3.1.1 gmac", { "--signing", "gmac", NULL }, SMB_DIALECT_210, SMB_DIALECT_311, 0U },
		{ "3.1.1 hmac", { "--signing", "hmac", NULL }, SMB_DIALECT_210, SMB_DIALECT_311, 0U },
		{ "3.1.1 128-gcm sealed", { "--cipher", "128-gcm", "--encrypt-session", NULL }, SMB_DIALECT_210,
		    SMB_DIALECT_311, 0U },
		{ "3.1.1 256-ccm client encrypts", { "--cipher", "256-ccm", NULL }, SMB_DIALECT_210, SMB_DIALECT_311,
		    SMB_CLIENT_ENCRYPT },
		{ "3.0 one credit", { "--credits", "1", NULL }, SMB_DIALECT_210, SMB_DIALECT_300, 0U }
	};
	struct smb_client_options options;
	unsigned index;

	/* Each from the first tree to LOGOFF. */
	for (index = 0U; index < 8U; index++) {
		options_default(&options);
		options.dialect_min = cases[index].dialect_min;
		options.dialect_max = cases[index].dialect_max;
		options.flags = cases[index].flags;
		test_tree_life(cases[index].name, cases[index].server_options, &options);
	}
}

/* The arguments of the trees, and the table's room. */
static void
test_tree_limits(void)
{
	char name[260];
	struct server server;
	struct link link;
	struct smb_client_options options;
	struct smb_client_reply reply;
	uint32_t ids[SMB_ENGINE_TREES + 1U];
	uint32_t trees[SMB_ENGINE_TREES];
	uint32_t id;
	unsigned index;
	int error;

	/* Before READY nothing is taken. */
	options_default(&options);
	(void)snprintf(context, sizeof(context), "tree arguments");
	server_start(&server, NULL);
	error = link_open(&link, &server, &options);
	check(error == 0, "open");
	check(smb_client_tree(link.client, "data", &id) == EAGAIN, "not before READY");
	check(smb_client_tree_end(link.client, 1U, &id) == EAGAIN, "no tree before READY");
	error = link_run(&link, 0U, &reply);
	check(error == 0, "ready");

	/* What a share's name may not be. */
	check(smb_client_tree(link.client, NULL, &id) == EINVAL, "no name");
	check(smb_client_tree(link.client, "data", NULL) == EINVAL, "no id");
	check(smb_client_tree(link.client, "", &id) == EINVAL, "an empty name");
	check(smb_client_tree(link.client, "a/b", &id) == EINVAL, "a slash");
	check(smb_client_tree(link.client, "a\\b", &id) == EINVAL, "a backslash");
	check(smb_client_tree(link.client, "\xff", &id) == EINVAL, "not UTF-8");
	memset(name, 'n', 256U);
	name[256] = '\0';
	check(smb_client_tree(link.client, name, &id) == EINVAL, "256 bytes");
	name[255] = '\0';
	error = tree_ask(&link, name, &reply);
	check(error == 0 && reply.status == STATUS_BAD_NETWORK_NAME, "255 bytes are sent");

	/* With 3.1.1 many go at once, and only as many as the table holds. */
	for (index = 0U; index <= SMB_ENGINE_TREES; index++) {
		error = smb_client_tree(link.client, "data", &ids[index]);
		if (error != 0)
			break;
	}

	/* The table's places are all taken by those on their way. */
	check(index == SMB_ENGINE_TREES && error == ENOMEM, "32 at once and no more");
	for (index = 0U; index < SMB_ENGINE_TREES; index++) {
		error = link_run(&link, ids[index], &reply);
		check(error == 0 && reply.status == 0U, "a tree of the 32");
		trees[index] = reply.tree;
	}

	/* Full until one is left and answered. */
	check(smb_client_tree(link.client, "data", &id) == ENOMEM, "no room for one more");
	check(smb_client_tree_end(link.client, trees[0], &id) == 0, "leaves one");
	check(smb_client_tree(link.client, "data", &ids[0]) == ENOMEM, "its place is taken until the answer");
	error = link_run(&link, id, &reply);
	check(error == 0 && reply.type == SMB_REPLY_TREE_END, "left");
	error = tree_ask(&link, "data", &reply);
	check(error == 0 && reply.status == 0U, "one more after that");
	link_close(&link);
	server_stop(&server);

	/* Before the negotiation is checked, one tree goes at a time. */
	options.dialect_max = SMB_DIALECT_300;
	(void)snprintf(context, sizeof(context), "one tree while unchecked");
	server_start(&server, NULL);
	error = link_open(&link, &server, &options);
	check(error == 0, "open");
	error = link_run(&link, 0U, &reply);
	check(error == 0, "ready");
	error = smb_client_tree(link.client, "data", &ids[0]);
	check(error == 0, "the first tree");
	check(smb_client_tree(link.client, "data", &id) == EAGAIN, "not a second one yet");

	/* Takes the answer of the tree until the check is on its way. */
	link_flush(&link);
	while (link.client->validate != SMB_VALIDATE_SENT) {
		error = smb_client_next(link.client, &reply);
		if (error != EAGAIN)
			break;
		if (link.client->validate == SMB_VALIDATE_SENT)
			break;
		if (link.have == 0U) {
			error = link_read(&link);
			if (error != 0)
				break;
		}

		link_feed(&link);
	}

	check(link.client->validate == SMB_VALIDATE_SENT, "the check is on its way");
	check(smb_client_tree(link.client, "data", &id) == EAGAIN, "no tree during the check");
	error = link_run(&link, ids[0], &reply);
	check(error == 0 && reply.type == SMB_REPLY_TREE && reply.status == 0U, "the tree after the check");
	error = tree_ask(&link, "data", &reply);
	check(error == 0 && reply.status == 0U, "a second one then");
	check(log_count(&server, "request 1 IOCTL ") == 1U, "checked once");
	link_close(&link);
	server_stop(&server);

	/* A tree id the server gives that is already there ends the connection. */
	options.dialect_max = SMB_DIALECT_311;
	(void)snprintf(context, sizeof(context), "a tree id twice");
	server_start(&server, NULL);
	error = link_open(&link, &server, &options);
	check(error == 0, "open");
	error = link_run(&link, 0U, &reply);
	check(error == 0, "ready");
	link.client->trees[5].used = 1;
	link.client->trees[5].id = 1U;
	error = tree_ask(&link, "data", &reply);
	check(error == EPROTO, "the end");
	secrets_gone(link.client);
	link_close(&link);
	server_stop(&server);
}

/* A share that asks for encryption. */
static void
test_tree_encryption(void)
{
	static const char *const share[] = { "--encrypt-share", NULL };
	static const char *const share_no_cipher[] = { "--encrypt-share", "--cipher", "none", NULL };
	static const char *const share_guest[] = { "--encrypt-share", "--guest", NULL };
	static const char *const *const cannot[2] = { share_no_cipher, share_guest };
	struct server server;
	struct link link;
	struct smb_client_options options;
	struct smb_client_reply reply;
	char line[256];
	unsigned index;
	uint32_t id;
	int found;
	int error;

	/* 3.0 also sends its check inside the tree. */
	for (index = 0U; index < 2U; index++) {
		options_default(&options);
		if (index != 0U)
			options.dialect_max = SMB_DIALECT_300;
		(void)snprintf(context, sizeof(context), "encrypted share %u", index);
		server_start(&server, share);
		error = link_open(&link, &server, &options);
		check(error == 0, "open");
		error = link_run(&link, 0U, &reply);
		check(error == 0, "ready");
		error = tree_ask(&link, "data", &reply);
		check(error == 0 && reply.status == 0U && (reply.tree_flags & SMB_TREE_ENCRYPTED) != 0U, "the tree");

		/* Only what follows the tree is encrypted. */
		(void)run_echoes(&link, 3U);
		error = tree_end_ask(&link, reply.tree, &reply);
		check(error == 0 && reply.status == 0U, "left");
		found = log_last(&server, "request 1 TREE_CONNECT ", line, sizeof(line));
		check(found && strstr(line, "sealed=0") != NULL, "TREE_CONNECT in the clear");
		found = log_last(&server, "request 1 ECHO ", line, sizeof(line));
		check(found && strstr(line, "sealed=0") != NULL, "ECHO of no tree in the clear");
		found = log_last(&server, "request 1 TREE_DISCONNECT ", line, sizeof(line));
		check(found && strstr(line, "sealed=1") != NULL, "TREE_DISCONNECT encrypted");
		if (index != 0U) {
			found = log_last(&server, "request 1 IOCTL ", line, sizeof(line));
			check(found && strstr(line, "sealed=1") != NULL, "the check encrypted");
		}

		/* Done with this server. */
		link_close(&link);
		server_stop(&server);
	}

	/* Without a cipher or a key the share is refused and not kept. */
	for (index = 0U; index < 2U; index++) {
		options_default(&options);
		if (index != 0U) {
			options.user = "somebody";
			options.flags = SMB_CLIENT_GUEST;
		}

		(void)snprintf(context, sizeof(context), "encrypted share without a way %u", index);
		server_start(&server, cannot[index]);
		error = link_open(&link, &server, &options);
		check(error == 0, "open");
		error = link_run(&link, 0U, &reply);
		check(error == 0, "ready");
		error = tree_ask(&link, "data", &reply);
		check(error == 0 && reply.status == SMB_STATUS_ACCESS_DENIED && reply.tree == 0U, "refused");
		check(smb_client_tree_end(link.client, 1U, &id) == EINVAL, "not kept");
		(void)run_echoes(&link, 3U);
		link_close(&link);
		server_stop(&server);
	}
}

/* A session whose first tree is checked, or not, as the dialects ask. */
static void
expect_validate(
	const char *name,
	const char *const *server_options,
	const struct smb_client_options *options,
	unsigned checked)
{
	struct server server;
	struct link link;
	struct smb_client_reply reply;
	int error;

	/* Two trees: the check comes once, before the first is reported. */
	(void)snprintf(context, sizeof(context), "validate %s", name);
	server_start(&server, server_options);
	error = link_open(&link, &server, options);
	check(error == 0, "open");
	if (error == 0) {
		error = link_run(&link, 0U, &reply);
		check(error == 0, "ready");
		error = tree_ask(&link, "data", &reply);
		check(error == 0 && reply.status == 0U && reply.error == 0, "the tree");
		check(log_count(&server, "request 1 IOCTL ") == checked, "checked before the report");
		check(link.client->validate == SMB_VALIDATE_NONE || link.client->validate == SMB_VALIDATE_NEEDED,
		    "nothing left to check");
		error = tree_ask(&link, "data", &reply);
		check(error == 0 && reply.status == 0U, "the second tree");
		check(log_count(&server, "request 1 IOCTL ") == checked, "checked once");
	}

	/* Done with this server. */
	link_close(&link);
	server_stop(&server);
}

/* The first tree ends the connection as given. */
static void
expect_tree_end(
	const char *name,
	const char *const *server_options,
	const struct smb_client_options *options,
	int error,
	enum smb_failure_reason reason,
	uint32_t status)
{
	struct server server;
	struct link link;
	struct smb_client_reply reply;
	struct smb_client_failure failure;
	int result;

	/* Logs in, then asks for a tree. */
	(void)snprintf(context, sizeof(context), "%s", name);
	server_start(&server, server_options);
	result = link_open(&link, &server, options);
	check(result == 0, "open");
	if (result == 0) {
		result = link_run(&link, 0U, &reply);
		check(result == 0, "ready");
		result = tree_ask(&link, "data", &reply);
		check(result == error, "the errno of the end");
		smb_client_failure(link.client, &failure);
		check(failure.reason == reason, "the reason of the end");
		if (status != 0U)
			check(failure.status == status, "the status of the end");
		secrets_gone(link.client);
		after_end(&link, error);
	}

	/* Done with this server. */
	link_close(&link);
	server_stop(&server);
}

/* The check of the negotiation: when it is done, what it accepts and what it refuses. */
static void
test_validate(void)
{
	static const char *const old_dialect[] = { "--dialect", "210", NULL };
	static const char *const guest[] = { "--guest", NULL };
	static const char *const unknown[] = { "--validate-status", "c0000010", NULL };
	static const char *const not_implemented[] = { "--validate-status", "c0000128", NULL };
	static const char *const not_supported[] = { "--validate-status", "c00000bb", NULL };
	static const char *const denied[] = { "--validate-status", "c0000022", NULL };
	static const char *const mismatch[] = { "--fault", "validate-mismatch", NULL };
	static const char *const downgraded[] = { "--fault", "downgrade-210", NULL };
	struct smb_client_options options;

	/* 3.0, 3.0.2, and 2.1 when 3.x was offered. */
	options_default(&options);
	options.dialect_max = SMB_DIALECT_300;
	expect_validate("3.0", NULL, &options, 1U);
	options.dialect_max = SMB_DIALECT_302;
	expect_validate("3.0.2", NULL, &options, 1U);
	options.dialect_max = SMB_DIALECT_311;
	expect_validate("2.1 offered with 3.x", old_dialect, &options, 1U);

	/* 3.1.1 protects itself, a guest signs nothing, and 2.1 alone offers no 3.x. */
	expect_validate("3.1.1", NULL, &options, 0U);
	options.dialect_max = SMB_DIALECT_210;
	expect_validate("2.1 alone", NULL, &options, 0U);
	options_default(&options);
	options.dialect_max = SMB_DIALECT_300;
	options.user = "somebody";
	options.flags = SMB_CLIENT_GUEST;
	expect_validate("guest", guest, &options, 0U);

	/* A server that does not know the check is believed; one that refuses it is not. */
	options_default(&options);
	options.dialect_max = SMB_DIALECT_300;
	expect_validate("invalid device request", unknown, &options, 1U);
	expect_validate("not implemented", not_implemented, &options, 1U);
	expect_validate("not supported", not_supported, &options, 1U);
	expect_tree_end("validate refused", denied, &options, EPROTO, SMB_FAILURE_DOWNGRADE, SMB_STATUS_ACCESS_DENIED);

	/* An answer that differs from the NEGOTIATE. */
	expect_tree_end("validate mismatch", mismatch, &options, EPROTO, SMB_FAILURE_DOWNGRADE, 0U);
	options.dialect_max = SMB_DIALECT_311;
	expect_tree_end("downgraded to 2.1", downgraded, &options, EPROTO, SMB_FAILURE_DOWNGRADE, 0U);
}

/* A server that misbehaves at a tree, and the ways it may answer one late. */
static void
test_bad_trees(void)
{
	static const char *const faults[] = {
		"bad-signature@TREE_CONNECT", "unsigned@TREE_CONNECT", "bad-signature@IOCTL", "unsigned@IOCTL"
	};
	static const char *const expired[] = { "--fault", "expire@TREE_CONNECT", NULL };
	static const char *const short_tree[] = { "--fault", "short-body@TREE_CONNECT", NULL };
	static const char *const pending_tree[] = { "--fault", "pending@TREE_CONNECT", NULL };
	static const char *const pending_tree_sealed[] = { "--encrypt-session", "--fault", "pending@TREE_CONNECT", NULL };
	static const char *const pending_check[] = { "--fault", "pending@IOCTL", NULL };
	static const char *const encrypt_flag[] = { "--guest", "--fault", "encrypt-flag", NULL };
	static const char *const bad_mic[] = { "--fault", "bad-mic", NULL };
	static const char *const plain_pending[] = { "--fault", "plain-pending", NULL };
	static const char *const *const late[3] = { pending_tree, pending_tree_sealed, pending_check };
	const char *server_options[4];
	struct server server;
	struct link link;
	struct smb_client_options options;
	struct smb_client_reply reply;
	unsigned index;
	int error;

	/* Signatures that are wrong or missing, at a tree and at its check. */
	for (index = 0U; index < 4U; index++) {
		options_default(&options);
		if (index >= 2U)
			options.dialect_max = SMB_DIALECT_300;
		server_options[0] = "--fault";
		server_options[1] = faults[index];
		server_options[2] = NULL;
		expect_tree_end(faults[index], server_options, &options, EPROTO, SMB_FAILURE_SIGNATURE, 0U);
	}

	/* A session that expired before the tree. */
	options_default(&options);
	expect_tree_end("expired tree", expired, &options, ENOTCONN, SMB_FAILURE_ENDED,
	    SMB_STATUS_NETWORK_SESSION_EXPIRED);

	/* An answer too short for a tree fails only that request. */
	(void)snprintf(context, sizeof(context), "short tree");
	server_start(&server, short_tree);
	error = link_open(&link, &server, &options);
	check(error == 0, "open");
	error = link_run(&link, 0U, &reply);
	check(error == 0, "ready");
	error = tree_ask(&link, "data", &reply);
	check(error == 0 && reply.status == 0U && reply.error == EPROTO && reply.tree == 0U, "that request only");
	error = tree_ask(&link, "data", &reply);
	check(error == 0 && reply.error == 0 && reply.tree != 0U, "the next one works");
	link_close(&link);
	server_stop(&server);

	/* Interim answers: a late TREE_CONNECT names no tree, a late check completes. */
	for (index = 0U; index < 3U; index++) {
		options_default(&options);
		if (index == 2U)
			options.dialect_max = SMB_DIALECT_300;
		(void)snprintf(context, sizeof(context), "late tree %u", index);
		server_start(&server, late[index]);
		error = link_open(&link, &server, &options);
		check(error == 0, "open");
		error = link_run(&link, 0U, &reply);
		check(error == 0, "ready");
		error = tree_ask(&link, "data", &reply);
		/* A late answer of a tree names no tree; a late answer of the check does no harm. */
		if (index < 2U) {
			check(error == 0 && reply.status == 0U && reply.error == EPROTO && reply.tree == 0U,
			    "that request only");
			error = tree_ask(&link, "data", &reply);
		}

		check(error == 0 && reply.status == 0U && reply.error == 0 && reply.tree != 0U, "the tree arrives");
		(void)run_echoes(&link, 3U);
		link_close(&link);
		server_stop(&server);
	}

	/* A guest session flagged for encryption, a wrong mechListMIC, and an interim answer with no ASYNC. */
	options_default(&options);
	options.user = "somebody";
	options.flags = SMB_CLIENT_GUEST;
	expect_end("encrypt flag without keys", encrypt_flag, &options, EPROTONOSUPPORT, SMB_FAILURE_ENCRYPTION, 0U);
	options_default(&options);
	expect_end("wrong mechListMIC", bad_mic, &options, EPROTO, SMB_FAILURE_SIGNATURE, 0U);
	expect_echo_end("interim without ASYNC", plain_pending, &options, EPROTO, SMB_FAILURE_PROTOCOL, 0U);
}

/* A server that misbehaves at the login, or answers an ECHO badly. */
static void
test_bad_server(void)
{
	static const char *const login_faults[] = {
		"tampered-negotiate", "bad-signature", "unsigned", "guest-flag", "null-flag", "dialect-outside", "two-preauth",
		"no-preauth", "cipher-outside", "setup-loop", "bad-offset", "bad-offset:2"
	};
	static const enum smb_failure_reason login_reasons[] = {
		SMB_FAILURE_SIGNATURE, SMB_FAILURE_SIGNATURE, SMB_FAILURE_SIGNATURE, SMB_FAILURE_GUEST, SMB_FAILURE_GUEST,
		SMB_FAILURE_PROTOCOL, SMB_FAILURE_PROTOCOL, SMB_FAILURE_PROTOCOL, SMB_FAILURE_PROTOCOL, SMB_FAILURE_PROTOCOL,
		SMB_FAILURE_PROTOCOL, SMB_FAILURE_PROTOCOL
	};
	static const char *const echo_faults[] = {
		"bad-signature@ECHO", "unsigned@ECHO", "huge-length", "short-frame", "bad-next", "unknown-message", "wrong-command"
	};
	static const enum smb_failure_reason echo_reasons[] = {
		SMB_FAILURE_SIGNATURE, SMB_FAILURE_SIGNATURE, SMB_FAILURE_PROTOCOL, SMB_FAILURE_PROTOCOL, SMB_FAILURE_PROTOCOL,
		SMB_FAILURE_PROTOCOL, SMB_FAILURE_PROTOCOL
	};
	static const char *const sealed_faults[] = { "unsealed", "bad-tag", "wrong-session" };
	static const enum smb_failure_reason sealed_reasons[] = {
		SMB_FAILURE_SIGNATURE, SMB_FAILURE_SIGNATURE, SMB_FAILURE_PROTOCOL
	};
	static const char *const expired[] = { "--fault", "expire", NULL };
	const char *server_options[8];
	struct smb_client_options options;
	int error;
	size_t index;

	/* What the server does wrong during the login. */
	options_default(&options);
	for (index = 0U; index < sizeof(login_faults) / sizeof(login_faults[0]); index++) {
		server_options[0] = "--fault";
		server_options[1] = login_faults[index];
		server_options[2] = NULL;
		error = EPROTO;
		if (login_reasons[index] == SMB_FAILURE_GUEST)
			error = EPERM;
		expect_end(login_faults[index], server_options, &options, error, login_reasons[index], 0U);
	}

	/* What it does wrong when it answers an ECHO. */
	for (index = 0U; index < sizeof(echo_faults) / sizeof(echo_faults[0]); index++) {
		server_options[0] = "--fault";
		server_options[1] = echo_faults[index];
		server_options[2] = NULL;
		expect_echo_end(echo_faults[index], server_options, &options, EPROTO, echo_reasons[index], 0U);
	}

	/* The same in an encrypted session. */
	for (index = 0U; index < sizeof(sealed_faults) / sizeof(sealed_faults[0]); index++) {
		server_options[0] = "--encrypt-session";
		server_options[1] = "--fault";
		server_options[2] = sealed_faults[index];
		server_options[3] = NULL;
		expect_echo_end(sealed_faults[index], server_options, &options, EPROTO, sealed_reasons[index], 0U);
	}

	/* An expired session. */
	expect_echo_end("expired", expired, &options, ENOTCONN, SMB_FAILURE_ENDED, SMB_STATUS_NETWORK_SESSION_EXPIRED);
}

/* Answers that arrive before the end, pending answers, frames together and in pieces, and the limits. */
static void
test_flow(void)
{
	static const char *const no_credit_at_login[] = { "--credits", "1", "--fault", "no-credit@SESSION_SETUP:2", NULL };
	static const char *const no_credit_at_echo[] = { "--credits", "1", "--fault", "no-credit", NULL };
	static const char *const expire_second[] = { "--fault", "expire:2", NULL };
	static const char *const pending_plain[] = { "--fault", "pending", "--fault", "pending:3", NULL };
	static const char *const pending_sealed[] = { "--encrypt-session", "--fault", "pending", NULL };
	static const char *const pending_login[] = { "--fault", "pending@SESSION_SETUP:2", NULL };
	static const char *const sealed[] = { "--encrypt-session", NULL };
	static const char *const credits_three[] = { "--credits", "3", NULL };
	struct server server;
	struct link link;
	struct smb_client_options options;
	struct smb_client_reply reply;
	struct smb_client_failure failure;
	uint32_t ids[SMB_CLIENT_REQUESTS + 1U];
	uint32_t first;
	uint32_t second;
	size_t count;
	size_t taken;
	size_t length;
	size_t total;
	int error;

	options_default(&options);

	/* The login's answer grants nothing: it is given, then the connection ends. */
	(void)snprintf(context, sizeof(context), "ready before the end");
	server_start(&server, no_credit_at_login);
	error = link_open(&link, &server, &options);
	check(error == 0, "open");
	error = link_run(&link, 0U, &reply);
	check(error == 0 && reply.type == SMB_REPLY_READY, "ready first");
	error = smb_client_next(link.client, &reply);
	check(error == EPROTO, "then the end");
	smb_client_failure(link.client, &failure);
	check(failure.reason == SMB_FAILURE_PROTOCOL, "no credit");
	secrets_gone(link.client);
	link_close(&link);
	server_stop(&server);

	/* No credit left and nothing on its way: the answer is given, then the connection ends. */
	(void)snprintf(context, sizeof(context), "no credit");
	server_start(&server, no_credit_at_echo);
	error = link_open(&link, &server, &options);
	check(error == 0, "open");
	error = link_run(&link, 0U, &reply);
	check(error == 0, "ready");
	error = smb_client_echo(link.client, &first);
	check(error == 0, "echo");
	error = link_run(&link, first, &reply);
	check(error == 0 && reply.type == SMB_REPLY_ECHO && reply.status == 0U, "the answer first");
	error = smb_client_next(link.client, &reply);
	check(error == EPROTO, "then the end");
	smb_client_failure(link.client, &failure);
	check(failure.reason == SMB_FAILURE_PROTOCOL, "no credit");
	secrets_gone(link.client);
	link_close(&link);
	server_stop(&server);

	/* The first ECHO succeeds, the second finds the session expired. */
	(void)snprintf(context, sizeof(context), "answers before the end");
	server_start(&server, expire_second);
	error = link_open(&link, &server, &options);
	check(error == 0, "open");
	error = link_run(&link, 0U, &reply);
	check(error == 0, "ready");
	error = smb_client_echo(link.client, &first);
	check(error == 0, "first");
	error = smb_client_echo(link.client, &second);
	check(error == 0, "second");
	error = link_run(&link, first, &reply);
	check(error == 0 && reply.status == 0U, "the first answer");
	error = link_run(&link, second, &reply);
	check(error == ENOTCONN, "then the end");
	link_close(&link);
	server_stop(&server);

	/* Two frames in one input: only the first is taken until next has asked for more. */
	(void)snprintf(context, sizeof(context), "two frames");
	server_start(&server, NULL);
	error = link_open(&link, &server, &options);
	check(error == 0, "open");
	error = link_run(&link, 0U, &reply);
	check(error == 0, "ready");
	check(smb_client_next(link.client, &reply) == EAGAIN, "the login's frame is done with");
	check(smb_client_echo(link.client, &first) == 0 && smb_client_echo(link.client, &second) == 0, "two ECHOs");
	link_flush(&link);
	total = 0U;
	while (error == 0 && total < 2U) {
		error = link_read(&link);
		total = 0U;
		length = 0U;
		while (length + 4U <= link.have) {
			count = ((size_t)link.buffer[length + 1U] << 16) | ((size_t)link.buffer[length + 2U] << 8) |
			    link.buffer[length + 3U];
			if (length + 4U + count > link.have)
				break;
			length += 4U + count;
			total++;
		}
	}

	/* Both are here. */
	check(error == 0 && total == 2U, "both frames arrived");
	length = 4U + (((size_t)link.buffer[1] << 16) | ((size_t)link.buffer[2] << 8) | link.buffer[3]);
	error = smb_client_input(link.client, link.buffer, link.have, &taken);
	check(error == 0 && taken == length, "only the first frame is taken");
	error = smb_client_input(link.client, link.buffer + length, link.have - length, &taken);
	check(error == 0 && taken == 0U, "the second waits");
	error = smb_client_next(link.client, &reply);
	check(error == 0 && reply.id == first, "the first answer");
	error = smb_client_next(link.client, &reply);
	check(error == EAGAIN, "no more in it");
	error = smb_client_input(link.client, link.buffer + length, link.have - length, &taken);
	check(error == 0 && taken == link.have - length, "the second is taken");
	error = smb_client_next(link.client, &reply);
	check(error == 0 && reply.id == second, "the second answer");
	link_close(&link);
	server_stop(&server);

	/* One byte at a time, plain and encrypted. */
	(void)snprintf(context, sizeof(context), "one byte at a time");
	server_start(&server, sealed);
	error = link_open(&link, &server, &options);
	check(error == 0, "open");
	link.chunk = 1U;
	error = link_run(&link, 0U, &reply);
	check(error == 0, "ready");
	(void)run_echoes(&link, 20U);
	link_close(&link);
	server_stop(&server);

	/* Interim answers keep the request on its way. */
	expect_ready("pending", pending_plain, &options, 10U);
	expect_ready("pending encrypted", pending_sealed, &options, 10U);
	expect_ready("pending at the login", pending_login, &options, 3U);

	/* As many on their way as there are places. */
	(void)snprintf(context, sizeof(context), "128 on their way");
	server_start(&server, NULL);
	error = link_open(&link, &server, &options);
	check(error == 0, "open");
	error = link_run(&link, 0U, &reply);
	check(error == 0, "ready");
	check(smb_client_room(link.client) > 0U, "room");
	count = 0U;
	error = 0;
	while (count <= SMB_CLIENT_REQUESTS) {
		error = smb_client_echo(link.client, &ids[count]);
		if (error != 0)
			break;
		count++;
	}

	/* The table is full. */
	check(error == EAGAIN && count == SMB_CLIENT_REQUESTS, "128 and no more");
	check(smb_client_room(link.client) == 0U, "no room when full");
	error = link_run(&link, ids[0], &reply);
	check(error == 0, "one answered");
	check(smb_client_echo(link.client, &first) == 0, "one more");
	for (count = 1U; count < SMB_CLIENT_REQUESTS; count++) {
		error = link_run(&link, ids[count], &reply);
		check(error == 0, "answered in order");
	}

	/* The last one is answered too. */
	error = link_run(&link, first, &reply);
	check(error == 0, "the last one");
	link_close(&link);
	server_stop(&server);

	/* A server that grants three credits holds the client to three. */
	(void)snprintf(context, sizeof(context), "three credits");
	server_start(&server, credits_three);
	error = link_open(&link, &server, &options);
	check(error == 0, "open");
	error = link_run(&link, 0U, &reply);
	check(error == 0, "ready");
	total = run_echoes(&link, 50U);
	check(total >= 1U && total <= 3U, "no more than the credits");
	link_close(&link);
	server_stop(&server);
}

/* The recorded answers of one login, fed again, whole and with one field changed. */
static void
test_replay(void)
{
	static struct record records[3];
	static struct mutation mutations[] = {
		/* The NEGOTIATE answer: the header, the body and its positions and lengths. */
		{ "magic", 0U, 0U, 1U, 0U },
		{ "header size", 0U, 4U, 2U, 0U },
		{ "not a response", 0U, 16U, 4U, 0U },
		{ "next inside the header", 0U, 20U, 4U, 8U },
		{ "next past the end", 0U, 20U, 4U, 0xfffffff8U },
		{ "body size", 0U, 64U, 2U, 66U },
		{ "no max transact", 0U, 92U, 4U, 0U },
		{ "small max read", 0U, 96U, 4U, 65535U },
		{ "small max write", 0U, 100U, 4U, 0U },
		{ "blob past the end", 0U, 120U, 2U, 0xfff0U },
		{ "blob inside the fixed part", 0U, 120U, 2U, 8U },
		{ "blob too long", 0U, 122U, 2U, 0xffffU },
		{ "contexts past the end", 0U, 124U, 4U, 0xfffffff8U },
		{ "contexts inside the header", 0U, 124U, 4U, 8U },
		{ "too many contexts", 0U, 70U, 2U, 33U },
		{ "too many contexts, far", 0U, 70U, 2U, 0xffffU },
		{ "no contexts", 0U, 70U, 2U, 0U },

		/* The CHALLENGE answer. */
		{ "setup body size", 1U, 64U, 2U, 10U },
		{ "token past the end", 1U, 68U, 2U, 0xfff0U },
		{ "token inside the fixed part", 1U, 68U, 2U, 4U },
		{ "token too long", 1U, 70U, 2U, 0xffffU },
		{ "no token", 1U, 70U, 2U, 0U },
		{ "no session", 1U, 40U, 8U, 0U },
		{ "success without a second round", 1U, 8U, 4U, 0U },

		/* The last answer. */
		{ "a third round", 2U, 8U, 4U, SMB_STATUS_MORE_PROCESSING_REQUIRED },
		{ "last token past the end", 2U, 68U, 2U, 0xfff0U },
		{ "last token too long", 2U, 70U, 2U, 0xffffU },
		{ "another session", 2U, 40U, 8U, 1U },
		{ "a changed signature", 2U, 48U, 1U, 0xa5U }
	};
	static const uint32_t lengths[3] = { 63U, 128U * 1024U + 1U, 0x01000040U };
	struct smb_client_options options;
	struct smb_client *client;
	struct smb_client_reply reply;
	struct smb_client_failure failure;
	struct mutation mutation;
	uint64_t counter;
	uint8_t front[4];
	uint32_t context_offset;
	size_t index;
	size_t taken;
	int error;

	/* Records a login with fixed random bytes on both sides. */
	replay_record(records, 3U);
	(void)snprintf(context, sizeof(context), "replay");

	/* The unchanged record gives the same session: the replay is exact. */
	replay_options(&options, &counter);
	error = smb_client_open(&options, &client);
	check(error == 0, "open");
	for (index = 0U; index < 3U && error == 0; index++)
		error = replay_step(client, &records[index]);
	check(error == 0, "the record replayed");
	error = smb_client_next(client, &reply);
	check(error == EAGAIN, "ready was taken");
	check(client->state == SMB_STATE_READY && client->keyed == 1, "ready with keys");
	smb_client_close(client);

	/* Each changed field ends the login. */
	for (index = 0U; index < sizeof(mutations) / sizeof(mutations[0]); index++)
		replay_one(records, &mutations[index]);

	/* Each context's length and the salt's, at the place the answer gives. */
	context_offset = smb_get32(records[0].bytes + 124U);
	mutation.name = "context data too long";
	mutation.frame = 0U;
	mutation.offset = (size_t)context_offset + 2U;
	mutation.width = 2U;
	mutation.value = 0xfff0U;
	replay_one(records, &mutation);
	mutation.name = "salt longer than the context";
	mutation.offset = (size_t)context_offset + 8U + 2U;
	mutation.value = 0xffffU;
	replay_one(records, &mutation);

	/* A length in front that the connection cannot hold is refused before anything is kept. */
	for (index = 0U; index < 3U; index++) {
		(void)snprintf(context, sizeof(context), "frame length %u", (unsigned)lengths[index]);
		replay_options(&options, &counter);
		error = smb_client_open(&options, &client);
		check(error == 0, "open");
		front[0] = (uint8_t)(lengths[index] >> 24);
		front[1] = (uint8_t)(lengths[index] >> 16);
		front[2] = (uint8_t)(lengths[index] >> 8);
		front[3] = (uint8_t)lengths[index];
		error = smb_client_input(client, front, sizeof(front), &taken);
		check(error == EPROTO, "refused");
		smb_client_failure(client, &failure);
		check(failure.reason == SMB_FAILURE_PROTOCOL, "a protocol failure");
		check(client->frame_room == 0U, "no room was made");
		secrets_gone(client);
		smb_client_close(client);
	}

	/* A frame cut short of its body is refused. */
	(void)snprintf(context, sizeof(context), "a short frame");
	replay_options(&options, &counter);
	error = smb_client_open(&options, &client);
	check(error == 0, "open");
	records[0].size = 72U;
	error = replay_step(client, &records[0]);
	check(error == EPROTO, "refused");
	secrets_gone(client);
	smb_client_close(client);
}

/* A source of random bytes that gives the same bytes again. */
static int
random_fixed(
	void *context_bytes,
	uint8_t *bytes,
	size_t size)
{
	uint64_t *counter;
	size_t index;

	/* Counts on from the last call. */
	counter = context_bytes;
	for (index = 0U; index < size; index++) {
		(*counter)++;
		bytes[index] = (uint8_t)(*counter * 37U + 11U);
	}

	/* Succeeded. */
	return 0;
}

/* A source of random bytes that fails at its given call. */
static int
random_fails(
	void *context_bytes,
	uint8_t *bytes,
	size_t size)
{
	uint64_t *left;

	/* The call that is left to fail. */
	left = context_bytes;
	(*left)--;
	if (*left == 0U)
		return EIO;
	memset(bytes, 0x42, size);

	/* Succeeded. */
	return 0;
}

/* Fixed options for the replay. */
static void
replay_options(
	struct smb_client_options *options,
	uint64_t *counter)
{
	/* Fixed random bytes and time, so that the requests are the same again. */
	options_default(options);
	*counter = 0U;
	options->random = random_fixed;
	options->random_context = counter;
	options->wall_time.tv_sec = 1700000000;
}

/* Logs in to a server with a fixed seed and keeps the frames it sends. */
static void
replay_record(
	struct record *records,
	size_t count)
{
	static const char *const seeded[] = { "--seed", "1", NULL };
	struct server server;
	struct link link;
	struct smb_client_options options;
	struct smb_client_reply reply;
	uint64_t counter;
	size_t index;
	size_t length;
	size_t taken;
	int error;

	/* Keeps each frame before the client takes it. */
	(void)snprintf(context, sizeof(context), "record");
	server_start(&server, seeded);
	replay_options(&options, &counter);
	error = link_open(&link, &server, &options);
	check(error == 0, "open");
	for (index = 0U; index < count && error == 0; index++) {
		link_flush(&link);
		length = 0U;
		while (error == 0) {
			if (link.have >= 4U)
				length = 4U + (((size_t)link.buffer[1] << 16) | ((size_t)link.buffer[2] << 8) | link.buffer[3]);
			if (length != 0U && link.have >= length)
				break;
			error = link_read(&link);
		}

		/* The frame fits the record. */
		check(error == 0 && length - 4U <= RECORD_ROOM, "a frame");
		if (error != 0 || length - 4U > RECORD_ROOM)
			break;
		records[index].size = length - 4U;
		memcpy(records[index].bytes, link.buffer + 4, length - 4U);
		error = smb_client_input(link.client, link.buffer, length, &taken);
		check(error == 0 && taken == length, "taken");
		memmove(link.buffer, link.buffer + length, link.have - length);
		link.have -= length;
		error = smb_client_next(link.client, &reply);
		if (error == EAGAIN)
			error = 0;
	}

	/* Every frame was recorded. */
	check(error == 0, "recorded");
	link_close(&link);
	server_stop(&server);
}

/* Feeds one recorded frame and takes what it gives.  Returns 0 or what the connection ended with. */
static int
replay_step(
	struct smb_client *client,
	const struct record *record)
{
	uint8_t frame[4U + RECORD_ROOM];
	struct smb_client_reply reply;
	size_t size;
	size_t taken;
	int error;

	/* What it had queued is taken as sent. */
	(void)smb_client_output(client, &size);
	smb_client_written(client, size);

	/* The frame behind its length. */
	frame[0] = 0U;
	frame[1] = (uint8_t)(record->size >> 16);
	frame[2] = (uint8_t)(record->size >> 8);
	frame[3] = (uint8_t)record->size;
	memcpy(frame + 4, record->bytes, record->size);
	error = smb_client_input(client, frame, 4U + record->size, &taken);
	if (error != 0)
		return error;

	/* The message is taken; READY is the only answer of a login. */
	error = smb_client_next(client, &reply);
	if (error == 0 || error == EAGAIN)
		return 0;

	/* It ended. */
	return error;
}

/* Replays the record with one field changed: the login must end. */
static void
replay_one(
	const struct record *records,
	const struct mutation *mutation)
{
	struct record changed;
	struct smb_client_options options;
	struct smb_client *client;
	struct smb_client_failure failure;
	uint64_t counter;
	size_t index;
	unsigned frame;
	int error;

	/* The login up to the changed frame. */
	(void)snprintf(context, sizeof(context), "replay: %s", mutation->name);
	replay_options(&options, &counter);
	error = smb_client_open(&options, &client);
	check(error == 0, "open");
	if (error != 0)
		return;
	for (frame = 0U; frame < mutation->frame && error == 0; frame++)
		error = replay_step(client, &records[frame]);
	check(error == 0, "the frames before");

	/* The changed one, little endian. */
	changed = records[mutation->frame];
	check(mutation->offset + mutation->width <= changed.size, "the change is inside the frame");
	for (index = 0U; index < mutation->width && mutation->offset + index < changed.size; index++)
		changed.bytes[mutation->offset + index] = (uint8_t)(mutation->value >> (8U * index));
	error = replay_step(client, &changed);
	smb_client_failure(client, &failure);

	/* A changed signature is found as such, every other change as nonsense. */
	if (strcmp(mutation->name, "a changed signature") == 0) {
		check(error == EPROTO && failure.reason == SMB_FAILURE_SIGNATURE, "the signature is refused");
	} else {
		check(error == EPROTO && failure.reason == SMB_FAILURE_PROTOCOL, "refused as nonsense");
	}

	/* Nothing secret is left. */
	secrets_gone(client);
	smb_client_close(client);
}
