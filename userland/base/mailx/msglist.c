/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The message lists of the mailx utility.
 *
 * A message list is a line of words, each of which names messages by number,
 * range, position, subject, kind or author.  The result is the numbers of the
 * messages, without repeats, in order.
 */

#include "userland/base/mailx/mailx.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static size_t skip_blanks(const char *text, size_t position);
static size_t skip_word(const char *text, size_t position);
static int parse_number(const char *word, size_t length, size_t *value);
static int select_word(const char *word, size_t length, int flags, unsigned char *marks);
static int parse_range(const char *word, size_t length, size_t *first, size_t *last);
static int mark_range(const char *word, size_t length, size_t first, size_t last, unsigned char *marks);
static int select_relative(char kind, int flags, unsigned char *marks);
static int select_state(const char *word, size_t length, unsigned char *marks);
static int select_subject(const char *word, size_t length, int flags, unsigned char *marks);
static void select_author(const char *word, size_t length, unsigned char *marks);
static int is_wanted_state(size_t index, int flags);

/*
 * Reads a list of messages.
 *
 * The words are separated by blanks.  Deleted messages are left out, except
 * for the :d kind; with MX_LIST_UNDELETE only the deleted ones are kept.  An
 * empty list is the current message.  With MX_LIST_SINGLE only the messages
 * of the first word that names any are kept, and only its first.  The numbers
 * are made in newly allocated memory that the caller frees.  Gives 0, or -1
 * after a diagnostic, and sets rest to the end of the text when rest is not
 * NULL.
 */
int
mx_msglist(
	const char *text,
	int flags,
	size_t **out,
	size_t *count,
	const char **rest)
{
	unsigned char *marks;
	unsigned char *word_marks;
	size_t *numbers;
	size_t position;
	size_t start;
	size_t index;
	size_t found;
	size_t word_count;
	int status;
	int is_deleted_kind;
	int wanted;

	/* Starts with nothing selected. */
	*out = NULL;
	*count = 0;
	if (rest != NULL)
		*rest = text + strlen(text);

	/* Makes the marks of the whole list and of one word. */
	marks = mx_alloc(mx_box.count + 1);
	word_marks = mx_alloc(mx_box.count + 1);
	memset(marks, 0, mx_box.count + 1);

	/* Goes over the words. */
	word_count = 0;
	position = 0;
	while (text[position] != '\0') {
		position = skip_blanks(text, position);
		if (text[position] == '\0')
			break;

		/* Takes the word. */
		start = position;
		position = skip_word(text, position);

		/* Selects what the word names. */
		memset(word_marks, 0, mx_box.count + 1);
		status = select_word(text + start, position - start, flags, word_marks);
		if (status != 0) {
			free(marks);
			free(word_marks);
			return -1;
		}

		/* Counts the word. */
		word_count++;

		/* Drops the deleted messages the word names, or with undelete the others, except for the deleted kind. */
		is_deleted_kind = (text[start] == ':' && position - start == 2 && text[start + 1] == 'd');
		found = 0;
		for (index = 0;
		     index < mx_box.count;
		     index++) {
			if (!word_marks[index])
				continue;

			/* Drops a message whose state the command does not take. */
			wanted = is_wanted_state(index, flags);
			if (!is_deleted_kind && !wanted)
				word_marks[index] = 0;

			/* With undelete the deleted kind names only the deleted messages. */
			if (is_deleted_kind && (flags & MX_LIST_UNDELETE) != 0 && mx_box.message[index].state != MX_DELETED)
				word_marks[index] = 0;

			/* Counts the messages that remain. */
			if (word_marks[index])
				found++;
		}

		/* With a single message wanted, takes the first message of the first word that names one. */
		if ((flags & MX_LIST_SINGLE) != 0 && found > 0) {
			for (index = 0;
			     index < mx_box.count;
			     index++) {
				if (word_marks[index]) {
					marks[index] = 1;
					break;
				}
			}

			/* Takes the first message of the first word that names one, and stops. */
			break;
		}

		/* Adds the messages of the word to the list. */
		for (index = 0;
		     index < mx_box.count;
		     index++) {
			if (word_marks[index])
				marks[index] = 1;
		}
	}

	/* A list with no word is the current message. */
	if (word_count == 0 && mx_box.count > 0) {
		wanted = is_wanted_state(mx_box.current, flags);
		if (wanted)
			marks[mx_box.current] = 1;
	}

	/* Gives back the marks of the word. */
	free(word_marks);

	/* Makes the numbers in order. */
	numbers = mx_alloc((mx_box.count + 1) * sizeof(*numbers));
	found = 0;
	for (index = 0;
	     index < mx_box.count;
	     index++) {
		if (marks[index]) {
			numbers[found] = index;
			found++;
		}
	}

	/* Gives back the marks. */
	free(marks);

	/* Refuses a list that names no message. */
	if (found == 0) {
		fprintf(stderr, "mailx: no applicable messages\n");
		free(numbers);
		return -1;
	}

	/* Succeeded: the caller owns the numbers. */
	*out = numbers;
	*count = found;
	return 0;
}

/* Gives the position of the first character at or after a position that is not a blank. */
static size_t
skip_blanks(
	const char *text,
	size_t position)
{
	/* A space or a tab separates the words. */
	while (text[position] == ' ' || text[position] == '\t')
		position++;

	/* Succeeded: the position of a word or of the end. */
	return position;
}

/* Gives the position of the first blank or the end at or after a position. */
static size_t
skip_word(
	const char *text,
	size_t position)
{
	/* A word runs up to a blank. */
	while (text[position] != '\0' && text[position] != ' ' && text[position] != '\t')
		position++;

	/* Succeeded: the position after the word. */
	return position;
}

/* Reads a number made of digits only, the largest number for one too large to hold; gives 0, or -1 if the word is not one. */
static int
parse_number(
	const char *word,
	size_t length,
	size_t *value)
{
	size_t index;
	size_t number;
	size_t digit;

	/* Refuses an empty word. */
	if (length == 0)
		return -1;

	/* Reads the digits. */
	number = 0;
	for (index = 0;
	     index < length;
	     index++) {
		if (word[index] < '0' || word[index] > '9')
			return -1;

		/* A number too large to hold is the largest there is, so that it is no message. */
		digit = (size_t)(word[index] - '0');
		if (number > (SIZE_MAX - digit) / 10) {
			number = SIZE_MAX;
			continue;
		}

		/* Takes the digit in. */
		number = number * 10 + digit;
	}

	/* Succeeded: the number. */
	*value = number;
	return 0;
}

/* Tells whether a message may be in the result for the flags: not deleted, or with undelete deleted. */
static int
is_wanted_state(
	size_t index,
	int flags)
{
	/* With undelete only the deleted messages count. */
	if ((flags & MX_LIST_UNDELETE) != 0) {
		if (mx_box.message[index].state == MX_DELETED)
			return 1;

		/* Any other message is not wanted with undelete. */
		return 0;
	}

	/* Otherwise a deleted message is ignored. */
	if (mx_box.message[index].state == MX_DELETED)
		return 0;

	/* Any other message counts. */
	return 1;
}

/* Marks the messages one word names; gives 0, or -1 after a diagnostic. */
static int
select_word(
	const char *word,
	size_t length,
	int flags,
	unsigned char *marks)
{
	size_t first;
	size_t last;
	size_t index;
	int wanted;
	int status;

	/* A number or a range of numbers. */
	status = parse_range(word, length, &first, &last);
	if (status == 0) {
		status = mark_range(word, length, first, last, marks);
		if (status != 0)
			return -1;

		/* Succeeded: the range is marked. */
		return 0;
	}

	/* The next or the previous message. */
	if (length == 1 && (word[0] == '+' || word[0] == '-'))
		return select_relative(word[0], flags, marks);

	/* The current message. */
	if (length == 1 && word[0] == '.') {
		if (mx_box.count == 0) {
			fprintf(stderr, "mailx: no applicable messages\n");
			return -1;
		}

		/* Marks the current message. */
		marks[mx_box.current] = 1;
		return 0;
	}

	/* The first message that is not deleted, or the first that is with undelete. */
	if (length == 1 && word[0] == '^') {
		for (index = 0;
		     index < mx_box.count;
		     index++) {
			wanted = is_wanted_state(index, flags);
			if (wanted) {
				marks[index] = 1;
				break;
			}
		}

		/* Succeeded: the message is marked. */
		return 0;
	}

	/* The last message. */
	if (length == 1 && word[0] == '$') {
		if (mx_box.count > 0)
			marks[mx_box.count - 1] = 1;

		/* Succeeded: the last message is marked. */
		return 0;
	}

	/* Every message. */
	if (length == 1 && word[0] == '*') {
		for (index = 0;
		     index < mx_box.count;
		     index++)
			marks[index] = 1;
		return 0;
	}

	/* The messages with a string in the subject. */
	if (word[0] == '/')
		return select_subject(word + 1, length - 1, flags, marks);

	/* The messages of a kind. */
	if (word[0] == ':')
		return select_state(word, length, marks);

	/* Any other word is an address. */
	select_author(word, length, marks);

	/* Succeeded: the messages are marked. */
	return 0;
}

/* Reads a number or a range of two numbers with a dash between them; gives 0, or -1 if the word is neither. */
static int
parse_range(
	const char *word,
	size_t length,
	size_t *first,
	size_t *last)
{
	size_t dash;
	int status;

	/* A plain number is a range of one message. */
	status = parse_number(word, length, first);
	if (status == 0) {
		*last = *first;
		return 0;
	}

	/* Looks for a dash with a number on each side. */
	for (dash = 1;
	     dash + 1 < length;
	     dash++) {
		if (word[dash] != '-')
			continue;

		/* Reads the number before the dash. */
		status = parse_number(word, dash, first);
		if (status != 0)
			continue;

		/* Reads the number after the dash. */
		status = parse_number(word + dash + 1, length - dash - 1, last);
		if (status == 0)
			return 0;
	}

	/* The word is not a number or a range. */
	return -1;
}

/* Marks the messages numbered first to last; gives 0, or -1 after a diagnostic for a number outside the mailbox or a range that runs backward. */
static int
mark_range(
	const char *word,
	size_t length,
	size_t first,
	size_t last,
	unsigned char *marks)
{
	size_t index;

	/* Refuses a number outside the mailbox. */
	if (first < 1 || first > mx_box.count || last < 1 || last > mx_box.count) {
		fprintf(stderr, "mailx: %.*s: invalid message number\n", (int)length, word);
		return -1;
	}

	/* Refuses a range that runs backward. */
	if (first > last) {
		fprintf(stderr, "mailx: %.*s: invalid message range\n", (int)length, word);
		return -1;
	}

	/* Marks the messages, whose numbers begin at 1. */
	for (index = first;
	     index <= last;
	     index++)
		marks[index - 1] = 1;

	/* Succeeded: the messages are marked. */
	return 0;
}

/* Marks the next or the previous message that is not deleted (or is, with undelete); gives 0, or -1 if there is none. */
static int
select_relative(
	char kind,
	int flags,
	unsigned char *marks)
{
	size_t index;
	int wanted;

	/* Looks after the current message. */
	if (mx_box.count == 0) {
		fprintf(stderr, "mailx: no applicable messages\n");
		return -1;
	}

	/* Looks after the current message for the next one. */
	if (kind == '+') {
		for (index = mx_box.current + 1;
		     index < mx_box.count;
		     index++) {
			wanted = is_wanted_state(index, flags);
			if (wanted) {
				marks[index] = 1;
				return 0;
			}
		}

		/* Reports that there is none. */
		fprintf(stderr, "mailx: no next message\n");
		return -1;
	}

	/* Looks before it. */
	for (index = mx_box.current;
	     index > 0;
	     index--) {
		wanted = is_wanted_state(index - 1, flags);
		if (wanted) {
			marks[index - 1] = 1;
			return 0;
		}
	}

	/* Reports that there is none. */
	fprintf(stderr, "mailx: no previous message\n");

	/* There is no message before the current one. */
	return -1;
}

/* Marks the messages of a kind named by ":" and a letter; gives 0, or -1 for a letter that is no kind. */
static int
select_state(
	const char *word,
	size_t length,
	unsigned char *marks)
{
	size_t index;
	enum mx_state state;
	int match;

	/* The kind is one letter. */
	if (length != 2) {
		fprintf(stderr, "mailx: %.*s: unknown message kind\n", (int)length, word);
		return -1;
	}

	/* Refuses a letter that is no kind. */
	if (word[1] != 'd' && word[1] != 'n' && word[1] != 'o' && word[1] != 'r' && word[1] != 'u') {
		fprintf(stderr, "mailx: %.*s: unknown message kind\n", (int)length, word);
		return -1;
	}

	/* Marks the messages whose state is of the kind. */
	for (index = 0;
	     index < mx_box.count;
	     index++) {
		state = mx_box.message[index].state;
		match = 0;
		if (word[1] == 'd' && state == MX_DELETED)
			match = 1;
		else if (word[1] == 'n' && state == MX_NEW)
			match = 1;
		else if (word[1] == 'r' && state == MX_READ)
			match = 1;
		else if (word[1] == 'u' && state == MX_UNREAD)
			match = 1;
		else if (word[1] == 'o' && (state == MX_UNREAD || state == MX_PRESERVED || state == MX_SAVED))
			match = 1;

		/* Marks the message when its state is of the kind. */
		if (match)
			marks[index] = 1;
	}

	/* Succeeded: the messages are marked. */
	return 0;
}

/* Marks the messages that are not deleted (or are, with undelete) and have a string in the subject; gives 0, or -1 for an empty string. */
static int
select_subject(
	const char *word,
	size_t length,
	int flags,
	unsigned char *marks)
{
	struct mx_buf value;
	char *needle;
	size_t index;
	int found;
	int wanted;
	int contains;

	/* Refuses an empty string, which would be in every subject. */
	if (length == 0) {
		fprintf(stderr, "mailx: /: no string to look for\n");
		return -1;
	}

	/* Makes a string of the text to look for. */
	needle = mx_alloc(length + 1);
	memcpy(needle, word, length);
	needle[length] = '\0';

	/* Looks at the subject of each message that may be named. */
	value.data = NULL;
	value.length = 0;
	value.capacity = 0;
	mx_buf_reset(&value);
	for (index = 0;
	     index < mx_box.count;
	     index++) {
		wanted = is_wanted_state(index, flags);
		if (!wanted)
			continue;

		/* Reads the subject. */
		found = mx_box_header(index, "Subject", &value);
		if (found != 1)
			continue;

		/* Marks the message when the subject has the string. */
		contains = mx_casefind(value.data, needle);
		if (contains)
			marks[index] = 1;
	}

	/* Gives back what was made. */
	mx_buf_free(&value);
	free(needle);

	/* Succeeded: the messages are marked. */
	return 0;
}

/* Marks the messages whose author is the address, or has its login name with allnet. */
static void
select_author(
	const char *word,
	size_t length,
	unsigned char *marks)
{
	char *address;
	char *author;
	char *address_login;
	char *author_login;
	size_t index;
	int allnet;
	int different;

	/* Makes a string of the word. */
	address = mx_alloc(length + 1);
	memcpy(address, word, length);
	address[length] = '\0';
	allnet = (mx_var_get("allnet") != NULL);
	address_login = NULL;
	if (allnet)
		address_login = mx_address_login(address);

	/* Compares the address with the author of each message. */
	for (index = 0;
	     index < mx_box.count;
	     index++) {
		author = mx_box_author(index);
		different = mx_casecmp(author, address);
		if (different == 0)
			marks[index] = 1;

		/* With allnet the login names are compared, whatever the host. */
		if (allnet) {
			author_login = mx_address_login(author);
			different = mx_casecmp(author_login, address_login);
			if (different == 0)
				marks[index] = 1;

			/* Gives back the login name of the author. */
			free(author_login);
		}

		/* Gives back the author. */
		free(author);
	}

	/* Gives back the address. */
	free(address);
	free(address_login);
}
