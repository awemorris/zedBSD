/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD login userland command.
 */

#include <grp.h>
#include <pwd.h>
#include <utmpx.h>

#include "passkey-check.h"
#include "verify.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <syslog.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* The search path of the shell: root's has the local sbin too. */
#define LOGIN_PATH_USER	"PATH=/bin:/sbin:/usr/bin:/usr/sbin:/usr/local/bin"
#define LOGIN_PATH_ROOT	LOGIN_PATH_USER ":/usr/local/sbin"

static int read_line(char *buffer, size_t size, int echo);
static void drop_controls(char *name);
static void utmp_fill(struct utmpx *entry, int type, pid_t pid, const char *user, const char *line);
static int sign_in_without_password(const char *name, char *secret, size_t size, struct passwd *account, char *buffer, size_t capacity);

/*
 * Runs the login command.
 */
int
main(
	int argc,
	char **argv)
{
	int function_result;
	int verified;
	const char *shell;
	char name[64], password[256], tty[64];
	struct passwd account;
	char pwbuf[LOGIN_VERIFY_BUFFER];
	pid_t child, waited;
	int status;
	struct utmpx record;
	char *shell_argv[2];
	char *environment[6];
	char home[320], user[96], logname[96];
	int passwordless;

	status = 0;

	/* Handles a failed geteuid operation. */
	if (geteuid() != 0) {
		fprintf(stderr, "login: must be run as root\n");

		/* Reports operation failure. */
		return 1;
	}

	/* The refusals of the password check are logged under login's name. */
	openlog("login", LOG_PID, LOG_AUTH);

	/* Handles a failed ttyname r operation. */
	if (ttyname_r(STDIN_FILENO, tty, sizeof(tty)) != 0)
		strcpy(tty, "/dev/console");

	/* Validates the command-line arguments. */
	if (argc > 1) {
		strncpy(name, argv[1], sizeof(name) - 1U);
		name[sizeof(name) - 1U] = '\0';
	} else {
		/* Asks until a name is given; an empty line only asks again. */
		do {
			printf("login: ");
			fflush(stdout);

			/* Handles the end of the terminal. */
			if (read_line(name, sizeof(name), 1) != 0)
				return 1;
			drop_controls(name);
		} while (name[0] == '\0');
	}

	/* Signs an account without a password in with its Secure PIN or recovery code, any other with its password. */
	passwordless = login_without_password(name);
	if (passwordless) {
		verified = sign_in_without_password(name, password, sizeof(password), &account, pwbuf, sizeof(pwbuf));
		if (verified != 0)
			return 1;
	} else {
		printf("Password: ");
		fflush(stdout);

		/* Handles a failed read line operation. */
		if (read_line(password, sizeof(password), 0) != 0) {
			memset(password, 0, sizeof(password));
			return 1;
		}

		/* Checks the password against shadow, which erases it (verify.c). */
		verified = login_verify(name, password, &account, pwbuf, sizeof(pwbuf));
		memset(password, 0, sizeof(password));
		if (verified != 0) {
			puts("Login incorrect");

			/* Reports operation failure. */
			return 1;
		}
	}

	/* Launch a child process. */
	child = fork();

	/* Checks the child process state. */
	if (child < 0) {
		fprintf(stderr, "login: fork: %s\n", strerror(errno));

		/* Reports operation failure. */
		return 1;
	}

	/* Checks the child process state. */
	if (child == 0) {
		shell = account.pw_shell[0] ?
	account.pw_shell :
	"/bin/sh";

		/* Handles the initgroups condition. */
		if (initgroups(account.pw_name, account.pw_gid) ||
		    setgid(account.pw_gid) ||
		    setuid(account.pw_uid))
			_exit(126);

		/* Handles a failed chdir operation. */
		if (chdir(account.pw_dir) != 0)
			(void)chdir("/");

		snprintf(home, sizeof(home), "HOME=%s", account.pw_dir);
		snprintf(user, sizeof(user), "USER=%s", account.pw_name);
		snprintf(logname, sizeof(logname), "LOGNAME=%s", account.pw_name);

		environment[0] = home;
		environment[1] = user;
		environment[2] = logname;
		environment[3] = account.pw_uid == 0 ? LOGIN_PATH_ROOT : LOGIN_PATH_USER;
		environment[4] = "SHELL=/bin/sh";
		environment[5] = NULL;

		shell_argv[0] = "-sh";
		shell_argv[1] = NULL;

		execve(shell, shell_argv, environment);

		_exit(127);
	}

	utmp_fill(&record, USER_PROCESS, child, account.pw_name, tty);

	(void)pututxline(&record);
	do {
		waited = waitpid(child, &status, 0);
	} while (waited < 0 && errno == EINTR);

	utmp_fill(&record, DEAD_PROCESS, child, "", tty);

	/* The end takes the place of the login's record, which is looked for from the start of the database. */
	setutxent();
	(void)pututxline(&record);

	/* Handles the waited condition. */
	if (waited < 0) {
		fprintf(stderr, "login: waitpid: %s\n", strerror(errno));

		/* Reports operation failure. */
		return 1;
	}

	/* Computes the function result. */
	function_result = WIFEXITED(status) ? WEXITSTATUS(status) : 1;

	/* Returns the computed result. */
	return function_result;
}

/* Supports the read line operation. */
static int
read_line(
	char *buffer,
	size_t size,
	int echo)
{
	ssize_t count;
	struct termios saved, mode;
	size_t used;
	char byte;
	int changed;
	int completed;

	used = 0;
	changed = 0;
	completed = 0;

	/* Handles a failed tcgetattr operation. */
	if (!echo && tcgetattr(STDIN_FILENO, &saved) == 0) {
		mode = saved;
		mode.c_lflag &= ~ECHO;

		/* Handles a failed tcsetattr operation. */
		if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &mode) == 0)
			changed = 1;
	}

	while (used + 1U < size) {
		count = read(STDIN_FILENO, &byte, 1);

		/* Handles the reported system error. */
		if (count < 0 && errno == EINTR)
			continue;

		/* Checks the remaining item count. */
		if (count != 1)
			break;

		/* Classifies the current byte. */
		if (byte == '\r' || byte == '\n') {
			completed = 1;
			break;
		}
		buffer[used++] = byte;
	}
	buffer[used] = '\0';

	/* Handles the changed condition. */
	if (changed) {
		(void)tcsetattr(STDIN_FILENO, TCSAFLUSH, &saved);
		puts("");
	}

	/* Returns the computed result. */
	return completed || used != 0 ? 0 : -1;
}

/* Takes the control characters, such as Ctrl+L, out of a typed name; no name has any. */
static void
drop_controls(
	char *name)
{
	const char *from;
	char *to;

	to = name;

	/* Keeps the other bytes in their order. */
	for (from = name; *from != '\0'; from++) {
		if ((unsigned char)*from >= 0x20 && *from != 0x7f)
			*to++ = *from;
	}
	*to = '\0';
}

/* Supports the utmp fill operation. */
static void
utmp_fill(
	struct utmpx *entry,
	int type,
	pid_t pid,
	const char *user,
	const char *line)
{
	struct timespec now;
	const char *base;

	base = strrchr(line, '/');

	memset(entry, 0, sizeof(*entry));
	entry->ut_type = (int16_t)type;
	entry->ut_pid = pid;

	/* Handles the base availability. */
	if (base != NULL)
		line = base + 1;

	strncpy(entry->ut_line, line, sizeof(entry->ut_line) - 1U);
	strncpy(entry->ut_id, line, sizeof(entry->ut_id));

	/* Handles the user availability. */
	if (user != NULL)
		strncpy(entry->ut_user, user, sizeof(entry->ut_user) - 1U);

	/* Handles a failed clock gettime operation. */
	if (clock_gettime(CLOCK_REALTIME, &now) == 0) {
		entry->ut_tv.tv_sec = now.tv_sec;
		entry->ut_tv.tv_usec = (long)(now.tv_nsec / 1000L);
	}
}

/*
 * Asks an account without a password for its Secure PIN or recovery code, what
 * is typed not shown, and fills account (its strings in buffer) when it is
 * right.  Returns 0, or -1 with why said.
 */
static int
sign_in_without_password(
	const char *name,
	char *secret,
	size_t size,
	struct passwd *account,
	char *buffer,
	size_t capacity)
{
	struct passwd *found;
	const char *said;
	int error;
	int refused;

	/* Asks for it. */
	printf("Secure PIN or recovery code: ");
	fflush(stdout);
	error = read_line(secret, size, 0);
	if (error != 0) {
		explicit_bzero(secret, size);
		return -1;
	}

	/* Looks the account up, then has passkey judge the secret, which erases it. */
	said = NULL;
	found = NULL;
	refused = 1;
	error = getpwnam_r(name, account, buffer, capacity, &found);
	if (error == 0 && found != NULL)
		refused = login_passkey_check(name, account->pw_uid, secret, &said);
	explicit_bzero(secret, size);

	/* A wrong one, or why it cannot be checked. */
	if (refused) {
		if (said == NULL)
			said = "Login incorrect";
		puts(said);
		return -1;
	}

	/* Succeeded: the account may log in. */
	return 0;
}
