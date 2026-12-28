/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The commands of sftp: the words of a line (quoting and the pattern each
 * word stands for), the state of a session, the commands themselves and
 * the listing of ls (sftp-list.c).
 */

#ifndef SFTP_COMMAND_H
#define SFTP_COMMAND_H

#include "xfer-copy.h"

/* The most words of one command line. */
#define SFTP_WORDS_MAX		64U

/* The room for a pattern made of a path: each byte may need a "\" before it. */
#define SFTP_PATTERN_MAX	(2U * XFER_PATH_MAX + 2U)

/* How a command ended. */
#define SFTP_DONE		0
#define SFTP_FAILED		1
#define SFTP_LOST		2
#define SFTP_QUIT		3

/*
 * The words of one line.  literal is the word as the user meant it;
 * pattern is the same with a "\" before every wildcard character that was
 * quoted, so it matches only itself.  quoted says the word started with a
 * quote or a "\", so a "-" at its start is not an option.
 */
struct sftp_words {
	unsigned count;
	char *literal[SFTP_WORDS_MAX];
	char *pattern[SFTP_WORDS_MAX];
	int quoted[SFTP_WORDS_MAX];
};

/*
 * One session.  home is the server's directory at the start and pwd the
 * current one, both absolute.  silent leaves out the lines that tell what
 * a command does (a batch file); progress shows the progress line.
 * quiet, preserve, recurse and append are the -q, -p, -r and -a of the
 * command line.  copy holds the other settings of the transfers.
 */
struct sftp_session {
	struct xfer_link *link;
	char home[XFER_PATH_MAX + 1U];
	char pwd[XFER_PATH_MAX + 1U];
	struct xfer_copy_options copy;
	int silent;
	int quiet;
	int progress;
	int preserve;
	int recurse;
	int append;
};

/*
 * Splits a line of arguments into words.  A "#" that starts a word ends
 * the line.  Returns 0, EINVAL (a quote without its end), E2BIG (too many
 * words) or ENOMEM.
 */
int sftp_words_split(const char *text, struct sftp_words *words);

/* Frees the words. */
void sftp_words_free(struct sftp_words *words);

/*
 * Runs one command line, its "-" and "@" prefixes already taken off.
 * Returns SFTP_DONE, SFTP_FAILED (which was printed), SFTP_LOST or
 * SFTP_QUIT.
 */
int sftp_command_run(struct sftp_session *session, const char *line);

/*
 * Reads the leading flags of the command name from words[*index] into
 * seen (size bytes) as a string of letters taken from allowed; "--" ends
 * them.  Returns 0, or 1 after saying which letter is not allowed.
 */
int sftp_command_flags(const char *name, const struct sftp_words *words, unsigned *index, const char *allowed, char *seen, size_t size);

/*
 * Copies the server's paths matching pattern to local, or into the current
 * directory when local is NULL (the destination of the command line).
 */
int sftp_fetch(struct sftp_session *session, char *pattern, char *local);

/* Joins the current directory and a path into an absolute path.  Returns 0 or ENAMETOOLONG. */
int sftp_path_absolute(const struct sftp_session *session, const char *path, char *absolute, size_t capacity);

/* The same for a pattern: the characters of the current directory are quoted.  Returns 0 or ENAMETOOLONG. */
int sftp_path_pattern(const struct sftp_session *session, const char *pattern, char *absolute, size_t capacity);

/*
 * Prints "what "path": reason" for a failed request and returns
 * SFTP_LOST for an ended connection, else SFTP_FAILED.
 */
int sftp_remote_failure(struct sftp_session *session, int error, const char *what, const char *path);

/* Prints a path between quotes, between before and after, on stderr. */
void sftp_print_quoted(const char *before, const char *path, const char *after);

/* The command ls: its words from index on are the flags and the path. */
int sftp_list_command(struct sftp_session *session, const struct sftp_words *words, unsigned index);

#endif
