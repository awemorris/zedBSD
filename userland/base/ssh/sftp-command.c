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
		if (text[at] == '\0' || text[at] == '#')
			break;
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
		words->quoted[words->count - 1U] = text[at] == '"' || text[at] == '\'' || text[at] == '\\';

		/* Reads the word to the next blank outside quotes. */
		quote = 0;
		into = 0;
		while (text[at] != '\0') {
			character = text[at];
			if (quote == 0 && (character == ' ' || character == '\t'))
				break;
			if (quote == 0 && (character == '"' || character == '\'')) {
				quote = character;
				at++;
				continue;
			}
			if (quote != 0 && character == quote) {
				quote = 0;
				at++;
				continue;
			}

			/* A "\" quotes the next character; in quotes only the quote and itself. */
			quoted = quote != 0;
			if (character == '\\' && text[at + 1U] != '\0' && (quote == 0 || text[at + 1U] == quote || text[at + 1U] == '\\')) {
				character = text[at + 1U];
				quoted = 1;
				at++;
			}
			at++;

			/* A quoted wildcard is quoted again in the pattern. */
			*literal++ = character;
			wildcard = strchr(COMMAND_WILDCARDS, character);
			if (quoted && wildcard != NULL)
				pattern[into++] = '\\';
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
	if (*line == '\0' || *line == '#')
		return SFTP_DONE;

	/* "!" hands the rest of the line to the shell. */
	if (*line == '!') {
		line++;
		while (*line == ' ' || *line == '\t')
			line++;
		if (*line == '\0')
			line = NULL;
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
		sftp_words_free(&words);
		return SFTP_FAILED;
	}
	result = command_dispatch(session, id, name, &words);
	sftp_words_free(&words);

	/* The command said how it ended. */
	return result;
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
	result = command_transfer(session, COMMAND_GET, "get", &words);
	return result;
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
		memcpy(absolute, path, length + 1U);
		return 0;
	}

	/* Any other is from the current directory. */
	error = xfer_path_join(session->pwd, path, length, absolute, capacity);
	return error;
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
		memcpy(absolute, pattern, length + 1U);
		return 0;
	}

	/* The current directory is a name, so its wildcards are quoted. */
	into = 0;
	for (at = 0; session->pwd[at] != '\0'; at++) {
		wildcard = strchr(COMMAND_WILDCARDS, session->pwd[at]);
		if (wildcard != NULL)
			quoted[into++] = '\\';
		quoted[into++] = session->pwd[at];
	}
	quoted[into] = '\0';

	/* Joins the two. */
	error = xfer_path_join(quoted, pattern, length, absolute, capacity);
	return error;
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
	/* The server's bytes reach the terminal only printable. */
	fprintf(stderr, "%s\"", before);
	xfer_print_name(stderr, (const uint8_t *)path, strlen(path));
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
		if (words->quoted[*index] || word[0] != '-' || word[1] == '\0')
			break;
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
	size_t index;
	size_t length;
	int same;

	/* Looks through the names. */
	for (index = 0; index < sizeof(command_names) / sizeof(command_names[0]); index++) {
		length = strlen(command_names[index].name);
		if (length != size)
			continue;
		same = strncasecmp(command_names[index].name, name, size);
		if (same == 0)
			return command_names[index].id;
	}

	/* Not a command. */
	return COMMAND_UNKNOWN;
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
		path = words->literal[index];
		if (id == COMMAND_RM)
			path = words->pattern[index];
		result = command_remote_one(session, id, path);
		break;
	case COMMAND_RENAME:
	case COMMAND_SYMLINK:
		if (index + 1U >= words->count) {
			fprintf(stderr, "You must specify two paths after a %s command.\n", name);
			return SFTP_FAILED;
		}
		result = command_remote_two(session, id, words->literal[index], words->literal[index + 1U]);
		break;
	default:
		result = command_local(session, id, words, index);
		break;
	}

	/* The command said how it ended. */
	return result;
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
	int download;
	int failed;
	int result;

	/* -a continues, -p and -P keep times, -r and -R copy trees; -f needs a server extension. */
	index = 0;
	failed = sftp_command_flags(name, words, &index, "afpPrR", seen, sizeof(seen));
	if (failed != 0)
		return SFTP_FAILED;
	found = strchr(seen, 'f');
	if (found != NULL) {
		fprintf(stderr, "%s: -f is not supported\n", name);
		return SFTP_FAILED;
	}

	/* The flags add to those of the command line. */
	options = session->copy;
	options.append = session->append || id == COMMAND_REGET || id == COMMAND_REPUT;
	found = strchr(seen, 'a');
	if (found != NULL)
		options.append = 1;
	options.preserve = session->preserve;
	found = strpbrk(seen, "pP");
	if (found != NULL)
		options.preserve = 1;
	options.recurse = session->recurse;
	found = strpbrk(seen, "rR");
	if (found != NULL)
		options.recurse = 1;

	/* What is shown while it copies. */
	options.quiet = !session->progress;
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
	download = id == COMMAND_GET || id == COMMAND_REGET;
	if (download)
		result = command_get(session, &options, words, index);
	else
		result = command_put(session, &options, words, index);

	/* The copy said how it ended. */
	return result;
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
	if (error != 0) {
		fprintf(stderr, "%s\n", strerror(error));
		return SFTP_FAILED;
	}
	stops = xfer_link_stop_requests();
	result = command_match(session, pattern, literal, "File", &matches);
	if (result != SFTP_DONE)
		return result;
	if (matches.refused)
		result = SFTP_FAILED;

	/* Where the copies go; several need a directory. */
	local = NULL;
	if (index + 1U < words->count)
		local = words->literal[index + 1U];
	directory = 0;
	if (local != NULL) {
		found = stat(local, &status);
		if (found == 0 && S_ISDIR(status.st_mode))
			directory = 1;
	}
	if (matches.count > 1U && local != NULL && !directory) {
		sftp_print_quoted("Multiple paths match, but destination ", local, " is not a directory");
		xfer_list_free(&matches);
		return SFTP_FAILED;
	}

	/* Copies each match, saying where it goes. */
	for (match = 0; match < matches.count; match++) {
		now = xfer_link_stop_requests();
		if (now != stops)
			break;
		if (!session->silent) {
			xfer_last_name(matches.entries[match].name, &name, &name_size);
			command_destination(local, directory, name, name_size, shown, sizeof(shown));
			command_print_paths("Fetching ", matches.entries[match].name, " to ", shown);
		}
		error = xfer_get(session->link, matches.entries[match].name, local == NULL ? "." : local, options);
		result = command_copy_result(error, result);
		if (error == EPIPE || error == EINTR)
			break;
	}

	/* A signal between two copies is a failure too. */
	now = xfer_link_stop_requests();
	if (now != stops && result == SFTP_DONE)
		result = SFTP_FAILED;
	xfer_list_free(&matches);
	return result;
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
	if (error != 0) {
		fprintf(stderr, "%s\n", strerror(error));
		globfree(&matches);
		return SFTP_FAILED;
	}
	error = xfer_remote_stat(session->link, remote, 1, &attrs);
	if (error == EPIPE) {
		globfree(&matches);
		return sftp_remote_failure(session, error, "stat remote", remote);
	}
	directory = error == 0 && (attrs.flags & SSH_FILEXFER_ATTR_PERMISSIONS) != 0 && S_ISDIR((mode_t)attrs.permissions);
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
		if (!session->silent) {
			xfer_last_name(matches.gl_pathv[match], &name, &name_size);
			command_destination(remote, directory, name, name_size, shown, sizeof(shown));
			command_print_paths("Uploading ", matches.gl_pathv[match], " to ", shown);
		}
		error = xfer_put(session->link, matches.gl_pathv[match], remote, options);
		result = command_copy_result(error, result);
		if (error == EPIPE || error == EINTR)
			break;
	}

	/* A signal between two copies is a failure too. */
	now = xfer_link_stop_requests();
	if (now != stops && result == SFTP_DONE)
		result = SFTP_FAILED;
	globfree(&matches);
	return result;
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
	if (error != 0 && result == SFTP_DONE)
		return SFTP_FAILED;

	/* As before. */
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
	int same;
	int error;

	/* Asks the server. */
	memset(matches, 0, sizeof(*matches));
	error = xfer_remote_glob(session->link, pattern, matches);
	if (matches->refused)
		fprintf(stderr, "refused a name the server sent\n");
	if (error == 0)
		return SFTP_DONE;
	xfer_list_free(matches);

	/* Nothing there. */
	if (error == ENOENT) {
		ending = ": No such file or directory";
		same = strcmp(what, "File");
		if (same == 0)
			ending = " not found.";
		length = strlen(literal);
		fprintf(stderr, "%s \"", what);
		xfer_print_name(stderr, (const uint8_t *)literal, length);
		fprintf(stderr, "\"%s\n", ending);
		return SFTP_FAILED;
	}

	/* The server failed it. */
	return sftp_remote_failure(session, error, what, literal);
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
	int error;

	/* Without a path, back to where the session started. */
	if (index >= words->count) {
		(void)snprintf(path, sizeof(path), "%s", session->home);
		error = 0;
	} else {
		error = sftp_path_absolute(session, words->literal[index], path, sizeof(path));
	}
	if (error != 0) {
		fprintf(stderr, "%s\n", strerror(error));
		return SFTP_FAILED;
	}

	/* The server's own form of it, which must be a directory. */
	error = xfer_remote_realpath(session->link, path, resolved, sizeof(resolved));
	if (error == 0)
		error = xfer_remote_stat(session->link, resolved, 1, &attrs);
	if (error != 0)
		return command_failure(session, error, "stat remote", NULL, NULL);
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
	if (error != 0) {
		fprintf(stderr, "%s\n", strerror(error));
		return SFTP_FAILED;
	}

	/* The directories are named as they are. */
	if (id == COMMAND_MKDIR) {
		error = xfer_remote_mkdir(session->link, absolute, COMMAND_DIRECTORY_MODE);
		if (error != 0)
			return sftp_remote_failure(session, error, "remote mkdir", absolute);
		return SFTP_DONE;
	}
	if (id == COMMAND_RMDIR) {
		error = xfer_remote_rmdir(session->link, absolute);
		if (error != 0)
			return sftp_remote_failure(session, error, "remote rmdir", absolute);
		return SFTP_DONE;
	}

	/* rm removes every match, until a signal. */
	stops = xfer_link_stop_requests();
	result = command_match(session, absolute, absolute, "remote delete", &matches);
	if (result != SFTP_DONE)
		return result;
	if (matches.refused)
		result = SFTP_FAILED;
	for (match = 0; match < matches.count; match++) {
		now = xfer_link_stop_requests();
		if (now != stops) {
			result = SFTP_FAILED;
			break;
		}
		if (!session->silent)
			command_print_paths("Removing ", matches.entries[match].name, NULL, NULL);
		error = xfer_remote_remove(session->link, matches.entries[match].name);
		if (error == 0)
			continue;
		outcome = sftp_remote_failure(session, error, "remote delete", matches.entries[match].name);
		result = outcome;
		if (outcome == SFTP_LOST)
			break;
	}
	xfer_list_free(&matches);
	return result;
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
	if (error == 0)
		error = sftp_path_absolute(session, second, to, sizeof(to));
	if (error != 0) {
		fprintf(stderr, "%s\n", strerror(error));
		return SFTP_FAILED;
	}

	/* Asks the server. */
	if (id == COMMAND_SYMLINK) {
		error = xfer_remote_symlink(session->link, from, to);
		if (error != 0)
			return command_failure(session, error, "remote symlink", from, to);
	} else {
		error = xfer_remote_rename(session->link, from, to);
		if (error != 0)
			return command_failure(session, error, "remote rename", from, to);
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
	error = EINVAL;
	if (index < words->count)
		error = command_read_number(words->literal[index], base, maximum, &value);
	if (error != 0) {
		fprintf(stderr, "You must supply a numeric argument to the %s command.\n", name);
		return SFTP_FAILED;
	}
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
	result = command_match(session, pattern, pattern, "remote setstat", &matches);
	if (result != SFTP_DONE)
		return result;
	if (matches.refused)
		result = SFTP_FAILED;
	for (match = 0; match < matches.count; match++) {
		now = xfer_link_stop_requests();
		if (now != stops) {
			result = SFTP_FAILED;
			break;
		}
		outcome = command_change_one(session, id, matches.entries[match].name, value);
		if (outcome != SFTP_DONE)
			result = outcome;
		if (outcome == SFTP_LOST)
			break;
	}
	xfer_list_free(&matches);
	return result;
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
		if (error != 0)
			return sftp_remote_failure(session, error, "remote stat", path);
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
		if (!session->silent)
			command_print_paths(said, path, NULL, NULL);
	}

	/* Asks the server. */
	error = xfer_remote_setstat(session->link, path, &attrs);
	if (error != 0)
		return sftp_remote_failure(session, error, "remote setstat", path);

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
		command_print_paths("Local working directory: ", directory, NULL, NULL);
		break;
	case COMMAND_LCD:
		if (path == NULL)
			path = getenv("HOME");
		if (path == NULL)
			path = ".";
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
		session->progress = !session->progress;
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
	if (error != 0) {
		fprintf(stderr, "You must supply a numeric argument to the lumask command.\n");
		return SFTP_FAILED;
	}

	/* Sets it. */
	(void)umask((mode_t)value);
	printf("Local umask: %03lo\n", value);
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
	errno = 0;
	*value = strtoul(text, &end, (int)base);
	if (errno != 0 || *end != '\0' || *value > maximum)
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
	(void)fflush(stdout);

	/* The child takes the signals as a shell expects them. */
	child = fork();
	if (child < 0) {
		fprintf(stderr, "Couldn't fork: %s\n", strerror(errno));
		return SFTP_FAILED;
	}
	if (child == 0) {
		(void)signal(SIGPIPE, SIG_DFL);
		if (command == NULL)
			(void)execl(shell, shell, (char *)NULL);
		else
			(void)execl(shell, shell, "-c", command, (char *)NULL);
		fprintf(stderr, "Couldn't execute \"%s\": %s\n", shell, strerror(errno));
		_exit(127);
	}

	/* Waits for it, past signals meant for it. */
	for (;;) {
		waited = waitpid(child, &status, 0);
		if (waited == child)
			break;
		if (errno != EINTR)
			return SFTP_FAILED;
	}

	/* Says how it ended when not with 0. */
	if (WIFEXITED(status) && WEXITSTATUS(status) != 0)
		fprintf(stderr, "Shell exited with status %d\n", WEXITSTATUS(status));
	else if (!WIFEXITED(status))
		fprintf(stderr, "Shell exited abnormally\n");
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
	/* The bytes of the server reach the terminal only printable. */
	fputs(before, stdout);
	xfer_print_name(stdout, (const uint8_t *)first, strlen(first));
	if (between != NULL) {
		fputs(between, stdout);
		xfer_print_name(stdout, (const uint8_t *)second, strlen(second));
	}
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
		xfer_print_name(stderr, (const uint8_t *)path, strlen(path));
		fputc('"', stderr);
	}
	if (second != NULL) {
		fputs(" to \"", stderr);
		xfer_print_name(stderr, (const uint8_t *)second, strlen(second));
		fputc('"', stderr);
	}
	fprintf(stderr, ": %s", reason);
	if (detail_size > 0) {
		fputs(": ", stderr);
		xfer_print_name(stderr, detail, detail_size);
	}
	fputc('\n', stderr);

	/* The command failed. */
	return SFTP_FAILED;
}
