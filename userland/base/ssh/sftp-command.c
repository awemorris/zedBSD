/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The commands of sftp (sftp-command.h).  A command line is split into
 * words with the quoting of sftp(1); each command reads its flags and its
 * paths from them.  A path of the server that does not start with "/" is
 * from the current directory of the session.  A failure is printed where
 * it happens; whether it ends the session is the caller's choice.
 */

#include <errno.h>
#include <glob.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "sftp-command.h"

/* The characters a pattern takes as wildcards, and the one that quotes. */
#define COMMAND_WILDCARDS	"*?[]\\"

/* The shell of "!" when SHELL does not name one. */
#define COMMAND_SHELL		"/bin/sh"

/* The room for the flags of one command, its NUL counted. */
#define COMMAND_FLAGS_MAX	16U

/* The mode asked for a new directory of the server, before its umask. */
#define COMMAND_DIRECTORY_MODE	0777U

/* The largest mode chmod and lumask take. */
#define COMMAND_MODE_MAX	07777UL
#define COMMAND_UMASK_MAX	0777UL

/* The largest user or group id chown and chgrp take. */
#define COMMAND_ID_MAX		0xfffffffeUL

/* The commands. */
enum command_id {
	COMMAND_UNKNOWN,
	COMMAND_CD,
	COMMAND_CHGRP,
	COMMAND_CHMOD,
	COMMAND_CHOWN,
	COMMAND_EXTENSION,
	COMMAND_GET,
	COMMAND_HELP,
	COMMAND_LCD,
	COMMAND_LLS,
	COMMAND_LMKDIR,
	COMMAND_LN,
	COMMAND_LPWD,
	COMMAND_LS,
	COMMAND_LUMASK,
	COMMAND_MKDIR,
	COMMAND_PROGRESS,
	COMMAND_PUT,
	COMMAND_PWD,
	COMMAND_QUIT,
	COMMAND_REGET,
	COMMAND_RENAME,
	COMMAND_REPUT,
	COMMAND_RM,
	COMMAND_RMDIR,
	COMMAND_SYMLINK,
	COMMAND_VERSION
};

/* A command's name and what it is. */
struct command_name {
	const char *name;
	enum command_id id;
};

/* The names a line may start with, in any case. */
static const struct command_name command_names[] = {
	{ "?", COMMAND_HELP },
	{ "bye", COMMAND_QUIT },
	{ "cd", COMMAND_CD },
	{ "chdir", COMMAND_CD },
	{ "chgrp", COMMAND_CHGRP },
	{ "chmod", COMMAND_CHMOD },
	{ "chown", COMMAND_CHOWN },
	{ "copy", COMMAND_EXTENSION },
	{ "cp", COMMAND_EXTENSION },
	{ "df", COMMAND_EXTENSION },
	{ "dir", COMMAND_LS },
	{ "exit", COMMAND_QUIT },
	{ "get", COMMAND_GET },
	{ "help", COMMAND_HELP },
	{ "lchdir", COMMAND_LCD },
	{ "lcd", COMMAND_LCD },
	{ "lls", COMMAND_LLS },
	{ "lmkdir", COMMAND_LMKDIR },
	{ "ln", COMMAND_LN },
	{ "lpwd", COMMAND_LPWD },
	{ "ls", COMMAND_LS },
	{ "lumask", COMMAND_LUMASK },
	{ "mget", COMMAND_GET },
	{ "mkdir", COMMAND_MKDIR },
	{ "mput", COMMAND_PUT },
	{ "progress", COMMAND_PROGRESS },
	{ "put", COMMAND_PUT },
	{ "pwd", COMMAND_PWD },
	{ "quit", COMMAND_QUIT },
	{ "reget", COMMAND_REGET },
	{ "rename", COMMAND_RENAME },
	{ "reput", COMMAND_REPUT },
	{ "rm", COMMAND_RM },
	{ "rmdir", COMMAND_RMDIR },
	{ "symlink", COMMAND_SYMLINK },
	{ "version", COMMAND_VERSION }
};

/* The words of sftp(1); the commands that need server extensions are left out. */
static const char *const command_help_lines[] = {
	"bye                                Quit sftp",
	"cd path                            Change remote directory to 'path'",
	"chgrp grp path                     Change group of file 'path' to 'grp'",
	"chmod mode path                    Change permissions of file 'path' to 'mode'",
	"chown own path                     Change owner of file 'path' to 'own'",
	"exit                               Quit sftp",
	"get [-apR] remote [local]          Download file",
	"help                               Display this help text",
	"lcd path                           Change local directory to 'path'",
	"lls [ls-options [path]]            Display local directory listing",
	"lmkdir path                        Create local directory",
	"ln -s oldpath newpath              Link remote file (-s for symlink)",
	"lpwd                               Print local working directory",
	"ls [-1afhlnrSt] [path]             Display remote directory listing",
	"lumask umask                       Set local umask to 'umask'",
	"mkdir path                         Create remote directory",
	"progress                           Toggle display of progress meter",
	"put [-apR] local [remote]          Upload file",
	"pwd                                Display remote working directory",
	"quit                               Quit sftp",
	"reget [-pR] remote [local]         Resume download file",
	"rename oldpath newpath             Rename remote file",
	"reput [-pR] local [remote]         Resume upload file",
	"rm path                            Delete remote file",
	"rmdir path                         Remove remote directory",
	"symlink oldpath newpath            Symlink remote file",
	"version                            Show SFTP version",
	"!command                           Execute 'command' in local shell",
	"!                                  Escape to local shell",
	"?                                  Synonym for help"
};

static enum command_id command_find(const char *name, size_t size);
static int command_dispatch(struct sftp_session *session, enum command_id id, const char *name, const struct sftp_words *words);
static int command_transfer(struct sftp_session *session, enum command_id id, const char *name, const struct sftp_words *words);
static int command_get(struct sftp_session *session, const struct xfer_copy_options *options, const struct sftp_words *words, unsigned index);
static int command_put(struct sftp_session *session, const struct xfer_copy_options *options, const struct sftp_words *words, unsigned index);
static void command_destination(const char *to, int directory, const char *name, size_t name_size, char *shown, size_t capacity);
static int command_copy_result(int error, int result);
static int command_match(struct sftp_session *session, const char *pattern, const char *literal, const char *what, struct xfer_list *matches);
static int command_cd(struct sftp_session *session, const struct sftp_words *words, unsigned index);
static int command_remote_one(struct sftp_session *session, enum command_id id, const char *path);
static int command_remote_two(struct sftp_session *session, enum command_id id, const char *first, const char *second);
static int command_change(struct sftp_session *session, enum command_id id, const char *name, const struct sftp_words *words, unsigned index);
static int command_change_one(struct sftp_session *session, enum command_id id, const char *path, unsigned long value);
static int command_local(struct sftp_session *session, enum command_id id, const struct sftp_words *words, unsigned index);
static int command_umask(const struct sftp_words *words, unsigned index);
static int command_read_number(const char *text, unsigned base, unsigned long maximum, unsigned long *value);
static int command_shell(const char *command);
static void command_help(void);
static void command_print_paths(const char *before, const char *first, const char *between, const char *second);
static int command_failure(struct sftp_session *session, int error, const char *what, const char *path, const char *second);

/*
 * Splits a line of arguments into words.
 */
int
sftp_words_split(
	const char *text,
	struct sftp_words *words)
{
	char *literal;
	char *pattern;
	const char *wildcard;
	size_t length;
	size_t at;
	size_t into;
	int quote;
	int quoted;
	char character;

	/* No words yet. */
	memset(words, 0, sizeof(*words));
	length = strlen(text);
	at = 0;
	for (;;) {
		/* Blanks come between words; a "#" where a word would start ends the line. */
		while (text[at] == ' ' || text[at] == '\t')
			at++;

		/* A NUL or a comment ends the words. */
		if (text[at] == '\0' || text[at] == '#')
			break;

		/* More words than the room holds end the split. */
		if (words->count == SFTP_WORDS_MAX)
			return E2BIG;

		/* The two forms of the word, the pattern at most twice as long. */
		literal = malloc(length + 1U);
		pattern = malloc(2U * length + 1U);
		words->literal[words->count] = literal;
		words->pattern[words->count] = pattern;
		words->count++;
		if (literal == NULL || pattern == NULL)
			return ENOMEM;

		/* A word that starts quoted is not read as flags. */
		words->quoted[words->count - 1U] = 0;
		if (text[at] == '"' ||
		    text[at] == '\'' ||
		    text[at] == '\\')
			words->quoted[words->count - 1U] = 1;

		/* Reads the word to the next blank outside quotes. */
		quote = 0;
		into = 0;
		while (text[at] != '\0') {
			character = text[at];
			if (quote == 0 &&
			    (character == ' ' || character == '\t'))
				break;

			/* A quote opens. */
			if (quote == 0 &&
			    (character == '"' || character == '\'')) {
				quote = character;
				at++;
				continue;
			}

			/* The same quote closes it. */
			if (quote != 0 && character == quote) {
				quote = 0;
				at++;
				continue;
			}

			/* A "\" quotes the next character; in quotes only the quote and itself. */
			quoted = 0;
			if (quote != 0)
				quoted = 1;

			/* The character after the "\" is taken as itself. */
			if (character == '\\' &&
			    text[at + 1U] != '\0' &&
			    (quote == 0 ||
			     text[at + 1U] == quote ||
			     text[at + 1U] == '\\')) {
				character = text[at + 1U];
				quoted = 1;
				at++;
			}

			/* Past the character taken. */
			at++;

			/* A quoted wildcard is quoted again in the pattern. */
			*literal++ = character;
			wildcard = strchr(COMMAND_WILDCARDS, character);
			if (quoted && wildcard != NULL)
				pattern[into++] = '\\';

			/* The character itself follows. */
			pattern[into++] = character;
		}

		/* Ends both forms; a quote left open is an error. */
		*literal = '\0';
		pattern[into] = '\0';
		if (quote != 0)
			return EINVAL;
	}

	/* Succeeded: the words are read. */
	return 0;
}

/*
 * Frees the words of a line.
 */
void
sftp_words_free(
	struct sftp_words *words)
{
	unsigned index;

	/* Releases both forms of every word. */
	for (index = 0; index < words->count; index++) {
		free(words->literal[index]);
		free(words->pattern[index]);
	}

	/* Leaves no words. */
	memset(words, 0, sizeof(*words));
}

/*
 * Runs one command line.
 */
int
sftp_command_run(
	struct sftp_session *session,
	const char *line)
{
	struct sftp_words words;
	enum command_id id;
	const char *rest;
	char *command;
	char name[COMMAND_FLAGS_MAX];
	size_t size;
	size_t length;
	int result;
	int error;

	/* Blank lines and comments do nothing. */
	while (*line == ' ' || *line == '\t')
		line++;

	/* A blank line or a comment. */
	if (*line == '\0' || *line == '#')
		return SFTP_DONE;

	/* "!" hands the rest of the line to the shell. */
	if (*line == '!') {
		line++;
		while (*line == ' ' || *line == '\t')
			line++;

		/* Alone, the shell is interactive. */
		if (*line == '\0')
			line = NULL;

		/* The shell runs what is left. */
		result = command_shell(line);
		return result;
	}

	/* The first word names the command. */
	size = strcspn(line, " \t");
	id = command_find(line, size);
	if (id == COMMAND_UNKNOWN) {
		fprintf(stderr, "Invalid command.\n");
		return SFTP_FAILED;
	}

	/* The name is kept for the messages. */
	memset(name, 0, sizeof(name));
	memcpy(name, line, size);
	rest = line + size;
	while (*rest == ' ' || *rest == '\t')
		rest++;

	/* lls runs ls with the rest of the line as it is. */
	if (id == COMMAND_LLS) {
		length = strlen(rest) + 4U;
		command = malloc(length);
		if (command == NULL) {
			fprintf(stderr, "%s\n", strerror(ENOMEM));
			return SFTP_FAILED;
		}

		/* Runs it as ls. */
		(void)snprintf(command, length, "ls %s", rest);
		result = command_shell(command);
		free(command);
		return result;
	}

	/* The other commands read words. */
	error = sftp_words_split(rest, &words);
	if (error != 0) {
		if (error == EINVAL)
			fprintf(stderr, "Unterminated quoted argument\n");
		else
			fprintf(stderr, "%s: %s\n", name, strerror(error));

		/* The words read so far are freed. */
		sftp_words_free(&words);
		return SFTP_FAILED;
	}

	/* Runs the command. */
	result = command_dispatch(session, id, name, &words);
	sftp_words_free(&words);

	/* The command failed, ended the session or asked to leave. */
	if (result != SFTP_DONE)
		return result;

	/* Succeeded: the command ran. */
	return SFTP_DONE;
}

/*
 * Fetches the files of a destination that names them.
 */
int
sftp_fetch(
	struct sftp_session *session,
	char *pattern,
	char *local)
{
	struct sftp_words words;
	int result;

	/* The words of "get pattern [local]", neither of them flags; they are not freed here. */
	memset(&words, 0, sizeof(words));
	words.literal[0] = pattern;
	words.pattern[0] = pattern;
	words.quoted[0] = 1;
	words.count = 1U;
	if (local != NULL) {
		words.literal[1] = local;
		words.pattern[1] = local;
		words.count = 2U;
	}

	/* Runs it as a get. */
	result = command_transfer(session, COMMAND_GET, "get", &words);
	if (result != SFTP_DONE)
		return result;

	/* Succeeded: fetched. */
	return SFTP_DONE;
}

/*
 * Joins the current directory and a path.
 */
int
sftp_path_absolute(
	const struct sftp_session *session,
	const char *path,
	char *absolute,
	size_t capacity)
{
	size_t length;
	int error;

	/* An absolute path stands as it is. */
	length = strlen(path);
	if (path[0] == '/') {
		if (length >= capacity)
			return ENAMETOOLONG;

		/* The NUL travels with the path. */
		memcpy(absolute, path, length + 1U);
		return 0;
	}

	/* Any other is from the current directory. */
	error = xfer_path_join(session->pwd, path, length, absolute, capacity);
	if (error != 0)
		return error;

	/* Succeeded: joined. */
	return 0;
}

/*
 * Joins the current directory, its wildcards quoted, and a pattern.
 */
int
sftp_path_pattern(
	const struct sftp_session *session,
	const char *pattern,
	char *absolute,
	size_t capacity)
{
	char quoted[SFTP_PATTERN_MAX];
	const char *wildcard;
	size_t into;
	size_t at;
	size_t length;
	int error;

	/* An absolute pattern stands as it is. */
	length = strlen(pattern);
	if (pattern[0] == '/') {
		if (length >= capacity)
			return ENAMETOOLONG;

		/* The NUL travels with the pattern. */
		memcpy(absolute, pattern, length + 1U);
		return 0;
	}

	/* The current directory is a name, so its wildcards are quoted. */
	into = 0;
	for (at = 0; session->pwd[at] != '\0'; at++) {
		wildcard = strchr(COMMAND_WILDCARDS, session->pwd[at]);
		if (wildcard != NULL)
			quoted[into++] = '\\';

		/* Then the byte itself. */
		quoted[into++] = session->pwd[at];
	}

	/* Ends the quoted directory. */
	quoted[into] = '\0';

	/* Joins the two. */
	error = xfer_path_join(quoted, pattern, length, absolute, capacity);
	if (error != 0)
		return error;

	/* Succeeded: joined. */
	return 0;
}

/*
 * Prints the failure of a request on the server.
 */
int
sftp_remote_failure(
	struct sftp_session *session,
	int error,
	const char *what,
	const char *path)
{
	int result;

	/* The one path of the request. */
	result = command_failure(session, error, what, path, NULL);

	/* Succeeded: told; whether the session ended. */
	return result;
}

/*
 * Prints a path between quotes on stderr.
 */
void
sftp_print_quoted(
	const char *before,
	const char *path,
	const char *after)
{
	size_t length;

	/* The server's bytes reach the terminal only printable. */
	fprintf(stderr, "%s\"", before);
	length = strlen(path);
	xfer_print_name(stderr, (const uint8_t *)path, length);
	fprintf(stderr, "\"%s\n", after);
}

/*
 * Reads the flags at the start of a command's words.
 */
int
sftp_command_flags(
	const char *name,
	const struct sftp_words *words,
	unsigned *index,
	const char *allowed,
	char *seen,
	size_t size)
{
	const char *word;
	const char *letter;
	size_t count;

	/* No letters yet. */
	count = 0;
	seen[0] = '\0';
	while (*index < words->count) {
		word = words->literal[*index];
		if (words->quoted[*index] ||
		    word[0] != '-' ||
		    word[1] == '\0')
			break;

		/* The word is flags. */
		(*index)++;
		if (word[1] == '-' && word[2] == '\0')
			break;

		/* Takes each letter of the word once. */
		for (word++; *word != '\0'; word++) {
			letter = strchr(allowed, *word);
			if (letter == NULL) {
				fprintf(stderr, "%s: Invalid flag -%c\n", name, *word);
				return 1;
			}

			/* A letter given twice is kept once. */
			letter = strchr(seen, *word);
			if (letter == NULL && count < size - 1U) {
				seen[count++] = *word;
				seen[count] = '\0';
			}
		}
	}

	/* Succeeded: the flags are read. */
	return 0;
}

/* Returns the command named by size bytes of name, in any case. */
static enum command_id
command_find(
	const char *name,
	size_t size)
{
	enum command_id id;
	size_t index;
	size_t length;
	int same;

	/* Looks through the names; none matching leaves the unknown one. */
	id = COMMAND_UNKNOWN;
	for (index = 0; index < sizeof(command_names) / sizeof(command_names[0]); index++) {
		length = strlen(command_names[index].name);
		if (length != size)
			continue;

		/* The same bytes but for case. */
		same = strncasecmp(command_names[index].name, name, size);
		if (same == 0) {
			id = command_names[index].id;
			break;
		}
	}

	/* Succeeded: what the name is. */
	return id;
}

/* Runs a command whose words are read. */
static int
command_dispatch(
	struct sftp_session *session,
	enum command_id id,
	const char *name,
	const struct sftp_words *words)
{
	char seen[COMMAND_FLAGS_MAX];
	const char *allowed;
	const char *path;
	const char *found;
	unsigned index;
	int result;
	int failed;

	/* The commands that read flags of their own. */
	index = 0;
	switch (id) {
	case COMMAND_GET:
	case COMMAND_PUT:
	case COMMAND_REGET:
	case COMMAND_REPUT:
		result = command_transfer(session, id, name, words);
		return result;
	case COMMAND_LS:
		result = sftp_list_command(session, words, index);
		return result;
	case COMMAND_CHGRP:
	case COMMAND_CHMOD:
	case COMMAND_CHOWN:
		result = command_change(session, id, name, words, index);
		return result;
	case COMMAND_QUIT:
		return SFTP_QUIT;
	case COMMAND_HELP:
		command_help();
		return SFTP_DONE;
	case COMMAND_EXTENSION:
		fprintf(stderr, "%s: not supported\n", name);
		return SFTP_FAILED;
	default:
		break;
	}

	/* The rest take "-s" (ln) or no flags. */
	allowed = "";
	if (id == COMMAND_LN)
		allowed = "s";

	/* A flag it does not take was told. */
	failed = sftp_command_flags(name, words, &index, allowed, seen, sizeof(seen));
	if (failed != 0)
		return SFTP_FAILED;

	/* A hard link needs a server extension. */
	if (id == COMMAND_LN) {
		found = strchr(seen, 's');
		if (found == NULL) {
			fprintf(stderr, "%s: hard links are not supported; use ln -s\n", name);
			return SFTP_FAILED;
		}

		/* What is left is the symbolic form. */
		id = COMMAND_SYMLINK;
	}

	/* The commands of one path, of two, and those of this machine. */
	switch (id) {
	case COMMAND_CD:
		result = command_cd(session, words, index);
		break;
	case COMMAND_MKDIR:
	case COMMAND_RMDIR:
	case COMMAND_RM:
		if (index >= words->count) {
			fprintf(stderr, "You must specify a path after a %s command.\n", name);
			return SFTP_FAILED;
		}

		/* rm takes a pattern, the others a name. */
		path = words->literal[index];
		if (id == COMMAND_RM)
			path = words->pattern[index];

		/* Runs it on the one path. */
		result = command_remote_one(session, id, path);
		break;
	case COMMAND_RENAME:
	case COMMAND_SYMLINK:
		if (index + 1U >= words->count) {
			fprintf(stderr, "You must specify two paths after a %s command.\n", name);
			return SFTP_FAILED;
		}

		/* Runs it on the two paths. */
		result = command_remote_two(session, id, words->literal[index], words->literal[index + 1U]);
		break;
	default:
		result = command_local(session, id, words, index);
		break;
	}

	/* The command failed or ended the session. */
	if (result != SFTP_DONE)
		return result;

	/* Succeeded: done. */
	return SFTP_DONE;
}

/* get, put, reget and reput. */
static int
command_transfer(
	struct sftp_session *session,
	enum command_id id,
	const char *name,
	const struct sftp_words *words)
{
	struct xfer_copy_options options;
	char seen[COMMAND_FLAGS_MAX];
	const char *found;
	unsigned index;
	int failed;
	int result;

	/* -a continues, -p and -P keep times, -r and -R copy trees; -f needs a server extension. */
	index = 0;
	failed = sftp_command_flags(name, words, &index, "afpPrR", seen, sizeof(seen));
	if (failed != 0)
		return SFTP_FAILED;

	/* -f would flush the file on the server. */
	found = strchr(seen, 'f');
	if (found != NULL) {
		fprintf(stderr, "%s: -f is not supported\n", name);
		return SFTP_FAILED;
	}

	/* The flags add to those of the command line. */
	options = session->copy;
	options.append = 0;
	if (session->append ||
	    id == COMMAND_REGET ||
	    id == COMMAND_REPUT)
		options.append = 1;

	/* -a continues too. */
	found = strchr(seen, 'a');
	if (found != NULL)
		options.append = 1;

	/* -p and -P keep the times. */
	options.preserve = session->preserve;
	found = strpbrk(seen, "pP");
	if (found != NULL)
		options.preserve = 1;

	/* -r and -R copy trees. */
	options.recurse = session->recurse;
	found = strpbrk(seen, "rR");
	if (found != NULL)
		options.recurse = 1;

	/* What is shown while it copies. */
	options.quiet = 0;
	if (!session->progress)
		options.quiet = 1;

	/* The directories entered are named unless -q. */
	options.entering = NULL;
	if (!session->quiet) {
		options.entering = "Entering";
		if (id == COMMAND_GET || id == COMMAND_REGET)
			options.entering = "Retrieving";
	}

	/* At least the source. */
	if (index >= words->count) {
		fprintf(stderr, "You must specify at least one path after a %s command.\n", name);
		return SFTP_FAILED;
	}

	/* get and reget come here, put and reput go there. */
	if (id == COMMAND_GET || id == COMMAND_REGET)
		result = command_get(session, &options, words, index);
	else
		result = command_put(session, &options, words, index);

	/* The copy failed or lost the connection. */
	if (result != SFTP_DONE)
		return result;

	/* Succeeded: copied. */
	return SFTP_DONE;
}

/* Copies each match of a pattern of the server here. */
static int
command_get(
	struct sftp_session *session,
	const struct xfer_copy_options *options,
	const struct sftp_words *words,
	unsigned index)
{
	struct xfer_list matches;
	struct stat status;
	char pattern[SFTP_PATTERN_MAX];
	char literal[XFER_PATH_MAX + 1U];
	char shown[XFER_PATH_MAX + 1U];
	const char *local;
	const char *into;
	const char *name;
	size_t name_size;
	size_t match;
	unsigned stops;
	unsigned now;
	int directory;
	int found;
	int result;
	int error;

	/* The pattern from the current directory, and the name to say when nothing matches. */
	error = sftp_path_pattern(session, words->pattern[index], pattern, sizeof(pattern));
	if (error == 0)
		error = sftp_path_absolute(session, words->literal[index], literal, sizeof(literal));

	/* A path too long ends the command. */
	if (error != 0) {
		fprintf(stderr, "%s\n", strerror(error));
		return SFTP_FAILED;
	}

	/* A signal from here on ends the command. */
	stops = xfer_link_stop_requests();
	result = command_match(session, pattern, literal, "File", &matches);
	if (result != SFTP_DONE)
		return result;

	/* A name refused fails the command, after the others are copied. */
	if (matches.refused)
		result = SFTP_FAILED;

	/* Where the copies go; several need a directory. */
	local = NULL;
	if (index + 1U < words->count)
		local = words->literal[index + 1U];

	/* Whether the destination is a directory here. */
	directory = 0;
	if (local != NULL) {
		found = stat(local, &status);
		if (found == 0 && S_ISDIR(status.st_mode))
			directory = 1;
	}

	/* Several copies cannot share one name. */
	if (matches.count > 1U &&
	    local != NULL &&
	    !directory) {
		sftp_print_quoted("Multiple paths match, but destination ", local, " is not a directory");
		xfer_list_free(&matches);
		return SFTP_FAILED;
	}

	/* Copies each match, saying where it goes. */
	for (match = 0; match < matches.count; match++) {
		now = xfer_link_stop_requests();
		if (now != stops)
			break;

		/* Says the two names of the copy. */
		if (!session->silent) {
			xfer_last_name(matches.entries[match].name, &name, &name_size);
			command_destination(local, directory, name, name_size, shown, sizeof(shown));
			command_print_paths("Fetching ", matches.entries[match].name, " to ", shown);
		}

		/* Without a destination the copy goes to the current directory. */
		into = local;
		if (into == NULL)
			into = ".";

		/* Copies one. */
		error = xfer_get(session->link, matches.entries[match].name, into, options);
		result = command_copy_result(error, result);
		if (error == EPIPE || error == EINTR)
			break;
	}

	/* A signal between two copies is a failure too. */
	now = xfer_link_stop_requests();
	if (now != stops && result == SFTP_DONE)
		result = SFTP_FAILED;

	/* The matches are done with. */
	xfer_list_free(&matches);

	/* A copy or a name failed, or the connection was lost. */
	if (result != SFTP_DONE)
		return result;

	/* Succeeded: every match is here. */
	return SFTP_DONE;
}

/* Copies each match of a local pattern to the server. */
static int
command_put(
	struct sftp_session *session,
	const struct xfer_copy_options *options,
	const struct sftp_words *words,
	unsigned index)
{
	struct ssh_sftp_attrs attrs;
	glob_t matches;
	char remote[XFER_PATH_MAX + 1U];
	char shown[XFER_PATH_MAX + 1U];
	const char *name;
	const char *reason;
	size_t name_size;
	size_t length;
	size_t match;
	unsigned stops;
	unsigned now;
	int directory;
	int failed;
	int result;
	int error;

	/* The files of this machine the pattern names. */
	memset(&matches, 0, sizeof(matches));
	failed = glob(words->pattern[index], 0, NULL, &matches);
	if (failed != 0) {
		reason = "Failure";
		if (failed == GLOB_NOMATCH)
			reason = "No such file or directory";

		/* Says it for the pattern as typed. */
		length = strlen(words->literal[index]);
		fprintf(stderr, "stat ");
		xfer_print_name(stderr, (const uint8_t *)words->literal[index], length);
		fprintf(stderr, ": %s\n", reason);
		globfree(&matches);
		return SFTP_FAILED;
	}

	/* Where they go; several need a directory there. */
	stops = xfer_link_stop_requests();
	if (index + 1U < words->count) {
		error = sftp_path_absolute(session, words->literal[index + 1U], remote, sizeof(remote));
	} else {
		error = 0;
		(void)snprintf(remote, sizeof(remote), "%s", session->pwd);
	}

	/* A path too long ends the command. */
	if (error != 0) {
		fprintf(stderr, "%s\n", strerror(error));
		globfree(&matches);
		return SFTP_FAILED;
	}

	/* Whether the destination is a directory there. */
	error = xfer_remote_stat(session->link, remote, 1, &attrs);
	if (error == EPIPE) {
		globfree(&matches);
		result = sftp_remote_failure(session, error, "stat remote", remote);
		return result;
	}

	/* One that is not there, or is not a directory, takes a single file. */
	directory = 0;
	if (error == 0 &&
	    (attrs.flags & SSH_FILEXFER_ATTR_PERMISSIONS) != 0 &&
	    S_ISDIR((mode_t)attrs.permissions))
		directory = 1;

	/* Several copies cannot share one name. */
	if (matches.gl_pathc > 1U && !directory) {
		sftp_print_quoted("Multiple paths match, but destination ", remote, " is not a directory");
		globfree(&matches);
		return SFTP_FAILED;
	}

	/* Copies each match, saying where it goes. */
	result = SFTP_DONE;
	for (match = 0; match < matches.gl_pathc; match++) {
		now = xfer_link_stop_requests();
		if (now != stops)
			break;

		/* Says the two names of the copy. */
		if (!session->silent) {
			xfer_last_name(matches.gl_pathv[match], &name, &name_size);
			command_destination(remote, directory, name, name_size, shown, sizeof(shown));
			command_print_paths("Uploading ", matches.gl_pathv[match], " to ", shown);
		}

		/* Copies one. */
		error = xfer_put(session->link, matches.gl_pathv[match], remote, options);
		result = command_copy_result(error, result);
		if (error == EPIPE || error == EINTR)
			break;
	}

	/* A signal between two copies is a failure too. */
	now = xfer_link_stop_requests();
	if (now != stops && result == SFTP_DONE)
		result = SFTP_FAILED;

	/* The matches are done with. */
	globfree(&matches);

	/* A copy failed or the connection was lost. */
	if (result != SFTP_DONE)
		return result;

	/* Succeeded: every match is there. */
	return SFTP_DONE;
}

/* Writes the path a copy of name takes at the destination to (NULL for the current directory). */
static void
command_destination(
	const char *to,
	int directory,
	const char *name,
	size_t name_size,
	char *shown,
	size_t capacity)
{
	int error;

	/* Without a destination the name itself. */
	if (to == NULL) {
		(void)snprintf(shown, capacity, "%.*s", (int)name_size, name);
		return;
	}

	/* Into a directory, the destination and the name. */
	if (directory) {
		error = xfer_path_join(to, name, name_size, shown, capacity);
		if (error == 0)
			return;
	}

	/* Else the destination as it is. */
	(void)snprintf(shown, capacity, "%s", to);
}

/* Turns what a copy returned into how the command stands, result being how it stood. */
static int
command_copy_result(
	int error,
	int result)
{
	/* A lost connection ends the session; the copy said so. */
	if (error == EPIPE)
		return SFTP_LOST;

	/* A failed copy fails the command. */
	if (error != 0 && result == SFTP_DONE)
		return SFTP_FAILED;

	/* Succeeded: the command stands as before. */
	return result;
}

/* Finds the paths of a pattern, saying why when there are none or some were refused. */
static int
command_match(
	struct sftp_session *session,
	const char *pattern,
	const char *literal,
	const char *what,
	struct xfer_list *matches)
{
	const char *ending;
	size_t length;
	int result;
	int same;
	int error;

	/* Asks the server. */
	memset(matches, 0, sizeof(*matches));
	error = xfer_remote_glob(session->link, pattern, matches);
	if (matches->refused)
		fprintf(stderr, "refused a name the server sent\n");

	/* Without paths the reason is told. */
	if (error != 0) {
		xfer_list_free(matches);

		/* Nothing there. */
		if (error == ENOENT) {
			ending = ": No such file or directory";
			same = strcmp(what, "File");
			if (same == 0)
				ending = " not found.";

			/* The pattern as typed, only printable. */
			length = strlen(literal);
			fprintf(stderr, "%s \"", what);
			xfer_print_name(stderr, (const uint8_t *)literal, length);
			fprintf(stderr, "\"%s\n", ending);
			return SFTP_FAILED;
		}

		/* The server failed it. */
		result = sftp_remote_failure(session, error, what, literal);
		return result;
	}

	/* Succeeded: the paths are found. */
	return SFTP_DONE;
}

/* cd: the session's directory becomes the one named, or the first one. */
static int
command_cd(
	struct sftp_session *session,
	const struct sftp_words *words,
	unsigned index)
{
	struct ssh_sftp_attrs attrs;
	char path[XFER_PATH_MAX + 1U];
	char resolved[XFER_PATH_MAX + 1U];
	int result;
	int error;

	/* Without a path, back to where the session started. */
	if (index >= words->count) {
		(void)snprintf(path, sizeof(path), "%s", session->home);
		error = 0;
	} else {
		error = sftp_path_absolute(session, words->literal[index], path, sizeof(path));
	}

	/* A path too long ends the command. */
	if (error != 0) {
		fprintf(stderr, "%s\n", strerror(error));
		return SFTP_FAILED;
	}

	/* The server's own form of it, which must be a directory. */
	error = xfer_remote_realpath(session->link, path, resolved, sizeof(resolved));
	if (error == 0)
		error = xfer_remote_stat(session->link, resolved, 1, &attrs);

	/* A path or the request failed. */
	if (error != 0) {
		result = command_failure(session, error, "stat remote", NULL, NULL);
		return result;
	}


	/* Only a directory can be the current one. */
	if ((attrs.flags & SSH_FILEXFER_ATTR_PERMISSIONS) == 0 || !S_ISDIR((mode_t)attrs.permissions)) {
		sftp_print_quoted("Can't change directory: ", resolved, " is not a directory");
		return SFTP_FAILED;
	}

	/* Succeeded: the session is there. */
	(void)snprintf(session->pwd, sizeof(session->pwd), "%s", resolved);
	return SFTP_DONE;
}

/* mkdir, rmdir and rm; rm takes a pattern. */
static int
command_remote_one(
	struct sftp_session *session,
	enum command_id id,
	const char *path)
{
	struct xfer_list matches;
	char absolute[SFTP_PATTERN_MAX];
	size_t match;
	unsigned stops;
	unsigned now;
	int result;
	int outcome;
	int error;

	/* The path from the current directory. */
	if (id == COMMAND_RM)
		error = sftp_path_pattern(session, path, absolute, sizeof(absolute));
	else
		error = sftp_path_absolute(session, path, absolute, XFER_PATH_MAX + 1U);

	/* A path too long ends the command. */
	if (error != 0) {
		fprintf(stderr, "%s\n", strerror(error));
		return SFTP_FAILED;
	}

	/* The directories are named as they are. */
	if (id == COMMAND_MKDIR) {
		error = xfer_remote_mkdir(session->link, absolute, COMMAND_DIRECTORY_MODE);
		if (error != 0) {
			result = sftp_remote_failure(session, error, "remote mkdir", absolute);
			return result;
		}

		/* Succeeded: made. */
		return SFTP_DONE;
	}

	/* An empty directory is removed. */
	if (id == COMMAND_RMDIR) {
		error = xfer_remote_rmdir(session->link, absolute);
		if (error != 0) {
			result = sftp_remote_failure(session, error, "remote rmdir", absolute);
			return result;
		}


		/* Succeeded: removed. */
		return SFTP_DONE;
	}

	/* rm removes every match, until a signal. */
	stops = xfer_link_stop_requests();
	result = command_match(session, absolute, absolute, "remote delete", &matches);
	if (result != SFTP_DONE)
		return result;

	/* A name refused fails the command, after the others are removed. */
	if (matches.refused)
		result = SFTP_FAILED;

	/* Removes one match after another. */
	for (match = 0; match < matches.count; match++) {
		now = xfer_link_stop_requests();
		if (now != stops) {
			result = SFTP_FAILED;
			break;
		}

		/* Says what goes. */
		if (!session->silent)
			command_print_paths("Removing ", matches.entries[match].name, NULL, NULL);

		/* Removes it. */
		error = xfer_remote_remove(session->link, matches.entries[match].name);
		if (error == 0)
			continue;

		/* The failure says whether the session goes on. */
		outcome = sftp_remote_failure(session, error, "remote delete", matches.entries[match].name);
		result = outcome;
		if (outcome == SFTP_LOST)
			break;
	}

	/* The matches are done with. */
	xfer_list_free(&matches);

	/* A removal or a name failed, or the connection was lost. */
	if (result != SFTP_DONE)
		return result;

	/* Succeeded: every match is gone. */
	return SFTP_DONE;
}

/* rename and symlink. */
static int
command_remote_two(
	struct sftp_session *session,
	enum command_id id,
	const char *first,
	const char *second)
{
	char from[XFER_PATH_MAX + 1U];
	char to[XFER_PATH_MAX + 1U];
	size_t length;
	int result;
	int error;

	/* A link says its target as written; every other path is from the current directory. */
	if (id == COMMAND_SYMLINK) {
		length = strlen(first);
		error = 0;
		if (length > XFER_PATH_MAX)
			error = ENAMETOOLONG;
		else
			memcpy(from, first, length + 1U);
	} else {
		error = sftp_path_absolute(session, first, from, sizeof(from));
	}

	/* Then the other path. */
	if (error == 0)
		error = sftp_path_absolute(session, second, to, sizeof(to));

	/* A path too long ends the command. */
	if (error != 0) {
		fprintf(stderr, "%s\n", strerror(error));
		return SFTP_FAILED;
	}

	/* Asks the server. */
	if (id == COMMAND_SYMLINK) {
		error = xfer_remote_symlink(session->link, from, to);
		if (error != 0) {
			result = command_failure(session, error, "remote symlink", from, to);
			return result;
		}
	} else {
		error = xfer_remote_rename(session->link, from, to);
		if (error != 0) {
			result = command_failure(session, error, "remote rename", from, to);
			return result;
		}
	}

	/* Succeeded: done on the server. */
	return SFTP_DONE;
}

/* chmod, chown and chgrp: a number and a pattern. */
static int
command_change(
	struct sftp_session *session,
	enum command_id id,
	const char *name,
	const struct sftp_words *words,
	unsigned index)
{
	struct xfer_list matches;
	char seen[COMMAND_FLAGS_MAX];
	char pattern[SFTP_PATTERN_MAX];
	unsigned long value;
	unsigned long maximum;
	unsigned base;
	size_t match;
	unsigned stops;
	unsigned now;
	int failed;
	int result;
	int outcome;
	int error;

	/* -h (change a link itself) needs a server extension. */
	failed = sftp_command_flags(name, words, &index, "h", seen, sizeof(seen));
	if (failed != 0)
		return SFTP_FAILED;

	/* No flag of these is taken. */
	if (seen[0] != '\0') {
		fprintf(stderr, "%s: -h is not supported\n", name);
		return SFTP_FAILED;
	}

	/* A mode in octal, or a numeric user or group. */
	base = 10U;
	maximum = COMMAND_ID_MAX;
	if (id == COMMAND_CHMOD) {
		base = 8U;
		maximum = COMMAND_MODE_MAX;
	}

	/* The number comes first. */
	error = EINVAL;
	if (index < words->count)
		error = command_read_number(words->literal[index], base, maximum, &value);

	/* No number was given. */
	if (error != 0) {
		fprintf(stderr, "You must supply a numeric argument to the %s command.\n", name);
		return SFTP_FAILED;
	}

	/* The path comes after it. */
	index++;
	if (index >= words->count) {
		fprintf(stderr, "You must specify a path after a %s command.\n", name);
		return SFTP_FAILED;
	}

	/* Every match is changed, until a signal. */
	stops = xfer_link_stop_requests();
	error = sftp_path_pattern(session, words->pattern[index], pattern, sizeof(pattern));
	if (error != 0) {
		fprintf(stderr, "%s\n", strerror(error));
		return SFTP_FAILED;
	}

	/* The files the pattern names. */
	result = command_match(session, pattern, pattern, "remote setstat", &matches);
	if (result != SFTP_DONE)
		return result;

	/* A name refused fails the command, after the others are changed. */
	if (matches.refused)
		result = SFTP_FAILED;

	/* Changes one match after another. */
	for (match = 0; match < matches.count; match++) {
		now = xfer_link_stop_requests();
		if (now != stops) {
			result = SFTP_FAILED;
			break;
		}

		/* Changes it. */
		outcome = command_change_one(session, id, matches.entries[match].name, value);
		if (outcome != SFTP_DONE)
			result = outcome;

		/* A lost connection ends the loop. */
		if (outcome == SFTP_LOST)
			break;
	}

	/* The matches are done with. */
	xfer_list_free(&matches);

	/* A change or a name failed, or the connection was lost. */
	if (result != SFTP_DONE)
		return result;

	/* Succeeded: every match is changed. */
	return SFTP_DONE;
}

/* Changes the mode, the user or the group of one path. */
static int
command_change_one(
	struct sftp_session *session,
	enum command_id id,
	const char *path,
	unsigned long value)
{
	struct ssh_sftp_attrs before;
	struct ssh_sftp_attrs attrs;
	const char *said;
	int result;
	int error;

	/* The user and the group travel together, so the other one is read first. */
	memset(&attrs, 0, sizeof(attrs));
	if (id == COMMAND_CHMOD) {
		attrs.flags = SSH_FILEXFER_ATTR_PERMISSIONS;
		attrs.permissions = (uint32_t)value;
		if (!session->silent)
			command_print_paths("Changing mode on ", path, NULL, NULL);
	} else {
		error = xfer_remote_stat(session->link, path, 1, &before);
		if (error == 0 && (before.flags & SSH_FILEXFER_ATTR_UIDGID) == 0)
			error = EIO;

		/* The owners could not be read. */
		if (error != 0) {
			result = sftp_remote_failure(session, error, "remote stat", path);
			return result;
		}


		/* The one not named keeps its value. */
		attrs.flags = SSH_FILEXFER_ATTR_UIDGID;
		attrs.uid = before.uid;
		attrs.gid = before.gid;
		if (id == COMMAND_CHOWN) {
			attrs.uid = (uint32_t)value;
			said = "Changing owner on ";
		} else {
			attrs.gid = (uint32_t)value;
			said = "Changing group on ";
		}

		/* Says what changes. */
		if (!session->silent)
			command_print_paths(said, path, NULL, NULL);
	}

	/* Asks the server. */
	error = xfer_remote_setstat(session->link, path, &attrs);
	if (error != 0) {
		result = sftp_remote_failure(session, error, "remote setstat", path);
		return result;
	}

	/* Succeeded: it is changed. */
	return SFTP_DONE;
}

/* The commands of this machine and of the session itself. */
static int
command_local(
	struct sftp_session *session,
	enum command_id id,
	const struct sftp_words *words,
	unsigned index)
{
	char directory[XFER_PATH_MAX + 1U];
	const char *path;
	const char *found;
	int failed;
	int result;

	/* The path, when the command reads one. */
	path = NULL;
	if (index < words->count)
		path = words->literal[index];

	/* Runs the command. */
	switch (id) {
	case COMMAND_PWD:
		command_print_paths("Remote working directory: ", session->pwd, NULL, NULL);
		break;
	case COMMAND_LPWD:
		found = getcwd(directory, sizeof(directory));
		if (found == NULL) {
			fprintf(stderr, "Couldn't get local cwd: %s\n", strerror(errno));
			return SFTP_FAILED;
		}

		/* Says it. */
		command_print_paths("Local working directory: ", directory, NULL, NULL);
		break;
	case COMMAND_LCD:
		if (path == NULL)
			path = getenv("HOME");

		/* HOME may be unset too. */
		if (path == NULL)
			path = ".";

		/* Goes there. */
		failed = chdir(path);
		if (failed != 0) {
			fprintf(stderr, "Couldn't change local directory to \"%s\": %s\n", path, strerror(errno));
			return SFTP_FAILED;
		}

		break;
	case COMMAND_LMKDIR:
		if (path == NULL) {
			fprintf(stderr, "You must specify a path after a lmkdir command.\n");
			return SFTP_FAILED;
		}

		/* Makes it. */
		failed = mkdir(path, COMMAND_DIRECTORY_MODE);
		if (failed != 0) {
			fprintf(stderr, "Couldn't create local directory \"%s\": %s\n", path, strerror(errno));
			return SFTP_FAILED;
		}

		break;
	case COMMAND_LUMASK:
		result = command_umask(words, index);
		return result;
	case COMMAND_PROGRESS:
		if (session->progress)
			session->progress = 0;
		else
			session->progress = 1;

		/* Says which way it went. */
		if (session->progress)
			printf("Progress meter enabled\n");
		else
			printf("Progress meter disabled\n");

		break;
	case COMMAND_VERSION:
		printf("SFTP protocol version %u\n", (unsigned)SSH_SFTP_VERSION);
		break;
	default:
		fprintf(stderr, "Invalid command.\n");
		return SFTP_FAILED;
	}

	/* Succeeded: done here. */
	return SFTP_DONE;
}

/* lumask: the umask of this process, in octal. */
static int
command_umask(
	const struct sftp_words *words,
	unsigned index)
{
	unsigned long value;
	int error;

	/* The mask is an octal number. */
	error = EINVAL;
	if (index < words->count)
		error = command_read_number(words->literal[index], 8U, COMMAND_UMASK_MAX, &value);

	/* No number was given. */
	if (error != 0) {
		fprintf(stderr, "You must supply a numeric argument to the lumask command.\n");
		return SFTP_FAILED;
	}

	/* Sets it. */
	(void)umask((mode_t)value);
	printf("Local umask: %03lo\n", value);

	/* Succeeded: set. */
	return SFTP_DONE;
}

/* Reads a number in a base of 8 or 10, at most maximum; returns 0 or EINVAL. */
static int
command_read_number(
	const char *text,
	unsigned base,
	unsigned long maximum,
	unsigned long *value)
{
	char *end;

	/* Digits of the base only. */
	if (text[0] < '0' || text[0] >= (char)('0' + base))
		return EINVAL;

	/* The whole text is one number in range. */
	errno = 0;
	*value = strtoul(text, &end, (int)base);
	if (errno != 0 ||
	    *end != '\0' ||
	    *value > maximum)
		return EINVAL;

	/* Succeeded: *value is the number. */
	return 0;
}

/* Runs the shell with a command, or alone; a failing command does not fail sftp. */
static int
command_shell(
	const char *command)
{
	const char *shell;
	pid_t child;
	pid_t waited;
	int status;

	/* The user's shell. */
	shell = getenv("SHELL");
	if (shell == NULL || shell[0] == '\0')
		shell = COMMAND_SHELL;

	/* What sftp has printed goes out before the shell's output. */
	(void)fflush(stdout);

	/* The child takes the signals as a shell expects them. */
	child = fork();
	if (child < 0) {
		fprintf(stderr, "Couldn't fork: %s\n", strerror(errno));
		return SFTP_FAILED;
	}

	/* In the child the shell takes its place. */
	if (child == 0) {
		(void)signal(SIGPIPE, SIG_DFL);
		if (command == NULL)
			(void)execl(shell, shell, (char *)NULL);
		else
			(void)execl(shell, shell, "-c", command, (char *)NULL);

		/* Only reached when the shell did not start. */
		fprintf(stderr, "Couldn't execute \"%s\": %s\n", shell, strerror(errno));
		_exit(127);
	}

	/* Waits for it, past signals meant for it. */
	for (;;) {
		waited = waitpid(child, &status, 0);
		if (waited == child)
			break;

		/* Another failure of the wait. */
		if (errno != EINTR)
			return SFTP_FAILED;
	}

	/* Says how it ended when not with 0. */
	if (WIFEXITED(status) && WEXITSTATUS(status) != 0)
		fprintf(stderr, "Shell exited with status %d\n", WEXITSTATUS(status));
	else if (!WIFEXITED(status))
		fprintf(stderr, "Shell exited abnormally\n");

	/* Succeeded: the shell ran, however it ended. */
	return SFTP_DONE;
}

/* help and "?". */
static void
command_help(void)
{
	size_t index;

	/* One line each. */
	for (index = 0; index < sizeof(command_help_lines) / sizeof(command_help_lines[0]); index++)
		printf("%s\n", command_help_lines[index]);
}

/* Prints before, a path, and, when between is given, between and a second path, on stdout. */
static void
command_print_paths(
	const char *before,
	const char *first,
	const char *between,
	const char *second)
{
	size_t length;

	/* The bytes of the server reach the terminal only printable. */
	fputs(before, stdout);
	length = strlen(first);
	xfer_print_name(stdout, (const uint8_t *)first, length);
	if (between != NULL) {
		fputs(between, stdout);
		length = strlen(second);
		xfer_print_name(stdout, (const uint8_t *)second, length);
	}

	/* Ends the line. */
	fputc('\n', stdout);
}

/*
 * Prints "what "path" to "second": reason" for a failed request, leaving
 * out the paths that are NULL; returns SFTP_LOST for an ended connection,
 * else SFTP_FAILED.
 */
static int
command_failure(
	struct sftp_session *session,
	int error,
	const char *what,
	const char *path,
	const char *second)
{
	const uint8_t *detail;
	const char *reason;
	size_t detail_size;
	size_t length;
	int same;

	/* A connection that ended is the end of the session. */
	if (error == EPIPE) {
		fprintf(stderr, "Connection closed\n");
		return SFTP_LOST;
	}

	/* The server's general failure comes with its words. */
	detail = xfer_remote_detail(session->link, error, &detail_size);
	reason = strerror(error);
	if (error == EIO) {
		reason = "Failure";
		if (detail_size == 7U) {
			same = memcmp(detail, reason, detail_size);
			if (same == 0)
				detail_size = 0;
		}
	}

	/* What failed, on which paths, and why. */
	fputs(what, stderr);
	if (path != NULL) {
		fputs(" \"", stderr);
		length = strlen(path);
		xfer_print_name(stderr, (const uint8_t *)path, length);
		fputc('"', stderr);
	}

	/* The second path follows the first. */
	if (second != NULL) {
		fputs(" to \"", stderr);
		length = strlen(second);
		xfer_print_name(stderr, (const uint8_t *)second, length);
		fputc('"', stderr);
	}

	/* Then why. */
	fprintf(stderr, ": %s", reason);
	if (detail_size > 0) {
		fputs(": ", stderr);
		xfer_print_name(stderr, detail, detail_size);
	}

	/* Ends the line. */
	fputc('\n', stderr);

	/* Succeeded: told; the command failed. */
	return SFTP_FAILED;
}
