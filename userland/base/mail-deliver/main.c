/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD mail delivery helper.
 *
 * The mail reader and sender do not write the mailboxes themselves; they
 * start this helper, which is installed set-user-ID root, and hand it a
 * message on its standard input and the login names to deliver it to as
 * arguments.  The helper decides who sent the message from the real user ID
 * of its caller, which the caller cannot fake, writes the From line of each
 * mailbox itself, and appends the message to /var/mail/<login> under a lock.
 *
 * What a caller can and cannot do through it:
 *
 *  - The sender in the From line is always the caller.  The header fields of
 *    the message, From among them, are the caller's own words and can be
 *    anything, except that the Status and X-Status fields are dropped.
 *  - The mailbox files are made by the helper with root's rights, so the
 *    directory is made sticky, which stops a user from replacing or removing
 *    another user's mailbox.  A user can still make a file in the place of
 *    another user's mailbox before it exists; the helper then refuses to
 *    deliver (and the reader refuses to read it).  That refusal cannot be
 *    avoided without a way to stop one user from naming a file for another.
 *  - A mailbox is delivered to only if it belongs to its recipient with the
 *    mode exactly 0600 and has one name.  The mode is not repaired.
 *
 * Before anything is read or written, the helper closes what its caller can
 * reach.  The caller started it and shares its real user ID, so the caller
 * could otherwise send it signals, set timers and resource limits for it, or
 * leave signals pending across the exec, and stop or cut it short half way
 * through a mailbox.
 *
 * The environment is not used at all; the spool directory is fixed when the
 * program is built.
 */

#include "userland/base/mail-deliver/deliver.h"

#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#ifndef MAIL_DELIVER_SPOOL_DIR
#define MAIL_DELIVER_SPOOL_DIR "/var/mail"
#endif

/* The mode of the spool directory: everybody may make a mailbox in it, nobody may remove another's. */
#define SPOOL_MODE 01777

/*
 * One person a message is delivered to.
 *
 * The recipients are found and checked before the first delivery, so that a
 * mistake in any name delivers to nobody.
 */
struct recipient {
	const char *name;
	uid_t uid;
	gid_t gid;
};

/*
 * The environment the program runs with: none.
 *
 * The program points environ here so that nothing in the caller's
 * environment (the time zone among it) can change what it does.
 */
static char *empty_environment[1] = { NULL };

extern char **environ;

static int block_signals(void);
static int close_privilege_boundary(int privileged);
static int restore_signal_handling(void);
static int clear_timers(void);
static void raise_limits(void);
static int fill_standard_descriptors(void);
static void sender_name(uid_t sender_uid, char *name, size_t size);
static int check_recipients(int count, struct recipient *recipients, uid_t effective_uid);
static int read_message(char **message, size_t *length);
static int open_spool(int privileged);

/*
 * Runs the mail delivery helper.
 *
 * Returns 0 if every recipient got the message, 1 if any failed, and 2 for
 * a wrong command line.
 */
int
main(
	int argc,
	char **argv)
{
	struct recipient *recipients;
	char sender[DELIVER_LOGIN_MAX + 1 + 16];
	char *message;
	char *form;
	size_t message_length;
	size_t form_length;
	enum deliver_error delivered;
	uid_t sender_uid;
	uid_t effective_uid;
	time_t now;
	int count;
	int index;
	int other;
	int duplicate;
	int same;
	int spool;
	int failed;
	int status;
	int privileged;

	/* Blocks every signal, first of all, so that none the caller left pending can arrive. */
	status = block_signals();
	if (status != 0) {
		fprintf(stderr, "mail-deliver: cannot set up privileges\n");
		return 1;
	}

	/* Takes who sent the message from the real user ID, which the caller cannot choose. */
	sender_uid = getuid();
	effective_uid = geteuid();
	privileged = 0;
	if (effective_uid == 0)
		privileged = 1;

	/* Closes the caller's way to the process. */
	status = close_privilege_boundary(privileged);
	if (status != 0) {
		fprintf(stderr, "mail-deliver: cannot set up privileges\n");
		return 1;
	}

	/* Gives the files made from now on no access for the group and others, and drops the environment. */
	umask(077);
	environ = empty_environment;

	/* Makes sure that the standard descriptors are open, so that no mailbox is ever opened as one. */
	status = fill_standard_descriptors();
	if (status != 0)
		return 1;

	/* Refuses a command line with no login names. */
	if (argc < 2) {
		fprintf(stderr, "usage: mail-deliver login...\n");
		return 2;
	}

	/* Refuses a command line that has an option, of which there are none. */
	for (index = 1;
	     index < argc;
	     index++) {
		if (argv[index][0] == '-') {
			fprintf(stderr, "usage: mail-deliver login...\n");
			return 2;
		}
	}

	/* Names the sender, in the form a From line can carry. */
	sender_name(sender_uid, sender, sizeof(sender));

	/* Makes room for the recipients. */
	recipients = calloc((size_t)argc, sizeof(*recipients));
	if (recipients == NULL) {
		fprintf(stderr, "mail-deliver: out of memory\n");
		return 1;
	}

	/* Collects the recipients, dropping a name given twice. */
	count = 0;
	for (index = 1;
	     index < argc;
	     index++) {
		/* Looks for the name among those already taken. */
		duplicate = 0;
		for (other = 0;
		     other < count;
		     other++) {
			same = strcmp(recipients[other].name, argv[index]);
			if (same == 0)
				duplicate = 1;
		}

		/* Leaves out a name given before. */
		if (duplicate)
			continue;

		/* Takes the name as a recipient. */
		recipients[count].name = argv[index];
		count++;
	}

	/* Checks every recipient before delivering to any. */
	status = check_recipients(count, recipients, effective_uid);
	if (status != 0)
		return 1;

	/* Reads the message, at most the largest the helper accepts. */
	status = read_message(&message, &message_length);
	if (status != 0)
		return 1;

	/* Makes the form of the message once, with one time for every mailbox. */
	now = time(NULL);
	form_length = deliver_format(sender, now, message, message_length, NULL, 0);
	form = malloc(form_length);
	if (form == NULL) {
		fprintf(stderr, "mail-deliver: out of memory\n");
		return 1;
	}

	/* Writes the form into the memory made for it. */
	deliver_format(sender, now, message, message_length, form, form_length);
	free(message);

	/* Opens the spool directory, which every delivery is made in. */
	spool = open_spool(privileged);
	if (spool < 0)
		return 1;

	/* Delivers to each recipient and reports each failure. */
	failed = 0;
	for (index = 0;
	     index < count;
	     index++) {
		/* Appends the message to this recipient's mailbox. */
		delivered = deliver_one(spool, recipients[index].name, recipients[index].uid, recipients[index].gid, form, form_length);
		if (delivered == DELIVER_OK)
			continue;

		/* Says why the mailbox did not get the message, in the one line the sender sees. */
		if (delivered == DELIVER_UNSAFE) {
			fprintf(stderr, "mail-deliver: %s: mailbox is unsafe\n", recipients[index].name);
		} else if (delivered == DELIVER_PARTIAL) {
			fprintf(stderr, "mail-deliver: %s: %s; mailbox may hold a partial message\n", recipients[index].name, strerror(errno));
		} else {
			fprintf(stderr, "mail-deliver: %s: %s\n", recipients[index].name, strerror(errno));
		}

		/* Remembers the failure for the exit status. */
		failed = 1;
	}

	/* Reports whether every delivery succeeded. */
	if (failed)
		return 1;

	/* Succeeded: every recipient has the message. */
	return 0;
}

/* Blocks every signal that can be blocked, until the program ends. */
static int
block_signals(void)
{
	sigset_t everything;
	int status;

	/* Gathers every signal but the two that cannot be blocked. */
	sigfillset(&everything);
	sigdelset(&everything, SIGKILL);
	sigdelset(&everything, SIGSTOP);

	/* Blocks them. */
	status = sigprocmask(SIG_SETMASK, &everything, NULL);
	if (status != 0)
		return -1;

	/* Succeeded: no signal is delivered to the program any more. */
	return 0;
}

/*
 * Takes away what the caller could use to reach the process.
 *
 * With root's effective user ID, setuid(0) makes the real and saved user IDs
 * root's too, so the caller (whose ID they were) is no longer allowed to send
 * the process a signal.  Resource limits and timers the caller set before the
 * exec, and signal handling that was inherited, are put back to what a program
 * that does not expect them needs.  Without root's rights the limits are
 * raised as far as they can be and the rest is the same, because a failed
 * delivery then harms only the caller's own mailbox.
 */
static int
close_privilege_boundary(
	int privileged)
{
	struct rlimit limit;
	int status;

	/* Becomes root completely, so that the caller's user ID is nowhere in the process. */
	if (privileged) {
		status = setuid(0);
		if (status != 0)
			return -1;

		/* Lifts the file size and CPU time limits the caller may have set. */
		limit.rlim_cur = RLIM_INFINITY;
		limit.rlim_max = RLIM_INFINITY;
		status = setrlimit(RLIMIT_FSIZE, &limit);
		if (status != 0)
			return -1;

		/* Lifts the CPU time limit as well. */
		status = setrlimit(RLIMIT_CPU, &limit);
		if (status != 0)
			return -1;
	} else {
		raise_limits();
	}

	/* Stops the timers the caller may have started. */
	status = clear_timers();
	if (status != 0)
		return -1;

	/* Puts the handling of every signal back to its default, then ignores the two the writes need ignored. */
	status = restore_signal_handling();
	if (status != 0)
		return -1;

	/* Succeeded: the caller has no hold on the process. */
	return 0;
}

/* Puts every signal's handling to the default, then ignores SIGXFSZ and SIGPIPE. */
static int
restore_signal_handling(void)
{
	struct sigaction action;
	int number;
	int status;

	/* Starts from the default handling with no flags and nothing blocked. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = SIG_DFL;
	sigemptyset(&action.sa_mask);

	/* Sets every signal there is, passing over the numbers that name no signal. */
	for (number = 1;
	     number < NSIG;
	     number++) {
		if (number == SIGKILL || number == SIGSTOP)
			continue;

		/* Sets this signal's handling, which fails with EINVAL for a number that is no signal. */
		status = sigaction(number, &action, NULL);
		if (status != 0 && errno != EINVAL)
			return -1;
	}

	/*
	 * Lets a write beyond a file size limit and a write to a closed pipe
	 * fail with an error, which the delivery cuts back, in place of
	 * ending the program half way.
	 */
	action.sa_handler = SIG_IGN;
	status = sigaction(SIGXFSZ, &action, NULL);
	if (status != 0)
		return -1;

	/* Ignores a write to a closed pipe in the same way. */
	status = sigaction(SIGPIPE, &action, NULL);
	if (status != 0)
		return -1;

	/* Succeeded: signals are handled as the program expects. */
	return 0;
}

/* Stops the real, virtual and profiling interval timers. */
static int
clear_timers(void)
{
	struct itimerval stopped;
	int status;

	/* Describes a timer that is off. */
	memset(&stopped, 0, sizeof(stopped));

	/* Turns each of the three off. */
	status = setitimer(ITIMER_REAL, &stopped, NULL);
	if (status != 0)
		return -1;

	/* Turns off the timer that counts the process's own CPU time. */
	status = setitimer(ITIMER_VIRTUAL, &stopped, NULL);
	if (status != 0)
		return -1;

	/* Turns off the timer that counts the process's and the system's CPU time. */
	status = setitimer(ITIMER_PROF, &stopped, NULL);
	if (status != 0)
		return -1;

	/* Succeeded: no timer can fire. */
	return 0;
}

/* Raises the file size and CPU time limits to their hard limits, where that is allowed. */
static void
raise_limits(void)
{
	struct rlimit limit;
	int status;

	/* Raises the file size limit. */
	status = getrlimit(RLIMIT_FSIZE, &limit);
	if (status == 0) {
		limit.rlim_cur = limit.rlim_max;
		setrlimit(RLIMIT_FSIZE, &limit);
	}

	/* Raises the CPU time limit. */
	status = getrlimit(RLIMIT_CPU, &limit);
	if (status == 0) {
		limit.rlim_cur = limit.rlim_max;
		setrlimit(RLIMIT_CPU, &limit);
	}
}

/* Opens the null device on each standard descriptor that is closed. */
static int
fill_standard_descriptors(void)
{
	int descriptor;
	int opened;
	int status;

	/* Looks at descriptors 0, 1 and 2 in order, so that the null device lands on the one that is missing. */
	for (descriptor = 0;
	     descriptor <= 2;
	     descriptor++) {
		/* Leaves a descriptor that is open. */
		status = fcntl(descriptor, F_GETFD);
		if (status >= 0)
			continue;

		/* Leaves a descriptor that fails for a reason other than being closed. */
		if (errno != EBADF)
			continue;

		/* Opens the null device, which takes the lowest closed number. */
		opened = open("/dev/null", O_RDWR);
		if (opened < 0)
			return -1;

		/* Gives back a descriptor that landed above the standard three. */
		if (opened > 2)
			close(opened);
	}

	/* Succeeded: descriptors 0, 1 and 2 are open. */
	return 0;
}

/*
 * Names the sender for the From line.
 *
 * The name is the login of the real user ID.  A user without a login, or
 * with a name that would break the From line (a space, say), is "uid<n>".
 * The login that the terminal or the environment claims is never used.
 */
static void
sender_name(
	uid_t sender_uid,
	char *name,
	size_t size)
{
	struct passwd *entry;
	int name_ok;
	int valid;

	/* Looks the login up by the user ID. */
	entry = getpwuid(sender_uid);
	valid = 0;
	if (entry != NULL && entry->pw_name != NULL) {
		name_ok = deliver_name_valid(entry->pw_name);
		if (name_ok)
			valid = 1;
	}

	/* Takes the login if it is one a From line can carry. */
	if (valid) {
		snprintf(name, size, "%s", entry->pw_name);
		return;
	}

	/* Falls back on the number. */
	snprintf(name, size, "uid%lu", (unsigned long)sender_uid);
}

/*
 * Finds and checks every recipient.
 *
 * Each name must be a login name this program delivers to and a user of the
 * system.  When the program is not root it can make a file only for its own
 * user, so any other recipient is refused (a file in another user's name
 * must not be made with the caller's rights).  Every mistake is reported
 * before the program stops, and then nobody gets the message.
 */
static int
check_recipients(
	int count,
	struct recipient *recipients,
	uid_t effective_uid)
{
	struct passwd *entry;
	int name_ok;
	int index;
	int failed;

	/* Checks the recipients one by one and reports each mistake. */
	failed = 0;
	for (index = 0;
	     index < count;
	     index++) {
		/* Finds the user, if the name is one the helper delivers to at all. */
		entry = NULL;
		name_ok = deliver_name_valid(recipients[index].name);
		if (name_ok)
			entry = getpwnam(recipients[index].name);

		/* Reports a name that is no user. */
		if (entry == NULL) {
			fprintf(stderr, "mail-deliver: %s: no such user\n", recipients[index].name);
			failed = 1;
			continue;
		}

		/* Remembers whom the mailbox is to belong to. */
		recipients[index].uid = entry->pw_uid;
		recipients[index].gid = entry->pw_gid;

		/* Refuses to make a file for another user without root's rights. */
		if (effective_uid != 0 && entry->pw_uid != effective_uid) {
			fprintf(stderr, "mail-deliver: %s: not running as root\n", recipients[index].name);
			failed = 1;
		}
	}

	/* Reports whether every recipient is fit. */
	if (failed)
		return -1;

	/* Succeeded: every recipient is one to deliver to. */
	return 0;
}

/*
 * Reads the message from the standard input into memory.
 *
 * One byte more than the largest message is read, to tell a message of
 * exactly the largest size from a larger one; the rest is not read.
 */
static int
read_message(
	char **message,
	size_t *length)
{
	char *data;
	char *grown;
	size_t capacity;
	size_t used;
	size_t wanted;
	ssize_t got;

	/* Starts with a small buffer. */
	capacity = 65536;
	used = 0;
	data = malloc(capacity);
	if (data == NULL) {
		fprintf(stderr, "mail-deliver: out of memory\n");
		return -1;
	}

	/* Reads until the end of the input or one byte over the limit. */
	for (;;) {
		/* Makes room, doubling but never past the limit and the extra byte. */
		if (used == capacity) {
			wanted = capacity * 2;
			if (wanted > DELIVER_MESSAGE_MAX + 1)
				wanted = DELIVER_MESSAGE_MAX + 1;

			/* Grows the buffer. */
			grown = realloc(data, wanted);
			if (grown == NULL) {
				fprintf(stderr, "mail-deliver: out of memory\n");
				free(data);
				return -1;
			}

			/* Takes the larger buffer. */
			data = grown;
			capacity = wanted;
		}

		/* Reads what the standard input has. */
		got = read(STDIN_FILENO, data + used, capacity - used);
		if (got < 0) {
			/* Reads again after an interrupt. */
			if (errno == EINTR)
				continue;

			/* Reports a failure to read. */
			fprintf(stderr, "mail-deliver: cannot read the message: %s\n", strerror(errno));
			free(data);
			return -1;
		}

		/* Ends at the end of the input. */
		if (got == 0)
			break;

		/* Counts what was read. */
		used += (size_t)got;

		/* Stops at one byte over the limit. */
		if (used > DELIVER_MESSAGE_MAX) {
			fprintf(stderr, "mail-deliver: message too large\n");
			free(data);
			return -1;
		}
	}

	/* Hands the message over. */
	*message = data;
	*length = used;

	/* Succeeded: the whole message is in memory. */
	return 0;
}

/*
 * Opens the spool directory, making it first if root finds it missing.
 *
 * The directory is not followed through a link.  Root only delivers into a
 * directory that root owns and that is sticky: a directory owned by another
 * user would let that user replace any mailbox.
 */
static int
open_spool(
	int privileged)
{
	struct stat info;
	int descriptor;
	int status;

	/* Opens the directory. */
	descriptor = open(MAIL_DELIVER_SPOOL_DIR, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (descriptor < 0 && errno == ENOENT && privileged) {
		/* An upgraded system may not have it yet; makes it the way the system makes it. */
		status = mkdir(MAIL_DELIVER_SPOOL_DIR, SPOOL_MODE);
		if (status != 0 && errno != EEXIST) {
			fprintf(stderr, "mail-deliver: %s: %s\n", MAIL_DELIVER_SPOOL_DIR, strerror(errno));
			return -1;
		}

		/* Sets the mode the umask took from the directory this call made, and its owner. */
		if (status == 0) {
			chmod(MAIL_DELIVER_SPOOL_DIR, SPOOL_MODE);
			chown(MAIL_DELIVER_SPOOL_DIR, 0, 0);
		}

		/* Opens the directory, which another delivery may have made first. */
		descriptor = open(MAIL_DELIVER_SPOOL_DIR, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	}

	/* Reports a directory that cannot be opened. */
	if (descriptor < 0) {
		fprintf(stderr, "mail-deliver: %s: %s\n", MAIL_DELIVER_SPOOL_DIR, strerror(errno));
		return -1;
	}

	/* As root, refuses a directory that is not root's and sticky. */
	if (privileged) {
		status = fstat(descriptor, &info);
		if (status != 0) {
			fprintf(stderr, "mail-deliver: %s: %s\n", MAIL_DELIVER_SPOOL_DIR, strerror(errno));
			close(descriptor);
			return -1;
		}

		/* Refuses a directory of another user, or one in which a user could replace another's mailbox. */
		if (info.st_uid != 0 || (info.st_mode & S_ISVTX) == 0) {
			fprintf(stderr, "mail-deliver: %s: unsafe spool directory\n", MAIL_DELIVER_SPOOL_DIR);
			close(descriptor);
			return -1;
		}
	}

	/* Succeeded: the spool directory is open. */
	return descriptor;
}
