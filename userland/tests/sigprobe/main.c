/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The signal disposition probe (BUG-849): says how the program was started,
 * for each signal it is asked about: its action (default, ignored or a
 * handler) and whether the signal is blocked.  A shell's background command
 * with no job control must start with SIGINT and SIGQUIT ignored and
 * nothing blocked, whether the shell handles them itself or has trapped
 * them before.
 *
 *   sigprobe [SIGNAL ...]   SIGNAL is a name with or without SIG (INT, SIGTERM)
 *
 * With no argument it asks about INT, QUIT, TERM and HUP.  The output is one
 * line, "SIGPROBE INT=ignored QUIT=ignored TERM=default HUP=default", with
 * "+blocked" after a blocked signal's action.  The status is 0, or 2 for a
 * name it does not know.
 */

#include <signal.h>
#include <stdio.h>
#include <string.h>

struct signal_entry {
	const char *name;
	int number;
};

static const struct signal_entry signal_entries[] = {
	{"HUP", SIGHUP},   {"INT", SIGINT},   {"QUIT", SIGQUIT},
	{"TERM", SIGTERM}, {"PIPE", SIGPIPE}, {"ALRM", SIGALRM},
	{"USR1", SIGUSR1}, {"USR2", SIGUSR2}, {"CHLD", SIGCHLD},
	{"TSTP", SIGTSTP}, {"TTIN", SIGTTIN}, {"TTOU", SIGTTOU},
};

static int signal_number(const char *name);
static void report(const char *name, int number, const sigset_t *blocked);

/* Prints the disposition of each signal asked about. */
int
main(
	int argc,
	char **argv)
{
	static const char *const defaults[] = {"INT", "QUIT", "TERM", "HUP"};
	const char *const *names;
	sigset_t blocked;
	int count;
	int index;
	int number;
	int status;

	/* The signals asked about, or the usual four. */
	names = (const char *const *)(argv + 1);
	count = argc - 1;
	if (count == 0) {
		names = defaults;
		count = 4;
	}

	/* The mask the program started with. */
	sigemptyset(&blocked);
	(void)sigprocmask(SIG_BLOCK, NULL, &blocked);

	/* One line, one word for each signal. */
	status = 0;
	printf("SIGPROBE");
	for (index = 0; index < count; index++) {
		number = signal_number(names[index]);
		if (number == 0) {
			printf(" %s=unknown", names[index]);
			status = 2;
			continue;
		}
		report(names[index], number, &blocked);
	}
	printf("\n");

	/* Succeeded: the dispositions are printed. */
	return status;
}

/* Returns the number of a signal named with or without SIG, or 0. */
static int
signal_number(
	const char *name)
{
	size_t index;

	if (strncmp(name, "SIG", 3) == 0)
		name += 3;
	for (index = 0; index < sizeof(signal_entries) / sizeof(signal_entries[0]); index++) {
		if (strcmp(signal_entries[index].name, name) == 0)
			return signal_entries[index].number;
	}
	return 0;
}

/* Prints one signal's action and whether it is blocked. */
static void
report(
	const char *name,
	int number,
	const sigset_t *blocked)
{
	struct sigaction action;
	const char *kind;
	int is_blocked;

	memset(&action, 0, sizeof(action));
	if (sigaction(number, NULL, &action) != 0) {
		printf(" %s=error", name);
		return;
	}
	if (action.sa_handler == SIG_DFL)
		kind = "default";
	else if (action.sa_handler == SIG_IGN)
		kind = "ignored";
	else
		kind = "handler";
	is_blocked = sigismember(blocked, number) == 1;
	printf(" %s=%s%s", name, kind, is_blocked ? "+blocked" : "");
}
