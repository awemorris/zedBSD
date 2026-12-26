/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * sudo: runs a command as root, or as another user, for a member of the wheel
 * group who gives the member's own password.
 *
 *   sudo [-bEHnS] [-g group] [-p prompt] [-u user] [VAR=value] command [argument ...]
 *   sudo ... -s [command [argument ...]]   the target's shell
 *   sudo ... -i [command [argument ...]]   the target's login shell, in its home
 *   sudo -l [command [argument ...]]       what may be run
 *   sudo -v                                authenticate, and remember it
 *   sudo -k | -K                           forget this session's, or all
 *
 * The rule, without a sudoers file: root, and the members of the group wheel
 * (their primary group, or named in it), may run any command as any user;
 * nobody else may.  A member gives the member's own password, from the
 * terminal (three tries) or with -S from standard input; a locked or expired
 * account is refused before it is asked.  For five minutes after, the same
 * session on the same terminal is not asked again (remember.c); the account
 * and the rule are still read every time.  Every refusal and run goes to the
 * system log (auth).
 *
 * The order is fixed: sudo makes itself safe, reads the command line, the
 * caller, the target and the command, then applies the rule, authenticates,
 * writes the log and only then runs the command with the target's IDs and an
 * environment made anew.  A read of the account files that fails refuses.
 * sudo, as root, sees files the caller cannot, so why a command was not taken
 * is said only after the rule allows the caller: someone else is told the same
 * words after the same pause whether the command is there or not.
 *
 * The program is set-user-ID root.  The exit status is the command's, or 1
 * when sudo refuses or fails, 2 for a wrong use.
 */

#include "userland/base/common/account.h"
#include "userland/base/sudo/sudo.h"

#include <errno.h>
#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>
#include <syslog.h>
#include <unistd.h>

/* The pause after a refusal of the rule (seconds). */
#define SUDO_REFUSAL_PAUSE	2U

/* The password's prompt without -p. */
#define SUDO_PROMPT_DEFAULT	"[sudo] password for %p: "

/* The room of the host's name, of a name or a path escaped into a message, and of a reason of the log. */
#define SUDO_HOST_MAX		256U
#define SUDO_MESSAGE_MAX	1024U
#define SUDO_REASON_MAX		512U

/* The largest ID "#N" may name: the value above it stands for no ID. */
#define SUDO_NUMBER_MOST	4294967294UL

/*
 * One run of sudo: what was asked, who asks, for whom and what, and the line
 * of the log as far as it is known.  It lives as long as the process; its
 * buffers hold the strings the other members point into.
 */
struct sudo_run {
	struct sudo_options options;
	struct sudo_error wrong;
	struct sudo_caller caller;
	struct passwd caller_entry;
	struct passwd target_entry;
	struct group group_entry;
	struct sudo_target target;
	struct sudo_command command;
	struct sudo_record record;
	char caller_buffer[SUDO_ACCOUNT_BUFFER];
	char target_buffer[SUDO_ACCOUNT_BUFFER];
	char group_buffer[SUDO_ACCOUNT_BUFFER];
	char caller_number[24];		/* "#UID" until the caller's name is known */
	char terminal[PATH_MAX];
	char directory[PATH_MAX];
	char shell_name[PATH_MAX];	/* the shell's argv[0] */
	char *shell_arguments[4];	/* the shell's name, "-c" and its text */
	char **arguments;		/* the command's argv */
	const char *path;		/* what is run */
	const char *failure_before;	/* why the command was not taken, as say_word takes it */
	const char *failure_word;
	const char *failure_after;
	int state;			/* the caller's shadow line (ACCOUNT_STATE_*) */
};

static struct sudo_run sudo_run;

static int forget_alone(const struct sudo_options *options);
static int memory_key(const struct sudo_caller *caller, struct remember_key *key);
static int forget_session(const struct sudo_caller *caller);
static int caller_find(struct sudo_run *run);
static int target_find(struct sudo_run *run);
static int user_lookup(struct sudo_run *run, const char *word, int *known);
static int group_lookup(struct sudo_run *run, const char *word, int *known);
static int number_read(const char *word, uint32_t *value);
static int command_resolve(struct sudo_run *run);
static int shell_resolve(struct sudo_run *run);
static int command_failed(struct sudo_run *run, const char *before, const char *word, const char *after);
static int rule_check(struct sudo_run *run);
static int identity_check(struct sudo_run *run);
static void list_print(const struct sudo_run *run);
static int command_run(struct sudo_run *run);
static void refuse(struct sudo_run *run, const char *reason);
static void refusal_record(const struct sudo_run *run, struct sudo_record *record);
static void accounts_unreadable(struct sudo_run *run, const char *reason, const char *shown);
static void groups_unreadable(struct sudo_run *run, int error, const char *name);
static void environment_refused(int error, const char *refused);
static void say_word(const char *before, const char *word, const char *after);
static void print_word(const char *word);
static void host_name(char *host, size_t size);
static void print_version(void);
static void usage(FILE *stream);

int
main(
	int argc,
	char **argv)
{
	struct sudo_run *run;
	uid_t effective;
	int forgetting;
	int status;
	int found;
	int error;

	/* A safe process before anything of the caller's is read. */
	run = &sudo_run;
	memset(run, 0, sizeof(*run));
	error = process_prepare(&run->caller);
	if (error != 0) {
		/* Without the set-user-ID bit, sudo cannot become root at all. */
		effective = geteuid();
		if (error == EPERM && effective != 0)
			fprintf(stderr, "sudo: not installed set-user-ID root\n");
		else
			fprintf(stderr, "sudo: cannot set up a safe environment: %s\n", strerror(error));
		return SUDO_FAILED;
	}
	openlog("sudo", LOG_PID, LOG_AUTH);

	/* The command line. */
	error = options_parse(argc, argv, &run->options, &run->wrong);
	if (error != 0) {
		if (run->wrong.text[0] != '\0')
			fprintf(stderr, "sudo: %s\n", run->wrong.text);
		usage(stderr);
		return SUDO_USAGE;
	}

	/* The questions that need nobody's authority. */
	if (run->options.help) {
		usage(stdout);
		return 0;
	}
	if (run->options.version) {
		print_version();
		return 0;
	}

	/* -K, and -k alone, only forget: nothing is read and nobody is asked. */
	forgetting = forget_alone(&run->options);
	if (run->options.remove_all || forgetting) {
		/* Without knowing its terminal, -k cannot tell which memory is this one. */
		if (!run->options.remove_all && run->caller.terminal_error != 0) {
			fprintf(stderr, "sudo: cannot forget the memory: the terminal is not known: %s\n",
			    strerror(run->caller.terminal_error));
			return SUDO_FAILED;
		}
		if (run->options.remove_all)
			error = remember_forget_all(run->caller.uid);
		else
			error = forget_session(&run->caller);

		/* A memory left behind would still stand for the password. */
		if (error != 0) {
			fprintf(stderr, "sudo: cannot forget the memory in /run/sudo: %s\n", strerror(error));
			return SUDO_FAILED;
		}
		return 0;
	}

	/* Who asks. */
	error = caller_find(run);
	if (error != 0)
		return SUDO_FAILED;

	/* For whom. */
	error = target_find(run);
	if (error != 0)
		return SUDO_FAILED;

	/* What.  A failure is not said yet: what is there is told only to those the rule allows. */
	found = command_resolve(run);

	/* Whether the rule allows it. */
	error = rule_check(run);
	if (error != 0)
		return SUDO_FAILED;

	/* Why the command was not taken. */
	if (found != 0) {
		say_word(run->failure_before, run->failure_word, run->failure_after);
		return SUDO_FAILED;
	}

	/* Whether it is really the caller. */
	error = identity_check(run);
	if (error != 0)
		return SUDO_FAILED;

	/* -v only asks, and remembers. */
	if (run->options.validate)
		return 0;

	/* -l only tells. */
	if (run->options.list) {
		list_print(run);
		return 0;
	}

	/* The command. */
	status = command_run(run);
	return status;
}

/* Tells whether -k was given without anything to run or to ask about. */
static int
forget_alone(
	const struct sudo_options *options)
{
	/* A command, a shell, -l or -v make -k mean "ask anew" instead. */
	if (!options->forget || options->command != NULL)
		return 0;
	if (options->shell || options->login || options->list || options->validate)
		return 0;

	/* Succeeded: -k stands alone. */
	return 1;
}

/*
 * Makes the key of the memory: the caller, its controlling terminal and its
 * session.  Returns 1, or 0 when either is not known and nothing is remembered.
 */
static int
memory_key(
	const struct sudo_caller *caller,
	struct remember_key *key)
{
	/* The kernel's own answer about this process, never a descriptor's name. */
	if (caller->terminal == 0U || caller->session <= 0)
		return 0;
	key->uid = (uint32_t)caller->uid;
	key->terminal = caller->terminal;
	key->session = (uint32_t)caller->session;

	/* Succeeded: the key is made. */
	return 1;
}

/* -k alone: removes this session's memory, when there is a session to have one. */
static int
forget_session(
	const struct sudo_caller *caller)
{
	struct remember_key key;
	int known;
	int error;

	/* Without a terminal there is no memory to remove. */
	known = memory_key(caller, &key);
	if (!known)
		return 0;
	error = remember_forget(&key);

	/* Succeeded or not: the failure says. */
	return error;
}

/* Finds who runs sudo, the groups and the shadow line, and begins the line of the log.  Returns 0, or -1 said. */
static int
caller_find(
	struct sudo_run *run)
{
	gid_t groups[NGROUPS_MAX];
	struct passwd *found;
	const char *directory;
	size_t count;
	int error;

	/* Where from, for every line of the log. */
	process_terminal_name(&run->caller, run->terminal, sizeof(run->terminal));
	run->record.terminal = run->terminal;
	directory = getcwd(run->directory, sizeof(run->directory));
	run->record.directory = directory;
	(void)snprintf(run->caller_number, sizeof(run->caller_number), "#%u", (unsigned)run->caller.uid);
	run->record.caller = run->caller_number;

	/* The caller's entry, by the real user ID. */
	found = NULL;
	error = getpwuid_r(run->caller.uid, &run->caller_entry, run->caller_buffer, sizeof(run->caller_buffer), &found);
	if (error != 0) {
		accounts_unreadable(run, strerror(error), strerror(error));
		return -1;
	}

	/* A user ID nobody has. */
	if (found == NULL) {
		fprintf(stderr, "sudo: who are you?\n");
		return -1;
	}
	run->record.caller = run->caller_entry.pw_name;

	/* The caller's groups, all of them or a refusal. */
	error = groups_read(run->caller_entry.pw_name, run->caller_entry.pw_gid, groups, NGROUPS_MAX, &count);
	if (error != 0) {
		groups_unreadable(run, error, run->caller_entry.pw_name);
		return -1;
	}

	/* root needs no shadow line. */
	if (run->caller.uid == 0)
		return 0;
	error = account_state(run->caller_entry.pw_name, &run->state);
	if (error != 0) {
		accounts_unreadable(run, strerror(error), strerror(error));
		return -1;
	}

	/* Succeeded: the caller is known. */
	return 0;
}

/* Finds the user and the group the command runs as, and their supplementary groups.  Returns 0, or -1 said. */
static int
target_find(
	struct sudo_run *run)
{
	const struct passwd *entry;
	const char *word;
	gid_t group;
	int known;
	int error;

	/* -g alone keeps the caller as the user. */
	word = run->options.user;
	if (word == NULL && run->options.group != NULL) {
		run->target_entry = run->caller_entry;
	} else {
		if (word == NULL)
			word = "root";
		error = user_lookup(run, word, &known);
		if (error != 0) {
			accounts_unreadable(run, strerror(error), strerror(error));
			return -1;
		}

		/* A user that is not there is told before any password. */
		if (!known) {
			refuse(run, "unknown target user");
			say_word("unknown user ", word, "");
			return -1;
		}
	}

	/* The group: -g's, or the user's own.  The line of the log names the user from here on. */
	entry = &run->target_entry;
	run->record.target = entry->pw_name;
	group = entry->pw_gid;
	if (run->options.group != NULL) {
		error = group_lookup(run, run->options.group, &known);
		if (error != 0) {
			accounts_unreadable(run, strerror(error), strerror(error));
			return -1;
		}

		/* A group that is not there is told before any password too. */
		if (!known) {
			refuse(run, "unknown target group");
			say_word("unknown group ", run->options.group, "");
			return -1;
		}
		group = run->group_entry.gr_gid;
	}

	/* The supplementary groups, made anew from the group file, the primary one among them. */
	error = groups_read(entry->pw_name, entry->pw_gid, run->target.groups, NGROUPS_MAX, &run->target.group_count);
	if (error != 0) {
		groups_unreadable(run, error, entry->pw_name);
		return -1;
	}

	/* Who the command becomes. */
	run->target.name = entry->pw_name;
	run->target.uid = entry->pw_uid;
	run->target.gid = group;
	run->target.home = entry->pw_dir;
	run->target.shell = entry->pw_shell;
	if (entry->pw_shell == NULL || entry->pw_shell[0] == '\0')
		run->target.shell = "/bin/sh";

	/* Succeeded: the target is known. */
	return 0;
}

/* Looks up a user by name or "#UID" into target_entry; *known says whether it is there.  Returns 0 or errno. */
static int
user_lookup(
	struct sudo_run *run,
	const char *word,
	int *known)
{
	struct passwd *found;
	uint32_t number;
	int good;
	int error;

	/* Not there, until it is found. */
	*known = 0;
	found = NULL;
	if (word[0] == '\0')
		return 0;

	/* "#UID" names the user that has it; any other word is a name. */
	if (word[0] == '#') {
		good = number_read(word + 1, &number);
		if (!good)
			return 0;
		error = getpwuid_r((uid_t)number, &run->target_entry, run->target_buffer, sizeof(run->target_buffer), &found);
	} else {
		error = getpwnam_r(word, &run->target_entry, run->target_buffer, sizeof(run->target_buffer), &found);
	}
	if (error != 0)
		return error;

	/* Succeeded: the answer is in *known. */
	*known = found != NULL;
	return 0;
}

/* Looks up a group by name or "#GID" into group_entry; *known says whether it is there.  Returns 0 or errno. */
static int
group_lookup(
	struct sudo_run *run,
	const char *word,
	int *known)
{
	struct group *found;
	uint32_t number;
	int good;
	int error;

	/* Not there, until it is found. */
	*known = 0;
	found = NULL;
	if (word[0] == '\0')
		return 0;

	/* "#GID" names the group that has it; any other word is a name. */
	if (word[0] == '#') {
		good = number_read(word + 1, &number);
		if (!good)
			return 0;
		error = getgrgid_r((gid_t)number, &run->group_entry, run->group_buffer, sizeof(run->group_buffer), &found);
	} else {
		error = getgrnam_r(word, &run->group_entry, run->group_buffer, sizeof(run->group_buffer), &found);
	}
	if (error != 0)
		return error;

	/* Succeeded: the answer is in *known. */
	*known = found != NULL;
	return 0;
}

/* Reads an ID in decimal digits alone, no sign or space, into *value.  Returns 1, or 0 when it is not one. */
static int
number_read(
	const char *word,
	uint32_t *value)
{
	const char *cursor;
	unsigned long total;
	unsigned long digit;

	/* At least one digit. */
	if (word[0] == '\0')
		return 0;

	/* Each digit, never past the largest ID. */
	total = 0;
	for (cursor = word; *cursor != '\0'; cursor++) {
		if (*cursor < '0' || *cursor > '9')
			return 0;
		digit = (unsigned long)(*cursor - '0');
		if (total > (SUDO_NUMBER_MOST - digit) / 10UL)
			return 0;
		total = total * 10UL + digit;
	}

	/* Succeeded: the ID. */
	*value = (uint32_t)total;
	return 1;
}

/*
 * Finds what is run and its arguments; -v, and -l without a command, find nothing.
 * The line of the log gets the command as typed until it is found.  Returns 0,
 * or -1 with the message kept for later.
 */
static int
command_resolve(
	struct sudo_run *run)
{
	const char *word;
	int error;

	/* -v asks only whether, and -l alone what may be run: there is no command. */
	if (run->options.validate || (run->options.list && run->options.command == NULL))
		return 0;

	/* A shell, or the command looked for in the secure PATH. */
	if (run->options.shell || run->options.login) {
		error = shell_resolve(run);
		if (error != 0)
			return -1;
	} else {
		word = run->options.command[0];
		run->record.path = word;
		run->record.arguments = run->options.command + 1;
		error = command_find(word, ACCOUNT_SECURE_PATH, &run->command);
		if (error == ENOENT)
			return command_failed(run, "", word, ": command not found");

		/* The look itself failed. */
		if (error != 0)
			return command_failed(run, "cannot look for the command: ", strerror(error), "");
		run->path = run->command.path;
		run->arguments = run->options.command;
	}

	/* The command of the log. */
	run->record.path = run->path;
	run->record.arguments = run->arguments + 1;

	/* Succeeded: what to run is known. */
	return 0;
}

/* The target's shell, "-sh" for a login shell, and "-c" with the words of a command.  Returns 0 or -1, as above. */
static int
shell_resolve(
	struct sudo_run *run)
{
	const char *shell;
	const char *base;
	char *text;
	size_t size;
	size_t index;
	int error;

	/* The line of the log until the shell's text is made. */
	shell = run->target.shell;
	run->record.path = shell;
	run->record.arguments = run->options.command;

	/* A relative shell would be looked for where the caller stands. */
	if (shell[0] != '/')
		return command_failed(run, "the shell of ", run->target.name, " is not an absolute path");

	/* Its name, with "-" for a login shell. */
	base = strrchr(shell, '/');
	base++;
	if (run->options.login)
		(void)snprintf(run->shell_name, sizeof(run->shell_name), "-%s", base);
	else
		(void)snprintf(run->shell_name, sizeof(run->shell_name), "%s", base);
	run->shell_arguments[0] = run->shell_name;
	run->shell_arguments[1] = NULL;
	run->arguments = run->shell_arguments;
	run->path = shell;

	/* A shell without a command reads its own. */
	if (run->options.command == NULL)
		return 0;

	/* The room of the command's text: at most three bytes for each one and a space after each word. */
	size = 1U;
	for (index = 0; run->options.command[index] != NULL; index++)
		size += 3U * strlen(run->options.command[index]) + 3U;
	text = malloc(size);
	if (text == NULL)
		return command_failed(run, "", strerror(ENOMEM), "");

	/* The words quoted for the shell. */
	error = shell_command_text(run->options.command, text, size);
	if (error != 0)
		return command_failed(run, "", "the command is too long", "");
	run->shell_arguments[1] = "-c";
	run->shell_arguments[2] = text;
	run->shell_arguments[3] = NULL;

	/* Succeeded: the shell and what it is given. */
	return 0;
}

/* Keeps why the command was not taken, for when the rule allows the caller.  Returns -1. */
static int
command_failed(
	struct sudo_run *run,
	const char *before,
	const char *word,
	const char *after)
{
	/* say_word's three parts. */
	run->failure_before = before;
	run->failure_word = word;
	run->failure_after = after;
	return -1;
}

/* Applies the rule: root, or a member of wheel.  Returns 0, or -1 logged and said. */
static int
rule_check(
	struct sudo_run *run)
{
	int in_wheel;
	int error;

	/* root may run anything. */
	if (run->caller.uid == 0)
		return 0;

	/* Membership of wheel, or a refusal when the group cannot be read. */
	error = account_wheel_read(run->caller_entry.pw_name, run->caller_entry.pw_gid, &in_wheel);
	if (error != 0) {
		accounts_unreadable(run, strerror(error), strerror(error));
		return -1;
	}

	/* The line of the log before the pause, so that stopping sudo does not lose it. */
	if (!in_wheel) {
		refuse(run, "not in wheel");
		(void)sleep(SUDO_REFUSAL_PAUSE);
		say_word("", run->caller_entry.pw_name, " is not in the wheel group; this is logged");
		return -1;
	}

	/* Succeeded: the rule allows it. */
	return 0;
}

/*
 * Makes sure the caller is who the user ID says: the account, then what this
 * terminal's session remembers, then the password.  Returns 0, or -1 said.
 */
static int
identity_check(
	struct sudo_run *run)
{
	struct sudo_record failure;
	struct remember_key key;
	struct sudo_names names;
	char host[SUDO_HOST_MAX];
	char prompt[SUDO_PROMPT_MAX];
	const char *format;
	uint64_t timeout;
	int remembering;
	int valid;
	int error;

	/* root is not asked. */
	run->record.method = "none";
	if (run->caller.uid == 0)
		return 0;

	/* A locked or expired account is refused before anything, whatever is remembered. */
	if (run->state != ACCOUNT_STATE_GOOD) {
		refuse(run, "account locked or expired");
		fprintf(stderr, "sudo: the account is locked or has expired\n");
		return -1;
	}

	/* -k neither reads nor writes the memory. */
	timeout = SUDO_REMEMBER_NANOSECONDS;
	remembering = memory_key(&run->caller, &key);
	if (run->options.forget || timeout == 0U)
		remembering = 0;

	/*
	 * A memory of this session stands for the password, and lasts from now.
	 * -S never uses it: the line of standard input it would not read would go
	 * to the command.
	 */
	valid = 0;
	if (remembering && !run->options.from_stdin)
		valid = remember_valid(&key, timeout);
	if (valid) {
		/* It only renews: a record removed meanwhile stays removed. */
		run->record.method = "remembered";
		remember_store(&key, 0);
		return 0;
	}

	/* -n asks nothing. */
	if (run->options.noninteractive) {
		refuse(run, "password required");
		fprintf(stderr, "sudo: a password is required\n");
		return -1;
	}

	/* The prompt, with -p's sequences replaced. */
	host_name(host, sizeof(host));
	names.host = host;
	names.caller = run->caller_entry.pw_name;
	names.target = run->target.name;
	format = run->options.prompt;
	if (format == NULL)
		format = SUDO_PROMPT_DEFAULT;
	(void)prompt_expand(format, &names, prompt, sizeof(prompt));

	/* The caller's own password. */
	refusal_record(run, &failure);
	error = authenticate(run->caller_entry.pw_name, prompt, run->options.from_stdin, &failure);
	if (error == ENOTTY) {
		fprintf(stderr, "sudo: a terminal is required to read the password; use -S to read it from standard input\n");
		return -1;
	}

	/* No try matched. */
	if (error != 0) {
		fprintf(stderr, "sudo: authentication failed\n");
		return -1;
	}
	run->record.method = "password";
	if (remembering)
		remember_store(&key, 1);

	/* Succeeded: the caller is known. */
	return 0;
}

/* What -l prints: the rule, or the command as it would be run. */
static void
list_print(
	const struct sudo_run *run)
{
	char host[SUDO_HOST_MAX];
	size_t index;

	/* The command and its arguments, as they would be run. */
	if (run->options.command != NULL) {
		print_word(run->path);
		for (index = 1; run->arguments[index] != NULL; index++) {
			(void)fputc(' ', stdout);
			print_word(run->arguments[index]);
		}
		(void)fputc('\n', stdout);
		return;
	}

	/* The rule of a member of wheel, and of root. */
	host_name(host, sizeof(host));
	(void)fputs("User ", stdout);
	print_word(run->caller_entry.pw_name);
	(void)fputs(" may run the following commands on ", stdout);
	print_word(host);
	(void)fputs(":\n    (ALL : ALL) ALL\n", stdout);
}

/* Makes the environment, writes the log, becomes the target and runs the command.  Returns sudo's status. */
static int
command_run(
	struct sudo_run *run)
{
	static char storage[SUDO_ENVIRONMENT_STORAGE];
	static char *variables[SUDO_ENVIRONMENT_MAX + 1U];
	static char command[SUDO_COMMAND_TEXT_MAX];
	struct sudo_environment_input input;
	char after[SUDO_REASON_MAX];
	const char *refused;
	pid_t child;
	int error;

	/* The environment, made anew; the rule of this release allows ALL of the commands. */
	command_text(run->path, run->arguments + 1, command, sizeof(command));
	memset(&input, 0, sizeof(input));
	input.caller = run->caller.environment;
	input.home = run->target.home;
	input.shell = run->target.shell;
	input.user = run->target.name;
	input.path = ACCOUNT_SECURE_PATH;
	input.variables = run->options.variables;
	input.variable_count = run->options.variable_count;
	input.preserve = run->options.preserve;
	input.login = run->options.login;
	input.set_home = run->options.set_home;
	input.all_commands = 1;
	input.sudo_user = run->caller_entry.pw_name;
	input.sudo_uid = run->caller.uid;
	input.sudo_gid = run->caller.gid;
	input.sudo_command = command;
	error = sudo_environment_build(&input, storage, sizeof(storage), variables, SUDO_ENVIRONMENT_MAX + 1U, &refused);
	if (error != 0) {
		environment_refused(error, refused);
		return SUDO_FAILED;
	}

	/* The line of the log before the command runs. */
	if (run->options.group != NULL)
		run->record.group = run->group_entry.gr_name;
	run->record.variables = run->options.variables;
	run->record.variable_count = run->options.variable_count;
	record_write(&run->record);

	/* -b: the parent is done; the child goes on in its own process group. */
	if (run->options.background) {
		child = fork();
		if (child < 0) {
			fprintf(stderr, "sudo: cannot fork: %s\n", strerror(errno));
			return SUDO_FAILED;
		}
		if (child > 0)
			return 0;
		error = setpgid(0, 0);
		if (error != 0) {
			fprintf(stderr, "sudo: cannot run in the background: %s\n", strerror(errno));
			return SUDO_FAILED;
		}
	}

	/* The target's groups, group and user. */
	error = process_become(&run->caller, &run->target);
	if (error != 0) {
		fprintf(stderr, "sudo: cannot become the target user: %s\n", strerror(error));
		return SUDO_FAILED;
	}

	/* A login shell starts in the home, as the target, or in "/". */
	if (run->options.login) {
		error = chdir(run->target.home);
		if (error != 0)
			(void)chdir("/");
	}

	/* The command. */
	closelog();
	process_before_exec(&run->caller);
	(void)execve(run->path, run->arguments, variables);

	/* Not reached unless the command could not run. */
	error = errno;
	(void)snprintf(after, sizeof(after), ": %s", strerror(error));
	say_word("", run->path, after);
	return SUDO_FAILED;
}

/* Writes a refusal to the log. */
static void
refuse(
	struct sudo_run *run,
	const char *reason)
{
	struct sudo_record record;

	/* The line so far, with why. */
	refusal_record(run, &record);
	record.refused = reason;
	record_write(&record);
}

/* The line of the log as far as a refusal says it: who, from where, as whom and what. */
static void
refusal_record(
	const struct sudo_run *run,
	struct sudo_record *record)
{
	/* The fields a refusal leaves out: the group, the variables and the method. */
	*record = run->record;
	record->group = NULL;
	record->variables = NULL;
	record->variable_count = 0;
	record->method = NULL;
}

/* Refuses because the account files could not be read; shown is reason as the terminal may show it. */
static void
accounts_unreadable(
	struct sudo_run *run,
	const char *reason,
	const char *shown)
{
	char text[SUDO_REASON_MAX];

	/* A read that failed must never read as "not there". */
	(void)snprintf(text, sizeof(text), "account files unreadable: %s", reason);
	refuse(run, text);
	fprintf(stderr, "sudo: cannot read the account files: %s\n", shown);
}

/* Refuses because a user's groups could not all be read. */
static void
groups_unreadable(
	struct sudo_run *run,
	int error,
	const char *name)
{
	char escaped[SUDO_MESSAGE_MAX];
	char reason[SUDO_REASON_MAX];
	char shown[SUDO_MESSAGE_MAX + 64U];
	int failed;

	/* A group file too large to read whole. */
	if (error == EFBIG) {
		accounts_unreadable(run, "/etc/group is larger than 64 KiB", "/etc/group is larger than 64 KiB");
		return;
	}

	/* A user in more groups than a process may have. */
	if (error == E2BIG) {
		failed = text_escape(name, escaped, sizeof(escaped));
		if (failed != 0)
			(void)snprintf(escaped, sizeof(escaped), "the user");
		(void)snprintf(reason, sizeof(reason), "%s is in more than %u groups", name, (unsigned)NGROUPS_MAX);
		(void)snprintf(shown, sizeof(shown), "%s is in more than %u groups", escaped, (unsigned)NGROUPS_MAX);
		accounts_unreadable(run, reason, shown);
		return;
	}

	/* The read's own failure. */
	accounts_unreadable(run, strerror(error), strerror(error));
}

/* Says why the environment could not be made. */
static void
environment_refused(
	int error,
	const char *refused)
{
	/* -E itself, or one variable of the command line. */
	if (error == EPERM) {
		if (refused == NULL)
			fprintf(stderr, "sudo: you may not preserve the environment\n");
		else
			say_word("may not set ", refused, "");
		return;
	}

	/* Too many variables or too many bytes. */
	if (error == E2BIG) {
		fprintf(stderr, "sudo: the environment does not fit\n");
		return;
	}

	/* A value of sudo's own is missing. */
	fprintf(stderr, "sudo: cannot make the environment: %s\n", strerror(error));
}

/* Says "sudo: ", before, the word made safe for a terminal, and after. */
static void
say_word(
	const char *before,
	const char *word,
	const char *after)
{
	char escaped[SUDO_MESSAGE_MAX];
	int error;

	/* A word too long to show is not shown in part. */
	error = text_escape(word, escaped, sizeof(escaped));
	if (error != 0)
		(void)snprintf(escaped, sizeof(escaped), "(a name too long to show)");
	fprintf(stderr, "sudo: %s%s%s\n", before, escaped, after);
}

/* Prints a word on standard output, its control characters escaped. */
static void
print_word(
	const char *word)
{
	char *escaped;
	size_t size;
	int error;

	/* Room for every byte escaped. */
	size = 4U * strlen(word) + 1U;
	escaped = malloc(size);
	if (escaped == NULL)
		return;
	error = text_escape(word, escaped, size);
	if (error == 0)
		(void)fputs(escaped, stdout);
	free(escaped);
}

/* The host's name, "localhost" when there is none. */
static void
host_name(
	char *host,
	size_t size)
{
	int error;

	/* A name cut short still ends. */
	host[0] = '\0';
	error = gethostname(host, size);
	host[size - 1U] = '\0';
	if (error != 0 || host[0] == '\0')
		(void)snprintf(host, size, "localhost");
}

/* What -V prints. */
static void
print_version(void)
{
	struct utsname names;
	int status;

	/* The system's release is sudo's. */
	status = uname(&names);
	if (status < 0) {
		printf("sudo (zedBSD)\n");
		return;
	}

	/* With the release. */
	printf("sudo (zedBSD) %s\n", names.release);
}

/* Says how sudo is used. */
static void
usage(
	FILE *stream)
{
	/* A command, a shell, or the questions. */
	fputs("usage: sudo [-bEHknS] [-g group] [-p prompt] [-u user] [VAR=value] command [argument ...]\n"
		"       sudo [-bEHknS] [-g group] [-p prompt] [-u user] [VAR=value] -s | -i [command [argument ...]]\n"
		"       sudo -l [-HknS] [-g group] [-p prompt] [-u user] [command [argument ...]]\n"
		"       sudo -v [-HknS] [-p prompt]\n"
		"       sudo -k | -K\n"
		"       sudo -h | --help | -V | --version\n", stream);
}
