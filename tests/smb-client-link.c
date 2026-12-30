/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The harness of the host tests of the SMB client (tests/smb-client-link.h):
 * the fake server as a child process, the socket loop around one client, the
 * server's log and the count of the checks.
 */

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "tests/smb-client-link.h"

/* How many checks ran and how many failed. */
unsigned long checks;
unsigned long failures;

/* The fake server, the directory of the run and the share it serves. */
const char *server_script;
const char *directory;
char share_option[PATH_ROOM];

/* The number of the next server's log. */
unsigned servers;

/* The name of the test that runs, for a failure. */
char context[512];

/* Counts one check, and shows it when it failed. */
void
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
void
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
void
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
char *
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
int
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
int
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

/* How many lines of the log start with the word. */
unsigned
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

/* Opens a client and connects it to the server.  Returns what smb_client_open returned. */
int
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
void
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
void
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
int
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
void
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
int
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
void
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

/* Asks for a tree and waits for its answer.  Returns 0 or the errno. */
int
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
int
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
