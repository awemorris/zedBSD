/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * serial-loop (test images only): checks a serial port on a real adapter.
 *
 *   serial-loop [-d device] [-b baud] [-n bytes] [-t seconds] mode
 *
 * The defaults are -d /dev/ttyU0 -b 115200 -n 65536 -t 10.  The modes:
 *
 *   loop     writes a pattern and reads it back (TX wired to RX) and
 *            compares the bytes
 *   sweep    runs loop for 4096 bytes at each speed the system names
 *   break    sends a break and looks for the mark PARMRK gives it
 *   hangup   waits for the adapter to be unplugged and for the read to end
 *   info     writes the line's settings
 *
 * Every mode ends with one line
 *
 *   serial-loop: <mode> PASS|FAIL|SKIP <what happened>
 *
 * and the exit status is 0 for PASS, 1 for FAIL, 2 for a bad command line
 * and 3 for SKIP.  -h writes the usage.
 */

#include "pattern.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* The exit statuses. */
#define LOOP_EXIT_PASS		0
#define LOOP_EXIT_FAIL		1
#define LOOP_EXIT_USAGE		2
#define LOOP_EXIT_SKIP		3

/* The defaults of the options. */
#define LOOP_DEFAULT_DEVICE	"/dev/ttyU0"
#define LOOP_DEFAULT_BAUD	115200U
#define LOOP_DEFAULT_BYTES	65536U
#define LOOP_DEFAULT_SECONDS	10U

/* The most bytes a run may carry: two buffers of this size are held. */
#define LOOP_BYTES_MAX		(16U * 1024U * 1024U)

/* The longest time limit the option takes, in seconds. */
#define LOOP_SECONDS_MAX	3600U

/* The bytes each speed of the sweep carries. */
#define LOOP_SWEEP_BYTES	4096U

/*
 * The bytes written in one write, and the most that is written but not yet
 * read back.  The window keeps the adapter's buffers from being overrun
 * when the line has no flow control.
 */
#define LOOP_WRITE_CHUNK	256U
#define LOOP_WINDOW		1024U

/* The most one read takes. */
#define LOOP_READ_CHUNK		1024U

/* The time the break mode reads for after the break, in milliseconds. */
#define LOOP_BREAK_READ_MS	1000U

/* The longest the hangup mode waits for the adapter to go, in seconds. */
#define LOOP_HANGUP_SECONDS	30U

/* The room of the description a run writes for its last line. */
#define LOOP_DETAIL		256U

/* The milliseconds in a second. */
#define LOOP_MILLISECONDS	1000U

/*
 * How a run ended.
 */
enum loop_verdict {
	LOOP_PASS,
	LOOP_FAIL,
	LOOP_SKIP
};

/*
 * The options of one command line.
 *
 * One instance is made in main and read by the mode that runs.
 */
struct loop_options {
	const char *device;
	uint32_t baud;
	size_t bytes;
	unsigned seconds;
	const char *mode;
};

/*
 * The speeds the system names, from the slowest the tool takes to the
 * fastest.
 *
 * The first nine are the speeds POSIX names that every adapter reaches
 * from 1200 up to 230400.  The speeds above are added when the system's
 * termios names them; the compiler decides, so the tool follows the header.
 *
 * Values referenced: POSIX.1-2024 XBD 11.2.4 (the Bnnn names are the
 * speeds in baud: B1200 is 1200 and so on).
 */
static const uint32_t loop_speeds[] = {
	1200U,
	2400U,
	4800U,
	9600U,
	19200U,
	38400U,
	57600U,
	115200U,
	230400U,
#ifdef B460800
	460800U,
#endif
#ifdef B500000
	500000U,
#endif
#ifdef B576000
	576000U,
#endif
#ifdef B921600
	921600U,
#endif
#ifdef B1000000
	1000000U,
#endif
#ifdef B1152000
	1152000U,
#endif
#ifdef B1500000
	1500000U,
#endif
#ifdef B2000000
	2000000U,
#endif
#ifdef B2500000
	2500000U,
#endif
#ifdef B3000000
	3000000U,
#endif
#ifdef B3500000
	3500000U,
#endif
#ifdef B4000000
	4000000U,
#endif
};

/* The number of entries in loop_speeds. */
#define LOOP_SPEED_COUNT	(sizeof(loop_speeds) / sizeof(loop_speeds[0]))

static void usage(FILE *stream);
static int parse_unsigned(const char *text, unsigned long maximum, unsigned long *value);
static int speed_is_named(uint32_t baud);
static int parse_options(int argc, char **argv, struct loop_options *options);
static int finish(const char *mode, enum loop_verdict verdict, const char *detail);
static int open_port(const char *device, int *descriptor, char *detail, size_t size);
static void make_raw(struct termios *settings, int mark_break, uint32_t baud);
static enum loop_verdict configure(int descriptor, uint32_t baud, int mark_break, int reading_waits, char *detail, size_t size);
static int now_milliseconds(long long *milliseconds);
static enum loop_verdict run_pattern(int descriptor, uint32_t baud, size_t bytes, unsigned seconds, char *detail, size_t size);
static enum loop_verdict loop_at(const char *device, uint32_t baud, size_t bytes, unsigned seconds, char *detail, size_t size);
static int mode_loop(const struct loop_options *options);
static int mode_sweep(const struct loop_options *options);
static int mode_break(const struct loop_options *options);
static int mode_hangup(const struct loop_options *options);
static int mode_info(const struct loop_options *options);

/*
 * Runs the mode the command line names.
 */
int
main(
	int argc,
	char **argv)
{
	struct loop_options options;
	int status;

	/* Reads the command line. */
	status = parse_options(argc, argv, &options);
	if (status != 0)
		return LOOP_EXIT_USAGE;

	/* Runs the mode, which writes the last line. */
	if (strcmp(options.mode, "loop") == 0) {
		status = mode_loop(&options);
	} else if (strcmp(options.mode, "sweep") == 0) {
		status = mode_sweep(&options);
	} else if (strcmp(options.mode, "break") == 0) {
		status = mode_break(&options);
	} else if (strcmp(options.mode, "hangup") == 0) {
		status = mode_hangup(&options);
	} else if (strcmp(options.mode, "info") == 0) {
		status = mode_info(&options);
	} else {
		fprintf(stderr, "serial-loop: unknown mode %s\n", options.mode);
		usage(stderr);
		return LOOP_EXIT_USAGE;
	}

	/* Reports how the mode ended. */
	return status;
}

/*
 * Writes the usage.
 */
static void
usage(
	FILE *stream)
{
	/* Describes the command line, the modes and the exit statuses. */
	fprintf(stream, "usage: serial-loop [-d device] [-b baud] [-n bytes] [-t seconds] mode\n");
	fprintf(stream, "  -d device   the port (default %s)\n", LOOP_DEFAULT_DEVICE);
	fprintf(stream, "  -b baud     the speed (default %u)\n", (unsigned)LOOP_DEFAULT_BAUD);
	fprintf(stream, "  -n bytes    the bytes a loop carries (default %u)\n", (unsigned)LOOP_DEFAULT_BYTES);
	fprintf(stream, "  -t seconds  the time limit of a loop (default %u)\n", (unsigned)LOOP_DEFAULT_SECONDS);
	fprintf(stream, "modes: loop sweep break hangup info\n");
	fprintf(stream, "exit: 0 PASS, 1 FAIL, 2 bad usage, 3 SKIP\n");
}

/*
 * Reads a decimal number no larger than a maximum.
 *
 * Reports 0 and the number, or -1 for text that is not a whole number
 * in range.
 */
static int
parse_unsigned(
	const char *text,
	unsigned long maximum,
	unsigned long *value)
{
	char *end;
	unsigned long parsed;

	/* An empty text is not a number. */
	if (text[0] == '\0')
		return -1;

	/* Takes the digits. */
	errno = 0;
	parsed = strtoul(text, &end, 10);
	if (errno != 0)
		return -1;

	/* Refuses text left over after the digits. */
	if (*end != '\0')
		return -1;

	/* Refuses a number past the maximum, and 0, which no option takes. */
	if (parsed == 0UL)
		return -1;
	if (parsed > maximum)
		return -1;

	/* Succeeded: the number. */
	*value = parsed;
	return 0;
}

/*
 * Tells whether a number is a speed the tool takes.
 *
 * Reports 1 for a speed in the sweep's table or the slower ones the
 * system names, 0 otherwise.
 */
static int
speed_is_named(
	uint32_t baud)
{
	size_t index;

	/* The speeds below the sweep's first, which the loop mode still takes. */
	if (baud == B50)
		return 1;
	if (baud == B75)
		return 1;
	if (baud == B110)
		return 1;
	if (baud == B134)
		return 1;
	if (baud == B150)
		return 1;
	if (baud == B200)
		return 1;
	if (baud == B300)
		return 1;
	if (baud == B600)
		return 1;
	if (baud == B1800)
		return 1;

	/* Looks for the speed in the table. */
	for (index = 0; index < LOOP_SPEED_COUNT; index++) {
		if (loop_speeds[index] == baud)
			return 1;
	}

	/* The speed has no name. */
	return 0;
}

/*
 * Reads the command line into the options.
 *
 * Reports 0, or -1 after writing what was wrong and the usage.
 */
static int
parse_options(
	int argc,
	char **argv,
	struct loop_options *options)
{
	unsigned long number;
	int letter;
	int status;

	/* Starts from the defaults. */
	options->device = LOOP_DEFAULT_DEVICE;
	options->baud = LOOP_DEFAULT_BAUD;
	options->bytes = LOOP_DEFAULT_BYTES;
	options->seconds = LOOP_DEFAULT_SECONDS;
	options->mode = NULL;

	/* Reads each option letter. */
	for (;;) {
		letter = getopt(argc, argv, "d:b:n:t:h");
		if (letter == -1)
			break;

		if (letter == 'h') {
			usage(stdout);
			exit(LOOP_EXIT_PASS);
		}

		if (letter == 'd') {
			options->device = optarg;
			continue;
		}

		if (letter == 'b') {
			status = parse_unsigned(optarg, 0xffffffffUL, &number);
			if (status != 0) {
				fprintf(stderr, "serial-loop: bad speed %s\n", optarg);
				usage(stderr);
				return -1;
			}

			status = speed_is_named((uint32_t)number);
			if (status == 0) {
				fprintf(stderr, "serial-loop: no speed named %s\n", optarg);
				usage(stderr);
				return -1;
			}

			options->baud = (uint32_t)number;
			continue;
		}

		if (letter == 'n') {
			status = parse_unsigned(optarg, LOOP_BYTES_MAX, &number);
			if (status != 0) {
				fprintf(stderr, "serial-loop: bad byte count %s\n", optarg);
				usage(stderr);
				return -1;
			}

			options->bytes = (size_t)number;
			continue;
		}

		if (letter == 't') {
			status = parse_unsigned(optarg, LOOP_SECONDS_MAX, &number);
			if (status != 0) {
				fprintf(stderr, "serial-loop: bad time limit %s\n", optarg);
				usage(stderr);
				return -1;
			}

			options->seconds = (unsigned)number;
			continue;
		}

		/* An option getopt did not know. */
		usage(stderr);
		return -1;
	}

	/* Takes the mode, which must be the one operand. */
	if (optind + 1 != argc) {
		fprintf(stderr, "serial-loop: one mode is required\n");
		usage(stderr);
		return -1;
	}
	options->mode = argv[optind];

	/* Succeeded: the options are filled. */
	return 0;
}

/*
 * Writes the last line of a mode and gives the exit status.
 */
static int
finish(
	const char *mode,
	enum loop_verdict verdict,
	const char *detail)
{
	const char *name;
	int status;

	/* Takes the word and the exit status of the verdict. */
	if (verdict == LOOP_PASS) {
		name = "PASS";
		status = LOOP_EXIT_PASS;
	} else if (verdict == LOOP_SKIP) {
		name = "SKIP";
		status = LOOP_EXIT_SKIP;
	} else {
		name = "FAIL";
		status = LOOP_EXIT_FAIL;
	}

	/* Writes the line a person or a script reads. */
	printf("serial-loop: %s %s %s\n", mode, name, detail);
	fflush(stdout);

	/* Reports the exit status for main to return. */
	return status;
}

/*
 * Opens the port for reading and writing without making it the
 * controlling terminal.
 *
 * Reports 0 and the descriptor, or -1 and the reason in detail.
 */
static int
open_port(
	const char *device,
	int *descriptor,
	char *detail,
	size_t size)
{
	int opened;

	/* Opens the node. */
	opened = open(device, O_RDWR | O_NOCTTY);
	if (opened < 0) {
		snprintf(detail, size, "cannot open %s: %s", device, strerror(errno));
		return -1;
	}

	/* Succeeded: the open descriptor. */
	*descriptor = opened;
	return 0;
}

/*
 * Turns a termios description into a raw line of 8 bits, no parity and one
 * stop bit at a speed.
 *
 * With mark_break set a received break comes through as the bytes 0377 0 0
 * (INPCK and PARMRK on, IGNBRK and BRKINT off); without it a break is
 * left alone.
 */
static void
make_raw(
	struct termios *settings,
	int mark_break,
	uint32_t baud)
{
	/* Stops every translation of the input and the software flow control. */
	settings->c_iflag &= ~(tcflag_t)(ICRNL | INLCR | IGNCR | ISTRIP | IXON | IXOFF | IGNPAR);

	/* Chooses what a received break does. */
	settings->c_iflag &= ~(tcflag_t)(IGNBRK | BRKINT | PARMRK | INPCK);
	if (mark_break != 0)
		settings->c_iflag |= PARMRK | INPCK;

	/* Stops the output from being processed. */
	settings->c_oflag &= ~(tcflag_t)OPOST;

	/* Stops line editing, echo, signals and the extended input characters. */
	settings->c_lflag &= ~(tcflag_t)(ICANON | ECHO | ECHOE | ECHOK | ECHONL | ISIG | IEXTEN);

	/* Sets 8 data bits, no parity, one stop bit, receiver on, no modem control. */
	settings->c_cflag &= ~(tcflag_t)(CSIZE | PARENB | PARODD | CSTOPB);
	settings->c_cflag |= CS8 | CREAD | CLOCAL;

	/* Sets the speed both ways. */
	cfsetispeed(settings, baud);
	cfsetospeed(settings, baud);
}

/*
 * Puts the port into the raw line the modes use, and reads it back.
 *
 * A read of a raw line waits a tenth of a second for a byte when
 * reading_waits is 0, and until a byte comes (or the line is hung up) when
 * it is 1.  Reports LOOP_PASS when the line took the settings, LOOP_SKIP
 * when it refused the speed, and LOOP_FAIL when it did not take them or
 * could not be asked; detail says which.
 */
static enum loop_verdict
configure(
	int descriptor,
	uint32_t baud,
	int mark_break,
	int reading_waits,
	char *detail,
	size_t size)
{
	struct termios settings;
	struct termios readback;
	int status;
	int saved_errno;

	/* Reads the settings the line has now. */
	status = tcgetattr(descriptor, &settings);
	if (status != 0) {
		snprintf(detail, size, "tcgetattr failed: %s", strerror(errno));
		return LOOP_FAIL;
	}

	/* Makes them raw, at the speed. */
	make_raw(&settings, mark_break, baud);
	if (reading_waits != 0) {
		settings.c_cc[VMIN] = 1;
		settings.c_cc[VTIME] = 0;
	} else {
		settings.c_cc[VMIN] = 0;
		settings.c_cc[VTIME] = 1;
	}

	/* Gives them to the line. */
	status = tcsetattr(descriptor, TCSANOW, &settings);
	if (status != 0) {
		saved_errno = errno;
		snprintf(detail, size, "speed %u refused: %s", (unsigned)baud, strerror(saved_errno));
		if (saved_errno == EINVAL)
			return LOOP_SKIP;
		return LOOP_FAIL;
	}

	/* Reads back what the line took. */
	status = tcgetattr(descriptor, &readback);
	if (status != 0) {
		snprintf(detail, size, "tcgetattr failed: %s", strerror(errno));
		return LOOP_FAIL;
	}

	/* A line that did not take the speed reports the speed it kept. */
	if (cfgetospeed(&readback) != baud || cfgetispeed(&readback) != baud) {
		snprintf(detail, size, "speed not taken: asked %u, line has %u", (unsigned)baud, (unsigned)cfgetospeed(&readback));
		return LOOP_FAIL;
	}

	/* Succeeded: the line has the settings. */
	return LOOP_PASS;
}

/*
 * Reads the monotonic clock in milliseconds.
 *
 * Reports 0 and the time, or -1.
 */
static int
now_milliseconds(
	long long *milliseconds)
{
	struct timespec now;
	int status;

	/* Reads the clock. */
	status = clock_gettime(CLOCK_MONOTONIC, &now);
	if (status != 0)
		return -1;

	/* Succeeded: the time. */
	*milliseconds = (long long)now.tv_sec * LOOP_MILLISECONDS + (long long)(now.tv_nsec / 1000000L);
	return 0;
}

/*
 * Sends the pattern and reads it back on a line that is already set up.
 *
 * It writes in small steps and never has more than LOOP_WINDOW bytes sent
 * and not yet read, so that nothing is lost in the adapter.  It stops when
 * every byte has come back or the time has run out.  A mismatch is
 * written, with the bytes round it, before the description is made.
 * Reports LOOP_PASS or LOOP_FAIL.
 */
static enum loop_verdict
run_pattern(
	int descriptor,
	uint32_t baud,
	size_t bytes,
	unsigned seconds,
	char *detail,
	size_t size)
{
	uint8_t *expected;
	uint8_t *received;
	char window[PATTERN_WINDOW_TEXT];
	long long start;
	long long now;
	long long limit;
	size_t sent;
	size_t got;
	size_t room;
	size_t want;
	ssize_t count;
	long mismatch;
	size_t compared;
	unsigned limit_seconds;
	int status;

	/* Makes the bytes that are sent, which are also the bytes that must come back. */
	expected = malloc(bytes);
	if (expected == NULL) {
		snprintf(detail, size, "out of memory for %lu bytes", (unsigned long)bytes);
		return LOOP_FAIL;
	}

	/* Makes the room for what comes back. */
	received = malloc(bytes);
	if (received == NULL) {
		free(expected);
		snprintf(detail, size, "out of memory for %lu bytes", (unsigned long)bytes);
		return LOOP_FAIL;
	}

	/* Fills the bytes that are sent with the pattern of the speed. */
	pattern_fill(baud, expected, bytes);

	/* Drops what an earlier run left in the line's queues; a line that cannot flush is still tried. */
	tcflush(descriptor, TCIOFLUSH);

	/* Works out the time the run may take and when it began. */
	limit_seconds = pattern_time_limit(bytes, baud, seconds);
	limit = (long long)limit_seconds * LOOP_MILLISECONDS;
	status = now_milliseconds(&start);
	if (status != 0) {
		free(received);
		free(expected);
		snprintf(detail, size, "clock_gettime failed: %s", strerror(errno));
		return LOOP_FAIL;
	}

	/* Writes a little and reads what is there until all has come back or the time is up. */
	sent = 0;
	got = 0;
	for (;;) {
		if (got >= bytes)
			break;

		/* Writes more while the window has room. */
		if (sent < bytes && sent - got < LOOP_WINDOW) {
			room = LOOP_WINDOW - (sent - got);
			want = bytes - sent;
			if (want > room)
				want = room;
			if (want > LOOP_WRITE_CHUNK)
				want = LOOP_WRITE_CHUNK;

			count = write(descriptor, expected + sent, want);
			if (count < 0 && errno != EINTR && errno != EAGAIN) {
				snprintf(detail, size, "write failed after %lu bytes: %s", (unsigned long)sent, strerror(errno));
				free(received);
				free(expected);
				return LOOP_FAIL;
			}
			if (count > 0)
				sent += (size_t)count;
		}

		/* Reads what has come back; a raw line gives up after a tenth of a second. */
		want = bytes - got;
		if (want > LOOP_READ_CHUNK)
			want = LOOP_READ_CHUNK;
		count = read(descriptor, received + got, want);
		if (count < 0 && errno != EINTR && errno != EAGAIN) {
			snprintf(detail, size, "read failed after %lu bytes: %s", (unsigned long)got, strerror(errno));
			free(received);
			free(expected);
			return LOOP_FAIL;
		}
		if (count > 0)
			got += (size_t)count;

		/* Gives up when the time is gone. */
		status = now_milliseconds(&now);
		if (status != 0) {
			snprintf(detail, size, "clock_gettime failed: %s", strerror(errno));
			free(received);
			free(expected);
			return LOOP_FAIL;
		}
		if (now - start > limit)
			break;
	}

	/* Compares what came back with what was sent, as far as it came. */
	compared = got;
	mismatch = pattern_compare(expected, received, compared);
	if (mismatch >= 0) {
		pattern_format_window(window, sizeof(window), expected, bytes, (size_t)mismatch);
		printf("  expected: %s\n", window);
		pattern_format_window(window, sizeof(window), received, got, (size_t)mismatch);
		printf("  received: %s\n", window);
		snprintf(detail, size, "%u baud: mismatch at byte %ld of %lu", (unsigned)baud, mismatch, (unsigned long)bytes);
		free(received);
		free(expected);
		return LOOP_FAIL;
	}

	/* Reports bytes that never came. */
	if (got < bytes) {
		snprintf(detail, size, "%u baud: timeout after %u s, %lu of %lu bytes came back", (unsigned)baud, limit_seconds, (unsigned long)got, (unsigned long)bytes);
		free(received);
		free(expected);
		return LOOP_FAIL;
	}

	/* Succeeded: every byte matched. */
	snprintf(detail, size, "%u baud: %lu bytes match", (unsigned)baud, (unsigned long)bytes);
	free(received);
	free(expected);
	return LOOP_PASS;
}

/*
 * Opens the port, sets it to a speed and runs the pattern through it.
 *
 * Reports LOOP_PASS, LOOP_FAIL, or LOOP_SKIP when the line refuses the
 * speed; detail describes it.
 */
static enum loop_verdict
loop_at(
	const char *device,
	uint32_t baud,
	size_t bytes,
	unsigned seconds,
	char *detail,
	size_t size)
{
	enum loop_verdict verdict;
	int descriptor;
	int status;

	/* Opens the port. */
	status = open_port(device, &descriptor, detail, size);
	if (status != 0)
		return LOOP_FAIL;

	/* Sets the line up for the speed, and reads it back. */
	verdict = configure(descriptor, baud, 0, 0, detail, size);
	if (verdict != LOOP_PASS) {
		close(descriptor);
		return verdict;
	}

	/* Sends the pattern round. */
	verdict = run_pattern(descriptor, baud, bytes, seconds, detail, size);

	/* Lets go of the port. */
	close(descriptor);

	/* Reports how the run ended. */
	return verdict;
}

/*
 * The loop mode: one run at the speed of the options.
 */
static int
mode_loop(
	const struct loop_options *options)
{
	char detail[LOOP_DETAIL];
	enum loop_verdict verdict;

	/* Runs the pattern at the speed. */
	verdict = loop_at(options->device, options->baud, options->bytes, options->seconds, detail, sizeof(detail));

	/* A single run has no other speed to fall back on: a speed the line refuses is a failure here. */
	if (verdict == LOOP_SKIP)
		verdict = LOOP_FAIL;

	/* Reports the run. */
	return finish("loop", verdict, detail);
}

/*
 * The sweep mode: a short run at every speed in the table.
 *
 * A speed the line does not take is skipped and is not a failure.  The
 * mode fails when a run fails, passes when some run passed and none failed,
 * and is skipped when no speed was taken.
 */
static int
mode_sweep(
	const struct loop_options *options)
{
	char detail[LOOP_DETAIL];
	char summary[LOOP_DETAIL];
	enum loop_verdict verdict;
	enum loop_verdict outcome;
	size_t index;
	unsigned passed;
	unsigned failed;
	unsigned skipped;

	/* Runs each speed and says how it went. */
	passed = 0;
	failed = 0;
	skipped = 0;
	for (index = 0; index < LOOP_SPEED_COUNT; index++) {
		verdict = loop_at(options->device, loop_speeds[index], LOOP_SWEEP_BYTES, options->seconds, detail, sizeof(detail));
		if (verdict == LOOP_PASS) {
			printf("  %u: PASS %s\n", (unsigned)loop_speeds[index], detail);
			passed++;
		} else if (verdict == LOOP_SKIP) {
			printf("  %u: SKIP %s\n", (unsigned)loop_speeds[index], detail);
			skipped++;
		} else {
			printf("  %u: FAIL %s\n", (unsigned)loop_speeds[index], detail);
			failed++;
		}
		fflush(stdout);
	}

	/* Decides the outcome of the whole sweep. */
	if (failed != 0)
		outcome = LOOP_FAIL;
	else if (passed != 0)
		outcome = LOOP_PASS;
	else
		outcome = LOOP_SKIP;

	/* Reports the counts. */
	snprintf(summary, sizeof(summary), "%u passed, %u failed, %u skipped", passed, failed, skipped);
	return finish("sweep", outcome, summary);
}

/*
 * The break mode: sends a break and looks for the mark it leaves.
 */
static int
mode_break(
	const struct loop_options *options)
{
	char detail[LOOP_DETAIL];
	uint8_t received[LOOP_READ_CHUNK];
	enum loop_verdict verdict;
	long long start;
	long long now;
	size_t got;
	ssize_t count;
	long position;
	int descriptor;
	int status;
	int saved_errno;

	/* Opens the port. */
	status = open_port(options->device, &descriptor, detail, sizeof(detail));
	if (status != 0)
		return finish("break", LOOP_FAIL, detail);

	/* Sets the line up with a break marked in the input. */
	verdict = configure(descriptor, options->baud, 1, 0, detail, sizeof(detail));
	if (verdict != LOOP_PASS) {
		close(descriptor);
		return finish("break", verdict, detail);
	}

	/* Drops what is waiting, and sends the break of the default length. */
	tcflush(descriptor, TCIOFLUSH);
	status = tcsendbreak(descriptor, 0);
	if (status != 0) {
		saved_errno = errno;
		snprintf(detail, sizeof(detail), "tcsendbreak not available: %s", strerror(saved_errno));
		close(descriptor);
		return finish("break", LOOP_SKIP, detail);
	}

	/* Reads for a second, whatever comes. */
	status = now_milliseconds(&start);
	if (status != 0) {
		close(descriptor);
		snprintf(detail, sizeof(detail), "clock_gettime failed: %s", strerror(errno));
		return finish("break", LOOP_FAIL, detail);
	}
	got = 0;
	for (;;) {
		count = read(descriptor, received + got, sizeof(received) - got);
		if (count > 0)
			got += (size_t)count;

		/* Stops when the buffer is full or the second has gone. */
		if (got >= sizeof(received))
			break;
		status = now_milliseconds(&now);
		if (status != 0)
			break;
		if (now - start > LOOP_BREAK_READ_MS)
			break;
	}
	close(descriptor);

	/* Looks for the mark of the break in what came. */
	position = pattern_find_break(received, got);
	if (position < 0) {
		snprintf(detail, sizeof(detail), "no break mark in %lu bytes read", (unsigned long)got);
		return finish("break", LOOP_FAIL, detail);
	}

	/* Succeeded: the mark was there. */
	snprintf(detail, sizeof(detail), "break mark at byte %ld", position);
	return finish("break", LOOP_PASS, detail);
}

/*
 * The hangup mode: waits for the adapter to be unplugged.
 *
 * The line is read the way a blocked reader does; a read that ends with 0
 * or an error is what an unplugged adapter gives.
 */
static int
mode_hangup(
	const struct loop_options *options)
{
	char detail[LOOP_DETAIL];
	uint8_t received[LOOP_READ_CHUNK];
	struct pollfd watch;
	enum loop_verdict verdict;
	long long start;
	long long now;
	ssize_t count;
	unsigned elapsed;
	int descriptor;
	int status;
	int ready;
	int saved_errno;

	/* Opens the port. */
	status = open_port(options->device, &descriptor, detail, sizeof(detail));
	if (status != 0)
		return finish("hangup", LOOP_FAIL, detail);

	/* Sets the line up so that a read waits for a byte. */
	verdict = configure(descriptor, options->baud, 0, 1, detail, sizeof(detail));
	if (verdict != LOOP_PASS) {
		close(descriptor);
		return finish("hangup", verdict, detail);
	}

	/* Asks the person to unplug the adapter. */
	printf("serial-loop: unplug the adapter now (waiting up to %u s)\n", (unsigned)LOOP_HANGUP_SECONDS);
	fflush(stdout);

	/* Waits a second at a time for the line to become readable or hung up, and reads. */
	status = now_milliseconds(&start);
	if (status != 0) {
		close(descriptor);
		snprintf(detail, sizeof(detail), "clock_gettime failed: %s", strerror(errno));
		return finish("hangup", LOOP_FAIL, detail);
	}
	watch.fd = descriptor;
	watch.events = POLLIN;
	watch.revents = 0;
	for (;;) {
		ready = poll(&watch, 1, (int)LOOP_MILLISECONDS);
		if (ready < 0 && errno != EINTR) {
			snprintf(detail, sizeof(detail), "poll failed: %s", strerror(errno));
			close(descriptor);
			return finish("hangup", LOOP_FAIL, detail);
		}

		/* Reads what made the line ready: an unplugged adapter ends the read with 0 or an error. */
		if (ready > 0) {
			count = read(descriptor, received, sizeof(received));
			saved_errno = errno;
			if (count == 0 || (count < 0 && saved_errno != EINTR && saved_errno != EAGAIN)) {
				status = now_milliseconds(&now);
				if (status != 0)
					now = start;
				elapsed = (unsigned)((now - start) / LOOP_MILLISECONDS);
				if (count == 0)
					snprintf(detail, sizeof(detail), "read returned 0 after %u s", elapsed);
				else
					snprintf(detail, sizeof(detail), "read failed (%s) after %u s", strerror(saved_errno), elapsed);
				close(descriptor);
				return finish("hangup", LOOP_PASS, detail);
			}
		}

		/* Gives up when the adapter has not gone in time. */
		status = now_milliseconds(&now);
		if (status != 0)
			break;
		if (now - start > (long long)LOOP_HANGUP_SECONDS * LOOP_MILLISECONDS)
			break;
	}
	close(descriptor);

	/* The adapter was still there. */
	snprintf(detail, sizeof(detail), "the line was still open after %u s", (unsigned)LOOP_HANGUP_SECONDS);
	return finish("hangup", LOOP_FAIL, detail);
}

/*
 * The info mode: writes what the line is set to.
 */
static int
mode_info(
	const struct loop_options *options)
{
	char detail[LOOP_DETAIL];
	struct termios settings;
	const char *parity;
	unsigned bits;
	int descriptor;
	int status;

	/* Opens the port. */
	status = open_port(options->device, &descriptor, detail, sizeof(detail));
	if (status != 0)
		return finish("info", LOOP_FAIL, detail);

	/* Reads the line's settings. */
	status = tcgetattr(descriptor, &settings);
	if (status != 0) {
		snprintf(detail, sizeof(detail), "tcgetattr failed: %s", strerror(errno));
		close(descriptor);
		return finish("info", LOOP_FAIL, detail);
	}
	close(descriptor);

	/* Works out the data bits. */
	if ((settings.c_cflag & CSIZE) == CS5)
		bits = 5;
	else if ((settings.c_cflag & CSIZE) == CS6)
		bits = 6;
	else if ((settings.c_cflag & CSIZE) == CS7)
		bits = 7;
	else
		bits = 8;

	/* Works out the parity. */
	if ((settings.c_cflag & PARENB) == 0)
		parity = "none";
	else if ((settings.c_cflag & PARODD) != 0)
		parity = "odd";
	else
		parity = "even";

	/* Writes one setting to a line. */
	printf("  speed: %u\n", (unsigned)cfgetospeed(&settings));
	printf("  data bits: %u\n", bits);
	printf("  parity: %s\n", parity);
	printf("  stop bits: %d\n", (settings.c_cflag & CSTOPB) != 0 ? 2 : 1);
	printf("  CLOCAL: %s\n", (settings.c_cflag & CLOCAL) != 0 ? "on" : "off");
	printf("  HUPCL: %s\n", (settings.c_cflag & HUPCL) != 0 ? "on" : "off");
	printf("  CREAD: %s\n", (settings.c_cflag & CREAD) != 0 ? "on" : "off");
	printf("  IXON: %s\n", (settings.c_iflag & IXON) != 0 ? "on" : "off");
	printf("  IXOFF: %s\n", (settings.c_iflag & IXOFF) != 0 ? "on" : "off");

	/* Succeeded: the settings were read. */
	snprintf(detail, sizeof(detail), "%u baud, %u data bits, parity %s", (unsigned)cfgetospeed(&settings), bits, parity);
	return finish("info", LOOP_PASS, detail);
}
