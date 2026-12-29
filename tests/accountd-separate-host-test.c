/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The helper of accountd-separate-host-test.sh, which runs it inside a user
 * namespace where the users 0, 82, 83 and 1000 exist.
 *
 *   net           starts the parent of the network workers as the daemon
 *                 does, with one worker that only sleeps, prints the parent's
 *                 process ID and waits to be killed
 *   attach PID    ends with 0 when ptrace may not attach to the process
 *   attachable PID ends with 0 when ptrace may attach to the process
 *   connect PATH  asks the daemon for a list and ends with 0 when it answers
 *   hold PATH     connects to the daemon and waits to be killed
 *   refused PATH  ends with 0 when the daemon closes the connection at once
 *   save PATH     saves a named secret and ends with 0 when it was saved
 *   load PATH N   loads that secret and ends with 0 when the answer carries
 *                 the protocol's error number N, and with 0 the secret saved
 *   listen-count PATH OUT
 *                 listens on PATH with mode 0666, accepts connections, counts
 *                 accepted connections and bytes read, and writes both to OUT
 *                 when told to stop
 *   client-refused PATH
 *                 connects via libkeiland with KL_ACCOUNTD_SOCKET=PATH and
 *                 ends with 0 when secret and handle calls both refuse it
 *   client-allowed PATH
 *                 connects via libkeiland with KL_ACCOUNTD_SOCKET=PATH and
 *                 ends with 0 when secret and handle calls both succeed
 *   peer-self PATH
 *                 listens as the current non-root user and checks that
 *                 keiui_online_connect refuses without override and allows
 *                 with override
 */

#include <keiland/keiland.h>

#include "userland/desktop/accountd/privsep.h"
#include "userland/desktop/accountd/protocol.h"
#include "userland/desktop/accountd/worker.h"
#include "userland/desktop/libkeiland/online-account/connection.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ptrace.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

/* Set by SIGTERM/SIGINT to stop listen_count cleanly. */
static volatile sig_atomic_t stop_listening;

static void on_stop(int number);
static int listen_count(const char *path, const char *outfile);
static int client_refused(const char *path);
static int client_allowed(const char *path);
static int peer_self(const char *path);

/* A worker that never answers: it waits until it is killed. */
int
ac_worker_run(
	int job)
{
	(void)job;
	for (;;)
		(void)pause();
}

/* Forks the workers' parent as the daemon does, gives it one job, and waits. */
static int
run_net(
	void)
{
	struct ac_ids ids;
	int channel[2];
	int life[2];
	int job[2];
	int kept[2];
	pid_t child;

	if (ac_ids_choose(&ids) != 0 || !ids.drop)
		return 1;
	if (socketpair(AF_UNIX, SOCK_DGRAM, 0, channel) != 0 || pipe(life) != 0)
		return 1;
	child = fork();
	if (child < 0)
		return 1;
	if (child == 0) {
		kept[0] = channel[1];
		kept[1] = life[0];
		ac_keep_only(kept, 2U);
		ac_drop(ids.net_uid, ids.net_gid);
		ac_net_run_with_store(kept[0], kept[1], -1);
		_exit(0);
	}
	(void)close(life[0]);
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, job) != 0)
		return 1;
	if (ac_job_send(channel[0], 1U, 300U, job[1]) != 0)
		return 1;
	printf("%ld\n", (long)child);
	(void)fflush(stdout);
	for (;;)
		(void)pause();
}

/* Whether ptrace attaches to a process; 0 attached, 1 refused, 2 failed. */
static int
try_attach(
	pid_t process)
{
	int status;

	if (ptrace(PTRACE_ATTACH, process, NULL, NULL) != 0)
		return errno == EPERM ? 1 : 2;
	(void)waitpid(process, &status, 0);
	(void)ptrace(PTRACE_DETACH, process, NULL, NULL);
	return 0;
}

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

/* Asks for a list and checks that the accounts come back. */
static int
ask_list(
	const char *path)
{
	unsigned char frame[64];
	struct acp_writer writer;
	struct acp_header header;
	size_t length;
	ssize_t got;
	int descriptor;

	descriptor = connect_daemon(path);
	if (descriptor < 0)
		return 1;
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_LIST, 5U);
	length = acp_end(&writer);
	if (send(descriptor, frame, length, 0) != (ssize_t)length)
		return 1;
	got = read(descriptor, frame, sizeof(frame));
	if (got < (ssize_t)ACP_HEADER_SIZE || acp_header_read(frame, &header) != 0)
		return 1;
	(void)close(descriptor);
	return header.op == ACP_OP_ACCOUNTS && header.request == 5U ? 0 : 1;
}

/* Whether the daemon closes the connection without being asked anything. */
static int
is_refused(
	const char *path)
{
	struct pollfd watched;
	char byte;
	int descriptor;
	int ended;

	descriptor = connect_daemon(path);
	if (descriptor < 0)
		return 1;
	watched.fd = descriptor;
	watched.events = POLLIN;
	watched.revents = 0;
	ended = poll(&watched, 1, 5000) > 0 && read(descriptor, &byte, 1) == 0;
	(void)close(descriptor);
	return ended ? 0 : 1;
}

/* Saves or loads the test's named secret; 0 when the answer is the expected one. */
static int
secret(
	const char *path,
	uint16_t op,
	long expected)
{
	unsigned char frame[256];
	struct acp_reader reader;
	struct acp_writer writer;
	struct acp_header header;
	struct acp_item item;
	uint32_t number;
	size_t length;
	ssize_t got;
	long found;
	int descriptor;
	int same;

	descriptor = connect_daemon(path);
	if (descriptor < 0)
		return 1;
	acp_begin(&writer, frame, sizeof(frame), op, 9U);
	acp_put_text(&writer, ACP_TAG_LABEL, "separate test");
	if (op == ACP_OP_SECRET_SAVE)
		acp_put_bytes(&writer, ACP_TAG_SECRET, "kept apart", 10U);
	length = acp_end(&writer);
	if (send(descriptor, frame, length, 0) != (ssize_t)length)
		return 1;
	got = read(descriptor, frame, sizeof(frame));
	(void)close(descriptor);
	if (got < (ssize_t)ACP_HEADER_SIZE || acp_header_read(frame, &header) != 0 || header.length != (uint32_t)got)
		return 1;
	found = -1;
	same = 0;
	acp_read(&reader, frame + ACP_HEADER_SIZE, header.length - ACP_HEADER_SIZE);
	while (acp_next(&reader, &item) == 1) {
		if (item.tag == ACP_TAG_ERRNO && acp_u32(&item, &number) == 0)
			found = (long)number;
		if (item.tag == ACP_TAG_SECRET)
			same = item.length == 10U && memcmp(item.data, "kept apart", 10U) == 0;
	}
	if (found != expected)
		return 1;
	if (op == ACP_OP_SECRET_LOAD && expected == 0 && !same)
		return 1;
	return 0;
}

/* Records a stop signal for listen_count. */
static void
on_stop(
	int number)
{
	(void)number;
	stop_listening = 1;
}

/* Listens on path, accepts connections, counts bytes read, and writes totals to outfile. */
static int
listen_count(
	const char *path,
	const char *outfile)
{
	struct sockaddr_un address;
	struct sigaction action;
	struct pollfd watched;
	unsigned char buffer[256];
	unsigned long connections;
	unsigned long total_bytes;
	FILE *output;
	ssize_t got;
	int listener;
	int client;
	int ready;
	int status;

	/* Installs stop handlers without SA_RESTART so poll returns promptly. */
	stop_listening = 0;
	memset(&action, 0, sizeof(action));
	action.sa_handler = on_stop;
	(void)sigemptyset(&action.sa_mask);
	(void)sigaction(SIGTERM, &action, NULL);
	(void)sigaction(SIGINT, &action, NULL);

	/* Opens, binds and publishes the listening socket for other users. */
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	(void)snprintf(address.sun_path, sizeof(address.sun_path), "%s", path);
	(void)unlink(path);
	listener = socket(AF_UNIX, SOCK_STREAM, 0);
	if (listener < 0)
		return 1;
	status = bind(listener, (const struct sockaddr *)&address, sizeof(address));
	if (status != 0) {
		(void)close(listener);
		return 1;
	}
	status = chmod(path, 0666);
	if (status != 0) {
		(void)close(listener);
		return 1;
	}
	status = listen(listener, 16);
	if (status != 0) {
		(void)close(listener);
		return 1;
	}

	/* Signals readiness to the test script. */
	printf("ready\n");
	(void)fflush(stdout);

	/* Accepts peers and counts every byte sent until told to stop. */
	connections = 0UL;
	total_bytes = 0UL;
	while (!stop_listening) {
		watched.fd = listener;
		watched.events = POLLIN;
		watched.revents = 0;
		ready = poll(&watched, 1, 100);
		if (ready <= 0)
			continue;
		client = accept(listener, NULL, NULL);
		if (client < 0)
			continue;
		connections++;

		/* Reads whatever the peer sends before it closes or times out. */
		for (;;) {
			watched.fd = client;
			watched.events = POLLIN;
			watched.revents = 0;
			ready = poll(&watched, 1, 500);
			if (ready <= 0)
				break;
			got = read(client, buffer, sizeof(buffer));
			if (got <= 0)
				break;
			total_bytes += (unsigned long)got;
		}
		(void)close(client);
	}
	(void)close(listener);

	/* Writes connection and byte totals for the script to verify. */
	output = fopen(outfile, "w");
	if (output == NULL)
		return 1;
	fprintf(output, "%lu %lu\n", connections, total_bytes);
	(void)fclose(output);

	/* Succeeded: totals written. */
	return 0;
}

/* Verifies that libkeiland refuses a socket owned by another non-root user. */
static int
client_refused(
	const char *path)
{
	struct kl_online_accounts_options options;
	struct kl_online_accounts *accounts;
	struct kl_online_answer *answer;
	uint32_t request;
	int status;
	int error;
	int ok;

	/* Points libkeiland at the alternate socket. */
	status = setenv("KL_ACCOUNTD_SOCKET", path, 1);
	if (status != 0)
		return 1;

	/* Named secret save must fail immediately with EIO on peer rejection. */
	error = kl_secret_save("peer-refused", "value", 5U);
	if (error != EIO)
		return 1;

	/* Asynchronous handle must also fail to establish a session and end the list request. */
	memset(&options, 0, sizeof(options));
	options.size = sizeof(options);
	accounts = NULL;
	error = kl_online_accounts_open(&options, &accounts);
	if (error != 0 || accounts == NULL)
		return 1;
	request = 0U;
	error = kl_online_accounts_list(accounts, 0U, &request);
	if (error != 0) {
		kl_online_accounts_close(accounts);
		return 1;
	}
	error = kl_online_accounts_wait(accounts, 7000U);
	if (error != 0) {
		kl_online_accounts_close(accounts);
		return 1;
	}
	answer = NULL;
	ok = kl_online_accounts_take(accounts, &answer);
	if (ok != 1 || answer == NULL) {
		kl_online_accounts_close(accounts);
		return 1;
	}
	/* Checks that the handle returned FAILED for the list request. */
	ok = 0;
	if (answer->kind == KL_ONLINE_ANSWER_ACCOUNTS &&
	    answer->request == request &&
	    answer->result == KL_ONLINE_FAILED)
		ok = 1;
	kl_online_answer_free(answer);
	kl_online_accounts_close(accounts);
	if (!ok)
		return 1;

	/* Succeeded: both client paths rejected the socket. */
	return 0;
}

/* Verifies that libkeiland accepts a root-listened socket for secret and handle calls. */
static int
client_allowed(
	const char *path)
{
	struct kl_online_accounts_options options;
	struct kl_online_accounts *accounts;
	struct kl_online_answer *answer;
	char loaded[32];
	size_t size;
	uint32_t request;
	int status;
	int error;
	int differs;
	int ok;

	/* Points libkeiland at the daemon's socket. */
	status = setenv("KL_ACCOUNTD_SOCKET", path, 1);
	if (status != 0)
		return 1;

	/* Exercises save, load and erase over the verified connection. */
	error = kl_secret_save("peer-allowed", "okval", 5U);
	if (error != 0)
		return 1;
	size = sizeof(loaded);
	error = kl_secret_load("peer-allowed", loaded, &size);
	if (error != 0 || size != 5U)
		return 1;
	differs = memcmp(loaded, "okval", 5U);
	if (differs != 0)
		return 1;
	error = kl_secret_erase("peer-allowed");
	if (error != 0)
		return 1;

	/* Exercises the asynchronous handle over the verified connection. */
	memset(&options, 0, sizeof(options));
	options.size = sizeof(options);
	accounts = NULL;
	error = kl_online_accounts_open(&options, &accounts);
	if (error != 0 || accounts == NULL)
		return 1;
	request = 0U;
	error = kl_online_accounts_list(accounts, 0U, &request);
	if (error != 0) {
		kl_online_accounts_close(accounts);
		return 1;
	}
	error = kl_online_accounts_wait(accounts, 5000U);
	if (error != 0) {
		kl_online_accounts_close(accounts);
		return 1;
	}
	answer = NULL;
	ok = kl_online_accounts_take(accounts, &answer);
	if (ok != 1 || answer == NULL) {
		kl_online_accounts_close(accounts);
		return 1;
	}
	/* Checks that the handle returned OK for the list request. */
	ok = 0;
	if (answer->kind == KL_ONLINE_ANSWER_ACCOUNTS &&
	    answer->request == request &&
	    answer->result == KL_ONLINE_OK)
		ok = 1;
	kl_online_answer_free(answer);
	kl_online_accounts_close(accounts);
	if (!ok)
		return 1;

	/* Succeeded: both client paths worked with root's socket. */
	return 0;
}

/* Verifies keiui_online_connect refuses same non-root uid without override and allows it with override. */
static int
peer_self(
	const char *path)
{
	struct sockaddr_un address;
	struct pollfd watched;
	char byte;
	uid_t effective;
	ssize_t got;
	int listener;
	int accepted;
	int descriptor;
	int status;
	int error;

	/* Requires a non-root caller so own uid differs from root. */
	effective = geteuid();
	if (effective == 0)
		return 1;

	/* Listens on a local socket owned by the current user. */
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	(void)snprintf(address.sun_path, sizeof(address.sun_path), "%s", path);
	(void)unlink(path);
	listener = socket(AF_UNIX, SOCK_STREAM, 0);
	if (listener < 0)
		return 1;
	status = bind(listener, (const struct sockaddr *)&address, sizeof(address));
	if (status != 0) {
		(void)close(listener);
		return 1;
	}
	status = listen(listener, 4);
	if (status != 0) {
		(void)close(listener);
		return 1;
	}

	/* Without override, a non-root listener must be refused with EPERM and zero bytes sent. */
	descriptor = -1;
	error = keiui_online_connect(path, 0, &descriptor);
	if (error != EPERM || descriptor != -1) {
		if (descriptor >= 0)
			(void)close(descriptor);
		(void)close(listener);
		return 1;
	}
	accepted = accept(listener, NULL, NULL);
	if (accepted >= 0) {
		watched.fd = accepted;
		watched.events = POLLIN;
		watched.revents = 0;
		status = poll(&watched, 1, 500);
		if (status <= 0) {
			(void)close(accepted);
			(void)close(listener);
			return 1;
		}
		got = read(accepted, &byte, 1U);
		(void)close(accepted);
		if (got != 0) {
			(void)close(listener);
			return 1;
		}
	}

	/* With override, the caller's own effective user must be accepted. */
	descriptor = -1;
	error = keiui_online_connect(path, 1, &descriptor);
	if (error != 0 || descriptor < 0) {
		(void)close(listener);
		return 1;
	}
	(void)close(descriptor);
	accepted = accept(listener, NULL, NULL);
	if (accepted >= 0)
		(void)close(accepted);
	(void)close(listener);

	/* Succeeded: override rule verified. */
	return 0;
}

/* Runs one mode. */
int
main(
	int argc,
	char **argv)
{
	(void)signal(SIGPIPE, SIG_IGN);
	if (argc == 2 && strcmp(argv[1], "net") == 0)
		return run_net();
	if (argc == 3 && strcmp(argv[1], "attach") == 0)
		return try_attach((pid_t)strtol(argv[2], NULL, 10)) == 1 ? 0 : 1;
	if (argc == 3 && strcmp(argv[1], "attachable") == 0)
		return try_attach((pid_t)strtol(argv[2], NULL, 10)) == 0 ? 0 : 1;
	if (argc == 3 && strcmp(argv[1], "connect") == 0)
		return ask_list(argv[2]);
	if (argc == 3 && strcmp(argv[1], "refused") == 0)
		return is_refused(argv[2]);
	if (argc == 3 && strcmp(argv[1], "save") == 0)
		return secret(argv[2], ACP_OP_SECRET_SAVE, 0);
	if (argc == 4 && strcmp(argv[1], "load") == 0)
		return secret(argv[2], ACP_OP_SECRET_LOAD, strtol(argv[3], NULL, 10));
	if (argc == 4 && strcmp(argv[1], "listen-count") == 0)
		return listen_count(argv[2], argv[3]);
	if (argc == 3 && strcmp(argv[1], "client-refused") == 0)
		return client_refused(argv[2]);
	if (argc == 3 && strcmp(argv[1], "client-allowed") == 0)
		return client_allowed(argv[2]);
	if (argc == 3 && strcmp(argv[1], "peer-self") == 0)
		return peer_self(argv[2]);
	if (argc == 3 && strcmp(argv[1], "hold") == 0) {
		if (connect_daemon(argv[2]) < 0)
			return 1;
		for (;;)
			(void)pause();
	}
	return 2;
}
