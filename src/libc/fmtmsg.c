/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * XSI formatted diagnostic messages.
 *
 * A message has up to five components: a label, a severity, a text, an
 * action and a tag.  The first line holds the label, the severity name and
 * the text, joined with ": ".  The second line holds "TO FIX: " and the
 * action, then the tag.  The environment variable MSGVERB selects which
 * components go to standard error; the console always gets all of them.
 */

#include <errno.h>
#include <fcntl.h>
#include <fmtmsg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The bits that name the components of a message. */
#define SELECT_LABEL    0x01U
#define SELECT_SEVERITY 0x02U
#define SELECT_TEXT     0x04U
#define SELECT_ACTION   0x08U
#define SELECT_TAG      0x10U
#define SELECT_ALL      0x1fU

/* The text that introduces the action on the second line. */
#define ACTION_PREFIX "TO FIX: "

/* How sending a message to one output went. */
#define SEND_OK        0
#define SEND_FAILED    1
#define SEND_NO_MEMORY 2

/* The path of the system console. */
#define CONSOLE_PATH "/dev/console"

/*
 * A keyword of MSGVERB and the component it selects.
 *
 * The table is read-only and is searched for each word of the variable.
 */
struct verbosity_keyword {
	const char *name;
	unsigned bit;
};

/* The keywords of MSGVERB. */
static const struct verbosity_keyword verbosity_keywords[] = {
	{ "label", SELECT_LABEL },
	{ "severity", SELECT_SEVERITY },
	{ "text", SELECT_TEXT },
	{ "action", SELECT_ACTION },
	{ "tag", SELECT_TAG }
};

static unsigned find_keyword(const char *word, size_t length);
static unsigned fmtmsg_verbosity(void);
static const char *severity_name(int severity);
static const char *shown(unsigned select, unsigned bit, const char *text);
static size_t text_length(const char *text);
static size_t append_part(char *buffer, size_t position, const char *separator, const char *prefix, const char *part, int *present);
static size_t end_line(char *buffer, size_t position, int present);
static char *fmtmsg_compose(unsigned select, const char *label, int severity, const char *text, const char *action, const char *tag, size_t *length);
static int write_all(int descriptor, const char *text, size_t length);
static int send_message(int console, unsigned select, const char *label, int severity, const char *text, const char *action, const char *tag);
static int overall_result(int print_wanted, int print_status, int console_wanted, int console_status);

/*
 * Writes a formatted message to standard error and to the console.
 *
 * It returns MM_OK when every requested output took the message, MM_NOMSG
 * when only standard error failed, MM_NOCON when only the console failed
 * and MM_NOTOK when every requested output failed.  errno keeps the value of
 * the first failure.
 */
int
fmtmsg(
	long classification,
	const char *label,
	int severity,
	const char *text,
	const char *action,
	const char *tag)
{
	unsigned selected;
	int saved_errno;
	int print_wanted;
	int console_wanted;
	int print_status;
	int console_status;
	int result;

	/* Starts with both outputs untried and no error recorded. */
	saved_errno = 0;
	print_status = SEND_OK;
	console_status = SEND_OK;
	print_wanted = (classification & MM_PRINT) != 0;
	console_wanted = (classification & MM_CONSOLE) != 0;

	/* Writes to standard error the components that MSGVERB selects. */
	if (print_wanted != 0) {
		selected = fmtmsg_verbosity();
		print_status = send_message(0, selected, label, severity, text, action, tag);
		if (print_status != SEND_OK) {
			saved_errno = errno;
		}
	}

	/* Writes every component to the console. */
	if (console_wanted != 0) {
		console_status = send_message(1, SELECT_ALL, label, severity, text, action, tag);
		if (console_status != SEND_OK && saved_errno == 0) {
			saved_errno = errno;
		}
	}

	/* Leaves the errno of the first failure. */
	if (saved_errno != 0) {
		errno = saved_errno;
	}

	/* Decides what to report from what failed. */
	result = overall_result(print_wanted, print_status, console_wanted, console_status);

	/* The result for the outputs that were asked for. */
	return result;
}

/* Finds the component bit of a MSGVERB word, or 0 when the word is no keyword. */
static unsigned
find_keyword(
	const char *word,
	size_t length)
{
	size_t index;
	size_t name_length;
	int different;

	/* Compares the word with each keyword. */
	for (index = 0;
	     index < sizeof(verbosity_keywords) / sizeof(verbosity_keywords[0]);
	     index++) {
		name_length = strlen(verbosity_keywords[index].name);
		if (name_length != length)
			continue;

		/* The word has the length of this keyword; compares the letters. */
		different = strncmp(word, verbosity_keywords[index].name, length);
		if (different == 0)
			return verbosity_keywords[index].bit;
	}

	/* The word is not a keyword. */
	return 0;
}

/*
 * Reads MSGVERB and returns the components it selects.
 *
 * The variable is a list of keywords separated by colons.  A variable that
 * is unset, empty or not of that form selects every component.
 */
static unsigned
fmtmsg_verbosity(void)
{
	const char *verbosity;
	const char *word;
	const char *colon;
	size_t length;
	unsigned selected;
	unsigned bit;

	/* An unset or empty variable selects everything. */
	verbosity = getenv("MSGVERB");
	if (verbosity == NULL || verbosity[0] == '\0')
		return SELECT_ALL;

	/* Reads the words; an empty word or an unknown one spoils the whole. */
	selected = 0;
	word = verbosity;
	for (;;) {
		colon = strchr(word, ':');
		length = strlen(word);
		if (colon != NULL) {
			length = (size_t)(colon - word);
		}

		/* The word must be one of the keywords. */
		bit = find_keyword(word, length);
		if (bit == 0)
			return SELECT_ALL;

		/* Adds the component the word names. */
		selected |= bit;
		if (colon == NULL)
			break;

		/* Moves on to the word after the colon. */
		word = colon + 1;
	}

	/* Succeeded: the components named. */
	return selected;
}

/* Returns the name of a severity, or NULL when the value names none. */
static const char *
severity_name(
	int severity)
{
	/* Names the four severities of the XSI interface. */
	switch (severity) {
	case MM_HALT:
		return "HALT";
	case MM_ERROR:
		return "ERROR";
	case MM_WARNING:
		return "WARNING";
	case MM_INFO:
		return "INFO";
	default:
		break;
	}

	/* MM_NOSEV and any other value have no name. */
	return NULL;
}

/* Returns text when the component is selected, and NULL when it is not. */
static const char *
shown(
	unsigned select,
	unsigned bit,
	const char *text)
{
	/* A component that MSGVERB leaves out is not shown. */
	if ((select & bit) == 0)
		return NULL;

	/* The component is shown. */
	return text;
}

/* Returns the length of a text, which is 0 for a missing one. */
static size_t
text_length(
	const char *text)
{
	/* A missing component takes no room. */
	if (text == NULL)
		return 0;

	/* The length of the component. */
	return strlen(text);
}

/*
 * Appends one component to a line.
 *
 * A missing component is skipped.  A component that follows another one on
 * the same line is preceded by the separator.  *present tells whether the
 * line has a component yet.  It returns the new end of the buffer.
 */
static size_t
append_part(
	char *buffer,
	size_t position,
	const char *separator,
	const char *prefix,
	const char *part,
	int *present)
{
	size_t length;

	/* A missing component adds nothing. */
	if (part == NULL)
		return position;

	/* Writes the separator that stands between two components. */
	if (*present != 0) {
		length = strlen(separator);
		memcpy(buffer + position, separator, length);
		position += length;
	}

	/* Writes the component, with the words that introduce it. */
	length = strlen(prefix);
	memcpy(buffer + position, prefix, length);
	position += length;
	length = strlen(part);
	memcpy(buffer + position, part, length);
	position += length;

	/* The line now has a component. */
	*present = 1;

	/* The new end of the buffer. */
	return position;
}

/* Ends a line with a newline when it has a component. */
static size_t
end_line(
	char *buffer,
	size_t position,
	int present)
{
	/* A line without components is not written at all. */
	if (present == 0)
		return position;

	/* Ends the line. */
	buffer[position] = '\n';

	/* The new end of the buffer. */
	return position + 1;
}

/*
 * Builds the text of a message from the components that are selected and
 * not null.
 *
 * The result is allocated with malloc and holds the lines each ended by a
 * newline; its length is stored through length and is 0 when no component
 * is shown.  It returns NULL when memory ran out.
 */
static char *
fmtmsg_compose(
	unsigned select,
	const char *label,
	int severity,
	const char *text,
	const char *action,
	const char *tag,
	size_t *length)
{
	const char *name;
	char *buffer;
	size_t capacity;
	size_t position;
	int present;

	/* Keeps only the components that are selected. */
	label = shown(select, SELECT_LABEL, label);
	text = shown(select, SELECT_TEXT, text);
	action = shown(select, SELECT_ACTION, action);
	tag = shown(select, SELECT_TAG, tag);
	name = shown(select, SELECT_SEVERITY, severity_name(severity));

	/* Counts the bytes of the longest message these components make. */
	capacity = 64;
	capacity += text_length(label);
	capacity += text_length(name);
	capacity += text_length(text);
	capacity += text_length(action);
	capacity += text_length(tag);

	/* Allocates the buffer. */
	buffer = malloc(capacity);
	if (buffer == NULL)
		return NULL;

	/* Writes the first line: label, severity and text, joined by a colon and a space. */
	position = 0;
	present = 0;
	position = append_part(buffer, position, ": ", "", label, &present);
	position = append_part(buffer, position, ": ", "", name, &present);
	position = append_part(buffer, position, ": ", "", text, &present);
	position = end_line(buffer, position, present);

	/* Writes the second line: the action after its prefix, then the tag. */
	present = 0;
	position = append_part(buffer, position, " ", ACTION_PREFIX, action, &present);
	position = append_part(buffer, position, " ", "", tag, &present);
	position = end_line(buffer, position, present);

	/* Reports the length of the message. */
	*length = position;

	/* Succeeded: the message. */
	return buffer;
}

/*
 * Writes all of a text to a descriptor.
 *
 * It resumes after an interrupt and after a short write.  It returns 0, or
 * -1 with errno set.
 */
static int
write_all(
	int descriptor,
	const char *text,
	size_t length)
{
	ssize_t count;

	/* Writes until nothing is left. */
	while (length > 0) {
		count = write(descriptor, text, length);
		if (count < 0 && errno == EINTR)
			continue;

		/* The write failed. */
		if (count < 0)
			return -1;

		/* A write that moved nothing would loop forever. */
		if (count == 0) {
			errno = EIO;
			return -1;
		}

		/* Moves past what was written. */
		text += count;
		length -= (size_t)count;
	}

	/* Succeeded: all of the text was written. */
	return 0;
}

/*
 * Sends a message to standard error or to the console.
 *
 * It returns SEND_OK, SEND_FAILED with errno set, or SEND_NO_MEMORY.
 */
static int
send_message(
	int console,
	unsigned select,
	const char *label,
	int severity,
	const char *text,
	const char *action,
	const char *tag)
{
	char *message;
	size_t length;
	int descriptor;
	int written;
	int status;

	/* Builds the message from the components for this output. */
	message = fmtmsg_compose(select, label, severity, text, action, tag, &length);
	if (message == NULL)
		return SEND_NO_MEMORY;

	/* A message with no component shown writes nothing. */
	if (length == 0) {
		free(message);
		return SEND_OK;
	}

	/* Takes standard error, or opens the console without making it this process's terminal. */
	descriptor = STDERR_FILENO;
	if (console != 0) {
		descriptor = open(CONSOLE_PATH, O_WRONLY | O_NOCTTY | O_CLOEXEC);
	}

	/* The console could not be opened. */
	if (descriptor < 0) {
		free(message);
		return SEND_FAILED;
	}

	/* Writes the message. */
	status = SEND_OK;
	written = write_all(descriptor, message, length);
	if (written != 0) {
		status = SEND_FAILED;
	}

	/* Closes the console that this call opened. */
	if (console != 0) {
		close(descriptor);
	}

	/* The message text is no longer needed. */
	free(message);

	/* How the write went. */
	return status;
}

/* Turns what happened to each requested output into the return value of fmtmsg. */
static int
overall_result(
	int print_wanted,
	int print_status,
	int console_wanted,
	int console_status)
{
	/* Memory ran out building a message. */
	if (print_status == SEND_NO_MEMORY || console_status == SEND_NO_MEMORY)
		return MM_NOTOK;

	/* Only standard error was asked for and it failed. */
	if (console_wanted == 0 && print_status != SEND_OK)
		return MM_NOTOK;

	/* Only the console was asked for and it failed. */
	if (print_wanted == 0 && console_status != SEND_OK)
		return MM_NOTOK;

	/* Both were asked for and both failed. */
	if (print_status != SEND_OK && console_status != SEND_OK)
		return MM_NOTOK;

	/* Only standard error failed. */
	if (print_status != SEND_OK)
		return MM_NOMSG;

	/* Only the console failed. */
	if (console_status != SEND_OK)
		return MM_NOCON;

	/* Succeeded: every requested output took the message. */
	return MM_OK;
}
