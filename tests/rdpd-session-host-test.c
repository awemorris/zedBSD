/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the start of an rdpd session (userland/desktop/rdpd/session.c):
 * the compositor finds its control socket, its seat socket and its channel at
 * the numbers it is told, whatever numbers rdpd had them at.
 *
 *   sh tests/rdpd-session-host-test.sh OUTDIR
 */

#include "userland/desktop/rdpd/session.c"

#include <sys/stat.h>

/* The highest number a descriptor is given in the test. */
#define NUMBER_LAST	8

/* The number of checks and of those that failed. */
static unsigned checks;
static unsigned failures;

static void check(int ok, const char *test, const char *what);
static ino_t put_pipe(int number);
static int is_pipe(int fd, ino_t wanted);
static int place(int rdp, int control, int seat);
static void test_descriptors(void);

/* Records one check, and says so when it failed. */
static void
check(
	int ok,
	const char *test,
	const char *what)
{
	checks++;
	if (ok)
		return;

	/* A failed check is counted and named. */
	failures++;
	printf("FAIL %s: %s\n", test, what);
}

/* Puts a new pipe's end at the number, closed on exec, and says which pipe it is. */
static ino_t
put_pipe(
	int number)
{
	struct stat status;
	int ends[2];
	int placed;
	int error;

	/* The pipe's own ends are out of the way of the numbers of the test. */
	error = pipe(ends);
	if (error != 0)
		_exit(9);

	/* Puts the reading end at the number. */
	placed = dup3(ends[0], number, O_CLOEXEC);
	error = fstat(ends[0], &status);
	if (placed != number || error != 0)
		_exit(9);

	/* Only the end at the number stays. */
	close(ends[0]);
	close(ends[1]);

	/* Succeeded: the pipe is known by its inode. */
	return status.st_ino;
}

/* Tells whether the descriptor is the pipe and stays open across exec. */
static int
is_pipe(
	int fd,
	ino_t wanted)
{
	struct stat status;
	int error;
	int flags;

	/* A closed descriptor is no pipe. */
	error = fstat(fd, &status);
	if (error != 0)
		return 0;

	/* Another file took its place. */
	if (status.st_ino != wanted)
		return 0;

	/* The compositor would not get it. */
	flags = fcntl(fd, F_GETFD);
	if (flags != 0)
		return 0;

	/* Succeeded: the pipe is there. */
	return 1;
}

/*
 * Places descriptors that start at the three numbers (-1 for one that is not
 * given), in a process of its own.  Returns 0 when each one arrived.
 */
static int
place(
	int rdp,
	int control,
	int seat)
{
	ino_t rdp_pipe;
	ino_t control_pipe;
	ino_t seat_pipe;
	pid_t pid;
	int filler;
	int status;
	int number;
	int there;
	int error;

	/* The descriptors of this process are left alone. */
	pid = fork();
	if (pid != 0) {
		status = -1;
		(void)waitpid(pid, &status, 0);

		/* The child's exit status, which is 0 for success. */
		return status;
	}

	/* Fills the low numbers, so that the pipes are made above them. */
	for (;;) {
		filler = open("/dev/null", O_RDONLY);
		if (filler < 0 || filler > NUMBER_LAST)
			break;
	}

	/* Puts the three where the test wants them, and frees the rest. */
	control_pipe = 0;
	seat_pipe = 0;
	rdp_pipe = put_pipe(rdp);
	if (control >= 0)
		control_pipe = put_pipe(control);

	/* The seat, likewise. */
	if (seat >= 0)
		seat_pipe = put_pipe(seat);

	/* Every number that is none of theirs is free. */
	for (number = 3; number <= NUMBER_LAST; number++) {
		if (number != rdp && number != control && number != seat)
			close(number);
	}

	/* Places them. */
	error = session_place_fds(&rdp, control, seat);
	if (error != 0)
		_exit(1);

	/* The channel is where it is said to be, past the two fixed numbers. */
	there = is_pipe(rdp, rdp_pipe);
	if (!there || rdp <= 4)
		_exit(2);

	/* The control socket is at 3. */
	there = is_pipe(3, control_pipe);
	if (control >= 0 && !there)
		_exit(3);

	/* The seat socket is at 4. */
	there = is_pipe(4, seat_pipe);
	if (seat >= 0 && !there)
		_exit(4);

	/* Succeeded: all of them arrived. */
	_exit(0);
}

/* Every order of the three at 3 and above, with each of the two optional ones or without. */
static void
test_descriptors(void)
{
	char what[64];
	int rdp;
	int control;
	int seat;
	int status;

	/* The number 2 stands for a descriptor that is not given. */
	for (rdp = 3; rdp <= NUMBER_LAST; rdp++) {
		for (control = 2; control <= NUMBER_LAST; control++) {
			for (seat = 2; seat <= NUMBER_LAST; seat++) {
				/* Two of them cannot have one number. */
				if (control == rdp || seat == rdp)
					continue;

				/* Nor can the control socket and the seat, when both are given. */
				if (control == seat && control != 2)
					continue;

				/* Places them in a process of its own. */
				(void)snprintf(what, sizeof(what), "channel %d control %d seat %d", rdp, control, seat);
				status = place(rdp, control == 2 ? -1 : control, seat == 2 ? -1 : seat);
				check(status == 0, "descriptors", what);
			}
		}
	}
}

/*
 * Runs the checks and reports.
 */
int
main(void)
{
	test_descriptors();
	printf("rdpd-session: %u checks, %u failures\n", checks, failures);
	if (failures != 0U) {
		printf("rdpd-session: FAIL\n");
		return 1;
	}

	/* Succeeded is told only when no check failed. */
	printf("rdpd-session: PASS\n");

	/* Succeeded: all checks held. */
	return 0;
}
