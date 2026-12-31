/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What sudo's parts take and answer, and the limits they share.
 *
 * The parts that only work on their arguments (the command line, the prompt,
 * the shell's command text, the environment, the text of the log and the
 * reading of the group file's text) touch nothing else.  A text that does not
 * fit its buffer is a failure, never a shorter text, except for the three
 * that say so below: a line of the log, SUDO_COMMAND and the password's
 * prompt.
 */

#ifndef USERLAND_BASE_SUDO_SUDO_H
#define USERLAND_BASE_SUDO_SUDO_H

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* The exit statuses of sudo itself: refused or failed, and wrong use. */
#define SUDO_FAILED			1
#define SUDO_USAGE			2

/* The most VAR=value words of one command line. */
#define SUDO_VARIABLES_MAX		64U

/* The room of the password's prompt: 255 bytes and the end. */
#define SUDO_PROMPT_MAX			256U

/* The room of a command's environment: its variables (the list's NULL not counted) and their bytes. */
#define SUDO_ENVIRONMENT_MAX		256U
#define SUDO_ENVIRONMENT_STORAGE	(128U * 1024U)

/* The longest name of a variable always kept. */
#define SUDO_ENVIRONMENT_NAME_MAX	64U

/* The longest value of a variable always kept; the others -E keeps may be longer. */
#define SUDO_ENVIRONMENT_VALUE_MAX	1024U

/*
 * The room of a line of the log: 767 bytes and the end.  This system's
 * syslog(3) makes a message's text in 768 bytes and drops the rest without a
 * sign, so a longer line would lose its end unseen.
 */
#define SUDO_RECORD_MAX			768U

/* The sizes of SUDO_COMMAND, of an entry of the account files and of /etc/group. */
#define SUDO_COMMAND_TEXT_MAX		4096U
#define SUDO_ACCOUNT_BUFFER		8192U
#define SUDO_GROUPS_FILE_MAX		65536U

/*
 * How long an authentication is remembered without a setting: 5 minutes, in
 * nanoseconds of the monotonic clock.  timestamp_timeout of /etc/sudoers
 * changes it.
 */
#define SUDO_REMEMBER_NANOSECONDS	((uint64_t)300U * 1000000000U)

/* The longest answer of passkey that is read. */
#define SUDO_PASSKEY_ANSWER_MAX		4096U

/* What passkey's answer, as far as it was read, is (passkey_reply_read). */
#define PASSKEY_ANSWER_MORE		0	/* not whole yet */
#define PASSKEY_ANSWER_OK		1	/* its last line is "ok ..." */
#define PASSKEY_ANSWER_FAIL		2	/* its last line is "fail ..." */
#define PASSKEY_ANSWER_BAD		3	/* no answer of passkey's */

/* What --passkey came to (passkey_authenticate). */
#define PASSKEY_SIGNED			0	/* the security key signed the caller in */
#define PASSKEY_USE_PASSWORD		1	/* not signed in: the password is next, when the account has one */
#define PASSKEY_GIVEN_UP		2	/* a PIN's prompt was given up: nothing runs */
#define PASSKEY_SIGNED_PIN		3	/* the account's PIN signed the caller in */

/* What the caller's line of the shadow file says (account_state). */
#define ACCOUNT_STATE_GOOD		0
#define ACCOUNT_STATE_NO_PASSWORD	1	/* locked, or without a line: only a rule without a password */
#define ACCOUNT_STATE_REFUSED		2	/* expired */
#define ACCOUNT_STATE_PASSKEY		3	/* no password: a PIN or a security key alone */

/*
 * What a command line asks for.  Each flag is nonzero when its option was
 * given; the strings point into the argument list, which must live as long as
 * the structure does.
 */
struct sudo_options {
	int background;		/* -b */
	int preserve;		/* -E */
	int set_home;		/* -H */
	int remove_all;		/* -K */
	int forget;		/* -k */
	int list;		/* -l */
	int noninteractive;	/* -n */
	int from_stdin;		/* -S */
	int shell;		/* -s */
	int login;		/* -i */
	int validate;		/* -v */
	int help;		/* -h, --help */
	int version;		/* -V, --version */
	int passkey;		/* --passkey */
	const char *group;	/* -g, or NULL */
	const char *prompt;	/* -p, or NULL */
	const char *user;	/* -u, or NULL */
	const char *variables[SUDO_VARIABLES_MAX];	/* each "NAME=value" */
	size_t variable_count;
	char **command;		/* the command and its arguments, NULL-terminated; NULL without one */
};

/* Why a command line is wrong, as a text safe to write to a terminal; empty when the usage line alone says it. */
struct sudo_error {
	char text[256];
};

/* What the sequences of the password's prompt stand for.  None may be NULL. */
struct sudo_names {
	const char *host;	/* the whole host name (%H); %h is it up to its first dot */
	const char *caller;	/* %u and %p: who runs sudo, and whose password is asked */
	const char *target;	/* %U: who the command runs as */
};

/* What a command's environment is made from. */
struct sudo_environment_input {
	char *const *caller;	/* the caller's environment, or NULL */
	const char *home;	/* the target's home */
	const char *shell;	/* the target's shell */
	const char *user;	/* the target's name */
	const char *path;	/* the PATH of the command */
	const char *const *variables;	/* the command line's "NAME=value" words */
	size_t variable_count;
	int preserve;		/* -E */
	int login;		/* -i: -E then keeps nothing more */
	int set_home;		/* -H: the target's HOME with -E too */
	int all_commands;	/* the rule that permits the command says ALL of the commands */
	const char *sudo_user;	/* the caller's name */
	const char *sudo_command;	/* the command and its arguments, as one text */
	uid_t sudo_uid;		/* the caller's IDs */
	gid_t sudo_gid;
};

/*
 * Whom passkey_authenticate is to know, and how: password says that the
 * account has one, which is then the next way; from_stdin (-S) takes the PIN
 * from one line of standard input, asks once and asks for no key.
 */
struct passkey_who {
	const char *name;
	uid_t uid;
	int password;
	int from_stdin;
};

/* One line of the log.  A NULL field is left out, except the terminal, the directory and the target, written "?". */
struct sudo_record {
	const char *refused;	/* the reason, or NULL for a command that runs */
	const char *caller;
	const char *terminal;
	const char *directory;
	const char *target;
	const char *group;	/* -g's, or NULL */
	const char *const *variables;	/* "NAME=value": only the names are written */
	size_t variable_count;
	const char *method;	/* how the caller was authenticated */
	const char *path;
	char *const *arguments;	/* after the command's own name, NULL-terminated, or NULL */
};

struct spwd;

/* What sudo found of its caller before it changed anything about itself. */
struct sudo_caller {
	mode_t mask;
	gid_t session_groups[NGROUPS_MAX];	/* the supplementary groups of the caller's process */
	int session_group_count;
	uid_t uid;		/* the real IDs */
	gid_t gid;
	uint32_t terminal;	/* the controlling terminal's device number, 0 without one */
	pid_t session;
	pid_t parent;		/* the parent process, by the same answer of the kernel */
	int terminal_error;	/* why the terminal is not known (an errno value), 0 when the kernel said */
	char **environment;	/* the caller's, kept while sudo's own is empty */
};

/* Who a command runs as. */
struct sudo_target {
	const char *name;
	uid_t uid;
	gid_t gid;
	gid_t groups[NGROUPS_MAX];	/* from the group file, the primary one among them */
	size_t group_count;
	const char *home;
	const char *shell;
};

/* A command that was looked for. */
struct sudo_command {
	const char *word;	/* as given: the command's argv[0] */
	char path[PATH_MAX];	/* its directory made canonical; what is run */
};

/*
 * Reads a command line into options.  Returns 0, or EINVAL with the reason in
 * error when it is wrong.  -h and -V stop the reading where they stand: the
 * rest is not looked at and no combination is checked.
 */
int options_parse(int argc, char **argv, struct sudo_options *options, struct sudo_error *error);

/*
 * Writes format with %u, %p, %U, %h, %H and %% replaced, any other pair as it
 * is; what does not fit size is left off.  Returns 0, or EINVAL for no room at
 * all.
 */
int prompt_expand(const char *format, const struct sudo_names *names, char *text, size_t size);

/*
 * Writes the text a shell is given with -c for words (NULL-terminated): the
 * words with a space between, each byte that would mean something to the shell
 * quoted, $ excepted.  Returns 0, or E2BIG with text empty when it does not
 * fit.
 */
int shell_command_text(char *const *words, char *text, size_t size);

/*
 * Builds the environment of a command: strings in storage, the list in
 * variables (capacity counting its NULL).  Returns 0, E2BIG when it does not
 * fit, EINVAL when a value sudo itself sets is NULL, or EPERM when something
 * may not be set: *refused then names the variable (it points into storage),
 * or is NULL when -E itself is refused.
 */
int sudo_environment_build(const struct sudo_environment_input *input, char *storage, size_t storage_size, char **variables, size_t capacity, const char **refused);

/*
 * Writes the line of the log: control characters and backslashes as \ooo, in
 * the terminal, the directory, the command and its arguments spaces too and an
 * empty word as '', the directory and the variables' names each cut with "..."
 * when long, and the whole line so cut at its end when it is too long for size.
 */
void record_text(const struct sudo_record *record, char *text, size_t size);

/*
 * Writes a word for a terminal or the log, its control characters and
 * backslashes as \ooo.  Returns 0, or E2BIG with text empty when it does not
 * fit.
 */
int text_escape(const char *word, char *text, size_t size);

/* Writes SUDO_COMMAND: path and arguments (NULL-terminated, or NULL), not escaped, cut with "..." when too long. */
void command_text(const char *path, char *const *arguments, char *text, size_t size);

/* Writes the line of the log to the system log. */
void record_write(const struct sudo_record *record);

/*
 * Puts sudo into a safe state before anything else and notes its caller: all
 * three user IDs root, no environment, no inherited descriptor, timer or
 * signal setting, resource limits that cannot make a command fail halfway.
 * Returns 0, or an errno value (EPERM without a set-user-ID root program):
 * the caller refuses.
 */
int process_prepare(struct sudo_caller *caller);

/* Changes to the target's groups, group and user.  Returns 0, or an errno value. */
int process_become(const struct sudo_caller *caller, const struct sudo_target *target);

/* The last settings before the command: its umask, signals at their defaults, only descriptors 0 to 2. */
void process_before_exec(const struct sudo_caller *caller);

/* Writes the name of the caller's controlling terminal for the log: its node, "#N", or "none". */
void process_terminal_name(const struct sudo_caller *caller, char *name, size_t size);

/*
 * The groups of a user in the text of a group file, the primary one first,
 * each once.  Returns 0 with *count, or E2BIG (with *count 0) when they do not
 * fit capacity.
 */
int groups_collect(const char *text, size_t length, const char *name, gid_t primary, gid_t *groups, size_t capacity, size_t *count);

/* The same from /etc/group.  Returns 0, E2BIG, EFBIG for a file of 64 KiB or more, or the read's errno value. */
int groups_read(const char *name, gid_t primary, gid_t *groups, size_t capacity, size_t *count);

/* Reads what the caller's shadow line says into *state.  Returns 0, or the errno value of a failed read. */
int account_state(const char *name, int *state);

/* What one shadow entry says, NULL for no line at all (ACCOUNT_STATE_*). */
int account_state_of(const struct spwd *shadow);

/*
 * Asks the caller for the caller's own password with prompt and checks it,
 * from the terminal (three tries) or from standard input (one).  Each failure
 * is written to the log as record, with the reason set, before the pause.
 * Returns 0 when it matched, ENOTTY without a terminal to ask on, or EACCES.
 */
int authenticate(const char *name, const char *prompt, int from_stdin, struct sudo_record *record);

/*
 * Reads a secret as readpassphrase does, the signals that would end sudo held
 * so that they end the read alone.  Returns buffer, or NULL with errno.
 */
char *authenticate_ask(const char *prompt, char *buffer, size_t size, int flags);

/*
 * Knows the caller by the account's PIN or a security key registered for the
 * account (--passkey, or an account without a password), the PIN first.  Why
 * one is not used is said, and passkey's word of a failure written to the log
 * as record.  Returns PASSKEY_SIGNED_PIN, PASSKEY_SIGNED (the key),
 * PASSKEY_USE_PASSWORD or PASSKEY_GIVEN_UP; a signal that ends sudo while
 * passkey runs ends it first and is then raised.
 */
int passkey_authenticate(const struct passkey_who *who, struct sudo_record *record);

/*
 * Reads what passkey wrote so far (ended: it will write no more).  *touch
 * says whether it asked for a touch; line takes the last line once whole.
 * Returns PASSKEY_ANSWER_*.
 */
int passkey_reply_read(const char *text, size_t length, int ended, int *touch, char *line, size_t size);

/* Tells whether an "ok" line says just that uid was signed in.  Returns 1 or 0. */
int passkey_reply_signed(const char *line, uid_t uid);

/*
 * Reads the "ok" line of "enrolled": whether uid has a security key that the
 * sign-in methods take, and in *key_pin whether its PIN is asked.  Returns 1
 * or 0.
 */
int passkey_reply_enrolled(const char *line, uid_t uid, int *key_pin);

/*
 * Reads the "ok" line of "enrolled": whether uid has a PIN that the sign-in
 * methods take.  Returns 1 or 0.
 */
int passkey_reply_pin(const char *line, uid_t uid);

/* Gives the word of a "fail" line in word.  Returns 1, or 0 with word empty when it has none or does not fit. */
int passkey_reply_word(const char *line, char *word, size_t size);

/* What sudo says of passkey's word. */
const char *passkey_reply_reason(const char *word);

/*
 * Finds a command: a word with a slash as it is, any other in the search path.
 * Returns 0, ENOENT when there is none, or the errno value of a failed look.
 */
int command_find(const char *word, const char *search, struct sudo_command *command);

/*
 * Makes a path holding a slash canonical as a command's is: its directory
 * resolved, its own name kept.  Returns 0, ENOENT when the directory part
 * cannot be resolved, or the errno value of a failed look.
 */
int command_canonical(const char *path, char *result, size_t size);

/* Where the records are, and whose they must be; a test names its own. */
#ifndef REMEMBER_DIRECTORY
#define REMEMBER_DIRECTORY	"/run/sudo"
#endif
#ifndef REMEMBER_OWNER
#define REMEMBER_OWNER		0
#endif

/* The kinds of a memory: one record is of one kind, and never stands for another. */
#define REMEMBER_TERMINAL	1U	/* a controlling terminal and its session */
#define REMEMBER_PARENT		2U	/* without a terminal, the parent process */
#define REMEMBER_USER		3U	/* one for the user (!tty_tickets) */

/* What a memory of authentication is of: the caller, and where by its kind. */
struct remember_key {
	uint32_t uid;
	uint32_t kind;		/* REMEMBER_* */
	uint32_t terminal;	/* the terminal's device number; 0 for the other kinds */
	uint32_t process;	/* the session, or the parent; 0 for the user's */
};

/* The 32 bytes of a record: who authenticated, where, and when (monotonic nanoseconds).  No secret. */
struct remember_record {
	uint32_t magic;
	uint32_t uid;
	uint32_t kind;
	uint32_t terminal;
	uint32_t process;
	uint32_t zero;		/* 0, so that no byte of the file is left unset */
	uint64_t when;
};

/* Tells whether size bytes read are a record of key that still holds at now, both in nanoseconds. */
int remember_record_good(const void *bytes, size_t size, const struct remember_key *key, uint64_t now, uint64_t timeout);

/* Tells whether the key's record lets the caller go unasked.  Returns 1, or 0: ask. */
int remember_valid(const struct remember_key *key, uint64_t timeout);

/*
 * Writes the key's record with the time of now.  Only create, after the
 * password, makes a record that is not there; a failure only means that the
 * next run asks.
 */
void remember_store(const struct remember_key *key, int create);

/* Removes the key's record.  Returns 0 when there is none left, or an errno value. */
int remember_forget(const struct remember_key *key);

/* Removes every record of a user.  Returns 0 when there is none left, or an errno value. */
int remember_forget_all(uid_t uid);

/*
 * Opens the directory of the records, which visudo also keeps root's copy in,
 * making it first when create says; private also asks that no one else may
 * reach it.  Returns the descriptor, or -1 with errno.
 */
int remember_open_directory(int create, int private);

#endif
