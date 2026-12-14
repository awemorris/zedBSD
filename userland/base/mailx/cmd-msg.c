/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The commands of Receive Mode that work on messages without changing the
 * mailbox: writing the top of a message, saving and copying messages to a
 * file, piping them through a command, editing them, running a shell, and
 * the lists of commands.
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

#ifndef UNUSED_PARAMETER
#define UNUSED_PARAMETER(parameter) ((void)(parameter))
#endif

/* The width a line of the list of commands may have. */
#define LIST_WIDTH 72

/*
 * The names of all the commands, in the order of the table of commands.
 *
 * The list command writes them; a test keeps this list the same as the table.
 */
static const char *const command_names[] = {
	"alias", "alternates", "cd", "chdir", "copy", "Copy", "delete", "discard",
	"dp", "dt", "echo", "edit", "else", "endif", "exit", "xit",
	"file", "folder", "folders", "followup", "Followup", "from", "group", "headers",
	"help", "?", "hold", "preserve", "if", "ignore", "list", "mail",
	"mbox", "next", "pipe", "|", "Print", "Type", "print", "type",
	"quit", "reply", "respond", "Reply", "Respond", "retain", "save", "Save",
	"set", "shell", "size", "source", "top", "touch", "unalias", "undelete",
	"unset", "visual", "write", "z", "!", "#", "="
};

/*
 * The summary of each command that the help command writes, one line each.
 *
 * Each line gives the form of the command, with the part that may be left out
 * in brackets, and what it does.
 */
static const char *const command_help[] = {
	"a[lias] [name [address...]]     declare an alias, or list the aliases",
	"alt[ernates] [name...]          declare other names of the user, or list them",
	"cd [directory]                  change the working directory",
	"ch[dir] [directory]             change the working directory",
	"c[opy] [[msglist] file]         write messages to a file",
	"C[opy] [msglist]                write messages to a file named for the author",
	"d[elete] [msglist]              delete messages",
	"di[scard] [field...]            do not write these header fields",
	"dp [msglist]                    delete messages and write the next",
	"dt [msglist]                    delete messages and write the next",
	"ec[ho] string...                write the strings",
	"e[dit] [msglist]                edit messages with EDITOR",
	"el[se]                          run the commands after if when it did not",
	"en[dif]                         end if",
	"ex[it] or x[it]                 end without changing the mailbox",
	"fi[le] or fold[er] [name]       change the mailbox, or write its name",
	"folders                         list the files of the folder",
	"fo[llowup] [message]            reply to the author, recording by author",
	"F[ollowup] [msglist]            reply to the authors, recording by author",
	"f[rom] [msglist]                write the header summaries of messages",
	"g[roup] [name [address...]]     declare an alias, or list the aliases",
	"h[eaders] [message]             write the page of header summaries",
	"hel[p] or ?                     write this summary",
	"ho[ld] or pre[serve] [msglist]  keep messages in the system mailbox",
	"i[f] s|r                        run the commands that follow in Send or Receive Mode",
	"ig[nore] [field...]             do not write these header fields",
	"l[ist]                          write the names of the commands",
	"m[ail] [address...]             send a message",
	"mb[ox] [msglist]                move messages to the mbox on quit",
	"n[ext] [message]                write the next message",
	"pi[pe] or | [[msglist] command] pipe messages through a command",
	"P[rint] or T[ype] [msglist]     write messages with every header field",
	"p[rint] or t[ype] [msglist]     write messages",
	"q[uit]                          end, changing the mailbox",
	"r[eply] or r[espond] [msglist]  reply to the author and the other recipients",
	"R[eply] or R[espond] [message]  reply to the author",
	"ret[ain] [field...]             write only these header fields",
	"s[ave] [[msglist] file]         save messages in a file",
	"S[ave] [msglist]                save messages in a file named for the author",
	"se[t] [name[=value]...]         set variables, or list them",
	"sh[ell]                         start a shell",
	"si[ze] [msglist]                write the sizes of messages",
	"so[urce] file                   read commands from a file",
	"to[p] [msglist]                 write the top lines of messages",
	"tou[ch] [msglist]               move messages to the mbox on quit",
	"una[lias] name...               remove aliases",
	"u[ndelete] [msglist]            bring deleted messages back",
	"uns[et] name...                 remove variables",
	"v[isual] [msglist]              edit messages with VISUAL",
	"w[rite] [msglist] file          write the bodies of messages to a file",
	"z[+|-]                          write the next or previous page of summaries",
	"!command                        run a shell command",
	"# comment                       does nothing",
	"=                               write the number of the current message"
};

static int read_list(const char *text, size_t **list, size_t *count);
static char *join_words(const struct mx_list *words, size_t count);
static void make_last_current(const size_t *list, size_t count);
static int show_message(size_t index);
static int find_visible_after(size_t index, size_t *found);
static int find_visible_before(size_t index, size_t *found);
static char *default_mbox_path(void);
static char *author_path(size_t index);
static int store_messages(const char *path, const size_t *list, size_t count, int how, int mailbox_form);
static int write_all(int descriptor, const char *data, size_t length);
static int save_messages(const char *arguments, const char *name, int mark_saved);
static int edit_messages(const char *arguments, const char *variable, const char *fallback);
static int run_interactive_shell(void);
static void report_command_status(const char *command, int status);

/*
 * Writes the first lines of messages.
 *
 * Each message is written as print writes it, with the header fields that
 * discard and retain leave, but its body stops after toplines lines.
 */
int
mx_cmd_top(
	const char *arguments,
	const char *name)
{
	size_t *list;
	size_t count;
	size_t index;
	int status;
	int failed;

	UNUSED_PARAMETER(name);

	/* Reads the list. */
	status = read_list(arguments, &list, &count);
	if (status != 0)
		return 1;

	/* Writes the top of each message, and counts it as read. */
	failed = 0;
	for (index = 0;
	     index < count && failed == 0;
	     index++) {
		status = mx_message_write(stdout, list[index], MX_OUT_TOP, NULL);
		if (status != 0)
			failed = 1;

		/* A message that was begun counts as processed. */
		mx_box_mark_read(list[index]);
	}

	/* The last message becomes current. */
	make_last_current(list, count);
	free(list);

	/* Reports an interrupted writing. */
	if (failed != 0)
		return 1;

	/* The command worked. */
	return 0;
}

/*
 * Deletes messages and writes the message that follows.
 *
 * The autoprint variable has no effect.  The message after the last one
 * deleted is written; if there is none, that there is no more is said.
 */
int
mx_cmd_dp(
	const char *arguments,
	const char *name)
{
	size_t *list;
	size_t count;
	size_t index;
	size_t highest;
	size_t found;
	int status;
	int remains;

	UNUSED_PARAMETER(name);

	/* Reads the list. */
	status = read_list(arguments, &list, &count);
	if (status != 0)
		return 1;

	/* Marks each message deleted, which no longer goes to the mbox. */
	for (index = 0;
	     index < count;
	     index++) {
		mx_box.message[list[index]].state = MX_DELETED;
		mx_box.message[list[index]].to_mbox = 0;
	}

	/* Remembers that the mailbox changed, and which message was deleted last. */
	mx_box.modified = 1;
	highest = list[count - 1];
	free(list);

	/* Finds the message that follows the last one deleted. */
	remains = find_visible_after(highest, &found);
	if (remains) {
		/* Makes it current and writes it. */
		mx_box_set_current(found);
		status = show_message(found);
		if (status != 0)
			return 1;

		/* The command worked. */
		return 0;
	}

	/* Nothing follows: the message before becomes current if there is one, and the end is said. */
	remains = find_visible_before(highest, &found);
	if (remains)
		mx_box_set_current(found);
	else
		mx_box_set_current(highest);

	/* Says that no message is left after the deleted ones. */
	printf("At EOF\n");

	/* The command worked. */
	return 0;
}

/*
 * Saves messages in a file, or in the mbox when no file is named.
 *
 * The save form names the file; the capital form names it for the author of
 * the first message.  The messages are written whole and become saved.
 */
int
mx_cmd_save(
	const char *arguments,
	const char *name)
{
	int status;

	/* Saves, and marks the messages saved. */
	status = save_messages(arguments, name, 1);

	/* Reports how it went. */
	return status;
}

/*
 * Copies messages to a file as save does, but leaves them as read instead of
 * saved.
 */
int
mx_cmd_copy(
	const char *arguments,
	const char *name)
{
	int status;

	/* Saves, and marks the messages read. */
	status = save_messages(arguments, name, 0);

	/* Reports how it went. */
	return status;
}

/*
 * Writes the bodies of messages to a file.
 *
 * Nothing else of a message is written: no From line, no header fields, no
 * empty line between messages.  The messages become saved.
 */
int
mx_cmd_write(
	const char *arguments,
	const char *name)
{
	struct mx_list words;
	char *list_text;
	char *path;
	size_t *list;
	size_t count;
	size_t index;
	int status;

	UNUSED_PARAMETER(name);

	/* Refuses when there is no message. */
	if (mx_box.count == 0) {
		fprintf(stderr, "mailx: no messages\n");
		return 1;
	}

	/* Splits the arguments; the last word is the file. */
	memset(&words, 0, sizeof(words));
	status = mx_split_arguments(arguments, &words);
	if (status != 0) {
		mx_list_free(&words);
		return 1;
	}

	/* Refuses a command without a file. */
	if (words.count == 0) {
		fprintf(stderr, "mailx: write: no file name\n");
		mx_list_free(&words);
		return 1;
	}

	/* Takes the file and the list of messages. */
	path = mx_expand_file(words.item[words.count - 1]);
	list_text = join_words(&words, words.count - 1);
	mx_list_free(&words);
	if (path == NULL) {
		free(list_text);
		return 1;
	}

	/* Reads the list. */
	status = read_list(list_text, &list, &count);
	free(list_text);
	if (status != 0) {
		free(path);
		return 1;
	}

	/* Writes the bodies. */
	status = store_messages(path, list, count, MX_OUT_BODY | MX_OUT_NOLABEL, 0);
	free(path);
	if (status != 0) {
		free(list);
		return 1;
	}

	/* The messages are saved; the last becomes current. */
	for (index = 0;
	     index < count;
	     index++) {
		mx_box.message[list[index]].state = MX_SAVED;
		mx_box.message[list[index]].to_mbox = 0;
	}

	/* Remembers that the mailbox changed. */
	mx_box.modified = 1;
	make_last_current(list, count);
	free(list);

	/* The command worked. */
	return 0;
}

/*
 * Pipes messages through a command.
 *
 * The last argument is the command; the arguments before it are the list of
 * messages.  Without arguments the current message goes through the command
 * the cmd variable holds.  All messages go to one run of the command, with a
 * form feed after each when page is set.
 */
int
mx_cmd_pipe(
	const char *arguments,
	const char *name)
{
	struct mx_list words;
	const char *setting;
	const char *page;
	char *command;
	char *list_text;
	char *input_path;
	FILE *input;
	size_t *list;
	size_t count;
	size_t index;
	int status;
	int failed;
	int shell_status;

	UNUSED_PARAMETER(name);

	/* Refuses when there is no message. */
	if (mx_box.count == 0) {
		fprintf(stderr, "mailx: no messages\n");
		return 1;
	}

	/* Splits the arguments; the last word is the command. */
	memset(&words, 0, sizeof(words));
	status = mx_split_arguments(arguments, &words);
	if (status != 0) {
		mx_list_free(&words);
		return 1;
	}

	/* Takes the command and the list of messages; with no arguments the command is the cmd variable. */
	if (words.count == 0) {
		setting = mx_var_get("cmd");
		if (setting == NULL || setting[0] == '\0') {
			fprintf(stderr, "mailx: no command for pipe\n");
			mx_list_free(&words);
			return 1;
		}

		/* Takes the command from the variable. */
		command = mx_strdup(setting);
		list_text = mx_strdup("");
	} else {
		command = mx_strdup(words.item[words.count - 1]);
		list_text = join_words(&words, words.count - 1);
	}

	/* Gives back the words. */
	mx_list_free(&words);

	/* Reads the list. */
	status = read_list(list_text, &list, &count);
	free(list_text);
	if (status != 0) {
		free(command);
		return 1;
	}

	/* Makes the file the command reads. */
	input = mx_tempfile(&input_path);
	if (input == NULL) {
		free(command);
		free(list);
		return 1;
	}

	/* Makes the file go away when it is closed. */
	unlink(input_path);
	free(input_path);

	/* Writes the messages to it, with a form feed after each when page is set. */
	page = mx_var_get("page");
	failed = 0;
	for (index = 0;
	     index < count && failed == 0;
	     index++) {
		status = mx_message_write(input, list[index], MX_OUT_NOLABEL, NULL);
		if (status != 0)
			failed = 1;

		/* Ends the page. */
		if (page != NULL)
			fputc('\f', input);
	}

	/* Makes the file ready to be read. */
	fflush(input);
	rewind(input);

	/* Runs the command with the file as its input, unless the writing was interrupted. */
	shell_status = 0;
	if (failed == 0)
		shell_status = mx_shell_run(command, fileno(input), -1);

	/* Closes the file. */
	fclose(input);

	/* The messages count as read, and the last becomes current. */
	for (index = 0;
	     index < count;
	     index++)
		mx_box_mark_read(list[index]);
	make_last_current(list, count);
	free(list);

	/* Says how the command ended when it did not end well. */
	if (shell_status != 0)
		report_command_status(command, shell_status);

	/* Gives back the command. */
	free(command);

	/* Reports a writing that was interrupted. */
	if (failed != 0)
		return 1;

	/* Reports a command that did not end well. */
	if (shell_status != 0)
		return 1;

	/* The command worked. */
	return 0;
}

/*
 * Writes the size in bytes of each message of a list.
 */
int
mx_cmd_size(
	const char *arguments,
	const char *name)
{
	size_t *list;
	size_t count;
	size_t index;
	int status;

	UNUSED_PARAMETER(name);

	/* Reads the list. */
	status = read_list(arguments, &list, &count);
	if (status != 0)
		return 1;

	/* Writes a line for each message. */
	for (index = 0;
	     index < count;
	     index++)
		printf("%zu: %zu\n", list[index] + 1, mx_box.message[list[index]].size);

	/* The last message becomes current. */
	make_last_current(list, count);
	free(list);

	/* The command worked. */
	return 0;
}

/*
 * Edits messages with an editor, in turn.
 *
 * The edit command runs EDITOR (ed if it is not set) and the visual command
 * runs VISUAL (vi).  The messages are put in temporary files, so the mailbox
 * does not change.
 */
int
mx_cmd_edit(
	const char *arguments,
	const char *name)
{
	int status;

	/* Takes the editor from the word typed: v is visual, any other is edit. */
	if (name[0] == 'v')
		status = edit_messages(arguments, "VISUAL", "vi");
	else
		status = edit_messages(arguments, "EDITOR", "ed");

	/* Reports how it went. */
	return status;
}

/*
 * Runs a command with the shell, as the ! command.
 *
 * With bang set, an exclamation mark in the command stands for the command
 * that ! or ~! ran before.
 */
int
mx_cmd_shell_command(
	const char *arguments,
	const char *name)
{
	const char *expanded;
	int status;

	UNUSED_PARAMETER(name);

	/* Runs the command. */
	expanded = mx_bang_expand(arguments);
	status = mx_shell_run(expanded, -1, -1);
	if (status == -1)
		return 1;

	/* The command was run, however it ended. */
	return 0;
}

/*
 * Starts a shell and waits until it ends.
 *
 * The shell is the value of SHELL, or /bin/sh, run without arguments.
 */
int
mx_cmd_shell(
	const char *arguments,
	const char *name)
{
	int status;

	UNUSED_PARAMETER(arguments);
	UNUSED_PARAMETER(name);

	/* Runs the shell. */
	status = run_interactive_shell();
	if (status != 0)
		return 1;

	/* The command worked. */
	return 0;
}

/*
 * Writes a summary of the commands, a line for each.
 */
int
mx_cmd_help(
	const char *arguments,
	const char *name)
{
	size_t index;

	UNUSED_PARAMETER(arguments);
	UNUSED_PARAMETER(name);

	/* Writes the lines. */
	for (index = 0;
	     index < sizeof(command_help) / sizeof(command_help[0]);
	     index++)
		printf("%s\n", command_help[index]);

	/* The command worked. */
	return 0;
}

/*
 * Writes the names of all the commands, with no explanation.
 *
 * The names are put on lines of at most 72 characters.
 */
int
mx_cmd_list(
	const char *arguments,
	const char *name)
{
	size_t index;
	size_t width;
	size_t length;

	UNUSED_PARAMETER(arguments);
	UNUSED_PARAMETER(name);

	/* Writes the names, ending the line before one that would not fit. */
	width = 0;
	for (index = 0;
	     index < sizeof(command_names) / sizeof(command_names[0]);
	     index++) {
		length = strlen(command_names[index]);
		if (width > 0 && width + 1 + length > LIST_WIDTH) {
			fputc('\n', stdout);
			width = 0;
		}

		/* Separates the name from the one before. */
		if (width > 0) {
			fputc(' ', stdout);
			width++;
		}

		/* Writes the name. */
		fputs(command_names[index], stdout);
		width += length;
	}

	/* Ends the last line. */
	if (width > 0)
		fputc('\n', stdout);

	/* The command worked. */
	return 0;
}

/* Reads a list of messages; gives 0, or 1 after a diagnostic. */
static int
read_list(
	const char *text,
	size_t **list,
	size_t *count)
{
	int status;

	/* Refuses when there is no message. */
	if (mx_box.count == 0) {
		fprintf(stderr, "mailx: no messages\n");
		return 1;
	}

	/* Reads the list. */
	status = mx_msglist(text, 0, list, count, NULL);
	if (status != 0)
		return 1;

	/* Succeeded: the list is made. */
	return 0;
}

/* Joins the first words of a list with blanks; the caller frees the result. */
static char *
join_words(
	const struct mx_list *words,
	size_t count)
{
	struct mx_buf joined;
	char *result;
	size_t index;

	/* Starts the text empty. */
	joined.data = NULL;
	joined.length = 0;
	joined.capacity = 0;
	mx_buf_reset(&joined);

	/* Puts the words one after another. */
	for (index = 0;
	     index < count;
	     index++) {
		if (index > 0)
			mx_buf_add(&joined, " ", 1);

		/* Puts the word after the blank. */
		mx_buf_addstr(&joined, words->item[index]);
	}

	/* Gives the text. */
	result = mx_strdup(joined.data);
	mx_buf_free(&joined);

	/* Succeeded: the caller owns the text. */
	return result;
}

/* Makes the last message of a list current; the written state is kept when it was current already. */
static void
make_last_current(
	const size_t *list,
	size_t count)
{
	/* Takes the highest number of the list. */
	if (list[count - 1] != mx_box.current)
		mx_box_set_current(list[count - 1]);
}

/* Writes a message the way print does, and counts it as read; gives 0, or 1 if the writing was interrupted. */
static int
show_message(
	size_t index)
{
	FILE *out;
	int status;

	/* Writes the message, through the pager if it is long. */
	out = mx_pager_open(mx_box.message[index].lines + 1);
	status = mx_message_write(out, index, 0, NULL);
	mx_pager_close(out);

	/* Counts the message as read and as written. */
	mx_box_mark_read(index);
	mx_box.current_shown = 1;

	/* Reports an interrupted writing. */
	if (status != 0)
		return 1;

	/* Succeeded: the message is written. */
	return 0;
}

/* Finds the first message after one that is not deleted; gives 1 and its position, or 0. */
static int
find_visible_after(
	size_t index,
	size_t *found)
{
	size_t position;

	/* Looks forward. */
	for (position = index + 1;
	     position < mx_box.count;
	     position++) {
		if (mx_box.message[position].state != MX_DELETED) {
			*found = position;
			return 1;
		}
	}

	/* There is none. */
	return 0;
}

/* Finds the last message before one that is not deleted; gives 1 and its position, or 0. */
static int
find_visible_before(
	size_t index,
	size_t *found)
{
	size_t position;

	/* Looks backward. */
	for (position = index;
	     position > 0;
	     position--) {
		if (mx_box.message[position - 1].state != MX_DELETED) {
			*found = position - 1;
			return 1;
		}
	}

	/* There is none. */
	return 0;
}

/* Gives the path of the mbox, which the caller frees, or NULL after a diagnostic. */
static char *
default_mbox_path(void)
{
	const char *setting;
	char *path;

	/* The MBOX variable names the mbox; without it the mbox is in the home directory. */
	setting = mx_var_get("MBOX");
	if (setting != NULL && setting[0] != '\0') {
		path = mx_expand_file(setting);
		return path;
	}

	/* Takes the file in the home directory. */
	path = mx_home_path("mbox");
	if (path == NULL)
		fprintf(stderr, "mailx: there is no mbox\n");

	/* Gives the path, or NULL. */
	return path;
}

/*
 * Gives the path of the file named for the author of a message, or NULL after
 * a diagnostic.
 *
 * The author is whoever the message says wrote it, so the name is used only
 * if it is one plain file name: not empty, not beginning with a period (which
 * would name a start-up file of the user), and with no slash.
 */
static char *
author_path(
	size_t index)
{
	char *author;
	char *login;
	char *path;
	const char *slash;

	/* Takes the login name from the address of the author. */
	author = mx_box_author(index);
	if (author == NULL) {
		fprintf(stderr, "mailx: message %zu has no author\n", index + 1);
		return NULL;
	}

	/* Takes the login name from the address. */
	login = mx_address_login(author);
	free(author);
	if (login == NULL) {
		fprintf(stderr, "mailx: message %zu has no author\n", index + 1);
		return NULL;
	}

	/* Refuses a name that is not one plain file name. */
	slash = strchr(login, '/');
	if (login[0] == '\0' || login[0] == '.' || slash != NULL) {
		fprintf(stderr, "mailx: %s: not usable as a file name\n", login);
		free(login);
		return NULL;
	}

	/* Puts the file in folder when outfolder is set. */
	path = mx_record_path(login);
	free(login);
	if (path == NULL)
		fprintf(stderr, "mailx: no file for the author\n");

	/* Succeeded: the caller owns the path. */
	return path;
}

/*
 * Appends messages to a file and says what was written.
 *
 * The messages are written the way mx_message_write writes them with the
 * flags given.  In the form of a mailbox each is followed by an empty line,
 * and the file is first made to end with one if it ends in the middle of a
 * message.  Gives 0, or 1 after a diagnostic, in which case nothing was
 * written unless the write itself failed.
 */
static int
store_messages(
	const char *path,
	const size_t *list,
	size_t count,
	int how,
	int mailbox_form)
{
	struct mx_buf data;
	struct flock lock;
	struct stat info;
	char block[4096];
	char tail[2];
	char *assembled_path;
	FILE *assembled;
	const char *kind;
	size_t index;
	size_t got;
	size_t position;
	size_t lines;
	size_t bytes;
	size_t separators;
	ssize_t tail_length;
	int descriptor;
	int status;
	int needs;
	int failed;
	int is_new;

	/* Assembles the text in a temporary file first, so that an interrupted writing leaves the file as it was. */
	assembled = mx_tempfile(&assembled_path);
	if (assembled == NULL)
		return 1;

	/* Makes the file go away when it is closed. */
	unlink(assembled_path);
	free(assembled_path);

	/* Writes each message, and the empty line that ends it in the form of a mailbox. */
	separators = 0;
	for (index = 0;
	     index < count;
	     index++) {
		status = mx_message_write(assembled, list[index], how, NULL);
		if (status != 0) {
			fclose(assembled);
			return 1;
		}

		/* Ends the message. */
		if (mailbox_form) {
			fputc('\n', assembled);
			separators++;
		}
	}

	/* Makes the text ready to be read back. */
	fflush(assembled);
	rewind(assembled);

	/* Reads the text back. */
	data.data = NULL;
	data.length = 0;
	data.capacity = 0;
	mx_buf_reset(&data);
	got = fread(block, 1, sizeof(block), assembled);
	while (got > 0) {
		mx_buf_add(&data, block, got);
		got = fread(block, 1, sizeof(block), assembled);
	}

	/* Gives back the temporary file. */
	fclose(assembled);

	/* Counts the lines and bytes of the messages, not of the empty lines between them. */
	lines = 0;
	for (position = 0;
	     position < data.length;
	     position++) {
		if (data.data[position] == '\n')
			lines++;
	}

	/* Leaves the empty lines out of the count. */
	lines -= separators;
	bytes = data.length - separators;

	/* Opens the file for appending, private to the user if it is new. */
	descriptor = open(path, O_RDWR | O_APPEND | O_CREAT, 0600);
	if (descriptor < 0) {
		fprintf(stderr, "mailx: %s: %s\n", path, strerror(errno));
		mx_buf_free(&data);
		return 1;
	}

	/* Takes the lock on the whole file, waiting for whoever has it. */
	memset(&lock, 0, sizeof(lock));
	lock.l_type = F_WRLCK;
	lock.l_whence = SEEK_SET;
	status = fcntl(descriptor, F_SETLKW, &lock);
	while (status != 0 && errno == EINTR)
		status = fcntl(descriptor, F_SETLKW, &lock);

	/* Refuses to go on without the lock. */
	if (status != 0) {
		fprintf(stderr, "mailx: %s: %s\n", path, strerror(errno));
		close(descriptor);
		mx_buf_free(&data);
		return 1;
	}

	/* Looks at the end of the file: it is new if it is empty. */
	is_new = 1;
	needs = 0;
	status = fstat(descriptor, &info);
	if (status == 0 && info.st_size > 0) {
		is_new = 0;

		/* A mailbox must end with an empty line before a new message begins. */
		tail[0] = 0;
		tail[1] = 0;
		if (mailbox_form && info.st_size >= 2) {
			tail_length = pread(descriptor, tail, 2, info.st_size - 2);
			if (tail_length == 2) {
				if (tail[1] != '\n')
					needs = 2;
				else if (tail[0] != '\n')
					needs = 1;
			}
		} else if (mailbox_form) {
			tail_length = pread(descriptor, tail + 1, 1, 0);
			if (tail_length == 1 && tail[1] != '\n')
				needs = 2;
		}
	}

	/* Adds the newlines the last message needs, then writes the messages. */
	failed = 0;
	if (needs > 0)
		failed = write_all(descriptor, "\n\n", (size_t)needs);

	/* Writes the messages. */
	if (failed == 0)
		failed = write_all(descriptor, data.data, data.length);

	/* Says why the write failed. */
	if (failed != 0)
		fprintf(stderr, "mailx: %s: %s\n", path, strerror(errno));

	/* Closes the file, which gives up the lock. */
	status = close(descriptor);
	if (status != 0 && failed == 0) {
		fprintf(stderr, "mailx: %s: %s\n", path, strerror(errno));
		failed = 1;
	}

	/* Gives back the text. */
	mx_buf_free(&data);

	/* Reports a write that failed. */
	if (failed != 0)
		return 1;

	/* Names whether the file was new. */
	kind = "Appended";
	if (is_new)
		kind = "New file";

	/* Says what was written. */
	printf("\"%s\" [%s] %zu/%zu\n", path, kind, lines, bytes);

	/* Succeeded: the messages are in the file. */
	return 0;
}

/* Writes all of the data, going on after a write that was interrupted; gives 0, or -1 with errno set. */
static int
write_all(
	int descriptor,
	const char *data,
	size_t length)
{
	ssize_t written;
	size_t done;

	/* Writes until nothing is left. */
	done = 0;
	while (done < length) {
		written = write(descriptor, data + done, length - done);
		if (written < 0 && errno == EINTR)
			continue;

		/* Gives up on an error. */
		if (written < 0)
			return -1;

		/* Counts what was written. */
		done += (size_t)written;
	}

	/* Succeeded: everything is written. */
	return 0;
}

/*
 * Saves or copies messages to a file.
 *
 * The lower-case form takes the last argument as the file (the mbox when there
 * are no arguments) and the arguments before it as the list of messages.  The
 * capital form takes all the arguments as the list and names the file for the
 * author of the first message.  With mark_saved the messages become saved,
 * and otherwise they become read.
 */
static int
save_messages(
	const char *arguments,
	const char *name,
	int mark_saved)
{
	struct mx_list words;
	char *list_text;
	char *path;
	size_t *list;
	size_t count;
	size_t index;
	int capital;
	int status;

	/* Refuses when there is no message. */
	if (mx_box.count == 0) {
		fprintf(stderr, "mailx: no messages\n");
		return 1;
	}

	/* Takes the file and the list of messages from the arguments. */
	capital = (name[0] >= 'A' && name[0] <= 'Z');
	memset(&words, 0, sizeof(words));
	path = NULL;
	if (capital) {
		list_text = mx_strdup(arguments);
	} else {
		status = mx_split_arguments(arguments, &words);
		if (status != 0) {
			mx_list_free(&words);
			return 1;
		}

		/* Without a word the file is the mbox, and the list is the current message. */
		if (words.count == 0) {
			path = default_mbox_path();
			list_text = mx_strdup("");
		} else {
			path = mx_expand_file(words.item[words.count - 1]);
			list_text = join_words(&words, words.count - 1);
		}

		/* Gives back the words. */
		mx_list_free(&words);

		/* Gives up when no file came out. */
		if (path == NULL) {
			free(list_text);
			return 1;
		}
	}

	/* Reads the list. */
	status = read_list(list_text, &list, &count);
	free(list_text);
	if (status != 0) {
		free(path);
		return 1;
	}

	/* The capital form names the file for the author of the first message. */
	if (capital) {
		path = author_path(list[0]);
		if (path == NULL) {
			free(list);
			return 1;
		}
	}

	/* Writes the messages whole. */
	status = store_messages(path, list, count, MX_OUT_ALL | MX_OUT_NOLABEL, 1);
	free(path);
	if (status != 0) {
		free(list);
		return 1;
	}

	/* Saved messages are saved; copied messages are read. */
	for (index = 0;
	     index < count;
	     index++) {
		if (mark_saved) {
			mx_box.message[list[index]].state = MX_SAVED;
			mx_box.modified = 1;
		} else {
			mx_box_mark_read(list[index]);
		}
	}

	/* The last message becomes current. */
	make_last_current(list, count);
	free(list);

	/* The command worked. */
	return 0;
}

/* Puts each message of a list in a temporary file and runs the editor a variable names on it; gives 0, or 1 after a diagnostic. */
static int
edit_messages(
	const char *arguments,
	const char *variable,
	const char *fallback)
{
	struct mx_buf text;
	char *path;
	FILE *stream;
	size_t *list;
	size_t count;
	size_t index;
	int status;
	int editor_status;

	/* Reads the list. */
	status = read_list(arguments, &list, &count);
	if (status != 0)
		return 1;

	/* Edits the messages one after another. */
	for (index = 0;
	     index < count;
	     index++) {
		/* Reads the message. */
		text.data = NULL;
		text.length = 0;
		text.capacity = 0;
		mx_buf_reset(&text);
		status = mx_box_text(list[index], &text);
		if (status != 0) {
			mx_buf_free(&text);
			free(list);
			return 1;
		}

		/* Puts it in a temporary file, ending with a newline. */
		stream = mx_tempfile(&path);
		if (stream == NULL) {
			mx_buf_free(&text);
			free(list);
			return 1;
		}

		/* Writes the text. */
		fwrite(text.data, 1, text.length, stream);
		if (text.length > 0 && text.data[text.length - 1] != '\n')
			fputc('\n', stream);

		/* Closes the file. */
		fclose(stream);
		mx_buf_free(&text);

		/* Runs the editor on the file. */
		editor_status = mx_editor_run(variable, fallback, path);
		unlink(path);
		free(path);
		if (editor_status != 0) {
			fprintf(stderr, "mailx: the editor did not end well\n");
			free(list);
			return 1;
		}
	}

	/* The last message becomes current. */
	make_last_current(list, count);
	free(list);

	/* The command worked. */
	return 0;
}

/* Runs the shell of the user with no arguments and waits for it; gives 0, or 1 if it could not be run. */
static int
run_interactive_shell(void)
{
	struct sigaction ignore;
	struct sigaction old_interrupt;
	struct sigaction old_quit;
	const char *shell;
	pid_t child;
	pid_t waited;
	int status;

	/* Chooses the shell. */
	shell = mx_var_get("SHELL");
	if (shell == NULL || shell[0] == '\0')
		shell = "/bin/sh";

	/* Ignores the interrupt and quit keys while the shell has the terminal. */
	memset(&ignore, 0, sizeof(ignore));
	ignore.sa_handler = SIG_IGN;
	sigemptyset(&ignore.sa_mask);
	sigaction(SIGINT, &ignore, &old_interrupt);
	sigaction(SIGQUIT, &ignore, &old_quit);

	/* Makes the process for the shell. */
	fflush(stdout);
	fflush(stderr);
	child = fork();
	if (child < 0) {
		fprintf(stderr, "mailx: cannot start %s: %s\n", shell, strerror(errno));
		sigaction(SIGINT, &old_interrupt, NULL);
		sigaction(SIGQUIT, &old_quit, NULL);
		return 1;
	}

	/* In the process: takes back the signal handling and becomes the shell. */
	if (child == 0) {
		sigaction(SIGINT, &old_interrupt, NULL);
		sigaction(SIGQUIT, &old_quit, NULL);
		execl(shell, shell, (char *)NULL);
		fprintf(stderr, "mailx: %s: %s\n", shell, strerror(errno));
		_exit(127);
	}

	/* Waits for the shell to end, going on after an interrupted wait. */
	status = 0;
	waited = waitpid(child, &status, 0);
	while (waited < 0 && errno == EINTR)
		waited = waitpid(child, &status, 0);

	/* Takes back the signal handling. */
	sigaction(SIGINT, &old_interrupt, NULL);
	sigaction(SIGQUIT, &old_quit, NULL);

	/* Reports a wait that failed. */
	if (waited < 0)
		return 1;

	/* Succeeded: the shell has ended. */
	return 0;
}

/* Says how a command ended when it did not end well. */
static void
report_command_status(
	const char *command,
	int status)
{
	/* The command could not be run. */
	if (status < 0) {
		fprintf(stderr, "mailx: %s: could not be run\n", command);
		return;
	}

	/* The command ended by itself with a status. */
	if ((status & 0x7f) == 0) {
		fprintf(stderr, "mailx: %s: exit status %d\n", command, (status >> 8) & 0xff);
		return;
	}

	/* A signal ended the command. */
	fprintf(stderr, "mailx: %s: did not end well\n", command);
}
