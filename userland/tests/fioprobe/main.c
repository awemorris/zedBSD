/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The file ioctl probe: asks FIONREAD of each kind of file that can answer
 * and says whether the count matches what was written.
 *
 *   fioprobe [nread]
 *
 * With no argument it runs every group.  Each case prints one line,
 * "FIOPROBE name PASS" or "FIOPROBE name FAIL detail", and the last line is
 * "FIOPROBE PASS" or "FIOPROBE FAIL".  The status is 0 when every case
 * passed and 1 otherwise.
 *
 * FIONREAD is not in POSIX.  BSD and Linux give it as the number of bytes
 * that a read could take now, in an int.
 */

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pty.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* How long a case waits for a count to settle, in 10 ms steps. */
#define SETTLE_STEPS 200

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
