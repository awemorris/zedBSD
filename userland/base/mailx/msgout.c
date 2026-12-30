/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the mailx utility writes about the messages of a mailbox: the header
 * summary lines and the messages themselves, through the pager if they are
 * long.
 */

#include "userland/base/mailx/mailx.h"

#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

/* The longest line of a header summary, in bytes. */
#define SUMMARY_WIDTH 80

/* The size of a screenful of header summaries when nothing says otherwise. */
#define DEFAULT_SCREEN 20

/* The number of lines of a terminal when it cannot be asked. */
#define DEFAULT_ROWS 24

/*
 * The stream the pager is fed through, and the name of its file.
 *
 * The output is collected in an unlinked temporary file and the pager reads
 * it when mx_pager_close is called.  Both are empty while no pager output is
 * being collected.
 */
static FILE *pager_stream;

static const char *pager_command;

static unsigned terminal_rows(void);
static size_t screen_size(void);
static void clean_text(char *text);
static void from_date(const char *line, size_t length, char date[17]);
static int interrupt_pending(void);
static void write_line(FILE *out, const char *prefix, const char *text, size_t length);

/*
 * Writes the header summary line of a message.
 *
 * The line is the current mark, the state, the number, the author, the date,
 * the lines and bytes, and the subject cut to keep the line within 80 bytes.
 * The author is the From field the sender wrote, so it can name anyone.
 */
void
mx_summary_line(
	FILE *out,
	size_t index)
{
	struct mx_buf subject;
	struct mx_buf from_line;
	struct mx_buf recipient;
	struct mx_list list;
	char head[256];
	char date[17];
	char mark;
	char letter;
	const char *showto;
	char *author;
	char *shown;
	char *bare;
	size_t head_length;
	size_t room;
	size_t from_length;
	int found;
	int status;
	int is_me;

	/* Ignores a message that is not there. */
	if (index >= mx_box.count)
		return;

	/* Finds the author, which is the person the mail is to when showto is set and the author is the user. */
	author = mx_box_author(index);
	shown = author;
	bare = NULL;
	showto = mx_var_get("showto");
	if (showto != NULL) {
		is_me = mx_is_me(author);
		if (is_me) {
			recipient.data = NULL;
			recipient.length = 0;
			recipient.capacity = 0;
			mx_buf_reset(&recipient);
			found = mx_box_header(index, "To", &recipient);
			memset(&list, 0, sizeof(list));
			if (found == 1)
				mx_address_parse(recipient.data, &list);

			/* Shows the first address the message is to. */
			if (list.count > 0) {
				bare = mx_address_bare(list.item[0]);
				shown = mx_alloc(strlen(bare) + 4);
				snprintf(shown, strlen(bare) + 4, "To %s", bare);
			}

			/* Gives back what was read. */
			mx_list_free(&list);
			mx_buf_free(&recipient);
		}
	}

	/* Makes the text safe to write to a terminal. */
	clean_text(shown);

	/* Finds the date, which is the part of the From line after the sender. */
	from_line.data = NULL;
	from_line.length = 0;
	from_line.capacity = 0;
	mx_buf_reset(&from_line);
	date[0] = '\0';
	status = mx_box_text(index, &from_line);
	if (status == 0) {
		from_length = 0;
		while (from_length < from_line.length && from_line.data[from_length] != '\n')
			from_length++;

		/* Takes the date from the line. */
		from_date(from_line.data, from_length, date);
	}

	/* Gives back the text. */
	mx_buf_free(&from_line);

	/* Chooses the marks. */
	mark = ' ';
	if (index == mx_box.current)
		mark = '>';

	/* Chooses the letter of the state. */
	letter = ' ';
	if (mx_box.message[index].state == MX_NEW)
		letter = 'N';
	else if (mx_box.message[index].state == MX_UNREAD)
		letter = 'U';
	else if (mx_box.message[index].state == MX_PRESERVED)
		letter = 'P';
	else if (mx_box.message[index].state == MX_SAVED)
		letter = '*';

	/* A message that goes to the mbox is marked M. */
	if (mx_box.message[index].to_mbox && mx_box.message[index].state != MX_SAVED)
		letter = 'M';

	/* Writes the part before the subject. */
	snprintf(head, sizeof(head), "%c%c%4zu %-20.20s %-16.16s %4zu/%-5zu ", mark, letter, index + 1, shown, date, mx_box.message[index].lines, mx_box.message[index].size);
	head_length = strlen(head);

	/* Cuts the subject to what is left of the line, not in the middle of a character. */
	subject.data = NULL;
	subject.length = 0;
	subject.capacity = 0;
	mx_buf_reset(&subject);
	found = mx_box_header(index, "Subject", &subject);
	if (found != 1)
		mx_buf_reset(&subject);

	/* Makes the subject safe to write to a terminal, and finds how much room is left. */
	clean_text(subject.data);
	room = 0;
	if (head_length < SUMMARY_WIDTH)
		room = SUMMARY_WIDTH - head_length;

	/* Cuts the subject, not in the middle of a character. */
	if (subject.length > room) {
		subject.length = room;
		while (subject.length > 0 && ((unsigned char)subject.data[subject.length] & 0xC0) == 0x80)
			subject.length--;

		/* Ends the cut subject. */
		subject.data[subject.length] = '\0';
	}

	/* Writes the line. */
	fprintf(out, "%s%s\n", head, subject.data);

	/* Gives back what was made. */
	mx_buf_free(&subject);
	if (shown != author)
		free(shown);

	/* Gives back the other strings. */
	free(bare);
	free(author);
}

/*
 * Gives the page of header summaries that holds a message.
 *
 * Pages are counted from 0 over the messages that are not deleted, a page
 * holding as many as the screen variable says.  A deleted message is in the
 * page of the next message that is not.
 */
int
mx_summary_page(
	size_t index)
{
	size_t position;
	size_t before;
	size_t size;

	/* Counts the messages before this one that are not deleted. */
	position = 0;
	for (before = 0;
	     before < index && before < mx_box.count;
	     before++) {
		if (mx_box.message[before].state != MX_DELETED)
			position++;
	}

	/* Divides them into pages. */
	size = screen_size();

	/* Succeeded: the page. */
	return (int)(position / size);
}

/*
 * Writes a message, each line after a prefix.
 *
 * The flags say whether to write the label, the From line, every header field
 * or only those the discard and retain lists allow, and how much of the body.
 * Gives 0, 1 if an interrupt stopped the writing, and -1 if the message could
 * not be read.  An interrupt that is waiting is not taken until the
 * writing ends, so the caller's handler runs afterwards.
 */
int
mx_message_write(
	FILE *out,
	size_t index,
	int how,
	const char *prefix)
{
	struct mx_buf text;
	sigset_t block;
	sigset_t old;
	size_t from_length;
	size_t header_end;
	size_t position;
	size_t end;
	size_t body_start;
	size_t top_lines;
	size_t line_end;
	int status;
	int shown;
	int is_field;
	int interrupted;
	int is_continuation;
	size_t name_length;

	/* Reads the message. */
	text.data = NULL;
	text.length = 0;
	text.capacity = 0;
	mx_buf_reset(&text);
	status = mx_box_text(index, &text);
	if (status != 0) {
		mx_buf_free(&text);
		return -1;
	}

	/* Holds an interrupt back, so that it can be seen between lines instead of ending the program. */
	sigemptyset(&block);
	sigaddset(&block, SIGINT);
	sigprocmask(SIG_BLOCK, &block, &old);
	interrupted = 0;

	/* Writes the label. */
	if ((how & MX_OUT_NOLABEL) == 0)
		fprintf(out, "Message %zu:\n", index + 1);

	/* Finds the end of the From line and of the header fields. */
	from_length = 0;
	while (from_length < text.length && text.data[from_length] != '\n')
		from_length++;

	/* Includes the newline in the length. */
	if (from_length < text.length)
		from_length++;

	/* Finds the end of the header fields. */
	header_end = from_length + mx_box.message[index].header_size;
	if (header_end > text.length)
		header_end = text.length;

	/* Writes the From line, which the discard and retain lists do not touch. */
	if ((how & MX_OUT_BODY) == 0 && from_length > 0) {
		line_end = from_length;
		if (text.data[from_length - 1] == '\n')
			line_end--;

		/* Writes the line. */
		write_line(out, prefix, text.data, line_end);
	}

	/* Writes the header fields, a field with its continuation lines at once. */
	position = from_length;
	shown = 0;
	while ((how & MX_OUT_BODY) == 0 && position < header_end && !interrupted) {
		end = position;
		while (end < header_end && text.data[end] != '\n')
			end++;

		/* Finds where the line ends. */
		line_end = end;
		if (end < header_end)
			end++;

		/* A line that begins with a blank belongs to the field before it. */
		is_continuation = (text.data[position] == ' ' || text.data[position] == '\t');
		if (!is_continuation) {
			name_length = 0;
			is_field = mx_header_name(text.data + position, line_end - position, &name_length);
			if (!is_field)
				name_length = 0;

			/* Decides whether the field is written. */
			shown = 1;
			if ((how & MX_OUT_ALL) == 0)
				shown = mx_field_shown(text.data + position, name_length);
		}

		/* Writes the line of a field that is shown. */
		if (shown)
			write_line(out, prefix, text.data + position, line_end - position);

		/* Goes on to the next line. */
		position = end;
		interrupted = interrupt_pending();
	}

	/* Writes the empty line that ends the header, and finds where the body begins. */
	body_start = text.length;
	if (header_end < text.length && text.data[header_end] == '\n')
		body_start = header_end + 1;

	/* Writes the empty line that ends the header. */
	if ((how & MX_OUT_BODY) == 0 && !interrupted)
		fputc('\n', out);

	/* Writes the body, up to toplines lines when only the top is wanted. */
	top_lines = 0;
	if ((how & MX_OUT_TOP) != 0)
		top_lines = (size_t)mx_var_number("toplines", 5);

	/* Goes over the lines of the body. */
	position = body_start;
	while (position < text.length && !interrupted) {
		if ((how & MX_OUT_TOP) != 0 && top_lines == 0)
			break;

		/* Finds the end of the line. */
		end = position;
		while (end < text.length && text.data[end] != '\n')
			end++;

		/* Takes the line without its newline. */
		line_end = end;
		if (end < text.length)
			end++;

		/* Writes the line and counts it against the top lines. */
		write_line(out, prefix, text.data + position, line_end - position);
		if (top_lines > 0)
			top_lines--;

		/* Goes on to the next line. */
		position = end;
		interrupted = interrupt_pending();
	}

	/* Lets the interrupt that was held back take effect. */
	mx_buf_free(&text);
	sigprocmask(SIG_SETMASK, &old, NULL);

	/* Reports an interrupt. */
	if (interrupted)
		return 1;

	/* Succeeded: the message is written. */
	return 0;
}

/*
 * Opens the pager when the output is long enough.
 *
 * It is a pager when the standard output is a terminal, crt is set and holds
 * fewer lines than the output; the output is collected in a temporary file
 * and PAGER shows it in mx_pager_close.  Otherwise it is the standard output.
 */
FILE *
mx_pager_open(
	size_t lines)
{
	const char *crt;
	const char *command;
	char *path;
	long limit;
	int terminal;

	/* Writes straight to the standard output unless it is a terminal and crt is set. */
	crt = mx_var_get("crt");
	if (crt == NULL)
		return stdout;

	/* Pages only on a terminal. */
	terminal = isatty(STDOUT_FILENO);
	if (!terminal)
		return stdout;

	/* Pages only output longer than the number of lines crt names, or than the terminal when it names none. */
	limit = mx_var_number("crt", (long)terminal_rows());
	if (limit < 1)
		limit = (long)terminal_rows();

	/* Does not page output that fits. */
	if (lines <= (size_t)limit)
		return stdout;

	/* Collects the output in a file the pager can read. */
	pager_stream = mx_tempfile(&path);
	if (pager_stream == NULL)
		return stdout;

	/* Removes the name of the file, which is read through the stream. */
	unlink(path);
	free(path);

	/* Takes the pager the user chose, or more. */
	command = mx_var_get("PAGER");
	if (command == NULL || command[0] == '\0')
		command = "more";

	/* Remembers the pager for mx_pager_close. */
	pager_command = command;

	/* Succeeded: the output is collected. */
	return pager_stream;
}

/*
 * Closes what mx_pager_open gave.
 *
 * Nothing is done for the standard output; for a pager the collected output is
 * given to the pager, which is waited for.
 */
void
mx_pager_close(
	FILE *out)
{
	FILE *stream;
	int status;

	/* The standard output needs only to be flushed. */
	if (out != pager_stream || pager_stream == NULL) {
		fflush(out);
		return;
	}

	/* Runs the pager on the collected output. */
	stream = pager_stream;
	pager_stream = NULL;
	fflush(stream);
	rewind(stream);
	fflush(stdout);
	status = mx_shell_run(pager_command, fileno(stream), -1);
	if (status < 0)
		fprintf(stderr, "mailx: cannot run the pager\n");

	/* Gives back the collected output. */
	fclose(stream);
	pager_command = NULL;
}

/* Gives the number of lines of the terminal on the standard output. */
static unsigned
terminal_rows(void)
{
	struct winsize size;
	int status;

	/* Asks the terminal. */
	status = ioctl(STDOUT_FILENO, TIOCGWINSZ, &size);
	if (status != 0 || size.ws_row == 0)
		return DEFAULT_ROWS;

	/* Succeeded: the terminal's lines. */
	return size.ws_row;
}

/* Gives the number of header summaries in a screenful. */
static size_t
screen_size(void)
{
	long number;
	unsigned rows;
	int terminal;

	/* Takes the number the screen variable names. */
	number = mx_var_number("screen", 0);
	if (number > 0)
		return (size_t)number;

	/* Without it a terminal gives two lines less than its height, if that leaves enough. */
	terminal = isatty(STDOUT_FILENO);
	if (terminal) {
		rows = terminal_rows();
		if (rows >= 6)
			return rows - 2;
	}

	/* Anything else gets the usual number. */
	return DEFAULT_SCREEN;
}

/* Replaces the control characters of a string with question marks, so that a header cannot move the cursor or change the terminal. */
static void
clean_text(
	char *text)
{
	size_t index;

	/* Looks at each byte. */
	for (index = 0;
	     text[index] != '\0';
	     index++) {
		if ((unsigned char)text[index] < 0x20 || (unsigned char)text[index] == 0x7f)
			text[index] = '?';
	}
}

/* Takes the date out of a From line, in the local time; one of another form is its first 16 bytes. */
static void
from_date(
	const char *line,
	size_t length,
	char date[17])
{
	char written[64];
	size_t start;
	size_t count;
	int status;

	/* Skips "From " and the sender. */
	date[0] = '\0';
	start = 5;
	while (start < length && line[start] == ' ')
		start++;

	/* Skips the sender. */
	while (start < length && line[start] != ' ')
		start++;

	/* Skips the blanks before the date. */
	while (start < length && line[start] == ' ')
		start++;

	/* Takes what follows, as long as a date can be. */
	count = 0;
	while (start + count < length && count < sizeof(written) - 1) {
		written[count] = line[start + count];
		count++;
	}

	/* Ends it. */
	written[count] = '\0';

	/* Turns the date into the local time, or takes the start of what is no date of the usual form. */
	status = mx_date_local(written, date);
	if (status != 0)
		snprintf(date, 17, "%.16s", written);
}

/* Tells whether an interrupt is waiting, which was held back while the message was written. */
static int
interrupt_pending(void)
{
	sigset_t waiting;
	int status;

	/* Asks which signals are waiting. */
	sigemptyset(&waiting);
	status = sigpending(&waiting);
	if (status != 0)
		return 0;

	/* Tells about the interrupt. */
	status = sigismember(&waiting, SIGINT);
	if (status == 1)
		return 1;

	/* No interrupt is waiting. */
	return 0;
}

/* Writes one line, whose text does not hold its newline, after the prefix; an empty line gets no prefix. */
static void
write_line(
	FILE *out,
	const char *prefix,
	const char *text,
	size_t length)
{
	/* Puts the prefix before a line that has something in it. */
	if (prefix != NULL && prefix[0] != '\0' && length > 0)
		fputs(prefix, out);

	/* Writes the line and its newline, giving one to a last line that lacked it. */
	fwrite(text, 1, length, out);
	fputc('\n', out);
}
