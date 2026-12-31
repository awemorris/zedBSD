/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The stand-in of /usr/sbin/passkey for tests/sudo-passkey-host-test.c.  It
 * notes what it was started with (FAKE_DIR/facts), its request
 * (FAKE_DIR/request-OP) and its process ID, then does the steps of
 * FAKE_DIR/script-OP, OP being the request's first line.  A run that finds
 * FAKE_DIR/script-OP-first not empty does that one's steps instead and
 * empties it, so the next run is answered differently:
 *
 *   w TEXT   writes TEXT and a line end      p TEXT  writes TEXT alone
 *   z        writes a NUL byte               b N     writes N bytes of 'a'
 *   s MS     sleeps                          x N     exits with N
 *   h        waits for ever                  t       ignores SIGTERM
 *   e        exits with 0 on SIGTERM         c       closes its answer
 *   g        starts a child that waits for ever, its ID in FAKE_DIR/grandchild
 *
 * It runs with an empty environment, so FAKE_DIR is compiled in.
 */

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

static void note_facts(const char *zero);
static void note(const char *name, const char *text, size_t length, const char *mode);
static void pause_for(long milliseconds);
static FILE *first_script(const char *op);
static void leave(int number);

int
main(int argc, char **argv)
{
	char request[8192];
	char path[4096];
	char op[64];
	char line[256];
	char number[32];
	FILE *script;
	ssize_t amount;
	size_t length;
	size_t count;
	long value;
	pid_t child;

	(void)argc;
	note_facts(argv[0]);

	/* The whole request. */
	length = 0U;
	for (;;) {
		amount = read(0, request + length, sizeof(request) - 1U - length);
		if (amount <= 0)
			break;
		length += (size_t)amount;
	}
	request[length] = '\0';
	count = strcspn(request, "\n");
	if (count >= sizeof(op))
		count = sizeof(op) - 1U;
	memcpy(op, request, count);
	op[count] = '\0';
	(void)snprintf(path, sizeof(path), "request-%s", op);
	note(path, request, length, "w");
	(void)snprintf(number, sizeof(number), "%ld\n", (long)getpid());
	note("pids", number, strlen(number), "a");

	/* Its script's steps, a first run's own when there is one. */
	script = first_script(op);
	if (script == NULL) {
		(void)snprintf(path, sizeof(path), "%s/script-%s", FAKE_DIR, op);
		script = fopen(path, "r");
	}
	if (script == NULL)
		return 3;
	while (fgets(line, sizeof(line), script) != NULL) {
		line[strcspn(line, "\n")] = '\0';
		value = line[1] == ' ' ? atol(line + 2) : 0;
		if (line[0] == 'w') {
			(void)!write(1, line + 2, strlen(line + 2));
			(void)!write(1, "\n", 1U);
		} else if (line[0] == 'p') {
			(void)!write(1, line + 2, strlen(line + 2));
		} else if (line[0] == 'z') {
			(void)!write(1, "", 1U);
		} else if (line[0] == 'b') {
			for (; value > 0; value--)
				(void)!write(1, "a", 1U);
		} else if (line[0] == 's') {
			pause_for(value);
		} else if (line[0] == 'x') {
			return (int)value;
		} else if (line[0] == 't') {
			(void)signal(SIGTERM, SIG_IGN);
		} else if (line[0] == 'e') {
			(void)signal(SIGTERM, leave);
		} else if (line[0] == 'c') {
			(void)close(1);
		} else if (line[0] == 'g') {
			child = fork();
			if (child == 0) {
				(void)close(1);
				for (;;)
					(void)pause();
			}
			(void)snprintf(number, sizeof(number), "%ld\n", (long)child);
			note("grandchild", number, strlen(number), "w");
		} else if (line[0] == 'h') {
			for (;;)
				(void)pause();
		}
	}
	return 0;
}

/* Writes what the program was started with: the facts the test compares. */
static void
note_facts(const char *zero)
{
	char facts[1024];
	char cwd[256];
	struct sigaction action;
	struct stat null_status;
	struct stat error_status;
	sigset_t held;
	char open_text[256];
	int variables;
	int descriptor;
	int number;
	int changed;
	int blocked;
	int null_two;
	mode_t mask;

	for (variables = 0; environ[variables] != NULL; variables++)
		;
	open_text[0] = '\0';
	for (descriptor = 0; descriptor < 256; descriptor++) {
		if (fcntl(descriptor, F_GETFD) >= 0)
			(void)snprintf(open_text + strlen(open_text), sizeof(open_text) - strlen(open_text), "%d,", descriptor);
	}
	changed = 0;
	blocked = 0;
	(void)sigprocmask(SIG_SETMASK, NULL, &held);
	for (number = 1; number < NSIG; number++) {
		if (sigismember(&held, number) == 1)
			blocked++;
		if (sigaction(number, NULL, &action) != 0)
			continue;
		if (action.sa_handler != SIG_DFL)
			changed++;
	}
	mask = umask(0);
	(void)umask(mask);
	null_two = stat("/dev/null", &null_status) == 0 && fstat(2, &error_status) == 0 && error_status.st_rdev == null_status.st_rdev;
	if (getcwd(cwd, sizeof(cwd)) == NULL)
		cwd[0] = '\0';
	(void)snprintf(facts, sizeof(facts), "argv0=%s env=%d fds=%s cwd=%s leader=%d handlers=%d blocked=%d umask=%03o null2=%d\n",
	    zero, variables, open_text, cwd, getsid(0) == getpid(), changed, blocked, (unsigned)mask, null_two);
	note("facts", facts, strlen(facts), "w");
}

/* Writes a file of FAKE_DIR. */
static void
note(const char *name, const char *text, size_t length, const char *mode)
{
	char path[4096];
	FILE *file;

	(void)snprintf(path, sizeof(path), "%s/%s", FAKE_DIR, name);
	file = fopen(path, mode);
	if (file == NULL)
		return;
	(void)fwrite(text, 1U, length, file);
	(void)fclose(file);
}

/*
 * Takes the script of a first run only: its text is read and the file
 * emptied, so only one run sees it.  Returns NULL when there is none.
 */
static FILE *
first_script(const char *op)
{
	static char text[4096];
	char path[4096];
	FILE *file;
	size_t length;

	(void)snprintf(path, sizeof(path), "%s/script-%s-first", FAKE_DIR, op);
	file = fopen(path, "r");
	if (file == NULL)
		return NULL;
	length = fread(text, 1U, sizeof(text), file);
	(void)fclose(file);
	if (length == 0U)
		return NULL;
	file = fopen(path, "w");
	if (file != NULL)
		(void)fclose(file);
	return fmemopen(text, length, "r");
}

/* Ends with success when told to end. */
static void
leave(int number)
{
	(void)number;
	_exit(0);
}

static void
pause_for(long milliseconds)
{
	struct timespec wait;

	wait.tv_sec = milliseconds / 1000;
	wait.tv_nsec = (milliseconds % 1000) * 1000000L;
	while (nanosleep(&wait, &wait) != 0)
		;
}
