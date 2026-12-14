/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The helpers of the mailx utility: memory, growing strings, lists, file
 * names, and the starting of the shell and the editor.
 */

#include "userland/base/mailx/mailx.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wordexp.h>

/* The smallest capacity a buffer or list is grown to. */
#define MX_MINIMUM_CAPACITY 16

/*
 * The text of the previous shell command.
 *
 * The ! command and the ~! escape share it, so that a ! in a new command can
 * stand for the one before.  It is empty until a command has been run.
 */
static struct mx_buf previous_command;

/*
 * The text mx_bang_expand hands out.
 *
 * It lives until the next call, which is when the caller has finished with it.
 */
static struct mx_buf expanded_command;

static int ascii_lower(int character);
static void buf_reserve(struct mx_buf *buf, size_t extra);
static char *folder_prefix(const char *name);
static int run_program(const char *path, char *const argv[], int input, int output);
static const char *shell_path(void);

/*
 * Allocates memory, ending the program with a message if there is none.
 *
 * A request for zero bytes is given one byte so that the result is never NULL.
 */
void *
mx_alloc(
	size_t size)
{
	void *memory;

	/* Asks for at least one byte, so that a request for none is not mistaken for a failure. */
	if (size == 0)
		size = 1;

	/* Allocates the memory; a program that cannot allocate cannot go on. */
	memory = malloc(size);
	if (memory == NULL) {
		fprintf(stderr, "mailx: out of memory\n");
		exit(1);
	}

	/* Succeeded: the caller owns the memory. */
	return memory;
}

/*
 * Resizes memory, ending the program with a message if there is none.
 */
void *
mx_realloc(
	void *old,
	size_t size)
{
	void *memory;

	/* Asks for at least one byte, so that a request for none is not mistaken for a failure. */
	if (size == 0)
		size = 1;

	/* Resizes the memory; a program that cannot allocate cannot go on. */
	memory = realloc(old, size);
	if (memory == NULL) {
		fprintf(stderr, "mailx: out of memory\n");
		exit(1);
	}

	/* Succeeded: the caller owns the memory, which may have moved. */
	return memory;
}

/*
 * Copies a string into new memory.
 */
char *
mx_strdup(
	const char *text)
{
	char *copy;
	size_t length;

	/* Makes room for the text and its end. */
	length = strlen(text);
	copy = mx_alloc(length + 1);

	/* Copies the text with its end. */
	memcpy(copy, text, length + 1);

	/* Succeeded: the caller owns the copy. */
	return copy;
}

/*
 * Appends bytes to a buffer.
 *
 * The buffer stays ended by a NUL byte, which the length does not count.
 */
void
mx_buf_add(
	struct mx_buf *buf,
	const char *data,
	size_t length)
{
	/* Makes room for the bytes and the end. */
	buf_reserve(buf, length);

	/* Copies the bytes in. */
	if (length > 0)
		memcpy(buf->data + buf->length, data, length);

	/* Ends the string after the bytes. */
	buf->length += length;
	buf->data[buf->length] = '\0';
}

/*
 * Appends a string to a buffer.
 */
void
mx_buf_addstr(
	struct mx_buf *buf,
	const char *text)
{
	size_t length;

	/* Appends the text without its end. */
	length = strlen(text);
	mx_buf_add(buf, text, length);
}

/*
 * Empties a buffer but keeps its memory.
 */
void
mx_buf_reset(
	struct mx_buf *buf)
{
	/* Makes sure there is a string to end, then makes it empty. */
	buf_reserve(buf, 0);
	buf->length = 0;
	buf->data[0] = '\0';
}

/*
 * Releases the memory of a buffer.
 */
void
mx_buf_free(
	struct mx_buf *buf)
{
	/* Gives the memory back and leaves the buffer as new. */
	free(buf->data);
	buf->data = NULL;
	buf->length = 0;
	buf->capacity = 0;
}

/*
 * Appends a copy of a string to a list.
 */
void
mx_list_add(
	struct mx_list *list,
	const char *text)
{
	size_t capacity;

	/* Grows the array of items when it is full. */
	if (list->count >= list->capacity) {
		capacity = list->capacity * 2;
		if (capacity < MX_MINIMUM_CAPACITY)
			capacity = MX_MINIMUM_CAPACITY;

		/* Takes the larger array. */
		list->item = mx_realloc(list->item, capacity * sizeof(*list->item));
		list->capacity = capacity;
	}

	/* Keeps a copy of the text as the last item. */
	list->item[list->count] = mx_strdup(text);
	list->count++;
}

/*
 * Finds a string in a list.
 *
 * Gives the position of the first item that is equal, comparing without
 * regard to case when asked to, or -1 if there is none.
 */
int
mx_list_find(
	const struct mx_list *list,
	const char *text,
	int nocase)
{
	size_t index;
	int different;

	/* Compares the text with each item in turn. */
	for (index = 0;
	     index < list->count;
	     index++) {
		if (nocase)
			different = mx_casecmp(list->item[index], text);
		else
			different = strcmp(list->item[index], text);

		/* Stops at the first item that is equal. */
		if (different == 0)
			return (int)index;
	}

	/* No item is equal to the text. */
	return -1;
}

/*
 * Releases a list and the strings in it.
 */
void
mx_list_free(
	struct mx_list *list)
{
	size_t index;

	/* Gives back every string. */
	for (index = 0;
	     index < list->count;
	     index++)
		free(list->item[index]);

	/* Gives back the array and leaves the list as new. */
	free(list->item);
	list->item = NULL;
	list->count = 0;
	list->capacity = 0;
}

/*
 * Compares strings, ignoring the case of ASCII letters.
 *
 * Gives a negative number, zero or a positive number as the first string is
 * less than, equal to or greater than the second.
 */
int
mx_casecmp(
	const char *a,
	const char *b)
{
	size_t index;
	int first;
	int second;

	/* Walks both strings until they differ or end together. */
	index = 0;
	for (;;) {
		first = ascii_lower((unsigned char)a[index]);
		second = ascii_lower((unsigned char)b[index]);

		/* Reports the first difference. */
		if (first != second)
			return first - second;

		/* Stops when both strings end together. */
		if (first == 0)
			break;

		/* Goes on to the next byte. */
		index++;
	}

	/* The strings are equal but for case. */
	return 0;
}

/*
 * Compares at most a number of bytes of two strings, ignoring the case of
 * ASCII letters.
 */
int
mx_casencmp(
	const char *a,
	const char *b,
	size_t length)
{
	size_t index;
	int first;
	int second;

	/* Walks both strings until they differ, end together, or the length is used up. */
	for (index = 0;
	     index < length;
	     index++) {
		first = ascii_lower((unsigned char)a[index]);
		second = ascii_lower((unsigned char)b[index]);

		/* Reports the first difference. */
		if (first != second)
			return first - second;

		/* Stops when both strings end together. */
		if (first == 0)
			break;
	}

	/* The strings are equal but for case, as far as asked. */
	return 0;
}

/*
 * Tells whether a string holds a word, ignoring the case of ASCII letters.
 *
 * Gives 1 if it does; every string holds the empty word.
 */
int
mx_casefind(
	const char *text,
	const char *word)
{
	size_t word_length;
	size_t index;
	int different;

	/* Looks for the word at each position the text still has room for it. */
	word_length = strlen(word);
	for (index = 0;
	     text[index] != '\0';
	     index++) {
		different = mx_casencmp(text + index, word, word_length);
		if (different == 0)
			return 1;
	}

	/* The empty word is in every string, even the empty one. */
	if (word_length == 0)
		return 1;

	/* The word is nowhere in the text. */
	return 0;
}

/*
 * Makes a temporary file in the directory TMPDIR names, or in /tmp.
 *
 * The file is made private to its owner and opened for reading and writing.
 * The caller frees the path, and removes the file if it should not stay.
 */
FILE *
mx_tempfile(
	char **path)
{
	const char *directory;
	char *name;
	FILE *stream;
	size_t length;
	int descriptor;

	/* Chooses the directory. */
	directory = getenv("TMPDIR");
	if (directory == NULL)
		directory = "/tmp";
	else if (directory[0] == '\0')
		directory = "/tmp";

	/* Makes the name of the file from the directory. */
	length = strlen(directory) + sizeof("/mailxXXXXXX");
	name = mx_alloc(length);
	snprintf(name, length, "%s/mailxXXXXXX", directory);

	/* Makes the file. */
	descriptor = mkstemp(name);
	if (descriptor < 0) {
		fprintf(stderr, "mailx: %s: %s\n", name, strerror(errno));
		free(name);
		return NULL;
	}

	/* Keeps the file to its owner whatever the library made it. */
	fchmod(descriptor, 0600);

	/* Makes a stream of the descriptor. */
	stream = fdopen(descriptor, "w+");
	if (stream == NULL) {
		fprintf(stderr, "mailx: %s: %s\n", name, strerror(errno));
		close(descriptor);
		unlink(name);
		free(name);
		return NULL;
	}

	/* Succeeded: the caller owns the stream and the path. */
	*path = name;
	return stream;
}

/*
 * Makes a path inside the home directory.
 *
 * Gives NULL if there is no home directory.
 */
char *
mx_home_path(
	const char *name)
{
	const char *home;
	char *path;
	size_t length;

	/* Finds the home directory. */
	home = getenv("HOME");
	if (home == NULL)
		return NULL;

	/* A home directory that is empty is no home directory. */
	if (home[0] == '\0')
		return NULL;

	/* Joins the home directory and the name. */
	length = strlen(home) + strlen(name) + 2;
	path = mx_alloc(length);
	snprintf(path, length, "%s/%s", home, name);

	/* Succeeded: the caller owns the path. */
	return path;
}

/*
 * Turns a file name as the user typed it into a path.
 *
 * A leading plus sign stands for the folder directory, and then the shell's
 * word expansions are applied.  Gives NULL, after a diagnostic, if the name
 * does not come to exactly one word.
 */
char *
mx_expand_file(
	const char *name)
{
	wordexp_t words;
	char *prefixed;
	char *path;
	int status;

	/* Puts the folder directory in the place of a leading plus sign. */
	prefixed = folder_prefix(name);

	/* Applies the shell's word expansions to the name. */
	status = wordexp(prefixed, &words, 0);
	if (status != 0) {
		fprintf(stderr, "mailx: %s: cannot expand the file name\n", name);
		free(prefixed);
		return NULL;
	}

	/* Refuses a name that is no one file. */
	if (words.we_wordc != 1) {
		fprintf(stderr, "mailx: %s: ambiguous\n", name);
		wordfree(&words);
		free(prefixed);
		return NULL;
	}

	/* Takes the one word as the path. */
	path = mx_strdup(words.we_wordv[0]);
	wordfree(&words);
	free(prefixed);

	/* Succeeded: the caller owns the path. */
	return path;
}

/*
 * Runs a command with the shell.
 *
 * The shell is started as SHELL -c -- command.  A descriptor that is not -1
 * becomes the standard input or output of the command.  Gives the status
 * that wait reported, or -1 if the shell could not be started.
 */
int
mx_shell_run(
	const char *command,
	int input,
	int output)
{
	char *argv[5];
	const char *shell;
	int status;

	/* Builds the argument list the shell is given. */
	shell = shell_path();
	argv[0] = (char *)shell;
	argv[1] = "-c";
	argv[2] = "--";
	argv[3] = (char *)command;
	argv[4] = NULL;

	/* Runs the shell and waits for it. */
	status = run_program(shell, argv, input, output);

	/* Reports how the shell ended. */
	return status;
}

/*
 * Runs the editor a variable names on a file.
 *
 * The value of the variable, or the fallback when it is unset or empty, is a
 * command that may carry its own arguments, so it is run by sh with the file
 * as the last argument.  Gives the wait status, or -1 if sh could not be
 * started.
 */
int
mx_editor_run(
	const char *variable,
	const char *fallback,
	const char *path)
{
	char *argv[7];
	const char *editor;
	char *command;
	size_t length;
	int status;

	/* Chooses the editor. */
	editor = mx_var_get(variable);
	if (editor == NULL)
		editor = fallback;
	else if (editor[0] == '\0')
		editor = fallback;

	/* Makes the command that runs the editor on the first argument. */
	length = strlen(editor) + sizeof(" \"$1\"");
	command = mx_alloc(length);
	snprintf(command, length, "%s \"$1\"", editor);

	/* Builds the argument list: sh -c -- command mailx path. */
	argv[0] = "sh";
	argv[1] = "-c";
	argv[2] = "--";
	argv[3] = command;
	argv[4] = "mailx";
	argv[5] = (char *)path;
	argv[6] = NULL;

	/* Runs sh and waits for it. */
	status = run_program("/bin/sh", argv, -1, -1);
	free(command);

	/* Reports how the editor ended. */
	return status;
}

/*
 * Tells whether standard input is a terminal.
 */
int
mx_interactive(void)
{
	int terminal;

	/* Asks the system. */
	terminal = isatty(STDIN_FILENO);
	if (terminal)
		return 1;

	/* Standard input is a file or a pipe. */
	return 0;
}

/*
 * Replaces the unescaped exclamation marks of a command.
 *
 * When bang is set, each ! stands for the previous command and \! for a
 * plain !.  The result is remembered as the previous command whether bang is
 * set or not, and is kept until the next call.
 */
const char *
mx_bang_expand(
	const char *command)
{
	const char *bang;
	size_t index;

	/* Starts the result empty. */
	mx_buf_reset(&expanded_command);
	bang = mx_var_get("bang");

	/* Copies the command, changing the exclamation marks when bang is set. */
	for (index = 0;
	     command[index] != '\0';
	     index++) {
		if (bang != NULL && command[index] == '\\' && command[index + 1] == '!') {
			/* An escaped exclamation mark is itself. */
			mx_buf_add(&expanded_command, "!", 1);
			index++;
		} else if (bang != NULL && command[index] == '!') {
			/* An exclamation mark stands for the previous command. */
			mx_buf_add(&expanded_command, previous_command.data, previous_command.length);
		} else {
			mx_buf_add(&expanded_command, command + index, 1);
		}
	}

	/* Remembers the result as the previous command. */
	mx_buf_reset(&previous_command);
	mx_buf_add(&previous_command, expanded_command.data, expanded_command.length);

	/* Succeeded: the text stays valid until the next call. */
	return expanded_command.data;
}

/* Gives the lower case of an ASCII letter and every other value as it is. */
static int
ascii_lower(
	int character)
{
	/* Moves a capital letter to the small letters. */
	if (character >= 'A' && character <= 'Z')
		return character - 'A' + 'a';

	/* Everything else is its own lower case. */
	return character;
}

/* Makes room for a number of bytes and the end in a buffer. */
static void
buf_reserve(
	struct mx_buf *buf,
	size_t extra)
{
	size_t needed;
	size_t capacity;

	/* Works out how much the string needs, with its end. */
	needed = buf->length + extra + 1;
	if (buf->data != NULL && needed <= buf->capacity)
		return;

	/* Doubles the capacity until the string fits. */
	capacity = buf->capacity;
	if (capacity < MX_MINIMUM_CAPACITY)
		capacity = MX_MINIMUM_CAPACITY;

	/* Doubles it until it is enough. */
	while (capacity < needed)
		capacity *= 2;

	/* Takes the new memory.  A buffer that was new now has its end. */
	buf->data = mx_realloc(buf->data, capacity);
	buf->capacity = capacity;
	buf->data[buf->length] = '\0';
}

/* Puts the folder directory in the place of a leading plus sign; the caller frees the result. */
static char *
folder_prefix(
	const char *name)
{
	const char *folder;
	const char *home;
	char *result;
	size_t length;

	/* A name that does not begin with a plus sign is left as it is. */
	if (name[0] != '+')
		return mx_strdup(name);

	/* Without a folder directory the plus sign is part of the name. */
	folder = mx_var_get("folder");
	if (folder == NULL)
		return mx_strdup(name);

	/* An empty folder directory is no folder directory. */
	if (folder[0] == '\0')
		return mx_strdup(name);

	/* Puts the home directory before a folder directory that is not absolute. */
	home = getenv("HOME");
	length = strlen(folder) + strlen(name) + 2;
	if (folder[0] != '/' && home != NULL)
		length += strlen(home) + 1;

	/* Joins the parts. */
	result = mx_alloc(length);
	if (folder[0] != '/' && home != NULL)
		snprintf(result, length, "%s/%s/%s", home, folder, name + 1);
	else
		snprintf(result, length, "%s/%s", folder, name + 1);

	/* Succeeded: the caller owns the result. */
	return result;
}

/* Starts a program, waits for it, and gives the wait status or -1; interrupts are ignored meanwhile. */
static int
run_program(
	const char *path,
	char *const argv[],
	int input,
	int output)
{
	struct sigaction ignore;
	struct sigaction old_interrupt;
	struct sigaction old_quit;
	pid_t child;
	pid_t waited;
	int status;

	/* Ignores the interrupt and quit keys while the program has the terminal. */
	memset(&ignore, 0, sizeof(ignore));
	ignore.sa_handler = SIG_IGN;
	sigemptyset(&ignore.sa_mask);
	sigaction(SIGINT, &ignore, &old_interrupt);
	sigaction(SIGQUIT, &ignore, &old_quit);

	/* Makes the child process. */
	fflush(stdout);
	fflush(stderr);
	child = fork();
	if (child < 0) {
		fprintf(stderr, "mailx: cannot start %s: %s\n", path, strerror(errno));
		sigaction(SIGINT, &old_interrupt, NULL);
		sigaction(SIGQUIT, &old_quit, NULL);
		return -1;
	}

	/* In the child: takes back the signal handling the caller had, connects the files, and runs the program. */
	if (child == 0) {
		sigaction(SIGINT, &old_interrupt, NULL);
		sigaction(SIGQUIT, &old_quit, NULL);
		if (input >= 0)
			dup2(input, STDIN_FILENO);

		/* Connects the standard output when asked to. */
		if (output >= 0)
			dup2(output, STDOUT_FILENO);

		/* Replaces the child with the program; it comes back only if that fails. */
		execv(path, argv);
		fprintf(stderr, "mailx: %s: %s\n", path, strerror(errno));
		_exit(127);
	}

	/* Waits for the child to end, going on after an interrupted wait. */
	status = 0;
	waited = waitpid(child, &status, 0);
	while (waited < 0 && errno == EINTR)
		waited = waitpid(child, &status, 0);

	/* Takes back the signal handling. */
	sigaction(SIGINT, &old_interrupt, NULL);
	sigaction(SIGQUIT, &old_quit, NULL);

	/* Reports a wait that failed. */
	if (waited < 0)
		return -1;

	/* Succeeded: reports how the program ended. */
	return status;
}

/* Gives the shell to run commands with: SHELL, or /bin/sh when it is unset or empty. */
static const char *
shell_path(void)
{
	const char *shell;

	/* Takes the user's choice when there is one. */
	shell = mx_var_get("SHELL");
	if (shell == NULL)
		return "/bin/sh";

	/* An empty shell is no shell. */
	if (shell[0] == '\0')
		return "/bin/sh";

	/* Succeeded: the user's shell. */
	return shell;
}
