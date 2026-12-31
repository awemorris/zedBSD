/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * sudo: runs a command as root, or as another user, for a caller the rules
 * permit, after the caller's own password.
 *
 *   sudo [-bEHnS] [-g group] [-p prompt] [-u user] [VAR=value] command [argument ...]
 *   sudo ... -s [command [argument ...]]   the target's shell
 *   sudo ... -i [command [argument ...]]   the target's login shell, in its home
 *   sudo -l [command [argument ...]]       what may be run
 *   sudo -v                                authenticate, and remember it
 *   sudo -k | -K                           forget this place's, or all
 *
 * With --passkey a password that is needed is replaced by the caller's
 * account's PIN or a security key of the account, the PIN first (passkey.c);
 * whatever keeps them from being used, the password is asked.  An account
 * without a password (*passkey in its shadow line) is asked for the PIN or the
 * key the same way, --passkey or not, and never for a password: when neither
 * signs it in, nothing runs.  Its -S gives the PIN on standard input.
 *
 * The rules: without /etc/sudoers, root and the members of the group wheel
 * (their primary group, or named in it) may run any command as any user, and
 * nobody else may; with it, only what the file permits (sudoers-match.c), and
 * root all the same.  A file that is wrong permits nothing but visudo to a
 * member of wheel; one that cannot be looked at permits nothing.  The caller
 * gives the caller's own password, from the terminal (three tries) or with -S
 * from standard input, unless the rule says NOPASSWD:; a locked or expired
 * account is refused.  For a while after, the same session on the same
 * terminal, or without a terminal the same parent process, or with
 * !tty_tickets the same user, is not asked again (remember.c); the account and
 * the rules are still read every time.  Every refusal and run goes to the
 * system log (auth).
 *
 * The order is fixed: sudo makes itself safe, reads the command line, the
 * caller, the target, the rules and the command, then applies the rules,
 * authenticates, writes the log and only then runs the command with the
 * target's IDs and an environment made anew.  A read of the account files that
 * fails refuses.
 * sudo, as root, sees files the caller cannot.  Under a file of rules a command
 * that is not there is said so to everyone, as sudo does, and any other reason
 * a command was not taken only to those the rules allow.  Without the file,
 * someone not of wheel is told the same words after the same pause whether the
 * command is there or not.
 *
 * The program is set-user-ID root.  The exit status is the command's, or 1
 * when sudo refuses or fails, 2 for a wrong use.
 */

#include "userland/base/common/account.h"
#include "userland/base/sudo/sudo.h"
#include "userland/base/sudo/sudoers.h"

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
	gid_t caller_groups[NGROUPS_MAX];	/* from the group file, the primary one among them */
	size_t caller_group_count;
	int rules_state;		/* how the file of rules was found (SUDOERS_*) */
	struct sudoers_error rules_error;	/* why it is not used; its name is always set */
	struct sudoers_request request;	/* what the rules are asked */
	struct sudoers_answer answer;	/* what they answered */
	const char *search;		/* the PATH commands are looked for in, and given */
	uint64_t timeout;		/* how long an authentication is remembered (nanoseconds) */
	int per_user;			/* !tty_tickets: one memory for the user, not one for each terminal */
	int missing;			/* the command is not there: told to everyone under a file of rules */
	int repair;			/* visudo, run while the file of rules is wrong */
};

/* The run, static because of its buffers; it lives as long as the process. */
static struct sudo_run sudo_run;

/* The rules of /etc/sudoers, static because of their size; read once, and kept until the process ends. */
static struct sudoers sudo_rules;

/* Where a lookup of a name of the rules is read into; one lookup at a time uses it. */
static char lookup_buffer[SUDO_ACCOUNT_BUFFER];

static int lookup_group(const char *name, gid_t *gid);
static int lookup_user(const char *name, uid_t *uid);
static int lookup_path(const char *path, char *result, size_t size);

/* How the rules look up names and paths: the account files and the directories. */
static const struct sudoers_lookup sudo_lookup = { lookup_group, lookup_user, lookup_path };

static int forget_alone(const struct sudo_options *options);
static int memory_key(const struct sudo_caller *caller, int per_user, struct remember_key *key);
static int forget_session(const struct sudo_caller *caller);
static int caller_find(struct sudo_run *run);
static int target_find(struct sudo_run *run);
static int user_lookup(struct sudo_run *run, const char *word, int *known);
static int group_lookup(struct sudo_run *run, const char *word, int *known);
static int number_read(const char *word, uint32_t *value);
static int command_resolve(struct sudo_run *run);
static int shell_resolve(struct sudo_run *run);
static int command_failed(struct sudo_run *run, const char *before, const char *word, const char *after);
static void command_log(struct sudo_run *run);
static int rules_load(struct sudo_run *run);
static int rule_check(struct sudo_run *run, int found);
static void rules_answer_all(struct sudo_run *run);
static int rules_ask(struct sudo_run *run, int found);
static void rules_refuse(struct sudo_run *run);
static void rules_lookup_failed(struct sudo_run *run, int error);
static int repair_check(struct sudo_run *run, int found);
static int repair_command(const struct sudo_run *run);
static void broken_text(const struct sudo_run *run, char *text, size_t size);
static int identity_check(struct sudo_run *run);
static int password_unneeded(const struct sudo_run *run);
static int account_refused(struct sudo_run *run);
static int list_run(struct sudo_run *run);
static int command_run(struct sudo_run *run);
static void refuse(struct sudo_run *run, const char *reason);
static void refusal_record(const struct sudo_run *run, struct sudo_record *record);
static void accounts_unreadable(struct sudo_run *run, const char *reason, const char *shown);
static void groups_unreadable(struct sudo_run *run, int error, const char *name);
static void environment_refused(int error, const char *refused);
static void say_word(const char *before, const char *word, const char *after);
static void word_shown(const char *word, char *text, size_t size);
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

		/* A process left unsafe runs nothing. */
		return SUDO_FAILED;
	}

	/* The log is sudo's own from here. */
	openlog("sudo", LOG_PID, LOG_AUTH);

	/* The command line. */
	error = options_parse(argc, argv, &run->options, &run->wrong);
	if (error != 0) {
		if (run->wrong.text[0] != '\0')
			fprintf(stderr, "sudo: %s\n", run->wrong.text);

		/* A command line that could not be read is answered with the usage. */
		usage(stderr);
		return SUDO_USAGE;
	}

	/* The questions that need nobody's authority. */
	if (run->options.help) {
		usage(stdout);
		return 0;
	}

	/* -V only tells the version. */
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

		/* -K removes every memory and nothing else. */
		if (run->options.remove_all)
			error = remember_forget_all(run->caller.uid);
		else
			error = forget_session(&run->caller);

		/* A memory left behind would still stand for the password. */
		if (error != 0) {
			fprintf(stderr, "sudo: cannot forget the memory in /run/sudo: %s\n", strerror(error));
			return SUDO_FAILED;
		}

		/* -k alone only forgets. */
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

	/* The rules, before the command: they say where it is looked for. */
	error = rules_load(run);
	if (error != 0)
		return SUDO_FAILED;

	/* What.  A failure is not said yet: the rules say who is told of it. */
	found = command_resolve(run);

	/* Whether the rules allow it; a wrong file of them leaves only its repair. */
	if (run->rules_state == SUDOERS_BROKEN && run->caller.uid != 0)
		error = repair_check(run, found);
	else
		error = rule_check(run, found);

	/* A failure of the rules is already said. */
	if (error != 0)
		return SUDO_FAILED;

	/* Why the command was not taken: the log first, then the words. */
	if (found != 0) {
		command_log(run);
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
		status = list_run(run);
		if (status != 0)
			return status;

		/* Succeeded: it was told. */
		return 0;
	}

	/* The command. */
	status = command_run(run);
	if (status != 0)
		return status;

	/* Succeeded: the command ran, and ended well. */
	return 0;
}

/* Tells whether -k was given without anything to run or to ask about. */
static int
forget_alone(
	const struct sudo_options *options)
{
	/* A command, a shell, -l or -v make -k mean "ask anew" instead. */
	if (!options->forget || options->command != NULL)
		return 0;

	/* -k with anything to run or ask about is not alone. */
	if (options->shell || options->login || options->list || options->validate)
		return 0;

	/* Succeeded: -k stands alone. */
	return 1;
}

/*
 * Makes the key of the memory: the caller, and where the memory holds: the
 * user's one with per_user, else the controlling terminal and its session, or
 * without a terminal the parent process.  Returns 1, or 0 when that is not
 * known and nothing is remembered.
 */
static int
memory_key(
	const struct sudo_caller *caller,
	int per_user,
	struct remember_key *key)
{
	/* A kernel that could not be asked says nothing about where the caller is. */
	if (caller->terminal_error != 0)
		return 0;

	/* A key for this caller, filled from the start. */
	memset(key, 0, sizeof(*key));
	key->uid = (uint32_t)caller->uid;

	/* The kernel's own answer about this process, never a descriptor's name. */
	if (per_user) {
		key->kind = REMEMBER_USER;
	} else if (caller->terminal != 0U) {
		if (caller->session <= 0)
			return 0;

		/* A terminal gives the memory its place. */
		key->kind = REMEMBER_TERMINAL;
		key->terminal = caller->terminal;
		key->process = (uint32_t)caller->session;
	} else {
		if (caller->parent <= 0)
			return 0;

		/* Without one the parent gives it. */
		key->kind = REMEMBER_PARENT;
		key->process = (uint32_t)caller->parent;
	}

	/* Succeeded: the key is made. */
	return 1;
}

/*
 * -k alone: removes the memory of this place, the terminal's session or the
 * parent process, and the user's one, which !tty_tickets keeps: the file of
 * rules is not read to know which of them holds.  Returns 0 or an errno value.
 */
static int
forget_session(
	const struct sudo_caller *caller)
{
	struct remember_key key;
	int known;
	int failed;
	int error;

	/* This place's. */
	error = 0;
	known = memory_key(caller, 0, &key);
	if (known)
		error = remember_forget(&key);

	/* The user's, tried also when the first one failed. */
	failed = 0;
	known = memory_key(caller, 1, &key);
	if (known)
		failed = remember_forget(&key);

	/* The first failure is the one said. */
	if (error == 0)
		error = failed;

	/* The first failure. */
	if (error != 0)
		return error;

	/* Succeeded: what was remembered is forgotten. */
	return 0;
}

/* Finds who runs sudo, the groups and the shadow line, and begins the line of the log.  Returns 0, or -1 said. */
static int
caller_find(
	struct sudo_run *run)
{
	struct passwd *found;
	const char *directory;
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

	/* The caller's name heads the line of the log. */
	run->record.caller = run->caller_entry.pw_name;

	/* The caller's groups, all of them or a refusal. */
	error = groups_read(run->caller_entry.pw_name, run->caller_entry.pw_gid, run->caller_groups, NGROUPS_MAX, &run->caller_group_count);
	if (error != 0) {
		groups_unreadable(run, error, run->caller_entry.pw_name);
		return -1;
	}

	/* root needs no shadow line. */
	if (run->caller.uid == 0)
		return 0;

	/* Whether the account may be used. */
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

		/* The target by name or by ID. */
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

		/* The group named takes the target's place. */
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

		/* The entry of that number. */
		error = getpwuid_r((uid_t)number, &run->target_entry, run->target_buffer, sizeof(run->target_buffer), &found);
	} else {
		error = getpwnam_r(word, &run->target_entry, run->target_buffer, sizeof(run->target_buffer), &found);
	}

	/* A failed look is said by the caller. */
	if (error != 0)
		return error;

	/* Whether it is there. */
	if (found != NULL)
		*known = 1;

	/* Succeeded: the answer is in *known. */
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

		/* The entry of that number. */
		error = getgrgid_r((gid_t)number, &run->group_entry, run->group_buffer, sizeof(run->group_buffer), &found);
	} else {
		error = getgrnam_r(word, &run->group_entry, run->group_buffer, sizeof(run->group_buffer), &found);
	}

	/* A failed look is said by the caller. */
	if (error != 0)
		return error;

	/* Whether it is there. */
	if (found != NULL)
		*known = 1;

	/* Succeeded: the answer is in *known. */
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

		/* A digit joins the number. */
		digit = (unsigned long)(*cursor - '0');
		if (total > (SUDO_NUMBER_MOST - digit) / 10UL)
			return 0;

		/* A number too large is no ID. */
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
	int failed;

	/* -v asks only whether, and -l alone what may be run: there is no command. */
	if (run->options.validate || (run->options.list && run->options.command == NULL))
		return 0;

	/* A shell, or the command looked for in the safe PATH. */
	if (run->options.shell || run->options.login) {
		error = shell_resolve(run);
		if (error != 0)
			return -1;
	} else {
		word = run->options.command[0];
		run->record.path = word;
		run->record.arguments = run->options.command + 1;
		error = command_find(word, run->search, &run->command);
		if (error == ENOENT) {
			run->missing = 1;
			failed = command_failed(run, "", word, ": command not found");
			return failed;
		}

		/* The look itself failed. */
		if (error != 0) {
			failed = command_failed(run, "cannot look for the command: ", strerror(error), "");
			return failed;
		}

		/* The command is run by the path found. */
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
	int failed;

	/* The line of the log until the shell's text is made. */
	shell = run->target.shell;
	run->record.path = shell;
	run->record.arguments = run->options.command;

	/* A relative shell would be looked for where the caller stands. */
	if (shell[0] != '/') {
		failed = command_failed(run, "the shell of ", run->target.name, " is not an absolute path");
		return failed;
	}

	/* Its name, with "-" for a login shell. */
	base = strrchr(shell, '/');
	base++;
	if (run->options.login)
		(void)snprintf(run->shell_name, sizeof(run->shell_name), "-%s", base);
	else
		(void)snprintf(run->shell_name, sizeof(run->shell_name), "%s", base);

	/* The shell's own name comes first, then the words. */
	run->shell_arguments[0] = run->shell_name;
	run->shell_arguments[1] = NULL;
	run->arguments = run->shell_arguments;
	run->path = shell;

	/* Under a file of rules the shell is matched and run by its canonical path, as a command is. */
	if (run->rules_state == SUDOERS_GOOD) {
		error = command_find(shell, "", &run->command);
		if (error != 0 && error != ENOENT) {
			failed = command_failed(run, "cannot look for the command: ", strerror(error), "");
			return failed;
		}

		/* A shell found is run by its canonical path. */
		if (error == 0)
			run->path = run->command.path;
	}

	/* A shell without a command reads its own. */
	if (run->options.command == NULL)
		return 0;

	/* The room of the command's text: at most three bytes for each one and a space after each word. */
	size = 1U;
	for (index = 0; run->options.command[index] != NULL; index++)
		size += 3U * strlen(run->options.command[index]) + 3U;

	/* The text of the command. */
	text = malloc(size);
	if (text == NULL) {
		failed = command_failed(run, "", strerror(ENOMEM), "");
		return failed;
	}

	/* The words quoted for the shell. */
	error = shell_command_text(run->options.command, text, size);
	if (error != 0) {
		failed = command_failed(run, "", "the command is too long", "");
		return failed;
	}

	/* The shell is given the command to run with -c. */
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

/* Logs a command that was not taken, as a refusal: one not found by that name, another by its words. */
static void
command_log(
	struct sudo_run *run)
{
	char reason[SUDO_REASON_MAX];

	/* The word of a command not found is in the line's COMMAND. */
	if (run->missing) {
		refuse(run, "command not found");
		return;
	}

	/* The reason as one text for the log. */
	(void)snprintf(reason, sizeof(reason), "%s%s%s", run->failure_before, run->failure_word, run->failure_after);
	refuse(run, reason);
}

/*
 * Reads the file of rules, and takes from it the PATH, and the time and the
 * places of the memory.  Returns 0, or -1 said when it cannot be looked at and
 * the caller is not root.
 */
static int
rules_load(
	struct sudo_run *run)
{
	char reason[SUDO_REASON_MAX];
	int state;

	/* What holds without the file. */
	run->search = ACCOUNT_SECURE_PATH;
	run->timeout = SUDO_REMEMBER_NANOSECONDS;
	run->per_user = 0;
	state = sudoers_load(SUDOERS_PATH, &sudo_rules, &run->rules_error);
	run->rules_state = state;

	/* A good file says where commands are looked for, and how long and where an authentication holds. */
	if (state == SUDOERS_GOOD) {
		run->timeout = sudo_rules.timeout;
		if (!sudo_rules.tty_tickets)
			run->per_user = 1;

		/* The search path of the rules, when they name one. */
		if (sudo_rules.secure_path_set)
			run->search = sudo_rules.text + sudo_rules.secure_path;

		/* Succeeded: the rules are read. */
		return 0;
	}

	/* A look that failed is nobody's permission but root's. */
	if (state == SUDOERS_UNREADABLE && run->caller.uid != 0) {
		(void)snprintf(reason, sizeof(reason), "sudoers unreadable: %s", run->rules_error.reason);
		refuse(run, reason);
		fprintf(stderr, "sudo: cannot read %s: %s\n", run->rules_error.name, run->rules_error.reason);
		return -1;
	}

	/* Succeeded: the run goes on by what was found. */
	return 0;
}

/*
 * Applies the rules: root, then without a file the members of wheel, else what
 * the file says.  found is what command_resolve answered.  Returns 0, or -1
 * logged and said.
 */
static int
rule_check(
	struct sudo_run *run,
	int found)
{
	int in_wheel;
	int permitted;
	int error;

	/* root may run anything. */
	if (run->caller.uid == 0) {
		rules_answer_all(run);
		return 0;
	}

	/* Without a file: membership of wheel, or a refusal when the group cannot be read. */
	if (run->rules_state == SUDOERS_ABSENT) {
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

		/* Root and a repair are answered without the file. */
		rules_answer_all(run);
		return 0;
	}

	/* What the file says. */
	error = rules_ask(run, found);
	if (error != 0) {
		rules_lookup_failed(run, error);
		return -1;
	}

	/*
	 * A command that is not there is told to everyone, another failure to
	 * those who may run any; -v and -l ask to be named; a run, to be
	 * permitted.
	 */
	permitted = 0;
	if (found != 0) {
		if (run->missing || run->answer.any_all_commands)
			permitted = 1;
	} else if (run->options.validate || run->options.list) {
		permitted = run->answer.listed;
	} else {
		permitted = run->answer.allowed;
	}

	/* A refusal is logged and said. */
	if (!permitted) {
		rules_refuse(run);
		return -1;
	}

	/* Succeeded: the rules allow it. */
	return 0;
}

/* The answer of the built-in rule: anything, with a password. */
static void
rules_answer_all(
	struct sudo_run *run)
{
	/* Every command, and no NOPASSWD:. */
	memset(&run->answer, 0, sizeof(run->answer));
	run->answer.listed = 1;
	run->answer.allowed = 1;
	run->answer.all_commands = 1;
	run->answer.any_all_commands = 1;
}

/* Asks the rules about the caller, the target and the command, if one was found.  Returns 0 or errno. */
static int
rules_ask(
	struct sudo_run *run,
	int found)
{
	struct sudoers_request *request;
	int error;

	/* Who asks. */
	request = &run->request;
	memset(request, 0, sizeof(*request));
	request->user = run->caller_entry.pw_name;
	request->uid = run->caller.uid;
	request->groups = run->caller_groups;
	request->group_count = run->caller_group_count;

	/* As whom. */
	request->target = run->target.name;
	request->target_uid = run->target.uid;
	if (run->options.group != NULL)
		request->group_given = 1;

	/* The target's group and groups. */
	request->target_group = run->target.gid;
	request->target_groups = run->target.groups;
	request->target_group_count = run->target.group_count;

	/* What, as it would be run; without one the rules say only who the caller is. */
	if (found == 0 && run->path != NULL) {
		request->path = run->path;
		request->arguments = run->arguments + 1;
	}

	/* The rules' answer for this request. */
	error = sudoers_match(&sudo_rules, request, &sudo_lookup, &run->answer);
	if (error != 0)
		return error;

	/* Succeeded: the rules have answered. */
	return 0;
}

/* Refuses what the rules do not permit: the log first, then the pause and why. */
static void
rules_refuse(
	struct sudo_run *run)
{
	char caller[SUDO_MESSAGE_MAX];
	char command[SUDO_MESSAGE_MAX];
	char target[SUDO_MESSAGE_MAX];
	char host[SUDO_HOST_MAX];

	/* The line of the log before the pause. */
	refuse(run, "not allowed");
	(void)sleep(SUDO_REFUSAL_PAUSE);

	/* -v and -l name no command. */
	host_name(host, sizeof(host));
	word_shown(run->caller_entry.pw_name, caller, sizeof(caller));
	if (run->options.validate || run->options.list) {
		fprintf(stderr, "sudo: %s may not run sudo on %s; this is logged\n", caller, host);
		return;
	}

	/* The command, as the log has it, and the target. */
	word_shown(run->record.path, command, sizeof(command));
	word_shown(run->target.name, target, sizeof(target));
	fprintf(stderr, "sudo: %s may not run %s as %s on %s; this is logged\n", caller, command, target, host);
}

/* Refuses because a name or a path of the rules could not be looked up. */
static void
rules_lookup_failed(
	struct sudo_run *run,
	int error)
{
	char reason[SUDO_REASON_MAX];

	/* A look that failed must never read as "not there". */
	(void)snprintf(reason, sizeof(reason), "sudoers unreadable: %s", strerror(error));
	refuse(run, reason);
	fprintf(stderr, "sudo: cannot apply %s: %s\n", run->rules_error.name, strerror(error));
}

/*
 * A file of rules that is wrong: nothing is permitted but that a member of
 * wheel may run visudo, with no argument, as root, with the caller's own
 * password.  Returns 0, or -1 logged and said.
 */
static int
repair_check(
	struct sudo_run *run,
	int found)
{
	char text[SUDO_REASON_MAX];
	char reason[SUDO_REASON_MAX + 32U];
	int in_wheel;
	int repairs;
	int error;

	/* What is wrong, to every caller. */
	broken_text(run, text, sizeof(text));
	say_word("", text, "");

	/* Membership of wheel that cannot be read is none. */
	error = account_wheel_read(run->caller_entry.pw_name, run->caller_entry.pw_gid, &in_wheel);
	if (error != 0)
		in_wheel = 0;

	/* A repair is one command of the wheel group. */
	repairs = 0;
	if (found == 0)
		repairs = repair_command(run);

	/* The one way back in, when the caller is of wheel. */
	if (repairs && in_wheel) {
		memset(&run->answer, 0, sizeof(run->answer));
		run->answer.listed = 1;
		run->answer.allowed = 1;
		run->repair = 1;
		return 0;
	}

	/* Everything else. */
	(void)snprintf(reason, sizeof(reason), "sudoers broken: %s", text);
	refuse(run, reason);
	(void)sleep(SUDO_REFUSAL_PAUSE);
	if (in_wheel)
		fprintf(stderr, "sudo: no command is allowed until it is corrected; run \"sudo visudo\"\n");
	else
		fprintf(stderr, "sudo: no command is allowed until it is corrected\n");

	/* The repair is refused, and said. */
	return -1;
}

/* Whether the run is visudo alone: no arguments, shell, question, option of the environment or other target. */
static int
repair_command(
	const struct sudo_run *run)
{
	const struct sudo_options *options;
	struct sudo_command repair;
	int differs;
	int error;

	/* A plain command as root. */
	options = &run->options;
	if (options->shell || options->login || options->list || options->validate)
		return 0;

	/* A repair sets nothing and keeps no variables. */
	if (options->preserve || options->variable_count != 0U || options->user != NULL || options->group != NULL)
		return 0;

	/* It takes exactly one argument. */
	if (options->command == NULL || options->command[1] != NULL)
		return 0;

	/* The system's visudo, made canonical as the command was. */
	error = command_find(SUDOERS_REPAIR_PATH, "", &repair);
	if (error != 0)
		return 0;

	/* Only the one program of the repair. */
	differs = strcmp(run->path, repair.path);
	if (differs != 0)
		return 0;

	/* Succeeded: it is visudo. */
	return 1;
}

/* Writes "NAME:LINE: REASON", or "NAME: REASON" for a trouble not on a line. */
static void
broken_text(
	const struct sudo_run *run,
	char *text,
	size_t size)
{
	const struct sudoers_error *error;

	/* With the line when there is one. */
	error = &run->rules_error;
	if (error->line != 0UL)
		(void)snprintf(text, size, "%s:%lu: %s", error->name, error->line, error->reason);
	else
		(void)snprintf(text, size, "%s: %s", error->name, error->reason);
}

/*
 * Makes sure the caller is who the user ID says: the account, then whether the
 * rule asks for a password, then what is remembered for this place, then with
 * --passkey the PIN and the security key, then the password.  An account
 * without a password is asked for the PIN and the security key alone.  Returns
 * 0, or -1 said.
 */
static int
identity_check(
	struct sudo_run *run)
{
	struct sudo_record failure;
	struct passkey_who who;
	struct remember_key key;
	struct sudo_names names;
	char host[SUDO_HOST_MAX];
	char prompt[SUDO_PROMPT_MAX];
	const char *format;
	int passwordless;
	int unneeded;
	int remembering;
	int valid;
	int refused;
	int signed_in;
	int error;

	/* root is not asked. */
	run->record.method = "none";
	if (run->caller.uid == 0)
		return 0;

	/* An expired account is refused before anything, whatever is remembered. */
	if (run->state == ACCOUNT_STATE_REFUSED) {
		refused = account_refused(run);
		return refused;
	}

	/* NOPASSWD: asks nothing, and neither reads nor writes the memory. */
	unneeded = password_unneeded(run);
	if (unneeded)
		return 0;

	/* An account without a password signs in with a PIN or a security key alone. */
	passwordless = 0;
	if (run->state == ACCOUNT_STATE_PASSKEY)
		passwordless = 1;

	/* A locked account, or one without a line, gives no password. */
	if (run->state != ACCOUNT_STATE_GOOD && !passwordless) {
		refused = account_refused(run);
		return refused;
	}

	/* -k, a setting of 0 and the repair of the rules neither read nor write the memory. */
	remembering = memory_key(&run->caller, run->per_user, &key);
	if (run->options.forget || run->timeout == 0U || run->repair)
		remembering = 0;

	/*
	 * A memory stands for the password, and lasts from now.
	 * -S never uses it: the line of standard input it would not read would go
	 * to the command.
	 */
	valid = 0;
	if (remembering && !run->options.from_stdin)
		valid = remember_valid(&key, run->timeout);

	/* A memory that holds asks nothing more. */
	if (valid) {
		/* It only renews: a record removed meanwhile stays removed. */
		run->record.method = "remembered";
		remember_store(&key, 0);
		return 0;
	}

	/* -n asks nothing. */
	if (run->options.noninteractive) {
		refuse(run, "password required");
		if (passwordless)
			fprintf(stderr, "sudo: a PIN or a security key is required\n");
		else
			fprintf(stderr, "sudo: a password is required\n");

		/* -n asks nothing. */
		return -1;
	}

	/*
	 * With --passkey the PIN and the security key first; whatever keeps them
	 * from being used, the password is next.  Without a password they are
	 * asked whether --passkey was given or not.
	 */
	if (run->options.passkey || passwordless) {
		who.name = run->caller_entry.pw_name;
		who.uid = run->caller.uid;
		who.password = 1;
		if (passwordless)
			who.password = 0;
		who.from_stdin = run->options.from_stdin;
		refusal_record(run, &failure);
		signed_in = passkey_authenticate(&who, &failure);
		if (signed_in == PASSKEY_SIGNED || signed_in == PASSKEY_SIGNED_PIN) {
			/* The log says which one knew the caller. */
			run->record.method = "security-key";
			if (signed_in == PASSKEY_SIGNED_PIN)
				run->record.method = "pin";

			/* It is remembered as a password is. */
			if (remembering)
				remember_store(&key, 1);

			/* Succeeded: the caller is known by the key. */
			return 0;
		}

		/* A prompt given up ends sudo, as the password's does. */
		if (signed_in == PASSKEY_GIVEN_UP) {
			fprintf(stderr, "sudo: authentication failed\n");
			return -1;
		}
	}

	/* Without a password there is no next way: nothing runs, and no password is asked. */
	if (passwordless) {
		refuse(run, "not authenticated");
		fprintf(stderr, "sudo: authentication failed\n");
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

	/* The prompt as the pairs ask. */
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

	/* The method is a password from here. */
	run->record.method = "password";
	if (remembering)
		remember_store(&key, 1);

	/* Succeeded: the caller is known. */
	return 0;
}

/* Whether the rules let this run go without a password. */
static int
password_unneeded(
	const struct sudo_run *run)
{
	/* -l asks when none of the caller's specs says NOPASSWD:, -v when one of them does not. */
	if (run->options.list)
		return run->answer.any_no_password;

	/* -v asks only when some rule asks. */
	if (run->options.validate)
		return run->answer.every_no_password;

	/* Succeeded: a run goes by the tag of the spec that won. */
	return run->answer.no_password;
}

/* Refuses a locked, expired or missing account.  Returns -1. */
static int
account_refused(
	struct sudo_run *run)
{
	/* The log, then why. */
	refuse(run, "account locked or expired");
	fprintf(stderr, "sudo: the account is locked or has expired\n");
	return -1;
}

/* What -l prints: the rules of the caller, or the command as it would be run.  Returns sudo's status. */
static int
list_run(
	struct sudo_run *run)
{
	char host[SUDO_HOST_MAX];
	size_t index;
	int error;

	/* A command that is not permitted is answered by the status alone. */
	if (run->options.command != NULL) {
		if (!run->answer.allowed) {
			refuse(run, "not allowed");
			return SUDO_FAILED;
		}

		/* The command as it would be run. */
		print_word(run->path);
		for (index = 1; run->arguments[index] != NULL; index++) {
			(void)fputc(' ', stdout);
			print_word(run->arguments[index]);
		}

		/* The list ends its line. */
		(void)fputc('\n', stdout);
		return 0;
	}

	/* The head of the list. */
	host_name(host, sizeof(host));
	(void)fputs("User ", stdout);
	print_word(run->caller_entry.pw_name);
	(void)fputs(" may run the following commands on ", stdout);
	print_word(host);
	(void)fputs(":\n", stdout);

	/* root, and wheel without a file, may run anything; else the specs that name the caller. */
	if (run->caller.uid == 0 || run->rules_state != SUDOERS_GOOD) {
		(void)fputs("    (ALL : ALL) ALL\n", stdout);
		return 0;
	}

	/* The rules that name the caller. */
	error = sudoers_list(&sudo_rules, &run->request, &sudo_lookup, stdout);
	if (error != 0) {
		rules_lookup_failed(run, error);
		return SUDO_FAILED;
	}

	/* Succeeded: the list is written. */
	return 0;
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

	/* The environment, made anew; only a rule for ALL lets the caller keep or set more of it. */
	command_text(run->path, run->arguments + 1, command, sizeof(command));
	memset(&input, 0, sizeof(input));
	input.caller = run->caller.environment;
	input.home = run->target.home;
	input.shell = run->target.shell;
	input.user = run->target.name;
	input.path = run->search;
	input.variables = run->options.variables;
	input.variable_count = run->options.variable_count;
	input.preserve = run->options.preserve;
	input.login = run->options.login;
	input.set_home = run->options.set_home;
	input.all_commands = run->answer.all_commands;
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

	/* The variables of the log. */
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

		/* The parent goes on; the child is the command. */
		if (child > 0)
			return 0;

		/* A process group of the child's own. */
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

		/* The log's reason names the user. */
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

		/* Said already. */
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

	/* The word, safe to write. */
	word_shown(word, escaped, sizeof(escaped));
	fprintf(stderr, "sudo: %s%s%s\n", before, escaped, after);
}

/* A word made safe for a terminal; one too long is not shown in part. */
static void
word_shown(
	const char *word,
	char *text,
	size_t size)
{
	int error;

	/* Escaped, or said to be too long. */
	error = text_escape(word, text, size);
	if (error != 0)
		(void)snprintf(text, size, "(a name too long to show)");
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

	/* A name that cannot be written is left out. */
	error = text_escape(word, escaped, size);
	if (error == 0)
		(void)fputs(escaped, stdout);

	/* The name made safe for the terminal. */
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
	fputs("usage: sudo [-bEHknS] [--passkey] [-g group] [-p prompt] [-u user] [VAR=value] command [argument ...]\n"
		"       sudo [-bEHknS] [--passkey] [-g group] [-p prompt] [-u user] [VAR=value] -s | -i [command [argument ...]]\n"
		"       sudo -l [-HknS] [--passkey] [-g group] [-p prompt] [-u user] [command [argument ...]]\n"
		"       sudo -v [-HknS] [--passkey] [-p prompt]\n"
		"       sudo -k | -K\n"
		"       sudo -h | --help | -V | --version\n", stream);
}

/* The group ID of a name of the rules.  Returns 0, ENOENT when there is none, or errno. */
static int
lookup_group(
	const char *name,
	gid_t *gid)
{
	struct group entry;
	struct group *found;
	int error;

	/* By name in the group file. */
	found = NULL;
	error = getgrnam_r(name, &entry, lookup_buffer, sizeof(lookup_buffer), &found);
	if (error != 0)
		return error;

	/* Nothing found is no failure. */
	if (found == NULL)
		return ENOENT;

	/* Succeeded: the group. */
	*gid = found->gr_gid;
	return 0;
}

/* The user ID of a name of the rules.  Returns 0, ENOENT when there is none, or errno. */
static int
lookup_user(
	const char *name,
	uid_t *uid)
{
	struct passwd entry;
	struct passwd *found;
	int error;

	/* By name in the password file. */
	found = NULL;
	error = getpwnam_r(name, &entry, lookup_buffer, sizeof(lookup_buffer), &found);
	if (error != 0)
		return error;

	/* Nothing found is no failure. */
	if (found == NULL)
		return ENOENT;

	/* Succeeded: the user. */
	*uid = found->pw_uid;
	return 0;
}

/* The canonical form of a path of the rules.  Returns 0, ENOENT when there is none, or errno. */
static int
lookup_path(
	const char *path,
	char *result,
	size_t size)
{
	int error;

	/* Made as the command's path is. */
	error = command_canonical(path, result, size);
	if (error != 0)
		return error;

	/* Succeeded: the canonical path. */
	return 0;
}
