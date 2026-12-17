/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The file ioctl probe: asks FIONREAD of each kind of file that can answer
 * and says whether the count matches what was written, and turns on
 * asynchronous notification (FIOASYNC, O_ASYNC) and says whether the owner
 * receives SIGIO when the file becomes readable.
 *
 *   fioprobe [nread|async|echoke]
 *
 * With no argument it runs every group.  Each case prints one line,
 * "FIOPROBE name PASS" or "FIOPROBE name FAIL detail", and the last line is
 * "FIOPROBE PASS" or "FIOPROBE FAIL".  The status is 0 when every case
 * passed and 1 otherwise.
 *
 * FIONREAD is not in POSIX.  BSD and Linux give it as the number of bytes
 * that a read could take now, in an int.  FIOASYNC and O_ASYNC are not in
 * POSIX either; BSD sends SIGIO to the owner that F_SETOWN named when the
 * file becomes ready.  ECHOKE is not POSIX; with it a terminal in line mode
 * wipes the line from the screen, a character at a time, when the kill
 * character is typed.
 */

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* How long a case waits for a count to settle, in 10 ms steps. */
#define SETTLE_STEPS 200

/* How long a case waits for SIGIO that must come, and for SIGIO that must not, in milliseconds. */
#define SIGIO_WAIT_MS 1000
#define SIGIO_QUIET_MS 200

/* How long no SIGIO must come before the ones that were on their way are taken to be all, in milliseconds. */
#define SIGIO_DRAIN_MS 100

/*
 * How many cases have failed.  The status of the program is decided from it
 * at the end.
 */
static int failures;

static void report(const char *name, int ok, const char *detail);
static int settle_nread(int descriptor, int expected, int *value);
static int ask_nread(int descriptor, int *value);
static void case_pipe(void);
static void case_unix_stream(void);
static void case_unix_datagram(void);
static void case_udp(void);
static void case_tcp(void);
static void case_regular_file(void);
static void case_null_device(void);
static void case_pty_slave_raw(void);
static void case_pty_slave_canonical(void);
static void case_pty_master(void);
static void run_nread(void);
static void run_async(void);
static void run_echoke(void);
static void case_echoke(const char *name, unsigned lflag, const char *expected);
static int read_master(int master, char *buffer, size_t wanted);
static int wait_sigio(int milliseconds);
static int arm_async(int descriptor);
static int arm_async_owner(int descriptor, int owner);
static void drain_sigio(void);
static int tcp_loopback_listener(int *listener, struct sockaddr_in *address);
static void report_async(const char *name, int writer, int reader);
static void case_async_pipe(void);
static void case_async_unix_stream(void);
static void case_async_unix_datagram(void);
static void case_async_udp(void);
static void case_async_tcp_listen(void);
static void case_async_tcp_connect(void);
static void case_async_pgrp(void);
static void case_async_pty_slave(void);
static void case_async_pty_master(void);
static void case_async_setfl(void);
static void case_async_refused(void);
static void case_async_open_flag(void);
static void case_async_inherited(void);

/* Runs the groups the command line names, or all of them. */
int
main(
	int argc,
	char **argv)
{
	const char *group;

	/* The group named on the command line, or none for every group. */
	group = NULL;
	if (argc > 1)
		group = argv[1];

	/* Runs the groups. */
	if (group == NULL || strcmp(group, "nread") == 0)
		run_nread();
	if (group == NULL || strcmp(group, "async") == 0)
		run_async();
	if (group == NULL || strcmp(group, "echoke") == 0)
		run_echoke();

	/* Sums the cases up. */
	if (failures != 0) {
		printf("FIOPROBE FAIL\n");
		return 1;
	}

	/* Succeeded: every case passed. */
	printf("FIOPROBE PASS\n");
	return 0;
}

/* Runs the FIONREAD cases. */
static void
run_nread(void)
{
	case_pipe();
	case_unix_stream();
	case_unix_datagram();
	case_udp();
	case_tcp();
	case_regular_file();
	case_null_device();
	case_pty_slave_raw();
	case_pty_slave_canonical();
	case_pty_master();
}

/* Prints one case's line and counts a failure. */
static void
report(
	const char *name,
	int ok,
	const char *detail)
{
	if (ok) {
		printf("FIOPROBE %s PASS\n", name);
		return;
	}
	failures++;
	printf("FIOPROBE %s FAIL %s\n", name, detail);
}

/* Asks FIONREAD of a descriptor; returns 0 and the count, or -1 with errno. */
static int
ask_nread(
	int descriptor,
	int *value)
{
	int count;

	count = -1;
	if (ioctl(descriptor, FIONREAD, &count) != 0)
		return -1;
	*value = count;
	return 0;
}

/*
 * Asks FIONREAD until it says the expected count or the wait runs out, for
 * a count that the network stack or the terminal fills a moment after the
 * write returns.  Returns 0 when the count was reached, otherwise -1 with
 * the last count in *value (-1 when the ioctl itself failed).
 */
static int
settle_nread(
	int descriptor,
	int expected,
	int *value)
{
	struct timespec step;
	int count;
	int index;

	step.tv_sec = 0;
	step.tv_nsec = 10 * 1000 * 1000;
	count = -1;

	/* Asks until the count is reached or the wait is spent. */
	for (index = 0;
	     index < SETTLE_STEPS;
	     index++) {
		if (ask_nread(descriptor, &count) != 0) {
			*value = -1;
			return -1;
		}
		if (count == expected) {
			*value = count;
			return 0;
		}
		nanosleep(&step, NULL);
	}
	*value = count;
	return -1;
}

/* Reports a count case: the count reached the expected value or it did not. */
static void
report_count(
	const char *name,
	int descriptor,
	int expected)
{
	char detail[64];
	int value;

	if (settle_nread(descriptor, expected, &value) == 0) {
		report(name, 1, "");
		return;
	}
	snprintf(detail, sizeof(detail), "expected %d got %d errno %d", expected, value, errno);
	report(name, 0, detail);
}

/* A pipe with 5 bytes in it reports 5. */
static void
case_pipe(void)
{
	int fds[2];

	if (pipe(fds) != 0) {
		report("nread-pipe", 0, "pipe failed");
		return;
	}
	write(fds[1], "hello", 5);
	report_count("nread-pipe", fds[0], 5);
	close(fds[0]);
	close(fds[1]);
}

/* A local stream socket with 7 bytes in it reports 7. */
static void
case_unix_stream(void)
{
	int fds[2];

	if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
		report("nread-unix-stream", 0, "socketpair failed");
		return;
	}
	write(fds[0], "1234567", 7);
	report_count("nread-unix-stream", fds[1], 7);
	close(fds[0]);
	close(fds[1]);
}

/* A local datagram socket with datagrams of 3 and 4 bytes reports 7. */
static void
case_unix_datagram(void)
{
	int fds[2];

	if (socketpair(AF_UNIX, SOCK_DGRAM, 0, fds) != 0) {
		report("nread-unix-dgram", 0, "socketpair failed");
		return;
	}
	write(fds[0], "abc", 3);
	write(fds[0], "defg", 4);
	report_count("nread-unix-dgram", fds[1], 7);
	close(fds[0]);
	close(fds[1]);
}

/* A UDP socket with datagrams of 2 and 3 bytes sent to it over loopback reports 5. */
static void
case_udp(void)
{
	struct sockaddr_in address;
	socklen_t length;
	int receiver;
	int sender;

	receiver = socket(AF_INET, SOCK_DGRAM, 0);
	sender = socket(AF_INET, SOCK_DGRAM, 0);
	if (receiver < 0 || sender < 0) {
		report("nread-udp", 0, "socket failed");
		return;
	}
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	length = sizeof(address);
	if (bind(receiver, (struct sockaddr *)&address, sizeof(address)) != 0 ||
	    getsockname(receiver, (struct sockaddr *)&address, &length) != 0) {
		report("nread-udp", 0, "bind failed");
		return;
	}
	sendto(sender, "ab", 2, 0, (struct sockaddr *)&address, sizeof(address));
	sendto(sender, "cde", 3, 0, (struct sockaddr *)&address, sizeof(address));
	report_count("nread-udp", receiver, 5);
	close(receiver);
	close(sender);
}

/* A TCP connection over loopback with 11 bytes sent reports 11 at the accepted end. */
static void
case_tcp(void)
{
	struct sockaddr_in address;
	socklen_t length;
	int accepted;
	int client;
	int listener;

	listener = socket(AF_INET, SOCK_STREAM, 0);
	client = socket(AF_INET, SOCK_STREAM, 0);
	if (listener < 0 || client < 0) {
		report("nread-tcp", 0, "socket failed");
		return;
	}
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	length = sizeof(address);
	if (bind(listener, (struct sockaddr *)&address, sizeof(address)) != 0 ||
	    getsockname(listener, (struct sockaddr *)&address, &length) != 0 ||
	    listen(listener, 1) != 0) {
		report("nread-tcp", 0, "listen failed");
		return;
	}
	if (connect(client, (struct sockaddr *)&address, sizeof(address)) != 0) {
		report("nread-tcp", 0, "connect failed");
		return;
	}
	accepted = accept(listener, NULL, NULL);
	if (accepted < 0) {
		report("nread-tcp", 0, "accept failed");
		return;
	}
	write(client, "hello world", 11);
	report_count("nread-tcp", accepted, 11);
	close(accepted);
	close(client);
	close(listener);
}

/* A regular file reports its size less the offset, also after a seek. */
static void
case_regular_file(void)
{
	char path[] = "/tmp/fioprobe.XXXXXX";
	char detail[64];
	int descriptor;
	int value;
	int ok;

	descriptor = mkstemp(path);
	if (descriptor < 0) {
		report("nread-file", 0, "mkstemp failed");
		return;
	}
	unlink(path);
	write(descriptor, "0123456789", 10);

	/* At the end of the file nothing is left to read. */
	ok = ask_nread(descriptor, &value) == 0 && value == 0;
	snprintf(detail, sizeof(detail), "at end expected 0 got %d", value);
	report("nread-file-end", ok, detail);

	/* From the start the whole size is left. */
	lseek(descriptor, 0, SEEK_SET);
	ok = ask_nread(descriptor, &value) == 0 && value == 10;
	snprintf(detail, sizeof(detail), "at start expected 10 got %d", value);
	report("nread-file-start", ok, detail);

	/* From a seek the rest is left. */
	lseek(descriptor, 4, SEEK_SET);
	ok = ask_nread(descriptor, &value) == 0 && value == 6;
	snprintf(detail, sizeof(detail), "after seek expected 6 got %d", value);
	report("nread-file-seek", ok, detail);
	close(descriptor);
}

/* A device that is not a terminal answers ENOTTY. */
static void
case_null_device(void)
{
	char detail[64];
	int descriptor;
	int value;
	int ok;

	descriptor = open("/dev/null", O_RDONLY);
	if (descriptor < 0) {
		report("nread-null", 0, "open failed");
		return;
	}
	ok = ask_nread(descriptor, &value) != 0 && errno == ENOTTY;
	snprintf(detail, sizeof(detail), "expected ENOTTY got errno %d", errno);
	report("nread-null", ok, detail);
	close(descriptor);
}

/* Puts a pty pair in raw mode with no echo and returns its descriptors. */
static int
open_raw_pty(
	int *master,
	int *slave,
	int canonical)
{
	struct termios settings;

	if (openpty(master, slave, NULL, NULL, NULL) != 0)
		return -1;
	if (tcgetattr(*slave, &settings) != 0)
		return -1;
	cfmakeraw(&settings);
	settings.c_lflag &= ~ECHO;
	if (canonical)
		settings.c_lflag |= ICANON;
	if (tcsetattr(*slave, TCSANOW, &settings) != 0)
		return -1;
	return 0;
}

/* A raw terminal with 3 bytes typed reports 3. */
static void
case_pty_slave_raw(void)
{
	int master;
	int slave;

	if (open_raw_pty(&master, &slave, 0) != 0) {
		report("nread-pty-raw", 0, "openpty failed");
		return;
	}
	write(master, "abc", 3);
	report_count("nread-pty-raw", slave, 3);
	close(master);
	close(slave);
}

/* A line-mode terminal reports nothing for a partial line and the line once it ends. */
static void
case_pty_slave_canonical(void)
{
	char detail[64];
	struct timespec step;
	int master;
	int slave;
	int value;
	int ok;

	if (open_raw_pty(&master, &slave, 1) != 0) {
		report("nread-pty-canonical", 0, "openpty failed");
		return;
	}
	write(master, "ab", 2);

	/* Gives the terminal time to take the bytes in before saying none is readable. */
	step.tv_sec = 0;
	step.tv_nsec = 200 * 1000 * 1000;
	nanosleep(&step, NULL);
	ok = ask_nread(slave, &value) == 0 && value == 0;
	snprintf(detail, sizeof(detail), "partial line expected 0 got %d", value);
	report("nread-pty-partial", ok, detail);

	/* The newline completes the line of 3 bytes. */
	write(master, "\n", 1);
	report_count("nread-pty-canonical", slave, 3);
	close(master);
	close(slave);
}

/* The master end reports what the slave wrote. */
static void
case_pty_master(void)
{
	int master;
	int slave;

	if (open_raw_pty(&master, &slave, 0) != 0) {
		report("nread-pty-master", 0, "openpty failed");
		return;
	}
	write(slave, "xy", 2);
	report_count("nread-pty-master", master, 2);
	close(master);
	close(slave);
}

/* Waits for SIGIO, which the program keeps blocked; returns 1 if it came. */
static int
wait_sigio(
	int milliseconds)
{
	struct timespec timeout;
	siginfo_t info;
	sigset_t set;
	int number;

	sigemptyset(&set);
	sigaddset(&set, SIGIO);
	timeout.tv_sec = milliseconds / 1000;
	timeout.tv_nsec = (long)(milliseconds % 1000) * 1000 * 1000;
	number = sigtimedwait(&set, &info, &timeout);
	if (number == SIGIO)
		return 1;
	return 0;
}

/* Names an owner of a descriptor (a process, or a negative group) and turns notification on; returns 0 or -1. */
static int
arm_async_owner(
	int descriptor,
	int owner)
{
	int on;

	on = 1;
	if (fcntl(descriptor, F_SETOWN, owner) != 0)
		return -1;
	if (ioctl(descriptor, FIOASYNC, &on) != 0)
		return -1;
	return 0;
}

/* Makes this process the owner of a descriptor and turns notification on; returns 0 or -1. */
static int
arm_async(
	int descriptor)
{
	return arm_async_owner(descriptor, (int)getpid());
}

/*
 * Takes every SIGIO that is pending or still on its way, until none has come
 * for a short while, so that what comes later was caused by what the case did
 * later.
 */
static void
drain_sigio(void)
{
	int steps;

	for (steps = 0; steps < 50; steps++) {
		if (!wait_sigio(SIGIO_DRAIN_MS))
			return;
	}
}

/*
 * Runs the common case of one descriptor that is read and one that is written:
 * notification is on and the flag shows, a write tells the owner, and after
 * notification is turned off a write does not.
 */
static void
report_async(
	const char *name,
	int writer,
	int reader)
{
	char detail[96];
	int off;

	if (arm_async(reader) != 0) {
		snprintf(detail, sizeof(detail), "arm failed errno %d", errno);
		report(name, 0, detail);
		return;
	}
	if ((fcntl(reader, F_GETFL) & O_ASYNC) == 0) {
		report(name, 0, "F_GETFL has no O_ASYNC");
		return;
	}

	/* A write makes the reader readable: SIGIO must come. */
	wait_sigio(0);
	write(writer, "x", 1);
	if (!wait_sigio(SIGIO_WAIT_MS)) {
		report(name, 0, "no SIGIO after a write");
		return;
	}

	/*
	 * A signal that was sent for the write can still be on its way: take
	 * what comes before turning notification off, so that a signal seen
	 * afterwards is one that notification off should have kept back.
	 */
	drain_sigio();

	/* With notification off, the next write must not tell. */
	off = 0;
	if (ioctl(reader, FIOASYNC, &off) != 0) {
		report(name, 0, "FIOASYNC 0 failed");
		return;
	}
	if ((fcntl(reader, F_GETFL) & O_ASYNC) != 0) {
		report(name, 0, "O_ASYNC still shown after FIOASYNC 0");
		return;
	}
	wait_sigio(0);
	write(writer, "y", 1);
	if (wait_sigio(SIGIO_QUIET_MS)) {
		report(name, 0, "SIGIO after FIOASYNC 0");
		return;
	}
	report(name, 1, "");
}

/* Runs the asynchronous notification cases. */
static void
run_async(void)
{
	sigset_t set;

	/* SIGIO ends the program unless it is blocked; the cases take it with sigtimedwait. */
	sigemptyset(&set);
	sigaddset(&set, SIGIO);
	sigprocmask(SIG_BLOCK, &set, NULL);

	case_async_pipe();
	case_async_unix_stream();
	case_async_unix_datagram();
	case_async_udp();
	case_async_tcp_listen();
	case_async_tcp_connect();
	case_async_pgrp();
	case_async_pty_slave();
	case_async_pty_master();
	case_async_setfl();
	case_async_refused();
	case_async_open_flag();
	case_async_inherited();
}

/* A pipe's read end tells its owner when the write end writes. */
static void
case_async_pipe(void)
{
	int fds[2];

	if (pipe(fds) != 0) {
		report("async-pipe", 0, "pipe failed");
		return;
	}
	report_async("async-pipe", fds[1], fds[0]);
	close(fds[0]);
	close(fds[1]);
}

/* A local stream socket tells its owner when its peer writes. */
static void
case_async_unix_stream(void)
{
	int fds[2];

	if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
		report("async-unix-stream", 0, "socketpair failed");
		return;
	}
	report_async("async-unix-stream", fds[0], fds[1]);
	close(fds[0]);
	close(fds[1]);
}

/* A local datagram socket tells its owner when its peer sends. */
static void
case_async_unix_datagram(void)
{
	int fds[2];

	if (socketpair(AF_UNIX, SOCK_DGRAM, 0, fds) != 0) {
		report("async-unix-dgram", 0, "socketpair failed");
		return;
	}
	report_async("async-unix-dgram", fds[0], fds[1]);
	close(fds[0]);
	close(fds[1]);
}

/* A UDP socket tells its owner when a datagram arrives over loopback. */
static void
case_async_udp(void)
{
	struct sockaddr_in address;
	socklen_t length;
	int receiver;
	int sender;

	receiver = socket(AF_INET, SOCK_DGRAM, 0);
	sender = socket(AF_INET, SOCK_DGRAM, 0);
	if (receiver < 0 || sender < 0) {
		report("async-udp", 0, "socket failed");
		return;
	}
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	length = sizeof(address);
	if (bind(receiver, (struct sockaddr *)&address, sizeof(address)) != 0 ||
	    getsockname(receiver, (struct sockaddr *)&address, &length) != 0 ||
	    connect(sender, (struct sockaddr *)&address, sizeof(address)) != 0) {
		report("async-udp", 0, "bind failed");
		return;
	}
	report_async("async-udp", sender, receiver);
	close(receiver);
	close(sender);
}

/* Makes a TCP socket that listens on the loopback address; returns 0 or -1. */
static int
tcp_loopback_listener(
	int *listener,
	struct sockaddr_in *address)
{
	socklen_t length;
	int descriptor;

	descriptor = socket(AF_INET, SOCK_STREAM, 0);
	if (descriptor < 0)
		return -1;
	memset(address, 0, sizeof(*address));
	address->sin_family = AF_INET;
	address->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	length = sizeof(*address);
	if (bind(descriptor, (struct sockaddr *)address, sizeof(*address)) != 0 ||
	    listen(descriptor, 4) != 0 ||
	    getsockname(descriptor, (struct sockaddr *)address, &length) != 0) {
		close(descriptor);
		return -1;
	}
	*listener = descriptor;
	return 0;
}

/* A listening TCP socket tells its owner when a connection arrives to be accepted. */
static void
case_async_tcp_listen(void)
{
	struct sockaddr_in address;
	char detail[96];
	int listener;
	int client;

	if (tcp_loopback_listener(&listener, &address) != 0) {
		report("async-tcp-listen", 0, "listen failed");
		return;
	}
	if (arm_async(listener) != 0) {
		snprintf(detail, sizeof(detail), "arm failed errno %d", errno);
		report("async-tcp-listen", 0, detail);
		close(listener);
		return;
	}
	drain_sigio();

	/* A client connects: the listener becomes readable. */
	client = socket(AF_INET, SOCK_STREAM, 0);
	if (client < 0 ||
	    connect(client, (struct sockaddr *)&address, sizeof(address)) != 0) {
		report("async-tcp-listen", 0, "connect failed");
		close(listener);
		return;
	}
	if (!wait_sigio(SIGIO_WAIT_MS)) {
		report("async-tcp-listen", 0, "no SIGIO after a connection arrived");
		close(client);
		close(listener);
		return;
	}
	report("async-tcp-listen", 1, "");
	close(client);
	close(listener);
}

/* A TCP socket that connects tells its owner when the connection is made. */
static void
case_async_tcp_connect(void)
{
	struct sockaddr_in address;
	char detail[96];
	int listener;
	int client;
	int flags;

	if (tcp_loopback_listener(&listener, &address) != 0) {
		report("async-tcp-connect", 0, "listen failed");
		return;
	}
	client = socket(AF_INET, SOCK_STREAM, 0);
	if (client < 0) {
		report("async-tcp-connect", 0, "socket failed");
		close(listener);
		return;
	}

	/* Notification is on before the connect, which is not waited for. */
	flags = fcntl(client, F_GETFL);
	fcntl(client, F_SETFL, flags | O_NONBLOCK);
	if (arm_async(client) != 0) {
		snprintf(detail, sizeof(detail), "arm failed errno %d", errno);
		report("async-tcp-connect", 0, detail);
		close(client);
		close(listener);
		return;
	}
	drain_sigio();
	if (connect(client, (struct sockaddr *)&address, sizeof(address)) != 0 &&
	    errno != EINPROGRESS) {
		snprintf(detail, sizeof(detail), "connect failed errno %d", errno);
		report("async-tcp-connect", 0, detail);
		close(client);
		close(listener);
		return;
	}
	if (!wait_sigio(SIGIO_WAIT_MS)) {
		report("async-tcp-connect", 0, "no SIGIO after the connection was made");
		close(client);
		close(listener);
		return;
	}
	report("async-tcp-connect", 1, "");
	close(client);
	close(listener);
}

/*
 * A process group as the owner (a negative number) is told too.  A child
 * makes itself the leader of a group of its own and takes the signal, so that
 * the signal does not reach the shell that started the probe and the probe's
 * own group stays as it was.
 */
static void
case_async_pgrp(void)
{
	char detail[96];
	int status;
	pid_t child;

	/* The child's mask holds SIGIO blocked, as the probe's does. */
	child = fork();
	if (child < 0) {
		report("async-pgrp", 0, "fork failed");
		return;
	}
	if (child == 0) {
		int fds[2];

		/* A forked process is no session leader, so setpgid works. */
		setpgid(0, 0);
		if (getpgrp() != getpid())
			_exit(2);
		if (pipe(fds) != 0)
			_exit(3);
		if (arm_async_owner(fds[0], -(int)getpgrp()) != 0)
			_exit(4);
		drain_sigio();
		write(fds[1], "x", 1);
		if (!wait_sigio(SIGIO_WAIT_MS))
			_exit(5);
		_exit(0);
	}

	/* Waits for the child and reads what it found. */
	status = 0;
	waitpid(child, &status, 0);
	if (!WIFEXITED(status)) {
		report("async-pgrp", 0, "child did not exit");
		return;
	}
	if (WEXITSTATUS(status) == 2) {
		report("async-pgrp", 0, "the child leads no group");
		return;
	}
	if (WEXITSTATUS(status) == 3) {
		report("async-pgrp", 0, "pipe failed");
		return;
	}
	if (WEXITSTATUS(status) == 4) {
		report("async-pgrp", 0, "arm failed");
		return;
	}
	if (WEXITSTATUS(status) == 5) {
		report("async-pgrp", 0, "no SIGIO after a write to a group's file");
		return;
	}
	if (WEXITSTATUS(status) != 0) {
		snprintf(detail, sizeof(detail), "child exit %d", WEXITSTATUS(status));
		report("async-pgrp", 0, detail);
		return;
	}
	report("async-pgrp", 1, "");
}

/* A pty slave tells its owner when the master writes to it. */
static void
case_async_pty_slave(void)
{
	int master;
	int slave;

	if (open_raw_pty(&master, &slave, 0) != 0) {
		report("async-pty-slave", 0, "openpty failed");
		return;
	}
	report_async("async-pty-slave", master, slave);
	close(master);
	close(slave);
}

/* A pty master tells its owner when the slave writes. */
static void
case_async_pty_master(void)
{
	int master;
	int slave;

	if (open_raw_pty(&master, &slave, 0) != 0) {
		report("async-pty-master", 0, "openpty failed");
		return;
	}
	report_async("async-pty-master", slave, master);
	close(master);
	close(slave);
}

/* F_SETFL with O_ASYNC turns notification on as FIOASYNC does. */
static void
case_async_setfl(void)
{
	int flags;
	int fds[2];

	if (pipe(fds) != 0) {
		report("async-setfl", 0, "pipe failed");
		return;
	}
	if (fcntl(fds[0], F_SETOWN, getpid()) != 0) {
		report("async-setfl", 0, "F_SETOWN failed");
		return;
	}
	flags = fcntl(fds[0], F_GETFL);
	if (fcntl(fds[0], F_SETFL, flags | O_ASYNC) != 0) {
		report("async-setfl", 0, "F_SETFL failed");
		return;
	}
	if ((fcntl(fds[0], F_GETFL) & O_ASYNC) == 0) {
		report("async-setfl", 0, "F_GETFL has no O_ASYNC");
		return;
	}
	wait_sigio(0);
	write(fds[1], "x", 1);
	if (!wait_sigio(SIGIO_WAIT_MS)) {
		report("async-setfl", 0, "no SIGIO after a write");
		return;
	}
	report("async-setfl", 1, "");
	close(fds[0]);
	close(fds[1]);
}

/* A regular file cannot be followed: FIOASYNC says ENOTTY and the flag stays clear. */
static void
case_async_refused(void)
{
	char path[] = "/tmp/fioprobe.XXXXXX";
	char detail[64];
	int descriptor;
	int on;

	descriptor = mkstemp(path);
	if (descriptor < 0) {
		report("async-file-refused", 0, "mkstemp failed");
		return;
	}
	unlink(path);
	on = 1;
	if (ioctl(descriptor, FIOASYNC, &on) == 0 || errno != ENOTTY) {
		snprintf(detail, sizeof(detail), "expected ENOTTY got errno %d", errno);
		report("async-file-refused", 0, detail);
		close(descriptor);
		return;
	}
	if ((fcntl(descriptor, F_GETFL) & O_ASYNC) != 0) {
		report("async-file-refused", 0, "O_ASYNC shown for a regular file");
		close(descriptor);
		return;
	}
	report("async-file-refused", 1, "");
	close(descriptor);
}

/* open ignores O_ASYNC: the flag is not shown afterwards. */
static void
case_async_open_flag(void)
{
	int descriptor;

	descriptor = open("/dev/null", O_RDONLY | O_ASYNC);
	if (descriptor < 0) {
		report("async-open-flag", 0, "open with O_ASYNC failed");
		return;
	}
	if ((fcntl(descriptor, F_GETFL) & O_ASYNC) != 0) {
		report("async-open-flag", 0, "O_ASYNC shown after open");
		close(descriptor);
		return;
	}
	report("async-open-flag", 1, "");
	close(descriptor);
}

/* A child that inherits the descriptor sees O_ASYNC, and its write tells the parent. */
static void
case_async_inherited(void)
{
	int fds[2];
	int status;
	pid_t child;

	if (pipe(fds) != 0) {
		report("async-inherited", 0, "pipe failed");
		return;
	}
	if (arm_async(fds[0]) != 0) {
		report("async-inherited", 0, "arm failed");
		return;
	}
	wait_sigio(0);
	child = fork();
	if (child < 0) {
		report("async-inherited", 0, "fork failed");
		return;
	}
	if (child == 0) {
		/* The child's copy shares the description, flag included. */
		if ((fcntl(fds[0], F_GETFL) & O_ASYNC) == 0)
			_exit(2);
		write(fds[1], "z", 1);
		_exit(0);
	}
	status = 0;
	waitpid(child, &status, 0);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		report("async-inherited", 0, "child did not see O_ASYNC");
		return;
	}
	if (!wait_sigio(SIGIO_WAIT_MS)) {
		report("async-inherited", 0, "no SIGIO after the child wrote");
		return;
	}
	report("async-inherited", 1, "");
	close(fds[0]);
	close(fds[1]);
}

/* Reads from the master until it has wanted bytes or a second passes with none; returns how many. */
static int
read_master(
	int master,
	char *buffer,
	size_t wanted)
{
	struct pollfd entry;
	size_t have;
	ssize_t count;

	have = 0;
	entry.fd = master;
	entry.events = POLLIN;

	/* Takes what the terminal echoed. */
	while (have < wanted) {
		if (poll(&entry, 1, 1000) <= 0)
			break;
		count = read(master, buffer + have, wanted - have);
		if (count <= 0)
			break;
		have += (size_t)count;
	}
	return (int)have;
}

/*
 * Types "abc" and the kill character at a line-mode terminal whose local
 * flags are given, and compares what the terminal echoed with what is
 * expected.
 */
static void
case_echoke(
	const char *name,
	unsigned lflag,
	const char *expected)
{
	struct termios settings;
	char buffer[64];
	char detail[96];
	size_t length;
	int master;
	int slave;
	int got;

	if (openpty(&master, &slave, NULL, NULL, NULL) != 0) {
		report(name, 0, "openpty failed");
		return;
	}
	if (tcgetattr(slave, &settings) != 0) {
		report(name, 0, "tcgetattr failed");
		return;
	}
	settings.c_lflag = lflag;
	settings.c_cc[VKILL] = 0x15;
	if (tcsetattr(slave, TCSANOW, &settings) != 0) {
		report(name, 0, "tcsetattr failed");
		return;
	}

	/* The line, then the kill character. */
	write(master, "abc", 3);
	write(master, "\025", 1);
	length = strlen(expected);
	got = read_master(master, buffer, length);
	buffer[sizeof(buffer) - 1] = '\0';
	if (got != (int)length || memcmp(buffer, expected, length) != 0) {
		snprintf(detail, sizeof(detail), "echoed %d bytes, expected %d", got, (int)length);
		report(name, 0, detail);
	} else {
		report(name, 1, "");
	}
	close(master);
	close(slave);
}

/* Runs the ECHOKE cases. */
static void
run_echoke(void)
{
	/* With ECHOKE the line is wiped one character at a time. */
	case_echoke("echoke-on", ICANON | ECHO | ECHOKE, "abc\b \b\b \b\b \b");

	/* Without it, ECHOK ends the line with a new line, as before. */
	case_echoke("echoke-off-echok", ICANON | ECHO | ECHOK, "abc\n");
}
