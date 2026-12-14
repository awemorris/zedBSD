/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The commands of Receive Mode that read and change a mailbox: leaving,
 * changing the file, listing and showing messages, deleting them and marking
 * what becomes of them when mailx quits.
 */

#include "userland/base/mailx/mailx.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef UNUSED_PARAMETER
#define UNUSED_PARAMETER(parameter) ((void)(parameter))
#endif

/*
 * The path of the file that was open before the present one.
 *
 * The file command takes it for the # name; it is NULL until the file
 * command has changed files, and it is replaced each time.
 */
static char *previous_path;

static int read_list(const char *arguments, int flags, size_t **list, size_t *count);
static int show_messages(const size_t *list, size_t count, int how);
static int is_blank_text(const char *text);
static size_t first_of_page(int page);
static void write_page(int page);
static int last_page(void);
static int find_visible_after(size_t index, size_t *found);
static int find_visible_before(size_t index, size_t *found);
static int count_deleted(void);
static char *resolve_file(const char *name, int *system);
static void report_file_status(void);
static void report_empty_box(void);
static char *quote_for_shell(const char *text);

/*
 * Ends the program after writing the mailbox as the states of the messages say.
 */
int
mx_cmd_quit(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);
	UNUSED_PARAMETER(name);

	/* Asks the loop that reads commands to stop, saving the mailbox. */
	mx_request_quit(1);

	/* The command worked. */
	return 0;
}

/*
 * Ends the program without changing the mailbox.
 */
int
mx_cmd_exit(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);
	UNUSED_PARAMETER(name);

	/* Asks the loop that reads commands to stop, leaving the mailbox as it was. */
	mx_request_quit(0);

	/* The command worked. */
	return 0;
}

/*
 * Changes the file of messages, or tells which one is open.
 *
 * The special names are % (the system mailbox), %user, # (the previous file),
 * & (the mbox) and +name (a file in the folder directory).  The present file
 * is closed as quit would, and the new file is opened.
 */
int
mx_cmd_file(
	const char *arguments,
	const char *name)
{
	struct mx_list words;
	const char *setting;
	char *path;
	char *old_path;
	int system;
	int status;
	int old_system;
	int blank;

	UNUSED_PARAMETER(name);

	/* Tells which file is open, when no file is named. */
	blank = is_blank_text(arguments);
	if (blank) {
		report_file_status();
		return 0;
	}

	/* Takes the one name. */
	memset(&words, 0, sizeof(words));
	status = mx_split_arguments(arguments, &words);
	if (status != 0) {
		mx_list_free(&words);
		return 1;
	}

	/* Refuses more than one name. */
	if (words.count != 1) {
		fprintf(stderr, "mailx: file: one file name is wanted\n");
		mx_list_free(&words);
		return 1;
	}

	/* Finds the path the name stands for. */
	system = 0;
	path = resolve_file(words.item[0], &system);
	mx_list_free(&words);
	if (path == NULL)
		return 1;

	/* Makes sure the file can be read before the open file is given up. */
	status = access(path, R_OK);
	if (status != 0) {
		fprintf(stderr, "mailx: %s: %s\n", path, strerror(errno));
		free(path);
		return 1;
	}

	/* Closes the open file as quit would. */
	old_path = mx_strdup(mx_box.path);
	old_system = mx_box.system;
	status = mx_box_close(1);
	if (status != 0)
		fprintf(stderr, "mailx: %s: could not be written\n", old_path);

	/* Opens the new file; if it cannot be, goes back to the old one. */
	status = mx_box_open(path, system);
	if (status != 0) {
		mx_box_open(old_path, old_system);
		free(path);
		free(old_path);
		return 1;
	}

	/* Remembers the file that was left for the # name. */
	free(previous_path);
	previous_path = old_path;
	free(path);

	/* Says that the new file has no message. */
	if (mx_box.count == 0) {
		report_empty_box();
		return 0;
	}

	/* Writes the state of the new file, and the summary of its first page. */
	report_file_status();
	setting = mx_var_get("header");
	if (setting != NULL)
		mx_cmd_headers("", "headers");

	/* The command worked. */
	return 0;
}

/*
 * Lists the files in the folder directory with the lister.
 */
int
mx_cmd_folders(
	const char *arguments,
	const char *name)
{
	const char *folder;
	const char *lister;
	char *directory;
	char *quoted;
	char *command;
	size_t length;
	int status;

	UNUSED_PARAMETER(arguments);
	UNUSED_PARAMETER(name);

	/* Refuses when there is no folder directory. */
	folder = mx_var_get("folder");
	if (folder == NULL || folder[0] == '\0') {
		fprintf(stderr, "mailx: no value set for \"folder\"\n");
		return 1;
	}

	/* Finds the directory, which may be relative to the home directory. */
	directory = mx_expand_file("+");
	if (directory == NULL)
		return 1;

	/* Builds the command: the lister and the directory in single quotes. */
	lister = mx_var_get("LISTER");
	if (lister == NULL || lister[0] == '\0')
		lister = "ls";

	/* Makes the command: the lister and the directory. */
	quoted = quote_for_shell(directory);
	length = strlen(lister) + strlen(quoted) + 2;
	command = mx_alloc(length);
	snprintf(command, length, "%s %s", lister, quoted);
	free(quoted);
	free(directory);

	/* Runs it. */
	fflush(stdout);
	status = mx_shell_run(command, -1, -1);
	free(command);
	if (status != 0)
		return 1;

	/* The command worked. */
	return 0;
}

/*
 * Writes the page of header summaries that holds a message.
 *
 * Without an argument it is the page of the current message, which stays
 * current; with one, the message that begins that page becomes current.
 */
int
mx_cmd_headers(
	const char *arguments,
	const char *name)
{
	size_t *list;
	size_t count;
	size_t first;
	int status;
	int page;
	int blank;

	UNUSED_PARAMETER(name);

	/* Refuses when there is no message. */
	if (mx_box.count == 0) {
		fprintf(stderr, "mailx: no messages\n");
		return 1;
	}

	/* Writes the page of the current message. */
	blank = is_blank_text(arguments);
	if (blank) {
		page = mx_summary_page(mx_box.current);
		write_page(page);
		return 0;
	}

	/* Finds the message asked for, and moves to the first message of its page. */
	status = read_list(arguments, MX_LIST_SINGLE, &list, &count);
	if (status != 0)
		return 1;

	/* Takes the page of the message, and the message that begins it. */
	page = mx_summary_page(list[0]);
	free(list);
	first = first_of_page(page);
	mx_box_set_current(first);

	/* Writes the page. */
	write_page(page);

	/* The command worked. */
	return 0;
}

/*
 * Writes the header summary of each message of a list.
 */
int
mx_cmd_from(
	const char *arguments,
	const char *name)
{
	size_t *list;
	size_t count;
	size_t index;
	int status;

	UNUSED_PARAMETER(name);

	/* Reads the list. */
	status = read_list(arguments, 0, &list, &count);
	if (status != 0)
		return 1;

	/* Writes a line for each message. */
	for (index = 0;
	     index < count;
	     index++)
		mx_summary_line(stdout, list[index]);

	/* The last message becomes current. */
	mx_box_set_current(list[count - 1]);
	free(list);

	/* The command worked. */
	return 0;
}

/*
 * Writes the next or the previous page of header summaries.
 *
 * The argument is + for the next page, - for the one before, and nothing
 * means +.  The first message of the page becomes current.
 */
int
mx_cmd_scroll(
	const char *arguments,
	const char *name)
{
	size_t first;
	size_t index;
	int current_page;
	int new_page;
	int final_page;
	int step;
	int blank;

	UNUSED_PARAMETER(name);

	/* Takes the direction. */
	step = 1;
	index = 0;
	while (arguments[index] == ' ' || arguments[index] == '\t')
		index++;

	/* Reads the plus or minus that says which way to go. */
	if (arguments[index] == '-') {
		step = -1;
		index++;
	} else if (arguments[index] == '+') {
		index++;
	}

	/* Refuses anything but a direction. */
	blank = is_blank_text(arguments + index);
	if (!blank) {
		fprintf(stderr, "mailx: z: %s: wrong argument\n", arguments);
		return 1;
	}

	/* Refuses when there is no message. */
	if (mx_box.count == 0) {
		fprintf(stderr, "mailx: no messages\n");
		return 1;
	}

	/* Moves one page from the page of the current message, within the pages that exist. */
	current_page = mx_summary_page(mx_box.current);
	final_page = last_page();
	new_page = current_page + step;
	if (new_page < 0 || new_page > final_page) {
		fprintf(stderr, "mailx: no more headers\n");
		return 1;
	}

	/* Makes the first message of the new page current, and writes the page. */
	first = first_of_page(new_page);
	mx_box_set_current(first);
	write_page(new_page);

	/* The command worked. */
	return 0;
}

/*
 * Writes the number of the current message.
 */
int
mx_cmd_number(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);
	UNUSED_PARAMETER(name);

	/* Refuses when there is no message. */
	if (mx_box.count == 0) {
		fprintf(stderr, "mailx: no messages\n");
		return 1;
	}

	/* Writes the number, which counts from 1. */
	printf("%zu\n", mx_box.current + 1);

	/* The command worked. */
	return 0;
}

/*
 * Writes messages: print and type leave out the header fields that discard and
 * retain hide, Print and Type write them all.
 */
int
mx_cmd_print(
	const char *arguments,
	const char *name)
{
	size_t *list;
	size_t count;
	int status;
	int how;

	/* Reads the list. */
	status = read_list(arguments, 0, &list, &count);
	if (status != 0)
		return 1;

	/* The capital forms write every header field. */
	how = 0;
	if (name[0] >= 'A' && name[0] <= 'Z')
		how = MX_OUT_ALL;

	/* Writes the messages. */
	status = show_messages(list, count, how);
	free(list);
	if (status != 0)
		return 1;

	/* The command worked. */
	return 0;
}

/*
 * Marks messages deleted.
 *
 * The deletion happens when the mailbox is closed.  The message after the last
 * one deleted becomes current, or else the one before it; with autoprint set
 * that message is written.
 */
int
mx_cmd_delete(
	const char *arguments,
	const char *name)
{
	size_t *list;
	size_t count;
	size_t index;
	size_t highest;
	size_t found;
	const char *setting;
	int status;
	int remains;

	UNUSED_PARAMETER(name);

	/* Reads the list. */
	status = read_list(arguments, 0, &list, &count);
	if (status != 0)
		return 1;

	/* Marks each message, which no longer goes to the mbox. */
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

	/* Makes current the first message after the last deleted one that is not deleted, or else the last before it. */
	remains = find_visible_after(highest, &found);
	if (!remains)
		remains = find_visible_before(highest, &found);

	/* Keeps the last deleted message current when no other is left. */
	if (!remains)
		found = highest;

	/* Makes that message current. */
	mx_box_set_current(found);

	/* With autoprint set, writes the message that became current. */
	setting = mx_var_get("autoprint");
	if (remains && setting != NULL) {
		list = mx_alloc(sizeof(*list));
		list[0] = found;
		show_messages(list, 1, 0);
		free(list);
	}

	/* The command worked. */
	return 0;
}

/*
 * Brings deleted messages back.
 *
 * Without an argument it is the first deleted message after the current one,
 * or else the last before it.  The messages count as read.
 */
int
mx_cmd_undelete(
	const char *arguments,
	const char *name)
{
	size_t *list;
	size_t count;
	size_t index;
	size_t found;
	const char *setting;
	int status;
	int is_deleted;
	int blank;

	UNUSED_PARAMETER(name);

	/* Refuses when there is no message. */
	if (mx_box.count == 0) {
		fprintf(stderr, "mailx: no messages\n");
		return 1;
	}

	/* Finds the messages: those listed, or by default a deleted one near the current message. */
	blank = is_blank_text(arguments);
	if (blank) {
		found = 0;
		is_deleted = 0;
		for (index = mx_box.current + 1;
		     index < mx_box.count && !is_deleted;
		     index++) {
			if (mx_box.message[index].state == MX_DELETED) {
				found = index;
				is_deleted = 1;
			}
		}

		/* Looks before the current message for one that is deleted. */
		for (index = mx_box.current;
		     index > 0 && !is_deleted;
		     index--) {
			if (mx_box.message[index - 1].state == MX_DELETED) {
				found = index - 1;
				is_deleted = 1;
			}
		}

		/* Refuses when there is nothing to bring back. */
		if (!is_deleted) {
			fprintf(stderr, "mailx: no applicable messages\n");
			return 1;
		}

		/* Takes the message that was found. */
		list = mx_alloc(sizeof(*list));
		list[0] = found;
		count = 1;
	} else {
		status = read_list(arguments, MX_LIST_UNDELETE, &list, &count);
		if (status != 0)
			return 1;
	}

	/* Makes each message read. */
	for (index = 0;
	     index < count;
	     index++) {
		mx_box.message[list[index]].state = MX_READ;
		mx_box.message[list[index]].was_read = 1;
	}

	/* Remembers that the mailbox changed. */
	mx_box.modified = 1;

	/* The last message becomes current, and with autoprint set it is written. */
	mx_box_set_current(list[count - 1]);
	setting = mx_var_get("autoprint");
	if (setting != NULL) {
		list[0] = list[count - 1];
		show_messages(list, 1, 0);
	}

	/* Gives back the list. */
	free(list);

	/* The command worked. */
	return 0;
}

/*
 * Marks messages of the system mailbox to be kept in it.
 */
int
mx_cmd_hold(
	const char *arguments,
	const char *name)
{
	size_t *list;
	size_t count;
	size_t index;
	int status;

	/* Refuses in any other mailbox. */
	if (!mx_box.system) {
		fprintf(stderr, "mailx: %s: only in the system mailbox\n", name);
		return 1;
	}

	/* Reads the list. */
	status = read_list(arguments, 0, &list, &count);
	if (status != 0)
		return 1;

	/* Marks each message preserved, which no longer goes to the mbox. */
	for (index = 0;
	     index < count;
	     index++) {
		mx_box.message[list[index]].state = MX_PRESERVED;
		mx_box.message[list[index]].to_mbox = 0;
	}

	/* Remembers that the mailbox changed. */
	mx_box.modified = 1;

	/* The last message becomes current, and counts as already written for next. */
	mx_box_set_current(list[count - 1]);
	mx_box.current_shown = 1;
	free(list);

	/* The command worked. */
	return 0;
}

/*
 * Marks messages of the system mailbox to go to the mbox when mailx quits,
 * whether or not hold is set.
 */
int
mx_cmd_mbox(
	const char *arguments,
	const char *name)
{
	size_t *list;
	size_t count;
	size_t index;
	int status;

	/* Refuses in any other mailbox. */
	if (!mx_box.system) {
		fprintf(stderr, "mailx: %s: only in the system mailbox\n", name);
		return 1;
	}

	/* Reads the list. */
	status = read_list(arguments, 0, &list, &count);
	if (status != 0)
		return 1;

	/* Marks each message, taking it out of the preserved ones. */
	for (index = 0;
	     index < count;
	     index++) {
		mx_box.message[list[index]].to_mbox = 1;
		if (mx_box.message[list[index]].state == MX_PRESERVED) {
			mx_box.message[list[index]].state = MX_READ;
			mx_box.message[list[index]].was_read = 1;
		}
	}

	/* Remembers that the mailbox changed. */
	mx_box.modified = 1;

	/* The last message becomes current, and counts as already written for next. */
	mx_box_set_current(list[count - 1]);
	mx_box.current_shown = 1;
	free(list);

	/* The command worked. */
	return 0;
}

/*
 * Marks messages of the system mailbox to go to the mbox when mailx quits, as
 * mbox does, except that a message that was saved stays saved.
 */
int
mx_cmd_touch(
	const char *arguments,
	const char *name)
{
	size_t *list;
	size_t count;
	size_t index;
	int status;

	/* Refuses in any other mailbox. */
	if (!mx_box.system) {
		fprintf(stderr, "mailx: %s: only in the system mailbox\n", name);
		return 1;
	}

	/* Reads the list. */
	status = read_list(arguments, 0, &list, &count);
	if (status != 0)
		return 1;

	/* Marks each message but those that were saved. */
	for (index = 0;
	     index < count;
	     index++) {
		if (mx_box.message[list[index]].state == MX_SAVED)
			continue;

		/* Marks the message for the mbox, taking it out of the preserved ones. */
		mx_box.message[list[index]].to_mbox = 1;
		if (mx_box.message[list[index]].state == MX_PRESERVED) {
			mx_box.message[list[index]].state = MX_READ;
			mx_box.message[list[index]].was_read = 1;
		}
	}

	/* Remembers that the mailbox changed. */
	mx_box.modified = 1;

	/* The last message becomes current, and counts as already written for next. */
	mx_box_set_current(list[count - 1]);
	mx_box.current_shown = 1;
	free(list);

	/* The command worked. */
	return 0;
}

/*
 * Writes the next message.
 *
 * With a message as the argument, that message.  Without, the current message
 * if it has not been written since it became current, and else the message
 * after it.
 */
int
mx_cmd_next(
	const char *arguments,
	const char *name)
{
	size_t *list;
	size_t count;
	size_t found;
	int status;
	int is_deleted;
	int remains;
	int blank;

	UNUSED_PARAMETER(name);

	/* Refuses when there is no message. */
	if (mx_box.count == 0) {
		fprintf(stderr, "mailx: no messages\n");
		return 1;
	}

	/* Writes the message that was named. */
	blank = is_blank_text(arguments);
	if (!blank) {
		status = read_list(arguments, MX_LIST_SINGLE, &list, &count);
		if (status != 0)
			return 1;

		/* Makes the message current and writes it. */
		mx_box_set_current(list[0]);
		status = show_messages(list, 1, 0);
		free(list);
		if (status != 0)
			return 1;

		/* Succeeded: the message is written. */
		return 0;
	}

	/* Writes the current message when it has not been written, unless it is deleted. */
	is_deleted = (mx_box.message[mx_box.current].state == MX_DELETED);
	if (!mx_box.current_shown && !is_deleted) {
		list = mx_alloc(sizeof(*list));
		list[0] = mx_box.current;
		status = show_messages(list, 1, 0);
		free(list);
		if (status != 0)
			return 1;

		/* Succeeded: the current message is written. */
		return 0;
	}

	/* Says so when no message is left after the current one. */
	remains = find_visible_after(mx_box.current, &found);
	if (!remains) {
		printf("At EOF\n");
		return 0;
	}

	/* Writes the first message after the current one that is not deleted. */
	mx_box_set_current(found);
	list = mx_alloc(sizeof(*list));
	list[0] = found;
	status = show_messages(list, 1, 0);
	free(list);
	if (status != 0)
		return 1;

	/* The command worked. */
	return 0;
}

/* Reads the message list of a command, with the flags; gives 0, or 1 after a diagnostic. */
static int
read_list(
	const char *arguments,
	int flags,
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
	status = mx_msglist(arguments, flags, list, count, NULL);
	if (status != 0)
		return 1;

	/* Succeeded: the list is made. */
	return 0;
}

/* Writes the messages of a list, which count as read; the last becomes current.  Gives 0, or 1 if the writing was interrupted or failed. */
static int
show_messages(
	const size_t *list,
	size_t count,
	int how)
{
	FILE *out;
	size_t index;
	size_t lines;
	int status;
	int result;

	/* Opens the pager if the messages are longer than the screen. */
	lines = 0;
	for (index = 0;
	     index < count;
	     index++)
		lines += mx_box.message[list[index]].lines + 1;
	out = mx_pager_open(lines);

	/* Writes each message and marks it read. */
	result = 0;
	for (index = 0;
	     index < count && result == 0;
	     index++) {
		status = mx_message_write(out, list[index], how, NULL);
		if (status != 0)
			result = 1;

		/* Counts the message as read and makes it current, so that the next command works on it. */
		mx_box_mark_read(list[index]);
		mx_box_set_current(list[index]);
		mx_box.current_shown = 1;
	}

	/* Closes the pager, which shows what was collected. */
	mx_pager_close(out);

	/* Reports whether every message was written. */
	if (result != 0)
		return 1;

	/* Succeeded: the messages are written. */
	return 0;
}

/* Tells whether a text holds nothing but blanks. */
static int
is_blank_text(
	const char *text)
{
	size_t index;

	/* Looks for a character that is not a blank. */
	for (index = 0;
	     text[index] != '\0';
	     index++) {
		if (text[index] != ' ' && text[index] != '\t')
			return 0;
	}

	/* The text is empty or of blanks. */
	return 1;
}

/* Gives the first message of a page of header summaries that is not deleted. */
static size_t
first_of_page(
	int page)
{
	size_t low;
	size_t high;
	size_t middle;
	int middle_page;

	/* Searches for the first message whose page is not before this one; the pages never go back. */
	low = 0;
	high = mx_box.count;
	while (low < high) {
		middle = low + (high - low) / 2;
		middle_page = mx_summary_page(middle);
		if (middle_page < page)
			low = middle + 1;
		else
			high = middle;
	}

	/* Passes the deleted messages at the start of the page. */
	while (low < mx_box.count && mx_box.message[low].state == MX_DELETED)
		low++;

	/* Stays on the last message when every message from the page on is deleted. */
	if (low >= mx_box.count)
		low = mx_box.count - 1;

	/* Succeeded: the first message. */
	return low;
}

/* Writes the header summaries of one page. */
static void
write_page(
	int page)
{
	size_t index;
	int index_page;

	/* Goes over the messages of the page, leaving out the deleted ones. */
	index = first_of_page(page);
	while (index < mx_box.count) {
		index_page = mx_summary_page(index);
		if (index_page > page)
			break;

		/* Writes the line of a message that is not deleted. */
		if (mx_box.message[index].state != MX_DELETED)
			mx_summary_line(stdout, index);

		/* Goes on to the next message. */
		index++;
	}
}

/* Gives the number of the last page. */
static int
last_page(void)
{
	size_t index;
	int page;

	/* The last message that is not deleted is on the last page. */
	for (index = mx_box.count;
	     index > 0;
	     index--) {
		if (mx_box.message[index - 1].state != MX_DELETED) {
			page = mx_summary_page(index - 1);
			return page;
		}
	}

	/* With every message deleted there is one empty page. */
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

/* Counts the messages marked deleted. */
static int
count_deleted(void)
{
	size_t index;
	int deleted;

	/* Counts them. */
	deleted = 0;
	for (index = 0;
	     index < mx_box.count;
	     index++) {
		if (mx_box.message[index].state == MX_DELETED)
			deleted++;
	}

	/* Succeeded: the number. */
	return deleted;
}

/*
 * Turns a name typed for the file command into a path; system is set for a
 * system mailbox.  Gives NULL after a diagnostic.
 */
static char *
resolve_file(
	const char *name,
	int *system)
{
	char *path;
	char *own;
	const char *mbox;
	int different;

	/* % is the system mailbox of the user, and %name that of another user. */
	if (name[0] == '%') {
		if (name[1] == '\0')
			path = mx_system_mailbox(mx_login());
		else
			path = mx_system_mailbox(name + 1);

		/* Says that the name is no user's. */
		if (path == NULL)
			fprintf(stderr, "mailx: %s: no such user name\n", name);

		/* Marks the path as a system mailbox, and gives it. */
		*system = 1;
		return path;
	}

	/* # is the file that was open before, & is the mbox, and any other name goes through the file name rules. */
	if (name[0] == '#' && name[1] == '\0') {
		if (previous_path == NULL) {
			fprintf(stderr, "mailx: no previous file\n");
			return NULL;
		}

		/* Takes the path of the previous file. */
		path = mx_strdup(previous_path);
	} else if (name[0] == '&' && name[1] == '\0') {
		mbox = mx_var_get("MBOX");
		if (mbox != NULL && mbox[0] != '\0')
			path = mx_expand_file(mbox);
		else
			path = mx_home_path("mbox");

		/* Says that there is no mbox. */
		if (path == NULL)
			fprintf(stderr, "mailx: there is no mbox\n");
	} else {
		path = mx_expand_file(name);
	}

	/* Gives up when no path was made. */
	if (path == NULL)
		return NULL;

	/* A path that is the system mailbox of the user is read as one. */
	own = mx_system_mailbox(mx_login());
	if (own != NULL) {
		different = strcmp(own, path);
		if (different == 0)
			*system = 1;
	}

	/* Gives back the path of the mailbox of the user. */
	free(own);

	/* Succeeded: the caller owns the path. */
	return path;
}

/* Writes the name of the open file and how many messages it has. */
static void
report_file_status(void)
{
	const char *suffix;
	int deleted;

	/* Writes the line, with message in the plural unless there is one. */
	deleted = count_deleted();
	suffix = "s";
	if (mx_box.count == 1)
		suffix = "";

	/* Writes the line. */
	printf("\"%s\": %zu message%s %d deleted\n", mx_box.path, mx_box.count, suffix, deleted);
}

/* Says that the open file has no message. */
static void
report_empty_box(void)
{
	const char *slash;

	/* The system mailbox is the mail of a user; say whose. */
	if (mx_box.system) {
		slash = strrchr(mx_box.path, '/');
		if (slash == NULL)
			slash = mx_box.path - 1;

		/* Says whose mailbox is empty. */
		printf("No mail for %s\n", slash + 1);
		return;
	}

	/* Another file is named. */
	fprintf(stderr, "mailx: %s: no messages\n", mx_box.path);
}

/* Puts a string in single quotes for the shell, a single quote in it ending the quotes and being escaped; the caller frees the result. */
static char *
quote_for_shell(
	const char *text)
{
	struct mx_buf quoted;
	size_t index;
	char *result;

	/* Opens the quote. */
	quoted.data = NULL;
	quoted.length = 0;
	quoted.capacity = 0;
	mx_buf_reset(&quoted);
	mx_buf_add(&quoted, "'", 1);

	/* Copies the text. */
	for (index = 0;
	     text[index] != '\0';
	     index++) {
		if (text[index] == '\'')
			mx_buf_addstr(&quoted, "'\\''");
		else
			mx_buf_add(&quoted, text + index, 1);
	}

	/* Closes the quote. */
	mx_buf_add(&quoted, "'", 1);
	result = mx_strdup(quoted.data);
	mx_buf_free(&quoted);

	/* Succeeded: the caller owns the string. */
	return result;
}
