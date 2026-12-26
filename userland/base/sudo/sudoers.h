/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rules of /etc/sudoers: reading the file, its grammar, what it says about
 * one command of one caller, and what -l shows of it.
 *
 * Without the file the built-in rule holds (root and the members of wheel).
 * A file that is wrong in any way gives no permission at all, not even from
 * its good lines: a line that refuses must not disappear while the others
 * stay.  A file that could not be looked at is not called wrong.
 */

#ifndef USERLAND_BASE_SUDO_SUDOERS_H
#define USERLAND_BASE_SUDO_SUDOERS_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/types.h>

/* The file of rules; a test names its own. */
#ifndef SUDOERS_PATH
#define SUDOERS_PATH		"/etc/sudoers"
#endif

/* Whose the file must be, and the one group that may write it; a test names its own. */
#ifndef SUDOERS_OWNER
#define SUDOERS_OWNER		0
#endif
#ifndef SUDOERS_GROUP
#define SUDOERS_GROUP		0
#endif

/* The one command a member of wheel may run while the file is wrong; a test names its own. */
#ifndef SUDOERS_REPAIR_PATH
#define SUDOERS_REPAIR_PATH	"/usr/sbin/visudo"
#endif

/* How the file was found (sudoers_load, sudoers_status). */
#define SUDOERS_GOOD		0
#define SUDOERS_ABSENT		1	/* there is no file: the built-in rule */
#define SUDOERS_BROKEN		2	/* the file itself is wrong: a member of wheel may run visudo */
#define SUDOERS_UNREADABLE	3	/* it could not be looked at: nobody but root */

/* The most a file may hold.  Past any of these the file is wrong, never cut. */
#define SUDOERS_FILE_MAX	65536U
#define SUDOERS_SPECS_MAX	1024U
#define SUDOERS_ITEMS_MAX	4096U	/* names of the user and run-as lists */
#define SUDOERS_WORDS_MAX	4096U	/* words of the commands' arguments */
#define SUDOERS_TEXT_MAX	65536U

/*
 * How long an authentication is remembered, in nanoseconds: without a setting
 * (5 minutes), and until the next boot (a negative setting, or one past 64 bits).
 */
#define SUDOERS_TIMEOUT_DEFAULT	((uint64_t)300U * 1000000000U)
#define SUDOERS_TIMEOUT_FOREVER	UINT64_MAX

/* The room of the reason a file is refused. */
#define SUDOERS_REASON_MAX	192U

/* What one name of a list stands for. */
#define SUDOERS_ITEM_ALL	0
#define SUDOERS_ITEM_NAME	1
#define SUDOERS_ITEM_GROUP	2	/* written %name in a user list */

/* What a spec says of a command's arguments. */
#define SUDOERS_ARGUMENTS_ANY	0	/* none written: any */
#define SUDOERS_ARGUMENTS_NONE	1	/* "": none allowed */
#define SUDOERS_ARGUMENTS_LIST	2	/* exactly these words */

/* One name of a user, group or run-as list, with the odd number of "!" before it. */
struct sudoers_item {
	int kind;
	int negated;
	size_t name;		/* where the name begins in the rules' text; not for ALL */
};

/* A run of entries of one of the rules' tables. */
struct sudoers_range {
	size_t first;
	size_t count;
};

/*
 * One command of one rule, with the run-as list and the tag that hold for it.
 * The specs are in the order of the file; the last one that matches wins.
 */
struct sudoers_spec {
	struct sudoers_range users;	/* the rule's user list, shared by its specs */
	int runas_written;		/* 0: no list, so root alone */
	struct sudoers_range runas_users;
	struct sudoers_range runas_groups;
	int tag_written;		/* NOPASSWD: or PASSWD: holds for it */
	int no_password;		/* by that tag, else by the authenticate setting */
	int negated;			/* an odd number of "!" before the command */
	int all;			/* the command is ALL */
	size_t path;			/* the command's path, in the rules' text */
	int arguments;			/* SUDOERS_ARGUMENTS_* */
	struct sudoers_range words;	/* the arguments' words, offsets in words[] */
};

/*
 * The rules of one file.  It is large, so a caller keeps it static; the names
 * the other members point to are in text, which lives as long as it does.
 */
struct sudoers {
	struct sudoers_spec specs[SUDOERS_SPECS_MAX];
	size_t spec_count;
	struct sudoers_item items[SUDOERS_ITEMS_MAX];
	size_t item_count;
	size_t words[SUDOERS_WORDS_MAX];
	size_t word_count;
	char text[SUDOERS_TEXT_MAX];
	size_t text_used;
	uint64_t timeout;		/* timestamp_timeout, in nanoseconds */
	int tty_tickets;		/* 0: one memory for the user, not one for each terminal */
	int authenticate;		/* 0: a command without a tag asks no password */
	int secure_path_set;		/* whether secure_path was written */
	size_t secure_path;		/* where it begins in text */
};

/* Why a file is refused. */
struct sudoers_error {
	const char *name;	/* the file, as given to the reader */
	unsigned long line;	/* the line, or 0 when the trouble is not on one */
	char reason[SUDOERS_REASON_MAX];
};

/* Who asks to do what: the caller, the target and the command. */
struct sudoers_request {
	const char *user;		/* the caller's name */
	uid_t uid;			/* the caller's real user ID */
	const gid_t *groups;		/* the caller's groups by the group file, the primary one among them */
	size_t group_count;
	const char *target;		/* who the command would run as */
	uid_t target_uid;
	int group_given;		/* -g */
	gid_t target_group;		/* -g's */
	const gid_t *target_groups;	/* the target's groups by the group file */
	size_t target_group_count;
	const char *path;		/* the command as it would be run, or NULL when there is none */
	char *const *arguments;		/* after its name, NULL-terminated, or NULL */
};

/* What the rules say of a request. */
struct sudoers_answer {
	int listed;		/* the caller is named by a spec that is not negated */
	int allowed;		/* the winning spec permits the command */
	int all_commands;	/* the winning spec's command is ALL (-E, VAR=value) */
	int no_password;	/* the winning spec is NOPASSWD: */
	int any_all_commands;	/* one of the caller's specs is ALL: why a command was not taken may be told */
	int any_no_password;	/* one of the caller's specs is NOPASSWD: (-l) */
	int every_no_password;	/* all of them are, and there is one (-v) */
};

/*
 * How the match looks things up: each returns 0, ENOENT when there is none, or
 * the errno value of a failed read.
 */
struct sudoers_lookup {
	int (*group)(const char *name, gid_t *gid);
	int (*user)(const char *name, uid_t *uid);
	int (*path)(const char *path, char *result, size_t size);	/* ENOENT also for ENOTDIR, ELOOP and ENAMETOOLONG */
};

/* Opens, checks and reads a file of rules.  Returns SUDOERS_*, with error when not GOOD. */
int sudoers_load(const char *path, struct sudoers *rules, struct sudoers_error *error);

/*
 * Pure: whether the status of an open file (or the errno value of the open
 * that failed) is good, and why not.  status is NULL when open_error is not 0.
 * Returns SUDOERS_*; error->name is not changed.
 */
int sudoers_status(int open_error, const struct stat *status, struct sudoers_error *error);

/* Pure: reads the text of a file named name into rules.  Returns 0, or EINVAL with error. */
int sudoers_parse(const char *text, size_t length, const char *name, struct sudoers *rules, struct sudoers_error *error);

/*
 * What the rules say of a request.  Returns 0 with *answer, or an errno value
 * when a name or a path could not be looked up: the caller refuses.
 */
int sudoers_match(const struct sudoers *rules, const struct sudoers_request *request, const struct sudoers_lookup *lookup, struct sudoers_answer *answer);

/* Tells whether a spec's user list names the caller.  Returns 0 with *applies, or an errno value. */
int sudoers_applies(const struct sudoers *rules, const struct sudoers_spec *spec, const struct sudoers_request *request, const struct sudoers_lookup *lookup, int *applies);

/* Writes the specs that name the caller, one to a line.  Returns 0, or an errno value of a lookup. */
int sudoers_list(const struct sudoers *rules, const struct sudoers_request *request, const struct sudoers_lookup *lookup, FILE *stream);

#endif
