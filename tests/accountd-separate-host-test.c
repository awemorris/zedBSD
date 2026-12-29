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
 */

#include "userland/desktop/accountd/privsep.h"
#include "userland/desktop/accountd/protocol.h"
#include "userland/desktop/accountd/worker.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ptrace.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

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
	if (argc == 3 && strcmp(argv[1], "hold") == 0) {
		if (connect_daemon(argv[2]) < 0)
			return 1;
		for (;;)
			(void)pause();
	}
	return 2;
}
